#include "mao_computer_use_runtime.h"
#include <cstring>

int main(int argc, char** argv) {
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
  // Headless CI uses a cold handle. On an interactive Windows runner the
  // inventory case also checks the selection gate after a real bind.
  const bool inventory = argc > 1 && std::strcmp(argv[1], "--inventory") == 0;
  const bool ok =
      (!inventory || check(R"({"op":"bind"})", "\"mode\":\"display_inventory\"")) &&
      check(R"({"op":"pause","session":"smoke-session-0123456789abcd","target":"display-capability","epoch":1})",
            "\"epoch\":2") &&
      check(R"({"op":"pause","session":"smoke-session-0123456789abcd","target":"display-capability","epoch":1})",
            "\"error\":\"stale_epoch\"") &&
      (!inventory || check(R"({"op":"capture","session":"smoke-session-0123456789abcd","target":"display-capability","epoch":2})",
                           "\"error\":\"display_selection_required\"")) &&
      check(R"({"op":"revoke","session":"smoke-session-0123456789abcd","target":"display-capability","epoch":2})",
            "\"ok\":true");
  mao_computer_use_runtime_destroy(handle);
  return ok ? 0 : 3;
}
