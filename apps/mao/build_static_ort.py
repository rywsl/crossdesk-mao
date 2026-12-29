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
import os
import platform
import shutil
import subprocess
from pathlib import Path


ORT_VERSION = "1.20.1"
SUPPORTED_PROVIDERS = {
    "CPUExecutionProvider",
    "CUDAExecutionProvider",
    "ROCMExecutionProvider",
    "DmlExecutionProvider",
    "CoreMLExecutionProvider",
    "OpenVINOExecutionProvider",
    "DnnlExecutionProvider",
    "XNNPACKExecutionProvider",
}


def resolve_providers(value: str | None, system: str) -> list[str]:
    """Resolve a GPU-first provider order with an unconditional CPU fallback.

    ``AUTO`` selects DirectML on Windows, CoreML on macOS and CUDA/ROCm when
    their SDK environment is present on Linux. The closed MCU bundle remains
    the source of the actual provider implementation. This script only makes
    the ORT build receipt explicit and never silently claims a provider that
    was not requested.
    """
    raw = (value or "AUTO").strip()
    if not raw or raw.upper() == "AUTO":
        if system == "Windows":
            names = ["DmlExecutionProvider"]
        elif system == "Darwin":
            names = ["CoreMLExecutionProvider"]
        elif os.environ.get("CUDA_PATH") or os.environ.get("CUDA_HOME"):
            names = ["CUDAExecutionProvider"]
        elif os.environ.get("ROCM_PATH") or os.environ.get("HIP_PATH"):
            names = ["ROCMExecutionProvider"]
        else:
            names = []
    else:
        names = [item.strip() for item in raw.split(",") if item.strip()]
    aliases = {"DirectMLExecutionProvider": "DmlExecutionProvider", "DMLExecutionProvider": "DmlExecutionProvider"}
    normalized: list[str] = []
    for item in names + ["CPUExecutionProvider"]:
        item = aliases.get(item, item)
        if item not in SUPPORTED_PROVIDERS:
            raise SystemExit(f"unsupported ONNX Runtime execution provider: {item}")
        if item not in normalized:
            normalized.append(item)
    if normalized[-1] != "CPUExecutionProvider":
        normalized = [item for item in normalized if item != "CPUExecutionProvider"] + ["CPUExecutionProvider"]
    return normalized


def digest(path: Path) -> str:
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


def stage_dependency_archives(build: Path, install: Path, ignored_names: set[str]) -> None:
    """Copy static third-party archives needed by ORT's installed targets.

    ONNX Runtime installs its own archives but leaves ONNX, protobuf, RE2 and
    Abseil archives in the CMake build tree. MCU links the archives directly,
    so the release bundle must carry those transitive static inputs as well.
    The provider-shared import library is deliberately excluded.
    """
    install_lib = install / "lib"
    install_lib.mkdir(parents=True, exist_ok=True)
    # The output directory may be reused for an incremental build. Remove the
    # previous dependency staging tree first so stale archives from an earlier
    # CRT or compiler configuration cannot enter the next receipt.
    dependency_root = install_lib / "deps"
    if dependency_root.exists():
        shutil.rmtree(dependency_root)
    installed_names = {path.name.lower() for path in install_lib.rglob("*.lib")}
    staged_digests: set[str] = set()
    for path in sorted(build.rglob("*.lib")):
        if path.name.lower() in ignored_names or path.name.lower() in installed_names:
            continue
        checksum = digest(path)
        if checksum in staged_digests:
            continue
        staged_digests.add(checksum)
        target = install_lib / "deps" / f"{path.stem}-{checksum[:12]}{path.suffix.lower()}"
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)


