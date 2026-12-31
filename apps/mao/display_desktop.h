// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#ifdef _WIN32

#include <Windows.h>

#include "session.h"
#include "virtual_keyboard.h"
#include "device_controller_factory.h"
#include "screen_capturer_factory.h"
#include "../desktop/src/platform/windows/virtual_display/virtual_display_provisioner.h"

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace crossdesk::mao {

class CaptureBuffer;

struct DisplayDescriptor {
  std::string key;
  std::string label;
  std::string kind;
  bool primary = false;
  int left = 0;
  int top = 0;
  int width = 0;
  int height = 0;
};

// Windows display adapter for the MAO host. It uses the same capture and
// input backends as the CrossDesk desktop client, while keeping native display
// handles inside the host process. The parent only sees opaque display keys.
class WindowsDesktop {
 public:
  // |session_key| is only used for displays that do not expose a stable
  // platform identity, such as a virtual display. Physical display keys do
  // not include geometry, primary state or enumeration order.
  explicit WindowsDesktop(std::string session_key = {});
  ~WindowsDesktop();

  WindowsDesktop(const WindowsDesktop&) = delete;
  WindowsDesktop& operator=(const WindowsDesktop&) = delete;

  const std::vector<DisplayDescriptor>& displays() const { return displays_; }
  std::string revision() const { return revision_; }
  bool HasSelection() const { return display_index_ >= 0; }
  // Re-enumerate the topology while preserving the current display by its
  // stable key when it is still present.
  void RefreshDisplays();
  bool Select(const std::string& key);
  // Capture one display without changing the currently attached display.
  Json Preview(const std::string& key);
  // Create one session-owned CrossDesk virtual display and refresh topology.
  // The provisioner releases it when this Host exits.
  bool CreateVirtualDisplay(int width, int height, std::string* error);
  // Destroy the session-owned virtual display identified by |key| and refresh
  // topology. Physical displays and virtual displays owned by another session
  // are rejected without changing the desktop layout.
  bool DestroyVirtualDisplay(const std::string& key, std::string* error);
  // Change capture cadence without changing the selected display.
  void SetCaptureFrameRate(int fps);
  // Web takeover uses a synthetic pointer. Only the physical display
  // topology determines the system cursor boundary.
  void SetHumanControl(bool active);
  // Capture the selected display. When target dimensions are provided, scale
  // the native BGRX/ARGB frame before returning it to the caller.
  Json Capture(int target_width = 0, int target_height = 0,
               const CaptureBuffer* output = nullptr);
  bool Input(const RemoteAction& action);
  bool Release();
  void Pause();
  bool Current() const;

 private:
  void OnFrame(unsigned char* data, int size, int width, int height,
               const char* stream_id,
               const MiniRtcNativeVideoFrame* native_frame);
  void RebuildDisplays();
  VirtualKeyboard::Destination VirtualKeyTarget();
  bool ReleaseVirtualKeys();
  void ConfigurePhysicalMouseIsolation();
  void RestorePhysicalMouseIsolation();
  void RestoreDisplay(int index);
  static std::string DisplayKey(const DisplayInfo& display, std::size_t index,
                                const std::string& session_key);
  static std::string Hex(std::uint64_t value);
  static std::string Base64(const unsigned char* data, std::size_t size);

  std::unique_ptr<ScreenCapturer> capturer_;
  std::unique_ptr<MouseController> mouse_;
  std::unique_ptr<KeyboardCapturer> keyboard_;
  std::vector<DisplayInfo> native_displays_;
  std::vector<DisplayDescriptor> displays_;
  std::string session_key_;
  std::string revision_;
  std::string topology_reasserted_revision_;
  int display_index_ = -1;
  // Read-only MAO previews keep their own capture target.  It must not be
  // exposed as an attached MCU surface, but it also must not be cleared on
  // every 500ms preview request.  Keeping this separate from display_index_
  // avoids the stop/switch/blank cycle that made virtual previews flicker.
  int preview_index_ = -1;
  mutable std::mutex mutex_;
  std::condition_variable frame_ready_;
  std::vector<unsigned char> frame_;
  int frame_width_ = 0;
  int frame_height_ = 0;
  // The capture ABI is synchronous, but repeated requests can observe the
  // same native frame while the display is idle. Cache the encoded projection
  // for that frame so the caller does not redo scaling and base64 work.
  std::uint64_t frame_sequence_ = 0;
  struct EncodedCaptureCache {
    std::uint64_t sequence = 0;
    int width = 0;
    int height = 0;
    std::string pixels;
  } encoded_cache_;
  bool initialized_ = false;
  bool running_ = false;
  VirtualKeyboard virtual_keyboard_;
  std::set<std::tuple<std::size_t, std::uint32_t, bool>> pressed_keys_;
  ::crossdesk::VirtualDisplayProvisioner virtual_display_;
};

}  // namespace crossdesk::mao

#endif
