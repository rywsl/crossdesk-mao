"""Stage a CrossDesk MAO library candidate and exact signing bytes.

This tool stages only. It never signs or uploads. A matching dynamic library can be built
locally on Windows, macOS or Linux, or a prebuilt host can be supplied with
``--binary`` from an xmake/CI build. Every platform emits the same manifest,
source-and-notices archive and digest. Windows library candidates embed the
signed VDD architecture payloads in the DLL resource section.
"""
import argparse
import hashlib
import json
import os
import platform as host_info
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import urllib.parse
import zipfile
from datetime import datetime, timezone
from pathlib import Path

from windows_process import WINDOWLESS_SUBPROCESS_KWARGS
from fetch_mcu_runtime import normalize_digest, verify_manifest

ROOT = Path(__file__).resolve().parents[2]
SOURCES = [
    "LICENSE", "apps/mao/README.md", "apps/mao/host.cpp", "apps/mao/application_provider.h", "apps/mao/consent.h",
    "apps/mao/session.h", "apps/mao/window.h", "apps/mao/window_capture.h", "apps/mao/capture_buffer.h",
    "apps/mao/display_desktop.h", "apps/mao/display_desktop.cpp", "apps/mao/posix_desktop.cpp",
    "apps/mao/posix_desktop.h", "apps/mao/window_fixture.cpp", "apps/mao/verify.py",
    "apps/mao/verify_web_selection.py",
    "apps/mao/stage_release.py", "apps/mao/release_verify.py",
    "apps/mao/publish_release.py", "apps/mao/windows_process.py",
    "apps/mao/check_test_processes.py",
    "apps/mao/verify_static_runtime.py",
    "apps/mao/build_static_ort.py",
    "apps/mao/fetch_mcu_runtime.py",
    "apps/mao/test_static_runtime.py", "apps/mao/test_vdd_owner.py",
    "include/mao_computer_use_runtime.h", "apps/mao/mao_computer_use_runtime.cpp",
    "apps/mao/mao_computer_use_runtime.def", "apps/mao/mao_computer_use_runtime_vdd.rc",
    "apps/desktop/src/platform/windows/virtual_display/virtual_display_provisioner.h",
    "apps/desktop/src/platform/windows/virtual_display/virtual_display_provisioner.cpp",
    "apps/desktop/src/platform/windows/virtual_display/vdd_display.h",
    "apps/desktop/src/platform/windows/virtual_display/vdd_display.cpp",
    "apps/desktop/src/platform/windows/virtual_display/vdd_driver.cpp",
    "apps/desktop/src/platform/windows/virtual_display/vdd_owner.h",
    "apps/desktop/src/platform/windows/virtual_display/vdd_owner.cpp",
    "apps/desktop/src/platform/windows/virtual_display/virtual_display_policy.h",
    "libs/wire/src/remote_action.cpp",
    *["libs/wire/include/" + name + ".h" for name in [
        "display_resolution", "display_resolution_preferences", "remote_action",
        "remote_cursor_shape", "video_frame_rates",
    ]],
]
JSON_HEADER = "build/mao/include/nlohmann/json.hpp"
NLOHMANN_DIGEST = "sha256:9bea4c8066ef4a1c206b2be5a36302f8926f7fdc6087af5d20b417d0cf103ea6"
PROTOCOL = "mao.crossdesk.local/1"


def run(*args, cwd=ROOT):
    kwargs = {"cwd": cwd, "capture_output": True, "check": True, "timeout": 180}
    kwargs.update(WINDOWLESS_SUBPROCESS_KWARGS)
    return subprocess.run(args, **kwargs).stdout.decode("utf8").strip()


def digest(path):
    return "sha256:" + hashlib.sha256(path.read_bytes()).hexdigest()


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def current_platform():
    if sys.platform == "win32":
        return "win32"
    if sys.platform == "darwin":
        return "darwin"
    if sys.platform.startswith("linux"):
        return "linux"
    raise RuntimeError("Unsupported host platform")


