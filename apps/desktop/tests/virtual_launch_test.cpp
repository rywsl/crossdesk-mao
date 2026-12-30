// SPDX-License-Identifier: GPL-3.0-only
#include "../src/platform/windows/input/mouse/virtual_launch.h"
#include "../src/platform/windows/input/mouse/taskbar_action.h"
#include <iostream>

int main() {
  using namespace crossdesk::virtual_launch;
  Evidence app;
  app.same_login = app.app_window = true;
  app.uninterrupted = true;
  if (Matches(app)) return 1;
  app.same_thread = true;
  if (!Matches(app)) return 2;
  app.shell_source = true;
  if (Matches(app)) return 3;  // Shell thread alone proves nothing.
  app.new_child = true;
  if (Matches(app)) return 4;  // Neither does a new Explorer child.
  app.shell_source = app.same_thread = false;
  if (!Matches(app)) return 5;
  app.specific_launch = true;
  if (Matches(app)) return 6;
  app.has_process = app.exact_process = true;
  if (!Matches(app)) return 7;
  app.existed = true;
  if (Matches(app)) return 8;
  app.existed = app.exact_process = false;
  app.matching_app = true;
  if (Matches(app)) return 9;  // Same app cannot override a PID or birth-time mismatch.
  app.has_process = false;
  if (!Matches(app)) return 20;
  app.uninterrupted = false;
  if (Matches(app)) return 21;
  app.specific_launch = false;
  if (Matches(app)) return 22;
  app.uninterrupted = true;
  app.user_moving = true;
  if (Matches(app)) return 10;
  app.user_moving = app.same_login = false;
  if (Matches(app)) return 11;
  app.same_login = true;
  app.app_window = false;
  if (Matches(app)) return 12;

  const RECT work{-1920, 30, 0, 1080}, original{508, 360, 928, 600};
  const auto fitted = Destination(work, original, false);
  if (!Contains(work, fitted) || fitted.right - fitted.left != 420 ||
      fitted.bottom - fitted.top != 240 || fitted.left != -1170 || fitted.top != 435)
    return 13;
  const auto large = Destination(work, {0, 0, 3440, 1440}, false);
  const auto zoom = Destination(work, original, true);
  if (!EqualRect(&work, &large) || !EqualRect(&work, &zoom) || Contains(work, original)) return 14;
  const auto second = Destination(work, original, false, {fitted});
  RECT intersection{};
  if (!Contains(work, second) || IntersectRect(&intersection, &fitted, &second)) return 23;
  const auto third = Destination(work, original, false, {fitted, second});
  if (!Contains(work, third) || IntersectRect(&intersection, &fitted, &third) ||
      IntersectRect(&intersection, &second, &third))
    return 24;
  if (!Contains(work, Destination(work, original, false, {work}))) return 25;
  Placement placement;
  if (placement.Enabled() || placement.Menu(nullptr, nullptr, work, false)) return 15;
  placement.Enable(3);
  if (!placement.Enabled() || placement.Menu(nullptr, nullptr, work, false)) return 16;
  placement.Enable(-1);
  if (placement.Enabled()) return 17;

  using namespace crossdesk::taskbar_detail;
  if (IsAppButton(L"Appid: ") || IsAppButton(L"junkAppid: Example") ||
      !IsAppButton(L"Appid: Example") || IsAppButton(L"StartButton"))
    return 26;
  Target down{1,
              2,
              3,
              4,
              {0, 0, 1920, 1080},
              {400, 1032, 445, 1080},
              {420, 1050},
              {1, 9, 13},
              Pattern::launch,
              0,
              L"Appid: Example"};
  auto changed = down;
  changed.automation_id = L"Appid: Another";
  Gesture gesture;
  int dispatched = 0;
  auto send = [&](Pattern pattern) {
    ++dispatched;
    return pattern == Pattern::launch;
  };
  if (!gesture.Begin(down) || gesture.Finish(changed, send) || dispatched) return 18;
  if (!gesture.Begin(down) || !gesture.Finish(down, send) || gesture.Finish(down, send) ||
      dispatched != 1)
    return 19;
  std::cout << "Virtual display window placement checks passed\n";
}
