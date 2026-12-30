#include "mao_computer_use_runtime.h"
#include "capture_buffer.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace {
bool CheckProjection() {
  using crossdesk::mao::CaptureBuffer;
  // Synthetic input, no screen capture or desktop permissions needed.
  std::array<std::uint8_t, 4 * 16 * 16 + 1> destination{};
  std::vector<unsigned char> source(16 * 9 * 4);
  for (std::size_t i = 0; i < source.size(); ++i)
    source[i] = static_cast<unsigned char>(i * 7 + 3);
  const CaptureBuffer larger(destination.data(), 16 * 16 * 4, 16, 16);
  if (larger.Write(source, 16, 9) != std::make_pair(16, 9) ||
      !std::equal(source.begin(), source.end(), destination.begin()) ||
      destination[source.size()] != 0) return false;

  const CaptureBuffer square(destination.data(), 8 * 8 * 4, 8, 8);
  for (const bool portrait : {false, true}) {
    destination.fill(0);
    const int width = portrait ? 9 : 16;
    const int height = portrait ? 16 : 9;
    const int expected_width = portrait ? 5 : 8;
    const int expected_height = portrait ? 8 : 5;
    const auto fitted = square.Write(source, width, height);
    if (fitted != std::make_pair(expected_width, expected_height)) return false;
    // Compare all channels using the platform's libyuv rounding rules.
    auto reference = decltype(destination){};
    if (libyuv::ARGBScale(source.data(), width * 4, width, height,
                          reference.data(), expected_width * 4, expected_width,
                          expected_height, libyuv::kFilterBilinear) != 0 ||
        reference != destination) return false;
  }
  source.assign(1920 * 1080 * 4, 128);
  std::vector<std::uint8_t> viewport(1280 * 720 * 4);
  const CaptureBuffer narrow(viewport.data(), 768 * 710 * 4, 768, 710);
  const CaptureBuffer wide(viewport.data(), 1280 * 720 * 4, 1280, 720);
  const CaptureBuffer tiny(viewport.data(), 4, 1, 1);
  return narrow.Write(source, 1920, 1080) == std::make_pair(768, 432) &&
         wide.Write(source, 1920, 1080) == std::make_pair(1280, 720) &&
         tiny.Write(source, 1920, 1080) == std::make_pair(1, 1);
}
}  // namespace

int main(int argc, char** argv) {
  if (!CheckProjection()) return 2;
  const char* bind = R"({"protocol":"mao.crossdesk.local/1","session":"smoke-session-0123456789abcd","target":"display-capability","targetScope":"display"})";
  auto handle = mao_computer_use_runtime_create(bind);
  if (!handle) return 1;
  const auto check = [&](const char* request, const char* expected) {
    const char* response = mao_computer_use_runtime_request(handle, request);
    if (!response) return false;
    const bool matches = std::strstr(response, expected) != nullptr;
    mao_computer_use_runtime_free_response(response);
    return matches;
  };
  const auto check_capture = [&](const char* request, const char* expected) {
    std::array<uint8_t, 16> pixels{};
    const char* response = mao_computer_use_runtime_capture_bgrx32(
        handle, request, pixels.data(), static_cast<uint32_t>(pixels.size()));
    if (!response) return false;
    const bool matches = std::strstr(response, expected) != nullptr;
    mao_computer_use_runtime_free_response(response);
    return matches && pixels == std::array<uint8_t, 16>{};
  };
  // Headless CI uses a cold handle. On an interactive Windows runner the
  // inventory case also checks the selection gate after a real bind.
  const bool inventory = argc > 1 && std::strcmp(argv[1], "--inventory") == 0;
  const bool ok =
      check_capture(R"({"op":"revoke"})", "unsupported_operation") &&
      check_capture(R"({"op":"capture","width":2,"height":2,"format":"jpeg"})", "capture_format_invalid") &&
      check_capture(R"({"op":"capture","width":2,"height":2,"structure":true})", "capture_format_invalid") &&
      check_capture(R"({"op":"capture","width":16385,"height":1})", "capture_target_size_invalid") &&
      check_capture(R"({"op":"capture","width":4096,"height":4097})", "capture_target_size_invalid") &&
      check_capture(R"({"op":"capture","width":3,"height":2})", "capture_buffer_invalid") &&
      check_capture(R"({"op":"capture","session":"wrong","target":"display-capability","epoch":1,"width":2,"height":2})",
                    "binding_changed") &&
      check_capture(R"({"op":"capture","session":"smoke-session-0123456789abcd","target":"display-capability","epoch":2,"width":2,"height":2})",
                    "stale_epoch") &&
      (!inventory || check(R"({"op":"bind"})", "\"captureBgrx32\":true")) &&
      (!inventory || check_capture(R"({"op":"capture","session":"smoke-session-0123456789abcd","target":"display-capability","epoch":1,"width":2,"height":2})",
                                   "display_selection_required")) &&
      (!inventory || check(R"({"op":"bind"})", "\"mode\":\"display_inventory\"")) &&
      check(R"({"op":"pause","session":"smoke-session-0123456789abcd","target":"display-capability","epoch":1})",
            "\"epoch\":2") &&
      check(R"({"op":"pause","session":"smoke-session-0123456789abcd","target":"display-capability","epoch":1})",
            "\"error\":\"stale_epoch\"") &&
      (!inventory || check(R"({"op":"capture","session":"smoke-session-0123456789abcd","target":"display-capability","epoch":2})",
                           "\"error\":\"display_selection_required\"")) &&
      check(R"({"op":"revoke","session":"smoke-session-0123456789abcd","target":"display-capability","epoch":2})",
            "\"ok\":true") &&
      check_capture(R"({"op":"capture","session":"smoke-session-0123456789abcd","target":"display-capability","epoch":3,"width":2,"height":2})",
                    "session_revoked");
  mao_computer_use_runtime_destroy(handle);
  return ok ? 0 : 3;
}
