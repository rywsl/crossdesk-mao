#include "mouse_controller.h"

#include "interactive_desktop.h"

#include <Windows.h>
#include <oleacc.h>
#include <remote_action.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <thread>

#include "absolute_mouse_coordinates.h"
#include "rd_log.h"
#include "touch_mouse_promotion.h"
#include "windows_input_injector.h"
#include "windows_input_marker.h"
#include "windows_thread_dpi.h"
#include "screen_capturer/display_label.h"
#include "taskbar_action.h"
#include "virtual_launch.h"
#include "virtual_caption_drag.h"
#include "virtual_window_input.h"

namespace crossdesk {

namespace {
constexpr unsigned kLeftButton = 1u << MouseButtonIndex(MouseFlag::left_down);
constexpr auto kDragFrame = std::chrono::milliseconds(16);

// X buttons carry their identity in mouseData, which is also used by wheels.
void SetButtonInput(MOUSEINPUT& input, MouseFlag flag) {
  switch (flag) {
    case MouseFlag::left_down: input.dwFlags = MOUSEEVENTF_LEFTDOWN; break;
    case MouseFlag::left_up: input.dwFlags = MOUSEEVENTF_LEFTUP; break;
    case MouseFlag::right_down: input.dwFlags = MOUSEEVENTF_RIGHTDOWN; break;
    case MouseFlag::right_up: input.dwFlags = MOUSEEVENTF_RIGHTUP; break;
    case MouseFlag::middle_down: input.dwFlags = MOUSEEVENTF_MIDDLEDOWN; break;
    case MouseFlag::middle_up: input.dwFlags = MOUSEEVENTF_MIDDLEUP; break;
    case MouseFlag::back_down:
    case MouseFlag::back_up:
    case MouseFlag::forward_down:
    case MouseFlag::forward_up:
      input.dwFlags = IsMouseButtonUp(flag) ? MOUSEEVENTF_XUP : MOUSEEVENTF_XDOWN;
      input.mouseData = flag == MouseFlag::back_down || flag == MouseFlag::back_up
                            ? XBUTTON1 : XBUTTON2;
      break;
    default: break;
  }
}

const auto user32 = GetModuleHandleW(L"user32.dll");
const auto create_touch = reinterpret_cast<decltype(&CreateSyntheticPointerDevice)>(
    GetProcAddress(user32, "CreateSyntheticPointerDevice"));
const auto inject_touch = reinterpret_cast<decltype(&InjectSyntheticPointerInput)>(
    GetProcAddress(user32, "InjectSyntheticPointerInput"));
const auto destroy_touch = reinterpret_cast<decltype(&DestroySyntheticPointerDevice)>(
    GetProcAddress(user32, "DestroySyntheticPointerDevice"));

bool InjectPointers(HSYNTHETICPOINTERDEVICE device, const POINTER_TYPE_INFO* pointers,
                    UINT32 count, POINT virtual_origin) {
  const bool touch = pointers[0].type == PT_TOUCH;
  const auto& info = touch ? pointers[0].touchInfo.pointerInfo
                           : pointers[0].penInfo.pointerInfo;
  // Publish the final, icon-adjusted coordinates before injection: Windows
  // may call the privacy hook before InjectSyntheticPointerInput returns.
  if (count == 1 && !(info.pointerFlags & POINTER_FLAG_CANCELED))
    touch_mouse_promotion.Record(info, virtual_origin, GetTickCount64());
  else
    touch_mouse_promotion.Cancel();
  if (inject_touch(device, pointers, count)) return true;
  const auto error = GetLastError();
  touch_mouse_promotion.Cancel();
  LOG_WARN("Windows pointer injection failed: contacts={}, flags={}, error={}",
           count, info.pointerFlags, error);
  SetLastError(error);
  return false;
}

bool BelongsToShell(HWND window) {
  DWORD shell_pid = 0, pid = 0;
  GetWindowThreadProcessId(GetShellWindow(), &shell_pid);
  GetWindowThreadProcessId(window, &pid);
  return shell_pid && shell_pid == pid;
}

POINT VirtualDesktopOrigin() {
  return {GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN)};
}

bool SetAbsoluteMove(MOUSEINPUT& input, POINT point, POINT origin) {
  const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
  const int height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  if (width <= 0 || height <= 0) return false;
  input.dx = NormalizeAbsoluteMouseCoordinate(point.x, origin.x, width);
  input.dy = NormalizeAbsoluteMouseCoordinate(point.y, origin.y, height);
  input.dwFlags |= MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
  return true;
}

bool IsAnyMouseButtonDown() {
  for (int key : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2}) {
    if (GetAsyncKeyState(key) < 0) return true;
  }
  return false;
}

bool IsCaption(HWND hit, POINT point) {
  // Ask the actual target, including custom frames. Never guess from the
  // window bounds or let an unresponsive app stall the input worker.
  if (point.x != static_cast<SHORT>(point.x) || point.y != static_cast<SHORT>(point.y))
    return false;
  DWORD_PTR result = 0;
  return SendMessageTimeoutW(hit, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y),
                             SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT,
                             30, &result) && result == HTCAPTION;
}

