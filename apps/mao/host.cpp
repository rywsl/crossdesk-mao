// SPDX-License-Identifier: GPL-3.0-only
#include "application_provider.h"
#if defined(_WIN32) && defined(MAO_TEST_WINDOW)
#include "window.h"
#include "consent.h"
#endif
#if defined(_WIN32) && !defined(MAO_TEST_WINDOW)
#include "display_desktop.h"
#include "window_capture.h"
#endif
#include <functional>
#include <memory>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <atomic>
#ifndef _WIN32
#include <cstdlib>
#endif
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#include "posix_desktop.h"
#endif

using namespace crossdesk::mao;

static bool Read(Json& message);

namespace crossdesk::mao {

static MaoApplicationProvider& InstalledApplicationProvider() {
  static MaoApplicationProvider provider;
  return provider;
}

void InstallMaoApplicationProvider(MaoApplicationProvider provider) {
  InstalledApplicationProvider() = std::move(provider);
}

}  // namespace crossdesk::mao

namespace {

constexpr std::size_t kMaxApplicationCount = 64;
constexpr std::size_t kMaxApplicationToolCount = 128;
constexpr std::size_t kMaxApplicationCatalogBytes = 1024 * 1024;
constexpr std::size_t kMaxApplicationInputBytes = 256 * 1024;

bool SafeApplicationId(const std::string& value) {
  if (value.empty() || value.size() > 101) return false;
  for (std::size_t index = 0; index < value.size(); ++index) {
    const unsigned char c = static_cast<unsigned char>(value[index]);
    const bool alpha_numeric = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                               (c >= '0' && c <= '9');
    if ((index == 0 && !alpha_numeric) ||
        (index > 0 && !alpha_numeric && c != '_' && c != '.' && c != '-')) {
      return false;
    }
  }
  return true;
}

bool SafeApplicationRevision(const std::string& value) {
  return !value.empty() && value.size() <= 256 && value.find('\r') == std::string::npos &&
         value.find('\n') == std::string::npos;
}

std::string ApplicationString(const Json& object, const char* key) {
  Require(object.is_object() && object.contains(key) && object.at(key).is_string(),
          "invalid_application_request");
  const auto value = object.at(key).get<std::string>();
  Require(SafeApplicationId(value), "invalid_application_request");
  return value;
}

std::string ApplicationRevision(const Json& object, const char* key) {
  Require(object.is_object() && object.contains(key) && object.at(key).is_string(),
          "invalid_application_request");
  const auto value = object.at(key).get<std::string>();
  Require(SafeApplicationRevision(value), "invalid_application_request");
  return value;
}

/**
 * Host-side application MCP boundary. The transport never executes a URL,
 * shell command or arbitrary socket request. A trusted embedder can inject a
 * call handler for registered applications. The release host has no handler
 * by default, so a manifest can advertise a bounded catalog while calls fail
 * closed until the application provider is explicitly installed.
 */
class ApplicationBroker {
 public:
  using CallHandler = MaoApplicationProvider;
  using ParentRequest = std::function<Json(const Json&)>;

  explicit ApplicationBroker(const Json& manifest, CallHandler handler = {}, ParentRequest parent = {})
      : handler_(handler ? std::move(handler) : InstalledApplicationProvider()),
        parent_(std::move(parent)) {
    Require(manifest.is_object() && manifest.dump().size() <= kMaxApplicationCatalogBytes,
            "invalid_application_catalog");
    Require(manifest.size() <= kMaxApplicationCount, "application_catalog_limit");
    for (const auto& [application_id, value] : manifest.items()) AddApplication(application_id, value);
  }

  Json Catalog(const Json& request) {
    const auto application_id = ApplicationString(request, "applicationId");
    EnsureApplication(application_id);
    const auto& application = Find(application_id);
    Json tools = Json::array();
    for (const auto& [_, tool] : application.tools) {
      Json descriptor = {{"name", tool.name}, {"description", tool.description},
                         {"inputSchema", tool.input_schema}};
      if (!tool.effect.empty()) descriptor["effect"] = tool.effect;
      tools.push_back(std::move(descriptor));
    }
    Json result = {{"applicationId", application_id}, {"generation", application.generation},
                   {"revision", application.revision}, {"tools", std::move(tools)}};
    if (!application.resources.is_null()) result["resources"] = application.resources;
    if (!application.prompts.is_null()) result["prompts"] = application.prompts;
    Require(result.dump().size() <= kMaxApplicationCatalogBytes, "application_catalog_limit");
    return result;
  }

