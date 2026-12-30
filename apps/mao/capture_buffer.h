// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <libyuv.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <utility>
#include <vector>

namespace crossdesk::mao {

// The caller owns this buffer only for the synchronous capture call. The
// viewport bounds can differ from the aspect ratio of the selected display.
class CaptureBuffer {
 public:
  CaptureBuffer(std::uint8_t* pixels, std::uint32_t capacity,
                std::uint64_t width, std::uint64_t height)
      : pixels_(pixels) {
    if (!width || !height || width > 16384 || height > 16384 ||
        width * height > 16'777'216)
      throw std::runtime_error("capture_target_size_invalid");
    if (!pixels || capacity < width * height * 4)
      throw std::runtime_error("capture_buffer_invalid");
    width_ = static_cast<int>(width);
    height_ = static_cast<int>(height);
  }

  // Write packed, top-down BGRX directly to the caller. Do not allocate a
  // second full-sized source frame or copy pixels beyond the fitted image.
  std::pair<int, int> Write(const std::vector<unsigned char>& source,
                            int width, int height) const {
    if (width <= 0 || height <= 0 ||
        static_cast<std::uint64_t>(width) * height > 16'777'216 ||
        source.size() != static_cast<std::size_t>(width) * height * 4)
      throw std::runtime_error("capture_size_invalid");
    if (width <= width_ && height <= height_) {
      std::memcpy(pixels_, source.data(), source.size());
      return {width, height};
    }

    const auto horizontal = static_cast<std::int64_t>(width_) * height;
    const auto vertical = static_cast<std::int64_t>(height_) * width;
    const int out_width = horizontal <= vertical ? width_ :
        (std::max)(1, static_cast<int>((vertical + height / 2) / height));
    const int out_height = horizontal >= vertical ? height_ :
        (std::max)(1, static_cast<int>((horizontal + width / 2) / width));
    if (libyuv::ARGBScale(source.data(), width * 4, width, height,
                          pixels_, out_width * 4, out_width, out_height,
                          libyuv::kFilterBilinear) != 0)
      throw std::runtime_error("capture_scale_failed");
    return {out_width, out_height};
  }

 private:
  std::uint8_t* pixels_;
  int width_;
  int height_;
};

}  // namespace crossdesk::mao
