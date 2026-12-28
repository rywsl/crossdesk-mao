"""Build a static ONNX Runtime bundle for the single-DLL MAO release.

This entry point never enables a shared ONNX Runtime target. It emits the
``ort-static.json`` receipt consumed by ``verify_static_runtime.py``. The
source checkout and resulting archive remain external inputs because ORT is
not vendored in CrossDesk.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import platform
import shutil
import subprocess
from pathlib import Path


ORT_VERSION = "1.20.1"


def digest(path: Path) -> str:
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--version", default=ORT_VERSION)
    parser.add_argument("--arch", default=platform.machine().lower())
    args = parser.parse_args()
    if args.version != ORT_VERSION:
        raise SystemExit(f"unsupported ONNX Runtime version {args.version}, expected {ORT_VERSION}")
    source = args.source.resolve()
    output = args.output.resolve()
    if not (source / "CMakeLists.txt").is_file():
        raise SystemExit(f"ONNX Runtime source checkout is missing CMakeLists.txt: {source}")
    cmake = shutil.which("cmake")
    if not cmake:
        raise SystemExit("cmake is required to build static ONNX Runtime")
    build = output / "cmake-build"
    install = output / "install"
    output.mkdir(parents=True, exist_ok=True)
    flags = [
        "-Donnxruntime_BUILD_SHARED_LIB=OFF",
        "-Donnxruntime_BUILD_UNIT_TESTS=OFF",
        "-Donnxruntime_ENABLE_TRAINING=OFF",
        "-Donnxruntime_ENABLE_TRAINING_OPS=OFF",
        "-Donnxruntime_ENABLE_TRAINING_TORCH_INTEROP=OFF",
        "-Donnxruntime_USE_CUDA=OFF",
        "-Donnxruntime_USE_TENSORRT=OFF",
        "-Donnxruntime_USE_ROCM=OFF",
        "-Donnxruntime_USE_OPENVINO=OFF",
        "-Donnxruntime_USE_COREML=OFF",
        "-Donnxruntime_USE_DNNL=OFF",
        "-Donnxruntime_USE_NNAPI_BUILTIN=OFF",
        "-Donnxruntime_USE_XNNPACK=OFF",
        f"-DCMAKE_INSTALL_PREFIX={install}",
    ]
    if platform.system() == "Windows":
        flags += ["-Donnxruntime_USE_DML=OFF", "-Donnxruntime_USE_WINML=OFF", "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded"]
    elif platform.system() == "Darwin":
        flags += ["-DCMAKE_OSX_DEPLOYMENT_TARGET=13.0", "-DCMAKE_OSX_ARCHITECTURES=" + ("arm64" if "arm" in args.arch else "x86_64")]
    else:
        flags += ["-DCMAKE_POSITION_INDEPENDENT_CODE=ON"]
    subprocess.run([cmake, "-S", str(source), "-B", str(build), *flags], check=True)
    subprocess.run([cmake, "--build", str(build), "--config", "Release", "--target", "onnxruntime", "-j"], check=True)
    subprocess.run([cmake, "--install", str(build), "--config", "Release"], check=True)
    # Only the install tree is a release input. CMake's build tree contains
    # intermediate archives and import libraries that can duplicate symbols or
    # accidentally reintroduce a shared-runtime dependency when consumers
    # link the receipt verbatim.
    libraries = [path.relative_to(output).as_posix() for path in install.rglob("*")
                 if path.is_file() and path.suffix.lower() in {".a", ".lib"}]
    libraries.sort()
    if not libraries:
        raise SystemExit("static ONNX Runtime build produced no .a or .lib archive")
    shared = [path.relative_to(output).as_posix() for path in install.rglob("*")
              if path.is_file() and path.suffix.lower() in {".dll", ".dylib", ".so"}]
    if shared:
        raise SystemExit("static ONNX Runtime install contains shared libraries: " + ", ".join(shared))
    library_digests = [digest(output / library) for library in libraries]
    canonical = hashlib.sha256("\n".join(f"{name}:{value}" for name, value in zip(libraries, library_digests)).encode()).hexdigest()
    receipt = {
        "schema": "mao.ort-static/1",
        "version": args.version,
        "sha256": canonical,
        "libraries": libraries,
        "providers": ["CPUExecutionProvider"],
        "flags": flags,
    }
    (output / "ort-static.json").write_text(json.dumps(receipt, sort_keys=True, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(receipt, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
