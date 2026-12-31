// SPDX-License-Identifier: GPL-3.0-only
#include "../src/platform/windows/input/mouse/virtual_launch.h"
#include "../src/platform/windows/input/mouse/virtual_window_input.h"
#include "../src/platform/windows/input/mouse/virtual_caption_drag.h"
#include "../src/platform/windows/input/mouse/taskbar_action.h"
#include "../src/platform/windows/virtual_display/vdd_display.h"
#include <array>
#include <climits>
#include <iostream>
#include <string_view>

namespace {
// Do not emit raw class strings. Unknown classes can be application-defined.
const char* WindowKind(HWND window) {
  wchar_t name[128]{};
  if (!GetClassNameW(window, name, ARRAYSIZE(name))) return "unavailable";
  const std::wstring_view kind(name);
  if (kind == L"CASCADIA_HOSTING_WINDOW_CLASS") return "terminal";
  if (kind == L"DRAG_BAR_WINDOW_CLASS" || kind == L"CASCADIA_DRAG_BAR_WINDOW_CLASS") return "drag_bar";
  if (kind == L"Windows.UI.Composition.DesktopWindowContentBridge") return "desktop_bridge";
  if (kind == L"Microsoft.UI.Content.DesktopChildSiteBridge") return "child_bridge";
  if (kind == L"Windows.UI.Input.InputSite.WindowClass") return "windows_input_site";
  if (kind == L"Microsoft.UI.Input.InputSite.WindowClass") return "microsoft_input_site";
  if (kind == L"InputSiteWindowClass") return "input_site";
  if (kind == L"Windows.UI.Core.CoreWindow") return "core_window";
  if (kind == L"ConsoleWindowClass") return "console";
  return "other";
}

// All node and thread numbers are local to this one diagnostic snapshot.
struct TerminalTree {
  std::array<HWND,64> nodes{};
  std::array<DWORD,64> threads{};
  size_t count = 0;
  bool truncated = false;

  size_t Index(HWND window) const {
    for (size_t i = 0; i < count; ++i)
      if (nodes[i] == window) return i + 1;
    return 0;
  }
  static BOOL CALLBACK Append(HWND window, LPARAM param) {
    auto& tree = *reinterpret_cast<TerminalTree*>(param);
    if (tree.Index(window)) return TRUE;
    if (tree.count == tree.nodes.size()) {
      tree.truncated = true;
      return FALSE;
    }
    tree.nodes[tree.count++] = window;
    return TRUE;
  }
  size_t ThreadIndex(DWORD thread) {
    for (size_t i = 0; i < count; ++i) {
      if (!threads[i]) threads[i] = thread;
      if (threads[i] == thread) return i + 1;
    }
    return 0;
  }
};

void PrintHitTest(HWND window, POINT point) {
  if (point.x < SHRT_MIN || point.x > SHRT_MAX || point.y < SHRT_MIN || point.y > SHRT_MAX) {
    std::cout << "out_of_range";
    return;
  }
  DWORD_PTR result{};
  if (!SendMessageTimeoutW(window, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y),
                           SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT, 40, &result)) {
    std::cout << "unavailable";
    return;
  }
  const auto code = static_cast<LRESULT>(result);
  if (code >= HTERROR && code <= HTHELP) std::cout << code;
  else std::cout << "other";
}
}  // namespace

