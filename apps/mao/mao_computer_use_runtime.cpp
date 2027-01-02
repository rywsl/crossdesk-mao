// SPDX-License-Identifier: GPL-3.0-only
#include "mao_computer_use_runtime.h"
#include "session.h"
#include "capture_buffer.h"
#if defined(_WIN32)
#include "display_desktop.h"
#include "window_capture.h"
#include "../desktop/src/platform/windows/virtual_display/vdd_owner.h"
#else
#include "posix_desktop.h"
#endif

#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(MAO_COMPUTER_USE_RUNTIME_HAS_MCU)
extern "C" {
uint32_t mcu_combo_abi_version(void);
uint32_t mcu_combo_v621_resource_count(void);
size_t mcu_combo_v621_manifest(uint8_t*, size_t);
size_t mcu_combo_v621_resource_info(uint32_t, uint8_t*, size_t);
size_t mcu_combo_v621_resource_bytes(uint32_t, size_t, uint8_t*, size_t);
size_t mcu_combo_provider_manifest(uint8_t*, size_t);
}
#endif

namespace {
using crossdesk::mao::Json;
using crossdesk::mao::Session;
using crossdesk::mao::Clock;
using crossdesk::mao::CaptureBuffer;
using crossdesk::mao::Decode;
using crossdesk::mao::Require;
using crossdesk::mao::kDesktopHumanFrameRate;
using crossdesk::mao::kDesktopWatchFrameRate;

constexpr std::size_t kMaxJsonBytes = 2 * 1024 * 1024;

Json RuntimeInfo() {
#if defined(MAO_COMPUTER_USE_RUNTIME_HAS_MCU)
  const auto manifestSize = mcu_combo_v621_manifest(nullptr, 0);
  std::vector<uint8_t> manifest(manifestSize);
  if (manifestSize) mcu_combo_v621_manifest(manifest.data(), manifest.size());
  const auto providerSize = mcu_combo_provider_manifest(nullptr, 0);
  std::vector<uint8_t> providers(providerSize);
  if (providerSize) mcu_combo_provider_manifest(providers.data(), providers.size());
  return Json{{"name", "mao-computer-use-runtime"},
              {"abi", "mao-computer-use-runtime/1"},
              {"mcuLinked", true},
              {"mcuAbi", mcu_combo_abi_version()},
              {"resourceCount", mcu_combo_v621_resource_count()},
              {"resourceManifest", std::string(manifest.begin(), manifest.end())},
              {"providerManifest", std::string(providers.begin(), providers.end())}};
#else
  return Json{{"name", "mao-computer-use-runtime"},
              {"abi", "mao-computer-use-runtime/1"},
              {"mcuLinked", false},
              {"mcuAbi", 0},
              {"resourceCount", 0}};
#endif
}

std::string ErrorJson(const char* error) {
  return Json{{"ok", false}, {"error", error ? error : "invalid_request"}}.dump();
}

#if defined(_WIN32)
Json Inventory(const crossdesk::mao::WindowsDesktop& desktop) {
  Json displays = Json::array();
  for (const auto& display : desktop.displays()) {
    displays.push_back({{"key", display.key}, {"label", display.label},
                        {"kind", display.kind}, {"primary", display.primary},
                        {"left", display.left}, {"top", display.top},
                        {"width", display.width}, {"height", display.height}});
  }
  return displays;
}
#endif

struct Core {
  explicit Core(Json bind) : bind_(std::move(bind)), session_(bind_) {
#if defined(_WIN32)
    if (bind_.value("targetScope", "display") == "window") {
      window_ = std::make_unique<crossdesk::mao::WindowCapture>(bind_);
      return;
    }
#endif
    Require(bind_.value("targetScope", "display") == "display", "display_scope_required");
    Require(!bind_.contains("window") && !bind_.contains("selection"),
            "display_selection_unsupported");
  }

