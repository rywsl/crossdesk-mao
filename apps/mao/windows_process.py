"""Windows child-process policy used by MAO verification tools.

The MAO host and its fixtures are console-subsystem binaries.  Test and
staging code must run them without creating a transient Windows console
window.  Keeping the flag in one module makes accidental regressions easier
to detect and avoids platform-specific branches at every call site.
"""
from __future__ import annotations

import os
import subprocess


WINDOWLESS_SUBPROCESS_KWARGS = (
    {"creationflags": subprocess.CREATE_NO_WINDOW} if os.name == "nt" else {}
)


def hidden_process_kwargs() -> dict[str, int]:
    """Return subprocess keyword arguments that suppress Windows consoles."""

    return dict(WINDOWLESS_SUBPROCESS_KWARGS)
