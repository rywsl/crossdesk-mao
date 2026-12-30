// SPDX-License-Identifier: GPL-3.0-only
#include "posix_desktop.h"
#include "capture_buffer.h"

#ifndef _WIN32

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <thread>

#include <libyuv.h>

namespace crossdesk::mao {
namespace {

std::string Base64(const unsigned char* data, size_t size) {
  static constexpr char alphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string result;
  result.reserve((size + 2) / 3 * 4);
  for (size_t i = 0; i < size; i += 3) {
    const auto a = data[i];
    const auto b = i + 1 < size ? data[i + 1] : 0;
    const auto c = i + 2 < size ? data[i + 2] : 0;
    result.push_back(alphabet[a >> 2]);
    result.push_back(alphabet[((a & 3) << 4) | (b >> 4)]);
    result.push_back(i + 1 < size ? alphabet[((b & 15) << 2) | (c >> 6)] : '=');
    result.push_back(i + 2 < size ? alphabet[c & 63] : '=');
  }
  return result;
}

}  // namespace

PosixDesktop::PosixDesktop(int display_index) : display_index_(display_index) {
  if (display_index_ < 0 || display_index_ > 32)
    throw std::runtime_error("invalid_display");
  capturer_ = std::unique_ptr<ScreenCapturer>(ScreenCapturerFactory().Create());
  if (!capturer_) throw std::runtime_error("screen_capture_unavailable");
  const auto callback = [this](unsigned char* data, int size, int width,
                               int height, const char* stream_id,
                               const MiniRtcNativeVideoFrame* native_frame) {
    OnFrame(data, size, width, height, stream_id, native_frame);
  };
  if (capturer_->Init(kDesktopWatchFrameRate, callback) != 0)
    throw std::runtime_error("SCREEN_CAPTURE_PERMISSION_REQUIRED");
  initialized_ = true;
  if (capturer_->Start(true) != 0)
    throw std::runtime_error("SCREEN_CAPTURE_PERMISSION_REQUIRED");
  running_ = true;
  displays_ = capturer_->GetDisplayInfoList();
  if (displays_.empty()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    displays_ = capturer_->GetDisplayInfoList();
  }
  if (displays_.empty() || display_index_ >= static_cast<int>(displays_.size()))
    throw std::runtime_error("DISPLAY_UNAVAILABLE");
  if (display_index_ != 0 && capturer_->SwitchTo(display_index_) != 0)
    throw std::runtime_error("DISPLAY_UNAVAILABLE");
  mouse_ = std::unique_ptr<MouseController>(
      static_cast<MouseController*>(DeviceControllerFactory().Create(DeviceControllerFactory::Mouse)));
  keyboard_ = std::unique_ptr<KeyboardCapturer>(
      static_cast<KeyboardCapturer*>(DeviceControllerFactory().Create(DeviceControllerFactory::Keyboard)));
  if (!mouse_ || !keyboard_ || mouse_->Init(displays_) != 0)
    throw std::runtime_error("UI_AUTOMATION_UNAVAILABLE");
}

PosixDesktop::~PosixDesktop() {
  Release();
  if (capturer_) {
    capturer_->Stop();
    capturer_->Destroy();
  }
  if (mouse_) mouse_->Destroy();
}

void PosixDesktop::SetCaptureFrameRate(int fps) {
  if (!capturer_) return;
  capturer_->SetCaptureFrameRate(std::clamp(fps, 1, 60));
}

void PosixDesktop::SetHumanControl(bool) {
  // There is no Windows-style ClipCursor state on this adapter. Input remains
  // routed through the existing native backend, while the shared runtime can
  // still switch capture cadence at the same lifecycle boundary.
}

void PosixDesktop::OnFrame(unsigned char* data, int size, int width, int height,
                           const char*, const MiniRtcNativeVideoFrame* native_frame) {
  if (!data || width <= 0 || height <= 0 ||
      static_cast<size_t>(width) * static_cast<size_t>(height) > 16'777'216 ||
      size < width * height * 3 / 2) {
    // ScreenCaptureKit keeps the CVPixelBuffer in the native frame and asks
    // consumers to materialize NV12 on demand. Copy it before the callback
    // returns because the borrowed native frame has connection scope.
    const auto required = static_cast<size_t>(std::max(0, width)) *
                          static_cast<size_t>(std::max(0, height)) * 3 / 2;
    if (width <= 0 || height <= 0 || !native_frame || !native_frame->owner ||
        !native_frame->copy_to_nv12 || required > 16'777'216) return;
    auto converted_nv12 = std::vector<unsigned char>(required);
    if (native_frame->copy_to_nv12(native_frame->owner, converted_nv12.data(),
                                   required) != 0)
      return;
    data = converted_nv12.data();
    size = static_cast<int>(converted_nv12.size());
    // Keep the temporary NV12 buffer alive through conversion below.
    std::vector<unsigned char> converted(static_cast<size_t>(width) * height * 4);
    const int result = libyuv::NV12ToARGB(
        data, width, data + static_cast<size_t>(width) * height, width,
        converted.data(), width * 4, width, height);
    if (result != 0) return;
    {
      std::lock_guard lock(mutex_);
      frame_ = std::move(converted);
      frame_width_ = width;
      frame_height_ = height;
    }
    frame_ready_.notify_all();
    return;
  }
  std::vector<unsigned char> converted(static_cast<size_t>(width) * height * 4);
  const int result = libyuv::NV12ToARGB(
      data, width, data + static_cast<size_t>(width) * height, width,
      converted.data(), width * 4, width, height);
  if (result != 0) return;
  {
    std::lock_guard lock(mutex_);
    frame_ = std::move(converted);
    frame_width_ = width;
    frame_height_ = height;
  }
  frame_ready_.notify_all();
}

void PosixDesktop::EnsureStarted() {
  if (!initialized_) throw std::runtime_error("screen_capture_unavailable");
  if (running_) return;
  if (capturer_->Start(true) != 0)
    throw std::runtime_error("SCREEN_CAPTURE_PERMISSION_REQUIRED");
  running_ = true;
}

void PosixDesktop::Start() { EnsureStarted(); }

void PosixDesktop::Pause() {
  if (!capturer_ || !running_) return;
  SetCaptureFrameRate(kDesktopWatchFrameRate);
  capturer_->Stop();
  running_ = false;
  Release();
  {
    std::lock_guard lock(mutex_);
    frame_.clear();
    frame_width_ = 0;
    frame_height_ = 0;
  }
}

bool PosixDesktop::Current() const {
  std::lock_guard lock(mutex_);
  return initialized_ && running_ && !frame_.empty();
}

Json PosixDesktop::Capture(const CaptureBuffer* output) {
  EnsureStarted();
  std::unique_lock lock(mutex_);
  if (!frame_ready_.wait_for(lock, std::chrono::seconds(3),
                             [&] { return !frame_.empty(); }))
    throw std::runtime_error("capture_timeout");
  if (output) {
    const auto [width, height] = output->Write(frame_, frame_width_, frame_height_);
    lock.unlock();
    return {{"width", width}, {"height", height}, {"format", "bgrx32"}};
  }
  const auto width = frame_width_;
  const auto height = frame_height_;
  auto pixels = Base64(frame_.data(), frame_.size());
  return {{"width", width}, {"height", height}, {"format", "bgrx32"},
          {"pixels", std::move(pixels)}};
}

bool PosixDesktop::Input(const RemoteAction& action) {
  EnsureStarted();
  if (action.type == ControlType::mouse)
    return mouse_->SendMouseCommand(action, display_index_) == 0;
  if (action.type == ControlType::text_input)
    return keyboard_->SendTextCommand(action.text) == 0;
  if (action.type != ControlType::keyboard) return false;
  const bool down = action.k.flag == KeyFlag::key_down;
  const auto key = std::make_tuple(action.k.key_value, action.k.scan_code, action.k.extended);
  if (!down && !pressed_keys_.count(key)) return false;
  if (keyboard_->SendKeyboardCommand(static_cast<int>(action.k.key_value), down,
                                     action.k.scan_code, action.k.extended) != 0)
    return false;
  if (down) pressed_keys_.insert(key);
  else pressed_keys_.erase(key);
  return true;
}

bool PosixDesktop::Release() {
  bool ok = true;
  if (keyboard_) {
    for (const auto& [key, scan_code, extended] : pressed_keys_)
      ok = keyboard_->SendKeyboardCommand(static_cast<int>(key), false,
                                          scan_code, extended) == 0 && ok;
  }
  pressed_keys_.clear();
  if (mouse_) ok = mouse_->ReleasePressedButtons() == kAllMouseButtons && ok;
  return ok;
}

}  // namespace crossdesk::mao

#endif
