"""Download and validate the closed-source MCU static runtime bundle.

CrossDesk's public build only consumes this binary bundle.  The MCU source,
model source, and ONNX Runtime build tree stay outside this repository and are
never checked out by the public workflow.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import tarfile
import tempfile
import urllib.request
from pathlib import Path, PurePosixPath


SCHEMA = "mao.mcu.runtime/1"
MAX_BUNDLE_BYTES = 2 * 1024 * 1024 * 1024
ALLOWED_SUFFIXES = {".a", ".lib", ".json", ".md", ".txt", ".sum"}


def fail(message: str) -> None:
    raise ValueError(message)


def normalize_digest(value: str) -> str:
    digest = value.strip().lower()
    if digest.startswith("sha256:"):
        digest = digest[7:]
    if len(digest) != 64 or any(char not in "0123456789abcdef" for char in digest):
        fail("MCU runtime SHA-256 must be a 64-character hexadecimal digest")
    return digest


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def safe_member_path(name: str) -> PurePosixPath:
    path = PurePosixPath(name)
    if path.is_absolute() or not path.parts or any(part in {"", ".", ".."} for part in path.parts):
        fail(f"unsafe MCU runtime archive path: {name!r}")
    return path


def extract_archive(archive: Path, destination: Path) -> None:
    destination.mkdir(parents=True, exist_ok=False)
    with tarfile.open(archive, mode="r:gz") as tar:
        members = tar.getmembers()
        if not members:
            fail("MCU runtime archive is empty")
        for member in members:
            relative = safe_member_path(member.name)
            target = (destination / Path(*relative.parts)).resolve()
            root = destination.resolve()
            if root != target and root not in target.parents:
                fail(f"MCU runtime archive escapes its destination: {member.name!r}")
            if member.issym() or member.islnk() or member.isdev() or member.isfifo():
                fail(f"MCU runtime archive contains an unsupported entry: {member.name!r}")
            if member.isdir():
                target.mkdir(parents=True, exist_ok=True)
                continue
            if not member.isfile():
                fail(f"MCU runtime archive contains an unsupported entry: {member.name!r}")
            if Path(member.name).suffix.lower() not in ALLOWED_SUFFIXES:
                fail(f"MCU runtime archive contains a disallowed file: {member.name!r}")
            target.parent.mkdir(parents=True, exist_ok=True)
            source = tar.extractfile(member)
            if source is None:
                fail(f"MCU runtime archive entry cannot be read: {member.name!r}")
            with target.open("wb") as output:
                shutil.copyfileobj(source, output, length=1024 * 1024)


def find_manifest(root: Path) -> Path:
    manifests = sorted(path for path in root.rglob("mcu-runtime.json") if path.is_file())
    if len(manifests) != 1:
        fail(f"MCU runtime bundle must contain exactly one mcu-runtime.json, found {len(manifests)}")
    return manifests[0]


def verify_manifest(manifest_path: Path, platform: str, arch: str) -> dict[str, object]:
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf8"))
    except (OSError, json.JSONDecodeError) as error:
        fail(f"cannot read MCU runtime manifest: {error}")
    if not isinstance(manifest, dict) or manifest.get("schema") != SCHEMA:
        fail(f"MCU runtime manifest schema must be {SCHEMA}")
    if manifest.get("component") != "mcu":
        fail("MCU runtime manifest component must be mcu")
    if manifest.get("platform") != platform or manifest.get("arch") != arch:
        fail("MCU runtime manifest platform or architecture does not match the build matrix")
    if manifest.get("sourcePolicy") != "closed-binary-only":
        fail("MCU runtime manifest must declare closed-binary-only source policy")
    static_library = manifest.get("linkLibrary") or manifest.get("staticLibrary")
    if not isinstance(static_library, str) or not static_library:
        fail("MCU runtime manifest must declare linkLibrary or staticLibrary")
    library_path = (manifest_path.parent / Path(static_library)).resolve()
    if manifest_path.parent.resolve() not in library_path.parents or not library_path.is_file():
        fail("MCU runtime link library is missing or outside the bundle")
    if library_path.suffix.lower() not in {".a", ".lib"}:
        fail("MCU runtime link library must be a static archive")
    version = manifest.get("version")
    ort_sha256 = manifest.get("sha256")
    model_sha256 = manifest.get("modelSha256")
    if not isinstance(version, str) or not version:
        fail("MCU runtime manifest must declare the ORT version")
    normalize_digest(str(ort_sha256))
    normalize_digest(str(model_sha256))
    providers = manifest.get("providers")
    if not isinstance(providers, list) or not providers or not all(isinstance(item, str) for item in providers):
        fail("MCU runtime manifest must declare at least one provider")
    provider_libraries = manifest.get("providerLibraries", [])
    if not isinstance(provider_libraries, list) or not all(
        isinstance(item, str) and item and ";" not in item and "," not in item
        for item in provider_libraries
    ):
        fail("MCU runtime providerLibraries must be a list of system link names")
    manifest["linkLibrary"] = str(Path(static_library).as_posix())
    manifest["librarySha256"] = sha256_file(library_path)
    return manifest


def download(url: str, destination: Path, token: str | None = None) -> None:
    if not url.startswith("https://") or "@" in url.split("//", 1)[-1].split("/", 1)[0]:
        fail("MCU runtime bundle URL must use HTTPS without embedded credentials")
    headers = {"User-Agent": "crossdesk-mao-mcu-runtime-fetch/1"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    request = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(request, timeout=120) as response, destination.open("wb") as output:
        total = 0
        while True:
            chunk = response.read(1024 * 1024)
            if not chunk:
                break
            total += len(chunk)
            if total > MAX_BUNDLE_BYTES:
                fail("MCU runtime bundle exceeds the 2 GiB safety limit")
            output.write(chunk)


def write_github_env(path: Path, root: Path, manifest_path: Path, manifest: dict[str, object]) -> None:
    static_path = (manifest_path.parent / str(manifest["linkLibrary"])).resolve()
    values = {
        "MCU_RUNTIME_ROOT": str(manifest_path.parent.resolve()),
        "MCU_RUNTIME_MANIFEST": str(manifest_path.resolve()),
        "MCU_RUNTIME_STATIC_LIB": str(static_path),
        "MCU_ORT_VERSION": str(manifest["version"]),
        "MCU_ORT_SHA256": normalize_digest(str(manifest["sha256"])),
        "MCU_MODEL_SHA256": normalize_digest(str(manifest["modelSha256"])),
        "MCU_ORT_PROVIDERS": ",".join(str(item) for item in manifest["providers"]),
        "MCU_ORT_PROVIDER_LIBS": ";".join(str(item) for item in manifest.get("providerLibraries", [])),
        "MAO_COMPUTER_USE_RUNTIME_REQUIRE_MCU": "1",
    }
    with path.open("a", encoding="utf8", newline="\n") as output:
        for key, value in values.items():
            output.write(f"{key}<<__CROSSDESK_MCU_RUNTIME_EOF__\n{value}\n__CROSSDESK_MCU_RUNTIME_EOF__\n")


def install_bundle(archive: Path, expected_sha256: str, platform: str, arch: str, output: Path,
                   github_env: Path | None = None) -> Path:
    if not archive.is_file():
        fail(f"MCU runtime archive does not exist: {archive}")
    if sha256_file(archive) != normalize_digest(expected_sha256):
        fail("MCU runtime bundle SHA-256 does not match the pinned digest")
    with tempfile.TemporaryDirectory(prefix="crossdesk-mcu-runtime-") as temporary:
        extracted = Path(temporary) / "bundle"
        extract_archive(archive, extracted)
        manifest_path = find_manifest(extracted)
        manifest = verify_manifest(manifest_path, platform, arch)
        if output.exists():
            if any(output.iterdir()):
                fail(f"MCU runtime output directory is not empty: {output}")
        else:
            output.mkdir(parents=True)
        shutil.copytree(manifest_path.parent, output, dirs_exist_ok=True)
        installed_manifest = output / "mcu-runtime.json"
        installed_manifest.write_text(json.dumps(manifest, sort_keys=True, indent=2) + "\n", encoding="utf8")
        if github_env:
            write_github_env(github_env, output, installed_manifest, manifest)
        return installed_manifest


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--url")
    source.add_argument("--archive", type=Path)
    parser.add_argument("--sha256", required=True)
    parser.add_argument("--platform", required=True, choices=["windows", "macos", "linux"])
    parser.add_argument("--arch", required=True, choices=["x64", "arm64"])
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--github-env", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="crossdesk-mcu-download-") as temporary:
        archive = args.archive
        if archive is None:
            archive = Path(temporary) / "mcu-runtime.tar.gz"
            download(args.url, archive, os.environ.get("MCU_RUNTIME_BUNDLE_TOKEN"))
        manifest = install_bundle(archive, args.sha256, args.platform, args.arch, args.output, args.github_env)
    print(f"Validated MCU runtime bundle {manifest}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
