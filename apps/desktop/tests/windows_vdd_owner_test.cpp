#include <windows.h>

#include <filesystem>
#include <iostream>
#include <string>

#include "platform/windows/executable_path.h"
#include "platform/windows/virtual_display/vdd_owner.h"

namespace {

bool Expect(bool condition, const char* message) {
  if (!condition) std::cerr << "FAIL: " << message << '\n';
  return condition;
}

}  // namespace

int main() {
  bool ok = true;
  DWORD owner = 0;
  bool privacy = false;

  ok &= Expect(crossdesk::ParseVddOwnerCommand(
                   "--vdd-owner 42 headless", &owner, &privacy),
               "headless owner command parses");
  ok &= Expect(owner == 42 && !privacy,
               "headless owner command preserves pid and role");
  ok &= Expect(crossdesk::ParseVddOwnerCommand(
                   "  --vdd-owner 4294967295 privacy  ", &owner, &privacy),
               "privacy owner command parses with whitespace");
  ok &= Expect(owner == 4294967295u && privacy,
               "privacy owner command preserves the maximum pid and role");

  for (const char* invalid : {"", "--vdd-owner 0 headless",
                              "--vdd-owner -1 headless",
                              "--vdd-owner 42 unknown",
                              "--vdd-owner 42 headless extra",
                              "--vdd-owner 4294967296 privacy",
                              "--vdd-owner abc privacy"}) {
    owner = 99;
    privacy = true;
    ok &= Expect(!crossdesk::ParseVddOwnerCommand(invalid, &owner, &privacy),
                 "malformed owner command is rejected");
    ok &= Expect(owner == 0 && !privacy,
                 "rejected owner command clears output values");
  }

  const std::filesystem::path module =
      L"C:\\Program Files\\CrossDesk\\mao-computer-use-runtime.dll";
  const auto parameters = crossdesk::BuildVddOwnerRundll32Parameters(
      module, 31415, true);
  ok &= Expect(parameters ==
                   L"\"C:\\Program Files\\CrossDesk\\mao-computer-use-runtime.dll\","
                   L"MaoComputerUseRuntimeVddOwner --vdd-owner 31415 privacy",
               "rundll32 parameters quote the module and preserve protocol");
  ok &= Expect(crossdesk::BuildVddOwnerRundll32Parameters({}, 1, false).empty(),
               "empty module path is rejected");
  ok &= Expect(crossdesk::BuildVddOwnerRundll32Parameters(module, 0, false).empty(),
               "empty owner pid is rejected");

  const auto rundll32 = crossdesk::SystemRundll32Path();
  ok &= Expect(!rundll32.empty() &&
                   _wcsicmp(rundll32.filename().c_str(), L"rundll32.exe") == 0,
               "rundll32 resolves from the Windows system directory");
  const auto own_module = crossdesk::platform::ModulePathFromAddress(
      reinterpret_cast<const void*>(&main));
  ok &= Expect(crossdesk::ProcessLoadsModule(GetCurrentProcessId(), own_module),
               "current process reports its loaded test module");
  ok &= Expect(!crossdesk::ProcessLoadsModule(
                   GetCurrentProcessId(),
                   L"C:\\CrossDesk\\missing-mao-computer-use-runtime.dll"),
               "unloaded module path is rejected");
  return ok ? 0 : 1;
}
