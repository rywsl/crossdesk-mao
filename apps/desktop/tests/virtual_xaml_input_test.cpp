// SPDX-License-Identifier: GPL-3.0-only
// Opt-in Windows desktop test. Only the hidden XAML island created here receives input.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "../src/platform/windows/input/mouse/virtual_window_input.h"
#include "../../mao/virtual_keyboard.h"

#undef GetCurrentTime
#include <windows.ui.xaml.hosting.desktopwindowxamlsource.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <cstdio>
#include <memory>

namespace {
using crossdesk::mao::VirtualKeyboard;
using crossdesk::window_input::FindInputSite;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace winrt::Windows::UI::Xaml::Hosting;

bool Hidden(HWND root) {
  return IsWindow(root) && !IsWindowVisible(root) && !GetActiveWindow() && !GetFocus();
}

template <typename Done>
bool Pump(HWND root, Done done) {
  const auto deadline = GetTickCount64() + 3000;
  while (Hidden(root) && GetTickCount64() < deadline) {
    MSG msg{};
    if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      if (msg.message == WM_QUIT) return false;
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    } else if (done()) {
      return true;
    } else {
      Sleep(2);
    }
  }
  return false;
}

struct Events {
  bool loaded = false;
  int characters = 0, down = 0, up = 0;
  unsigned last = 0;
};

int Check(HWND root, HWND bridge, DesktopWindowXamlSource const& island) {
  const auto pid = GetCurrentProcessId();
  // The island can retain the event handlers through teardown.
  auto events = std::make_shared<Events>();
  UserControl control;
  control.IsTabStop(true);
  control.Content(Border{});
  control.Loaded([events](auto&&, auto&&) { events->loaded = true; });
  control.CharacterReceived([events](auto&&, auto&& e) {
    ++events->characters;
    events->last = e.Character();
  });
  control.PreviewKeyDown([events](auto&&, auto&& e) {
    if (static_cast<int>(e.Key()) == VK_F8) ++events->down;
  });
  control.KeyUp([events](auto&&, auto&& e) {
    if (static_cast<int>(e.Key()) == VK_F8) ++events->up;
  });
  island.Content(control);
  control.UpdateLayout();
  if (!Pump(root, [&] { return events->loaded; })) return 2;

  const HWND site = FindInputSite(root, pid);
  if (!site || GetAncestor(site, GA_PARENT) != bridge || FindInputSite(root, pid + 1) ||
      FindInputSite(bridge, pid)) return 3;
  auto resolve = [&]() -> HWND {
    return Hidden(root) && FindInputSite(root, pid) == site ? site : nullptr;
  };
  VirtualKeyboard keyboard;
  constexpr auto sent = VirtualKeyboard::Result::sent;
  if (keyboard.Text("j", resolve, PostMessageW) != sent ||
      !Pump(root, [&] { return events->characters > 0; }) ||
      events->characters != 1 || events->last != L'j') return 4;
  // A non-printable key keeps this independent of the active keyboard layout.
  if (keyboard.Key(VK_F8, true, 0, false, resolve, PostMessageW) != sent ||
      keyboard.Key(VK_F8, false, 0, false, resolve, PostMessageW) != sent ||
      !Pump(root, [&] { return events->up > 0; }) ||
      events->down != 1 || events->up != 1 || events->characters != 1) return 5;
  return Hidden(root) ? 0 : 6;
}
}  // namespace

int main() try {
  winrt::init_apartment(winrt::apartment_type::single_threaded);
  const HWND root = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"",
                                    WS_POPUP, 0, 0, 480, 120, nullptr, nullptr,
                                    GetModuleHandleW(nullptr), nullptr);
  if (!Hidden(root)) return 1;
  auto manager = WindowsXamlManager::InitializeForCurrentThread();
  DesktopWindowXamlSource island;
  auto native = island.as<IDesktopWindowXamlSourceNative>();
  winrt::check_hresult(native->AttachToWindow(root));
  HWND bridge = nullptr;
  winrt::check_hresult(native->get_WindowHandle(&bridge));
  if (!IsChild(root, bridge) ||
      !SetWindowPos(bridge, nullptr, 0, 0, 480, 120, SWP_NOACTIVATE | SWP_NOZORDER)) return 1;
  const auto result = Check(root, bridge, island);
  island.Content(nullptr);
  island.Close();
  manager.Close();
  DestroyWindow(root);
  if (!result) std::puts("PASS hidden XAML input site received one character and one key pair");
  else std::fprintf(stderr, "Hidden XAML input check failed at step %d\n", result);
  return result;
} catch (const winrt::hresult_error& error) {
  std::fprintf(stderr, "XAML input test failed with HRESULT 0x%08x\n", unsigned(error.code().value));
  return 7;
}
