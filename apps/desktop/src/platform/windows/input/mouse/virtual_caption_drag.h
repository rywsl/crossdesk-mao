// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "virtual_launch.h"
#include "../../virtual_display/vdd_display.h"

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace crossdesk::caption_drag {

inline bool DragBar(std::wstring_view name) {
  return name == L"DRAG_BAR_WINDOW_CLASS";
}

// Terminal's root reports HTCAPTION even over its client area and tabs.
// Only the dedicated WinUI drag child can start a Terminal move.
inline bool Caption(bool terminal, bool root, std::wstring_view hit_class,
                    LRESULT code, bool over_buttons) {
  if (code != HTCAPTION || over_buttons) return false;
  return terminal ? !root && DragBar(hit_class) : root;
}

inline bool Fits(RECT bounds, RECT work, RECT window) {
  return virtual_launch::Contains(bounds, work) && virtual_launch::Contains(bounds, window) &&
         std::int64_t(window.right) - window.left <= std::int64_t(work.right) - work.left &&
         std::int64_t(window.bottom) - window.top <= std::int64_t(work.bottom) - work.top;
}

// Derive each position from the original grab, including after hitting an edge.
// Never resize an oversized or maximized window to make a move possible.
inline POINT Destination(RECT work, RECT original, POINT grab, POINT point) {
  auto axis = [](LONG lo, LONG hi, LONG start, LONG end, LONG down, LONG current) {
    return static_cast<LONG>(std::clamp<std::int64_t>(std::int64_t(start) + current - down,
                                                    lo, std::int64_t(hi) - end + start));
  };
  return {axis(work.left, work.right, original.left, original.right, grab.x, point.x),
          axis(work.top, work.bottom, original.top, original.bottom, grab.y, point.y)};
}

struct Target {
  HWND window{}, root{};
  HMONITOR monitor{};
  RECT bounds{}, work{}, original{};
  POINT grab{};
};

struct Windows {
  virtual_launch::Identity hit, app;
  shell_launch::detail::Handle process;
  std::wstring device;
  std::string key;
  LUID adapter{};

  static virtual_launch::Identity Identify(HWND window) {
    virtual_launch::Identity id;
    id.window = window;
    id.thread = GetWindowThreadProcessId(window, &id.pid);
    id.atom = GetClassLongPtrW(window, GCW_ATOM);
    return id;
  }

  bool Bind(Target& t) {
    if (WindowFromPhysicalPoint(t.grab) != t.window ||
        MonitorFromPoint(t.grab, MONITOR_DEFAULTTONULL) != t.monitor) return false;
    wchar_t name[128]{}, frame[128]{};
    if (!GetClassNameW(t.window, name, ARRAYSIZE(name)) ||
        !GetClassNameW(t.root, frame, ARRAYSIZE(frame))) return false;
    const bool terminal = !std::wcscmp(frame, L"CASCADIA_HOSTING_WINDOW_CLASS");
    if ((terminal && (t.window == t.root || !DragBar(name))) ||
        (!terminal && t.window != t.root)) return false;
    hit = Identify(t.window);
    app = Identify(t.root);
    DWORD shell_pid = 0;
    if (!GetWindowThreadProcessId(GetShellWindow(), &shell_pid) || !app.pid ||
        app.pid == GetCurrentProcessId() || app.pid == shell_pid || hit.pid != app.pid ||
        !hit.Current() || !app.Current()) return false;
    process.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, app.pid));
    // SameLogin also rejects elevated tokens on either side.
    if (!process || !virtual_launch::SameLogin(process.get()) ||
        (terminal && !virtual_launch::IsTerminal(t.root, process.get()))) return false;

    if (t.grab.x != static_cast<SHORT>(t.grab.x) || t.grab.y != static_cast<SHORT>(t.grab.y))
      return false;
    DWORD_PTR code{};
    if (!SendMessageTimeoutW(t.window, WM_NCHITTEST, 0, MAKELPARAM(t.grab.x, t.grab.y),
                             SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT, 30, &code))
      return false;
    RECT buttons{};
    bool over_buttons = false;
    if (!GetWindowRect(t.root, &t.original)) return false;
    if (SUCCEEDED(DwmGetWindowAttribute(t.root, DWMWA_CAPTION_BUTTON_BOUNDS,
                                        &buttons, sizeof(buttons)))) {
      OffsetRect(&buttons, t.original.left, t.original.top);
      over_buttons = PtInRect(&buttons, t.grab) != FALSE;
    }
    if (!Caption(terminal, t.window == t.root, name, static_cast<LRESULT>(code), over_buttons))
      return false;
    MONITORINFOEXW output{};
    output.cbSize = sizeof(output);
    if (!GetMonitorInfoW(t.monitor, &output) || !EqualRect(&output.rcMonitor, &t.bounds))
      return false;
    t.work = output.rcWork;
    device = output.szDevice;
    return WindowFromPhysicalPoint(t.grab) == t.window;
  }

  bool Current(const Target& t) {
    MONITORINFOEXW output{};
    output.cbSize = sizeof(output);
    if (!GetMonitorInfoW(t.monitor, &output) || device != output.szDevice ||
        !EqualRect(&output.rcMonitor, &t.bounds) || !EqualRect(&output.rcWork, &t.work))
      return false;
    // A recycled DISPLAYn or a cloned output must not inherit this gesture.
    if (key.empty()) {
      key = ManagedVddKey(device, &adapter);
      if (key.empty()) return false;
    } else {
      LUID current{};
      if (ManagedVddKey(device, &current) != key || current.LowPart != adapter.LowPart ||
          current.HighPart != adapter.HighPart) return false;
    }
    WINDOWINFO info{sizeof(info)};
    GUITHREADINFO gui{sizeof(gui)};
    return WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT && hit.Current() &&
           app.Current() && GetAncestor(t.window, GA_ROOT) == t.root &&
           IsWindowVisible(t.window) && IsWindowEnabled(t.window) && IsWindowEnabled(t.root) &&
           virtual_launch::IsAppWindow(t.root, info) && !IsZoomed(t.root) &&
           GetGUIThreadInfo(app.thread, &gui) && !gui.hwndMoveSize &&
           MonitorFromWindow(t.root, MONITOR_DEFAULTTONULL) == t.monitor &&
           Fits(t.bounds, t.work, info.rcWindow) &&
           info.rcWindow.right - info.rcWindow.left == t.original.right - t.original.left &&
           info.rcWindow.bottom - info.rcWindow.top == t.original.bottom - t.original.top;
  }

  static constexpr UINT flags = SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER |
                                SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS;
  static bool Move(HWND window, POINT point) {
    return SetWindowPos(window, nullptr, point.x, point.y, 0, 0, flags) != FALSE;
  }
};