  Json Request(const Json& request, const CaptureBuffer* output = nullptr) {
    std::lock_guard<std::mutex> guard(lock_);
    if (session_.revoked()) return ErrorObject("session_revoked");
#if defined(_WIN32)
    if (window_) {
      Require(!output, "capture_format_invalid");
      if (request.value("op", "") == "bind") Require(request == bind_, "binding_changed");
      return Base(window_->Request(session_, request));
    }
#endif
    if (session_.Expire(Clock::now())) Release();
    const auto op = request.value("op", "");
    // Mirror the pipe adapter handshake for FFI callers. Native handles stay
    // private to this instance and desktop initialization remains lazy until
    // this request is made.
    if (op == "bind") {
      EnsureDesktop();
#if defined(_WIN32)
      desktop_->RefreshDisplays();
      return Base({{"protocol", "mao.crossdesk.local/1"}, {"mode", "display_inventory"},
                   {"targetScope", "display"}, {"windowTargets", false},
                   {"displayEvents", true}, {"captureBgrx32", true},
                   {"displayRevision", desktop_->revision()},
                   {"displays", Inventory(*desktop_)}});
#else
      return Base({{"protocol", "mao.crossdesk.local/1"}, {"mode", "watch"},
                   {"captureBgrx32", true},
                   {"targetScope", "display"}, {"windowTargets", false},
                   {"displayRevision", "display-rev-0"}});
#endif
    }
    if (op == "runtime_info") return Base(RuntimeInfo());
    if (op == "revoke") {
      session_.Revoke();
      Release();
      return Base({{"released", true}});
    }
    session_.Check(request);
    if (op == "pause") {
      // A read-only VDD preview restores the empty selection but keeps its
      // duplication warm. Release it before the selected surface takes over.
      // Pausing a cold handle must not initialize a capture backend.
      session_.Fence();
      if (desktop_) {
        desktop_->SetHumanControl(false);
        desktop_->SetCaptureFrameRate(kDesktopWatchFrameRate);
        desktop_->Pause();
      }
      return Base(Json::object());
    }
    if (op == "list_displays" || op == "displays") {
      EnsureDesktop();
#if defined(_WIN32)
      desktop_->RefreshDisplays();
      return Base({{"mode", desktop_->HasSelection() ? "watch" : "display_inventory"},
                   {"targetScope", "display"}, {"windowTargets", false},
                   {"displayRevision", desktop_->revision()},
                   {"displays", Inventory(*desktop_)}});
#else
      return Base({{"mode", "watch"}, {"targetScope", "display"},
                   {"windowTargets", false}, {"displayRevision", "display-rev-0"},
                   {"displays", Json::array({{{"key", "display-0"}, {"label", "Display 1"},
                                                {"kind", "physical"}, {"primary", true}}})}});
#endif
    }
#if defined(_WIN32)
    if (op == "create_virtual_display") {
      EnsureDesktop();
      const int width = request.value("width", 1920);
      const int height = request.value("height", 1080);
      std::string error;
      const bool created = desktop_->CreateVirtualDisplay(width, height, &error);
      if (!created) throw std::runtime_error(error.empty() ? "virtual_display_acquire_failed" : error);
      return Base({{"mode", "display_inventory"}, {"targetScope", "display"},
                   {"windowTargets", false}, {"displayRevision", desktop_->revision()},
                   {"displays", Inventory(*desktop_)}});
    }
    if (op == "destroy_virtual_display") {
      EnsureDesktop();
      Require(request.contains("displayKey") && request.at("displayKey").is_string(),
              "display_key_required");
      if (request.contains("displayRevision"))
        Require(request.at("displayRevision") == desktop_->revision(), "display_revision_stale");
      std::string error;
      const bool destroyed = desktop_->DestroyVirtualDisplay(request.at("displayKey").get<std::string>(), &error);
      if (!destroyed) throw std::runtime_error(error.empty() ? "virtual_display_release_failed" : error);
      return Base({{"mode", "display_inventory"}, {"targetScope", "display"},
                   {"windowTargets", false}, {"displayRevision", desktop_->revision()},
                   {"displays", Inventory(*desktop_)}});
    }
    if (op == "preview_display") {
      EnsureDesktop();
      Require(request.contains("displayKey") && request.at("displayKey").is_string(),
              "display_key_required");
      if (request.contains("displayRevision"))
        Require(request.at("displayRevision") == desktop_->revision(), "display_revision_stale");
      Require(!session_.active(), "preview_control_busy");
      auto reply = desktop_->Preview(request.at("displayKey").get<std::string>());
      reply["mode"] = "display_preview";
      reply["targetScope"] = "display";
      reply["windowTargets"] = false;
      reply["displayKey"] = request.at("displayKey");
      reply["displayRevision"] = desktop_->revision();
      reply["readonly"] = true;
      return Base(reply);
    }
    if (op == "select_display" || op == "attach_display" || op == "select") {
      EnsureDesktop();
      Require(request.contains("displayKey") && request.at("displayKey").is_string(),
              "display_key_required");
      if (request.contains("displayRevision"))
        Require(request.at("displayRevision") == desktop_->revision(), "display_revision_stale");
      desktop_->Select(request.at("displayKey").get<std::string>());
      return Base({{"mode", "watch"}, {"targetScope", "display"}, {"windowTargets", false},
                   {"displayKey", request.at("displayKey")},
                   {"displayRevision", desktop_->revision()}});
    }
#endif
    EnsureDesktop();
#if defined(_WIN32)
    Require(desktop_->HasSelection(), "display_selection_required");
#else
    // POSIX binds to the display index supplied at creation time.
#endif
    if (op == "capture") {
      const int target_width = request.value("width", 0);
      const int target_height = request.value("height", 0);
      Require(target_width >= 0 && target_height >= 0, "capture_target_size_invalid");
#if defined(_WIN32)
      auto reply = desktop_->Capture(target_width, target_height, output);
#else
      auto reply = desktop_->Capture(output);
#endif
      reply["frame"] = session_.Captured(Clock::now());
      return Base(reply);
    }
    if (op == "grant") {
      session_.Grant(request, Clock::now());
      desktop_->SetHumanControl(session_.writer() == "human");
      desktop_->SetCaptureFrameRate(session_.writer() == "human"
                                        ? kDesktopHumanFrameRate
                                        : kDesktopWatchFrameRate);
      return Base(Json::object());
    }
    if (op == "heartbeat") {
      session_.Authorize(request, Clock::now(), false);
      return Base(Json::object());
    }
    if (op == "input") {
      auto action = Decode(request.at("packet"));
      session_.Authorize(request, Clock::now(), true);
      if (!Input(action)) {
        session_.Revoke();
        Release();
        throw std::runtime_error("effect_unknown");
      }
      return Base({{"status", "dispatched"}});
    }
    throw std::runtime_error("unsupported_operation");
  }

