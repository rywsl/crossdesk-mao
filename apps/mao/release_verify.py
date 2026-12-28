"""Verify a staged MAO CrossDesk library or development host release."""
from __future__ import annotations

import argparse
import hashlib
import json
import subprocess
import sys
import zipfile
from pathlib import Path

from windows_process import WINDOWLESS_SUBPROCESS_KWARGS

PROTOCOL = "mao.crossdesk.local/1"

WINDOWS_RUNTIME_FILES = (
    "runtime/crossdesk_session_helper.exe",
    "runtime/vdd/x64/MttVDD.inf", "runtime/vdd/x64/MttVDD.cat", "runtime/vdd/x64/MttVDD.dll",
    "runtime/vdd/ARM64/MttVDD.inf", "runtime/vdd/ARM64/MttVDD.cat", "runtime/vdd/ARM64/MttVDD.dll",
    "runtime/vdd/LICENSE.txt",
)


def fail(message: str) -> None:
    raise ValueError(message)


def digest(path: Path) -> str:
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(block)
    return "sha256:" + value.hexdigest()


def verify_publication_state(publication: dict, provider: str) -> list[str]:
    """Validate the explicit signing and publication state machine.

    Older staged candidates only have the legacy ``missing`` list. They remain
    readable for rollback inspection, while every newly staged candidate must
    carry the structured state emitted by ``stage_release.py``.
    """

    missing = publication.get("missing")
    if not isinstance(missing, list) or publication.get("ready") is not False:
        fail("unsigned staged release must remain not ready")
    if "signature" not in missing or "uploadReceipt" not in missing:
        fail("publication metadata does not report signing and upload gaps")
    signature = publication.get("signature")
    receipt = publication.get("uploadReceipt")
    if signature is None and receipt is None:
        return missing
    if not isinstance(signature, dict) or not isinstance(receipt, dict):
        fail("publication state must contain signature and uploadReceipt objects")
    if signature != {
        "status": "missing",
        "algorithm": "Ed25519",
        "manifest": "manifest.unsigned.json",
        "value": None,
    }:
        fail("unsigned signature state is invalid")
    if receipt.get("status") != "missing" or receipt.get("provider") != provider:
        fail("unsigned upload receipt state is invalid")
    if any(receipt.get(key) is not None for key in ("objectKey", "etag", "versionId")):
        fail("unsigned upload receipt must not contain remote identifiers")
    return missing


def verify(root: Path) -> dict:
    manifest_path = root / "manifest.unsigned.json"
    publication_path = root / "publication.json"
    envelope_path = root / "manifest-envelope.template.json"
    source_archive = root / "source-and-notices.zip"
    if not manifest_path.is_file() or not publication_path.is_file():
        fail("staged release is missing manifest or publication metadata")
    manifest = json.loads(manifest_path.read_text(encoding="utf8"))
    publication = json.loads(publication_path.read_text(encoding="utf8"))
    required = {"component", "platform", "arch", "version", "source", "protocol", "size", "digest", "channel"}
    if not required.issubset(manifest) or set(manifest) - required - {"abi"}:
        fail("manifest fields are not exact")
    if manifest["component"] not in {"host", "library"} or manifest["protocol"] != PROTOCOL:
        fail("manifest component or protocol is invalid")
    if manifest["component"] == "library" and manifest.get("abi") != "mao-crossdesk/1":
        fail("library ABI is invalid")
    channel = manifest["channel"]
    if not isinstance(channel, dict) or not isinstance(channel.get("sequence"), int) or channel["sequence"] <= 0:
        fail("manifest channel sequence is invalid")
    if not isinstance(channel.get("expiresAt"), str) or not channel["expiresAt"].endswith("+00:00"):
        fail("manifest channel expiry is not canonical UTC")
    artifact = publication.get("artifact")
    if not isinstance(artifact, str) or Path(artifact).is_absolute() or ".." in Path(artifact).parts:
        fail("publication artifact path is unsafe")
    binary = root / artifact
    if not binary.is_file():
        fail("publication artifact is missing")
    actual_digest = digest(binary)
    if manifest["digest"] != actual_digest or manifest["size"] != binary.stat().st_size:
        fail("manifest does not match the staged artifact")
    if manifest["component"] == "library" and manifest["platform"] == "win32":
        runtime = manifest.get("runtime")
        if runtime != {"helper": "runtime/crossdesk_session_helper.exe", "vdd": "runtime/vdd"}:
            fail("Windows library runtime manifest is invalid")
        for relative in WINDOWS_RUNTIME_FILES:
            path = root / relative
            if not path.is_file() or path.stat().st_size == 0:
                fail(f"Windows MAO runtime file is missing: {relative}")
    if not source_archive.is_file() or source_archive.stat().st_size == 0:
        fail("source archive is missing")
    with zipfile.ZipFile(source_archive) as archive:
        names = set(archive.namelist())
        if "build.json" not in names or "LICENSE" not in names:
            fail("source archive is missing build receipt or license")
    if manifest["component"] == "library" and manifest["platform"] == "win32":
        for relative in WINDOWS_RUNTIME_FILES:
            if relative not in publication.get("runtimeFiles", WINDOWS_RUNTIME_FILES):
                fail("Windows publication runtime file list is incomplete")
    if not envelope_path.is_file():
        fail("manifest envelope template is missing")
    envelope = json.loads(envelope_path.read_text(encoding="utf8"))
    if envelope.get("manifest") != manifest:
        fail("envelope manifest differs from canonical manifest")
    provider = publication.get("provider")
    if provider not in {"s3", "cos", "https"}:
        fail("publication provider is invalid")
    if publication.get("manifest") != "manifest.unsigned.json" or publication.get("sourceArchive") != "source-and-notices.zip":
        fail("publication metadata points to unexpected files")
    missing = verify_publication_state(publication, provider)
    if manifest["component"] == "host":
        result = subprocess.run([str(binary), "--self-test"], capture_output=True, text=True, timeout=10,
                                **WINDOWLESS_SUBPROCESS_KWARGS)
        if result.returncode != 0:
            fail("host self-test failed")
        receipt = json.loads(result.stdout)
        if receipt != {"component": "host", "protocol": PROTOCOL, "probe": 1, "input": False}:
            fail("host self-test receipt is invalid")
    return {"ok": True, "version": manifest["version"], "platform": manifest["platform"],
            "arch": manifest["arch"], "component": manifest["component"], "digest": actual_digest,
            "ready": False, "missing": missing}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("release", type=Path)
    args = parser.parse_args(argv)
    try:
        print(json.dumps(verify(args.release.resolve()), sort_keys=True))
        return 0
    except (OSError, ValueError, json.JSONDecodeError, zipfile.BadZipFile, subprocess.SubprocessError) as error:
        print(json.dumps({"ok": False, "error": str(error)}))
        return 1


if __name__ == "__main__":
    sys.exit(main())