def current_arch():
    if struct.calcsize("P") == 4:
        return "ia32"
    return "arm64" if host_info.machine().lower() in {"aarch64", "arm64"} else "x64"


def artifact_name(platform_name, kind="library"):
    if kind == "host":
        return "mao-crossdesk-host.exe" if platform_name == "win32" else "mao-crossdesk-host"
    return {"win32": "mao-computer-use-runtime.dll", "darwin": "mao-computer-use-runtime.dylib",
            "linux": "libmao-computer-use-runtime.so"}[platform_name]


def require_static_runtime(platform_name, arch):
    """Require a verified prebuilt MCU runtime for every production library stage."""
    runtime_manifest = os.environ.get("MCU_RUNTIME_MANIFEST")
    runtime_library = os.environ.get("MCU_RUNTIME_STATIC_LIB")
    if runtime_manifest and runtime_library:
        manifest_path = Path(runtime_manifest).resolve()
        library_path = Path(runtime_library).resolve()
        bundle_platform = {"win32": "windows", "darwin": "macos", "linux": "linux"}[platform_name]
        manifest = verify_manifest(manifest_path, bundle_platform, arch)
        require(library_path.is_file(), "MCU_RUNTIME_STATIC_LIB does not exist")
        require(library_path == (manifest_path.parent / manifest["linkLibrary"]).resolve(),
                "MCU_RUNTIME_STATIC_LIB does not match the MCU runtime manifest")
        return manifest

    # Keep the old local-only path usable while developers migrate to the
    # closed binary bundle. The public GitHub workflow never uses this branch.
    required = ("MCU_ORT_STATIC_ROOT", "MCU_ORT_BUNDLE_ROOT", "MCU_ORT_INCLUDE", "MCU_ORT_VERSION",
                "MCU_ORT_STATIC_LIBS", "MCU_ORT_SHA256", "MCU_MODEL", "MCU_MODEL_SHA256",
                "MCU_V621_INT8_RESOURCE_DIR")
    missing = [name for name in required if not os.environ.get(name)]
    require(not missing, "single-DLL release requires " + ", ".join(missing))
    for value in os.environ["MCU_ORT_STATIC_LIBS"].split(";"):
        require(Path(value).is_file(), "MCU_ORT_STATIC_LIBS entry does not exist: " + value)
    verify_script = ROOT / "apps/mao/verify_static_runtime.py"
    command = [sys.executable, str(verify_script), "--root", os.environ["MCU_ORT_BUNDLE_ROOT"],
               "--include", os.environ["MCU_ORT_INCLUDE"], "--model", os.environ["MCU_MODEL"],
               "--ort-version", os.environ["MCU_ORT_VERSION"], "--ort-sha256", os.environ["MCU_ORT_SHA256"],
               "--model-sha256", os.environ["MCU_MODEL_SHA256"]]
    try:
        run(*command)
    except subprocess.CalledProcessError as error:
        detail = error.stderr.decode("utf8", "replace") if error.stderr else str(error)
        raise RuntimeError("static MCU/ORT validation failed: " + detail) from error
    return {
        "version": os.environ["MCU_ORT_VERSION"],
        "sha256": normalize_digest(os.environ["MCU_ORT_SHA256"]),
        "modelSha256": normalize_digest(os.environ["MCU_MODEL_SHA256"]),
        "providers": os.environ.get("MCU_ORT_PROVIDERS", "CPUExecutionProvider").split(","),
        "providerLibraries": [item for item in os.environ.get("MCU_ORT_PROVIDER_LIBS", "").replace(",", ";").split(";") if item],
    }