 private:
  Json ErrorObject(const char* error) const {
    return Base({{"ok", false}, {"error", error}});
  }

  Json Base(Json reply) const {
    reply["epoch"] = session_.epoch();
    reply["writer"] = session_.writer();
    if (!reply.contains("ok")) reply["ok"] = true;
    return reply;
  }

  void EnsureDesktop() {
    if (desktop_) return;
#if defined(_WIN32)
    desktop_ = std::make_unique<crossdesk::mao::WindowsDesktop>(bind_.at("session").get<std::string>());
#else
    desktop_ = std::make_unique<crossdesk::mao::PosixDesktop>(bind_.value("display", 0));
#endif
  }

  void Release() {
    if (desktop_) {
      desktop_->SetHumanControl(false);
      desktop_->SetCaptureFrameRate(kDesktopWatchFrameRate);
      desktop_->Release();
    }
  }

  bool Input(const crossdesk::RemoteAction& action) {
#if defined(_WIN32)
    return desktop_->Input(action);
#else
    return desktop_->Input(action);
#endif
  }

  Json bind_;
  Session session_;
#if defined(_WIN32)
  std::unique_ptr<crossdesk::mao::WindowsDesktop> desktop_;
  std::unique_ptr<crossdesk::mao::WindowCapture> window_;
#else
  std::unique_ptr<crossdesk::mao::PosixDesktop> desktop_;
#endif
  std::mutex lock_;
};

const char* Allocate(std::string value) {
  auto* result = new (std::nothrow) char[value.size() + 1];
  if (!result) return nullptr;
  std::memcpy(result, value.data(), value.size());
  result[value.size()] = '\0';
  return result;
}
}  // namespace

