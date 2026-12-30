// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <windows.h>

#include <cstdint>
#include <map>
#include <string>
#include <utility>

namespace crossdesk::mao {

// The pointer owns the display and window identity checks. Resolve it before
// every post, including releases. A missing target must never turn into a
// PostMessage(nullptr, ...), which would enqueue input on the caller's thread.
class VirtualKeyboard {
 public:
  enum class Result { sent, unavailable, partial };

  template <class Resolve, class Post>
  Result Key(UINT key, bool down, std::uint32_t scan, bool extended,
             Resolve resolve, Post post) {
    const auto existing = pressed_.find(key);
    const bool repeat = existing != pressed_.end();
    if (!key || key > 254 || key == VK_LWIN || key == VK_RWIN || key == VK_PACKET ||
        (!down && !repeat) || (down && !repeat && pressed_.size() >= 32))
      return Result::unavailable;

    HWND target = resolve();
    if (!target || (owner_ && owner_ != target)) {
      Reset();
      return Result::unavailable;
    }

    // Preserve the original scan/extended flags on repeat and release even
    // when the Web keyup arrives with just a virtual key.
    if (!scan) {
      scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
      extended = extended || (scan & 0xff00) == 0xe000;
    }
    DWORD bits = repeat ? existing->second : (1u | ((scan & 255) << 16) |
                                               (extended ? 1u << 24 : 0));
    if (!post(target, down ? WM_KEYDOWN : WM_KEYUP, key,
              bits | (down ? (repeat ? 0x40000000u : 0u) : 0xc0000000u)))
      return Result::unavailable;
    if (down) {
      owner_ = target;
      pressed_[key] = bits;
    } else {
      pressed_.erase(existing);
      if (pressed_.empty()) owner_ = nullptr;
    }
    return Result::sent;
  }

  template <class Resolve, class Post>
  Result Text(const std::string& utf8, Resolve resolve, Post post) {
    if (utf8.empty() || utf8.size() > 4096 || utf8.find('\0') != std::string::npos)
      return Result::unavailable;
    std::wstring text(utf8.size(), 0);
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                         static_cast<int>(utf8.size()), text.data(),
                                         static_cast<int>(text.size()));
    if (!count) return Result::unavailable;
    HWND target = resolve();
    if (!target || (owner_ && owner_ != target)) {
      Reset();
      return Result::unavailable;
    }
    for (int i = 0; i < count; ++i) {
      if ((i && resolve() != target) || !post(target, WM_CHAR, text[i], 1))
        return i ? Result::partial : Result::unavailable;
    }
    return Result::sent;
  }

  template <class Resolve, class Post>
  bool Release(Resolve resolve, Post post) {
    bool released = true;
    for (const auto& [key, bits] : pressed_) {
      if (!owner_ || resolve() != owner_ ||
          !post(owner_, WM_KEYUP, key, bits | 0xc0000000u)) released = false;
    }
    Reset();
    return released;
  }

 private:
  void Reset() {
    owner_ = nullptr;
    pressed_.clear();
  }
  HWND owner_ = nullptr;
  std::map<UINT, DWORD> pressed_;
};

}  // namespace crossdesk::mao
