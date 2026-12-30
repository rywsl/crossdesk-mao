// SPDX-License-Identifier: GPL-3.0-only
#include "../src/platform/windows/input/mouse/taskbar_action.h"

#include <iostream>
#include <string>
#ifdef _WIN32
#include "../src/platform/windows/virtual_display/vdd_display.h"
#endif

// Optional live lookup is restricted to the named virtual output. It never
// calls Finish, clicks, activates or queries any text from a real control.
int main(int argc, char** argv) {
#ifdef _WIN32
  if (argc == 5 && std::string(argv[1]) == "--probe") {
    crossdesk::ScopedWindowsPhysicalCoordinates dpi;
    const std::string device = std::string("\\\\.\\") + argv[2];
    const POINT point{std::stol(argv[3]),std::stol(argv[4])};
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(MonitorFromPoint(point,MONITOR_DEFAULTTONULL), &info) ||
        std::wstring(device.begin(),device.end()) != info.szDevice ||
        !crossdesk::IsVddDisplayDevice(info.szDevice)) return 20;
    const auto root = GetAncestor(WindowFromPhysicalPoint(point),GA_ROOT);
    crossdesk::TaskbarAction action;
    if (!action.Begin(root,info.rcMonitor,point)) return 21;
    action.Cancel();
    std::cout << "Virtual taskbar button resolved and cancelled without activation\n";
    return 0;
  }
#endif
  if (argc != 1) return 19;
  using namespace crossdesk::taskbar_detail;
  const Target button{1, 2, 3, 4, {3440, 0, 5360, 1080}, {4224, 1032, 4269, 1080},
                      {4248, 1056}, {42, 17}, Pattern::toggle};
  Gesture gesture;
  int actions = 0;
  auto send = [&](Pattern pattern) {
    ++actions;
    return pattern == Pattern::toggle;
  };
  auto reject = [&](Target changed) {
    const auto previous = actions;
    return gesture.Begin(button) && !gesture.Finish(changed, send) &&
           !gesture.Finish(button, send) && actions == previous;
  };
  if (ChoosePattern(false, false) != Pattern::none ||
      ChoosePattern(false, true) != Pattern::toggle ||
      ChoosePattern(true, true) != Pattern::invoke) return 1;
  Target other = button;
  other.pattern = Pattern::none;  // ScrollItem on its own is not a click.
  if (gesture.Begin(other)) return 2;
  other = button;
  other.bounds.left = 3439;
  if (gesture.Begin(other)) return 3;
  other = button;
  other.point.x = other.bounds.right;
  if (gesture.Begin(other)) return 4;
  other = button;
  other.runtime_id.clear();
  if (gesture.Begin(other)) return 5;
  other = button;
  other.point.x += 2;
  if (!gesture.Begin(button) || !gesture.Finish(other, send) ||
      gesture.Finish(other, send) || actions != 1) return 6;
  other.point.x += 12;
  if (!reject(other)) return 7;
  other = button;
  ++other.root;
  if (!reject(other)) return 8;
  other = button;
  ++other.monitor;
  if (!reject(other)) return 9;
  other = button;
  ++other.display.right;
  if (!reject(other)) return 10;
  other = button;
  ++other.runtime_id.back();
  if (!reject(other)) return 11;
  other = button;
  other.pattern = Pattern::invoke;
  if (!reject(other)) return 12;
  other = button;
  ++other.pid;
  if (!reject(other)) return 13;
  other = button;
  ++other.thread;
  if (!reject(other)) return 14;
  if (!gesture.Begin(button)) return 15;
  gesture.Cancel();
  if (gesture.Finish(button, send) || actions != 1) return 16;
  if (!gesture.Begin(button) || gesture.Finish(button, [&](Pattern) {
        ++actions;
        return false;  // A failed provider call may already have had an effect.
      }) || gesture.Finish(button, send) || actions != 2) return 17;
  other = button;
  other.pattern = Pattern::invoke;
  if (!gesture.Begin(other) || !gesture.Finish(other, [&](Pattern pattern) {
        ++actions;
        return pattern == Pattern::invoke;
      }) || actions != 3) return 18;
  std::cout << "Taskbar gesture checks passed\n";
  return 0;
}