extern "C" {

#if !defined(MAO_COMPUTER_USE_RUNTIME_HAS_MCU)
MAO_COMPUTER_USE_RUNTIME_API uint32_t mcu_combo_abi_version(void) { return 0; }
MAO_COMPUTER_USE_RUNTIME_API uint32_t mcu_combo_v621_resource_count(void) { return 0; }
MAO_COMPUTER_USE_RUNTIME_API size_t mcu_combo_v621_manifest(uint8_t*, size_t) { return 0; }
MAO_COMPUTER_USE_RUNTIME_API size_t mcu_combo_v621_resource_info(uint32_t, uint8_t*, size_t) { return 0; }
MAO_COMPUTER_USE_RUNTIME_API size_t mcu_combo_v621_resource_bytes(uint32_t, size_t, uint8_t*, size_t) { return 0; }
MAO_COMPUTER_USE_RUNTIME_API size_t mcu_combo_provider_manifest(uint8_t*, size_t) { return 0; }
#endif

MAO_COMPUTER_USE_RUNTIME_API mao_computer_use_runtime_handle mao_computer_use_runtime_create(const char* bind_json) {
  if (!bind_json || std::strlen(bind_json) > kMaxJsonBytes) return nullptr;
  try {
    auto bind = Json::parse(bind_json);
    return new Core(std::move(bind));
  } catch (...) {
    return nullptr;
  }
}

MAO_COMPUTER_USE_RUNTIME_API const char* mao_computer_use_runtime_request(mao_computer_use_runtime_handle handle,
                                                     const char* request_json) {
  if (!handle || !request_json || std::strlen(request_json) > kMaxJsonBytes)
    return Allocate(ErrorJson("invalid_request"));
  try {
    auto request = Json::parse(request_json);
    return Allocate(static_cast<Core*>(handle)->Request(request).dump());
  } catch (const std::runtime_error& error) {
    return Allocate(ErrorJson(error.what()));
  } catch (...) {
    return Allocate(ErrorJson("invalid_request"));
  }
}

MAO_COMPUTER_USE_RUNTIME_API const char* mao_computer_use_runtime_capture_bgrx32(
    mao_computer_use_runtime_handle handle, const char* request_json,
    uint8_t* pixels, uint32_t capacity) {
  if (!handle || !request_json || std::strlen(request_json) > kMaxJsonBytes)
    return Allocate(ErrorJson("invalid_request"));
  try {
    const auto request = Json::parse(request_json);
    Require(request.value("op", "") == "capture", "unsupported_operation");
    Require(request.value("format", "bgrx32") == "bgrx32" &&
                !request.value("structure", false) && !request.value("checkboxes", false),
            "capture_format_invalid");
    const CaptureBuffer output(pixels, capacity, crossdesk::mao::Number(request, "width"),
                               crossdesk::mao::Number(request, "height"));
    return Allocate(static_cast<Core*>(handle)->Request(request, &output).dump());
  } catch (const std::runtime_error& error) {
    return Allocate(ErrorJson(error.what()));
  } catch (...) {
    return Allocate(ErrorJson("invalid_request"));
  }
}

MAO_COMPUTER_USE_RUNTIME_API void mao_computer_use_runtime_free_response(const char* response) {
  delete[] response;
}

MAO_COMPUTER_USE_RUNTIME_API void mao_computer_use_runtime_destroy(mao_computer_use_runtime_handle handle) {
  delete static_cast<Core*>(handle);
}

#if defined(_WIN32)
// rundll32.exe invokes this entrypoint in an elevated process. The command
// line is deliberately narrow so the elevated broker can only serve the
// unelevated MAO process that requested the lease.
MAO_COMPUTER_USE_RUNTIME_API void CALLBACK MaoComputerUseRuntimeVddOwner(HWND, HINSTANCE, LPSTR command,
                                                  int) {
  DWORD owner = 0;
  bool privacy = false;
  if (!crossdesk::ParseVddOwnerCommand(command, &owner, &privacy)) return;
  crossdesk::RunVddBroker(nullptr, privacy, owner);
}
#endif

}  // extern "C"