// Optional read-only acceptance on the named virtual display. Do not access
// terminal text, window titles or commands. Never launch, activate or move.
static int ProbeTerminal(const std::wstring& display, POINT point) {
  using namespace crossdesk;
  using namespace crossdesk::virtual_launch;
  ScopedWindowsPhysicalCoordinates dpi;
  const auto monitor = MonitorFromPoint(point, MONITOR_DEFAULTTONULL);
  MONITORINFOEXW target{};
  target.cbSize = sizeof(target);
  if (!dpi.active() || !monitor || !GetMonitorInfoW(monitor, &target) ||
      display != target.szDevice || !IsVddDisplayDevice(display)) return 30;
  const auto hit = WindowFromPhysicalPoint(point);
  const auto root = GetAncestor(hit, GA_ROOT);
  DWORD pid{};
  WINDOWINFO info{sizeof(info)};
  if (!root || !IsAppWindow(root, info) || !GetWindowThreadProcessId(root, &pid)) return 31;
  shell_launch::detail::Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
  if (!process || !SameLogin(process.get()) || !IsTerminal(root, process.get())) return 32;
  if (MonitorFromWindow(root, MONITOR_DEFAULTTONULL) != monitor) return 33;
  auto rect = [](RECT r) {
    std::cout << r.left << "," << r.top << ".." << r.right << "," << r.bottom;
  };
  std::cout << "Verified virtual Terminal work=";
  rect(target.rcWork);
  std::cout << " window=";
  rect(info.rcWindow);
  TerminalTree tree;
  tree.nodes[tree.count++] = root;
  if (hit != root) tree.nodes[tree.count++] = hit;
  EnumChildWindows(root, TerminalTree::Append, reinterpret_cast<LPARAM>(&tree));
  DWORD hit_pid{};
  const auto hit_thread = GetWindowThreadProcessId(hit, &hit_pid);
  const auto root_thread = GetWindowThreadProcessId(root, nullptr);
  std::cout << " point=" << point.x << "," << point.y
            << " root=1 hit=" << tree.Index(hit) << " child=" << (hit != root)
            << " same_process=" << (hit_pid == pid)
            << " same_thread=" << (hit_thread == root_thread)
            << " nodes=" << tree.count << " truncated=" << tree.truncated << "\n";
  for (size_t i = 0; i < tree.count; ++i) {
    const auto window = tree.nodes[i];
    DWORD node_pid{};
    const auto thread = GetWindowThreadProcessId(window, &node_pid);
    WINDOWINFO node{sizeof(node)};
    if (!thread || node_pid != pid || GetAncestor(window, GA_ROOT) != root ||
        !GetWindowInfo(window, &node)) {
      std::cout << "node=" << i+1 << " skipped=1\n";
      continue;
    }
    GUITHREADINFO gui{sizeof(gui)};
    const bool known = GetGUIThreadInfo(thread, &gui) != FALSE;
    const bool visible = IsWindowVisible(window) != FALSE;
    const bool contains = PtInRect(&node.rcWindow, point) != FALSE;
    std::cout << "node=" << i+1
              << " parent=" << (window == root ? 0 : tree.Index(GetAncestor(window, GA_PARENT)))
              << " class=" << WindowKind(window) << " thread=" << tree.ThreadIndex(thread)
              << " gui_known=" << known << " focused=" << (known && gui.hwndFocus == window)
              << " active=" << (known && gui.hwndActive == window)
              << " visible=" << visible << " enabled=" << !!IsWindowEnabled(window)
              << " contains=" << contains << " rect=";
    rect(node.rcWindow);
    std::cout << " client=";
    rect(node.rcClient);
    std::cout << " nchittest=";
    // Limit synchronous queries to the verified root and actual point target.
    if ((window == root || window == hit) && visible && contains &&
        WindowFromPhysicalPoint(point) == hit && MonitorFromPoint(point, MONITOR_DEFAULTTONULL) == monitor &&
        GetWindowThreadProcessId(window, &node_pid) == thread && node_pid == pid &&
        GetAncestor(window, GA_ROOT) == root)
      PrintHitTest(window, point);
    else std::cout << "skipped";
    std::cout << "\n";
  }
  // Check the exact production routing gates, without posting any input.
  const auto site = window_input::KeyboardSite(root, hit, pid, monitor, target.rcMonitor);
  VirtualCaptionDrag drag;
  const bool eligible = drag.Begin(hit, root, monitor, target.rcMonitor, point, true);
  drag.Cancel();
  std::cout << "keyboard_site=" << tree.Index(site) << " caption_drag=" << eligible << "\n";
  if (!site || !tree.Index(site)) return 42;
  return Contains(target.rcWork, info.rcWindow) ? 0 : 33;
}

