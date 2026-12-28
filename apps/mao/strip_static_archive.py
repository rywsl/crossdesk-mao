"""Remove resource members from a Windows static archive before DLL linking."""
from __future__ import annotations

import argparse
import shutil
import subprocess
from pathlib import Path


def find_lib() -> str:
    direct = shutil.which("lib.exe") or shutil.which("lib")
    if direct:
        return direct
    vswhere = Path("C:/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe")
    if vswhere.is_file():
        result = subprocess.run(
            [
                str(vswhere),
                "-latest",
                "-products",
                "*",
                "-requires",
                "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                "-find",
                "VC/Tools/MSVC/**/bin/Hostx64/x64/lib.exe",
            ],
            check=True,
            capture_output=True,
            text=True,
        )
        candidates = [line.strip() for line in result.stdout.splitlines() if line.strip()]
        if candidates:
            return candidates[-1]
    raise SystemExit("MSVC lib.exe was not found")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    source = args.input.resolve()
    target = args.output.resolve()
    if not source.is_file():
        raise SystemExit(f"static archive is missing: {source}")
    lib = find_lib()
    listed = subprocess.run(
        [lib, "/nologo", "/list", str(source)],
        check=True,
        capture_output=True,
        text=True,
    ).stdout.splitlines()
    resources = [member.strip() for member in listed if member.strip().lower().endswith(".res")]
    target.parent.mkdir(parents=True, exist_ok=True)
    if not resources:
        shutil.copy2(source, target)
        return 0
    command = [lib, "/nologo", f"/out:{target}"]
    command.extend(f"/remove:{member}" for member in resources)
    command.append(str(source))
    subprocess.run(command, check=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
