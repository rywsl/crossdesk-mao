// SPDX-License-Identifier: GPL-3.0-only
#include "window.h"
#include "consent.h"
#include <future>
#include <memory>
#include <iostream>
#include <mutex>
#include <thread>
#include <atomic>
#ifndef _WIN32
#include <cstdlib>
#include <minirtc.h>
#endif
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#include "posix_desktop.h"
#endif

using namespace crossdesk::mao;

static bool Read(Json& message) {
  std::string line;
  for (char c; std::cin.get(c);) {
    if (c == '\n') {
      message = Json::parse(line, nullptr, false);
      return true;
    }
    if (line.size() >= 65536) return false;
    line.push_back(c);
  }
  return false;
}

#ifdef _WIN32
static int Run() {
  // Only a pair of parent-owned pipes is supported. No TCP listener,
  // autonomous startup, command execution or shared CrossDesk profile.
  Require(GetFileType(GetStdHandle(STD_INPUT_HANDLE)) == FILE_TYPE_PIPE &&
          GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_PIPE, "private_pipe_required");
  _setmode(_fileno(stdout), _O_BINARY);
  SetProcessDPIAware();
  Json config;
  Require(Read(config) && config.value("op", "") == "bind", "binding_required");
  Session session(config);
#if defined(MAO_TEST_WINDOW)
  auto test = config.at("window");
  wchar_t name[128]{};
  GetClassNameW(reinterpret_cast<HWND>(Number(test, "hwnd")), name, 128);
  Require(std::wstring(name) == L"MaoTestWindow", "test_window_required");
  Window window(test);
#else
  Require(!config.contains("window"), "local_selection_required");
  Window window(ChooseWindow(config.value("agent", false)));
#endif
  window.Size();
  std::mutex lock;
  std::atomic<bool> done{false};
  std::promise<bool> ready;
  auto started = ready.get_future();
  std::thread watchdog([&] {
#ifndef MAO_TEST_WINDOW
    std::unique_ptr<SharingIndicator> indicator;
    try {
      Require(RegisterHotKey(nullptr, 2, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F12), "shortcut_unavailable");
      indicator = std::make_unique<SharingIndicator>();
    } catch (...) { ready.set_value(false); return; }
#endif
    ready.set_value(true);
    while (!done.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      std::lock_guard<std::mutex> guard(lock);
#ifndef MAO_TEST_WINDOW
      MSG message;
      if (PeekMessageW(&message, nullptr, WM_HOTKEY, WM_HOTKEY, PM_REMOVE)) {
        session.Revoke();
        window.Release();
        indicator.reset();
        ExitProcess(0);
      }
#endif
      if (session.Expire(Clock::now()) && !window.Release()) session.Revoke();
      if (!window.Current()) session.Revoke();
    }
  });
  if (!started.get()) {
    watchdog.join();
    throw std::runtime_error("emergency_stop_unavailable");
  }
  std::cout << R"({"ok":true,"protocol":"mao.crossdesk.local/1","epoch":1,"mode":"watch","targetScope":"window","windowTargets":true})" << std::endl;
  try {
    Json msg;
    while (Read(msg)) {
      Json reply;
      bool quit = false;
      {
        std::unique_lock<std::mutex> guard(lock);
        try {
          if (session.Expire(Clock::now()) && !window.Release()) session.Revoke();
          const auto op = msg.at("op").get<std::string>();
          if (op == "revoke") {
            session.Revoke();
            quit = true;
            Require(window.Release(), "release_unconfirmed");
          } else {
            session.Check(msg);
            if (op == "capture") {
              // PrintWindow can stall in an application. The watchdog must
              // still be able to drop the lease and release pressed keys.
              guard.unlock();
              try { reply = window.Capture(config.value("agent", false) && msg.value("structure", false),
                                           msg.value("checkboxes", false)); }
              catch (...) { guard.lock(); throw; }
              guard.lock();
              session.Check(msg);
              reply["frame"] = session.Captured(Clock::now());
            } else if (op == "grant") {
              window.Size();
              session.Grant(msg, Clock::now());
            } else if (op == "pause") {
              session.Fence();
              if (!window.Release()) { session.Revoke(); throw std::runtime_error("release_unconfirmed"); }
            } else if (op == "heartbeat") {
              session.Authorize(msg, Clock::now(), false);
            } else if (op == "enable_checkbox") {
              Require(msg.value("actor", "") == "agent", "control_denied");
              session.Authorize(msg, Clock::now(), true);
              if (!window.EnableCheck(msg.at("box"))) {
                session.Revoke();
                window.Release();
                throw std::runtime_error("effect_unknown");
              }
              reply["status"] = "checked";
            } else if (op == "input") {
              auto action = Decode(msg.at("packet"));
              session.Authorize(msg, Clock::now(), true);
              if (!window.Input(action)) {
                session.Revoke();
                window.Release();
                throw std::runtime_error("effect_unknown");
              }
              reply["status"] = "dispatched";
            } else throw std::runtime_error("unsupported_operation");
          }
          reply["ok"] = true;
        } catch (const std::runtime_error& error) {
          reply = {{"ok",false},{"error",error.what()}};
        } catch (...) { reply = {{"ok",false},{"error","invalid_request"}}; }
        reply["epoch"] = session.epoch();
        reply["writer"] = session.writer();
        quit = quit || session.revoked();
      }
      std::cout << reply.dump() << std::endl;
      if (quit || !std::cout) break;
    }
  } catch (...) { /* Malformed input or peer loss must still release pressed keys. */ }
  done = true;
  watchdog.join();
  return window.Release() ? 0 : 2;
}
#endif