bool MoveTouchMouse(POINT point, POINT origin, DWORD flags = 0) {
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dwExtraInfo = kInjectedMouseInputMarker;
  input.mi.dwFlags = flags;
  return SetAbsoluteMove(input.mi, point, origin) && SendInputOnUserDesktop(input) == 1;
}

// Desktop tools such as PecoFence read GetCursorPos on the raw button-down
// report, before Windows has moved the cursor for the promoted touch.
void PositionDesktopTouchCursor(HWND hit, POINT point, POINT origin) {
  const HWND root = GetAncestor(hit, GA_ROOT);
  wchar_t name[32]{};
  if (!root || !GetClassNameW(root, name, 32) ||
      (wcscmp(name, L"Progman") && wcscmp(name, L"WorkerW")) ||
      !BelongsToShell(root)) return;
  POINT cursor{};
  if (!GetCursorPos(&cursor) || (cursor.x == point.x && cursor.y == point.y)) return;
  // SetCursorPos cannot carry the marker through the privacy mouse hook.
  // A failed move must still leave the native contact intact.
  MoveTouchMouse(point, origin);
}

// A phone may display a 4K desktop in a few hundred points. Even taps on
// the same icon can then be farther apart than Windows' double-tap radius.
std::optional<POINT> DesktopIconTarget(HWND list, POINT point, const POINT* previous) {
  wchar_t name[32]{};
  if (!list || !GetClassNameW(list, name, 32) || wcscmp(name, L"SysListView32") ||
      !GetClassNameW(GetParent(list), name, 32) || wcscmp(name, L"SHELLDLL_DefView") ||
      !BelongsToShell(list))
    return {};
  const auto apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE) return {};
  Microsoft::WRL::ComPtr<IAccessible> items;
  std::optional<POINT> target;
  if (SUCCEEDED(AccessibleObjectFromWindow(list, OBJID_CLIENT, IID_PPV_ARGS(&items)))) {
    auto icon_at = [&](POINT pixel) {
      VARIANT child{};
      LONG id = CHILDID_SELF;
      if (SUCCEEDED(items->accHitTest(pixel.x, pixel.y, &child)) && child.vt == VT_I4)
        id = child.lVal;
      VariantClear(&child);
      return id;
    };
    const LONG icon = icon_at(point);
    if (icon > CHILDID_SELF) {
      target = point;
      if (previous && WindowFromPoint(*previous) == list && icon_at(*previous) == icon)
        target = *previous;
    }
  }
  items.Reset();
  if (SUCCEEDED(apartment)) CoUninitialize();
  return target;
}
}  // namespace

bool PlatformMouseController::ReleaseCaptionDrag() {
  return !finger_ || finger_->route != FingerRoute::caption ||
         ReleasePressedButtons(kLeftButton) == kLeftButton;
}

bool PlatformMouseController::UpdateCaptionDrag(POINT point, TouchPhase phase,
                                                POINT virtual_origin) {
  auto& stroke = *finger_;
  if (stroke.route == FingerRoute::caption && (pressed_buttons_.load() & kLeftButton) &&
      stroke.dragging && (point.x != stroke.last.x || point.y != stroke.last.y)) {
    if (!MoveTouchMouse(point, virtual_origin)) {
      ReleaseCaptionDrag();  // Session cleanup retries an unsuccessful release.
      return false;
    }
    stroke.last = point;
    stroke.last_move = Clock::now();
  }
  if (phase == TouchPhase::up) {
    // The lift packet can contain the only move. Give the window's move
    // loop one frame to process it before releasing the button.
    if (stroke.route == FingerRoute::caption && stroke.dragging)
      std::this_thread::sleep_until(stroke.last_move + kDragFrame);
    if (!ReleaseCaptionDrag()) return false;
    finger_.reset();
  }
  return true;
}

