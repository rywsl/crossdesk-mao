// SPDX-License-Identifier: GPL-3.0-only
#include "../src/platform/windows/screen_capturer/dxgi_retirement.h"

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>

namespace {
using namespace std::chrono_literals;

struct Backend {
  explicit Backend(std::atomic<int>& destroyed) : destroyed(destroyed) {}
  ~Backend() { ++destroyed; }
  std::atomic<int>& destroyed;
};

using Retirement = crossdesk::DxgiRetirement<Backend>;

bool CheckPromptStopAndReuse() {
  std::atomic<int> destroyed{0};
  Retirement retirement;
  Retirement::Owner stopped;
  retirement.Start([&] { return std::make_unique<Backend>(destroyed); });
  if (!retirement.TryCollect(5s, &stopped) || !stopped || destroyed != 0) return false;
  stopped.reset();
  retirement.Start([&] { return std::make_unique<Backend>(destroyed); });
  // A new DXGI admission discards the old stopped backend.
  return retirement.TryCollect(5s) && destroyed == 2 && retirement.TryCollect(0ms);
}

bool CheckBlockedStop(bool keep_stopped) {
  std::atomic<int> destroyed{0};
  std::atomic<bool> exited{false};
  std::promise<void> entered, release, finalizing;
  auto allow_exit = release.get_future();
  auto started = entered.get_future();
  auto draining = finalizing.get_future();
  auto retirement = std::make_unique<Retirement>();
  retirement->Start([&, old = std::make_unique<Backend>(destroyed)]() mutable {
    struct ExitMarker {
      std::atomic<bool>& exited;
      ~ExitMarker() { exited = true; }
    };
    thread_local ExitMarker marker{exited};
    entered.set_value();
    allow_exit.wait();
    if (!keep_stopped) old.reset();
    return std::move(old);
  });
  // No driver or display is involved. A blocked stop must leave the fallback
  // available, without allowing another duplication to replace the worker.
  bool ok = started.wait_for(5s) == std::future_status::ready &&
            !retirement->TryCollect(10ms) && !retirement->TryCollect(0ms);
  try {
    retirement->Start([] { return Retirement::Owner{}; });
    ok = false;
  } catch (const std::logic_error&) {
    // Replacing a blocked worker must fail without losing the original one.
  }
  auto shutdown = std::async(std::launch::async, [&] {
    finalizing.set_value();
    if (keep_stopped) retirement->Drain();
    retirement.reset();
    return destroyed == 1 && exited;
  });
  ok = ok && draining.wait_for(5s) == std::future_status::ready &&
       shutdown.wait_for(20ms) == std::future_status::timeout && destroyed == 0;
  release.set_value();
  return shutdown.get() && ok;
}

}  // namespace

int main() {
  if (!CheckPromptStopAndReuse() || !CheckBlockedStop(true) || !CheckBlockedStop(false)) {
    std::cerr << "DXGI retirement lifetime check failed\n";
    return 1;
  }
  return 0;
}
