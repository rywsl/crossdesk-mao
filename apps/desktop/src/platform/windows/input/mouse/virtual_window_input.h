// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "virtual_launch.h"

namespace crossdesk::window_input {

inline bool SameOwner(HWND window, HWND root, DWORD pid) {
  DWORD actual = 0;
  return pid && GetWindowThreadProcessId(window, &actual) && actual == pid &&
         GetAncestor(window, GA_ROOT) == root;
}

// XAML Islands deliver keyboard input to a zero-size child. It need not
// contain the pointer or hold the physical keyboard focus. Never search
// another top-level window, even when Terminal reuses its host process.
inline HWND FindInputSite(HWND root, DWORD pid) {
  if (!root || !SameOwner(root, root, pid)) return nullptr;
  constexpr auto bridge_class = L"Windows.UI.Composition.DesktopWindowContentBridge";
  constexpr auto site_class = L"Windows.UI.Input.InputSite.WindowClass";
  HWND bridge = FindWindowExW(root, nullptr, bridge_class, nullptr);
  if (!bridge || FindWindowExW(root, bridge, bridge_class, nullptr) ||
      !SameOwner(bridge, root, pid) || !IsWindowEnabled(bridge)) return nullptr;
  HWND site = FindWindowExW(bridge, nullptr, site_class, nullptr);
  if (!site || FindWindowExW(bridge, site, site_class, nullptr) ||
      !SameOwner(site, root, pid) || !IsWindowEnabled(site) ||
      GetAncestor(site, GA_PARENT) != bridge || GetAncestor(bridge, GA_PARENT) != root)
    return nullptr;
  return site;
}

// Bring a clicked app forward only on its virtual output. The MAO Web
// page keeps the physical focus and continues to forward keyboard events.
inline bool LocalApp(HWND root, DWORD pid, HMONITOR monitor, RECT bounds) {
  MONITORINFO output{sizeof(output)};
  WINDOWINFO info{sizeof(info)};
  if (!SameOwner(root, root, pid) || !GetMonitorInfoW(monitor, &output) ||
      !EqualRect(&output.rcMonitor, &bounds) || !IsWindowEnabled(root) ||
      MonitorFromWindow(root, MONITOR_DEFAULTTONULL) != monitor ||
      !virtual_launch::IsAppWindow(root, info) ||
      !virtual_launch::Contains(bounds, info.rcClient)) return false;
  shell_launch::detail::Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
  return process && virtual_launch::SameLogin(process.get());
}

inline void Raise(HWND root, DWORD pid, HMONITOR monitor, RECT bounds) {
  if (!LocalApp(root, pid, monitor, bounds)) return;
  SetWindowPos(root, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE |
               SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS);
}

inline HWND KeyboardSite(HWND root, HWND hit, DWORD pid, HMONITOR monitor, RECT bounds) {
  const auto site = FindInputSite(root, pid);
  if (!site || !IsWindowVisible(site)) return nullptr;
  // Keep ordinary edit controls in mixed Win32/XAML apps on their original
  // route. The title bar and host itself address the app's single island.
  if (hit != root && hit != GetAncestor(site, GA_PARENT) && hit != site) {
    wchar_t name[64]{};
    if (!GetClassNameW(hit, name, ARRAYSIZE(name)) ||
        std::wcscmp(name, L"DRAG_BAR_WINDOW_CLASS")) return nullptr;
  }
  return LocalApp(root, pid, monitor, bounds) && SameOwner(site, root, pid) ? site : nullptr;
}

}  // namespace crossdesk::window_input
