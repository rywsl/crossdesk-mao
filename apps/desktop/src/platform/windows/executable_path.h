#ifndef CROSSDESK_PLATFORM_WINDOWS_EXECUTABLE_PATH_H_
#define CROSSDESK_PLATFORM_WINDOWS_EXECUTABLE_PATH_H_

#include <windows.h>

#include <filesystem>
#include <string>
#include <vector>

namespace crossdesk::platform {

// Full path of this process image, including long paths; empty on failure.
inline std::wstring CurrentExecutablePath() {
  std::vector<wchar_t> path(32768);
  const DWORD length = GetModuleFileNameW(nullptr, path.data(),
                                          static_cast<DWORD>(path.size()));
  if (length == 0 || length >= path.size()) return {};
  return {path.data(), length};
}

// Full path of the module that contains the supplied code address. This is
// distinct from CurrentExecutablePath because CrossDesk can be loaded into an
// MAO host process as a DLL. Empty on failure.
inline std::filesystem::path ModulePathFromAddress(const void* address) {
  if (!address) return {};
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(
          GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCWSTR>(address), &module))
    return {};

  std::vector<wchar_t> path(32768);
  const DWORD length = GetModuleFileNameW(
      module, path.data(), static_cast<DWORD>(path.size()));
  if (length == 0 || length >= path.size()) return {};
  return std::filesystem::path(std::wstring(path.data(), length));
}

// A file installed next to this executable; empty if the path is unknown.
inline std::filesystem::path SiblingExecutablePath(const wchar_t* name) {
  const auto executable = CurrentExecutablePath();
  if (executable.empty()) return {};
  return std::filesystem::path(executable).parent_path() / name;
}

// A file installed next to the module containing the supplied code address.
inline std::filesystem::path SiblingExecutablePathFromAddress(
    const void* address, const wchar_t* name) {
  if (!name || !*name) return {};
  const auto module = ModulePathFromAddress(address);
  if (module.empty()) return {};
  return module.parent_path() / name;
}

// Prefer a file beside the addressed module, then use a named runtime
// subdirectory. If neither file exists, return the fallback path so callers
// can preserve their normal error handling and diagnostics.
inline std::filesystem::path SiblingExecutablePathWithFallbackFromAddress(
    const void* address, const wchar_t* name, const wchar_t* fallback_directory) {
  const auto sibling = SiblingExecutablePathFromAddress(address, name);
  if (sibling.empty()) return {};
  std::error_code error;
  if (std::filesystem::is_regular_file(sibling, error)) return sibling;
  if (!fallback_directory || !*fallback_directory) return sibling;
  return sibling.parent_path() / fallback_directory / name;
}

}  // namespace crossdesk::platform

#endif
