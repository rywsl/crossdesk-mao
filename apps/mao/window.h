// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "session.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#include <cstring>
#include <algorithm>
#include <array>
#include <set>
#include <vector>

namespace crossdesk::mao {

// Local window scope only. Never use global SendInput, activation, cursor
// movement or clipboard transport to simulate input on an inactive window.
class Window {
 public:
  explicit Window(const Json& binding) {
    hwnd_ = reinterpret_cast<HWND>(Number(binding, "hwnd"));
    const auto pid = Number(binding, "pid");
    Require(pid && pid <= MAXDWORD, "invalid_pid");
    pid_ = static_cast<DWORD>(pid);
    thread_ = GetWindowThreadProcessId(hwnd_, nullptr);
    process_ = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid_);
    marker_ = L"MAO.CrossDesk.Window." + std::to_wstring(GetCurrentProcessId());
    try {
      Require(process_ && SameThread() && Creation() == binding.at("created").get<std::string>(), "window_changed");
      // One native owner per real window, independent of session aliases.
      // Subscribers must go through that host's existing authority.
      const auto key = L"Local\\MAO.CrossDesk.WindowOwner." + std::to_wstring(pid_) + L"." +
                       std::to_wstring(reinterpret_cast<std::uintptr_t>(hwnd_));
      owner_ = CreateMutexW(nullptr, FALSE, key.c_str());
      const auto status = GetLastError();
      Require(owner_ && status != ERROR_ALREADY_EXISTS, "window_in_use");
      Require(SameThread() && !GetPropW(hwnd_, marker_.c_str()) &&
              SetPropW(hwnd_, marker_.c_str(), process_), "window_changed");
    } catch (...) {
      if (owner_) CloseHandle(owner_);
      if (process_) CloseHandle(process_);
      throw;
    }
  }

  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;
  ~Window() {
    Release();
    if (Current()) RemovePropW(hwnd_, marker_.c_str());
    CloseHandle(process_);
    CloseHandle(owner_);
  }

  // Recreating a window in the same process and UI thread can reuse its HWND.
  // The original window property disappears on destruction.
  bool Current() const { return SameThread() && GetPropW(hwnd_, marker_.c_str()) == process_; }

  bool SameThread() const {
    DWORD pid = 0;
    return process_ && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT && thread_ &&
      GetWindowThreadProcessId(hwnd_, &pid) == thread_ && pid == pid_ && IsWindow(hwnd_);
  }
  std::string Creation() const {
    FILETIME created{}, exited{}, kernel{}, user{};
    Require(GetProcessTimes(process_, &created, &exited, &kernel, &user), "process_changed");
    return std::to_string((std::uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime);
  }
  RECT Size() const {
    RECT r{};
    Require(Current() && IsWindowVisible(hwnd_) && !IsIconic(GetAncestor(hwnd_, GA_ROOT)) &&
            GetClientRect(hwnd_, &r) && r.right > 0 && r.bottom > 0 &&
            r.right <= 8192 && r.bottom <= 8192 && r.right * r.bottom <= 16777216, "window_unavailable");
    return r;
  }

  // Capture only visible, in-client, same-process control geometry. Never
  // retrieve window captions, text values, automation IDs or native handles.
  Json Structure(const RECT& size) const {
    struct Sample {
      HWND parent;
      DWORD pid;
      RECT area;
      Json items;
      unsigned scanned = 0;
      bool failed = false;
    } sample{hwnd_, pid_, size, Json::array()};
    EnumChildWindows(hwnd_, [](HWND child, LPARAM value) -> BOOL {
      auto& s = *reinterpret_cast<Sample*>(value);
      if (++s.scanned > 1024 || s.items.size() >= 256) return FALSE;
      DWORD pid{};
      RECT rect{};
      wchar_t name[64]{};
      if (!GetWindowThreadProcessId(child, &pid) || pid != s.pid || !IsChild(s.parent, child) ||
          !IsWindowVisible(child) || !GetClassNameW(child, name, 64) || !GetWindowRect(child, &rect)) return TRUE;
      const char* role = nullptr;
      if (!_wcsicmp(name, L"Button")) role = "button";
      else if (!_wcsicmp(name, L"Edit") && !(GetWindowLongPtrW(child, GWL_STYLE) & ES_PASSWORD)) role = "textbox";
      else if (!_wcsicmp(name, L"ComboBox")) role = "combobox";
      else if (!_wcsicmp(name, L"ListBox")) role = "listbox";
      else if (!_wcsicmp(name, L"SysTreeView32")) role = "tree";
      else if (!_wcsicmp(name, L"SysListView32")) role = "list";
      else if (!_wcsicmp(name, L"Static")) role = "label";
      else return TRUE;
      SetLastError(0);
      if (!MapWindowPoints(nullptr, s.parent, reinterpret_cast<POINT*>(&rect), 2) && GetLastError()) return TRUE;
      if (rect.left < 0 || rect.top < 0 || rect.right > s.area.right || rect.bottom > s.area.bottom ||
          rect.left >= rect.right || rect.top >= rect.bottom) return TRUE;
      try {
        s.items.push_back({{"role", role}, {"box", {rect.left, rect.top, rect.right, rect.bottom}},
                           {"enabled", IsWindowEnabled(child) != FALSE}});
      } catch (...) { s.failed = true; return FALSE; }
      return TRUE;
    }, reinterpret_cast<LPARAM>(&sample));
    Require(!sample.failed && Current(), "structure_unavailable");
    return sample.items;
  }

  Json Capture(bool structure) {
    auto size = Size();
    const int w = size.right, h = size.bottom;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    HDC dc = CreateCompatibleDC(nullptr);
    Require(dc != nullptr, "capture_failed");
    void* pixels = nullptr;
    auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!bitmap) { DeleteDC(dc); throw std::runtime_error("capture_failed"); }
    auto old = SelectObject(dc, bitmap);
    std::memset(pixels, 0, w * h * 4);
    bool rendered = Current() && PrintWindow(hwnd_, dc, PW_CLIENTONLY);
    GdiFlush();
    std::string encoded;
    if (rendered) {
      DWORD length = 0;
      const auto bytes = static_cast<const BYTE*>(pixels);
      rendered = std::any_of(bytes, bytes + w * h * 4, [](BYTE value) { return value != 0; });
      constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
      rendered = rendered && CryptBinaryToStringA(bytes, w * h * 4, flags, nullptr, &length);
      if (rendered) {
        encoded.resize(length);
        rendered = CryptBinaryToStringA(bytes, w * h * 4, flags, encoded.data(), &length);
        encoded.resize(length);
      }
    }
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    Require(rendered && !encoded.empty() && Current(), "capture_failed");
    last_ = size;
    Json result = {{"width", w}, {"height", h}, {"format", "bgrx32"}, {"pixels", std::move(encoded)}};
    if (structure) result["elements"] = Structure(size);
    auto after = Size();
    Require(after.right == w && after.bottom == h, "geometry_changed");
    return result;
  }

