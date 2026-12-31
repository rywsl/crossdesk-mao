// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "shell_menu.h"
#include "shell_launch.h"

#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace crossdesk::taskbar_detail {

enum class Pattern { none, invoke, toggle, expand, select, launch };
inline constexpr wchar_t kAppPrefix[] = L"Appid: ";
inline constexpr auto kPrefixSize = std::size(kAppPrefix) - 1;

inline bool IsAppButton(const std::wstring& id) {
  return id.size() > kPrefixSize && id.rfind(kAppPrefix, 0) == 0;
}

// StartMenuExperienceHost exposes the same AppUserModelID without the
// taskbar's ``Appid: `` decoration.  Shell menu command ids are deliberately
// excluded because invoking those through the direct application launcher
// would lose their command context.
#ifdef _WIN32
inline bool IsStableApplicationId(const std::wstring& id) {
  return !id.empty() && !shell_menu::NumericId(id) && shell_launch::detail::ValidId(
      IsAppButton(id) ? id.substr(kPrefixSize) : id);
}
#endif

inline Pattern MenuPattern(bool expandable, bool invoke, bool toggle, bool select) {
  if (expandable) return Pattern::expand;
  if (invoke) return Pattern::invoke;
  if (toggle) return Pattern::toggle;
  return select ? Pattern::select : Pattern::none;
}

inline Pattern ChoosePattern(bool invoke, bool toggle) {
  return invoke ? Pattern::invoke : toggle ? Pattern::toggle : Pattern::none;
}

struct Point { long x, y; };
struct Bounds {
  long left, top, right, bottom;
  bool Contains(Point p) const {
    return left <= p.x && p.x < right && top <= p.y && p.y < bottom;
  }
  bool Contains(const Bounds& b) const {
    return left <= b.left && top <= b.top && b.right <= right && b.bottom <= bottom;
  }
  bool operator==(const Bounds& b) const {
    return left == b.left && top == b.top && right == b.right && bottom == b.bottom;
  }
};

struct Target {
  std::uintptr_t root, monitor;
  unsigned long pid, thread;
  Bounds display, bounds;
  Point point;
  std::vector<int> runtime_id;
  Pattern pattern;
  std::uintptr_t owner = 0;
  std::wstring automation_id;
  shell_menu::App menu_app = shell_menu::App::unknown;

  bool Valid() const {
    return root && monitor && pid && thread && !runtime_id.empty() &&
           pattern != Pattern::none && display.Contains(bounds) && bounds.Contains(point);
  }
};

class Gesture {
 public:
  bool Begin(const Target& target) {
    Cancel();
    if (!target.Valid()) return false;
    pending_ = target;
    return true;
  }

  template <typename Execute>
  bool Finish(const Target& current, Execute execute) {
    auto down = std::exchange(pending_, std::nullopt);
    if (!down || !current.Valid() || current.root != down->root ||
        current.owner != down->owner || !(current.bounds == down->bounds) ||
        current.monitor != down->monitor || current.pid != down->pid ||
        current.thread != down->thread || !(current.display == down->display) ||
        current.runtime_id != down->runtime_id || current.pattern != down->pattern ||
        current.automation_id != down->automation_id || current.menu_app != down->menu_app ||
        !down->bounds.Contains(current.point)) return false;
    const auto dx = std::int64_t(current.point.x) - down->point.x;
    const auto dy = std::int64_t(current.point.y) - down->point.y;
    if (dx < -4 || dx > 4 || dy < -4 || dy > 4) return false;
    return execute(current.pattern);
  }

  void Cancel() { pending_.reset(); }

 private:
  std::optional<Target> pending_;
};

}  // namespace crossdesk::taskbar_detail

#ifdef _WIN32
#include <Windows.h>
#include <UIAutomation.h>
#include <wrl/client.h>
#include <cwchar>

#include "../../windows_thread_dpi.h"

namespace crossdesk {

class DisplayAction {
  template <typename T> using Ptr = Microsoft::WRL::ComPtr<T>;
  using Target = taskbar_detail::Target;
  using Pattern = taskbar_detail::Pattern;
  using Bounds = taskbar_detail::Bounds;

 public:
  enum class Kind { taskbar, popup };
  explicit DisplayAction(Kind kind = Kind::taskbar) : kind_(kind) {}

