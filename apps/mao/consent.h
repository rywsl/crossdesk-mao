// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#ifdef _WIN32
#include "window.h"
#include <shellapi.h>

namespace crossdesk::mao {
inline std::wstring Title(HWND hwnd) {
  wchar_t label[256]{};
  Require(GetWindowTextW(hwnd, label, 256) > 0, "untitled_window");
  return label;
}

// Validate a window selected by the local user. The HWND never leaves the
// host process. The parent receives only the normal CrossDesk bind result.
inline Json ValidateWindow(HWND selected) {
  Require(selected && selected != GetShellWindow() && selected != GetDesktopWindow() &&
          IsWindowVisible(selected) && !IsIconic(selected), "cancelled");
  const auto title = Title(selected);
  Require(title.find(L"MAO ·") == std::wstring::npos, "recursive_window");
  DWORD pid{};
  GetWindowThreadProcessId(selected, &pid);
  Require(pid && pid != GetCurrentProcessId(), "invalid_window");
  auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  Require(process != nullptr, "unavailable");
  FILETIME created{}, exited{}, kernel{}, user{};
  bool valid = GetProcessTimes(process, &created, &exited, &kernel, &user);
  CloseHandle(process);
  Require(valid, "unavailable");
  return {{"hwnd", reinterpret_cast<std::uintptr_t>(selected)}, {"pid", pid},
          {"created", std::to_string((std::uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime)}};
}

// Headless selection used by the MAO Web workbench. The user focuses the
// intended application before clicking the Web confirmation button. Host
// performs the final foreground-window and process checks locally.
inline Json SelectForegroundWindow() {
  return ValidateWindow(GetForegroundWindow());
}

// Select on the interactive desktop itself. The IPC peer never receives a
// window inventory and cannot choose a native target by handle.
inline Json ChooseWindow(bool agent) {
  (void)agent;
  throw std::runtime_error("window_selection_removed");
}

class SharingIndicator {
 public:
  SharingIndicator() {
    data_.cbSize = sizeof(data_);
    data_.hWnd = CreateWindowExW(0, L"STATIC", L"MAO", WS_POPUP, 0, 0, 0, 0,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    Require(data_.hWnd != nullptr, "indicator_unavailable");
    data_.uID = 1;
    data_.uFlags = NIF_ICON | NIF_TIP;
    data_.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32516));
    lstrcpynW(data_.szTip, L"MAO 桌面共享由 Web 页面控制", 128);
    Require(Shell_NotifyIconW(NIM_ADD, &data_), "indicator_unavailable");
  }
  ~SharingIndicator() {
    Shell_NotifyIconW(NIM_DELETE, &data_);
    DestroyWindow(data_.hWnd);
  }
 private:
  NOTIFYICONDATAW data_{};
};
}  // namespace crossdesk::mao
#endif
