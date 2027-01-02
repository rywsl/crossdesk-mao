// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#ifdef _WIN32
#include "window.h"

namespace crossdesk::mao {

// A private, single-window binding for a trusted local parent. Never turn
// this handle into a display, a writer or an application broker.
class WindowCapture {
 public:
  explicit WindowCapture(const Json& config)
      : window_(Validate(config)), structure_(config.value("structure", false)) {
    DpiScope dpi;
    window_.Size();
  }

  Json Request(Session& session, const Json& msg) {
    Require(!session.revoked(), "session_revoked");
    auto op = msg.at("op").get<std::string>();
    if (op == "bind") {
      Require(!bound_, "binding_changed");
      bound_ = true;
      return {{"protocol", "mao.crossdesk.local/1"}, {"mode", "watch"},
              {"targetScope", "window"}, {"windowTargets", true}, {"readonly", true}};
    }
    Require(bound_, "binding_required");
    session.Check(msg);
    Require(!msg.contains("window") && !msg.contains("selection") &&
            !msg.contains("displayKey") && !msg.contains("targetScope"), "binding_changed");
    if (op == "revoke") {
      session.Revoke();
      return {{"released", true}};
    }
    if (op == "pause") {
      session.Fence();
      return Json::object();
    }
    Require(op == "capture", "window_read_only");
    Require(!msg.value("checkboxes", false) && (!msg.value("structure", false) || structure_),
            "structure_unavailable");
    if (!window_.Current()) {
      session.Revoke();
      throw std::runtime_error("window_changed");
    }
    DpiScope dpi;
    auto reply = window_.Capture(msg.value("structure", false));
    reply["frame"] = session.Captured(Clock::now());
    return reply;
  }

 private:
  // Keep the embedded library's pixels and controls in physical coordinates
  // without changing the caller's process or subsequent thread DPI policy.
  struct DpiScope {
    DPI_AWARENESS_CONTEXT previous =
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    DpiScope() { Require(previous != nullptr, "window_dpi_unavailable"); }
    ~DpiScope() { SetThreadDpiAwarenessContext(previous); }
  };

  static const Json& Validate(const Json& config) {
    Require(config.value("op", "") == "bind" &&
            config.value("targetScope", "") == "window" && config.value("readonly", false) &&
            !config.value("human", false) && !config.value("agent", false) &&
            !config.contains("applications") && !config.contains("selection") &&
            !config.contains("displayKey") && !config.contains("display"), "window_read_only");
    const auto& identity = config.at("window");
    const auto pid = Number(identity, "pid");
    const auto h = Number(identity, "hwnd");
    auto hwnd = reinterpret_cast<HWND>(h);
    DWORD local = 0, remote = 0;
    Require(h && h <= UINTPTR_MAX && hwnd != GetDesktopWindow() && hwnd != GetShellWindow() &&
            GetAncestor(hwnd, GA_ROOT) == hwnd && pid && pid <= MAXDWORD &&
            pid != GetCurrentProcessId() && ProcessIdToSessionId(GetCurrentProcessId(), &local) &&
            ProcessIdToSessionId(static_cast<DWORD>(pid), &remote) && local == remote, "invalid_window");
    return identity;
  }
  Window window_;
  bool structure_;
  bool bound_ = false;
};
}  // namespace crossdesk::mao
#endif
