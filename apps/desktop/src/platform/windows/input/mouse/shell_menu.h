// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <string_view>

namespace crossdesk::shell_menu {

enum class App { unknown, settings, terminal };

inline bool NumericId(std::wstring_view id) {
  return !id.empty() && id.find_first_not_of(L"0123456789") == id.npos;
}

// Classifies an observation only. Explorer invokes the original item once.
// These values must never be turned into a command line or an executable.
inline App Identify(std::wstring_view id, std::wstring_view label) {
  if (id == L"Display" || id == L"Personalize") return App::settings;
  if (id == L"OpenTerminalHere" || id == L"WindowsTerminalOpenHere")
    return App::terminal;
  // Explorer assigns transient numeric IDs to packaged context extensions.
  // Compare the complete accessible label, never the number or menu ordinal.
  if (NumericId(id) &&
      (label == L"Open in Terminal" || label == L"Open in Windows Terminal" ||
       label == L"\u5728\u7ec8\u7aef\u4e2d\u6253\u5f00" ||
       label == L"\u5728\u7d42\u7aef\u6a5f\u4e2d\u958b\u555f"))
    return App::terminal;
  return App::unknown;
}

inline bool TerminalIdentity(std::wstring_view window_class, std::wstring_view package) {
  return window_class == L"CASCADIA_HOSTING_WINDOW_CLASS" &&
         (package == L"Microsoft.WindowsTerminal_8wekyb3d8bbwe" ||
          package == L"Microsoft.WindowsTerminalPreview_8wekyb3d8bbwe");
}

}  // namespace crossdesk::shell_menu
