#include "mao_desktop_control.h"
#include <cstring>

int main() {
  const char* bind = R"({"protocol":"mao.crossdesk.local/1","session":"smoke-session-0123456789abcd","target":"display-capability","targetScope":"display"})";
  auto handle = mao_desktop_control_create(bind);
  if (!handle) return 1;
  const char* response = mao_desktop_control_request(handle, R"({"op":"revoke","session":"smoke-session-0123456789abcd","target":"display-capability","epoch":1})");
  if (!response) return 2;
  const bool ok = std::strstr(response, "\"ok\":true") != nullptr;
  mao_desktop_control_free_response(response);
  mao_desktop_control_destroy(handle);
  return ok ? 0 : 3;
}
