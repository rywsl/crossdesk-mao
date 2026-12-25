"""Stage a local Windows candidate and exact signing bytes without any signing key or upload."""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import tempfile
import zipfile
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SOURCES = [
    "LICENSE", "apps/mao/README.md", "apps/mao/host.cpp", "apps/mao/consent.h",
    "apps/mao/session.h", "apps/mao/window.h", "apps/mao/window_fixture.cpp",
    "apps/mao/verify.py", "apps/mao/stage_release.py", "libs/wire/src/remote_action.cpp",
    *["libs/wire/include/" + name + ".h" for name in [
        "display_resolution", "display_resolution_preferences", "remote_action",
        "remote_cursor_shape", "video_frame_rates",
    ]],
]
JSON_HEADER = "build/mao/include/nlohmann/json.hpp"


def run(*args, cwd=ROOT):
    return subprocess.run(args, cwd=cwd, capture_output=True, check=True, timeout=180,
                          creationflags=subprocess.CREATE_NO_WINDOW).stdout.decode("utf8").strip()


def digest(path):
    return "sha256:" + hashlib.sha256(path.read_bytes()).hexdigest()


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--version", required=True)
    parser.add_argument("--sequence", type=int, required=True)
    parser.add_argument("--expires", required=True)
    parser.add_argument("--fallback")
    args = parser.parse_args()
    require(os.name == "nt", "Windows host required")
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
    compiler = Path(shutil.which("g++") or "").resolve(strict=True)
    require(run(compiler, "-dumpmachine") == "x86_64-w64-mingw32", "Use x64 MinGW")
    licenses = compiler.parents[1] / "licenses"
    require(digest(ROOT / JSON_HEADER) == "sha256:9bea4c8066ef4a1c206b2be5a36302f8926f7fdc6087af5d20b417d0cf103ea6",
            "Expected the approved nlohmann_json 3.11.3 single header")
    destination = args.destination.resolve() / args.version
    require(not destination.exists(), "Version already staged")
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination.parent) as tmp:
        stage = Path(tmp)
        source = stage / "source-and-notices"
        for name in [*SOURCES, JSON_HEADER]:
            location = source / name
            location.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / name, location)
        for name in ["gcc", "mingw-w64", "winpthreads"]:
            shutil.copytree(licenses / name, source / "licenses" / name)
        (source / "licenses/nlohmann.txt").write_text(
            "JSON for Modern C++ 3.11.3\nCopyright (c) 2013-2023 Niels Lohmann\nMIT License\n\n"
            "Permission is hereby granted, free of charge, to any person obtaining a copy "
            "of this software and associated documentation files (the \"Software\"), to deal "
            "in the Software without restriction, including without limitation the rights "
            "to use, copy, modify, merge, publish, distribute, sublicense, and/or sell "
            "copies of the Software, and to permit persons to whom the Software is "
            "furnished to do so, subject to the following conditions:\n\n"
            "The above copyright notice and this permission notice shall be included in all "
            "copies or substantial portions of the Software.\n\n"
            "THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR "
            "IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, "
            "FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE "
            "AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER "
            "LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, "
            "OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.\n",
            encoding="utf8")
        target = stage / "host/windows-x64/mao-crossdesk-host.exe"
        target.parent.mkdir(parents=True)
        flags = ["-std=c++17", "-O1", "-static", "-Wl,--no-insert-timestamp",
                 "-Ibuild/mao/include", "-Ilibs/wire/include", "apps/mao/host.cpp",
                 "libs/wire/src/remote_action.cpp", "-lcrypt32", "-lgdi32", "-luser32", "-lshell32"]
        run(compiler, *flags, "-o", target, cwd=source)
        preflight = json.loads(run(target, "--self-test"))
        require(preflight == {"component": "host", "protocol": "mao.crossdesk.local/1",
                              "probe": 1, "input": False}, "Self-test failed")
        imports = re.findall(r"DLL Name: ([^\r\n]+)", run("objdump", "-p", target))
        require(imports and all(re.fullmatch(r"(?:api-ms-win-crt-[a-z0-9-]+|CRYPT32|GDI32|KERNEL32|SHELL32|USER32)\.dll",
                                             name, re.I) for name in imports), "Unexpected runtime dependency")
        receipts = {"source": commit, "compiler": run(compiler, "-dumpfullversion"), "flags": flags,
                    "dependencies": imports, "headerDigest": digest(source / JSON_HEADER), "preflight": preflight}
        (source / "build.json").write_text(json.dumps(receipts, indent=2), encoding="utf8")
        manifest = {"component": "host", "platform": "win32", "arch": "x64", "version": args.version,
                    "source": commit, "protocol": preflight["protocol"], "size": target.stat().st_size,
                    "digest": digest(target), "channel": channel}
        (stage / "manifest.unsigned.json").write_bytes(json.dumps(manifest, sort_keys=True, separators=(",", ":")).encode())
        with zipfile.ZipFile(stage / "source-and-notices.zip", "x", zipfile.ZIP_DEFLATED) as archive:
            for item in sorted(source.rglob("*")):
                if item.is_file():
                    archive.write(item, item.relative_to(source))
        shutil.rmtree(source)
        # The staging directory is on the same volume. Never replace a published version.
        stage.rename(destination)
    print(destination)


if __name__ == "__main__":
    main()