#ifndef _WIN32
static bool PrivatePipe(int descriptor) {
  struct stat info{};
  if (fstat(descriptor, &info) != 0) return false;
  return S_ISFIFO(info.st_mode) || S_ISSOCK(info.st_mode);
}

static const char* HostPlatformName() {
#if defined(__APPLE__)
  return "darwin";
#else
  return "linux";
#endif
}

static int Run() {
  Require(PrivatePipe(STDIN_FILENO) && PrivatePipe(STDOUT_FILENO), "private_pipe_required");
  Json config;
  Require(Read(config) && config.value("op", "") == "bind", "binding_required");
  Require(!config.contains("window"), "window_selection_unsupported");
  Session session(config);
  PosixDesktop desktop(config.value("display", 0));
  std::mutex lock;
  std::atomic<bool> done{false};
  std::thread watchdog([&] {
    while (!done.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      std::lock_guard guard(lock);
      if (session.Expire(Clock::now())) desktop.Release();
    }
  });
  std::cout << Json{{"ok", true}, {"protocol", "mao.crossdesk.local/1"},
                    {"epoch", 1}, {"mode", "watch"},
                    {"platform", HostPlatformName()}, {"targetScope", "display"},
                    {"windowTargets", false}}
                   .dump()
            << std::endl;
  try {
    Json msg;
    while (Read(msg)) {
      Json reply;
      bool quit = false;
      {
        std::unique_lock guard(lock);
        try {
          if (session.Expire(Clock::now())) desktop.Release();
          const auto op = msg.at("op").get<std::string>();
          if (op == "revoke") {
            session.Revoke();
            quit = true;
            Require(desktop.Release(), "release_unconfirmed");
          } else {
            session.Check(msg);
            if (op == "capture") {
              guard.unlock();
              try { reply = desktop.Capture(); }
              catch (...) { guard.lock(); throw; }
              guard.lock();
              session.Check(msg);
              reply["frame"] = session.Captured(Clock::now());
            } else if (op == "grant") {
              session.Grant(msg, Clock::now());
            } else if (op == "pause") {
              session.Fence();
              desktop.Pause();
            } else if (op == "heartbeat") {
              session.Authorize(msg, Clock::now(), false);
            } else if (op == "input") {
              auto action = Decode(msg.at("packet"));
              session.Authorize(msg, Clock::now(), true);
              if (!desktop.Input(action)) {
                session.Revoke();
                desktop.Release();
                throw std::runtime_error("effect_unknown");
              }
              reply["status"] = "dispatched";
            } else if (op == "enable_checkbox") {
              throw std::runtime_error("UNSUPPORTED_OPERATION");
            } else {
              throw std::runtime_error("unsupported_operation");
            }
          }
          reply["ok"] = true;
        } catch (const std::runtime_error& error) {
          reply = {{"ok", false}, {"error", error.what()}};
        } catch (...) {
          reply = {{"ok", false}, {"error", "invalid_request"}};
        }
        reply["epoch"] = session.epoch();
        reply["writer"] = session.writer();
        quit = quit || session.revoked();
      }
      std::cout << reply.dump() << std::endl;
      if (quit || !std::cout) break;
    }
  } catch (...) {
  }
  done = true;
  watchdog.join();
  return desktop.Release() ? 0 : 2;
}
#endif