bool PlatformMouseController::InjectSingleFinger(HSYNTHETICPOINTERDEVICE device,
                                                 POINTER_TYPE_INFO& pointer,
                                                 TouchPhase phase, POINT virtual_origin) {
  auto& info = pointer.touchInfo.pointerInfo;
  const POINT raw{info.ptPixelLocation.x + virtual_origin.x,
                  info.ptPixelLocation.y + virtual_origin.y};
  const auto now = Clock::now();
  const auto tap_time = std::chrono::milliseconds(GetDoubleClickTime());
  if (phase == TouchPhase::down) {
    const POINT* previous = last_tap_ && now - last_tap_->time <= tap_time
                                ? &last_tap_->position : nullptr;
    const HWND hit = WindowFromPoint(raw);
    const auto icon = DesktopIconTarget(hit, raw, previous);
    const POINT target = icon.value_or(raw);
    // Scale finger jitter with Windows' icon metric. Only shell icons get
    // this dead zone; drawing surfaces and the start of a marquee stay exact.
    const int icon_slop = icon ? GetSystemMetrics(SM_CXICON) / 2 : 0;
    const SIZE threshold{std::max(icon_slop, GetSystemMetrics(SM_CXDRAG)),
                         std::max(icon_slop, GetSystemMetrics(SM_CYDRAG))};
    last_tap_.reset();
    finger_ = FingerStroke{raw, target, target, threshold,
                           icon ? FingerRoute::desktop_icon : FingerRoute::native, now};
    if (hit && !icon && !pressed_buttons_.load() && !IsAnyMouseButtonDown()) {
      // Choose one route at contact down, before Windows can turn a long
      // press into a context menu. Buttons and resize borders stay native.
      if (IsCaption(hit, raw) && MoveTouchMouse(raw, virtual_origin, MOUSEEVENTF_LEFTDOWN)) {
        pressed_buttons_.fetch_or(kLeftButton);
        finger_->route = FingerRoute::caption;
        return true;
      }
      PositionDesktopTouchCursor(hit, raw, virtual_origin);
    }
  }
  // A remaining finger after a pinch keeps its original native stream.
  if (!finger_) return InjectPointers(device, &pointer, 1, virtual_origin);
  auto& stroke = *finger_;
  if (std::abs(raw.x - stroke.down.x) > stroke.drag_threshold.cx ||
      std::abs(raw.y - stroke.down.y) > stroke.drag_threshold.cy)
    stroke.dragging = true;
  if (stroke.UsesMouse()) return UpdateCaptionDrag(raw, phase, virtual_origin);
  const bool icon = stroke.route == FingerRoute::desktop_icon;
  const POINT position = icon && !stroke.dragging ? stroke.target : raw;
  info.ptPixelLocation = {position.x - virtual_origin.x, position.y - virtual_origin.y};
  const bool changed = position.x != stroke.last.x || position.y != stroke.last.y;
  if (phase == TouchPhase::up && stroke.dragging) {
    // A final move can arrive only in the lift packet. Explorer must see
    // the drag position for one input frame before the contact disappears.
    if (changed) {
      auto move = pointer;
      move.touchInfo.pointerInfo.pointerFlags =
          POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
      if (!InjectPointers(device, &move, 1, virtual_origin)) return false;
      stroke.last_move = Clock::now();
    }
    std::this_thread::sleep_until(stroke.last_move + kDragFrame);
  }
  if (!InjectPointers(device, &pointer, 1, virtual_origin)) return false;
  if (phase == TouchPhase::move && changed) stroke.last_move = Clock::now();
  stroke.last = position;
  if (phase == TouchPhase::up) {
    if (icon && !stroke.dragging && now - stroke.down_time <= tap_time)
      last_tap_ = DesktopTap{stroke.target, now};
    finger_.reset();
  }
  return true;
}

bool PlatformMouseController::SupportsNativeTouch() const {
  return create_touch && inject_touch && destroy_touch && IsCurrentSessionUserDesktopActive();
}

bool PlatformMouseController::InjectTouch(const std::vector<TouchContact>& frame,
                                          const DisplayInfo& display) {
  if (!destroy_touch || frame.empty() || frame.size() > kMaxTouchContacts) return false;
  const bool pen = frame.front().pen.has_value();
  if (pen && frame.size() != 1) return false;
  const auto type = pen ? PT_PEN : PT_TOUCH;
  auto& device = pen ? pen_device_ : touch_device_;
  const bool cancel_all = std::all_of(frame.begin(), frame.end(),
      [](const TouchContact& p) { return p.phase == TouchPhase::cancel; });
  if (cancel_all || !SupportsNativeTouch()) {
    if (!ReleaseCaptionDrag()) return false;
    finger_.reset();
    ClearTouchTapHistory();
    if (device) destroy_touch(static_cast<HSYNTHETICPOINTERDEVICE>(device));
    device = nullptr;
    return cancel_all;
  }
  if (!device) device = create_touch(type, pen ? 1 : kMaxTouchContacts, POINTER_FEEDBACK_DEFAULT);
  if (!device) return false;
  ScopedWindowsPhysicalCoordinates dpi;
  const POINT virtual_origin = VirtualDesktopOrigin();
  const int left = display.left - virtual_origin.x;
  const int top = display.top - virtual_origin.y;
  // A second finger switches the whole gesture to native touch. Windows
  // hasn't seen a DOWN for the first finger, so restart only live contacts.
  const bool restart = !pen && frame.size() > 1 && finger_ && finger_->UsesMouse();
  if (restart && !ReleaseCaptionDrag()) return false;
  POINTER_TYPE_INFO pointers[kMaxTouchContacts]{};
  UINT32 count = 0;
  for (const auto& p : frame) {
    if (restart && (p.phase == TouchPhase::up || p.phase == TouchPhase::cancel)) continue;
    auto& pointer = pointers[count++];
    pointer.type = type;
    auto& info = pen ? pointer.penInfo.pointerInfo : pointer.touchInfo.pointerInfo;
    info.pointerType = type;
    if (pen) {
      auto& data = pointer.penInfo;
      data.penMask = PEN_MASK_PRESSURE | PEN_MASK_TILT_X | PEN_MASK_TILT_Y;
      data.pressure = static_cast<UINT32>(std::lround(p.pen->pressure * 1024));
      data.tiltX = p.pen->tilt_x;
      data.tiltY = p.pen->tilt_y;
      if (p.pen->flags & pen_barrel) data.penFlags |= PEN_FLAG_BARREL;
      if (p.pen->flags & pen_eraser) data.penFlags |= PEN_FLAG_INVERTED | PEN_FLAG_ERASER;
    }
    info.pointerId = p.id + 1;
    info.ptPixelLocation = {left + LONG(std::lround(p.x * (display.width - 1))),
                            top + LONG(std::lround(p.y * (display.height - 1)))};
    switch (restart ? TouchPhase::down : p.phase) {
      case TouchPhase::down: info.pointerFlags = POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT; break;
      case TouchPhase::stationary:
      case TouchPhase::move: info.pointerFlags = POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT; break;
      case TouchPhase::up: info.pointerFlags = POINTER_FLAG_UP; break;
      case TouchPhase::cancel: info.pointerFlags = POINTER_FLAG_UP | POINTER_FLAG_CANCELED; break;
    }
  }
  const auto handle = static_cast<HSYNTHETICPOINTERDEVICE>(device);
  if (!pen && frame.size() == 1)
    return InjectSingleFinger(handle, pointers[0], frame.front().phase, virtual_origin);
  finger_.reset();
  last_tap_.reset();
  return !count || InjectPointers(handle, pointers, count, virtual_origin);
}

