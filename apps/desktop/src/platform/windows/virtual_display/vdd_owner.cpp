#include "vdd_owner.h"

#include <cctype>
#include <limits>
#include <sstream>
#include <tlhelp32.h>
#include <vector>

namespace crossdesk {
namespace {

bool SameModulePath(const std::filesystem::path& loaded,
                    const std::filesystem::path& expected) {
  const auto loaded_text = loaded.lexically_normal().wstring();
  const auto expected_text = expected.lexically_normal().wstring();
  if (!_wcsicmp(loaded_text.c_str(), expected_text.c_str())) return true;
  std::error_code error;
  return std::filesystem::equivalent(loaded, expected, error);
}

bool DecimalPid(const std::string& text, DWORD* owner) {
  if (!owner || text.empty()) return false;
  unsigned long long value = 0;
  for (const unsigned char character : text) {
    if (!std::isdigit(character)) return false;
    const auto digit = static_cast<unsigned long long>(character - '0');
    if (value > (std::numeric_limits<DWORD>::max() - digit) / 10) return false;
    value = value * 10 + digit;
  }
  if (!value) return false;
  *owner = static_cast<DWORD>(value);
  return true;
}

}  // namespace

bool ParseVddOwnerCommand(const char* command, DWORD* owner, bool* privacy) {
  if (!owner || !privacy) return false;
  *owner = 0;
  *privacy = false;
  std::istringstream stream(command ? command : "");
  std::string option, pid, role, extra;
  if (!(stream >> option >> pid >> role) || (stream >> extra) ||
      option != "--vdd-owner" || (role != "headless" && role != "privacy") ||
      !DecimalPid(pid, owner))
    return false;
  *privacy = role == "privacy";
  return true;
}

std::filesystem::path SystemRundll32Path() {
  std::vector<wchar_t> directory(32768);
  const UINT length = GetSystemDirectoryW(
      directory.data(), static_cast<UINT>(directory.size()));
  if (!length || length >= directory.size()) return {};
  return std::filesystem::path(std::wstring(directory.data(), length)) /
         L"rundll32.exe";
}

std::wstring BuildVddOwnerRundll32Parameters(
    const std::filesystem::path& module, DWORD owner, bool privacy) {
  if (module.empty() || !owner) return {};
  return L"\"" + module.wstring() + L"\",MaoComputerUseRuntimeVddOwner --vdd-owner " +
         std::to_wstring(owner) + (privacy ? L" privacy" : L" headless");
}

bool ProcessLoadsModule(DWORD process_id, const std::filesystem::path& module) {
  if (!process_id || module.empty()) return false;
  HANDLE snapshot = INVALID_HANDLE_VALUE;
  for (int attempt = 0; attempt != 3; ++attempt) {
    snapshot = CreateToolhelp32Snapshot(
        TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, process_id);
    if (snapshot != INVALID_HANDLE_VALUE) break;
    if (GetLastError() != ERROR_BAD_LENGTH) return false;
  }
  if (snapshot == INVALID_HANDLE_VALUE) return false;

  MODULEENTRY32W entry{sizeof(entry)};
  bool found = false;
  if (Module32FirstW(snapshot, &entry)) {
    do {
      if (SameModulePath(std::filesystem::path(entry.szExePath), module)) {
        found = true;
        break;
      }
    } while (Module32NextW(snapshot, &entry));
  }
  CloseHandle(snapshot);
  return found;
}

}  // namespace crossdesk
