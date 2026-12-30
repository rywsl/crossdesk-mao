#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "../../mao/physical_cursor_isolation.h"

namespace {
using crossdesk::mao::CursorBounds;
using crossdesk::mao::PhysicalCursorBounds;
using crossdesk::mao::PhysicalCursorIsolation;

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
  ok &= ExpectContains("mouse_controller.cpp", mouse_controller,
                       "INPUT ip = {0};");
  ok &= ExpectContains("mouse_controller.cpp", mouse_controller,
                       "SendInput failed for mouse");
  ok &= ExpectContains("mouse_controller.h", mouse_controller_header,
                       "SendMouseCommandForDisplay");
  ok &= ExpectContains("mouse_controller.cpp", mouse_controller,
                       "SendSyntheticMouseCommand");
  ok &= ExpectContains("mouse_controller.cpp", mouse_controller,
                       "create_touch(PT_TOUCH, 1");
  ok &= ExpectContains("mouse_controller.cpp", mouse_controller,
                       "Independent virtual-display pointer injection failed");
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