struct PlatformMouseController::ClickState {
  TaskbarAction taskbar;
  VirtualCaptionDrag caption;
  bool caption_owned = false;
  DisplayAction menu{DisplayAction::Kind::popup};
  virtual_launch::Placement placement{[](const char* status) {
    LOG_INFO("Virtual display window placement: {}", status);
  }};
  DisplayAction* pending = nullptr;
  std::optional<WindowTarget> anchor;
  bool rejected = false;
  std::optional<WindowTarget> last;
  Clock::time_point when{};
  unsigned button = 0;
  int display_index = -1;

  void Cancel() {
    caption.Cancel();
    caption_owned = false;
    taskbar.Cancel();
    menu.Cancel();
    pending = nullptr;
    anchor.reset();
    rejected = false;
    last.reset();
    display_index = -1;
  }
};

PlatformMouseController::PlatformMouseController() : clicks_(std::make_unique<ClickState>()) {}

PlatformMouseController::~PlatformMouseController() { Destroy(); }

void PlatformMouseController::SetVirtualLaunchDisplay(int index) {
  if (index < 0) clicks_->caption.Cancel();
  clicks_->placement.Enable(index);
}

void PlatformMouseController::PollVirtualLaunch(int index) {
  clicks_->placement.Poll(index);
}

void PlatformMouseController::ClearTouchTapHistory() {
  last_tap_.reset();
  touch_mouse_promotion.Cancel();
}

int PlatformMouseController::Init(std::vector<DisplayInfo> display_info_list) {
  std::lock_guard<std::mutex> lock(display_info_mutex_);
  display_info_list_ = display_info_list;

  return 0;
}

void PlatformMouseController::UpdateDisplayInfoList(
    const std::vector<DisplayInfo>& display_info_list) {
  if (display_info_list.empty()) return;
  std::lock_guard<std::mutex> lock(display_info_mutex_);
  // Absolute input checks the device name, which can change in privacy
  // mode even when the monitor handle and bounds stay the same.
  if (display_info_list == display_info_list_) return;
  display_info_list_ = display_info_list;
  LOG_INFO("Windows mouse display geometry updated: displays={}",
           display_info_list_.size());
}


// MAO's independent route must never synthesize a system touch or move.
// Resolve each unpressed event on the selected display and revalidate the
// original HWND, thread, class, root and output before posting a drag or up.
struct PlatformMouseController::WindowRoute {
  const DisplayInfo* display = nullptr;
  ClickState* clicks = nullptr;

  static bool OnMonitor(HWND window, HMONITOR monitor) {
    return window && IsWindowVisible(window) && IsWindowEnabled(window) &&
           MonitorFromWindow(window, MONITOR_DEFAULTTONULL) == monitor;
  }

  static bool OnOutput(HWND window, const WindowTarget& target) {
    if (!window || !IsWindowVisible(window) || !IsWindowEnabled(window)) return false;
    RECT area{};
    // MonitorFromWindow picks the largest overlap. Explorer's shared desktop
    // and windows straddling a seam also accept hits on their smaller output.
    if (!GetWindowRect(window, &area)) return false;
    return ContainsDisplayHit(target.bounds, area, target.hit.x, target.hit.y);
  }

  bool SameTarget(const WindowTarget& target) const {
    MONITORINFOEXW monitor{};
    monitor.cbSize = sizeof(monitor);
    DWORD pid = 0;
    if (!GetMonitorInfoW(target.monitor, &monitor) ||
        !EqualRect(&monitor.rcMonitor, &target.bounds) ||
        GetDisplayLabel(monitor.szDevice) != target.display_name ||
        (display && (display->name != target.display_name ||
                     display->left != target.bounds.left || display->top != target.bounds.top ||
                     display->right != target.bounds.right || display->bottom != target.bounds.bottom)) ||
        MonitorFromPoint(target.hit, MONITOR_DEFAULTTONULL) != target.monitor ||
        IsIconic(target.root) || GetAncestor(target.window, GA_ROOT) != target.root ||
        GetWindowThreadProcessId(target.window, &pid) != target.thread || pid != target.pid ||
        GetClassLongPtrW(target.window, GCW_ATOM) != target.window_class) return false;
    return true;
  }

