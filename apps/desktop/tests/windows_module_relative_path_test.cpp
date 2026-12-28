#include <windows.h>

#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include "platform/windows/executable_path.h"

namespace {

bool Expect(bool condition, const char* message) {
  if (!condition) std::cerr << "FAIL: " << message << '\n';
  return condition;
}

std::filesystem::path ProcessPath() {
  std::vector<wchar_t> buffer(32768);
  const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
                                          static_cast<DWORD>(buffer.size()));
  if (length == 0 || length >= buffer.size()) return {};
  return std::filesystem::path(std::wstring(buffer.data(), length));
}

}  // namespace

int main() {
  const auto process = ProcessPath();
  const auto own_module = crossdesk::platform::ModulePathFromAddress(
      reinterpret_cast<const void*>(&main));
  const auto own_sibling = crossdesk::platform::SiblingExecutablePathFromAddress(
      reinterpret_cast<const void*>(&main), L"crossdesk_session_helper.exe");
  const auto fallback =
      crossdesk::platform::SiblingExecutablePathWithFallbackFromAddress(
          reinterpret_cast<const void*>(&main),
          L"crossdesk_mao_path_test_missing.exe", L"runtime");
  const auto kernel = GetModuleHandleW(L"kernel32.dll");
  const auto kernel_address = kernel
                                  ? GetProcAddress(kernel, "GetModuleHandleExW")
                                  : nullptr;
  const auto addressed_module = crossdesk::platform::ModulePathFromAddress(
      reinterpret_cast<const void*>(kernel_address));
  const auto addressed_sibling =
      crossdesk::platform::SiblingExecutablePathFromAddress(
          reinterpret_cast<const void*>(kernel_address),
          L"crossdesk_session_helper.exe");

  bool ok = true;
  ok &= Expect(!process.empty(), "process image path is available");
  ok &= Expect(!own_module.empty(), "module path from address is available");
  ok &= Expect(own_module == process,
               "module path from an address matches the test module");
  ok &= Expect(own_sibling == own_module.parent_path() /
                                L"crossdesk_session_helper.exe",
               "sibling path is relative to the addressed module");
  ok &= Expect(fallback == own_module.parent_path() / L"runtime" /
                                     L"crossdesk_mao_path_test_missing.exe",
               "missing sibling falls back to the runtime directory");
  ok &= Expect(kernel_address != nullptr,
               "kernel32 exposes an address for the module regression check");
  ok &= Expect(!addressed_module.empty(),
               "a system module path can be resolved from its address");
  ok &= Expect(addressed_module != process,
               "module-relative resolution does not fall back to the process");
  ok &= Expect(addressed_sibling == addressed_module.parent_path() /
                                     L"crossdesk_session_helper.exe",
               "system module sibling path uses the addressed module");
  ok &= Expect(crossdesk::platform::ModulePathFromAddress(nullptr).empty(),
               "null module address is rejected");
  ok &= Expect(crossdesk::platform::SiblingExecutablePathFromAddress(
                   reinterpret_cast<const void*>(&main), nullptr)
                   .empty(),
               "empty sibling name is rejected");
  return ok ? 0 : 1;
}
