// SPDX-License-Identifier: GPL-3.0-only
#include "../src/platform/windows/input/mouse/virtual_caption_drag.h"

#include <iostream>

namespace {
using namespace crossdesk::caption_drag;

// Observed Windows Terminal 1.25.3551 geometry on a secondary VDD. Real
// HWNDs and process handles are never opened by this test.
const auto root_window = reinterpret_cast<HWND>(1);
const auto child = reinterpret_cast<HWND>(2);
const auto output = reinterpret_cast<HMONITOR>(3);
constexpr RECT display{3440, 0, 5360, 1080}, work{3440, 0, 5360, 1040};
constexpr RECT frame{3861, 262, 5060, 878}, bar{4186, 263, 5052, 303};
constexpr POINT grab{4500, 281};

struct Fake {
  static inline bool bind = true, current = true, accept = true;
  static inline int moves = 0;
  static inline POINT moved{};
  static inline RECT window = frame;
  bool Bind(Target& t) {
    t.work = work;
    t.original = window;
    return bind;
  }
  bool Current(const Target&) const { return current; }
  bool Move(HWND target, POINT next) {
    if (target != root_window || !accept) return false;
    ++moves;
    moved = next;
    return true;
  }
};

bool TerminalHitTest() {
  // The Terminal root returns HTCAPTION even at the body and tab strip.
  constexpr auto host = L"CASCADIA_HOSTING_WINDOW_CLASS";
  constexpr auto drag = L"DRAG_BAR_WINDOW_CLASS";
  if (Caption(true, true, host, HTCAPTION, false) ||
      Caption(true, false, L"Windows.UI.Composition.DesktopWindowContentBridge",
              HTCAPTION, false)) return false;
  for (const auto& [point, code] : {
           std::pair<POINT, int>{{4500, 281}, HTCAPTION},
           std::pair<POINT, int>{{5030, 281}, HTCLOSE},
           std::pair<POINT, int>{{4925, 281}, HTMINBUTTON}}) {
    if (!PtInRect(&bar, point) ||
        Caption(true, false, drag, code, false) != (code == HTCAPTION)) return false;
  }
  return !Caption(true, false, drag, HTMAXBUTTON, false) &&
         !Caption(true, false, drag, HTTOP, false) &&
         !Caption(true, false, drag, HTCLIENT, false) &&
         !Caption(true, false, drag, HTCAPTION, true) &&
         !Caption(false, false, drag, HTCAPTION, false) &&
         !Caption(false, true, L"Example", HTCLIENT, false) &&
         Caption(false, true, L"Example", HTCAPTION, false);
}

bool MoveTest() {
  Gesture<Fake> drag;
  auto begin = [&] { return drag.Begin(child, root_window, output, display, grab, true); };
  if (drag.Begin(child, root_window, output, display, grab, false) ||
      drag.Begin(child, root_window, output, display, {3439, 1}, true) ||
      drag.Begin(nullptr, root_window, output, display, grab, true)) return false;
  Fake::bind = false;
  if (begin()) return false;
  Fake::bind = true;
  Fake::window = {3439, 4, 4900, 820};  // overlaps a physical display
  if (begin()) return false;
  Fake::window = display;  // larger than the work area
  if (begin()) return false;
  Fake::window = frame;
  if (!begin() || !drag.Update(grab, true) || drag.Active() || Fake::moves) return false;
  if (!begin() || begin() || !drag.Active() || !drag.Matches(child, root_window, output, display) ||
      drag.Matches(root_window, root_window, output, display) || drag.Matches(child, child, output, display) ||
      drag.Matches(child, root_window, nullptr, display) || drag.Matches(child, root_window, output, work))
    return false;
  if (!drag.Update(grab, false) || Fake::moves) return false;
  if (!drag.Update({5359, 1079}, false) || Fake::moved.x != 4161 || Fake::moved.y != 424)
    return false;
  if (!drag.Update({3440, 0}, false) || Fake::moved.x != 3440 || Fake::moved.y != 0)
    return false;
  // Reversing after clamping uses the original anchor, never accumulated deltas.
  if (!drag.Update({4520, 301}, false) || Fake::moved.x != 3881 || Fake::moved.y != 282 ||
      !drag.Update({4520, 301}, true) || Fake::moves != 3 || drag.Active()) return false;
  if (!begin() || drag.Update({3439, 800}, false) || drag.Active()) return false;
  if (!begin()) return false;
  Fake::current = false;
  if (drag.Update({4550, 350}, true) || drag.Active() || begin()) return false;
  Fake::current = true;
  Fake::accept = false;
  if (!begin() || drag.Update({4600, 300}, false) || drag.Active()) return false;
  if (!begin()) return false;
  drag.Cancel();
  const auto negative = Destination({-1920, -1080, 0, -40}, {-1500, -820, -300, -204},
                                    {-900, -801}, {-1, -1});
  return !drag.Update(grab, true) && Fake::moves == 3 &&
         negative.x == -1200 && negative.y == -656;
}
}  // namespace

int main() {
  constexpr UINT required = SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER;
  static_assert((crossdesk::caption_drag::Windows::flags & required) == required);
  if (!TerminalHitTest() || !MoveTest()) {
    std::cerr << "Virtual caption drag checks failed\n";
    return 1;
  }
  return 0;
}
