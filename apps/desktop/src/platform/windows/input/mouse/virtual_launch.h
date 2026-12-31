// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "shell_launch.h"
#include "shell_menu.h"
#include "../../windows_thread_dpi.h"
#include <dwmapi.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace crossdesk::virtual_launch {

inline bool SameLogin(HANDLE process) {
  auto self = shell_launch::detail::Logon(GetCurrentProcess());
  auto other = shell_launch::detail::Logon(process);
  return self && other && self->LowPart == other->LowPart && self->HighPart == other->HighPart;
}

inline bool Contains(RECT outer, RECT rect) {
  return !IsRectEmpty(&rect) && outer.left <= rect.left && outer.top <= rect.top &&
         outer.right >= rect.right && outer.bottom >= rect.bottom;
}

// Prefer the center, then the least obscured edge or corner. Only the new
// window moves. The taskbar and the other app windows keep their positions.
inline RECT Destination(RECT work, RECT original, bool maximized,
                        const std::vector<RECT>& occupied = {}) {
  if (IsRectEmpty(&work) || IsRectEmpty(&original)) return {};
  if (maximized) return work;
  const LONG w = (std::min)(original.right - original.left, work.right - work.left);
  const LONG h = (std::min)(original.bottom - original.top, work.bottom - work.top);
  const LONG x = work.left + (work.right - work.left - w) / 2;
  const LONG y = work.top + (work.bottom - work.top - h) / 2;
  RECT best{};
  std::int64_t least = INT64_MAX;
  for (auto top : {y, work.top, work.bottom - h}) {
    for (auto left : {x, work.left, work.right - w}) {
      RECT trial{left, top, left + w, top + h};
      std::int64_t overlap = 0;
      for (const auto& area : occupied) {
        RECT common{};
        if (IntersectRect(&common, &area, &trial))
          overlap += std::int64_t(common.right - common.left) * (common.bottom - common.top);
      }
      if (!overlap) return trial;
      if (overlap < least) {
        least = overlap;
        best = trial;
      }
    }
  }
  return best;
}

// A PID returned by dispatch is authoritative. A different process cannot
// qualify just because it runs the same executable. A shell activation without
// a PID and app-owned context commands need an uninterrupted input interval.
struct Evidence {
  bool existed = false, same_login = false, app_window = false, user_moving = false;
  bool has_process = false, exact_process = false;
  bool uninterrupted = false, specific_launch = false, matching_app = false;
  bool shell_source = false, same_thread = false, new_child = false;
};

inline bool Matches(const Evidence& e) {
  if (e.existed || !e.same_login || !e.app_window || e.user_moving) return false;
  if (e.has_process) return e.exact_process;
  // ShellExecuteEx may successfully activate a registered packaged app while
  // returning no process handle.  A processless shell launch is still safe to
  // attribute when the window is genuinely new and its AppUserModelId or
  // verified image matches the requested application.  The pre-launch window
  // snapshot above rejects activation of an existing physical window, while
  // the identity check prevents an unrelated Explorer child from being moved.
  if (e.specific_launch) return e.matching_app;
  if (!e.uninterrupted) return false;
  // Explorer services many unrelated launches. Its children are not evidence.
  return !e.shell_source && (e.same_thread || e.new_child);
}

// A launch observation may continue when its process handle is authoritative,
// when the shell dispatch supplied an exact application identity, or when the
// legacy uninterrupted-input proof is available.  Keeping this decision pure
// makes the processless packaged-app case explicit and testable.
inline bool CanObserveLaunch(bool has_process, bool specific_launch,
                             bool uninterrupted) {
  return has_process || specific_launch || uninterrupted;
}

inline std::optional<DWORD> LastInput() {
  LASTINPUTINFO input{sizeof(input)};
  if (!GetLastInputInfo(&input)) return {};
  return input.dwTime;
}