  Json Call(const Json& request) {
    const auto application_id = ApplicationString(request, "applicationId");
    const auto tool_name = ApplicationString(request, "tool");
    const auto revision = ApplicationRevision(request, "applicationRevision");
    const auto generation = ApplicationRevision(request, "applicationGeneration");
    Require(request.contains("input") && request.at("input").is_object(), "invalid_application_input");
    Require(request.at("input").dump().size() <= kMaxApplicationInputBytes, "application_input_limit");
    EnsureApplication(application_id);
    const auto& application = Find(application_id);
    Require(revision == application.revision, "stale_application_revision");
    Require(generation == application.generation, "stale_application_generation");
    const auto tool = application.tools.find(tool_name);
    Require(tool != application.tools.end(), "application_tool_not_registered");
    if (handler_) return Json{{"result", handler_(application_id, tool_name, request.at("input"))}};
    if (parent_) return parent_(request);
    throw std::runtime_error("application_provider_unavailable");
  }

 private:
  struct Tool {
    std::string name;
    std::string description;
    Json input_schema = Json::object();
    std::string effect;
  };
  struct Application {
    std::string revision;
    std::string generation;
    std::map<std::string, Tool> tools;
    Json resources;
    Json prompts;
  };

  void AddApplication(const std::string& application_id, const Json& value) {
    Require(SafeApplicationId(application_id) && value.is_object(), "invalid_application_catalog");
    Application application;
    application.revision = ApplicationRevision(value, "revision");
    application.generation = ApplicationRevision(value, "generation");
    const auto& tools = value.contains("tools") ? value.at("tools") : Json::array();
    Require(tools.is_array() && tools.size() <= kMaxApplicationToolCount, "invalid_application_catalog");
    for (const auto& tool_value : tools) {
      Require(tool_value.is_object(), "invalid_application_tool");
      Tool tool;
      tool.name = ApplicationString(tool_value, "name");
      const auto description = tool_value.contains("description") ? tool_value.at("description") : Json("");
      Require(description.is_string() && description.get<std::string>().size() <= 500,
              "invalid_application_tool");
      tool.description = description.get<std::string>();
      tool.input_schema = tool_value.contains("inputSchema") ? tool_value.at("inputSchema") : Json::object();
      Require(tool.input_schema.is_object() && tool.input_schema.dump().size() <= 64 * 1024,
              "invalid_application_tool");
      if (tool_value.contains("effect")) {
        Require(tool_value.at("effect").is_string() &&
                    (tool_value.at("effect") == "read" || tool_value.at("effect") == "write"),
                "invalid_application_tool");
        tool.effect = tool_value.at("effect").get<std::string>();
      }
      Require(application.tools.emplace(tool.name, std::move(tool)).second,
              "duplicate_application_tool");
    }
    application.resources = value.contains("resources") ? value.at("resources") : Json();
    application.prompts = value.contains("prompts") ? value.at("prompts") : Json();
    Require((application.resources.is_null() || application.resources.is_array()) &&
                (application.prompts.is_null() || application.prompts.is_array()),
            "invalid_application_catalog");
    if (!application.resources.is_null()) Require(application.resources.size() <= kMaxApplicationToolCount,
                                                  "application_catalog_limit");
    if (!application.prompts.is_null()) Require(application.prompts.size() <= kMaxApplicationToolCount,
                                                "application_catalog_limit");
    if (!application.resources.is_null()) {
      for (const auto& resource : application.resources) {
        Require(resource.is_object() && resource.contains("uri") && resource.at("uri").is_string(),
                "invalid_application_resource");
        const auto uri = resource.at("uri").get<std::string>();
        Require(!uri.empty() && uri.size() <= 512 && uri.find('\r') == std::string::npos &&
                    uri.find('\n') == std::string::npos,
                "invalid_application_resource");
      }
    }
    if (!application.prompts.is_null()) {
      for (const auto& prompt : application.prompts) {
        Require(prompt.is_object() && prompt.contains("name") && prompt.at("name").is_string() &&
                    SafeApplicationId(prompt.at("name").get<std::string>()),
                "invalid_application_prompt");
      }
    }
    Require(applications_.emplace(application_id, std::move(application)).second,
            "duplicate_application");
  }

