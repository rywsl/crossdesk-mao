"""Validate the inputs required for a single-file MCU/ORT MAO release.

The validator is intentionally strict. It accepts a prebuilt static ONNX
Runtime bundle only when the bundle carries an ``ort-static.json`` receipt,
the requested version and digest match, and the selected model digest matches.
It never downloads or substitutes a dynamic ONNX Runtime library.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
from pathlib import Path


def fail(message: str) -> None:
    raise ValueError(message)


def digest(path: Path) -> str:
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


def verify(args: argparse.Namespace) -> dict:
    root = Path(args.root).resolve()
    include = Path(args.include).resolve()
    model = Path(args.model).resolve()
    receipt_path = root / "ort-static.json"
    if not root.is_dir():
        fail(f"MCU_ORT_STATIC_ROOT does not exist: {root}")
    if not include.is_dir() or not (include / "onnxruntime_c_api.h").is_file():
        fail(f"onnxruntime_c_api.h is missing under MCU_ORT_INCLUDE: {include}")
    if not model.is_file() or model.stat().st_size == 0:
        fail(f"MCU INT8 model is missing: {model}")
    if not re.fullmatch(r"[0-9a-f]{64}", args.ort_sha256, re.I):
        fail("MCU_ORT_SHA256 must be a 64-character hexadecimal digest")
    if not re.fullmatch(r"[0-9a-f]{64}", args.model_sha256, re.I):
        fail("MCU_MODEL_SHA256 must be a 64-character hexadecimal digest")
    if digest(model).lower() != args.model_sha256.lower():
        fail("MCU V1.4 INT8 model SHA-256 does not match MCU_MODEL_SHA256")
    if not receipt_path.is_file():
        fail(f"static ORT receipt is missing: {receipt_path}")
    try:
        receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as error:
        fail(f"invalid static ORT receipt: {error}")
    if receipt.get("schema") != "mao.ort-static/1":
        fail("static ORT receipt schema must be mao.ort-static/1")
    if receipt.get("version") != args.ort_version:
        fail("static ORT version does not match MCU_ORT_VERSION")
    libraries = receipt.get("libraries")
    if not isinstance(libraries, list) or not libraries:
        fail("static ORT receipt must list static libraries")
    library_digests = []
    for relative in libraries:
        if not isinstance(relative, str) or Path(relative).is_absolute() or ".." in Path(relative).parts:
            fail("static ORT receipt contains an unsafe library path")
        path = root / relative
        if not path.is_file() or path.stat().st_size == 0:
            fail(f"static ORT library is missing: {relative}")
        if path.suffix.lower() in {".dll", ".dylib", ".so"}:
            fail(f"dynamic ORT library is forbidden in a single-DLL release: {relative}")
        library_digests.append(digest(path))
    canonical = hashlib.sha256("\n".join(f"{name}:{value}" for name, value in zip(libraries, library_digests)).encode()).hexdigest()
    if receipt.get("sha256", "").lower() != args.ort_sha256.lower() or canonical != args.ort_sha256.lower():
        fail("static ORT bundle SHA-256 does not match MCU_ORT_SHA256")
    providers = receipt.get("providers", [])
    if not isinstance(providers, list) or not all(isinstance(item, str) and item for item in providers):
        fail("static ORT provider list is invalid")
    return {
        "schema": "mao.ort-static/1",
        "version": args.ort_version,
        "sha256": args.ort_sha256.lower(),
        "modelSha256": args.model_sha256.lower(),
        "model": "mcu/V1.4/int8/model.onnx",
        "libraries": libraries,
        "providers": providers,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", required=True)
    parser.add_argument("--include", required=True)
    parser.add_argument("--model", required=True)
    parser.add_argument("--ort-version", required=True)
    parser.add_argument("--ort-sha256", required=True)
    parser.add_argument("--model-sha256", required=True)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    try:
        receipt = verify(args)
        rendered = json.dumps(receipt, sort_keys=True, separators=(",", ":"))
        if args.output:
            args.output.parent.mkdir(parents=True, exist_ok=True)
            args.output.write_text(rendered + "\n", encoding="utf-8")
        print(rendered)
        return 0
    except (OSError, ValueError, json.JSONDecodeError) as error:
        print(json.dumps({"ok": False, "error": str(error)}))
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