  // Popup windows have their own native root, including each submenu.
  // Only menu items inside this root can be acted on. No process allow list.
  static bool IsPopup(HWND root) {
    wchar_t name[96]{};
    return root && GetClassNameW(root, name, 96) &&
           (!std::wcscmp(name, L"Microsoft.UI.Content.PopupWindowSiteBridge") ||
            !std::wcscmp(name, L"Xaml_WindowedPopupClass") ||
            !std::wcscmp(name, L"#32768"));
  }

  // WinUI routes popup keys to an input-site child of the owner island.
  // This HWND can be invisible or zero-sized; gate it on the actual visible
  // popup and its verified owner chain, never on the global foreground.
  static HWND PopupKeyboard(HWND root, RECT display, POINT point) {
    RECT rect{};
    DWORD pid = 0;
    const auto thread = GetWindowThreadProcessId(root, &pid);
    if (!thread || !pid || !IsPopup(root) || !IsWindowVisible(root) ||
        !IsWindowEnabled(root) || !GetWindowRect(root, &rect) ||
        !PtInRect(&rect, point) || !PtInRect(&display, point) ||
        GetAncestor(WindowFromPhysicalPoint(point), GA_ROOT) != root) return nullptr;
    auto same_thread = [&](HWND window) {
      DWORD process = 0;
      return window && GetWindowThreadProcessId(window, &process) == thread && pid == process;
    };
    GUITHREADINFO info{sizeof(info)};
    if (!GetGUIThreadInfo(thread, &info)) return nullptr;
    const auto focus = info.hwndFocus;
    const auto owner = GetWindow(root, GW_OWNER);
    if (same_thread(focus) && IsWindowEnabled(focus)) {
      const HWND focus_root = GetAncestor(focus, GA_ROOT);
      if (focus_root == root) return focus;
      wchar_t name[96]{};
      if (same_thread(owner) && focus_root == owner &&
          GetClassNameW(focus, name, 96) && !std::wcscmp(name, L"InputSiteWindowClass"))
        return focus;
    }
    // Classic popup loops may own the menu without giving its HWND focus.
    if ((info.flags & GUI_POPUPMENUMODE) && same_thread(info.hwndMenuOwner))
      return root;
    return nullptr;
  }

  static bool IsTaskbar(HWND root) {
    if (!root || GetAncestor(root, GA_ROOT) != root || !IsWindowVisible(root) ||
        !IsWindowEnabled(root)) return false;
    wchar_t name[64]{};
    if (!GetClassNameW(root, name, 64) ||
        (std::wcscmp(name, L"Shell_SecondaryTrayWnd") && std::wcscmp(name, L"Shell_TrayWnd")))
      return false;
    DWORD shell = 0, pid = 0;
    return GetWindowThreadProcessId(GetShellWindow(), &shell) &&
           GetWindowThreadProcessId(root, &pid) && shell && shell == pid;
  }

  // Windows 11's Start menu is hosted by StartMenuExperienceHost rather than
  // Explorer.  Its app items are popup controls, so an unresolved Invoke
  // would otherwise let the shell choose the physical pointer's monitor.
  // Identify that host only for the launch gate.  Ordinary application menus
  // keep their normal event routing.
  static bool IsStartMenu(HWND root) {
    if (!root || !IsPopup(root)) return false;
    const auto is_host = [](HWND window) {
      DWORD pid = 0;
      if (!window || !GetWindowThreadProcessId(window, &pid) || !pid) return false;
      HANDLE raw = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
      if (!raw) return false;
      struct Close {
        void operator()(HANDLE value) const { CloseHandle(value); }
      };
      std::unique_ptr<void, Close> process(raw);
      wchar_t path[32768]{};
      DWORD size = ARRAYSIZE(path);
      if (!QueryFullProcessImageNameW(process.get(), 0, path, &size) || !size) return false;
      std::wstring image(path, size);
      const auto slash = image.find_last_of(L"\\/");
      if (slash != image.npos) image.erase(0, slash + 1);
      return _wcsicmp(image.c_str(), L"StartMenuExperienceHost.exe") == 0;
    };
    if (is_host(root)) return true;
    return is_host(GetWindow(root, GW_OWNER));
  }

  // Caller supplies the authorized monitor's full physical-pixel rectangle,
  // the hit root and the original screen-space left-down point.
  // Only a false Begin permits ordinary window-message routing.
  bool Begin(HWND root, RECT display, POINT physical, bool virtual_apps = false) {
    virtual_apps_ = virtual_apps;
    display_bound_ = true;
    Cancel();
    return Resolve(root, display, physical, [&](const Target& hit, const Action&) {
      return gesture_.Begin(hit);
    });
  }