  bool Current(const WindowTarget& target) const {
    if (!SameTarget(target)) return false;
    // The window can already be far from the original down point. An
    // in-progress move is fenced by the grabbed HWND and output instead.
    if (clicks && clicks->caption_owned)
      return display && clicks->placement.Enabled() &&
             clicks->caption.Matches(target.window, target.root, target.monitor, target.bounds);
    return OnOutput(target.window, target) && OnOutput(target.root, target);
  }

  std::optional<WindowTarget> Hit(POINT point) const {
    if (!display) return std::nullopt;
    const auto monitor = MonitorFromPoint(point, MONITOR_DEFAULTTONULL);
    const RECT bounds{display->left, display->top, display->right, display->bottom};
    if (!monitor || !PtInRect(&bounds, point)) return std::nullopt;
    const HWND hit = WindowFromPhysicalPoint(point);
    if (!hit || hit == GetDesktopWindow()) return std::nullopt;
    DWORD pid = 0;
    const auto thread = GetWindowThreadProcessId(hit, &pid);
    const auto atom = GetClassLongPtrW(hit, GCW_ATOM);
    if (!thread || !pid || !atom) return std::nullopt;
    const auto root = GetAncestor(hit, GA_ROOT);
    WindowTarget target{hit, root, pid, thread, atom, monitor, bounds, display->name,
                        point, DisplayAction::IsPopup(root)};
    if (!Current(target)) return std::nullopt;
    return target;
  }

  // A custom context menu can be a private WS_POPUP, with no UIA MenuItem.
  // Tie it to the actual right-click opener, not just the same process.
  bool OwnedMenu(const WindowTarget& target) const {
    if (!clicks || !clicks->anchor || !clicks->placement.Enabled()) return false;
    const auto& opener = *clicks->anchor;
    return target.root != opener.root && target.monitor == opener.monitor &&
           target.pid == opener.pid && Current(opener) &&
           (GetWindowLongPtrW(target.root, GWL_STYLE) & WS_POPUP) &&
           GetAncestor(target.root, GA_ROOTOWNER) == opener.root;
  }

  bool Post(const WindowTarget& target, MouseMessage action, POINT position,
            unsigned pressed, unsigned button, int delta) const {
    if (!Current(target) || !PtInRect(&target.bounds, position)) return false;
    const bool popup = target.popup;
    if (clicks && clicks->caption_owned) {
      // The caption owns this pair. Even a failed move must not deliver a
      // stray release to a window underneath or start the system move loop.
      const bool up = action == MouseMessage::up && button == 0;
      if (action == MouseMessage::move || up) {
        if (!clicks->caption.Update(position, up)) clicks->rejected = true;
        if (up) clicks->caption_owned = false;
      }
      return true;
    }
    // A paired UIA gesture belongs to one precise button or menu item.
    // A rejected release must not be retried as a window message.
    if (clicks && clicks->pending) {
      auto& pending = *clicks->pending;
      if (action == MouseMessage::up && button == 0) {
        clicks->pending = nullptr;
        if (!display) pending.Cancel();
        else {
          auto& placement = clicks->placement;
          clicks->rejected = !pending.Finish(target.root, target.bounds, position,
              [&](const std::wstring& id) {
                const bool shell_launch = TaskbarAction::IsTaskbar(target.root) ||
                    (DisplayAction::IsPopup(target.root) &&
                     TaskbarAction::IsStartMenu(target.root));
                return shell_launch &&
                       placement.OpenOnDisplay(clicks->display_index, target.root, target.monitor,
                                               target.bounds, id);
              },
              [&](shell_menu::App app) {
                placement.MenuOnDisplay(clicks->display_index, target.root, target.monitor,
                                        target.bounds, BelongsToShell(target.root), app);
              });
          if (clicks->rejected) placement.Cancel();
        }
        return true;
      }
      if (action == MouseMessage::move) {
        if (std::abs(target.hit.x - position.x) > 4 || std::abs(target.hit.y - position.y) > 4)
          pending.Cancel();
        return true;
      }
    }
    if (clicks && display) {
      if (action == MouseMessage::leave) clicks->menu.ClearHover();
      if (popup && action == MouseMessage::move && !pressed)
        clicks->menu.Hover(target.root, target.bounds, position);
      if (action == MouseMessage::down) {
        clicks->placement.Cancel();
        if (!popup && (button != 0 || !OwnedMenu(target))) clicks->anchor.reset();
      }
      if (action == MouseMessage::down && button == 0 && pressed == 1) {
        const bool virtual_apps = clicks->placement.Enabled();
        const bool taskbar = !popup && TaskbarAction::IsTaskbar(target.root);
        auto& control = popup ? clicks->menu : clicks->taskbar;
        if ((popup || taskbar) &&
            control.Begin(target.root, target.bounds, position, virtual_apps)) {
          clicks->pending = &control;
          clicks->last.reset();
          return true;
        }
        // Never let a failed lookup activate an existing physical instance.
        if (virtual_apps && taskbar) return false;
        if (virtual_apps && !popup) {
          window_input::Raise(target.root, target.pid, target.monitor, target.bounds);
          if (clicks->caption.Begin(target.window, target.root, target.monitor,
                                    target.bounds, position, true)) {
            clicks->caption_owned = true;
            clicks->last.reset();
            return true;
          }
        }
      }
    }
    if (action == MouseMessage::leave)
      return PostMessageW(target.window, WM_MOUSELEAVE, 0, 0) != FALSE;
    static constexpr UINT down[] = {WM_LBUTTONDOWN, WM_RBUTTONDOWN, WM_MBUTTONDOWN};
    static constexpr UINT up[] = {WM_LBUTTONUP, WM_RBUTTONUP, WM_MBUTTONUP};
    static constexpr UINT twice[] = {WM_LBUTTONDBLCLK, WM_RBUTTONDBLCLK, WM_MBUTTONDBLCLK};
    const auto keys = ((pressed & 1) ? MK_LBUTTON : 0) |
                      ((pressed & 2) ? MK_RBUTTON : 0) |
                      ((pressed & 4) ? MK_MBUTTON : 0);
    UINT message = WM_MOUSEMOVE;
    WPARAM state = keys;
    if (action == MouseMessage::horizontal || action == MouseMessage::vertical) {
      message = action == MouseMessage::horizontal ? WM_MOUSEHWHEEL : WM_MOUSEWHEEL;
      state = MAKEWPARAM(keys, std::clamp(delta, -32768, 32767));
    } else {
      if (!ScreenToClient(target.window, &position)) return false;
      if (action == MouseMessage::down) {
        RECT client{};
        if (!GetClientRect(target.window, &client) || !PtInRect(&client, position)) return false;
        message = down[button];
        if (clicks && (GetClassLongPtrW(target.window, GCL_STYLE) & CS_DBLCLKS)) {
          const auto now = Clock::now();
          if (clicks->last && *clicks->last == target && clicks->button == button &&
              now - clicks->when <= std::chrono::milliseconds(GetDoubleClickTime()) &&
              std::abs(clicks->last->hit.x - target.hit.x) <= GetSystemMetrics(SM_CXDOUBLECLK) / 2 &&
              std::abs(clicks->last->hit.y - target.hit.y) <= GetSystemMetrics(SM_CYDOUBLECLK) / 2) {
            message = twice[button];
            clicks->last.reset();
          } else {
            clicks->last = target;
            clicks->button = button;
            clicks->when = now;
          }
        }
      } else if (action == MouseMessage::up) {
        message = up[button];
      }
    }
    if (position.x != static_cast<SHORT>(position.x) ||
        position.y != static_cast<SHORT>(position.y)) return false;
    const bool observe = display && message == WM_LBUTTONUP && !pressed &&
                         OwnedMenu(target) && !BelongsToShell(target.root);
    if (observe) clicks->placement.Menu(target.root, target.monitor, target.bounds, false);
    if (PostMessageW(target.window, message, state, MAKELPARAM(position.x, position.y))) {
      if (clicks && display && action == MouseMessage::up && button == 1 &&
          !target.popup) clicks->anchor = target;
      return true;
    }
    if (observe) clicks->placement.Cancel();
    if (action != MouseMessage::move)
      LOG_WARN("Display window rejected a pointer message: error={}", GetLastError());
    return false;
  }
};

