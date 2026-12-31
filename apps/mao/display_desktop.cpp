// SPDX-License-Identifier: GPL-3.0-only
#include "display_desktop.h"
#include "capture_buffer.h"

#ifdef _WIN32

#include <Windows.h>
#include <wincrypt.h>

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>

#include <libyuv.h>
#include "../desktop/src/log/rd_log.h"
#include "../desktop/src/platform/windows/virtual_display/vdd_display.h"
#include "../desktop/src/platform/windows/windows_thread_dpi.h"
#include "physical_cursor_isolation.h"

namespace crossdesk::mao {
namespace {

PhysicalCursorIsolation cursor_isolation;

struct WindowsCursor {
  std::optional<CursorBounds> Read() const {
    RECT clip{};
    if (!GetClipCursor(&clip)) return std::nullopt;
    return CursorBounds{clip.left, clip.top, clip.right, clip.bottom};
  }
  CursorBounds Desktop() const {
    const auto x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const auto y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    return {x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN),
            y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
  }
  bool Write(std::optional<CursorBounds> bounds) const {
    if (!bounds) return ClipCursor(nullptr) != FALSE;
    // Avoid a warp even if the user crossed a boundary during enumeration.
    POINT point{};
    if (!GetPhysicalCursorPos(&point) || !bounds->Contains(point.x, point.y)) return false;
    const RECT clip{bounds->left, bounds->top, bounds->right, bounds->bottom};
    return ClipCursor(&clip) != FALSE;
  }
};

std::uint64_t Fnv1a(const std::string& value) {
  std::uint64_t hash = 1469598103934665603ull;
  for (unsigned char byte : value) {
    hash ^= byte;
    hash *= 1099511628211ull;
  }
  return hash;
}

std::string SafeLabel(std::string value) {
  for (char& c : value) {
    if (c == '\r' || c == '\n') c = ' ';
  }
  if (value.empty()) value = "显示器";
  if (value.size() > 160) value.resize(160);
  return value;
}

bool IsVirtualDisplay(const DisplayInfo& display) {
  if (display.name.find("Virtual") != std::string::npos ||
      display.name.find("virtual") != std::string::npos ||
      display.name == kCrossDeskVirtualDisplayName) return true;
  if (display.name.empty()) return false;
  const int size = MultiByteToWideChar(CP_UTF8, 0, display.name.data(),
                                       static_cast<int>(display.name.size()), nullptr, 0);
  if (size <= 0) return false;
  std::wstring name(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, display.name.data(),
                      static_cast<int>(display.name.size()), name.data(), size);
  if (::crossdesk::IsVddDisplayDevice(name)) return true;
  if (name.rfind(L"\\\\.\\", 0) != 0)
    return ::crossdesk::IsVddDisplayDevice(L"\\\\.\\" + name);
  return false;
}

}  // namespace

std::string WindowsDesktop::Hex(std::uint64_t value) {
  std::ostringstream output;
  output << std::hex << std::setfill('0') << std::setw(16) << value;
  return output.str();
}

std::string WindowsDesktop::DisplayKey(const DisplayInfo& display, std::size_t index,
                                       const std::string& session_key) {
  const bool virtual_display = IsVirtualDisplay(display);
  std::ostringstream value;
  if (virtual_display || display.name.empty()) {
    // Prefer the managed VDD target identity over DISPLAYn. Windows can
    // recycle GDI display numbers after a physical hotplug while the VDD PnP
    // target remains the same. Hashing the recycled name would make MAO
    // retire and recreate the virtual surface during that transition.
    std::string managed_key;
    if (virtual_display && !display.name.empty()) {
      std::wstring device;
      const int size = MultiByteToWideChar(CP_UTF8, 0, display.name.data(),
                                           static_cast<int>(display.name.size()),
                                           nullptr, 0);
      if (size > 0) {
        device.resize(static_cast<std::size_t>(size));
        MultiByteToWideChar(CP_UTF8, 0, display.name.data(),
                            static_cast<int>(display.name.size()), device.data(), size);
        if (device.rfind(L"\\\\.\\", 0) != 0) device = L"\\\\.\\" + device;
        managed_key = ::crossdesk::ManagedVddKey(device);
      }
    }
    if (!managed_key.empty()) {
      value << "managed\n" << managed_key;
    } else {
      // Virtual outputs without a managed target identity remain scoped to
      // this host session and backend name. Duplicate names are disambiguated
      // in RebuildDisplays below.
      value << "session\n" << session_key << '\n' << display.name;
    }
  } else {
    // The backend's device name is the only stable identity available through
    // DisplayInfo. Geometry, primary state and enumeration order are topology
    // attributes and must not invalidate the key.
    value << "device\n" << display.name;
  }
  return "display-" + Hex(Fnv1a(value.str()));
}

std::string WindowsDesktop::Base64(const unsigned char* data, std::size_t size) {
#ifdef _WIN32
  if (size > static_cast<std::size_t>(std::numeric_limits<DWORD>::max()))
    throw std::runtime_error("capture_size_invalid");
  DWORD length = 0;
  constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
  if (!CryptBinaryToStringA(data, static_cast<DWORD>(size), flags, nullptr, &length) || !length)
    throw std::runtime_error("capture_encode_failed");
  std::string result(length, '\0');
  if (!CryptBinaryToStringA(data, static_cast<DWORD>(size), flags, result.data(), &length))
    throw std::runtime_error("capture_encode_failed");
  result.resize(length);
  if (!result.empty() && result.back() == '\0') result.pop_back();
  return result;
#else
  static constexpr char alphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string result;
  result.reserve((size + 2) / 3 * 4);
  for (std::size_t i = 0; i < size; i += 3) {
    const auto a = data[i];
    const auto b = i + 1 < size ? data[i + 1] : 0;
    const auto c = i + 2 < size ? data[i + 2] : 0;
    result.push_back(alphabet[a >> 2]);
    result.push_back(alphabet[((a & 3) << 4) | (b >> 4)]);
    result.push_back(i + 1 < size ? alphabet[((b & 15) << 2) | (c >> 6)] : '=');
    result.push_back(i + 2 < size ? alphabet[c & 63] : '=');
  }
  return result;
#endif
}

WindowsDesktop::WindowsDesktop(std::string session_key)
    : session_key_(std::move(session_key)) {
  capturer_ = std::unique_ptr<ScreenCapturer>(ScreenCapturerFactory().Create());
  if (!capturer_) throw std::runtime_error("screen_capture_unavailable");
  // Preview starts and stops a temporary capture backend. MAO owns the VDD
  // session separately, so stopping that backend must not release the VDD.
  capturer_->SetRetainVirtualDisplayOnStop(true);
  const auto callback = [this](unsigned char* data, int size, int width, int height,
                               const char* stream_id,
                               const MiniRtcNativeVideoFrame* native_frame) {
    OnFrame(data, size, width, height, stream_id, native_frame);
  };
  if (capturer_->Init(kDesktopWatchFrameRate, callback) != 0)
    throw std::runtime_error("SCREEN_CAPTURE_PERMISSION_REQUIRED");
  initialized_ = true;
  // Keep display discovery separate from capture ownership. A LocalDesktop
  // surface is created for every display allowed by MAO, while the inventory
  // owner may already hold a DXGI duplication for the physical monitor. Do
  // not start another capture backend here. Select() records the target while
  // stopped and Capture()/Input() starts the backend only for that surface.
  RebuildDisplays();
  if (displays_.empty()) throw std::runtime_error("DISPLAY_UNAVAILABLE");
  mouse_ = std::unique_ptr<MouseController>(
      static_cast<MouseController*>(DeviceControllerFactory().Create(DeviceControllerFactory::Mouse)));
  keyboard_ = std::unique_ptr<KeyboardCapturer>(
      static_cast<KeyboardCapturer*>(DeviceControllerFactory().Create(DeviceControllerFactory::Keyboard)));
  if (!mouse_ || !keyboard_ || mouse_->Init(native_displays_) != 0)
    throw std::runtime_error("UI_AUTOMATION_UNAVAILABLE");
  ConfigurePhysicalMouseIsolation();
}

WindowsDesktop::~WindowsDesktop() {
  Release();
  RestorePhysicalMouseIsolation();
  if (capturer_) {
    capturer_->Stop();
    capturer_->Destroy();
  }
  if (mouse_) mouse_->Destroy();
}

void WindowsDesktop::SetCaptureFrameRate(int fps) {
  if (!capturer_) return;
  capturer_->SetCaptureFrameRate(std::clamp(fps, 1, 60));
}

void WindowsDesktop::SetHumanControl(bool) {
  if (mouse_) mouse_->SetVirtualLaunchDisplay(-1);
  // Both writers use a synthetic pointer. Browser focus and takeover must
  // never resize the physical desktop boundary to the Web viewport.
}

void WindowsDesktop::RebuildDisplays() {
  // A physical hotplug can leave the session-owned VDD target inactive while
  // its PnP node is still present. Do not publish a transient laptop-only
  // inventory. Reassert the inactive target and refresh the capture backend
  // before allowing MAO to reconcile display surfaces.
  const bool preserve_virtual = virtual_display_.active() &&
      std::any_of(displays_.begin(), displays_.end(), [](const auto& item) {
        return item.kind == "virtual";
      });
  if (preserve_virtual) {
    for (int attempt = 0; attempt < 5; ++attempt) {
      const auto current = capturer_->GetDisplayInfoList();
      const bool has_virtual = std::any_of(current.begin(), current.end(),
                                           [](const auto& item) { return IsVirtualDisplay(item); });
      if (has_virtual) break;
      std::string error;
      if (virtual_display_.ReassertTopology(&error)) {
        const bool refreshed = running_
            ? capturer_->RefreshDisplayTopology() == 0
            : capturer_->RefreshIdleDisplays([](std::size_t) { return true; });
        LOG_INFO("MAO VDD: reasserted topology after display change, backend_refreshed={}, attempt={}",
                 refreshed, attempt + 1);
      } else {
        LOG_WARN("MAO VDD: topology reassert attempt {} deferred: {}", attempt + 1,
                 error.empty() ? "unknown_error" : error);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    const auto settled = capturer_->GetDisplayInfoList();
    const bool has_virtual = std::any_of(settled.begin(), settled.end(),
                                         [](const auto& item) { return IsVirtualDisplay(item); });
    if (!has_virtual) {
      LOG_WARN("MAO VDD: retaining the previous display inventory while the virtual target settles");
      return;
    }
  }
  native_displays_ = capturer_->GetDisplayInfoList();
  // The capture backend can republish its display list after a topology
  // change. Keep mouse coordinate geometry in the same index order as the
  // refreshed capture list before any input is accepted for the new surface.
  // During construction |mouse_| is still null and is initialized with this
  // list immediately afterwards.
  if (mouse_) mouse_->UpdateDisplayInfoList(native_displays_);
  displays_.clear();
  std::vector<std::string> revision_entries;
  revision_entries.reserve(native_displays_.size());
  for (std::size_t index = 0; index < native_displays_.size(); ++index) {
    const auto& display = native_displays_[index];
    DisplayDescriptor descriptor;
    descriptor.key = DisplayKey(display, index, session_key_);
    if (std::any_of(displays_.begin(), displays_.end(), [&](const auto& item) {
          return item.key == descriptor.key;
        })) {
      descriptor.key += "-" + Hex(index);
    }
    descriptor.label = SafeLabel(display.name);
    descriptor.kind = IsVirtualDisplay(display) ? "virtual" : "physical";
    descriptor.primary = display.is_primary;
    descriptor.left = display.left;
    descriptor.top = display.top;
    descriptor.width = display.width;
    descriptor.height = display.height;
    displays_.push_back(descriptor);
    revision_entries.push_back(descriptor.key + '|' + descriptor.label + '|' + descriptor.kind +
                               '|' + std::to_string(descriptor.left) + ',' +
                               std::to_string(descriptor.top) + ',' + std::to_string(descriptor.width) +
                               ',' + std::to_string(descriptor.height) + ';');
  }
  std::sort(revision_entries.begin(), revision_entries.end());
  std::string revision_input;
  for (const auto& entry : revision_entries) revision_input += entry;
  revision_ = "display-rev-" + Hex(Fnv1a(revision_input));
  if (!virtual_display_.active()) topology_reasserted_revision_.clear();
  if (mouse_) ConfigurePhysicalMouseIsolation();
  if (virtual_display_.active() && topology_reasserted_revision_ != revision_) {
    std::string error;
    if (virtual_display_.ReassertTopology(&error)) {
      topology_reasserted_revision_ = revision_;
    } else {
      LOG_WARN("MAO VDD: physical topology reassertion deferred: {}",
               error.empty() ? "unknown_error" : error);
    }
  }
}

void WindowsDesktop::ConfigurePhysicalMouseIsolation() {
  ScopedWindowsPhysicalCoordinates coordinates;
  WindowsCursor cursor;
  POINT point{};
  if (!GetPhysicalCursorPos(&point)) return;
  const auto bounds = PhysicalCursorBounds(displays_, point.x, point.y);
  if (!cursor_isolation.Update(this, bounds, cursor))
    LOG_WARN("MAO: could not update physical display cursor bounds");
}

void WindowsDesktop::RestorePhysicalMouseIsolation() {
  ScopedWindowsPhysicalCoordinates coordinates;
  WindowsCursor cursor;
  if (!cursor_isolation.Update(this, std::nullopt, cursor))
    LOG_WARN("MAO: could not release physical display cursor bounds");
}

void WindowsDesktop::RefreshDisplays() {
  std::string current_key;
  const int previous_index = display_index_;
  const auto previous_revision = revision_;
  if (previous_index >= 0 && static_cast<std::size_t>(previous_index) < displays_.size())
    current_key = displays_[previous_index].key;
  RebuildDisplays();
  int next_index = -1;
  if (!current_key.empty()) {
    for (std::size_t index = 0; index < displays_.size(); ++index) {
      if (displays_[index].key == current_key) {
        next_index = static_cast<int>(index);
        break;
      }
    }
  }
  if (mouse_ && (next_index != previous_index || previous_revision != revision_))
    mouse_->SetVirtualLaunchDisplay(-1);
  if (next_index != previous_index) ReleaseVirtualKeys();
  if (next_index != previous_index && mouse_ &&
      mouse_->ReleasePressedButtons() != kAllMouseButtons)
    LOG_WARN("MAO: failed to release pointer buttons during display topology refresh");
  // Display inventory and authorization are intentionally usable before the
  // capture backend is running.  A stopped backend has no committed output
  // mapping yet, so asking it to switch here can return DISPLAY_UNAVAILABLE
  // even though the display is valid and can be selected once capture starts.
  if (running_ && next_index >= 0 && next_index != previous_index) {
    if (capturer_->SwitchTo(next_index) != 0) next_index = -1;
  }
  display_index_ = next_index;
  {
    std::lock_guard lock(mutex_);
    frame_.clear();
    frame_width_ = 0;
    frame_height_ = 0;
    encoded_cache_ = {};
  }
  frame_ready_.notify_all();
}

bool WindowsDesktop::Select(const std::string& key) {
  const auto found = std::find_if(displays_.begin(), displays_.end(),
                                  [&](const auto& item) { return item.key == key; });
  if (found == displays_.end()) throw std::runtime_error("DISPLAY_NOT_FOUND");
  const auto index = static_cast<int>(std::distance(displays_.begin(), found));
  // An attached MCU surface supersedes a read-only preview target.
  preview_index_ = -1;
  if (display_index_ != index && mouse_) mouse_->SetVirtualLaunchDisplay(-1);
  if (display_index_ != index) ReleaseVirtualKeys();
  if (display_index_ != index && mouse_ &&
      mouse_->ReleasePressedButtons() != kAllMouseButtons)
    throw std::runtime_error("UI_AUTOMATION_UNAVAILABLE");
  // Selecting a display is a control-plane operation.  Keep it independent
  // from DXGI/WGC output ownership and apply the backend switch when the first
  // frame is requested.  This is required for MAO's lazy-start authorization
  // flow, where a surface is selected before any capture output exists.
  if (running_ && capturer_->SwitchTo(index) != 0)
    throw std::runtime_error("DISPLAY_UNAVAILABLE");
  display_index_ = index;
  {
    std::lock_guard lock(mutex_);
    frame_.clear();
    frame_width_ = 0;
    frame_height_ = 0;
    encoded_cache_ = {};
  }
  frame_ready_.notify_all();
  return true;
}

void WindowsDesktop::RestoreDisplay(int index) {
  preview_index_ = -1;
  if (display_index_ != index && mouse_) mouse_->SetVirtualLaunchDisplay(-1);
  if (display_index_ != index) ReleaseVirtualKeys();
  if (display_index_ != index && mouse_ &&
      mouse_->ReleasePressedButtons() != kAllMouseButtons)
    throw std::runtime_error("UI_AUTOMATION_UNAVAILABLE");
  if (running_ && index >= 0) {
    if (capturer_->SwitchTo(index) != 0)
      throw std::runtime_error("DISPLAY_UNAVAILABLE");
  }
  display_index_ = index;
  {
    std::lock_guard lock(mutex_);
    frame_.clear();
    frame_width_ = 0;
    frame_height_ = 0;
    encoded_cache_ = {};
  }
  frame_ready_.notify_all();
}

void WindowsDesktop::OnFrame(unsigned char* data, int size, int width, int height,
                             const char*, const MiniRtcNativeVideoFrame* native_frame) {
  const int target_index = preview_index_ >= 0 ? preview_index_ : display_index_;
  if (target_index < 0 || width <= 0 || height <= 0 ||
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height) > 16'777'216) return;
  const auto required = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3 / 2;
  std::vector<unsigned char> converted(static_cast<std::size_t>(width) * height * 4);
  if ((!data || size < static_cast<int>(required)) && native_frame && native_frame->owner &&
      native_frame->copy_to_nv12) {
    auto nv12 = std::vector<unsigned char>(required);
    if (native_frame->copy_to_nv12(native_frame->owner, nv12.data(), required) != 0) return;
    if (libyuv::NV12ToARGB(nv12.data(), width, nv12.data() + static_cast<std::size_t>(width) * height,
                           width, converted.data(), width * 4, width, height) != 0) return;
  } else {
    if (!data || size < static_cast<int>(required)) return;
    if (libyuv::NV12ToARGB(data, width, data + static_cast<std::size_t>(width) * height,
                           width, converted.data(), width * 4, width, height) != 0) return;
  }
  {
    std::lock_guard lock(mutex_);
    frame_ = std::move(converted);
    frame_width_ = width;
    frame_height_ = height;
    ++frame_sequence_;
    encoded_cache_ = {};
  }
  frame_ready_.notify_all();
}

Json WindowsDesktop::Capture(int target_width, int target_height,
                             const CaptureBuffer* output) {
  const int target_index = preview_index_ >= 0 ? preview_index_ : display_index_;
  if (target_index < 0) throw std::runtime_error("DISPLAY_SELECTION_REQUIRED");
  if (display_index_ >= 0 && mouse_) mouse_->PollVirtualLaunch(display_index_);
  if (!running_) {
    if (capturer_->Start(true) != 0) throw std::runtime_error("SCREEN_CAPTURE_PERMISSION_REQUIRED");
    running_ = true;
    // Start() uses the backend's previous monitor, which is normally slot 0
    // for a newly created Host.  Apply the deferred control-plane selection
    // only after the backend owns an output, then discard any frame emitted
    // during that short transition so the caller never receives another
    // display's pixels.
    if (capturer_->SwitchTo(target_index) != 0) {
      capturer_->Stop();
      running_ = false;
      throw std::runtime_error("DISPLAY_UNAVAILABLE");
    }
    {
      std::lock_guard reset_lock(mutex_);
      frame_.clear();
      frame_width_ = 0;
      frame_height_ = 0;
      encoded_cache_ = {};
    }
  }
  std::vector<unsigned char> source;
  int source_width = 0;
  int source_height = 0;
  std::uint64_t source_sequence = 0;
  std::unique_lock lock(mutex_);
  if (!frame_ready_.wait_for(lock, std::chrono::seconds(3), [&] { return !frame_.empty(); }))
    throw std::runtime_error("capture_timeout");
  source_width = frame_width_;
  source_height = frame_height_;
  source_sequence = frame_sequence_;
  if (output) {
    const auto [width, height] = output->Write(frame_, source_width, source_height);
    lock.unlock();
    return {{"width", width}, {"height", height}, {"format", "bgrx32"},
            {"sourceSequence", source_sequence}};
  }
  const bool has_target = target_width > 0 && target_height > 0;
  const int requested_width = has_target ? target_width : source_width;
  const int requested_height = has_target ? target_height : source_height;
  if (encoded_cache_.sequence == source_sequence &&
      encoded_cache_.width == requested_width &&
      encoded_cache_.height == requested_height && !encoded_cache_.pixels.empty()) {
    auto pixels = encoded_cache_.pixels;
    lock.unlock();
    return {{"width", requested_width}, {"height", requested_height},
            {"format", "bgrx32"}, {"pixels", std::move(pixels)}};
  }
  source = frame_;
  lock.unlock();

  if (target_width <= 0 || target_height <= 0 ||
      (target_width == source_width && target_height == source_height)) {
    auto encoded = Base64(source.data(), source.size());
    {
      std::lock_guard cache_lock(mutex_);
      if (frame_sequence_ == source_sequence) {
        encoded_cache_ = {source_sequence, source_width, source_height, encoded};
      }
    }
    return {{"width", source_width}, {"height", source_height}, {"format", "bgrx32"},
            {"pixels", std::move(encoded)}};
  }
  if (target_width < 1 || target_height < 1 ||
      static_cast<std::size_t>(target_width) * static_cast<std::size_t>(target_height) > 16'777'216)
    throw std::runtime_error("capture_target_size_invalid");
  std::vector<unsigned char> scaled(static_cast<std::size_t>(target_width) * target_height * 4);
  if (libyuv::ARGBScale(source.data(), source_width * 4, source_width, source_height,
                        scaled.data(), target_width * 4, target_width, target_height,
                        libyuv::kFilterBilinear) != 0)
    throw std::runtime_error("capture_scale_failed");
  auto encoded = Base64(scaled.data(), scaled.size());
  {
    std::lock_guard cache_lock(mutex_);
    if (frame_sequence_ == source_sequence) {
      encoded_cache_ = {source_sequence, target_width, target_height, encoded};
    }
  }
  return {{"width", target_width}, {"height", target_height}, {"format", "bgrx32"},
          {"pixels", std::move(encoded)}};
}

Json WindowsDesktop::Preview(const std::string& key) {
  const int previous = display_index_;
  const bool was_running = running_;
  // Keep a VDD capture backend warm between the 500 ms read-only preview polls.
  // Repeated Start/Stop cycles can race DWM while the software monitor settles.
  const bool keep_capture = virtual_display_.active();
  const auto found = std::find_if(displays_.begin(), displays_.end(),
                                  [&](const auto& item) { return item.key == key; });
  if (found == displays_.end()) throw std::runtime_error("DISPLAY_NOT_FOUND");
  const int expected_width = found->width;
  const int expected_height = found->height;
  try {
    const int index = static_cast<int>(std::distance(displays_.begin(), found));
    const int previous_preview = preview_index_;
    preview_index_ = index;
    // Keep a virtual-display capture warm across preview polls.  Switching a
    // preview target still invalidates the old frame, while repeating the same
    // request leaves the active frame intact.
    if (running_ && previous_preview != index) {
      if (capturer_->SwitchTo(index) != 0)
        throw std::runtime_error("DISPLAY_UNAVAILABLE");
      std::lock_guard lock(mutex_);
      frame_.clear();
      frame_width_ = 0;
      frame_height_ = 0;
      encoded_cache_ = {};
      frame_ready_.notify_all();
    }
    Json result;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    for (;;) {
      result = Capture();
      const int width = result.value("width", 0);
      const int height = result.value("height", 0);
      if ((expected_width <= 0 || expected_height <= 0) ||
          (width == expected_width && height == expected_height)) break;
      {
        std::lock_guard lock(mutex_);
        frame_.clear();
        frame_width_ = 0;
        frame_height_ = 0;
        encoded_cache_ = {};
      }
      frame_ready_.notify_all();
      if (std::chrono::steady_clock::now() >= deadline)
        throw std::runtime_error("capture_display_mismatch");
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    const bool preserve_preview = keep_capture && previous < 0;
    if (!preserve_preview) RestoreDisplay(previous);
    // Preview is read-only and must not retain a DXGI duplication after the
    // request completes. A freshly created Host has no selected surface and
    // Capture() starts the backend only for this preview, so stop that
    // temporary capture before returning to the inventory state.
    if (!was_running && running_ && !keep_capture) {
      capturer_->Stop();
      running_ = false;
      std::lock_guard lock(mutex_);
      frame_.clear();
      frame_width_ = 0;
      frame_height_ = 0;
      encoded_cache_ = {};
    }
    return result;
  } catch (...) {
    try {
      RestoreDisplay(previous);
    } catch (...) {
      // Preserve the capture failure. The parent will observe the next
      // operation as unavailable if the previous target cannot be restored.
    }
    if (!was_running && running_ && !keep_capture) {
      capturer_->Stop();
      running_ = false;
      std::lock_guard lock(mutex_);
      frame_.clear();
      frame_width_ = 0;
      frame_height_ = 0;
      encoded_cache_ = {};
    }
    throw;
  }
}

bool WindowsDesktop::CreateVirtualDisplay(int width, int height, std::string* error) {
  if (error) error->clear();
  if (width < 640 || width > 7680 || height < 480 || height > 4320) {
    if (error) *error = "virtual_display_size_invalid";
    return false;
  }
  auto settings = ::crossdesk::ResolveVirtualDisplaySettings(false);
  settings.mode = ::crossdesk::VirtualDisplayMode{width, height};
  const bool already_owned = virtual_display_.active();
  // A new acquisition owns a fresh topology assertion. Do not let a revision
  // from a previous virtual display suppress the first reassertion after
  // recreation.
  topology_reasserted_revision_.clear();
  // A live 2560x1440 stream converts every NV12 frame to BGRX on the host.
  // Provisioning a VDD can take several seconds, so keep the existing desktop
  // session responsive without paying the normal 30 fps conversion cost.
  struct CaptureRateGuard {
    ScreenCapturer* capturer;
    explicit CaptureRateGuard(ScreenCapturer* value) : capturer(value) {
      if (capturer) capturer->SetCaptureFrameRate(5);
    }
    ~CaptureRateGuard() {
      if (capturer) capturer->SetCaptureFrameRate(kDesktopWatchFrameRate);
    }
  } capture_rate_guard(capturer_.get());
  virtual_display_.PrepareAcquire();
  if (!virtual_display_.Acquire(settings, error, false)) {
    if (error && error->empty()) *error = "vdd_acquire_failed";
    LOG_WARN("MAO VDD: create failed for {}x{}, error={}", width, height,
             error && !error->empty() ? *error : "vdd_acquire_failed");
    return false;
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  bool backend_refreshed = false;
  for (;;) {
    // The inventory Host deliberately keeps capture stopped. RefreshIdleDisplays
    // uses the Windows GDI enumerator while idle, so it can observe the newly
    // attached VDD without starting DXGI, changing the physical topology, or
    // holding a long-lived capture backend just to create a display surface.
    if (capturer_->RefreshIdleDisplays([](std::size_t) { return true; })) {
      backend_refreshed = true;
      RefreshDisplays();
      const auto exists = std::any_of(displays_.begin(), displays_.end(), [](const auto& item) {
        return item.kind == "virtual";
      });
      if (exists) return true;
    }
    if (std::chrono::steady_clock::now() >= deadline) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  if (error) *error = backend_refreshed ? "virtual_display_not_visible"
                                       : "virtual_display_backend_refresh_failed";
  // A failed topology refresh must not strand the elevated VDD owner. The
  // owner is session-scoped, so release only a display acquired by this
  // request and preserve an already-active display owned by the session.
  if (!already_owned) {
    virtual_display_.Release();
    if (virtual_display_.NeedsRelease())
      LOG_WARN("MAO VDD: failed create cleanup left the owner active");
  }
  LOG_WARN("MAO VDD: virtual display was not visible after bounded topology refresh");
  return false;
}

bool WindowsDesktop::DestroyVirtualDisplay(const std::string& key, std::string* error) {
  if (error) error->clear();
  RefreshDisplays();
  const auto found = std::find_if(displays_.begin(), displays_.end(),
                                  [&](const auto& item) { return item.key == key; });
  if (found == displays_.end()) {
    if (error) *error = "DISPLAY_NOT_FOUND";
    return false;
  }
  if (found->kind != "virtual") {
    if (error) *error = "VIRTUAL_DISPLAY_REQUIRED";
    return false;
  }
  if (!virtual_display_.active()) {
    if (error) *error = "VIRTUAL_DISPLAY_NOT_OWNED";
    return false;
  }
  // Fence capture and input before ejecting the software monitor. This keeps
  // a stale selected index from being reused while Windows removes the path.
  Release();
  display_index_ = -1;
  {
    std::lock_guard lock(mutex_);
    frame_.clear();
    frame_width_ = 0;
    frame_height_ = 0;
    encoded_cache_ = {};
  }
  frame_ready_.notify_all();
  if (running_) {
    capturer_->Stop();
    running_ = false;
  }
  SetCaptureFrameRate(5);
  virtual_display_.Release();
  if (virtual_display_.NeedsRelease()) {
    if (error && error->empty()) *error = "VIRTUAL_DISPLAY_RELEASE_FAILED";
    return false;
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  for (;;) {
    // The inventory Host is intentionally stopped between requests. Use the
    // idle GDI enumerator after releasing the VDD instead of requiring a live
    // DXGI capture backend just to observe the monitor removal.
    if (capturer_->RefreshIdleDisplays([](std::size_t) { return true; })) {
      RefreshDisplays();
      const auto still_present = std::any_of(displays_.begin(), displays_.end(),
                                             [](const auto& item) { return item.kind == "virtual"; });
      if (!still_present) {
        // An MAO-created VDD is independent from the physical topology. Once
        // its PnP node is gone, Windows owns the physical display state again.
        // Do not force TARGET_PREFERRED_MODE here. That legacy recovery path
        // changes the user's active resolution and can omit the current
        // refresh timing, which makes windows visibly stretch on close.
        SetCaptureFrameRate(kDesktopWatchFrameRate);
        return true;
      }
    }
    if (std::chrono::steady_clock::now() >= deadline) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  if (error) *error = "virtual_display_not_removed";
  LOG_WARN("MAO VDD: virtual display was not removed after bounded topology refresh");
  return false;
}

bool WindowsDesktop::Input(const RemoteAction& action) {
  if (display_index_ < 0) return false;
  if (!running_) {
    if (capturer_->Start(true) != 0) return false;
    running_ = true;
  }
  if (action.type == ControlType::mouse) {
    if (display_index_ < 0 || static_cast<std::size_t>(display_index_) >= native_displays_.size())
      return false;
    if (MouseButtonIndex(action.m.flag) >= 0 && !IsMouseButtonUp(action.m.flag))
      ReleaseVirtualKeys();
    mouse_->SetVirtualLaunchDisplay(
        static_cast<std::size_t>(display_index_) < displays_.size() &&
        displays_[display_index_].kind == "virtual" ? display_index_ : -1);
    const auto result = mouse_->SendMouseCommandForDisplay(action, display_index_, true);
    Require(result != -2, "input_target_unavailable");
    return result == 0;
  }
  if (static_cast<std::size_t>(display_index_) >= displays_.size()) return false;
  if (action.type != ControlType::keyboard && action.type != ControlType::text_input) return false;
  if (displays_[display_index_].kind == "virtual") {
    const auto resolve = [this] { return VirtualKeyTarget(); };
    const auto result = action.type == ControlType::text_input
        ? virtual_keyboard_.Text(action.text, resolve, PostMessageW)
        : virtual_keyboard_.Key(static_cast<UINT>(action.k.key_value),
                                action.k.flag == KeyFlag::key_down, action.k.scan_code,
                                action.k.extended, resolve, PostMessageW);
    // No message was posted on rejection. The session has consumed seq, but
    // the display and lease are still valid. A partial text effect is uncertain.
    Require(result != VirtualKeyboard::Result::unavailable, "input_target_unavailable");
    return result == VirtualKeyboard::Result::sent;
  }
  if (action.type == ControlType::text_input)
    return keyboard_->SendTextCommand(action.text) == 0;
  const bool down = action.k.flag == KeyFlag::key_down;
  const auto key = std::make_tuple(action.k.key_value, action.k.scan_code, action.k.extended);
  if (!down && !pressed_keys_.count(key)) return false;
  if (keyboard_->SendKeyboardCommand(static_cast<int>(action.k.key_value), down,
                                     action.k.scan_code, action.k.extended) != 0) return false;
  if (down) pressed_keys_.insert(key);
  else pressed_keys_.erase(key);
  return true;
}

VirtualKeyboard::Destination WindowsDesktop::VirtualKeyTarget() {
  if (display_index_ < 0 || !mouse_) return {};
  bool popup = false;
  auto window = static_cast<HWND>(mouse_->IndependentKeyboardTarget(display_index_, &popup));
  return {window, popup};
}

bool WindowsDesktop::ReleaseVirtualKeys() {
  return virtual_keyboard_.Release([this] { return VirtualKeyTarget(); }, PostMessageW);
}

bool WindowsDesktop::Release() {
  preview_index_ = -1;
  if (mouse_) mouse_->SetVirtualLaunchDisplay(-1);
  bool ok = ReleaseVirtualKeys();
  if (keyboard_) {
    for (const auto& [key, scan_code, extended] : pressed_keys_)
      ok = keyboard_->SendKeyboardCommand(static_cast<int>(key), false, scan_code, extended) == 0 && ok;
  }
  pressed_keys_.clear();
  if (mouse_) ok = mouse_->ReleasePressedButtons() == kAllMouseButtons && ok;
  return ok;
}

void WindowsDesktop::Pause() {
  if (!capturer_ || !running_) return;
  SetCaptureFrameRate(kDesktopWatchFrameRate);
  capturer_->Stop();
  running_ = false;
  Release();
  std::lock_guard lock(mutex_);
  frame_.clear();
  frame_width_ = 0;
  frame_height_ = 0;
  encoded_cache_ = {};
}

bool WindowsDesktop::Current() const {
  std::lock_guard lock(mutex_);
  return initialized_ && running_ && display_index_ >= 0 && !frame_.empty();
}

}  // namespace crossdesk::mao

#endif
