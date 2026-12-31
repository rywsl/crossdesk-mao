/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DESKTOP_AUTOMATION_H_
#define _DESKTOP_AUTOMATION_H_

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace crossdesk {
enum class TextFocusState;
bool SupportsTextFocus();
// Runs on the focus worker. Never load the element's text or clipboard.
TextFocusState QueryTextFocus(int x, int y);
// Input coordinate units per logical pixel, before capture scaling.
float TextFocusDisplayScale(int x, int y);

struct DesktopSnapshot;
struct DesktopItem {
  nlohmann::json data;
  std::function<nlohmann::json(const std::string&, const std::string&)> perform;
  std::function<DesktopSnapshot(int, int)> inspect;
};
struct DesktopSnapshot {
  std::vector<DesktopItem> items;
  bool truncated = false;
};
// A display target is resolved from the capture/input canonical display list.
// The platform backend must bind by this identity and geometry rather than
// re-enumerating monitors and assuming that an ordinal is still stable.
struct DesktopDisplayTarget {
  int index = -1;
  std::string name;
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;
};
using DesktopDisplayResolver =
    std::function<std::optional<DesktopDisplayTarget>(int)>;
// Platform functions execute on the desktop UI thread. References remain owned
// by a bounded, connection-scoped snapshot until expiry or a mutating action.
nlohmann::json DesktopCapabilities();
DesktopSnapshot DesktopWindows();
DesktopSnapshot DesktopTree(int pid, int limit, int depth);
nlohmann::json DesktopLaunch(const std::string& application,
                            const DesktopDisplayTarget* target = nullptr);
nlohmann::json DesktopOpenUrl(const std::string& url,
                              const DesktopDisplayTarget* target = nullptr);
std::string DesktopText(std::string text, size_t limit = 256);
class DesktopAutomation {
 public:
  void SetDisplayResolver(DesktopDisplayResolver resolver) {
    display_resolver_ = std::move(resolver);
  }
  nlohmann::json Execute(const std::string& owner, const nlohmann::json& request);
 private:
  struct Snapshot {
    std::string id, owner;
    std::chrono::steady_clock::time_point expires;
    DesktopSnapshot content;
  };
  std::deque<Snapshot> snapshots_;
  DesktopDisplayResolver display_resolver_;
  uint64_t sequence_ = 0;
};
} // namespace crossdesk

#endif
