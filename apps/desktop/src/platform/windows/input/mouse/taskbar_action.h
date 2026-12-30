// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace crossdesk::taskbar_detail {

enum class Pattern { none, invoke, toggle };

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
        current.monitor != down->monitor || current.pid != down->pid ||
        current.thread != down->thread || !(current.display == down->display) ||
        current.runtime_id != down->runtime_id || current.pattern != down->pattern ||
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

class TaskbarAction {
  template <typename T> using Ptr = Microsoft::WRL::ComPtr<T>;
  using Target = taskbar_detail::Target;
  using Pattern = taskbar_detail::Pattern;
  using Bounds = taskbar_detail::Bounds;

 public:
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

  // Caller supplies the authorized monitor's full physical-pixel rectangle,
  // its shell taskbar root and the original screen-space left-down point.
  // Only a false Begin permits ordinary window-message routing.
  bool Begin(HWND root, RECT display, POINT physical) {
    Cancel();
    return Resolve(root, display, physical, [&](const Target& hit, const Action&) {
      return gesture_.Begin(hit);
    });
  }

  // Call only for the paired left-up in the same physical coordinate system.
  // Consume the down even on failure. Never retry or synthesize a second click.
  bool Finish(HWND root, RECT display, POINT physical) {
    auto gesture = std::exchange(gesture_, {});
    return Resolve(root, display, physical, [&](const Target& hit, const Action& action) {
      return gesture.Finish(hit, [&](Pattern pattern) {
        return pattern == Pattern::invoke ? SUCCEEDED(action.invoke->Invoke())
                                          : SUCCEEDED(action.toggle->Toggle());
      });
    });
  }

  void Cancel() { gesture_.Cancel(); }

 private:
  struct Action {
    Ptr<IUIAutomationInvokePattern> invoke;
    Ptr<IUIAutomationTogglePattern> toggle;
  };
  struct Apartment {
    HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
  };
  static Bounds Rect(RECT r) { return {r.left, r.top, r.right, r.bottom}; }

  static bool Matches(HWND root, RECT display, POINT point, HMONITOR monitor) {
    MONITORINFO info{sizeof(info)};
    return monitor && IsTaskbar(root) && PtInRect(&display, point) &&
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

  // ElementFromPoint often stops at the Windows 11 taskbar's outer Pane.
  // Search only the raw tree rooted at this exact taskbar. Cache just the
  // geometry and control type; names, values and text are never requested.
  static bool Search(IUIAutomationElement* node, const Target& target, int depth,
                     int& budget, Ptr<IUIAutomationElement>& match) {
    if (depth > 12 || --budget < 0) return false;
    RECT bounds{};
    CONTROLTYPEID type = 0;
    if (SUCCEEDED(node->get_CachedControlType(&type)) && type == UIA_ButtonControlTypeId &&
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

  template <typename Found>
  static bool Resolve(HWND root, RECT display, POINT point, Found found) {
    ScopedWindowsPhysicalCoordinates dpi;
    const auto monitor = MonitorFromPoint(point, MONITOR_DEFAULTTONULL);
    if (!Matches(root, display, point, monitor)) return false;
    DWORD pid = 0;
    const auto thread = GetWindowThreadProcessId(root, &pid);
    if (!thread || !pid) return false;
    Target hit{reinterpret_cast<std::uintptr_t>(root), reinterpret_cast<std::uintptr_t>(monitor),
               pid, thread, Rect(display), {}, {point.x, point.y}, {}, Pattern::none};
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
    if (FAILED(element->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(&action.invoke))))
      action.invoke.Reset();
    if (!action.invoke &&
        FAILED(element->GetCurrentPatternAs(UIA_TogglePatternId, IID_PPV_ARGS(&action.toggle))))
      action.toggle.Reset();
    hit.pattern = taskbar_detail::ChoosePattern(action.invoke.Get() != nullptr,
                                                 action.toggle.Get() != nullptr);
    RECT bounds{};
    BOOL enabled = FALSE, offscreen = TRUE;
    DWORD current_pid = 0;
    if (hit.pattern == Pattern::none || !ReadId(element.Get(), hit.runtime_id) ||
        FAILED(element->get_CurrentIsEnabled(&enabled)) || !enabled ||
        FAILED(element->get_CurrentIsOffscreen(&offscreen)) || offscreen ||
        FAILED(element->get_CurrentBoundingRectangle(&bounds)) ||
        !Matches(root, display, point, monitor) ||
        GetWindowThreadProcessId(root, &current_pid) != thread || current_pid != pid)
      return false;
    hit.bounds = Rect(bounds);
    return hit.Valid() && found(hit, action);
  }

  taskbar_detail::Gesture gesture_;
};

}  // namespace crossdesk
#endif