def build_external_static_dependencies(build: Path, configuration: str, parallel: int) -> None:
    """Build external static targets that ORT does not pull into ALL_BUILD.

    ORT 1.20.1 can generate RE2 as a separate FetchContent project while the
    installed provider archive still references its symbols.  The top-level
    build may therefore finish without producing ``re2.lib`` or ``libre2.a``.
    Build that project explicitly when its build directory exists and has not
    produced an archive yet.  The resulting archive is collected by
    ``stage_dependency_archives`` and becomes part of the verified receipt.
    """
    re2_build = build / "_deps" / "re2-build"
    if not re2_build.is_dir():
        return
    if any(path.is_file() and path.suffix.lower() in {".a", ".lib"}
           for path in re2_build.rglob("*")):
        return
    cmake = shutil.which("cmake")
    if not cmake:
        raise SystemExit("cmake is required to build the external RE2 target")
    subprocess.run(
        [cmake, "--build", str(re2_build), "--config", configuration,
         "--parallel", str(parallel)],
        check=True,
    )


def load_reusable_receipt(output: Path) -> dict:
    receipt_path = output / "ort-static.json"
    if not receipt_path.is_file():
        raise SystemExit(f"reusable ORT receipt is missing: {receipt_path}")
    try:
        receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as error:
        raise SystemExit(f"invalid reusable ORT receipt: {error}") from error
    if receipt.get("schema") != "mao.ort-static/1":
        raise SystemExit("reusable ORT receipt has an unsupported schema")
    libraries = receipt.get("libraries")
    if not isinstance(libraries, list) or not libraries:
        raise SystemExit("reusable ORT receipt has no static libraries")
    digests = []
    for relative in libraries:
        if not isinstance(relative, str) or Path(relative).is_absolute() or ".." in Path(relative).parts:
            raise SystemExit(f"unsafe reusable ORT archive path: {relative}")
        path = output / relative
        if not path.is_file() or path.stat().st_size == 0:
            raise SystemExit(f"reusable ORT archive is missing: {relative}")
        if path.suffix.lower() in {".dll", ".dylib", ".so"}:
            raise SystemExit(f"reusable ORT bundle contains a dynamic archive: {relative}")
        digests.append(digest(path))
    canonical = hashlib.sha256(
        "\n".join(f"{name}:{value}" for name, value in zip(libraries, digests)).encode()
    ).hexdigest()
    if canonical != str(receipt.get("sha256", "")).lower():
        raise SystemExit("reusable ORT receipt SHA-256 does not match its archives")
    return receipt


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--version", default=ORT_VERSION)
    parser.add_argument("--arch", default=platform.machine().lower())
    parser.add_argument(
        "--parallel",
        type=int,
        default=max(1, min(8, os.cpu_count() or 1)),
        help="maximum parallel compile jobs (default: up to 8 jobs)",
    )
    parser.add_argument("--eigen-source", type=Path,
                        help="optional pre-fetched Eigen source directory for restricted networks")
    parser.add_argument(
        "--directml-root",
        type=Path,
        default=Path(os.environ["MCU_DIRECTML_ROOT"]) if os.environ.get("MCU_DIRECTML_ROOT") else None,
        help="custom DirectML SDK root containing include/DirectML.h and lib/DirectML.lib",
    )
    parser.add_argument(
        "--providers",
        default=os.environ.get("MCU_ORT_BUILD_PROVIDERS", "AUTO"),
        help="comma-separated ORT providers, or AUTO for GPU-first with CPU fallback",
    )
    parser.add_argument(
        "--reuse",
        action="store_true",
        help="reuse and verify an existing ort-static.json bundle without rebuilding",
    )
    args = parser.parse_args()
    if args.version != ORT_VERSION:
        raise SystemExit(f"unsupported ONNX Runtime version {args.version}, expected {ORT_VERSION}")
    if args.parallel < 1:
        raise SystemExit("--parallel must be at least 1")
    providers = resolve_providers(args.providers, platform.system())
    directml_root = args.directml_root.resolve() if args.directml_root else None
    if "DmlExecutionProvider" in providers and platform.system() == "Windows":
        if directml_root is None:
            raise SystemExit(
                "DmlExecutionProvider requires --directml-root or MCU_DIRECTML_ROOT "
                "for a reproducible static bundle"
            )
        if not (directml_root / "include" / "DirectML.h").is_file():
            raise SystemExit(f"DirectML SDK is missing include/DirectML.h: {directml_root}")
        if not (directml_root / "lib" / "DirectML.lib").is_file():
            raise SystemExit(f"DirectML SDK is missing lib/DirectML.lib: {directml_root}")
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    if args.reuse:
        print(json.dumps(load_reusable_receipt(output), sort_keys=True))
        return 0
    source = args.source.resolve()
    cmake_source = source / "cmake"
    if not (cmake_source / "CMakeLists.txt").is_file():
        raise SystemExit(f"ONNX Runtime source checkout is missing cmake/CMakeLists.txt: {source}")
    cmake = shutil.which("cmake")
    if not cmake and platform.system() == "Windows":
        for candidate in (
            Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "CMake" / "bin" / "cmake.exe",
            Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "CMake" / "bin" / "cmake.exe",
        ):
            if candidate.is_file():
                cmake = str(candidate)
                break
    if not cmake:
        raise SystemExit("cmake is required to build static ONNX Runtime")
    build = output / "cmake-build"
    install = output / "install"
    flags = [
        "-Donnxruntime_BUILD_SHARED_LIB=OFF",
        "-Donnxruntime_BUILD_UNIT_TESTS=OFF",
        "-Donnxruntime_ENABLE_TRAINING=OFF",
        "-Donnxruntime_ENABLE_TRAINING_OPS=OFF",
        "-Donnxruntime_ENABLE_TRAINING_TORCH_INTEROP=OFF",
        f"-Donnxruntime_USE_CUDA={'ON' if 'CUDAExecutionProvider' in providers else 'OFF'}",
        "-Donnxruntime_USE_TENSORRT=OFF",
        f"-Donnxruntime_USE_ROCM={'ON' if 'ROCMExecutionProvider' in providers else 'OFF'}",
        f"-Donnxruntime_USE_OPENVINO={'ON' if 'OpenVINOExecutionProvider' in providers else 'OFF'}",
        f"-Donnxruntime_USE_COREML={'ON' if 'CoreMLExecutionProvider' in providers else 'OFF'}",
        f"-Donnxruntime_USE_DNNL={'ON' if 'DnnlExecutionProvider' in providers else 'OFF'}",
        "-Donnxruntime_USE_NNAPI_BUILTIN=OFF",
        f"-Donnxruntime_USE_XNNPACK={'ON' if 'XNNPACKExecutionProvider' in providers else 'OFF'}",
        # CMake 4 removed compatibility with the very old minimum versions
        # declared by ONNX Runtime's vendored nlohmann_json package. This is a
        # no-op on the CMake 3 versions used by the hosted CI runners.
        "-DCMAKE_POLICY_VERSION_MINIMUM=3.5",
        # Do not accept a globally installed FlatBuffers package. ONNX Runtime
        # 1.20.1 generates schemas with FlatBuffers 23.5.26, and a host SDK
        # package with another ABI must not silently win the FetchContent
        # dependency resolution.
        "-DCMAKE_DISABLE_FIND_PACKAGE_flatbuffers=ON",
        "-DCMAKE_DISABLE_FIND_PACKAGE_Flatbuffers=ON",
        f"-DCMAKE_INSTALL_PREFIX={install}",
    ]
    if platform.system() == "Windows":
        flags += [
            f"-Donnxruntime_USE_DML={'ON' if 'DmlExecutionProvider' in providers else 'OFF'}",
            "-Donnxruntime_USE_WINML=OFF",
            "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded",
            "-DABSL_MSVC_STATIC_RUNTIME=ON",
            "-DONNX_USE_MSVC_STATIC_RUNTIME=ON",
            # ORT marks its CPU targets as warning-as-error. The pinned ORT
            # Eigen dependency emits C4702 under current MSVC, so suppress
            # that known third-party warning while retaining all other errors.
            # ORT's Windows mutex header also uses std::chrono without
            # including it directly. Force-include the standard header so the
            # external source checkout remains untouched.
            # Visual Studio's project-level /m parallelism does not parallelize
            # the many source files inside the provider target. /MP enables
            # source-level compilation while --parallel controls project-level
            # scheduling.
            # Limit per-project source-level fan-out. With several ORT targets
            # scheduled by --parallel, unbounded /MP can start dozens of cl.exe
            # processes and exhaust a 16 GB build host.
            "-DCMAKE_CXX_FLAGS=/MP8 /wd4127 /wd4702 /D_SILENCE_CXX23_DENORM_DEPRECATION_WARNING /FIchrono",
        ]
        if "DmlExecutionProvider" in providers:
            flags += [
                "-Donnxruntime_USE_CUSTOM_DIRECTML=ON",
                f"-Ddml_INCLUDE_DIR={directml_root / 'include'}",
                f"-Ddml_LIB_DIR={directml_root / 'lib'}",
            ]
    elif platform.system() == "Darwin":
        flags += ["-DCMAKE_OSX_DEPLOYMENT_TARGET=13.0", "-DCMAKE_OSX_ARCHITECTURES=" + ("arm64" if "arm" in args.arch else "x86_64")]
    else:
        flags += ["-DCMAKE_POSITION_INDEPENDENT_CODE=ON"]
    if args.eigen_source:
        eigen = args.eigen_source.resolve()
        if not (eigen / "Eigen").is_dir():
            raise SystemExit(f"Eigen source directory is missing Eigen/: {eigen}")
        flags += ["-Donnxruntime_USE_PREINSTALLED_EIGEN=ON", f"-Deigen_SOURCE_PATH={eigen}"]
    subprocess.run([cmake, "-S", str(cmake_source), "-B", str(build), *flags], check=True)
    # Static ONNX Runtime has no aggregate ``onnxruntime`` target. Its CPU
    # provider and internal libraries are separate installable targets, so
    # build the complete configured graph and collect every archive from the
    # install tree below.
    subprocess.run(
        [cmake, "--build", str(build), "--config", "Release", "--parallel", str(args.parallel)],
        check=True,
    )
    build_external_static_dependencies(build, "Release", args.parallel)
    subprocess.run([cmake, "--install", str(build), "--config", "Release"], check=True)
    # Only the install tree is a release input. CMake's build tree contains
    # intermediate archives and import libraries that can duplicate symbols or
    # accidentally reintroduce a shared-runtime dependency when consumers
    # link the receipt verbatim.
    ignored_provider_shared = {
        "onnxruntime_providers_shared.dll",
        "onnxruntime_providers_shared.lib",
    }
    stage_dependency_archives(build, install, ignored_provider_shared)
    provider_dependencies = []
    if "DmlExecutionProvider" in providers and platform.system() == "Windows":
        directml = directml_root / "lib" / "DirectML.lib"
        target = install / "lib" / "deps" / f"DirectML-{digest(directml)[:12]}.lib"
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(directml, target)
        provider_dependencies.append(target.relative_to(output).as_posix())
    libraries = [path.relative_to(output).as_posix() for path in install.rglob("*")
                 if path.is_file() and path.suffix.lower() in {".a", ".lib"}
                 and path.name.lower() not in ignored_provider_shared]
    libraries.sort()
    if not libraries:
        raise SystemExit("static ONNX Runtime build produced no .a or .lib archive")
    shared = [path.relative_to(output).as_posix() for path in install.rglob("*")
              if path.is_file() and path.suffix.lower() in {".dll", ".dylib", ".so"}
              and path.name.lower() not in ignored_provider_shared]
    if shared:
        raise SystemExit("static ONNX Runtime install contains shared libraries: " + ", ".join(shared))
    excluded = [path.relative_to(output).as_posix() for path in install.rglob("*")
                if path.is_file() and path.name.lower() in ignored_provider_shared]
    library_digests = [digest(output / library) for library in libraries]
    canonical = hashlib.sha256("\n".join(f"{name}:{value}" for name, value in zip(libraries, library_digests)).encode()).hexdigest()
    receipt = {
        "schema": "mao.ort-static/1",
        "version": args.version,
        "sha256": canonical,
        "libraries": libraries,
        "providers": providers,
        "flags": flags,
        "excludedArtifacts": excluded,
        "providerDependencies": provider_dependencies,
    }
    (output / "ort-static.json").write_text(json.dumps(receipt, sort_keys=True, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(receipt, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