inline bool IsAppWindow(HWND window, WINDOWINFO& info) {
  if (!IsWindowVisible(window) || IsIconic(window) || GetWindow(window, GW_OWNER) ||
      GetAncestor(window, GA_ROOT) != window || !GetWindowInfo(window, &info) ||
      IsRectEmpty(&info.rcWindow) || (info.dwStyle & WS_CHILD) ||
      (info.dwExStyle & WS_EX_TOOLWINDOW) || !(info.dwStyle & (WS_CAPTION | WS_THICKFRAME)) ||
      window == GetShellWindow())
    return false;
  DWORD hidden = 0;
  return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &hidden, sizeof(hidden))) &&
         !hidden;
}

inline bool ChildOf(DWORD pid, DWORD parent) {
  shell_launch::detail::Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  if (snapshot.get() == INVALID_HANDLE_VALUE) return false;
  PROCESSENTRY32W item{sizeof(item)};
  if (Process32FirstW(snapshot.get(), &item)) do {
      if (item.th32ProcessID == pid) return item.th32ParentProcessID == parent;
    } while (Process32NextW(snapshot.get(), &item));
  return false;
}

inline bool IsTerminal(HWND window, HANDLE process) {
  wchar_t name[128]{}, family[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1]{};
  UINT32 size = ARRAYSIZE(family);
  return GetClassNameW(window, name, ARRAYSIZE(name)) &&
         GetPackageFamilyName(process, &size, family) == ERROR_SUCCESS &&
         shell_menu::TerminalIdentity(name, family);
}

inline bool HasIdentity(HANDLE process, const shell_launch::Result& app) {
  if (!app.app_id.empty()) {
    wchar_t id[APPLICATION_USER_MODEL_ID_MAX_LENGTH + 1]{};
    UINT32 size = ARRAYSIZE(id);
    if (GetApplicationUserModelId(process, &size, id) == ERROR_SUCCESS) return app.app_id == id;
  }
  if (app.image_path.empty()) return false;
  std::wstring image(32768, L'\0');
  DWORD size = static_cast<DWORD>(image.size());
  if (!QueryFullProcessImageNameW(process, 0, image.data(), &size)) return false;
  image.resize(size);
  return shell_launch::detail::SamePath(app.image_path, image);
}

struct Identity {
  HWND window{};
  DWORD pid{}, thread{};
  ULONG_PTR atom{};
  bool Current() const {
    DWORD current = 0;
    return thread && GetWindowThreadProcessId(window, &current) == thread && current == pid &&
           atom && GetClassLongPtrW(window, GCW_ATOM) == atom;
  }
};

// Per display controller. Only an authorized virtual-display input can arm
// this observation. Poll runs on the existing capture path under its session
// lock. No resident worker, global hook or work on an idle desktop.
class Placement {
 public:
  void Enable(int index) {
    if (index != index_ || index < 0) Cancel();
    index_ = index;
  }
  bool Enabled() const { return index_ >= 0; }
  using Report = void (*)(const char*);
  explicit Placement(Report report = nullptr) : report_(report) {}
  void Cancel(const char* reason = "cancelled") {
    if (report_ && pending_) report_(reason);
    pending_.reset();
  }

  bool Menu(HWND root, HMONITOR monitor, RECT display, bool shell,
            shell_menu::App command = shell_menu::App::unknown) {
    if (shell && command == shell_menu::App::unknown) {
      Cancel();
      return false;
    }
    return Begin(index_, root, monitor, display, shell, command, true);
  }

  bool MenuOnDisplay(int index, HWND root, HMONITOR monitor, RECT display, bool shell,
                     shell_menu::App command = shell_menu::App::unknown) {
    if (shell && command == shell_menu::App::unknown) {
      Cancel();
      return false;
    }
    return Begin(index, root, monitor, display, shell, command, false);
  }