  // Call only for the paired left-up in the same physical coordinate system.
  // Consume the down even on failure. Never retry or synthesize a second click.
  template <typename Launch, typename ObserveMenu>
  bool Finish(HWND root, RECT display, POINT physical, Launch launch, ObserveMenu observe) {
    auto gesture = std::exchange(gesture_, {});
    return Resolve(root, display, physical, [&](const Target& hit, const Action& action) {
      return gesture.Finish(hit, [&](Pattern pattern) {
        if (pattern == Pattern::launch) {
          // Taskbar and Start-menu items use the same AppUserModelID
          // identity, but the shell exposes the taskbar form with an
          // ``Appid: `` prefix.  Always hand the normalized identity to the
          // display-bound launcher.  The launcher performs the final
          // registration and image verification, so an unknown automation
          // id cannot fall back to Explorer's physical-screen Invoke path.
          const auto app_id = taskbar_detail::IsAppButton(hit.automation_id)
              ? hit.automation_id.substr(taskbar_detail::kPrefixSize)
              : hit.automation_id;
          return !app_id.empty() && launch(app_id);
        }
        if (virtual_apps_ && pattern == Pattern::invoke && kind_ == Kind::popup &&
            IsStartMenu(root) && hit.menu_app == shell_menu::App::unknown &&
            !taskbar_detail::IsStableApplicationId(hit.automation_id))
          return false;
        if (display_bound_ && pattern == Pattern::invoke && kind_ == Kind::popup)
          observe(hit.menu_app);
        switch (pattern) {
          case Pattern::expand: return action.Expand();
          case Pattern::invoke: return SUCCEEDED(action.invoke->Invoke());
          case Pattern::toggle: return SUCCEEDED(action.toggle->Toggle());
          case Pattern::select: return SUCCEEDED(action.select->Select());
          default: return false;
        }
      });
    });
  }

  // Re-resolve on every click, but do not walk a whole UIA tree per pixel of
  // mouse motion. A hover may only expand a parent, never activate a leaf.
  void Hover(HWND root, RECT display, POINT point) {
    if (kind_ != Kind::popup) return;
    const auto now = GetTickCount64();
    if (hover_ && hover_->root == reinterpret_cast<std::uintptr_t>(root) &&
        hover_->display == Rect(display) && hover_->bounds.Contains(taskbar_detail::Point{point.x, point.y}) &&
        now - hover_time_ < 400) return;
    ClearHover();
    Resolve(root, display, point, [&](const Target& hit, const Action& action) {
      hover_ = hit;
      hover_time_ = now;
      return hit.pattern == Pattern::expand && action.Expand();
    }, true);
  }

  void ClearHover() { hover_.reset(); }

  void Cancel() {
    ClearHover();
    gesture_.Cancel();
  }

 private:
  struct Action {
    Ptr<IUIAutomationInvokePattern> invoke;
    Ptr<IUIAutomationTogglePattern> toggle;
    Ptr<IUIAutomationExpandCollapsePattern> expand;
    Ptr<IUIAutomationSelectionItemPattern> select;
    bool Expand() const {
      ExpandCollapseState state{};
      if (!expand || FAILED(expand->get_CurrentExpandCollapseState(&state))) return false;
      return state == ExpandCollapseState_Expanded ||
             (state == ExpandCollapseState_Collapsed && SUCCEEDED(expand->Expand()));
    }
  };
  struct Apartment {
    HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
  };
  static Bounds Rect(RECT r) { return {r.left, r.top, r.right, r.bottom}; }

  bool Matches(HWND root, RECT display, POINT point, HMONITOR monitor) const {
    MONITORINFO info{sizeof(info)};
    return monitor && (kind_ == Kind::popup ? IsPopup(root) : IsTaskbar(root)) &&
           IsWindowVisible(root) && IsWindowEnabled(root) && PtInRect(&display, point) &&
           MonitorFromPoint(point, MONITOR_DEFAULTTONULL) == monitor &&
           GetMonitorInfoW(monitor, &info) && EqualRect(&display, &info.rcMonitor) &&
           GetAncestor(WindowFromPhysicalPoint(point), GA_ROOT) == root;
  }