  void EnsureApplication(const std::string& application_id) {
    if (applications_.find(application_id) != applications_.end()) return;
    if (!parent_) throw std::runtime_error("application_not_registered");
    const auto response = parent_(Json{{"op", "application.catalog"}, {"applicationId", application_id}});
    Require(response.is_object() && response.contains("result"), "application_provider_protocol_error");
    AddApplication(application_id, response.at("result"));
  }

  const Application& Find(const std::string& application_id) const {
    const auto application = applications_.find(application_id);
    if (application == applications_.end()) throw std::runtime_error("application_not_registered");
    return application->second;
  }

  std::map<std::string, Application> applications_;
  CallHandler handler_;
  ParentRequest parent_;
};

Json RequestParentApplicationProvider(const Json& request) {
  static std::uint64_t sequence = 0;
  const auto request_id = "application-provider-" + std::to_string(++sequence);
  Json envelope = request;
  envelope["type"] = "application_provider.request";
  envelope["requestId"] = request_id;
  std::cout << envelope.dump() << std::endl;
  Json response;
  Require(Read(response) && response.is_object() &&
              response.value("type", "") == "application_provider.response" &&
              response.value("requestId", "") == request_id,
          "application_provider_protocol_error");
  Require(response.dump().size() <= kMaxApplicationInputBytes + 4096,
          "application_provider_result_limit");
  if (!response.value("ok", false)) {
    const auto error = response.value("error", "application_provider_unavailable");
    throw std::runtime_error(error);
  }
  if (response.contains("result")) return Json{{"result", response.at("result")}};
  // Older parent adapters returned the catalog fields at the response root.
  // Accept that shape only for catalog discovery. Calls always require result.
  if (request.value("op", "") == "application.catalog") return Json{{"result", response}};
  return Json{{"result", Json()}};
}

}  // namespace

static bool Read(Json& message) {
  std::string line;
  for (char c; std::cin.get(c);) {
    if (c == '\n') {
      message = Json::parse(line, nullptr, false);
      return true;
    }
    if (line.size() >= 2 * 1024 * 1024) return false;
    line.push_back(c);
  }
  return false;
}

#ifdef _WIN32
static std::string SafeSelectionError(const std::runtime_error& error) {
  static const std::set<std::string> safe_errors = {
      "cancelled", "recursive_window", "invalid_window", "unavailable",
      "untitled_window", "window_changed", "window_unavailable", "window_in_use",
      "process_changed"};
  const std::string detail = error.what();
  return safe_errors.count(detail) ? detail : "selection_unavailable";
}
#endif

#ifdef _WIN32
#if !defined(MAO_TEST_WINDOW)
static Json DisplayInventory(const WindowsDesktop& desktop) {
  Json displays = Json::array();
  for (const auto& display : desktop.displays()) {
    displays.push_back({{"key", display.key}, {"label", display.label},
                        {"kind", display.kind}, {"primary", display.primary},
                        {"left", display.left}, {"top", display.top},
                        {"width", display.width}, {"height", display.height}});
  }
  return displays;
}

static int RunWindowCapture(const Json& config) {
  Session session(config);
  WindowCapture capture(config);
  Json msg = config;
  do {
    Json reply;
    try {
      reply = capture.Request(session, msg);
      reply["ok"] = true;
    } catch (const std::runtime_error& error) {
      reply = {{"ok", false}, {"error", error.what()}};
    } catch (...) {
      reply = {{"ok", false}, {"error", "invalid_request"}};
    }
    reply["epoch"] = session.epoch();
    reply["writer"] = session.writer();
    std::cout << reply.dump() << std::endl;
  } while (std::cout && !session.revoked() && Read(msg));
  return 0;
}