int PlatformMouseController::Destroy() {
  finger_.reset();
  ClearTouchTapHistory();
  if (touch_device_) destroy_touch(static_cast<HSYNTHETICPOINTERDEVICE>(touch_device_));
  touch_device_ = nullptr;
  if (pen_device_) destroy_touch(static_cast<HSYNTHETICPOINTERDEVICE>(pen_device_));
  pen_device_ = nullptr;
  return ReleasePressedButtons() == kAllMouseButtons ? 0 : -1;
}

unsigned PlatformMouseController::ReleasePressedButtons(unsigned mask) {
  mask &= kAllMouseButtons;
  if (independent_mouse_.position() || independent_mouse_.pressed()) {
    ScopedWindowsPhysicalCoordinates coordinates;
    WindowRoute route{nullptr, clicks_.get()};
    mask = independent_mouse_.Release(route, mask);
    if (!independent_mouse_.pressed()) clicks_->Cancel();
  }
  const unsigned pressed = pressed_buttons_.load() & mask;
  if (!pressed) return mask;
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dwExtraInfo = kInjectedMouseInputMarker;
  for (unsigned i = 0; i < kMouseButtonCount; ++i) {
    const unsigned bit = 1u << i;
    if (!(pressed & bit)) continue;
    SetButtonInput(input.mi, kMouseButtonUps[i]);
    if (SendInputOnUserDesktop(input) == 1) {
      pressed_buttons_.fetch_and(~bit);
    } else {
      LOG_WARN("Release remote mouse button failed, button={}, error={}", i, GetLastError());
    }
  }
  return mask & ~pressed_buttons_.load();
}

int PlatformMouseController::SendMouseCommand(RemoteAction remote_action,
                                              int display_index,
                                              uint64_t modifier_flags) {
  return SendMouseCommandForDisplay(remote_action, display_index, false,
                                    modifier_flags);
}

