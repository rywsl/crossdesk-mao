// SPDX-License-Identifier: GPL-3.0-only
#include "../src/platform/windows/input/mouse/shell_launch.h"
#include <iostream>

using namespace crossdesk::shell_launch;

static bool Unattributed(const Result& result) {
  return !result.pid && !result.created.dwLowDateTime && !result.created.dwHighDateTime;
}

static bool LocalAliases() {
  std::wstring path(32768, 0), alias(32768, 0), first, second;
  const auto count = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (!count || count >= path.size()) return false;
  path.resize(count);
  auto image = detail::LocalImage(path, first);
  if (!image) return false;
  // On a volume without 8.3 names this can simply return the original path.
  const auto size = GetShortPathNameW(path.c_str(), alias.data(), static_cast<DWORD>(alias.size()));
  if (!size || size >= alias.size()) return false;
  alias.resize(size);
  auto other = detail::LocalImage(alias, second);
  return other && detail::SamePath(first, second);
}

int wmain(int argc, wchar_t** argv) {
  if (argc >= 2 && (std::wstring(argv[1]) == L"--resolve" ||
                    std::wstring(argv[1]) == L"--resolve-mta")) {
    if (argc > 3) return 20;
    const std::wstring id = argc == 3 ? argv[2] : L"Microsoft.WindowsCalculator_8wekyb3d8bbwe!App";
    const bool mta = std::wstring(argv[1]) == L"--resolve-mta";
    if (mta && FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 23;
    const auto resolved = Resolve(id);
    if (mta) CoUninitialize();
    if (!resolved || resolved->dispatched || !Unattributed(*resolved) ||
        !detail::SamePath(resolved->app_id, id)) return 21;
    if (detail::ImageSyntax(id)) {
      std::wstring canonical;
      if (!detail::LocalImage(id, canonical) || !detail::SamePath(resolved->image_path, canonical))
        return 24;
    }
    std::cout << "Resolved without dispatch. Local image verified: "
              << !resolved->image_path.empty() << '\n';
    return 0;
  }
  if (argc != 1) return 22;
  if (!detail::ValidId(L"Microsoft.WindowsCalculator_8wekyb3d8bbwe!App") ||
      !detail::ValidId(L"Microsoft.Windows.Explorer") || !detail::ValidId(L"MSEdge") ||
      detail::ValidId(std::wstring(129, L'x')) ||
      !detail::ImageSyntax(L"C:\\Program Files\\Example\\binary.EXE")) return 1;
  if (!detail::PreferFreshProcess(true, true) || detail::PreferFreshProcess(true, false) ||
      detail::PreferFreshProcess(false, true)) return 14;
  for (const wchar_t* value : {L"", L"Appid: test", L"test --arguments",
       L"shell:AppsFolder\\test", L"https://example.org", L"\\\\server\\tool.exe",
       L"\\\\?\\C:\\dir\\tool.exe", L"C:app.exe", L"dir\\app.exe", L"..\\file.exe",
       L"C:\\tool.cmd", L"C:\\tool.lnk", L"C:\\app.exe --flag", L"C:\\app.exe:other.exe",
       L"C:\\app.exe --arg.exe", L"C:\\app.ExE file.exe",
       L"C:\\dir\\..\\app.exe", L"C:\\dir.\\app.exe", L"C:\\%temp%\\app.exe",
       L"\"C:\\app.exe\"", L"C:\\app.exe\" arg \"test.exe", L"C:\\dir\\\rapp.exe"}) {
    if (detail::ValidId(value) || detail::ImageSyntax(value) || Resolve(value)) return 2;
  }
  if (detail::ValidId(std::wstring(L"abc\0def", 7)) ||
      detail::ImageSyntax(std::wstring(L"C:\\a\0b.exe", 10))) return 3;
  if (Resolve(L"CrossDesk.NoSuchRegisteredApplication_0000000000000!App") ||
      Resolve(L"C:\\CrossDesk.NoSuchRunningImage.exe")) return 4;

  const auto root = reinterpret_cast<HWND>(1);
  const auto monitor = reinterpret_cast<HMONITOR>(2);
  ITEMIDLIST_ABSOLUTE pidl{};
  unsigned calls = 0;
  Result result;
  auto fake = [&](SHELLEXECUTEINFOW* request) {
    ++calls;
    const DWORD required = SEE_MASK_IDLIST | SEE_MASK_HMONITOR | SEE_MASK_NOCLOSEPROCESS |
                           SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    return request->hwnd == root && request->hMonitor == monitor && request->lpIDList == &pidl &&
           request->fMask == required && request->nShow == SW_SHOWNOACTIVATE &&
           !request->lpFile && !request->lpParameters && !std::wcscmp(request->lpVerb, L"open");
  };
  detail::DispatchItem(result, root, monitor, &pidl, fake);
  if (calls != 1 || !result.dispatched || !Unattributed(result)) return 5;
  result = {};
  detail::DispatchItem(result, root, monitor, &pidl, [&](SHELLEXECUTEINFOW*) {
    ++calls;
    return FALSE;
  });
  if (calls != 2 || result.dispatched || !Unattributed(result)) return 6;
  if (Open(nullptr, monitor, L"test").dispatched || Open(root, nullptr, L"test").dispatched) return 7;
  result.image_path = L"C:\\Program Files\\Example\\binary.EXE";
  result.app_id = L"Never pass this to the command line";
  const RECT work{-1920, 40, 0, 1080};
  auto create = [&](LPCWSTR path, LPWSTR command, LPSECURITY_ATTRIBUTES security,
                    LPSECURITY_ATTRIBUTES thread, BOOL inherit, DWORD flags, LPVOID env,
                    LPCWSTR dir, LPSTARTUPINFOW startup, LPPROCESS_INFORMATION info) {
    ++calls;
    info->dwProcessId = 123;
    return path == result.image_path && command == L"\"" + result.image_path + L"\"" &&
           !security && !thread && !inherit && !flags && !env &&
           std::wstring(dir) == L"C:\\Program Files\\Example\\" &&
           startup->dwFlags == (STARTF_USESHOWWINDOW | STARTF_USEPOSITION) &&
           startup->wShowWindow == SW_SHOWNOACTIVATE &&
           static_cast<LONG>(startup->dwX) == work.left &&
           static_cast<LONG>(startup->dwY) == work.top;
  };
  detail::DispatchImage(result, work, create);
  if (calls != 3 || !result.dispatched || !Unattributed(result)) return 8;
  if (!LocalAliases()) return 9;

  // Mock successful launches using handles to this test process only.
  FILETIME created{}, exited{}, kernel{}, user{};
  if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return 10;
  auto handle = [] { return OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                        GetCurrentProcessId()); };
  auto identified = [&] {
    return result.dispatched && result.pid == GetCurrentProcessId() &&
           !CompareFileTime(&result.created, &created);
  };
  detail::DispatchItem(result, root, monitor, &pidl, [&](SHELLEXECUTEINFOW* request) {
    request->hProcess = handle();
    return fake(request);
  });
  if (calls != 4 || !identified()) return 11;
  result.pid = 0;
  result.created = {};
  detail::DispatchImage(result, work, [&](LPCWSTR path, LPWSTR command,
        LPSECURITY_ATTRIBUTES security, LPSECURITY_ATTRIBUTES thread, BOOL inherit,
        DWORD flags, LPVOID env, LPCWSTR dir, LPSTARTUPINFOW startup, LPPROCESS_INFORMATION info) {
    if (!create(path, command, security, thread, inherit, flags, env, dir, startup, info))
      return false;
    info->hProcess = handle();
    info->dwProcessId = GetCurrentProcessId();
    return true;
  });
  if (calls != 5 || !identified()) return 12;
  detail::DispatchItem(result, root, monitor, &pidl, fake);
  if (calls != 6 || !result.dispatched || !Unattributed(result)) return 13;
  std::cout << "PASS shell identifier validation and single dispatch\n";
  return 0;
}