  bool Deliver(UINT message, WPARAM word, LPARAM value) const {
    DWORD_PTR ignored{};
    return Current() && SendMessageTimeoutW(hwnd_, message, word, value,
      SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT, 200, &ignored);
  }

  bool Release() {
    bool ok = true;
    for (auto key : pressed_) ok = Deliver(WM_KEYUP, key, 0xc0000001) && ok;
    for (int i = 0; i < 3; ++i) if (buttons_ & flags_[i]) ok = Deliver(up_[i], 0, position_) && ok;
    pressed_.clear();
    buttons_ = 0;
    return ok;
  }

  bool Input(const RemoteAction& action) {
    auto size = Size();
    Require(size.right == last_.right && size.bottom == last_.bottom, "geometry_changed");
    if (action.type == ControlType::text_input) {
      const auto count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, action.text.data(),
                                             static_cast<int>(action.text.size()), nullptr, 0);
      Require(count > 0 && count <= 256, "invalid_text");
      std::wstring text(count, 0);
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, action.text.data(),
                          static_cast<int>(action.text.size()), text.data(), count);
      auto deadline = Clock::now() + std::chrono::milliseconds(400);
      for (auto c : text) if (Clock::now() >= deadline || !Deliver(WM_CHAR, c, 1)) return false;
      return true;
    }
    if (action.type == ControlType::keyboard) {
      const auto key = action.k.key_value;
      if (action.k.flag == KeyFlag::key_down) {
        Require(pressed_.size() < 16 || pressed_.count(key), "too_many_keys");
        pressed_.insert(key);
        return Deliver(WM_KEYDOWN, key, 1);
      }
      Require(pressed_.count(key), "unowned_key");
      if (!Deliver(WM_KEYUP, key, 0xc0000001)) return false;
      pressed_.erase(key);
      return true;
    }
    const auto flag = action.m.flag;
    position_ = MAKELPARAM(int(action.m.x * (size.right - 1)), int(action.m.y * (size.bottom - 1)));
    if (flag == MouseFlag::move) return Deliver(WM_MOUSEMOVE, buttons_, position_);
    if (flag == MouseFlag::wheel_vertical || flag == MouseFlag::wheel_horizontal) {
      POINT point{LOWORD(position_), HIWORD(position_)};
      if (!ClientToScreen(hwnd_, &point)) return false;
      const auto delta = action.m.wheel_delta ? action.m.wheel_delta : action.m.s * WHEEL_DELTA;
      Require(delta >= -32768 && delta <= 32767, "invalid_wheel");
      return Deliver(flag == MouseFlag::wheel_vertical ? WM_MOUSEWHEEL : WM_MOUSEHWHEEL,
                     MAKEWPARAM(buttons_, delta), MAKELPARAM(point.x, point.y));
    }
    const int i = MouseButtonIndex(flag);
    Require(i >= 0 && i < 3, "unsupported_button");
    if (!IsMouseButtonUp(flag)) {
      buttons_ |= flags_[i];
      return Deliver(down_[i], buttons_, position_);
    }
    Require(buttons_ & flags_[i], "unowned_button");
    if (!Deliver(up_[i], buttons_ & ~flags_[i], position_)) return false;
    buttons_ &= ~flags_[i];
    return true;
  }

 private:
  HWND hwnd_{};
  DWORD pid_{}, thread_{};
  HANDLE process_{}, owner_{};
  std::wstring marker_;
  RECT last_{};
  LPARAM position_{};
  unsigned buttons_ = 0;
  std::set<std::size_t> pressed_;
  static constexpr unsigned flags_[] = {MK_LBUTTON, MK_RBUTTON, MK_MBUTTON};
  static constexpr UINT down_[] = {WM_LBUTTONDOWN, WM_RBUTTONDOWN, WM_MBUTTONDOWN};
  static constexpr UINT up_[] = {WM_LBUTTONUP, WM_RBUTTONUP, WM_MBUTTONUP};
};
}  // namespace crossdesk::mao
#endif
