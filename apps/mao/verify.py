"""Verify MAO local IPC against a dedicated window on Windows."""
import base64
import ctypes
import json
import secrets
import subprocess
import sys
import time
from pathlib import Path

from windows_process import WINDOWLESS_SUBPROCESS_KWARGS

host_path, fixture_path = sys.argv[1:]
ui = ctypes.windll.user32
ui.GetForegroundWindow.restype = ctypes.c_void_p
ui.PostMessageW.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_size_t, ctypes.c_ssize_t]
hidden = WINDOWLESS_SUBPROCESS_KWARGS
fixture = subprocess.Popen([fixture_path], stdout=subprocess.PIPE, text=True, **hidden)
hwnd, pid, created = fixture.stdout.readline().strip().split()
assert int(pid) == fixture.pid
target = {"target": "test", "session": secrets.token_hex(24)}
window = {"hwnd": int(hwnd), "pid": int(pid), "created": created}
release = Path(host_path).with_name("mao-crossdesk-host.exe")
assert subprocess.run([host_path, "--self-test"], capture_output=True, timeout=5, **hidden).returncode == 2
if release.is_file() and release.resolve() != Path(host_path).resolve():
    check = subprocess.run([str(release), "--self-test"], capture_output=True, timeout=5, **hidden)
    assert check.returncode == 0 and json.loads(check.stdout) == {
        "component": "host", "protocol": "mao.crossdesk.local/1", "probe": 1, "input": False,
    }
    attempt = subprocess.run([str(release)], input=json.dumps({**target, "op":"bind",
        "protocol":"mao.crossdesk.local/1", "window":window})+"\n", text=True, capture_output=True, timeout=3, **hidden)
    assert attempt.returncode == 1 and json.loads(attempt.stdout)["error"] == "display_selection_unsupported"
    bind = {**target, "op":"bind", "protocol":"mao.crossdesk.local/1", "targetScope":"window",
            "readonly":True, "window":window, "structure":True}
    for invalid, error in [
        ({"agent":True}, "window_read_only"),
        ({"readonly":False}, "window_read_only"),
        ({"window":{**window, "created":str(int(created)+1)}}, "window_changed"),
    ]:
        attempt = subprocess.run([str(release)], input=json.dumps({**bind, **invalid})+"\n",
                                 text=True, capture_output=True, timeout=5, **hidden)
        assert attempt.returncode == 1 and json.loads(attempt.stdout)["error"] == error
    requests = [bind, {"op":"capture", "structure":True}, {"op":"grant", "actor":"human", "frame":1},
                {"op":"input"}, {"op":"capture", "window":window}, {"op":"pause"},
                {"op":"capture"}, {"op":"revoke", "epoch":2}]
    stream = "".join(json.dumps({**target, "epoch":1, **message})+"\n" for message in requests)
    check = subprocess.run([str(release)], input=stream, text=True, capture_output=True, timeout=8, **hidden)
    assert check.returncode == 0
    hello, frame, grant, command, swap, pause, stale, final = map(json.loads, check.stdout.splitlines())
    assert hello["readonly"] and hello["mode"] == "watch" and hello["targetScope"] == "window"
    assert frame["writer"] == "" and (frame["width"], frame["height"]) == (320, 160)
    assert frame["elements"] == [{"role":"button", "box":[20,50,100,78], "enabled":True}]
    assert base64.b64decode(frame["pixels"])[:3] == bytes([201,99,18])
    assert grant["error"] == command["error"] == "window_read_only"
    assert swap["error"] == "binding_changed" and stale["error"] == "stale_epoch"
    assert pause["epoch"] == 2 and final["released"] and final["epoch"] == 3
foreground = ui.GetForegroundWindow()
class Point(ctypes.Structure):
    _fields_ = [("x", ctypes.c_long), ("y", ctypes.c_long)]
def pointer():
    position = Point()
    assert ui.GetCursorPos(ctypes.byref(position))
    return position.x, position.y
before = pointer()
clipboard = ui.GetClipboardSequenceNumber()
host = subprocess.Popen([host_path], stdin=subprocess.PIPE, stdout=subprocess.PIPE, **hidden,
                        text=True, encoding="utf-8")
epoch = 1
provider_catalog = {"applicationId": "editor", "revision": "r1", "generation": "g1", "tools": [
    {"name": "editor.inspect", "description": "Inspect the editor", "inputSchema": {}, "effect": "read"},
]}

