// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <remote_action.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>

namespace crossdesk::mao {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

// Keep idle projections inexpensive and reserve the interactive ceiling for
// an explicit human takeover.
inline constexpr int kDesktopWatchFrameRate = 15;
inline constexpr int kDesktopHumanFrameRate = 60;

inline void Require(bool pass, const char* message) {
  if (!pass) throw std::runtime_error(message);
}

inline std::uint64_t Number(const Json& object, const char* key) {
  const auto& value = object.at(key);
  Require(value.is_number_unsigned(), "invalid_number");
  auto number = value.get<std::uint64_t>();
  Require(number <= 9007199254740991ULL, "number_out_of_range");
  return number;
}

// The host only accepts the input subset of the fork's wire protocol.
// Display selection, service commands and system controls are not inputs.
inline RemoteAction Decode(const Json& packet) {
  const auto type = Number(packet, "type");
  Require(type == ControlType::mouse || type == ControlType::text_input ||
          type == ControlType::keyboard, "unsupported_input");
  RemoteAction action{};
  Require(action.from_json(packet.dump()), "invalid_wire_packet");
  if (type == ControlType::mouse) {
    Require(!action.m.relative && action.mouse_display == -1 &&
            action.m.x >= 0 && action.m.x <= 1 && action.m.y >= 0 && action.m.y <= 1 &&
            (action.m.flag <= MouseFlag::middle_up || action.m.flag == MouseFlag::wheel_vertical ||
             action.m.flag == MouseFlag::wheel_horizontal), "invalid_pointer");
  } else if (type == ControlType::keyboard) {
    const auto& key = packet.at("keyboard");
    Require(Number(key, "key_value") > 0 && Number(key, "key_value") <= 254 &&
            Number(key, "flag") <= 1, "invalid_key");
  } else {
    Require(action.text.size() <= 4096, "text_limit");
  }
  return action;
}

// A new process begins in watch mode. The trusted parent injects a new
// session identifier over its private pipe for every launch.
class Session {
 public:
  explicit Session(const Json& config) {
    Require(config.at("protocol") == "mao.crossdesk.local/1", "incompatible");
    session_ = config.at("session").get<std::string>();
    target_ = config.at("target").get<std::string>();
    Require(session_.size() >= 24 && session_.size() <= 128 &&
            !target_.empty() && target_.size() <= 128, "invalid_binding");
    allow_agent_ = config.value("agent", false);
    allow_human_ = config.value("human", false);
  }

  std::uint64_t epoch() const { return epoch_; }
  bool revoked() const { return revoked_; }
  bool active() const { return !writer_.empty(); }
  const std::string& writer() const { return writer_; }

  void Fence() {
    writer_.clear();
    ++epoch_;
    sequence_ = 0;
    frame_ = 0;
  }
  void Revoke() { Fence(); revoked_ = true; }

  bool Expire(Clock::time_point now) {
    if (!active() || now < until_) return false;
    Fence();
    return true;
  }

  void Check(const Json& request) const {
    Require(!revoked_ && request.at("session") == session_ &&
            request.at("target") == target_, "binding_changed");
    Require(Number(request, "epoch") == epoch_, "stale_epoch");
  }

  void Grant(const Json& request, Clock::time_point now) {
    Check(request);
    const auto actor = request.at("actor").get<std::string>();
    Require(!active() && ((actor == "agent" && allow_agent_) ||
                          (actor == "human" && allow_human_)), "control_denied");
    Require(frame_ && Number(request, "frame") == frame_ && now < frame_until_, "new_frame_required");
    Fence();
    writer_ = actor;
    until_ = now + std::chrono::seconds(5);
  }

  std::uint64_t Captured(Clock::time_point now) {
    frame_until_ = now + std::chrono::seconds(3);
    return ++frame_;
  }

  void Authorize(const Json& request, Clock::time_point now, bool input) {
    Check(request);
    Require(active() && now < until_ && request.at("actor") == writer_, "control_expired");
    const auto sequence = Number(request, "seq");
    Require(sequence == sequence_ + 1, "out_of_order");
    if (input) Require(frame_ && Number(request, "frame") == frame_ && now < frame_until_, "stale_frame");
    sequence_ = sequence;
    if (!input) until_ = now + std::chrono::seconds(5);
  }

 private:
  std::string session_, target_, writer_;
  std::uint64_t epoch_ = 1, sequence_ = 0, frame_ = 0;
  bool revoked_ = false, allow_agent_ = false, allow_human_ = false;
  Clock::time_point until_{}, frame_until_{};
};
}  // namespace crossdesk::mao