int PlatformMouseController::SendMouseCommandForDisplay(RemoteAction remote_action,
                                                        int display_index,
                                                        bool independent_pointer,
                                                        uint64_t) {
  DisplayInfo display(nullptr, "", false, 0, 0, 0, 0);
  {
    std::lock_guard<std::mutex> geometry_lock(display_info_mutex_);
    if (display_index < 0 ||
        display_index >= static_cast<int>(display_info_list_.size()) ||
        display_info_list_[display_index].width <= 0 ||
        display_info_list_[display_index].height <= 0) {
      LOG_WARN("Mouse command skipped, invalid display_index={}, displays={}",
               display_index, display_info_list_.size());
      return independent_pointer ? -2 : -1;
    }
    display = display_info_list_[display_index];
  }
  if (independent_pointer)
    clicks_->display_index = display_index;
  if (independent_pointer)
    return SendSyntheticMouseCommand(remote_action, display);
  if (const auto held = independent_mouse_.pressed()) {
    ScopedWindowsPhysicalCoordinates coordinates;
    WindowRoute route{nullptr, clicks_.get()};
    if (independent_mouse_.Release(route, held) != held) return -1;
    clicks_->Cancel();
  }

  last_tap_.reset();
  std::unique_lock<std::mutex> geometry_lock(display_info_mutex_);
  if (display_index < 0 ||
      display_index >= static_cast<int>(display_info_list_.size()) ||
      display_info_list_[display_index].width <= 0 ||
      display_info_list_[display_index].height <= 0) return -1;
  const auto current_display = display_info_list_[display_index];
  geometry_lock.unlock();

  INPUT ip = {0};
  if (remote_action.type != ControlType::mouse) return 0;
  if (!std::isfinite(remote_action.m.x) || !std::isfinite(remote_action.m.y))
    return -1;
  ip.type = INPUT_MOUSE;
  POINT position{};
  if (remote_action.m.relative) {
    // Position-free packet: only the displacement applies, the pointer is never warped.
    if (!std::isfinite(remote_action.m.dx) || !std::isfinite(remote_action.m.dy))
      return -1;
    if (remote_action.m.flag == MouseFlag::move) {
      ip.mi.dx = static_cast<LONG>(std::lround(std::clamp(
          remote_action.m.dx, -kMaxRelativeMouseDelta, kMaxRelativeMouseDelta)));
      ip.mi.dy = static_cast<LONG>(std::lround(std::clamp(
          remote_action.m.dy, -kMaxRelativeMouseDelta, kMaxRelativeMouseDelta)));
      ip.mi.dwFlags = MOUSEEVENTF_MOVE;
    }
  } else {
    const auto bounds = GetWindowsInputDisplayBounds(current_display);
    if (!bounds) return -1;
    position.x = MouseDisplayCoordinate(remote_action.m.x, bounds->left,
                                        bounds->right - bounds->left);
    position.y = MouseDisplayCoordinate(remote_action.m.y, bounds->top,
                                        bounds->bottom - bounds->top);
  }

  const auto flag = remote_action.m.flag;
  const int button = MouseButtonIndex(flag);
  if (button >= 0) {
    SetButtonInput(ip.mi, flag);
  } else if (flag == MouseFlag::wheel_vertical || flag == MouseFlag::wheel_horizontal) {
    ip.mi.dwFlags = flag == MouseFlag::wheel_vertical ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_HWHEEL;
    ip.mi.mouseData = remote_action.m.wheel_delta != 0
                          ? static_cast<DWORD>(remote_action.m.wheel_delta)
                          : static_cast<DWORD>(remote_action.m.s) * WHEEL_DELTA;
  } else if (flag != MouseFlag::move) {
    return -1;
  }

  ScopedWindowsPhysicalCoordinates physical_coordinates;
  if (!remote_action.m.relative &&
      !SetAbsoluteMove(ip.mi, position, VirtualDesktopOrigin())) {
    LOG_WARN("Remote mouse skipped: invalid virtual desktop geometry");
    return -1;
  }
  ip.mi.dwExtraInfo = kInjectedMouseInputMarker;
  // Reliable transport can deliver a short tap's two edges together. Only
  // extend a requested click, never a normal mouse or cleanup release.
  if (flag == MouseFlag::left_up && remote_action.mouse_click_compatibility &&
      (pressed_buttons_.load() & 1u)) {
    std::this_thread::sleep_until(left_down_time_ + std::chrono::milliseconds(32));
  }
  const UINT sent = SendInputOnUserDesktop(ip);
  if (sent != 1) {
    const DWORD error = GetLastError();
    LOG_WARN("SendInput failed for mouse x={}, y={}, wheel={}, flag={}, err={}",
             ip.mi.dx, ip.mi.dy, remote_action.m.s,
             static_cast<int>(remote_action.m.flag), error);
    SetLastError(error);
    return -1;
  }
  if (flag == MouseFlag::left_down) left_down_time_ = Clock::now();
  // An explicit mouse command now owns the button. Consume the remaining finger
  // frames without moving the cursor or releasing the new press.
  if ((flag == MouseFlag::left_down || flag == MouseFlag::left_up) &&
      finger_ && finger_->route == FingerRoute::caption)
    finger_->route = FingerRoute::interrupted_caption;
  if (button >= 0) {
    const unsigned bit = 1u << button;
    if (IsMouseButtonUp(flag)) pressed_buttons_.fetch_and(~bit);
    else pressed_buttons_.fetch_or(bit);
  }

  return 0;
}