int main(int argc, char** argv) {
  if (argc == 5 && std::string(argv[1]) == "--probe-terminal") {
    const std::string name = std::string("\\\\.\\") + argv[2];
    return ProbeTerminal(std::wstring(name.begin(), name.end()),
                         {std::stol(argv[3]), std::stol(argv[4])});
  }
  if (argc != 1) return 34;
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
  app.uninterrupted = false;
  app.matching_app = true;
  if (!Matches(app)) return 42;  // Processless packaged shell launch is valid when identity is exact.
  app.has_process = app.exact_process = true;
  if (!Matches(app)) return 7;
  app.existed = true;
  if (Matches(app)) return 8;
  app.existed = app.exact_process = false;
  app.matching_app = true;
  if (Matches(app)) return 9;  // Same app cannot override a PID or birth-time mismatch.
  app.has_process = false;
  if (!Matches(app)) return 20;  // Exact new processless shell identity remains valid.
  app.uninterrupted = false;
  app.specific_launch = false;
  app.matching_app = false;
  if (Matches(app)) return 21;
  app.uninterrupted = true;
  if (!Matches(app)) return 22;
  app.user_moving = true;
  if (Matches(app)) return 10;
  app.user_moving = app.same_login = false;
  if (Matches(app)) return 11;
  app.same_login = true;
  app.app_window = false;
  if (Matches(app)) return 12;
  if (!CanObserveLaunch(false, true, false) ||
      CanObserveLaunch(false, false, false) ||
      !CanObserveLaunch(true, false, false) ||
      !CanObserveLaunch(false, false, true))
    return 43;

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
  using namespace crossdesk::shell_menu;
  if (Identify(L"Display", {}) != App::settings || Identify(L"Personalize", {}) != App::settings ||
      Identify(L"OpenTerminalHere", {}) != App::terminal ||
      Identify(L"WindowsTerminalOpenHere", {}) != App::terminal ||
      Identify(L"13865", L"\u5728\u7ec8\u7aef\u4e2d\u6253\u5f00") != App::terminal ||
      Identify(L"600", L"\u5728\u7d42\u7aef\u6a5f\u4e2d\u958b\u555f") != App::terminal ||
      Identify(L"55003", L"Open in Terminal") != App::terminal ||
      Identify(L"33", L"Open in Windows Terminal") != App::terminal) return 35;
  if (Identify(L"13865", L"Something else") != App::unknown ||
      Identify(L"13865", L"Open in Terminal (other)") != App::unknown ||
      Identify(L"evil", L"Open in Terminal") != App::unknown ||
      Identify(L"", L"Open in Terminal") != App::unknown) return 36;
  const auto family = L"Microsoft.WindowsTerminal_8wekyb3d8bbwe";
  const auto host = L"CASCADIA_HOSTING_WINDOW_CLASS";
  if (!TerminalIdentity(host, family) ||
      !TerminalIdentity(host, L"Microsoft.WindowsTerminalPreview_8wekyb3d8bbwe") ||
      TerminalIdentity(L"ConsoleWindowClass", family) ||
      TerminalIdentity(host, L"Microsoft.WindowsTerminal_unknown")) return 37;
  if (Identify(L"12345", std::wstring_view(L"Open in Terminal\0extra", 22)) != App::unknown)
    return 41;
  down.pattern = Pattern::invoke;
  down.automation_id = L"12345";
  down.menu_app = App::terminal;
  changed = down;
  changed.menu_app = App::unknown;
  if (!gesture.Begin(down) || gesture.Finish(changed, send) || dispatched != 1) return 38;
  Evidence reused;
  reused.same_login = reused.app_window = reused.uninterrupted = true;
  reused.specific_launch = reused.shell_source = reused.matching_app = true;
  if (!Matches(reused)) return 39;
  reused.existed = true;
  if (Matches(reused)) return 40;
  std::cout << "Virtual display window placement checks passed\n";
}