def windows_dependencies(binary):
    """Read PE imports with an available native inspection tool.

    GitHub Windows runners provide ``dumpbin`` through MSVC, while local
    MinGW environments usually provide GNU or LLVM objdump. Supporting all
    three keeps the check fail-closed without requiring a second toolchain.
    """
    for name in ("objdump", "llvm-objdump", "dumpbin"):
        tool = shutil.which(name)
        if not tool:
            continue
        if name == "dumpbin":
            output = run(tool, "/DEPENDENTS", binary)
            imports = re.findall(r"^\s+([A-Za-z0-9_.-]+\.dll)\s*$", output, re.I | re.M)
        else:
            output = run(tool, "-p", binary)
            imports = re.findall(r"DLL Name:\s*([^\r\n]+)", output, re.I)
        imports = sorted({item.strip() for item in imports if item.strip()}, key=str.lower)
        require(imports, f"{name} did not report PE imports")
        return imports
    require(False, "objdump, llvm-objdump or dumpbin is required for a single-DLL Windows release")


def dependency_receipt(binary, platform_name):
    if platform_name == "win32":
        imports = windows_dependencies(binary)
        # MAO reuses the existing native capture/input backends. Keep the
        # receipt strict while allowing only Windows system libraries that are
        # expected from DXGI, UI Automation, input, and the static runtime.
        require(imports and all(re.fullmatch(
            r"(?:api-ms-win-[a-z0-9-]+|ADVAPI32|BCRYPT|CFGMGR32|CRYPT32|D3D11|D3D12|"
            r"D3DCOMPILER_47|DIRECTML|DXCORE|DXGI|GDI32|KERNEL32|OLE32|OLEACC|OLEAUT32|"
            r"POWRPROF|SETUPAPI|SHELL32|USER32|WTSAPI32|WS2_32|NTDLL|USERENV)\.dll",
            name, re.I) for name in imports), "Unexpected runtime dependency")
        # DirectML is a Windows system provider used by the GPU-first bundle.
        # ORT and the model remain statically linked. Reject only external
        # runtime bundles that would add another deployment boundary.
        require(not any(token in name.lower() for name in imports for token in
                        ("onnxruntime", "microsoft.ml", "cuda", "coreml")),
                "External ONNX Runtime/provider dependency is forbidden for a single DLL")
        return imports
    tool = shutil.which("otool" if platform_name == "darwin" else "ldd")
    require(tool, "native dependency inspection tool is required for a single-DLL release")
    output = run(tool, "-L", binary) if platform_name == "darwin" else run(tool, binary)
    dependencies = [line.strip() for line in output.splitlines()[1:] if line.strip()]
    require(not any(token in item.lower() for item in dependencies for token in
                    ("onnxruntime", "microsoft.ml", "cuda", "directml", "coreml")),
            "External ONNX Runtime/provider dependency is forbidden for a single DLL")
    return dependencies


def xmake_platform(platform_name):
    return {"win32": "windows", "darwin": "macosx", "linux": "linux"}[platform_name]


def build_native_host(platform_name, arch, kind="library"):
    """Build the MAO library or development host with the repository's native xmake target."""
    xmake = shutil.which("xmake")
    require(xmake, "xmake is required for native macOS/Linux staging")
    started = time.time()
    run(xmake, "f", "-y", "-m", "release", f"-p", xmake_platform(platform_name), f"-a", arch,
        "--CROSSDESK_BUILD_DESKTOP=n", "--CROSSDESK_BUILD_CLI=n", "--CROSSDESK_BUILD_MAO=y")
    target = "mao-crossdesk-library" if kind == "library" else "mao-crossdesk-host"
    run(xmake, "build", target)
    expected = artifact_name(platform_name, kind)
    candidates = sorted((item for item in (ROOT / "build").rglob(expected)
                         if item.stat().st_mtime >= started),
                        key=lambda item: item.stat().st_mtime, reverse=True)
    require(candidates, f"xmake did not produce {expected}")
    return candidates[0], xmake


def validate_download_url(value):
    if value is None:
        return None
    parsed = urllib.parse.urlparse(value)
    require(parsed.scheme == "https" and parsed.netloc and not parsed.username and not parsed.password,
            "Download URL must be HTTPS without embedded credentials")
    return value