int PlatformMouseController::SendSyntheticMouseCommand(
    const RemoteAction& remote_action, const DisplayInfo& display) {
  const auto& mouse = remote_action.m;
  if (remote_action.type != ControlType::mouse || display.width <= 0 || display.height <= 0)
    return -2;
  POINT position = independent_mouse_.position().value_or(
      POINT{display.left + display.width / 2, display.top + display.height / 2});
  if (!mouse.relative) {
    if (!std::isfinite(mouse.x) || !std::isfinite(mouse.y)) return -2;
    position.x = MouseDisplayCoordinate(mouse.x, display.left, display.width);
    position.y = MouseDisplayCoordinate(mouse.y, display.top, display.height);
  } else if (mouse.flag == MouseFlag::move) {
    if (!std::isfinite(mouse.dx) || !std::isfinite(mouse.dy)) return -2;
    position.x = std::lround(std::clamp<double>(position.x + mouse.dx, display.left, display.right - 1));
    position.y = std::lround(std::clamp<double>(position.y + mouse.dy, display.top, display.bottom - 1));
  }
  ScopedWindowsPhysicalCoordinates coordinates;
  WindowRoute route{&display, clicks_.get()};
  clicks_->rejected = false;
  const int button = MouseButtonIndex(mouse.flag);
  bool sent = false;
  if (mouse.flag == MouseFlag::move) {
    sent = independent_mouse_.Dispatch(route, MouseMessage::move, position);
  } else if (button >= 0 && button < 3) {
    sent = independent_mouse_.Dispatch(route,
        IsMouseButtonUp(mouse.flag) ? MouseMessage::up : MouseMessage::down, position, button);
  } else if (mouse.flag == MouseFlag::wheel_vertical || mouse.flag == MouseFlag::wheel_horizontal) {
    const int delta = mouse.wheel_delta ? mouse.wheel_delta :
        std::clamp(mouse.s, -273, 273) * WHEEL_DELTA;
    sent = independent_mouse_.Dispatch(route, mouse.flag == MouseFlag::wheel_horizontal
        ? MouseMessage::horizontal : MouseMessage::vertical, position, 0, delta);
  }
  if (!sent && !independent_mouse_.pressed()) clicks_->Cancel();
  if ((!sent || clicks_->rejected) && mouse.flag != MouseFlag::move)
    LOG_WARN("Independent pointer target unavailable: rejected={}, button={}", clicks_->rejected, button);
  return sent && !clicks_->rejected ? 0 : -2;
}

void* PlatformMouseController::IndependentKeyboardTarget(int display_index, bool* popup) {
  if (popup) *popup = false;
  auto clicked = independent_mouse_.keyboard_target();
  if (!clicked) return nullptr;
  std::lock_guard lock(display_info_mutex_);
  if (display_index < 0 || static_cast<std::size_t>(display_index) >= display_info_list_.size())
    return nullptr;
  ScopedWindowsPhysicalCoordinates coordinates;
  WindowRoute route{&display_info_list_[display_index]};
  // A menu can appear asynchronously over the original context click.
  // The child popup may have a different root than either the editor or
  // its parent menu. Check both the current point and the opening point.
  const auto& anchor = clicks_->anchor;
  const bool anchored = anchor && route.Current(*anchor);
  if (clicked->popup || anchored) {
    const bool clicked_menu = clicked->popup && route.Current(*clicked);
    auto related = [&](const std::optional<WindowTarget>& hit) {
      return hit && hit->popup &&
             ((anchored && hit->pid == anchor->pid) ||
              (clicked_menu && hit->pid == clicked->pid && hit->thread == clicked->thread));
    };
    auto menu = route.Hit(independent_mouse_.position().value_or(clicked->hit));
    if (!related(menu) && anchored) menu = route.Hit(anchor->hit);
    if (related(menu)) {
      if (popup) *popup = true;
      return DisplayAction::PopupKeyboard(menu->root, menu->bounds, menu->hit);
    }
    // Restore only the verified opener after the menu disappears.
    if (clicked->popup && anchored && !clicked_menu) clicked = anchor;
  }
  // Recheck an unclicked hover against the current z-order. Never redirect
  // keystrokes to whichever window replaced the original target.
  if (!independent_mouse_.clicked() && WindowFromPhysicalPoint(clicked->hit) != clicked->window)
    return nullptr;
  // A drag changes geometry without changing which app was clicked.
  // XAML keyboard sites have no hit rectangle, unlike ordinary child controls.
  if (!route.SameTarget(*clicked)) return nullptr;
  if (auto site = window_input::KeyboardSite(clicked->root, clicked->window, clicked->pid,
                                             clicked->monitor, clicked->bounds))
    return site;
  if (!route.Current(*clicked)) return nullptr;
  GUITHREADINFO gui{};
  gui.cbSize = sizeof(gui);
  if (GetGUIThreadInfo(clicked->thread, &gui) && gui.hwndFocus &&
      GetAncestor(gui.hwndFocus, GA_ROOT) == clicked->root &&
      IsChild(clicked->window, gui.hwndFocus) &&
      WindowRoute::OnOutput(gui.hwndFocus, *clicked) &&
      WindowRoute::OnMonitor(gui.hwndFocus, clicked->monitor)) {
    DWORD pid = 0;
    if (GetWindowThreadProcessId(gui.hwndFocus, &pid) == clicked->thread && pid == clicked->pid)
      return gui.hwndFocus;
  }
  return clicked->window;
}
}  // namespace crossdesk