int main(int argc, char** argv) {
#ifndef _WIN32
  // The MAO host uses stdout as a JSON-lines protocol. Keep CrossDesk and
  // MiniRTC diagnostics on stderr so a parent never parses a log record.
  setenv("CROSSDESK_MAO_PROTOCOL", "1", 1);
  // Disable MiniRTC logging before any capture backend can initialize it.
  // The MAO protocol reserves stdout for JSON lines and has no diagnostic
  // console of its own.
  (void)MiniRtcConfigureLogging(MiniRtcLogOff, nullptr, nullptr);
#endif
#ifdef _WIN32
  // Offline compatibility check. This path cannot bind a session or open a window.
  if (argc == 2 && std::string(argv[1]) == "--self-test") {
#if defined(MAO_TEST_WINDOW)
    return 2;
#else
    try {
      Session probe({{"protocol", "mao.crossdesk.local/1"}, {"session","offline-compatibility-check"}, {"target","none"}});
      const auto action = Decode({{"type", 13u}, {"text", "probe"}});
      Require(action.text == "probe" && !probe.active() && probe.epoch() == 1, "probe_failed");
      probe.Revoke();
      Require(probe.revoked() && !probe.active(), "probe_failed");
      std::cout << R"({"component":"host","protocol":"mao.crossdesk.local/1","probe":1,"input":false})" << std::endl;
      return 0;
    } catch (...) { return 2; }
#endif
  }
  if (argc != 1) return 2;
  try { return Run(); }
  catch (const std::runtime_error& error) { std::cout << Json{{"ok",false},{"error",error.what()}}.dump() << std::endl; return 1; }
  catch (...) { std::cout << R"({"ok":false,"error":"binding_unavailable"})" << std::endl; return 1; }
#else
  if (argc == 2 && std::string(argv[1]) == "--self-test") {
    try {
      Session probe({{"protocol", "mao.crossdesk.local/1"},
                     {"session", "offline-compatibility-check"},
                     {"target", "none"}});
      const auto action = Decode({{"type", 13u}, {"text", "probe"}});
      Require(action.text == "probe" && !probe.active() && probe.epoch() == 1,
              "probe_failed");
      probe.Revoke();
      Require(probe.revoked() && !probe.active(), "probe_failed");
      std::cout << R"({"component":"host","protocol":"mao.crossdesk.local/1","probe":1,"input":false})"
                << std::endl;
      return 0;
    } catch (...) {
      return 2;
    }
  }
  if (argc != 1) return 2;
  try { return Run(); }
  catch (const std::runtime_error& error) {
    std::cout << Json{{"ok", false}, {"error", error.what()}}.dump()
              << std::endl;
    return 1;
  } catch (...) {
    std::cout << R"({"ok":false,"error":"binding_unavailable"})" << std::endl;
    return 1;
  }
#endif
}
