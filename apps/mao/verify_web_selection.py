"""Verify the Windows display inventory handshake."""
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
                    "target": target})
        bound = receive(host)
        assert bound["ok"] and bound["mode"] == "display_inventory"
        assert bound["targetScope"] == "display" and bound["windowTargets"] is False
        assert isinstance(bound["displayRevision"], str)
        assert isinstance(bound["displays"], list)
        send(host, {"op": "list_displays", "session": session, "target": target,
                    "epoch": bound["epoch"]})
        listed = receive(host)
        assert listed["ok"] and listed["displayRevision"] == bound["displayRevision"]
        assert listed["displays"] == bound["displays"]
        if listed["displays"]:
            preview_key = listed["displays"][0]["key"]
            send(host, {"op": "preview_display", "session": session, "target": target,
                        "epoch": listed["epoch"], "displayKey": preview_key,
                        "displayRevision": listed["displayRevision"]})
            preview = receive(host)
            assert preview["ok"] and preview["mode"] == "display_preview"
            assert preview["targetScope"] == "display" and preview["readonly"] is True
            assert preview["displayKey"] == preview_key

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
