#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace {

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

  bool ok = true;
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
  ok &= ExpectNotContains("display_desktop.cpp", display_desktop,
                          "ClipCursor(");
  ok &= ExpectNotContains("display_desktop.cpp", display_desktop,
                          "SetCursorPos(");
  ok &= ExpectNotContains("display_desktop.cpp", display_desktop,
                          "ConfigurePhysicalMouseIsolation");
  ok &= ExpectNotContains("display_desktop.cpp", display_desktop,
                          "RestorePhysicalMouseIsolation");
  ok &= ExpectContains("display_desktop.cpp", display_desktop,
                       "SendMouseCommandForDisplay(action, display_index_, true)");
  ok &= ExpectContains("display_desktop.cpp", display_desktop,
                       "SendMouseCommandForDisplay(");
  ok &= ExpectNotContains("display_desktop.cpp", display_desktop,
                          "DISPLAY1");
  return ok ? 0 : 1;
}
