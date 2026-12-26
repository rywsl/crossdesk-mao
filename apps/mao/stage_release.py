"""Stage a CrossDesk host candidate and exact signing bytes.

This tool stages only. It never signs or uploads. A matching host can be built
locally on Windows, macOS or Linux, or a prebuilt host can be supplied with
``--binary`` from an xmake/CI build. Every platform emits the same manifest,
source-and-notices archive, digest and offline ``--self-test`` receipt.
"""
import argparse
import hashlib
import json
import platform as host_info
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SOURCES = [
    "LICENSE", "apps/mao/README.md", "apps/mao/host.cpp", "apps/mao/consent.h",
    "apps/mao/session.h", "apps/mao/window.h", "apps/mao/posix_desktop.cpp",
    "apps/mao/posix_desktop.h", "apps/mao/window_fixture.cpp", "apps/mao/verify.py",
    "apps/mao/stage_release.py", "libs/wire/src/remote_action.cpp",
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
    hidden = getattr(subprocess, "CREATE_NO_WINDOW", 0)
    if hidden:
        kwargs["creationflags"] = hidden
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


def artifact_name(platform_name):
    return "mao-crossdesk-host.exe" if platform_name == "win32" else "mao-crossdesk-host"


def dependency_receipt(binary, platform_name):
    if platform_name == "win32":
        objdump = shutil.which("objdump")
        if not objdump:
            return []
        imports = re.findall(r"DLL Name: ([^\r\n]+)", run(objdump, "-p", binary))
        require(imports and all(re.fullmatch(
            r"(?:api-ms-win-crt-[a-z0-9-]+|CRYPT32|GDI32|KERNEL32|SHELL32|USER32)\.dll",
            name, re.I) for name in imports), "Unexpected runtime dependency")
        return imports
    tool = shutil.which("otool" if platform_name == "darwin" else "ldd")
    if not tool:
        return []
    output = run(tool, "-L", binary) if platform_name == "darwin" else run(tool, binary)
    return [line.strip() for line in output.splitlines()[1:] if line.strip()]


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
    parser.add_argument("--binary", type=Path,
                        help="prebuilt host from a matching xmake/CI build")
    args = parser.parse_args()
    platform_name = args.platform or current_platform()
    arch = args.arch or current_arch()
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
    flags = []
    build_mode = "prebuilt"
    if supplied is None:
        require(platform_name == current_platform(), "Cross-platform staging requires --binary from the target host")
        require(platform_name == "win32", "Build the macOS/Linux host with xmake and pass --binary")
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
        target = stage / f"host/{platform_name}-{arch}/{artifact_name(platform_name)}"
        target.parent.mkdir(parents=True)
        if supplied:
            shutil.copyfile(supplied, target)
        else:
            flags = ["-std=c++17", "-O1", "-static", "-Wl,--no-insert-timestamp",
                     "-Ibuild/mao/include", "-Ilibs/wire/include", "apps/mao/host.cpp",
                     "libs/wire/src/remote_action.cpp", "-lcrypt32", "-lgdi32", "-luser32", "-lshell32"]
            run(compiler, *flags, "-o", target, cwd=source)
        preflight = json.loads(run(target, "--self-test"))
        require(preflight == {"component": "host", "protocol": PROTOCOL, "probe": 1, "input": False},
                "Self-test failed")
        dependencies = dependency_receipt(target, platform_name)
        receipts = {"source": commit, "platform": platform_name, "arch": arch, "buildMode": build_mode,
                    "compiler": run(compiler, "-dumpfullversion") if compiler else None, "flags": flags,
                    "dependencies": dependencies, "headerDigest": digest(source / JSON_HEADER)
                    if (source / JSON_HEADER).is_file() else None, "preflight": preflight}
        (source / "build.json").write_text(json.dumps(receipts, indent=2), encoding="utf8")
        manifest = {"component": "host", "platform": platform_name, "arch": arch, "version": args.version,
                    "source": commit, "protocol": PROTOCOL, "size": target.stat().st_size,
                    "digest": digest(target), "channel": channel}
        (stage / "manifest.unsigned.json").write_bytes(
            json.dumps(manifest, sort_keys=True, separators=(",", ":")).encode())
        with zipfile.ZipFile(stage / "source-and-notices.zip", "x", zipfile.ZIP_DEFLATED) as archive:
            for item in sorted(source.rglob("*")):
                if item.is_file():
                    archive.write(item, item.relative_to(source))
        shutil.rmtree(source)
        stage.rename(destination)
    print(destination)


if __name__ == "__main__":
    main()