template <class Host>
class Gesture {
 public:
  bool Begin(HWND window, HWND root, HMONITOR monitor, RECT bounds, POINT hit,
             bool authorized_virtual) {
    if (active_ || !authorized_virtual || !window || !root || !monitor ||
        !PtInRect(&bounds, hit)) return false;
    State state;
    auto& t = state.target;
    t.window = window;
    t.root = root;
    t.monitor = monitor;
    t.bounds = bounds;
    t.grab = hit;
    if (!state.host.Bind(t) || !Fits(bounds, t.work, t.original) ||
        !PtInRect(&t.original, hit) || !state.host.Current(t)) return false;
    state.last = {t.original.left, t.original.top};
    active_ = std::move(state);
    return true;
  }

  bool Active() const { return active_.has_value(); }
  void Cancel() { active_.reset(); }

  bool Matches(HWND window, HWND root, HMONITOR monitor, RECT bounds) const {
    if (!active_) return false;
    const auto& t = active_->target;
    return window == t.window && root == t.root && monitor == t.monitor &&
           EqualRect(&bounds, &t.bounds);
  }

  bool Update(POINT point, bool release) {
    if (!active_) return false;
    auto& state = *active_;
    const auto& t = state.target;
    if (!PtInRect(&t.bounds, point) || !state.host.Current(t)) {
      Cancel();
      return false;
    }
    // A plain caption click must not snap an overlapping taskbar edge into view.
    if (!state.moved && point.x == t.grab.x && point.y == t.grab.y) {
      if (release) Cancel();
      return true;
    }
    const auto next = Destination(t.work, t.original, t.grab, point);
    if (state.last.x != next.x || state.last.y != next.y) {
      if (!state.host.Move(t.root, next)) {
        Cancel();
        return false;
      }
      state.last = next;
      state.moved = true;
    }
    if (release) Cancel();
    return true;
  }

 private:
  struct State {
    Host host;
    Target target;
    POINT last{};
    bool moved = false;
  };
  std::optional<State> active_;
};

}  // namespace crossdesk::caption_drag

namespace crossdesk {
using VirtualCaptionDrag = caption_drag::Gesture<caption_drag::Windows>;
}  // namespace crossdesk
