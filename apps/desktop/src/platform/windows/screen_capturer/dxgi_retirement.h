// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <chrono>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>

namespace crossdesk {

// Lifecycle operations are serialized by the capture owner. A stopped DXGI
// backend can be collected during a short pause, or later before the next
// duplication. Final destruction must also wait for the worker itself to exit.
template <class Backend>
class DxgiRetirement {
 public:
  using Owner = std::unique_ptr<Backend>;

  ~DxgiRetirement() { Drain(); }

  template <class Cleanup>
  void Start(Cleanup cleanup) {
    // PrepareBackend checks TryCollect before admitting another DXGI worker.
    if (worker_.joinable()) throw std::logic_error("DXGI retirement already active");
    std::packaged_task<Owner()> task(std::move(cleanup));
    auto result = task.get_future();
    worker_ = std::thread([task = std::move(task)]() mutable {
      task.make_ready_at_thread_exit();
    });
    result_ = std::move(result);
  }

  bool TryCollect(std::chrono::milliseconds timeout, Owner* stopped = nullptr) {
    if (!worker_.joinable()) return true;
    if (result_.wait_for(timeout) != std::future_status::ready) return false;
    worker_.join();
    auto result = result_.get();
    if (stopped) *stopped = std::move(result);
    return true;
  }

  void Drain() {
    if (worker_.joinable()) worker_.join();
    result_ = {};
  }

 private:
  std::thread worker_;
  std::future<Owner> result_;
};

}  // namespace crossdesk
