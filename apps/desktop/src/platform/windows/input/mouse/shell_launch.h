// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#ifdef _WIN32
#include <Windows.h>
#include <appmodel.h>
#include <shlobj.h>
#include <propkey.h>
#include <wrl/client.h>

#include <cwchar>
#include <memory>
#include <optional>
#include <string>
#include <thread>

namespace crossdesk::shell_launch {

struct Result {
  bool dispatched = false;
  DWORD pid = 0;
  std::wstring app_id;
  std::wstring image_path;
  FILETIME created{};
};

namespace detail {

using Microsoft::WRL::ComPtr;
struct Close {
  void operator()(HANDLE handle) const {
    if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
  }
};
using Handle = std::unique_ptr<void, Close>;
struct Free {
  void operator()(void* value) const { CoTaskMemFree(value); }
};
template <class T>
struct FreeId {
  using pointer = T;
  void operator()(T value) const { ILFree(value); }
};
using AbsoluteId = std::unique_ptr<ITEMIDLIST_ABSOLUTE, FreeId<PIDLIST_ABSOLUTE>>;
using RelativeId = std::unique_ptr<ITEMIDLIST_RELATIVE, FreeId<PIDLIST_RELATIVE>>;

inline bool Letter(wchar_t c) {
  return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
}

// UIA supplies an identifier for lookup only. Never parse a URI, shell
// command, environment expansion, or arbitrary namespace supplied by UIA.
inline bool ValidId(const std::wstring& id) {
  if (id.empty() || id.size() > 128 || id.front() == L'.' || id.back() == L'.' ||
      id.find(L"..") != id.npos) return false;
  for (const auto c : id)
    if (!Letter(c) && !(c >= L'0' && c <= L'9') && c != L'.' && c != L'_' &&
        c != L'-' && c != L'!' && c != L'{' && c != L'}') return false;
  return true;
}

inline bool ImageSyntax(const std::wstring& path) {
  if (path.size() < 8 || path.size() > 32767 || !Letter(path[0]) ||
      path[1] != L':' || path[2] != L'\\' ||
      _wcsicmp(path.c_str() + path.size() - 4, L".exe") != 0) return false;
  bool start = true;
  for (std::size_t i = 3; i < path.size(); ++i) {
    const auto c = path[i];
    if (c < L' ' || std::wcschr(L"\"<>:|?*/%", c)) return false;
    if (c == L' ' && i >= 4 && !_wcsnicmp(path.data() + i - 4, L".exe", 4)) return false;
    if (c == L'\\' && (start || path[i - 1] == L'.' || path[i - 1] == L' ')) return false;
    start = c == L'\\';
  }
  return true;
}

inline bool SamePath(const std::wstring& a, const std::wstring& b) {
  return a.size() == b.size() &&
         CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

// Keep the image open without write/delete sharing through dispatch. Refuse
// redirected directories as well as mapped drives, devices and alternate streams.
inline Handle LocalImage(const std::wstring& path, std::wstring& canonical) {
  if (!ImageSyntax(path) || GetDriveTypeW(path.substr(0, 3).c_str()) != DRIVE_FIXED) return {};
  for (auto end = path.find(L'\\', 3); end != path.npos; end = path.find(L'\\', end + 1)) {
    const auto attributes = GetFileAttributesW(path.substr(0, end).c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return {};
  }
  Handle image(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  BY_HANDLE_FILE_INFORMATION info{};
  if (image.get() == INVALID_HANDLE_VALUE || GetFileType(image.get()) != FILE_TYPE_DISK ||
      !GetFileInformationByHandle(image.get(), &info) ||
      (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
    return {};
  std::wstring final_path(32768, 0);
  const auto count = GetFinalPathNameByHandleW(image.get(), final_path.data(),
                                              static_cast<DWORD>(final_path.size()), 0);
  if (!count || count >= final_path.size()) return {};
  final_path.resize(count);
  if (final_path.compare(0, 4, L"\\\\?\\")) return {};
  final_path.erase(0, 4);
  if (!ImageSyntax(final_path)) return {};
  // Windows can report a taskbar or process image using 8.3 aliases. Allow
  // only an exact long-name expansion matching the already pinned file.
  if (!SamePath(final_path, path)) {
    std::wstring expanded(32768, 0);
    const auto size = GetLongPathNameW(path.c_str(), expanded.data(),
                                       static_cast<DWORD>(expanded.size()));
    if (!size || size >= expanded.size()) return {};
    expanded.resize(size);
    if (!SamePath(final_path, expanded)) return {};
  }
  canonical = std::move(final_path);
  return image;
}

inline std::optional<LUID> Logon(HANDLE process) {
  HANDLE raw = nullptr;
  if (!OpenProcessToken(process, TOKEN_QUERY, &raw)) return {};
  Handle token(raw);
  TOKEN_STATISTICS stats{};
  TOKEN_ELEVATION elevation{};
  DWORD size = 0;
  if (!GetTokenInformation(raw, TokenStatistics, &stats, sizeof(stats), &size) ||
      !GetTokenInformation(raw, TokenElevation, &elevation, sizeof(elevation), &size) ||
      elevation.TokenIsElevated) return {};
  return stats.AuthenticationId;
}

struct RunningImage {
  const std::wstring& requested;
  LUID logon;
  Handle process;
  static BOOL CALLBACK Visit(HWND window, LPARAM context) noexcept try {
    auto& state = *reinterpret_cast<RunningImage*>(context);
    DWORD pid = 0;
    if (!IsWindowVisible(window) || !GetWindowThreadProcessId(window, &pid) || !pid ||
        pid == GetCurrentProcessId()) return TRUE;
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
    wchar_t path[32768]{};
    DWORD count = 32768;
    if (!process || !QueryFullProcessImageNameW(process.get(), 0, path, &count))
      return TRUE;
    if (CompareStringOrdinal(state.requested.c_str(), -1, path, -1, TRUE) != CSTR_EQUAL) {
      if (!std::wcschr(path, L'~') ||
          CompareStringOrdinal(state.requested.c_str(), 1, path, 1, TRUE) != CSTR_EQUAL)
        return TRUE;
      std::wstring expanded;
      if (!LocalImage(path, expanded) || !SamePath(state.requested, expanded)) return TRUE;
    }
    const auto logon = Logon(process.get());
    if (!logon || state.logon.LowPart != logon->LowPart ||
        state.logon.HighPart != logon->HighPart) return TRUE;
    state.process = std::move(process);
    return FALSE;
  } catch (...) { return FALSE; }
};

inline bool VerifyRunning(const std::wstring& path, LUID logon, Result& result,
                          Handle& image, HWND required = nullptr) {
  image = LocalImage(path, result.image_path);
  if (!image) return false;
  RunningImage candidate{result.image_path, logon};
  const auto context = reinterpret_cast<LPARAM>(&candidate);
  if (required) RunningImage::Visit(required, context);
  else EnumWindows(RunningImage::Visit, context);
  return candidate.process && WaitForSingleObject(candidate.process.get(), 0) == WAIT_TIMEOUT;
}

inline std::wstring Property(IShellItem2* item, REFPROPERTYKEY key) {
  PWSTR value = nullptr;
  const auto hr = item->GetString(key, &value);
  std::unique_ptr<wchar_t, Free> memory(value);
  return SUCCEEDED(hr) && value ? value : L"";
}

inline bool InstalledPackage(const std::wstring& id) {
  WCHAR family[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1]{};
  WCHAR relative[PACKAGE_RELATIVE_APPLICATION_ID_MAX_LENGTH + 1]{};
  UINT32 family_size = ARRAYSIZE(family), relative_size = ARRAYSIZE(relative);
  if (ParseApplicationUserModelId(id.c_str(), &family_size, family, &relative_size, relative)
      != ERROR_SUCCESS) return false;
  UINT32 count = 0, length = 0;
  return GetPackagesByPackageFamily(family, &count, nullptr, &length, nullptr) ==
             ERROR_INSUFFICIENT_BUFFER && count > 0;
}

// Resolve relative to AppsFolder, not the desktop namespace. Even a parsed
// PIDL is insufficient without an exact registered AppUserModelID match.
inline bool Registered(const std::wstring& id, Result& result,
                       AbsoluteId& pidl, Handle& image) {
  ComPtr<IShellItem> apps;
  ComPtr<IShellFolder> folder;
  if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr,
                                  IID_PPV_ARGS(&apps))) ||
      FAILED(apps->BindToHandler(nullptr, BHID_SFObject, IID_PPV_ARGS(&folder)))) return false;
  auto name = id;
  PIDLIST_RELATIVE child = nullptr;
  const auto parsed = folder->ParseDisplayName(nullptr, nullptr, name.data(), nullptr,
                                               &child, nullptr);
  RelativeId memory(child);
  if (FAILED(parsed) || !child || ILIsEmpty(child) || !ILIsChild(child)) return false;
  ComPtr<IShellItem2> item;
  if (FAILED(SHCreateItemWithParent(nullptr, folder.Get(), reinterpret_cast<PCUITEMID_CHILD>(child),
                                    IID_PPV_ARGS(&item)))) return false;
  result.app_id = Property(item.Get(), PKEY_AppUserModel_ID);
  if (result.app_id != id) return false;
  const auto path = Property(item.Get(), PKEY_Link_TargetParsingPath);
  // Never submit a shortcut's arguments and never activate an already-running
  // physical instance as a substitute for the selected display.  A shortcut
  // with arguments is still safe to launch as its verified image without
  // those arguments.  This gives the display-bound CreateProcess path a
  // fresh PID and initial monitor position.
  if (!Property(item.Get(), PKEY_Link_Arguments).empty()) {
    image = LocalImage(path, result.image_path);
    return bool(image);
  }
  if (path.empty()) {
    // An absent link target is normal for a packaged app, but must not
    // allow an unresolvable classic shortcut to bypass local image checks.
    if (!InstalledPackage(id)) return false;
  } else {
    image = LocalImage(path, result.image_path);
    if (!image) return false;
  }
  PIDLIST_ABSOLUTE raw = nullptr;
  if (FAILED(SHGetIDListFromObject(item.Get(), &raw)) || !raw) return false;
  pidl.reset(raw);
  return true;
}

// Only a live handle from this dispatch can establish process identity.
// Keep the PID and creation time together, or return neither.
inline void RecordProcess(Result& result, HANDLE process) {
  result.pid = 0;
  result.created = {};
  if (!result.dispatched || !process || process == INVALID_HANDLE_VALUE) return;
  const DWORD pid = GetProcessId(process);
  FILETIME created{}, exited{}, kernel{}, user{};
  if (!pid || !GetProcessTimes(process, &created, &exited, &kernel, &user) ||
      !(created.dwLowDateTime || created.dwHighDateTime)) return;
  result.pid = pid;
  result.created = created;
}

template <class Execute>
inline void DispatchItem(Result& result, HWND root, HMONITOR monitor,
                         PIDLIST_ABSOLUTE pidl, Execute execute) {
  SHELLEXECUTEINFOW request{sizeof(request)};
  request.hwnd = root;
  request.fMask = SEE_MASK_IDLIST | SEE_MASK_HMONITOR | SEE_MASK_NOCLOSEPROCESS |
                  SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  request.hMonitor = monitor;
  request.lpIDList = pidl;
  request.lpVerb = L"open";
  request.nShow = SW_SHOWNOACTIVATE;
  result.dispatched = execute(&request) != FALSE;
  Handle process(request.hProcess);
  // A shell namespace activation can succeed without creating a process.
  // Never issue a second launch in that case.
  RecordProcess(result, process.get());
}

template <class Create>
inline void DispatchImage(Result& result, const RECT& work, Create create) {
  STARTUPINFOW startup{sizeof(startup)};
  startup.dwFlags = STARTF_USESHOWWINDOW | STARTF_USEPOSITION;
  startup.wShowWindow = SW_SHOWNOACTIVATE;
  startup.dwX = static_cast<DWORD>(work.left);
  startup.dwY = static_cast<DWORD>(work.top);
  PROCESS_INFORMATION process{};
  // No verb, parameters or command interpreter. The only token is argv[0],
  // copied from the verified process image. Elevation-required images fail.
  auto command = L"\"" + result.image_path + L"\"";
  const auto directory = result.image_path.substr(0, result.image_path.find_last_of(L'\\') + 1);
  result.dispatched = create(result.image_path.c_str(), command.data(), nullptr, nullptr, FALSE,
                             0, nullptr, directory.c_str(), &startup, &process) != FALSE;
  Handle thread(process.hThread), app(process.hProcess);
  RecordProcess(result, app.get());
}

inline bool PreferFreshProcess(bool display_bound, bool verified_image) {
  return display_bound && verified_image;
}

// Shell extensions may require an STA. The caller can be a UI Automation MTA.
// Do not hand COM objects or UIA-owned pointers across the apartment boundary.
inline std::optional<Result> Lookup(const std::wstring& id, HWND root, HMONITOR monitor,
                                    bool prefer_fresh_process = false) {
  const bool registered = ValidId(id);
  if (!registered && !ImageSyntax(id)) return {};
  DWORD owner = 0;
  const DWORD thread = root ? GetWindowThreadProcessId(root, &owner) : 0;
  if (root && (!thread || !owner || !monitor ||
               MonitorFromWindow(root, MONITOR_DEFAULTTONULL) != monitor)) return {};
  struct Apartment {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~Apartment() { if (SUCCEEDED(hr)) CoUninitialize(); }
  };
  auto work = [&]() -> std::optional<Result> {
    Result result;
    AbsoluteId pidl;
    Handle image;
    const auto logon = Logon(GetCurrentProcess());
    if (!logon) return {};
    if (id == L"Microsoft.Windows.Explorer") {
      // Explorer's taskbar identity is not always an AppsFolder entry.
      // Accept only the actual desktop shell from the system Windows directory.
      wchar_t windows[MAX_PATH]{};
      const auto size = GetSystemWindowsDirectoryW(windows, MAX_PATH);
      const auto shell = GetShellWindow();
      if (!size || size >= MAX_PATH || !shell ||
          !VerifyRunning(std::wstring(windows) + L"\\explorer.exe", *logon, result, image, shell))
        return {};
      result.app_id = id;
    } else if (registered) {
      if (!Registered(id, result, pidl, image)) return {};
    } else {
      if (!VerifyRunning(id, *logon, result, image)) return {};
      result.app_id = id;
    }
    if (!root) return result;
    MONITORINFO info{sizeof(info)};
    DWORD current_owner = 0;
    if (GetWindowThreadProcessId(root, &current_owner) != thread || current_owner != owner ||
        !IsWindowVisible(root) || !IsWindowEnabled(root) ||
        MonitorFromWindow(root, MONITOR_DEFAULTTONULL) != monitor ||
        !GetMonitorInfoW(monitor, &info)) return {};
    // A display-bound taskbar or Start-menu launch must not silently activate
    // the app's existing window on another display. When a verified local
    // image is available, start a fresh process first so the new window can be
    // observed and placed on the requested monitor. Packaged apps without a
    // local image retain the shell activation path and are verified by their
    // AppUserModelId.
    if (PreferFreshProcess(prefer_fresh_process, bool(image)))
      DispatchImage(result, info.rcWork, CreateProcessW);
    else if (pidl) DispatchItem(result, root, monitor, pidl.get(), ShellExecuteExW);
    else if (image) DispatchImage(result, info.rcWork, CreateProcessW);
    return result;
  };

  if (!registered || id == L"Microsoft.Windows.Explorer") return work();
  Apartment apartment;
  if (SUCCEEDED(apartment.hr)) return work();
  if (apartment.hr != RPC_E_CHANGED_MODE) return {};
  std::optional<Result> result;
  std::thread sta([&] {
    try {
      Apartment local;
      if (SUCCEEDED(local.hr)) result = work();
    } catch (...) {
      result.reset();
    }
  });
  sta.join();
  return result;
}

}  // namespace detail

// Never dispatches or changes an existing window. Open always resolves afresh.
inline std::optional<Result> Resolve(const std::wstring& app_id) noexcept try {
  return detail::Lookup(app_id, nullptr, nullptr);
} catch (...) {
  return {};
}

inline Result Open(HWND trusted_taskbar_or_start_root, HMONITOR monitor,
                   const std::wstring& app_id) noexcept try {
  if (!trusted_taskbar_or_start_root || !monitor) return {};
  return detail::Lookup(app_id, trusted_taskbar_or_start_root, monitor, true)
      .value_or(Result{});
} catch (...) {
  return {};
}

}  // namespace crossdesk::shell_launch
#endif
