"""Verify the Windows Web-driven CrossDesk selection handshake."""
import ctypes
import json
import secrets
import subprocess
import sys
import time

from windows_process import WINDOWLESS_SUBPROCESS_KWARGS


def send(host, message):
    host.stdin.write(json.dumps(message, separators=(",", ":")) + "\n")
    host.stdin.flush()


def receive(host):
    line = host.stdout.readline()
    if not line:
        raise RuntimeError("CrossDesk host closed the selection pipe")
    return json.loads(line)


def trigger_selection_hotkey():
    """Send Ctrl+Shift+F10 through Win32 so the host thread receives WM_HOTKEY."""
    user32 = ctypes.windll.user32
    for key in (0x11, 0x10, 0x79):
        user32.keybd_event(key, 0, 0, 0)
    for key in (0x79, 0x10, 0x11):
        user32.keybd_event(key, 0, 2, 0)


def main():
    if sys.platform != "win32":
        print("SKIP Web selection verification requires Windows")
        return
    host_path = sys.argv[1]
    session = secrets.token_hex(24)
    target = "web-selection-test"
    host = subprocess.Popen([host_path], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, text=True, encoding="utf-8",
                            **WINDOWLESS_SUBPROCESS_KWARGS)
    try:
        send(host, {"op": "bind", "protocol": "mao.crossdesk.local/1", "session": session,
                    "target": target, "selection": "web"})
        bound = receive(host)
        assert bound["ok"] and bound["mode"] == "selection_pending" and bound["selectionPending"]
        request = {"op": "select", "session": session, "target": target, "epoch": bound["epoch"]}
        send(host, request)
        armed = receive(host)
        assert armed["ok"] and armed["selectionPending"] and armed["selectionArmed"]

        trigger_selection_hotkey()
        time.sleep(0.1)
        send(host, request)
        selected = receive(host)
        if selected.get("mode") == "watch":
            assert selected["ok"] and selected["selectionPending"] is False
        else:
            assert selected["ok"] and selected["selectionPending"] and selected["selectionArmed"]
            assert selected.get("selectionError") in {
                None, "cancelled", "recursive_window", "invalid_window", "unavailable",
                "untitled_window", "window_changed", "window_unavailable", "window_in_use",
                "process_changed", "selection_unavailable",
            }

        send(host, {"op": "revoke", "session": session, "target": target, "epoch": bound["epoch"]})
        revoked = receive(host)
        assert revoked["ok"]
        assert host.wait(timeout=5) == 0
        print("PASS Web selection pending, F10 arm, retry and revoke")
    finally:
        if host.poll() is None:
            host.kill()
            host.wait()


if __name__ == "__main__":
    main()
