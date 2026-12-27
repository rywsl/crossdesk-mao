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
  Require(RegisterHotKey(nullptr, 1, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F10), "shortcut_unavailable");
  if (MessageBoxW(nullptr,
        L"要共享单个窗口，请按确定，再切换到目标窗口并按 Ctrl+Shift+F10。\n"
        L"请勿选择 MAO 工作台。60 秒内未选择将取消。",
        L"MAO · 选择共享窗口", MB_OKCANCEL | MB_DEFBUTTON2 | MB_TOPMOST) != IDOK) {
    UnregisterHotKey(nullptr, 1);
    throw std::runtime_error("cancelled");
  }
  HWND selected = nullptr;
  auto deadline = Clock::now() + std::chrono::seconds(60);
  while (Clock::now() < deadline) {
    MSG message;
    if (PeekMessageW(&message, nullptr, WM_HOTKEY, WM_HOTKEY, PM_REMOVE) && message.wParam == 1) {
      selected = GetForegroundWindow();
      break;
    }
    Sleep(25);
  }
  UnregisterHotKey(nullptr, 1);
  auto binding = ValidateWindow(selected);
  const auto title = Title(selected);
  auto question = L"共享此窗口？\n\n" + title +
    (agent ? L"\n\n获授权的 Agent 和管理员可以查看和操作这个窗口。" :
             L"\n\n管理员可以查看这个窗口，接管后可操作。") +
    L"\n按 Ctrl+Shift+F12 随时停止共享。";
  Require(MessageBoxW(nullptr, question.c_str(), L"MAO · 确认共享",
        MB_YESNO | MB_DEFBUTTON2 | MB_TOPMOST | MB_ICONQUESTION) == IDYES, "cancelled");
  Require(IsWindow(selected) && title == Title(selected), "window_changed");
  return binding;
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
    lstrcpynW(data_.szTip, L"MAO 正在共享一个窗口 · Ctrl+Shift+F12 停止", 128);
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
