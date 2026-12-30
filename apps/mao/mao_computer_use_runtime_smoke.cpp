#include "mao_computer_use_runtime.h"
#include "capture_buffer.h"
#ifdef _WIN32
#include "virtual_keyboard.h"
#endif

#include <algorithm>
#include <array>
#include <cstring>

namespace {
#ifdef _WIN32
bool CheckVirtualKeyboard() {
  using crossdesk::mao::VirtualKeyboard;
  using Result = VirtualKeyboard::Result;
  VirtualKeyboard keyboard;
  HWND current = nullptr;
  HWND first = reinterpret_cast<HWND>(1);
  HWND second = reinterpret_cast<HWND>(2);
  auto resolve = [&] { return current; };
  struct Message { HWND target; UINT type; WPARAM code; LPARAM flags; };
  std::vector<Message> sent;
  auto post = [&](HWND target, UINT type, WPARAM code, LPARAM flags) {
    sent.push_back({target, type, code, flags});
    return true;
  };
  auto arrow = [&](bool down) {
    return keyboard.Key(VK_RIGHT, down, down ? 0x4d : 0, down, resolve, post);
  };
  // No click, no destination, even for a well-formed key or paste.
  if (arrow(true) != Result::unavailable ||
      keyboard.Text("abc", resolve, post) != Result::unavailable || !sent.empty()) return false;
  current = first;
  if (arrow(false) != Result::unavailable ||
      keyboard.Key(VK_LWIN, true, 0, false, resolve, post) != Result::unavailable ||
      keyboard.Text("\xff", resolve, post) != Result::unavailable || !sent.empty()) return false;
  if (arrow(true) != Result::sent || arrow(true) != Result::sent ||
      arrow(false) != Result::sent || sent.size() != 3 ||
      sent[0].target != first || sent[0].type != WM_KEYDOWN ||
      sent[0].code != VK_RIGHT || sent[0].flags != 0x014d0001 ||
      sent[1].flags != 0x414d0001 || sent[2].type != WM_KEYUP ||
      static_cast<DWORD>(sent[2].flags) != 0xc14d0001u) return false;
  sent.clear();
  if (keyboard.Text("\xe4\xb8\xad\xf0\x9f\x98\x80", resolve, post) != Result::sent ||
      sent.size() != 3 || sent[0].type != WM_CHAR || sent[0].code != 0x4e2d ||
      sent[1].code != 0xd83d || sent[2].code != 0xde00) return false;
  auto denied = [](HWND, UINT, WPARAM, LPARAM) { return false; };
  if (keyboard.Key(VK_RETURN, true, 0, false, resolve, denied) != Result::unavailable ||
      !keyboard.Release(resolve, post) || sent.size() != 3) return false;
  // A target changing midway through text is an uncertain effect. Never
  // deliver the suffix or any held key to the replacement.
  auto interrupted = [&](HWND target, UINT type, WPARAM code, LPARAM flags) {
    current = second;
    return post(target, type, code, flags);
  };
  if (keyboard.Text("abc", resolve, interrupted) != Result::partial ||
      sent.size() != 4 || sent.back().target != first) return false;
  if (arrow(true) != Result::sent) return false;
  current = first;
  if (arrow(false) != Result::unavailable || sent.size() != 5) return false;
  if (keyboard.Key(VK_CONTROL, true, 0, false, resolve, post) != Result::sent ||
      !keyboard.Release(resolve, post) || !keyboard.Release(resolve, post) ||
      sent.size() != 7 || sent.back().type != WM_KEYUP ||
      sent.back().target != first || sent.back().code != VK_CONTROL) return false;
  // A menu often disappears before the browser emits its paired keyup.
  // Exercise both a return to the editor and a transition to a submenu.
  using Destination = VirtualKeyboard::Destination;
  Destination destination{second, true};
  auto selected = [&] { return destination; };
  auto menu_key = [&](UINT key, bool down) {
    return keyboard.Key(key, down, 0, false, selected, post);
  };
  sent.clear();
  if (menu_key(VK_ESCAPE, true) != Result::sent) return false;
  destination = {first, false};
  if (menu_key(VK_ESCAPE, false) != Result::sent || sent.size() != 1 ||
      sent[0].target != second || sent[0].type != WM_KEYDOWN ||
      menu_key(VK_ESCAPE, false) != Result::unavailable) return false;

  destination = {second, true};
  if (menu_key(VK_RIGHT, true) != Result::sent) return false;
  destination = {first, true};
  if (menu_key(VK_DOWN, true) != Result::sent ||
      menu_key(VK_RIGHT, true) != Result::unavailable ||
      menu_key(VK_RIGHT, false) != Result::sent ||
      menu_key(VK_DOWN, false) != Result::sent || sent.size() != 4 ||
      sent[2].target != first || sent[3].target != first ||
      sent[3].type != WM_KEYUP || sent[3].code != VK_DOWN) return false;

  if (keyboard.Text("a", selected, post) != Result::sent ||
      sent.back().target != first || sent.back().type != WM_CHAR ||
      menu_key(VK_RETURN, true) != Result::sent) return false;
  destination = {};
  if (menu_key(VK_RETURN, false) != Result::sent || sent.size() != 6) return false;

  destination = {first, true};
  if (menu_key(VK_CONTROL, true) != Result::sent) return false;
  destination = {first, false};  // Even a recycled HWND is a different route.
  if (!keyboard.Release(selected, post) || sent.size() != 7 ||
      menu_key(VK_CONTROL, false) != Result::unavailable) return false;
  return true;
}
#endif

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
#ifdef _WIN32
  if (!CheckVirtualKeyboard()) return 4;
#endif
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
#ifdef _WIN32
      (!inventory || check(R"({"op":"bind"})", "\"displayEvents\":true")) &&
#endif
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