def call(op, ok=True, **options):
    global epoch
    message = {**target, "op":op, "epoch":epoch, **options}
    host.stdin.write(json.dumps(message) + "\n")
    host.stdin.flush()
    while True:
        reply = json.loads(host.stdout.readline())
        if reply.get("type") != "application_provider.request":
            break
        assert reply.get("requestId") and reply.get("op") in {"application.catalog", "application.call"}
        response = {"type": "application_provider.response", "requestId": reply["requestId"], "ok": True}
        if reply["op"] == "application.catalog" and reply.get("applicationId") == "editor":
            response["result"] = provider_catalog
        elif reply["op"] == "application.call" and reply.get("applicationId") == "editor" \
                and reply.get("tool") == "editor.inspect" and reply.get("applicationRevision") == "r1" \
                and reply.get("applicationGeneration") == "g1":
            response["result"] = {"structuredContent": {"ok": True}}
        else:
            response = {"type": "application_provider.response", "requestId": reply["requestId"],
                        "ok": False, "error": "application_not_registered"}
        host.stdin.write(json.dumps(response) + "\n")
        host.stdin.flush()
    assert reply["ok"] == ok, (op, reply.get("error"))
    epoch = reply.get("epoch", epoch)
    return reply

try:
    assert call("bind", protocol="mao.crossdesk.local/1", window=window, agent=True, human=True)["mode"] == "watch"
    catalog = call("application.catalog", applicationId="editor")
    assert catalog["applicationId"] == "editor" and catalog["revision"] == "r1"
    assert catalog["generation"] == "g1" and catalog["tools"][0]["name"] == "editor.inspect"
    assert call("application.catalog", False, applicationId="unknown")["error"] == "application_not_registered"
    assert call("application.call", False, applicationId="editor", tool="unknown", input={},
                applicationRevision="r1", applicationGeneration="g1")["error"] == "application_tool_not_registered"
    assert call("application.call", False, applicationId="editor", tool="editor.inspect", input={},
                applicationRevision="stale", applicationGeneration="g1")["error"] == "stale_application_revision"
    assert call("application.call", applicationId="editor", tool="editor.inspect", input={},
                applicationRevision="r1", applicationGeneration="g1")["result"] == {"structuredContent": {"ok": True}}
    competing = subprocess.run([host_path], input=json.dumps({
        "op":"bind","protocol":"mao.crossdesk.local/1","window":window,"session":secrets.token_hex(24),
        "target":"different-machine","agent":True,"human":True})+"\n", text=True, capture_output=True, timeout=3, **hidden)
    assert competing.returncode == 1 and json.loads(competing.stdout)["error"] == "window_in_use"
    assert call("capture", False, target="other")["error"] == "binding_changed"
    assert "elements" not in call("capture")
    first = call("capture", structure=True)
    assert first["elements"] == [{"role":"button", "box":[20,50,100,78], "enabled":True}], first["elements"]
    assert "private" not in json.dumps(first["elements"])
    for _ in range(20):
        stable = call("capture", structure=True)
        assert stable["pixels"] == first["pixels"] and stable["elements"] == first["elements"]
        first = stable
    assert (first["width"],first["height"]) == (320,160), (first["width"],first["height"])
    assert base64.b64decode(first["pixels"])[:3] == bytes([201,99,18]), base64.b64decode(first["pixels"])[:12]
    text = {"type":13, "text":"中文"}
    key = {"type":1, "keyboard":{"key_value":16, "flag":0}}
    mouse = {"type":0, "mouse":{"flag":1, "x":0.5, "y":0.5, "s":0}}
    call("input", False, actor="agent", packet=text, seq=1, frame=first["frame"])
    call("grant", actor="agent", frame=first["frame"])
    frame = call("capture")["frame"]
    call("input", False, actor="human", packet=text, seq=1, frame=frame)
    call("input", False, actor="agent", packet={"type":6}, seq=1, frame=frame)
    call("input", actor="agent", packet=text, seq=1, frame=frame)
    call("input", False, actor="agent", packet=text, seq=1, frame=frame)
    second = call("capture")
    assert base64.b64decode(second["pixels"])[:3] == bytes([34,150,120])
    call("input", False, actor="agent", packet=key, seq=2, frame=frame)
    call("input", actor="agent", packet=key, seq=2, frame=second["frame"])
    old = epoch
    call("pause")
    call("input", False, actor="agent", packet=text, seq=3, epoch=old, frame=second["frame"])
    call("grant", False, actor="human", frame=second["frame"])
    call("grant", actor="human", frame=call("capture")["frame"])
    call("input", actor="human", packet=mouse, seq=1, frame=call("capture")["frame"])
    time.sleep(5.3)
    call("heartbeat", False, actor="human", seq=2)
    assert call("capture")["writer"] == ""
    # Emulate the loss of the original HWND property even with a matching PID and thread.
    ui.RemovePropW.argtypes = [ctypes.c_void_p, ctypes.c_wchar_p]
    ui.RemovePropW.restype = ctypes.c_void_p
    assert ui.RemovePropW(int(hwnd), "MAO.CrossDesk.Window." + str(host.pid))
    call("capture", False)
    call("revoke")
    assert host.wait(timeout=3) == 0
    rebound = subprocess.run([host_path], input=json.dumps({**target,"op":"bind",
        "protocol":"mao.crossdesk.local/1","window":window})+"\n", text=True, capture_output=True, timeout=3, **hidden)
    assert rebound.returncode == 0 and json.loads(rebound.stdout)["mode"] == "watch"
    assert ui.GetForegroundWindow() == foreground
    assert pointer() == before
    assert ui.GetClipboardSequenceNumber() == clipboard
    assert ui.PostMessageW(int(hwnd), 0x10, 0, 0)
    assert fixture.wait(timeout=3) == 0
    assert fixture.stdout.readline().strip() == "1 2 2"
    print("PASS window capture, CrossDesk wire, Chinese text, epoch, replay, timeout, release, foreground, cursor, clipboard")
