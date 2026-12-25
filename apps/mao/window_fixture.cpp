// SPDX-License-Identifier: GPL-3.0-only
// A dedicated offscreen test window. The host test never targets another app.
#include <windows.h>
#include <cstdint>
#include <iostream>
#include <string>

// The native Edit control can paint its password bullets asynchronously.
// Keep the real class and style for enumeration but render the test field
// deterministically so identical frames stay identical until actual input.
static WNDPROC editProcedure;
static LRESULT CALLBACK EditFixture(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
  if (msg == WM_PRINT || msg == WM_PRINTCLIENT || msg == WM_PAINT || msg == WM_ERASEBKGND) {
    PAINTSTRUCT ps{};
    RECT rect{};
    GetClientRect(hwnd, &rect);
    auto dc = msg == WM_PAINT ? BeginPaint(hwnd, &ps) : reinterpret_cast<HDC>(w);
    FillRect(dc, &rect, GetSysColorBrush(COLOR_WINDOW));
    GdiFlush();
    if (msg == WM_PAINT) EndPaint(hwnd, &ps);
    return 1;
  }
  return CallWindowProcW(editProcedure, hwnd, msg, w, l);
}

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
    RECT field{130, 50, 250, 78};
    FillRect(dc, &field, GetSysColorBrush(COLOR_WINDOW));
    SetBkMode(dc, TRANSPARENT);
    TextOutW(dc, 10, 10, contents.c_str(), static_cast<int>(contents.size()));
    GdiFlush();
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
int main(int argc, char** argv) {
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
  auto password = CreateWindowW(L"EDIT", L"private value", WS_CHILD | WS_VISIBLE | ES_PASSWORD, 130, 50, 120, 28,
                                hwnd, nullptr, cls.hInstance, nullptr);
  if (!password) return 3;
  editProcedure = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(password, GWLP_WNDPROC,
                                                              reinterpret_cast<LONG_PTR>(EditFixture)));
  if (!editProcedure) return 3;
  if (argc == 2 && std::string(argv[1]) == "--checkbox") {
    if (!CreateWindowW(L"BUTTON", L"private setting", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                       20, 96, 120, 24, hwnd, nullptr, cls.hInstance, nullptr)) return 3;
  }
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