static int RunDisplayHost() {
  Require(GetFileType(GetStdHandle(STD_INPUT_HANDLE)) == FILE_TYPE_PIPE &&
              GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_PIPE,
          "private_pipe_required");
  _setmode(_fileno(stdout), _O_BINARY);
  SetProcessDPIAware();
  Json config;
  Require(Read(config) && config.value("op", "") == "bind", "binding_required");
  if (config.value("targetScope", "display") == "window") return RunWindowCapture(config);
  Require(config.value("targetScope", "display") == "display", "display_scope_required");
  Require(!config.contains("window") && !config.contains("selection"),
          "display_selection_unsupported");
  Session session(config);
  ApplicationBroker applications(config.value("applications", Json::object()), {},
                                 RequestParentApplicationProvider);
  WindowsDesktop desktop(config.at("session").get<std::string>());
  std::mutex lock;
  std::atomic<bool> done{false};
  std::atomic<bool> selected{false};
  std::thread watchdog([&] {
    while (!done.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      std::lock_guard guard(lock);
      if (session.Expire(Clock::now())) {
        desktop.SetHumanControl(false);
        desktop.SetCaptureFrameRate(kDesktopWatchFrameRate);
        desktop.Release();
      }
    }
  });
  const auto revision = desktop.revision();
  std::cout << Json{{"ok", true}, {"protocol", "mao.crossdesk.local/1"},
                    {"epoch", 1}, {"mode", "display_inventory"},
                    {"targetScope", "display"}, {"windowTargets", false},
                    {"displayRevision", revision},
                    {"displays", DisplayInventory(desktop)}}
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
          if (session.Expire(Clock::now())) {
            desktop.SetHumanControl(false);
            desktop.SetCaptureFrameRate(kDesktopWatchFrameRate);
            desktop.Release();
          }
          const auto op = msg.at("op").get<std::string>();
          if (op == "revoke") {
            session.Revoke();
            quit = true;
            Require(desktop.Release(), "release_unconfirmed");
          } else {
            session.Check(msg);
            if (op == "list_displays" || op == "displays") {
              desktop.RefreshDisplays();
              if (!desktop.HasSelection()) selected = false;
              reply = {{"mode", selected.load() ? "watch" : "display_inventory"},
                       {"targetScope", "display"}, {"windowTargets", false},
                       {"displayRevision", desktop.revision()},
                       {"displays", DisplayInventory(desktop)}};
            } else if (op == "create_virtual_display") {
              const int width = msg.value("width", 1920);
              const int height = msg.value("height", 1080);
              std::string error;
              const bool created = desktop.CreateVirtualDisplay(width, height, &error);
              if (!created) throw std::runtime_error(error.empty() ? "virtual_display_acquire_failed" : error);
              selected = false;
              reply = {{"mode", "display_inventory"}, {"targetScope", "display"},
                       {"windowTargets", false}, {"displayRevision", desktop.revision()},
                       {"displays", DisplayInventory(desktop)}};
            } else if (op == "destroy_virtual_display") {
              Require(msg.contains("displayKey") && msg.at("displayKey").is_string(),
                      "display_key_required");
              Require(!msg.contains("displayRevision") ||
                          msg.at("displayRevision") == desktop.revision(),
                      "display_revision_stale");
              std::string error;
              const bool destroyed = desktop.DestroyVirtualDisplay(msg.at("displayKey").get<std::string>(), &error);
              if (!destroyed) throw std::runtime_error(error.empty() ? "virtual_display_release_failed" : error);
              selected = false;
              reply = {{"mode", "display_inventory"}, {"targetScope", "display"},
                       {"windowTargets", false}, {"displayRevision", desktop.revision()},
                       {"displays", DisplayInventory(desktop)}};
            } else if (op == "preview_display") {
              desktop.RefreshDisplays();
              if (!desktop.HasSelection()) selected = false;
              Require(msg.contains("displayKey") && msg.at("displayKey").is_string(),
                      "display_key_required");
              Require(!msg.contains("displayRevision") ||
                          msg.at("displayRevision") == desktop.revision(),
                      "display_revision_stale");
              Require(!session.active(), "preview_control_busy");
              reply = desktop.Preview(msg.at("displayKey").get<std::string>());
              reply["mode"] = "display_preview";
              reply["targetScope"] = "display";
              reply["windowTargets"] = false;
              reply["displayKey"] = msg.at("displayKey");
              reply["displayRevision"] = desktop.revision();
              reply["readonly"] = true;
            } else if (op == "select_display" || op == "attach_display" || op == "select") {
              desktop.RefreshDisplays();
              Require(msg.contains("displayKey") && msg.at("displayKey").is_string(),
                      "display_key_required");
              Require(!msg.contains("displayRevision") ||
                          msg.at("displayRevision") == desktop.revision(),
                      "display_revision_stale");
              desktop.Select(msg.at("displayKey").get<std::string>());
              selected = true;
              reply = {{"mode", "watch"}, {"targetScope", "display"},
                       {"windowTargets", false}, {"displayKey", msg.at("displayKey")},
                       {"displayRevision", desktop.revision()}};
            } else {
              desktop.RefreshDisplays();
              if (!desktop.HasSelection()) selected = false;
              Require(selected.load(), "display_selection_required");
              if (op == "capture") {
                guard.unlock();
                try { reply = desktop.Capture(); }
                catch (...) { guard.lock(); throw; }
                guard.lock();
                session.Check(msg);
                reply["frame"] = session.Captured(Clock::now());
              } else if (op == "grant") {
                session.Grant(msg, Clock::now());
                desktop.SetHumanControl(session.writer() == "human");
                desktop.SetCaptureFrameRate(session.writer() == "human"
                                                ? kDesktopHumanFrameRate
                                                : kDesktopWatchFrameRate);
              } else if (op == "pause") {
                session.Fence();
                desktop.SetHumanControl(false);
                desktop.SetCaptureFrameRate(kDesktopWatchFrameRate);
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
              } else if (op == "application.catalog") {
                Require(!session.active(), "application_control_busy");
                guard.unlock();
                try { reply.update(applications.Catalog(msg)); }
                catch (...) { guard.lock(); throw; }
                guard.lock();
                session.Check(msg);
              } else if (op == "application.call") {
                Require(!session.active(), "application_control_busy");
                guard.unlock();
                try { reply.update(applications.Call(msg)); }
                catch (...) { guard.lock(); throw; }
                guard.lock();
                session.Check(msg);
              } else {
                throw std::runtime_error("unsupported_operation");
              }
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
#endif

static int Run() {
#if !defined(MAO_TEST_WINDOW)
  return RunDisplayHost();
#else
  // Only a pair of parent-owned pipes is supported. No TCP listener,
  // autonomous startup, command execution or shared CrossDesk profile.
  Require(GetFileType(GetStdHandle(STD_INPUT_HANDLE)) == FILE_TYPE_PIPE &&
          GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_PIPE, "private_pipe_required");
  _setmode(_fileno(stdout), _O_BINARY);
  SetProcessDPIAware();
  Json config;
  Require(Read(config) && config.value("op", "") == "bind", "binding_required");
  Session session(config);
  ApplicationBroker applications(config.value("applications", Json::object()), {},
                                 RequestParentApplicationProvider);
#if defined(MAO_TEST_WINDOW)
  auto test = config.at("window");
  wchar_t name[128]{};
  GetClassNameW(reinterpret_cast<HWND>(Number(test, "hwnd")), name, 128);
  Require(std::wstring(name) == L"MaoTestWindow", "test_window_required");
  Window test_window(test);
#else
  Require(!config.contains("window"), "local_selection_required");
  const bool web_selection = config.value("selection", "") == "web";
  std::unique_ptr<Window> selected_window;
  if (!web_selection) selected_window = std::make_unique<Window>(ChooseWindow(config.value("agent", false)));
#endif
#if defined(MAO_TEST_WINDOW)
  Window* window = &test_window;
#else
  Window* window = selected_window.get();
  bool selection_armed = false;
  std::string selection_error;
#endif
  if (window) window->Size();
  std::mutex lock;
  std::atomic<bool> done{false};
  std::thread watchdog([&] {
    while (!done.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      std::lock_guard<std::mutex> guard(lock);
      if (window && session.Expire(Clock::now()) && !window->Release()) session.Revoke();
      if (window && !window->Current()) session.Revoke();
    }
  });
  Require(window != nullptr, "window_control_removed");
  std::cout << R"({"ok":true,"protocol":"mao.crossdesk.local/1","epoch":1,"mode":"watch","targetScope":"window","windowTargets":true})" << std::endl;
  try {
    Json msg;
    while (Read(msg)) {
      Json reply;
      bool quit = false;
      {
        std::unique_lock<std::mutex> guard(lock);
        try {
          if (window && session.Expire(Clock::now()) && !window->Release()) session.Revoke();
          const auto op = msg.at("op").get<std::string>();
          if (op == "revoke") {
            session.Revoke();
            quit = true;
            if (window) Require(window->Release(), "release_unconfirmed");
          } else {
            session.Check(msg);
            Require(window != nullptr, "selection_required");
            if (op == "capture") {
              // PrintWindow can stall in an application. The watchdog must
              // still be able to drop the lease and release pressed keys.
              guard.unlock();
              try { reply = window->Capture(config.value("agent", false) && msg.value("structure", false),
                                            msg.value("checkboxes", false)); }
              catch (...) { guard.lock(); throw; }
              guard.lock();
              session.Check(msg);
              reply["frame"] = session.Captured(Clock::now());
            } else if (op == "grant") {
              window->Size();
              session.Grant(msg, Clock::now());
            } else if (op == "pause") {
              session.Fence();
              if (!window->Release()) { session.Revoke(); throw std::runtime_error("release_unconfirmed"); }
            } else if (op == "heartbeat") {
              session.Authorize(msg, Clock::now(), false);
            } else if (op == "enable_checkbox") {
              Require(msg.value("actor", "") == "agent", "control_denied");
              session.Authorize(msg, Clock::now(), true);
              if (!window->EnableCheck(msg.at("box"))) {
                session.Revoke();
                window->Release();
                throw std::runtime_error("effect_unknown");
              }
              reply["status"] = "checked";
            } else if (op == "input") {
              auto action = Decode(msg.at("packet"));
              session.Authorize(msg, Clock::now(), true);
              if (!window->Input(action)) {
                session.Revoke();
                window->Release();
                throw std::runtime_error("effect_unknown");
              }
              reply["status"] = "dispatched";
            } else if (op == "application.catalog") {
              Require(!session.active(), "application_control_busy");
              guard.unlock();
              try { reply.update(applications.Catalog(msg)); }
              catch (...) { guard.lock(); throw; }
              guard.lock();
              session.Check(msg);
            } else if (op == "application.call") {
              Require(!session.active(), "application_control_busy");
              guard.unlock();
              try { reply.update(applications.Call(msg)); }
              catch (...) { guard.lock(); throw; }
              guard.lock();
              session.Check(msg);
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
  return !window || window->Release() ? 0 : 2;
#endif
}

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
  ApplicationBroker applications(config.value("applications", Json::object()), {},
                                 RequestParentApplicationProvider);
  PosixDesktop desktop(config.value("display", 0));
  std::mutex lock;
  std::atomic<bool> done{false};
  std::thread watchdog([&] {
    while (!done.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      std::lock_guard guard(lock);
      if (session.Expire(Clock::now())) {
        desktop.SetHumanControl(false);
        desktop.SetCaptureFrameRate(kDesktopWatchFrameRate);
        desktop.Release();
      }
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
          if (session.Expire(Clock::now())) {
            desktop.SetHumanControl(false);
            desktop.SetCaptureFrameRate(kDesktopWatchFrameRate);
            desktop.Release();
          }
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
              desktop.SetHumanControl(session.writer() == "human");
              desktop.SetCaptureFrameRate(session.writer() == "human"
                                              ? kDesktopHumanFrameRate
                                              : kDesktopWatchFrameRate);
            } else if (op == "pause") {
              session.Fence();
              desktop.SetHumanControl(false);
              desktop.SetCaptureFrameRate(kDesktopWatchFrameRate);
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
            } else if (op == "application.catalog") {
              Require(!session.active(), "application_control_busy");
              guard.unlock();
              try { reply.update(applications.Catalog(msg)); }
              catch (...) { guard.lock(); throw; }
              guard.lock();
              session.Check(msg);
            } else if (op == "application.call") {
              Require(!session.active(), "application_control_busy");
              guard.unlock();
              try { reply.update(applications.Call(msg)); }
              catch (...) { guard.lock(); throw; }
              guard.lock();
              session.Check(msg);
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