 private:
  // Capture all pre-existing top-level handles, including hidden and minimized
  // ones, before invocation. Only a newly created, normal app window qualifies.
  bool Begin(int display_index, HWND root, HMONITOR monitor, RECT display, bool shell,
             shell_menu::App command = shell_menu::App::unknown,
             bool require_enabled = true) {
    Cancel();
    if ((require_enabled && !Enabled()) || display_index < 0 || !root || !monitor ||
        !IsWindowVisible(root)) return false;
    Observation o;
    o.display_index = display_index;
    o.monitor = monitor;
    o.output.cbSize = sizeof(o.output);
    if (!GetMonitorInfoW(monitor, &o.output) || !EqualRect(&display, &o.output.rcMonitor) ||
        IsRectEmpty(&o.output.rcWork))
      return false;
    o.source_thread = GetWindowThreadProcessId(root, &o.source_pid);
    if (!o.source_thread || !o.source_pid || o.source_pid == GetCurrentProcessId()) return false;
    RECT source{};
    if (!GetWindowRect(root, &source) || !Contains(display, source)) return false;
    o.source.reset(
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, o.source_pid));
    if (!o.source || !SameLogin(o.source.get())) return false;
    o.shell = shell;
    o.terminal = shell && command == shell_menu::App::terminal;
    if (o.terminal) {
      // The shell extension may delegate to a running Windows Terminal.
      // Attribute the new root to the verified package, not the launcher PID.
      o.specific = true;
    } else if (shell && command == shell_menu::App::settings) {
      wchar_t dir[MAX_PATH]{};
      const UINT size = GetSystemWindowsDirectoryW(dir, MAX_PATH);
      if (!size || size >= MAX_PATH) return false;
      o.app.image_path = std::wstring(dir) + L"\\ImmersiveControlPanel\\SystemSettings.exe";
      o.app.app_id =
          L"windows.immersivecontrolpanel_cw5n1h2txyewy!microsoft.windows.immersivecontrolpanel";
      o.specific = true;
    }
    o.before.reserve(256);
    if (!EnumWindows(Snapshot, reinterpret_cast<LPARAM>(&o))) return false;
    std::sort(o.before.begin(), o.before.end(), std::less<HWND>{});
    o.input = LastInput();
    o.foreground = GetForegroundWindow();
    GetSystemTimePreciseAsFileTime(&o.started);
    o.deadline = GetTickCount64() + (shell ? 4000 : 2000);
    pending_ = std::move(o);
    if (report_) report_(pending_->terminal ? "terminal_observed" :
                         shell ? "shell_observed" : "menu_observed");
    return true;
  }

 public:
  bool Open(HWND root, HMONITOR monitor, RECT display, const std::wstring& app_id) {
    return OpenOnDisplay(index_, root, monitor, display, app_id);
  }

  bool OpenOnDisplay(int index, HWND root, HMONITOR monitor, RECT display,
                     const std::wstring& app_id) {
    if (!Begin(index, root, monitor, display, true, shell_menu::App::unknown, false)) return false;
    auto result = shell_launch::Open(root, monitor, app_id);
    if (!result.dispatched) {
      Cancel("dispatch_failed");
      return false;
    }
    pending_->specific = true;
    pending_->app = std::move(result);
    // A display-bound launch may use a short-lived broker that hands the
    // window to an already running app process. Match the newly created
    // window by its verified identity instead of pinning observation to the
    // broker PID.
    pending_->app.pid = 0;
    pending_->app.created = {};
    return true;
  }

  void Poll(int index) {
    if (!pending_) return;
    auto& o = *pending_;
    const auto now = GetTickCount64();
    if (index != o.display_index || now >= o.deadline)
      return Cancel(o.queued ? "move_unconfirmed" : "expired");
    if (now < o.next) return;
    ScopedWindowsPhysicalCoordinates coordinates;
    MONITORINFOEXW current{};
    current.cbSize = sizeof(current);
    if (!coordinates.active() || !GetMonitorInfoW(o.monitor, &current) ||
        !EqualRect(&o.output.rcMonitor, &current.rcMonitor) ||
        std::wcscmp(o.output.szDevice, current.szDevice))
      return Cancel("display_changed");
    o.next = now + 65;
    if (o.queued) {
      // SetWindowPos is asynchronous. Verify the actual result without
      // retrying a move or selecting a replacement HWND.
      const auto& id = *o.candidate;
      WINDOWINFO info{sizeof(info)};
      if (!id.Current() || !IsAppWindow(id.window, info)) return Cancel("stale_window");
      if (MonitorFromWindow(id.window, MONITOR_DEFAULTTONULL) == o.monitor &&
          (Contains(current.rcMonitor, info.rcWindow) || IsZoomed(id.window)))
        return Cancel("move_confirmed");
      return;
    }
    if (WaitForSingleObject(o.source.get(), 0) != WAIT_TIMEOUT) return Cancel("source_exited");
    // A packaged shell activation can legitimately return without a process
    // handle.  In that case `specific` is set by Open() and Consider() will
    // still require an exact AppUserModelId or image identity on a newly
    // created window.  Requiring the old Explorer input interval here made
    // every processless package launch cancel before identity matching could
    // run, which left the new window on the physical display.
    const bool final_uninterrupted = !o.app.pid && !o.specific && o.Uninterrupted();
    if (!CanObserveLaunch(o.app.pid != 0, o.specific, final_uninterrupted))
      return Cancel("input_changed");
    // Require a unique, stable candidate on two consecutive capture polls.
    // Never retry a move after a user or the app has repositioned the window.
    const auto previous = o.candidate;
    o.candidate.reset();
    if (!EnumWindows(Consider, reinterpret_cast<LPARAM>(&o))) return Cancel("ambiguous");
    if (!o.candidate) return;
    if (!previous) return;
    const auto& id = *o.candidate;
    if (previous->window != id.window || !previous->Current()) return Cancel("candidate_changed");
    WINDOWINFO info{sizeof(info)};
    if (!id.Current() || !IsAppWindow(id.window, info)) return Cancel("stale_window");
    auto& old = info.rcWindow;
    if (MonitorFromWindow(id.window, MONITOR_DEFAULTTONULL) == o.monitor &&
        (Contains(current.rcWork, old) || IsZoomed(id.window)))
      return Cancel("already_on_output");
    GUITHREADINFO gui{sizeof(gui)};
    if (!GetGUIThreadInfo(id.thread, &gui) || gui.hwndMoveSize == id.window) return Cancel("busy");
    // Collect geometry only after a match, never on idle frames or each click.
    Occupancy occupied{id.window, current.rcWork};
    if (!EnumWindows(Collect, reinterpret_cast<LPARAM>(&occupied))) return Cancel("layout_changed");
    const auto dest =
        Destination(current.rcWork, old, IsZoomed(id.window) != FALSE, occupied.areas);
    RECT last{};
    if (!id.Current() || !GetWindowRect(id.window, &last) || !EqualRect(&old, &last) ||
        IsRectEmpty(&dest) || !IsWindowVisible(id.window) || IsIconic(id.window))
      return Cancel("bounds_changed");
    const bool uninterrupted = !o.app.pid && !o.specific && o.Uninterrupted();
    if (!CanObserveLaunch(o.app.pid != 0, o.specific, uninterrupted))
      return Cancel("input_changed");
    const auto queued = SetWindowPos(id.window, HWND_TOP, dest.left, dest.top,
                                     dest.right - dest.left, dest.bottom - dest.top,
                                     SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS);
    if (!queued) return Cancel("move_rejected");
    o.queued = true;
    o.deadline = now + 1200;
    if (report_) report_("move_queued");
  }

 private:
  struct Occupancy {
    HWND skip;
    RECT work;
    std::vector<RECT> areas;
  };
  static BOOL CALLBACK Collect(HWND window, LPARAM data) noexcept try {
    auto& layout = *reinterpret_cast<Occupancy*>(data);
    RECT bounds{}, common{};
    WINDOWINFO info{sizeof(info)};
    if (window != layout.skip && GetWindowRect(window, &bounds) &&
        IntersectRect(&common, &layout.work, &bounds) && IsAppWindow(window, info))
      layout.areas.push_back(common);
    return TRUE;
  } catch (...) {
    return FALSE;
  }

  struct Observation {
    int display_index = -1;
    HMONITOR monitor{};
    MONITORINFOEXW output{};
    DWORD source_thread{}, source_pid{};
    bool shell{}, specific{}, terminal{}, queued{};
    FILETIME started{};
    ULONGLONG deadline{}, next{};
    std::optional<DWORD> input;
    HWND foreground{};
    // Pointer motion over MAO also updates GetLastInputInfo. It must not
    // cancel an app-owned menu command while focus stays outside that app.
    bool Uninterrupted() const {
      const auto current = LastInput();
      if (!input || !current) return false;
      if (input == current) return true;
      DWORD active = 0;
      if (terminal) {
        const auto current_foreground = GetForegroundWindow();
        if (!current_foreground || !GetWindowThreadProcessId(current_foreground, &active))
          return false;
        shell_launch::detail::Handle process(
            OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, active));
        if (!process) return false;
        const bool terminal_active = IsTerminal(current_foreground, process.get());
        if (current_foreground == foreground) return !terminal_active;
        // Terminal itself can become foreground during launch. Never accept
        // a switch to a pre-existing physical Terminal or a different app.
        return terminal_active && !std::binary_search(before.begin(), before.end(),
                                                       current_foreground, std::less<HWND>{});
      }
      return !shell && foreground && foreground == GetForegroundWindow() &&
             GetWindowThreadProcessId(foreground, &active) && active != source_pid;
    }
    shell_launch::detail::Handle source;
    shell_launch::Result app;
    std::vector<HWND> before;
    std::optional<Identity> candidate;
  };
  static BOOL CALLBACK Snapshot(HWND window, LPARAM data) noexcept try {
    reinterpret_cast<Observation*>(data)->before.push_back(window);
    return TRUE;
  } catch (...) {
    return FALSE;
  }

  static BOOL CALLBACK Consider(HWND window, LPARAM data) noexcept try {
    auto& o = *reinterpret_cast<Observation*>(data);
    if (std::binary_search(o.before.begin(), o.before.end(), window, std::less<HWND>{}))
      return TRUE;
    WINDOWINFO info{sizeof(info)};
    if (!IsAppWindow(window, info)) return TRUE;
    Identity id;
    id.window = window;
    id.thread = GetWindowThreadProcessId(window, &id.pid);
    id.atom = GetClassLongPtrW(window, GCW_ATOM);
    if (!id.thread || !id.pid || id.pid == GetCurrentProcessId() || !id.atom) return TRUE;
    shell_launch::detail::Handle process(
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id.pid));
    if (!process || !SameLogin(process.get())) return TRUE;
    Evidence e;
    e.same_login = e.app_window = true;
    e.specific_launch = o.specific;
    e.shell_source = o.shell;
    e.same_thread = id.pid == o.source_pid && id.thread == o.source_thread;
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(process.get(), &created, &exited, &kernel, &user)) return TRUE;
    const bool fresh = CompareFileTime(&created, &o.started) >= 0;
    e.has_process = o.app.pid != 0;
    e.exact_process =
        fresh && o.app.pid == id.pid && CompareFileTime(&created, &o.app.created) == 0;
    e.uninterrupted = o.Uninterrupted();
    e.matching_app = !e.has_process && o.specific &&
        (o.terminal ? IsTerminal(window, process.get()) : HasIdentity(process.get(), o.app));
    e.new_child = !o.specific && fresh && ChildOf(id.pid, o.source_pid);
    if (!Matches(e)) return TRUE;
    if (o.candidate) return FALSE;  // multiple plausible windows: cancel
    o.candidate = id;
    return TRUE;
  } catch (...) {
    return FALSE;
  }

  Report report_;
  int index_ = -1;
  std::optional<Observation> pending_;
};

}  // namespace crossdesk::virtual_launch