def copy_source(source_root, destination):
    for name in SOURCES:
        source = source_root / name
        require(source.is_file(), f"Missing source file: {name}")
        target = destination / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
    header = source_root / JSON_HEADER
    if header.is_file():
        target = destination / JSON_HEADER
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(header, target)
        require(digest(target) == NLOHMANN_DIGEST, "Expected the approved nlohmann_json 3.11.3 single header")
    (destination / "licenses").mkdir(parents=True, exist_ok=True)
    (destination / "licenses" / "README.txt").write_text(
        "CrossDesk MAO host source archive. Third-party notices are included here "
        "when the matching build environment provides them.\\n", encoding="utf8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--version", required=True)
    parser.add_argument("--sequence", type=int, required=True)
    parser.add_argument("--expires", required=True)
    parser.add_argument("--fallback")
    parser.add_argument("--platform", choices=["win32", "darwin", "linux"])
    parser.add_argument("--arch", choices=["x64", "arm64", "ia32"])
    parser.add_argument("--artifact-kind", choices=["library", "host"], default="library",
                        help="release artifact kind; host is retained for development compatibility")
    parser.add_argument("--download-url", help="final HTTPS URL for the staged MAO object")
    parser.add_argument("--publication-provider", choices=["s3", "cos", "https"], default="https",
                        help="publication target recorded in publication.json")
    parser.add_argument("--binary", type=Path,
                        help="prebuilt host from a matching xmake/CI build")
    args = parser.parse_args()
    artifact_kind = args.artifact_kind
    platform_name = args.platform or current_platform()
    arch = args.arch or current_arch()
    require(platform_name != "darwin" or arch != "ia32", "macOS does not support ia32 host staging")
    require(platform_name != "linux" or arch != "ia32", "Linux does not support ia32 host staging")
    mcu_runtime = require_static_runtime(platform_name, arch) if artifact_kind == "library" else None
    download_url = validate_download_url(args.download_url)
    require(re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}", args.version), "Invalid version")
    require(0 < args.sequence < 2**53, "Invalid channel sequence")
    expires = datetime.fromisoformat(args.expires.replace("Z", "+00:00"))
    require(expires > datetime.now(timezone.utc), "Channel already expired")
    channel = {"sequence": args.sequence, "expiresAt": expires.astimezone(timezone.utc).isoformat()}
    if args.fallback:
        require(re.fullmatch(r"sha256:[0-9a-f]{64}", args.fallback), "Invalid rollback digest")
        channel["fallbackDigest"] = args.fallback
    commit = run("git", "rev-parse", "HEAD")
    require(not run("git", "status", "--porcelain", "--", *SOURCES), "Commit the source before staging")

    supplied = args.binary.resolve() if args.binary else None
    require(supplied is None or supplied.is_file(), "Binary does not exist")
    compiler = None
    builder = None
    flags = []
    build_mode = "prebuilt"
    if supplied is None:
        require(platform_name == current_platform(), "Cross-platform staging requires --binary from the target host")
        if shutil.which("xmake"):
            supplied, builder = build_native_host(platform_name, arch, artifact_kind)
            build_mode = "xmake-native"
        else:
            require(artifact_kind == "host" and platform_name == "win32",
                    "xmake is required for native library and non-Windows staging")
            compiler = Path(shutil.which("g++") or "").resolve(strict=True)
            require(run(compiler, "-dumpmachine") == "x86_64-w64-mingw32", "Use x64 MinGW")
            build_mode = "local-mingw"

    destination = args.destination.resolve() / args.version
    require(not destination.exists(), "Version already staged")
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination.parent) as tmp:
        stage = Path(tmp)
        source = stage / "source-and-notices"
        copy_source(ROOT, source)
        target = stage / f"{artifact_kind}/{platform_name}-{arch}/{artifact_name(platform_name, artifact_kind)}"
        target.parent.mkdir(parents=True)
        if supplied:
            shutil.copyfile(supplied, target)
        elif build_mode == "local-mingw":
            flags = ["-std=c++17", "-O1", "-static", "-Wl,--no-insert-timestamp",
                     "-Ibuild/mao/include", "-Ilibs/wire/include", "apps/mao/host.cpp",
                     "libs/wire/src/remote_action.cpp", "-lcrypt32", "-lgdi32", "-luser32", "-lshell32"]
            run(compiler, *flags, "-o", target, cwd=source)
        if artifact_kind == "host":
            preflight = json.loads(run(target, "--self-test"))
            require(preflight == {"component": "host", "protocol": PROTOCOL, "probe": 1, "input": False},
                    "Self-test failed")
        else:
            # A shared library cannot be executed as a process. The native smoke
            # test is run by CI and recorded in the build receipt when available.
            preflight = {"component": "library", "abi": "mao-computer-use-runtime/1", "status": "not-run"}
        dependencies = dependency_receipt(target, platform_name)
        tool_version = None
        if compiler:
            tool_version = run(compiler, "-dumpfullversion")
        elif builder:
            tool_version = run(builder, "--version").splitlines()[0]
        receipts = {"source": commit, "platform": platform_name, "arch": arch, "buildMode": build_mode,
                    "compiler": tool_version, "flags": flags,
                    "dependencies": dependencies, "headerDigest": digest(source / JSON_HEADER)
                    if (source / JSON_HEADER).is_file() else None, "preflight": preflight}
        (source / "build.json").write_text(json.dumps(receipts, indent=2), encoding="utf8")
        manifest = {"component": artifact_kind, "platform": platform_name, "arch": arch, "version": args.version,
                    "source": commit, "protocol": PROTOCOL, "size": target.stat().st_size,
                    "digest": digest(target), "channel": channel}
        if artifact_kind == "library":
            manifest["abi"] = "mao-computer-use-runtime/1"
            manifest["mcu"] = {
                "version": mcu_runtime["version"],
                "ortSha256": "sha256:" + normalize_digest(str(mcu_runtime["sha256"])),
                "modelSha256": "sha256:" + normalize_digest(str(mcu_runtime["modelSha256"])),
                "providers": mcu_runtime["providers"],
                "providerLibraries": mcu_runtime.get("providerLibraries", []),
            }
        (stage / "manifest.unsigned.json").write_bytes(
            json.dumps(manifest, sort_keys=True, separators=(",", ":")).encode())
        with zipfile.ZipFile(stage / "source-and-notices.zip", "x", zipfile.ZIP_DEFLATED) as archive:
            for item in sorted(source.rglob("*")):
                if item.is_file():
                    archive.write(item, item.relative_to(source))
        missing = ([] if download_url else ["downloadUrl"]) + ["signature", "uploadReceipt"]
        publication = {
            "publicationVersion": 1,
            "provider": args.publication_provider,
            "artifact": target.relative_to(stage).as_posix(),
            "manifest": "manifest.unsigned.json",
            "sourceArchive": "source-and-notices.zip",
            "downloadUrl": download_url,
            "signature": {
                "status": "missing",
                "algorithm": "Ed25519",
                "manifest": "manifest.unsigned.json",
                "value": None,
            },
            "uploadReceipt": {
                "status": "missing",
                "provider": args.publication_provider,
                "objectKey": None,
                "etag": None,
                "versionId": None,
            },
            "ready": not missing,
            "missing": missing,
            "note": "The manifest still requires an Ed25519 signature over manifest.unsigned.json before activation.",
        }
        (stage / "publication.json").write_text(json.dumps(publication, indent=2), encoding="utf8")
        (stage / "manifest-envelope.template.json").write_text(json.dumps({
            "manifest": manifest, "signature": "<base64-ed25519-signature>", "url": download_url or "<https-download-url>",
        }, sort_keys=True, separators=(",", ":")), encoding="utf8")
        shutil.rmtree(source)
        stage.rename(destination)
    print(destination)


if __name__ == "__main__":
    main()