  static bool ReadId(IUIAutomationElement* element, std::vector<int>& id) {
    SAFEARRAY* raw = nullptr;
    if (FAILED(element->GetRuntimeId(&raw)) || !raw) return false;
    struct Array {
      SAFEARRAY* data;
      ~Array() { SafeArrayDestroy(data); }
    } array{raw};
    LONG first = 0, last = 0;
    if (SafeArrayGetDim(raw) != 1 || SafeArrayGetElemsize(raw) != sizeof(int) ||
        FAILED(SafeArrayGetLBound(raw, 1, &first)) || FAILED(SafeArrayGetUBound(raw, 1, &last)) ||
        first < 0 || last < first || last > 63) return false;
    for (LONG i = first; i <= last; ++i) {
      int item = 0;
      if (FAILED(SafeArrayGetElement(raw, &i, &item))) return false;
      id.push_back(item);
    }
    return true;
  }

  // ElementFromPoint often stops at an outer Pane. Traverse even zero-size
  // ancestors. Cache only geometry and control type under the actual hit root.
  bool Search(IUIAutomationElement* node, const Target& target, int depth,
                     int& budget, Ptr<IUIAutomationElement>& match) {
    if (depth > 12 || --budget < 0) return false;
    RECT bounds{};
    CONTROLTYPEID type = 0;
    if (SUCCEEDED(node->get_CachedControlType(&type)) && type ==
            (kind_ == Kind::popup ? UIA_MenuItemControlTypeId : UIA_ButtonControlTypeId) &&
        SUCCEEDED(node->get_CachedBoundingRectangle(&bounds)) &&
        target.display.Contains(Rect(bounds)) && Rect(bounds).Contains(target.point)) {
      if (match) return false;  // overlapping buttons cannot be disambiguated safely
      match = node;
    }
    Ptr<IUIAutomationElementArray> children;
    if (FAILED(node->GetCachedChildren(&children))) return false;
    if (!children) return true;
    int count = 0;
    if (FAILED(children->get_Length(&count)) || count < 0 || count > budget) return false;
    for (int i = 0; i < count; ++i) {
      Ptr<IUIAutomationElement> child;
      if (FAILED(children->GetElement(i, &child)) || !child ||
          !Search(child.Get(), target, depth + 1, budget, match)) return false;
    }
    return true;
  }

  // Only an Explorer-owned menu and its own provider can identify a Shell
  // command. Read a label only for the selected numeric extension and never
  // retain it in the gesture, logs or API.
  static shell_menu::App MenuApp(IUIAutomationElement* element, DWORD pid,
                                 const std::wstring& id) {
    DWORD shell = 0;
    int provider = 0;
    if (!GetWindowThreadProcessId(GetShellWindow(), &shell) || !shell || pid != shell ||
        FAILED(element->get_CurrentProcessId(&provider)) || static_cast<DWORD>(provider) != shell)
      return shell_menu::App::unknown;
    if (!shell_menu::NumericId(id)) return shell_menu::Identify(id, {});
    BSTR name = nullptr;
    const auto status = element->get_CurrentName(&name);
    const auto app = SUCCEEDED(status) && name
        ? shell_menu::Identify(id, std::wstring_view(name, SysStringLen(name)))
        : shell_menu::App::unknown;
    SysFreeString(name);
    return app;
  }

