// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "session.h"

#ifndef _WIN32

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "device_controller_factory.h"
#include "screen_capturer_factory.h"

namespace crossdesk::mao {

class CaptureBuffer;

// A GUI-free local desktop adapter for macOS and Linux. The parent process
// still owns the session and the private pipe. This class only talks to the
// native capture/input backends already used by CrossDesk.
class PosixDesktop {
 public:
  explicit PosixDesktop(int display_index);
  ~PosixDesktop();

  PosixDesktop(const PosixDesktop&) = delete;
  PosixDesktop& operator=(const PosixDesktop&) = delete;

  Json Capture(const CaptureBuffer* output = nullptr);
  // Change capture cadence without changing the selected display.
  void SetCaptureFrameRate(int fps);
  // POSIX backends already use the host's native pointer. Keep the same
  // runtime contract as Windows without introducing a second cursor policy.
  void SetHumanControl(bool active);
  bool Input(const RemoteAction& action);
  bool Release();
  void Pause();
  void Start();
  bool Current() const;

 private:
  void EnsureStarted();
  void OnFrame(unsigned char* data, int size, int width, int height,
               const char* stream_id,
               const MiniRtcNativeVideoFrame* native_frame);

  int display_index_ = 0;
  std::unique_ptr<ScreenCapturer> capturer_;
  std::unique_ptr<MouseController> mouse_;
  std::unique_ptr<KeyboardCapturer> keyboard_;
  std::vector<DisplayInfo> displays_;
  mutable std::mutex mutex_;
  std::condition_variable frame_ready_;
  std::vector<unsigned char> frame_;
  int frame_width_ = 0;
  int frame_height_ = 0;
  bool initialized_ = false;
  bool running_ = false;
  std::set<std::tuple<std::size_t, std::uint32_t, bool>> pressed_keys_;
};

}  // namespace crossdesk::mao

#endif