finally:
    host.stdin.close()
    if host.poll() is None:
        host.kill()
        host.wait()
    if fixture.poll() is None:
        fixture.kill()
        fixture.wait()

# A semantic configuration action has no HWND or arbitrary Windows message
# on the wire. Use a second isolated fixture with a real auto-checkbox.
fixture = subprocess.Popen([fixture_path, "--checkbox"], stdout=subprocess.PIPE, text=True, **hidden)
hwnd, pid, created = fixture.stdout.readline().strip().split()
assert int(pid) == fixture.pid
window = {"hwnd": int(hwnd), "pid": int(pid), "created": created}
host = subprocess.Popen([host_path], stdin=subprocess.PIPE, stdout=subprocess.PIPE, **hidden,
                        text=True, encoding="utf-8")
epoch = 1
target = {"target": "settings", "session": secrets.token_hex(24)}
try:
    call("bind", protocol="mao.crossdesk.local/1", window=window, agent=True, human=True)
    box = [20, 96, 140, 120]
    controls = lambda: call("capture", structure=True, checkboxes=True)
    assert all("checked" not in item for item in call("capture", structure=True)["elements"])
    first = controls()
    toggle = {"role":"checkbox", "box":box, "enabled":True, "checked":False}
    assert toggle in first["elements"] and "private" not in json.dumps(first["elements"])
    call("enable_checkbox", False, actor="agent", seq=1, frame=first["frame"], box=box)
    call("grant", actor="agent", frame=first["frame"])
    fresh = controls()
    call("enable_checkbox", False, actor="agent", seq=1, frame=fresh["frame"], box=[20,50,100,78])
    assert toggle in controls()["elements"]
    current = controls()
    assert call("enable_checkbox", actor="agent", seq=2, frame=current["frame"], box=box)["status"] == "checked"
    call("enable_checkbox", False, actor="agent", seq=2, frame=current["frame"], box=box)
    current = controls()
    assert {**toggle,"checked":True} in current["elements"]
    call("enable_checkbox", False, actor="agent", seq=3, frame=current["frame"], box=box)
    assert {**toggle,"checked":True} in controls()["elements"]
    call("pause")
    call("grant", actor="human", frame=controls()["frame"])
    call("enable_checkbox", False, actor="human", seq=1, frame=controls()["frame"], box=box)
    call("revoke")
    assert host.wait(timeout=3) == 0
    assert ui.GetForegroundWindow() == foreground and pointer() == before
    assert ui.GetClipboardSequenceNumber() == clipboard
    print("PASS scoped checkbox, read-back, duplicate and stale input, writer role and foreground")
finally:
    host.stdin.close()
    if host.poll() is None:
        host.kill()
        host.wait()
    if fixture.poll() is None:
        fixture.kill()
        fixture.wait()