  template <typename Found>
  bool Resolve(HWND root, RECT display, POINT point, Found found, bool hover = false) {
    ScopedWindowsPhysicalCoordinates dpi;
    const auto monitor = MonitorFromPoint(point, MONITOR_DEFAULTTONULL);
    if (!Matches(root, display, point, monitor)) return false;
    DWORD pid = 0;
    const auto thread = GetWindowThreadProcessId(root, &pid);
    if (!thread || !pid) return false;
    Target hit{reinterpret_cast<std::uintptr_t>(root), reinterpret_cast<std::uintptr_t>(monitor),
               pid, thread, Rect(display), {}, {point.x, point.y}, {}, Pattern::none};
    if (kind_ == Kind::popup)
      hit.owner = reinterpret_cast<std::uintptr_t>(GetWindow(root, GW_OWNER));
    Apartment apartment;
    if (FAILED(apartment.result) && apartment.result != RPC_E_CHANGED_MODE) return false;
    Ptr<IUIAutomation> automation;
    if (FAILED(CoCreateInstance(__uuidof(CUIAutomation8), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&automation))) || !automation) return false;
    Ptr<IUIAutomation2> timed;
    if (SUCCEEDED(automation.As(&timed))) {
      timed->put_ConnectionTimeout(200);
      timed->put_TransactionTimeout(200);
    }
    Ptr<IUIAutomationCondition> raw;
    Ptr<IUIAutomationCacheRequest> request;
    Ptr<IUIAutomationElement> tree, element;
    if (FAILED(automation->get_RawViewCondition(&raw)) || !raw ||
        FAILED(automation->CreateCacheRequest(&request)) || !request ||
        FAILED(request->put_TreeFilter(raw.Get())) ||
        FAILED(request->put_TreeScope(TreeScope_Subtree)) ||
        FAILED(request->AddProperty(UIA_ControlTypePropertyId)) ||
        FAILED(request->AddProperty(UIA_BoundingRectanglePropertyId)) ||
        FAILED(automation->ElementFromHandleBuildCache(root, request.Get(), &tree)) || !tree)
      return false;
    int budget = 512;
    if (!Search(tree.Get(), hit, 0, budget, element) || !element) return false;
    Action action;
    if (display_bound_ && !hover) {
      BSTR raw_id = nullptr;
      if (SUCCEEDED(element->get_CurrentAutomationId(&raw_id)) && raw_id &&
          SysStringLen(raw_id) <= 32767) hit.automation_id.assign(raw_id, SysStringLen(raw_id));
      SysFreeString(raw_id);
    }
    if (FAILED(element->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(&action.invoke))))
      action.invoke.Reset();
    if (!action.invoke &&
        FAILED(element->GetCurrentPatternAs(UIA_TogglePatternId, IID_PPV_ARGS(&action.toggle))))
      action.toggle.Reset();
    hit.pattern = taskbar_detail::ChoosePattern(action.invoke.Get() != nullptr,
                                                 action.toggle.Get() != nullptr);
    if (kind_ == Kind::popup) {
      ExpandCollapseState state{};
      const bool expandable =
          SUCCEEDED(element->GetCurrentPatternAs(UIA_ExpandCollapsePatternId,
                                                IID_PPV_ARGS(&action.expand))) &&
          action.expand && SUCCEEDED(action.expand->get_CurrentExpandCollapseState(&state)) &&
          state != ExpandCollapseState_LeafNode;
      if (!expandable && !action.invoke && !action.toggle &&
          FAILED(element->GetCurrentPatternAs(UIA_SelectionItemPatternId,
                                              IID_PPV_ARGS(&action.select))))
        action.select.Reset();
      hit.pattern = taskbar_detail::MenuPattern(expandable, action.invoke.Get() != nullptr,
                                                 action.toggle.Get() != nullptr,
                                                 action.select.Get() != nullptr);
      if (display_bound_ && !hover && hit.pattern == Pattern::invoke)
        hit.menu_app = MenuApp(element.Get(), pid, hit.automation_id);
    }
    if (display_bound_ && taskbar_detail::IsStableApplicationId(hit.automation_id) &&
        (kind_ == Kind::taskbar || (kind_ == Kind::popup && IsStartMenu(root) &&
                                    hit.menu_app == shell_menu::App::unknown))) {
      int provider = 0;
      if (FAILED(element->get_CurrentProcessId(&provider)) || static_cast<DWORD>(provider) != pid)
        return false;
      hit.pattern = Pattern::launch;
    }
    RECT bounds{};
    BOOL enabled = FALSE, offscreen = TRUE;
    DWORD current_pid = 0;
    if (hit.pattern == Pattern::none || !ReadId(element.Get(), hit.runtime_id) ||
        FAILED(element->get_CurrentIsEnabled(&enabled)) || !enabled ||
        FAILED(element->get_CurrentIsOffscreen(&offscreen)) || offscreen ||
        FAILED(element->get_CurrentBoundingRectangle(&bounds)) ||
        !Matches(root, display, point, monitor) ||
        (kind_ == Kind::popup &&
         hit.owner != reinterpret_cast<std::uintptr_t>(GetWindow(root, GW_OWNER))) ||
        GetWindowThreadProcessId(root, &current_pid) != thread || current_pid != pid)
      return false;
    hit.bounds = Rect(bounds);
    return hit.Valid() && found(hit, action);
  }

  Kind kind_;
  bool virtual_apps_ = false;
  bool display_bound_ = false;
  std::optional<Target> hover_;
  ULONGLONG hover_time_ = 0;
  taskbar_detail::Gesture gesture_;
};

using TaskbarAction = DisplayAction;

}  // namespace crossdesk
#endif
