#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "../../mao/physical_cursor_isolation.h"
#include "../src/platform/windows/input/mouse/independent_mouse.h"

namespace {
using crossdesk::mao::CursorBounds;
using crossdesk::mao::PhysicalCursorBounds;
using crossdesk::mao::PhysicalCursorIsolation;
using crossdesk::MouseMessage;

struct FakeRoute {
  struct Event { int target; MouseMessage message; int point; unsigned keys, button; int delta; };
  std::vector<Event> events;
  int hit = 0;
  mutable int transient_misses = 0;
  int stale = 0;
  bool reject = false;
  std::optional<int> Hit(int) const {
    if (transient_misses > 0) {
      --transient_misses;
      return std::nullopt;
    }
    return hit ? std::optional<int>(hit) : std::nullopt;
  }
  bool Current(int target) const { return target && target != stale; }
  bool Post(int target, MouseMessage message, int point, unsigned keys, unsigned button, int delta) {
    if (reject || !Current(target)) return false;
    events.push_back({target, message, point, keys, button, delta});
    return true;
  }
};

bool CheckIndependentMouse() {
  crossdesk::IndependentMouse<int, int> pointer;
  FakeRoute route;
  route.hit = 7;
  if (!pointer.Dispatch(route, MouseMessage::move, 15) ||
      pointer.keyboard_target() != 7 || pointer.clicked()) return false;
  route.hit = 9;
  if (!pointer.Dispatch(route, MouseMessage::move, 16) ||
      pointer.keyboard_target() != 9) return false;
  route.reject = true;
  if (pointer.Dispatch(route, MouseMessage::down, 16) || pointer.keyboard_target()) return false;
  route.reject = false;
  route.hit = 0;
  pointer.Release(route,7);
  route.events.clear();
  for (int i = 0; i < 100; ++i)
    if (!pointer.Dispatch(route, MouseMessage::move, i)) return false;
  if (!route.events.empty() || pointer.position() != 99 || pointer.clicked() ||
      pointer.Dispatch(route, MouseMessage::down, 99)) return false;
  for (unsigned i = 0; i < 3; ++i) {
    route.hit = 1;
    if (!pointer.Dispatch(route, MouseMessage::move, 30) ||
        !pointer.Dispatch(route, MouseMessage::down, 32, i) ||
        pointer.clicked() != 1 || pointer.pressed() != (1u << i)) return false;
    route.hit = 2;
    if (!pointer.Dispatch(route, MouseMessage::move, 35) ||
        route.events.back().target != 1 || route.events.back().keys != (1u << i) ||
        !pointer.Dispatch(route, MouseMessage::up, 36, i) ||
        route.events.back().target != 1 || route.events.back().keys ||
        route.events.back().button != i || pointer.pressed()) return false;
    if (!pointer.Dispatch(route, MouseMessage::move, 37) ||
        route.events[route.events.size() - 2].message != MouseMessage::leave ||
        route.events.back().target != 2 || pointer.clicked() != 1 ||
        pointer.keyboard_target() != 1) return false;
  }
  for (auto wheel : {MouseMessage::horizontal, MouseMessage::vertical}) {
    if (!pointer.Dispatch(route, wheel, 40, 0, -120) ||
        route.events.back().message != wheel || route.events.back().delta != -120) return false;
  }
  if (!pointer.Dispatch(route, MouseMessage::down, 44)) return false;
  route.stale = 2;
  route.hit = 3;
  const auto size = route.events.size();
  if (pointer.Dispatch(route, MouseMessage::up, 46) || route.events.size() != size ||
      pointer.clicked() || pointer.keyboard_target() || pointer.pressed()) return false;
  if (!pointer.Dispatch(route, MouseMessage::down, 48)) return false;
  route.reject = true;
  if (pointer.Dispatch(route, MouseMessage::up, 50) ||
      pointer.Dispatch(route, MouseMessage::move, 53) || !pointer.pressed()) return false;
  route.reject = false;
  if (!pointer.Dispatch(route, MouseMessage::move, 54) || pointer.pressed() ||
      route.events[route.events.size() - 3].message != MouseMessage::up) return false;
  if (!pointer.Dispatch(route, MouseMessage::down, 55, 1) ||
      !pointer.Dispatch(route, MouseMessage::down, 56, 2) ||
      pointer.Release(route, 7) != 7 || pointer.pressed() || pointer.clicked() ||
      route.events.back().message != MouseMessage::leave) return false;
  // Activation retries one transient WindowFromPhysicalPoint miss without
  // reusing a stale target or touching the physical pointer.
  route.hit = 11;
  route.transient_misses = 1;
  if (!pointer.Dispatch(route, MouseMessage::down, 60) ||
      pointer.clicked() != 11 || pointer.pressed() != 1u) return false;
  if (!pointer.Dispatch(route, MouseMessage::up, 61) || pointer.pressed()) return false;
  return true;
}

struct TestDisplay {
  std::string kind;
  int left, top, width, height;
};

struct FakeCursor {
  CursorBounds desktop{-1920, 0, 3840, 1080};
  CursorBounds current = desktop;
  int writes = 0;
  std::optional<CursorBounds> Read() const { return current; }
  CursorBounds Desktop() const { return desktop; }
  bool Write(std::optional<CursorBounds> bounds) {
    ++writes;
    current = bounds.value_or(desktop);
    return true;
  }
};

bool CheckIsolation() {
  // The Explorer desktop covers both outputs. Only the hit position
  // identifies which display is being controlled.
  const CursorBounds shell{0,0,5360,1440}, output{3440,0,5360,1080};
  const CursorBounds physical{0,0,3440,1440}, child_area{3900,200,4700,500};
  if (!crossdesk::ContainsDisplayHit(output,shell,4265,454) ||
      !crossdesk::ContainsDisplayHit(output,child_area,4265,454) ||
      crossdesk::ContainsDisplayHit(output,physical,4265,454) ||
      crossdesk::ContainsDisplayHit(output,shell,3439,454) ||
      crossdesk::ContainsDisplayHit(output,shell,5360,454) ||
      crossdesk::ContainsDisplayHit(output,shell,4265,1080)) return false;
  std::vector<TestDisplay> displays{
      {"physical", -1920, 0, 1920, 1080}, {"physical", 0, 0, 1920, 1080}};
  if (PhysicalCursorBounds(displays, 500, 0)) return false;
  displays.push_back({"virtual", 1920, 0, 1920, 1080});
  const auto target = PhysicalCursorBounds(displays, -1, 0);
  if (!target || !(*target == CursorBounds{-1920, 0, 1920, 1080}) ||
      PhysicalCursorBounds(displays, 1920, 0)) return false;
  std::swap(displays[1].left, displays[2].left);
  const auto split = PhysicalCursorBounds(displays, 2200, 100);
  if (!split || !(*split == CursorBounds{1920, 0, 3840, 1080})) return false;
  FakeCursor cursor;
  PhysicalCursorIsolation isolation;
  int inventory, child;
  if (!isolation.Update(&inventory, target, cursor) ||
      !isolation.Update(&child, target, cursor) ||
      !isolation.Update(&inventory, target, cursor) ||
      cursor.writes != 1 || !(cursor.current == *target)) return false;
  if (!isolation.Update(&inventory, std::nullopt, cursor) || cursor.writes != 1 ||
      !isolation.Update(&child, std::nullopt, cursor) || cursor.writes != 2 ||
      !(cursor.current == cursor.desktop)) return false;
  if (!isolation.Update(&inventory, target, cursor)) return false;
  const CursorBounds external{10, 10, 80, 80};
  cursor.current = external;
  if (!isolation.Update(&inventory, target, cursor) ||
      !isolation.Update(&inventory, std::nullopt, cursor) ||
      !(cursor.current == external) || cursor.writes != 3) return false;
  return true;
}

std::filesystem::path FindRepoRoot() {
  std::filesystem::path current = std::filesystem::current_path();
  while (!current.empty()) {
    if (std::filesystem::exists(current / "xmake.lua") &&
        std::filesystem::exists(
            current /
            "apps/desktop/src/platform/windows/input/mouse/mouse_controller.cpp")) {
      return current;
    }
    current = current.parent_path();
  }
  return {};
}

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return {};
  }

  std::ostringstream stream;
  stream << file.rdbuf();
  return stream.str();
}

