// SPDX-License-Identifier: GPL-3.0-only
// A dedicated offscreen test window. The host test never targets another app.
#include <windows.h>
#include <cstdint>
#include <iostream>
#include <string>

static std::wstring contents;
static int presses = 0, releases = 0;
static LRESULT CALLBACK Handler(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
  if (msg == WM_PRINTCLIENT || msg == WM_PRINT || msg == WM_PAINT) {
    RECT rect{};
    GetClientRect(hwnd, &rect);
    PAINTSTRUCT ps{};
    const auto dc = msg == WM_PAINT ? BeginPaint(hwnd, &ps) : reinterpret_cast<HDC>(w);
    auto brush = CreateSolidBrush(contents.empty() ? RGB(18, 99, 201) : RGB(120, 150, 34));
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
    SetBkMode(dc, TRANSPARENT);
    TextOutW(dc, 10, 10, contents.c_str(), static_cast<int>(contents.size()));
    if (msg == WM_PAINT) EndPaint(hwnd, &ps);
    return 1;
  }
  if (msg == WM_KEYDOWN || msg == WM_LBUTTONDOWN) ++presses;
  if (msg == WM_KEYUP || msg == WM_LBUTTONUP) ++releases;
  if (msg == WM_CHAR) { contents += wchar_t(w); InvalidateRect(hwnd, nullptr, TRUE); UpdateWindow(hwnd); }
  if (msg == WM_TIMER) { DestroyWindow(hwnd); return 0; }
  if (msg == WM_DESTROY) { PostQuitMessage(0); return 0; }
  return DefWindowProcW(hwnd, msg, w, l);
}
int main() {
  SetProcessDPIAware();
  WNDCLASSW cls{};
  cls.lpfnWndProc = Handler;
  cls.hInstance = GetModuleHandleW(nullptr);
  cls.lpszClassName = L"MaoTestWindow";
  if (!RegisterClassW(&cls)) return 1;
  auto hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, cls.lpszClassName,
    L"MAO test", WS_POPUP, -31000, -31000, 320, 160, nullptr, nullptr, cls.hInstance, nullptr);
  if (!hwnd) return 2;
  if (!CreateWindowW(L"BUTTON", L"private label", WS_CHILD | WS_VISIBLE, 20, 50, 80, 28,
                     hwnd, nullptr, cls.hInstance, nullptr)) return 3;
  if (!CreateWindowW(L"EDIT", L"private value", WS_CHILD | WS_VISIBLE | ES_PASSWORD, 130, 50, 120, 28,
                     hwnd, nullptr, cls.hInstance, nullptr)) return 3;
  ShowWindow(hwnd, SW_SHOWNOACTIVATE);
  FILETIME creation{}, exit{}, kernel{}, user{};
  if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) return 3;
  std::cout << reinterpret_cast<std::uintptr_t>(hwnd) << " " << GetCurrentProcessId() << " "
            << ((std::uint64_t(creation.dwHighDateTime) << 32) | creation.dwLowDateTime) << std::endl;
  SetTimer(hwnd, 1, 30000, nullptr);
  MSG message;
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    DispatchMessageW(&message);
    if (message.message == WM_CLOSE) break;
    if (message.message == WM_TIMER) break;
  }
  std::cout << (contents == L"\u4e2d\u6587") << " " << presses << " " << releases << std::endl;
  return 0;
}