bool ExpectContains(const char* name, const std::string& value,
                    const std::string& expected) {
  if (value.find(expected) != std::string::npos) {
    return true;
  }

  std::cerr << name << " missing expected text: " << expected << "\n";
  return false;
}

bool ExpectNotContains(const char* name, const std::string& value,
                       const std::string& forbidden) {
  if (value.find(forbidden) == std::string::npos) {
    return true;
  }

  std::cerr << name << " unexpectedly contains: " << forbidden << "\n";
  return false;
}

}  // namespace

int main() {
  const std::filesystem::path repo_root = FindRepoRoot();
  if (repo_root.empty()) {
    std::cerr << "failed to locate repository root\n";
    return 1;
  }

  const std::string mouse_controller = ReadFile(
      repo_root / "apps/desktop/src/platform/windows/input/mouse/mouse_controller.cpp");
  const std::string mouse_controller_header = ReadFile(
      repo_root / "apps/desktop/src/platform/windows/input/mouse/mouse_controller.h");
  const std::string display_desktop = ReadFile(
      repo_root / "apps/mao/display_desktop.cpp");

  bool ok = CheckIsolation();
  if (!ok) std::cerr << "Physical cursor isolation lifecycle failed\n";
  if (!CheckIndependentMouse()) {
    std::cerr << "Independent mouse message routing failed\n";
    ok = false;
  }
  ok &= ExpectContains("mouse_controller.cpp", mouse_controller,
                       "INPUT ip = {0};");
  ok &= ExpectContains("mouse_controller.cpp", mouse_controller,
                       "SendInput failed for mouse");
  ok &= ExpectContains("mouse_controller.h", mouse_controller_header,
                       "SendMouseCommandForDisplay");
  ok &= ExpectContains("mouse_controller.cpp", mouse_controller,
                       "SendSyntheticMouseCommand");
  const auto start = mouse_controller.find("struct PlatformMouseController::WindowRoute");
  const auto end = mouse_controller.find("int PlatformMouseController::Destroy()", start);
  const auto send = mouse_controller.find("int PlatformMouseController::SendSyntheticMouseCommand(");
  if (start == std::string::npos || end == std::string::npos || send == std::string::npos) return 1;
  const auto independent = mouse_controller.substr(start, end - start) + mouse_controller.substr(send);
  ok &= ExpectContains("independent pointer", independent, "PostMessageW(target.window,");
  for (const auto* forbidden : {"PT_TOUCH", "inject_touch", "SendInput", "SetCursorPos",
                                 "SetCapture(", "SetForegroundWindow(", "ClipCursor("})
    ok &= ExpectNotContains("independent pointer", independent, forbidden);
  ok &= ExpectContains("display_desktop.cpp", display_desktop,
                       "ClipCursor(");
  ok &= ExpectNotContains("display_desktop.cpp", display_desktop,
                          "SetCursorPos(");
  ok &= ExpectContains("display_desktop.cpp", display_desktop,
                       "ConfigurePhysicalMouseIsolation");
  ok &= ExpectContains("display_desktop.cpp", display_desktop,
                       "RestorePhysicalMouseIsolation");
  ok &= ExpectContains("display_desktop.cpp", display_desktop,
                       "PhysicalCursorBounds(displays_,");
  ok &= ExpectContains("display_desktop.cpp", display_desktop,
                       "action, display_index_, true)");
  ok &= ExpectContains("display_desktop.cpp", display_desktop,
                       "SendMouseCommandForDisplay(");
  ok &= ExpectNotContains("display_desktop.cpp", display_desktop,
                          "DISPLAY1");
  return ok ? 0 : 1;
}
