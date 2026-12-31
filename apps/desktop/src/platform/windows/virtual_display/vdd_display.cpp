/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-17
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "vdd_display.h"

#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "rd_log.h"
#include "../screen_capturer/display_presence.h"
#include "../screen_capturer/display_resolution_win.h"
#include <video_frame_rates.h>

namespace crossdesk {
namespace {

std::atomic<int> target_frame_rate{60};
constexpr wchar_t kCrossDeskKey[] = L"SOFTWARE\\CrossDesk";

std::string Narrow(const std::wstring& value) {
  if (value.empty()) return {};
  const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(),
                                       static_cast<int>(value.size()), nullptr,
                                       0, nullptr, nullptr);
  std::string result(static_cast<size_t>((std::max)(size, 0)), '\0');
  if (size > 0) {
    WideCharToMultiByte(CP_UTF8, 0, value.data(),
                        static_cast<int>(value.size()), result.data(), size,
                        nullptr, nullptr);
  }
  return result;
}

void SetError(std::string* error, const std::string& message) {
  if (error != nullptr) *error = message;
}

}  // namespace

// Resolve the target adapter even in a clone group where the GDI source
// belongs to a physical GPU.
std::wstring DisplayAdapterInstanceId(const DISPLAYCONFIG_PATH_TARGET_INFO& target) {
  DISPLAYCONFIG_ADAPTER_NAME adapter{};
  adapter.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, sizeof(adapter), target.adapterId, 0};
  if (DisplayConfigGetDeviceInfo(&adapter.header) != ERROR_SUCCESS) return {};
  wchar_t instance[MAX_DEVICE_ID_LEN]{};
  DEVPROPTYPE type;
  ULONG bytes = sizeof(instance);
  if (CM_Get_Device_Interface_PropertyW(adapter.adapterDevicePath, &DEVPKEY_Device_InstanceId,
          &type, reinterpret_cast<BYTE*>(instance), &bytes, 0) != CR_SUCCESS ||
      type != DEVPROP_TYPE_STRING) return {};
  return instance;
}

std::wstring VddInstance(const DISPLAYCONFIG_PATH_TARGET_INFO& target) {
  auto instance = DisplayAdapterInstanceId(target);
  DEVINST node;
  if (instance.empty() ||
      CM_Locate_DevNodeW(&node, instance.data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return {};
  wchar_t ids[MAX_DEVICE_ID_LEN * 2 + 2]{};
  ULONG bytes = sizeof(ids) - 2 * sizeof(wchar_t);
  if (CM_Get_DevNode_Registry_PropertyW(node, CM_DRP_HARDWAREID, nullptr,
          ids, &bytes, 0) != CR_SUCCESS) return {};
  for (const wchar_t* id = ids; *id; id += wcslen(id) + 1) {
    if (IsVddHardwareId(id)) return instance;
  }
  return {};
}

namespace {

bool IsVddAdapter(const DISPLAY_DEVICEW& adapter) {
  constexpr wchar_t prefix[] = L"SWD\\CrossDeskVDD\\";
  return IsVddHardwareId(adapter.DeviceID) ||
         _wcsnicmp(adapter.DeviceID, prefix, std::size(prefix) - 1) == 0 ||
         (_wcsicmp(adapter.DeviceString, L"Virtual Display Driver") == 0 &&
          _wcsnicmp(adapter.DeviceID, L"ROOT\\DISPLAY\\", 13) == 0);
}

std::vector<std::wstring> VddSources(const wchar_t* expected = nullptr,
                                     bool include_inactive = false) {
  std::vector<std::wstring> sources;
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  const UINT32 query_flags = (include_inactive ? QDC_ALL_PATHS : QDC_ONLY_ACTIVE_PATHS) |
      QDC_VIRTUAL_MODE_AWARE;
  if (ReadWindowsDisplayConfig(query_flags, paths, modes)) {
    // Enumerating the primary output first is not a stable connector order.
    if (expected) std::sort(paths.begin(), paths.end(), [](const auto& a, const auto& b) {
      return a.targetInfo.id < b.targetInfo.id;
    });
    for (const auto& path : paths) {
      // An IDD target can be present in CCD while Windows is still deciding
      // whether its path belongs to the active desktop.  Treating that
      // transitional target as attached makes the broker return before GDI,
      // DXGI and the desktop compositor can capture it.
      if ((!include_inactive && !(path.flags & DISPLAYCONFIG_PATH_ACTIVE)) ||
          !path.targetInfo.targetAvailable)
        continue;
      const auto instance = VddInstance(path.targetInfo);
      if (instance.empty() || (expected && _wcsicmp(instance.c_str(), expected))) continue;
      DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
      name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name),
                     path.sourceInfo.adapterId, path.sourceInfo.id};
      if (DisplayConfigGetDeviceInfo(&name.header) == ERROR_SUCCESS)
        sources.emplace_back(name.viewGdiDeviceName);
    }
    if (!sources.empty() || expected) return sources;
  }
  // A secure desktop can deny CCD queries while GDI still sees the adapter.
  for (DWORD i = 0;; ++i) {
    DISPLAY_DEVICEW adapter{sizeof(adapter)};
    if (!EnumDisplayDevicesW(nullptr, i, &adapter, 0)) break;
    if ((adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) && IsVddAdapter(adapter) &&
        (!expected || _wcsicmp(adapter.DeviceID, expected) == 0))
      sources.emplace_back(adapter.DeviceName);
  }
  return sources;
}

// Waits until |predicate| holds or the deadline passes.
template <typename Predicate>
bool WaitUntil(DWORD timeout_ms, Predicate predicate) {
  const ULONGLONG start = GetTickCount64();
  const ULONGLONG deadline = start + timeout_ms;
  while (true) {
    if (predicate()) return true;
    const ULONGLONG now = GetTickCount64();
    if (now >= deadline) return false;
    const ULONGLONG interval = now - start < 500 ? 25 : 150;
    Sleep(static_cast<DWORD>((std::min)(interval, deadline - now)));
  }
}

std::vector<VirtualDisplayMode> EnumerateModes(const std::wstring& device) {
  std::vector<VirtualDisplayMode> modes;
  for (DWORD index = 0;; ++index) {
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsExW(device.c_str(), index, &mode, 0)) break;
    if (mode.dmBitsPerPel != 32) continue;
    const VirtualDisplayMode candidate{static_cast<int>(mode.dmPelsWidth),
                                       static_cast<int>(mode.dmPelsHeight)};
    if (std::find(modes.begin(), modes.end(), candidate) == modes.end()) {
      modes.push_back(candidate);
    }
  }
  return modes;
}

bool ValidDisplayMode(VirtualDisplayMode mode) {
  return mode.width > 0 && mode.height > 0 && mode.width <= 16384 &&
         mode.height <= 16384;
}

// These undocumented CCD packets use steps relative to each source's
// recommended DPI. The minimum step is 100%, even if the recommendations
// differ. Ignore unsupported/custom scales rather than changing global DPI.
constexpr int kScalePercent[] = {100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450, 500};
constexpr auto kGetSourceScale = static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-3);
constexpr auto kSetSourceScale = static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-4);

struct SourceScale {
  DISPLAYCONFIG_DEVICE_INFO_HEADER header;
  LONG minimum, current, maximum;

  int Percent() const { return kScalePercent[current - minimum]; }
};

std::optional<SourceScale> ReadSourceScale(const DISPLAYCONFIG_PATH_SOURCE_INFO& source) {
  SourceScale scale{};
  scale.header = {kGetSourceScale, sizeof(scale), source.adapterId, source.id};
  constexpr int64_t count = std::size(kScalePercent);
  if (DisplayConfigGetDeviceInfo(&scale.header) != ERROR_SUCCESS ||
      scale.minimum > 0 || scale.maximum < 0 || scale.current < scale.minimum ||
      scale.current > scale.maximum ||
      static_cast<int64_t>(scale.maximum) - scale.minimum >= count)
    return std::nullopt;
  return scale;
}

int SetSourceScale(const SourceScale& scale, int percent) {
  const auto it = std::find(std::begin(kScalePercent), std::end(kScalePercent), percent);
  if (it == std::end(kScalePercent)) return 0;
  const LONG step = scale.minimum + static_cast<LONG>(it - kScalePercent);
  const LONG desired = (std::min)(step, scale.maximum);
  if (desired == scale.current) return 0;
  struct {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    LONG relative;
  } request{{kSetSourceScale, sizeof(request), scale.header.adapterId, scale.header.id}, desired};
  const LONG result = DisplayConfigSetDeviceInfo(&request.header);
  if (result != ERROR_SUCCESS) {
    LOG_WARN("VDD: could not set display scale to {}%, error={}", percent, result);
    return 0;
  }
  const int applied = kScalePercent[desired - scale.minimum];
  LOG_INFO("VDD: changed display scale from {}% to {}%", scale.Percent(), applied);
  return applied;
}

// One atomic registry value keeps the mode and its observation time together.
// HKCU works for a normal GUI; HKLM makes the same record available before
// login to the SYSTEM host. Pick the newest, not an arbitrarily preferred hive.
struct RememberedDisplayMode {
  VirtualDisplayMode mode;
  ULONGLONG observed_at = 0;
  int scale_percent = 0;
  DWORD reserved = 0;
};
constexpr wchar_t kRememberedModeValue[] = L"LastAttachedDisplayModeV3";
std::mutex remembered_mode_mutex;
RememberedDisplayMode last_observed_mode;

RememberedDisplayMode ReadRememberedMode(HKEY root) {
  RememberedDisplayMode saved;
  DWORD size = sizeof(saved);
  if (RegGetValueW(root, kCrossDeskKey, kRememberedModeValue,
                   RRF_RT_REG_BINARY | RRF_SUBKEY_WOW6464KEY, nullptr, &saved,
                   &size) == ERROR_SUCCESS && size == sizeof(saved) &&
      ValidDisplayMode(saved.mode)) return saved;
  // V2 ended after the timestamp. Its resolution is still useful before
  // the first physical display observation after an upgrade.
  saved = {};
  constexpr DWORD v2_size = offsetof(RememberedDisplayMode, scale_percent);
  size = v2_size;
  if (RegGetValueW(root, kCrossDeskKey, L"LastAttachedDisplayModeV2",
                   RRF_RT_REG_BINARY | RRF_SUBKEY_WOW6464KEY, nullptr, &saved,
                   &size) == ERROR_SUCCESS && size == v2_size &&
      ValidDisplayMode(saved.mode)) return saved;
  // Migrate the packed value written by earlier versions.
  DWORD packed = 0;
  size = sizeof(packed);
  if (RegGetValueW(root, kCrossDeskKey, L"LastAttachedDisplayMode",
                   RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY, nullptr, &packed,
                   &size) == ERROR_SUCCESS) {
    VirtualDisplayMode mode{static_cast<int>(packed >> 16),
                            static_cast<int>(packed & 0xffff)};
    if (ValidDisplayMode(mode)) return {mode, 0};
  }
  return {};
}

void SaveRememberedMode(HKEY root, const RememberedDisplayMode& record) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(root, kCrossDeskKey, 0, nullptr, 0,
                      KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key,
                      nullptr) != ERROR_SUCCESS) return;
  RegSetValueExW(key, kRememberedModeValue, 0, REG_BINARY,
                 reinterpret_cast<const BYTE*>(&record), sizeof(record));
  RegCloseKey(key);
}

struct PhysicalDisplayTarget {
  std::wstring device;
  std::wstring monitor_path;
  DISPLAYCONFIG_PATH_TARGET_INFO target;
  DISPLAYCONFIG_PATH_SOURCE_INFO source;
  bool cloned = false;
};

bool IsClonedSource(const std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
                    const DISPLAYCONFIG_PATH_SOURCE_INFO& source) {
  return std::count_if(paths.begin(), paths.end(), [&](const auto& path) {
    return (path.flags & DISPLAYCONFIG_PATH_ACTIVE) && path.sourceInfo.id == source.id &&
           path.sourceInfo.adapterId.LowPart == source.adapterId.LowPart &&
           path.sourceInfo.adapterId.HighPart == source.adapterId.HighPart;
  }) > 1;
}

std::vector<PhysicalDisplayTarget> ActivePhysicalDisplays(bool* queried) {
  *queried = false;
  for (int attempt = 0; attempt < 4; ++attempt) {
    UINT32 path_count = 0, mode_count = 0;
    constexpr UINT32 flags = QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE;
    if (GetDisplayConfigBufferSizes(flags, &path_count, &mode_count) != ERROR_SUCCESS) break;
    // Once CCD is accessible, a racing/failed topology query is inconclusive.
    // Do not fall back to stale EnumDisplayDevices children in that window.
    *queried = true;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths((std::max)(path_count, 1u));
    std::vector<DISPLAYCONFIG_MODE_INFO> modes((std::max)(mode_count, 1u));
    const LONG result = QueryDisplayConfig(flags, &path_count,
        paths.data(), &mode_count, modes.data(), nullptr);
    if (result == ERROR_INSUFFICIENT_BUFFER) continue;
    if (result != ERROR_SUCCESS) break;
    paths.resize(path_count);
    std::vector<PhysicalDisplayTarget> displays;
    for (const auto& path : paths) {
      if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE) ||
          !path.targetInfo.targetAvailable ||
          path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED ||
          path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL ||
          IsVddDisplayTarget(path.targetInfo))
        continue;
      DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
      target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(target),
                       path.targetInfo.adapterId, path.targetInfo.id};
      if (DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS ||
          !HasDisplayTargetIdentity(target)) continue;
      DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
      source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                       path.sourceInfo.adapterId, path.sourceInfo.id};
      if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) continue;
      displays.push_back({source.viewGdiDeviceName, target.monitorDevicePath,
                          path.targetInfo, path.sourceInfo, IsClonedSource(paths, path.sourceInfo)});
    }
    return displays;
  }
  return {};
}

}  // namespace

VirtualDisplayMode QueryAttachedPhysicalDisplayMode(std::wstring* device_name, int* scale_percent) {
  if (device_name) device_name->clear();
  if (scale_percent) *scale_percent = 0;
  VirtualDisplayMode attached;
  // RDP creates a display mode for that client, not the console's next boot.
  if (!GetSystemMetrics(SM_REMOTESESSION)) {
    bool queried = false;
    const auto sources = ActivePhysicalDisplays(&queried);
    for (DWORD index = 0;; ++index) {
      DISPLAY_DEVICEW adapter{sizeof(adapter)};
      if (!EnumDisplayDevicesW(nullptr, index, &adapter, 0)) break;
      if (!(adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
          (adapter.StateFlags & (DISPLAY_DEVICE_MIRRORING_DRIVER |
                                 DISPLAY_DEVICE_REMOTE)) ||
          IsVddAdapter(adapter)) continue;
      // A converter can retain an active EnumDisplayDevices monitor after its
      // real target disappears. Require the corresponding available CCD path
      // when CCD is accessible; an IDD path must not validate a phantom GPU.
      const auto display = std::find_if(sources.begin(), sources.end(),
          [&](const PhysicalDisplayTarget& source) {
            return _wcsicmp(source.device.c_str(), adapter.DeviceName) == 0;
          });
      if (queried && display == sources.end()) continue;
      bool present = false;
      for (DWORD child = 0; !present; ++child) {
        DISPLAY_DEVICEW monitor{sizeof(monitor)};
        if (!EnumDisplayDevicesW(adapter.DeviceName, child, &monitor, 0)) break;
        present = (monitor.StateFlags & DISPLAY_DEVICE_ACTIVE) != 0 &&
                  monitor.DeviceID[0] != L'\0' &&
                  !ContainsCaseInsensitive(monitor.DeviceID, L"Default_Monitor");
      }
      DEVMODEW mode{};
      mode.dmSize = sizeof(mode);
      if (!present || !EnumDisplaySettingsExW(adapter.DeviceName, ENUM_CURRENT_SETTINGS, &mode, 0))
        continue;
      const VirtualDisplayMode current{static_cast<int>(mode.dmPelsWidth),
                                       static_cast<int>(mode.dmPelsHeight)};
      if (!ValidDisplayMode(current)) continue;
      if (!ValidDisplayMode(attached) ||
          (adapter.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE)) {
        attached = current;
        if (device_name) *device_name = adapter.DeviceName;
        if (scale_percent && display != sources.end()) {
          const auto scale = ReadSourceScale(display->source);
          *scale_percent = scale ? scale->Percent() : 0;
        }
      }
      if (adapter.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) break;
    }
  }
  return attached;
}

bool RestoreAttachedPhysicalDisplayModes(std::string* error) {
  if (GetSystemMetrics(SM_REMOTESESSION) || !FindVddDisplayDeviceName(true).empty()) {
    SetError(error, "physical_display_topology_not_ready");
    return false;
  }
  bool queried = false;
  const auto displays = ActivePhysicalDisplays(&queried);
  if (displays.empty()) {
    SetError(error, "physical_display_not_ready");
    return false;
  }
  bool restored = true;
  for (const auto& display : displays) {
    // One source mode affects every cloned target. Do not force a native 4K
    // mode onto another real/third-party screen sharing a 1080p clone source.
    if (display.cloned) {
      LOG_INFO("Physical display '{}': keeping the shared clone mode", Narrow(display.device));
      continue;
    }
    DISPLAYCONFIG_TARGET_PREFERRED_MODE preferred{};
    preferred.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_PREFERRED_MODE,
        sizeof(preferred), display.target.adapterId, display.target.id};
    const LONG preferred_error = DisplayConfigGetDeviceInfo(&preferred.header);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (preferred_error != ERROR_SUCCESS ||
        !ValidDisplayMode({static_cast<int>(preferred.width), static_cast<int>(preferred.height)}) ||
        !EnumDisplaySettingsExW(display.device.c_str(), ENUM_CURRENT_SETTINGS, &mode, 0)) {
      SetError(error, "physical_display_preferred_mode_unavailable:" + std::to_string(preferred_error));
      restored = false;
      continue;
    }
    DWORD width = preferred.width, height = preferred.height;
    if (mode.dmDisplayOrientation == DMDO_90 || mode.dmDisplayOrientation == DMDO_270)
      std::swap(width, height);
    if (mode.dmPelsWidth == width && mode.dmPelsHeight == height) continue;
    const DWORD old_width = mode.dmPelsWidth, old_height = mode.dmPelsHeight;
    mode.dmPelsWidth = width;
    mode.dmPelsHeight = height;
    // Do not reuse the phantom's timing, change the primary screen/position,
    // or write this temporary recovery into the user's persistent settings.
    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL | DM_DISPLAYORIENTATION;
    LONG result = ChangeDisplaySettingsExW(display.device.c_str(), &mode, nullptr, CDS_TEST, nullptr);
    if (result == DISP_CHANGE_SUCCESSFUL) {
      // Display numbers may be recycled during hotplug. Validate the target
      // identity again after CDS_TEST before changing this source's mode.
      const auto current = ActivePhysicalDisplays(&queried);
      const bool same_target = std::any_of(current.begin(), current.end(),
          [&](const PhysicalDisplayTarget& target) {
            return !target.cloned && target.device == display.device &&
                target.monitor_path == display.monitor_path &&
                target.target.id == display.target.id &&
                target.target.adapterId.LowPart == display.target.adapterId.LowPart &&
                target.target.adapterId.HighPart == display.target.adapterId.HighPart;
          });
      if (!same_target || !FindVddDisplayDeviceName(true).empty()) {
        SetError(error, "physical_display_changed_during_restore");
        restored = false;
        continue;
      }
      result = ChangeDisplaySettingsExW(display.device.c_str(), &mode, nullptr, 0, nullptr);
    }
    if (result != DISP_CHANGE_SUCCESSFUL) {
      SetError(error, "physical_display_mode_change_failed:" + std::to_string(result));
      restored = false;
      continue;
    }
    DEVMODEW applied{};
    applied.dmSize = sizeof(applied);
    if (!EnumDisplaySettingsExW(display.device.c_str(), ENUM_CURRENT_SETTINGS, &applied, 0) ||
        applied.dmPelsWidth != width || applied.dmPelsHeight != height) {
      SetError(error, "physical_display_mode_not_applied");
      restored = false;
      continue;
    }
    LOG_INFO("Physical display '{}' restored from {}x{} to preferred {}x{}",
             Narrow(display.device), old_width, old_height, width, height);
  }
  return restored;
}

VirtualDisplaySettings ResolveVirtualDisplaySettings(bool remember_attached) {
  std::lock_guard lock(remembered_mode_mutex);
  RememberedDisplayMode saved = last_observed_mode;
  for (HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
    const auto record = ReadRememberedMode(root);
    if (ValidDisplayMode(record.mode) &&
        (!ValidDisplayMode(saved.mode) || record.observed_at > saved.observed_at))
      saved = record;
  }
  // A reattached physical screen may temporarily clone the fallback monitor.
  // Do not let that temporary desktop mode replace the original observation.
  int scale_percent = 0;
  const auto attached = remember_attached && FindVddDisplayDeviceName(true).empty()
                            ? QueryAttachedPhysicalDisplayMode(nullptr, &scale_percent)
                            : VirtualDisplayMode{};
  if (ValidDisplayMode(attached)) {
    if (attached != saved.mode || (scale_percent && scale_percent != saved.scale_percent)) {
      FILETIME now{};
      GetSystemTimeAsFileTime(&now);
      saved = {attached, (static_cast<ULONGLONG>(now.dwHighDateTime) << 32) |
                             now.dwLowDateTime, scale_percent};
      LOG_INFO("Remembered attached display mode: {}x{}, scale={}%", attached.width,
               attached.height, scale_percent);
    }
    // Also propagate a record first observed by another process/hive. Avoid
    // repeated writes on the display probe's steady-state path.
    for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
      const auto record = ReadRememberedMode(root);
      if (record.mode != saved.mode || record.observed_at != saved.observed_at ||
          record.scale_percent != saved.scale_percent)
        SaveRememberedMode(root, saved);
    }
  }
  last_observed_mode = saved;  // Still usable when neither hive is writable.
  return ValidDisplayMode(saved.mode) ? VirtualDisplaySettings{saved.mode, saved.scale_percent}
                                      : VirtualDisplaySettings{kDefaultVirtualDisplayMode};
}

bool ReadWindowsDisplayConfig(UINT32 flags, std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
                              std::vector<DISPLAYCONFIG_MODE_INFO>& modes) {
  // Windows requires this output only for database queries, including
  // those combined with QDC_VIRTUAL_MODE_AWARE by the privacy guard.
  DISPLAYCONFIG_TOPOLOGY_ID topology{};
  auto* topology_id = (flags & QDC_DATABASE_CURRENT) ? &topology : nullptr;
  LONG result = ERROR_SUCCESS;
  for (int retry = 0; retry < 4; ++retry) {
    UINT32 p = 0, m = 0;
    result = GetDisplayConfigBufferSizes(flags, &p, &m);
    if (result != ERROR_SUCCESS) break;
    paths.resize((std::max)(p, 1u));
    modes.resize((std::max)(m, 1u));
    result = QueryDisplayConfig(flags, &p, paths.data(), &m, modes.data(), topology_id);
    if (result == ERROR_INSUFFICIENT_BUFFER) continue;
    if (result != ERROR_SUCCESS) break;
    paths.resize(p);
    modes.resize(m);
    return true;
  }
  if (topology_id)
    LOG_WARN("Privacy display: cannot read saved display layout, Windows error={}", result);
  return false;
}

bool IsVddDisplayTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& target);

std::string TopologyTargetKey(const DISPLAYCONFIG_PATH_TARGET_INFO& target) {
  return std::to_string(target.adapterId.HighPart) + ":" +
         std::to_string(target.adapterId.LowPart) + ":" + std::to_string(target.id);
}

PhysicalTopologySnapshot CapturePhysicalTopology() {
  PhysicalTopologySnapshot snapshot;
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  if (!ReadWindowsDisplayConfig(QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE, paths, modes))
    return snapshot;
  for (const auto& path : paths) {
    if (!IsVddDisplayTarget(path.targetInfo)) {
      PhysicalTopologyEntry entry{
          (path.flags & DISPLAYCONFIG_PATH_ACTIVE) != 0, path.targetInfo.refreshRate,
          path.targetInfo.scanLineOrdering};
      const UINT32 target_index = (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE)
          ? path.targetInfo.targetModeInfoIdx : path.targetInfo.modeInfoIdx;
      if (target_index < modes.size() &&
          modes[target_index].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET) {
        entry.has_target_mode = true;
        entry.target_mode = modes[target_index].targetMode;
        if (!entry.refresh_rate.Numerator && entry.target_mode.targetVideoSignalInfo.vSyncFreq.Numerator &&
            entry.target_mode.targetVideoSignalInfo.vSyncFreq.Denominator)
          entry.refresh_rate = entry.target_mode.targetVideoSignalInfo.vSyncFreq;
      }
      DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
      source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                       path.sourceInfo.adapterId, path.sourceInfo.id};
      DEVMODEW mode{};
      mode.dmSize = sizeof(mode);
      if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS &&
          EnumDisplaySettingsExW(source.viewGdiDeviceName, ENUM_CURRENT_SETTINGS, &mode, 0) &&
          mode.dmDisplayFrequency > 1) {
        entry.refresh_rate = {mode.dmDisplayFrequency, 1};
      }
      snapshot.emplace(TopologyTargetKey(path.targetInfo), entry);
    }
  }
  return snapshot;
}

bool SameRefreshRate(const DISPLAYCONFIG_RATIONAL& left,
                     const DISPLAYCONFIG_RATIONAL& right) {
  if (!left.Numerator || !left.Denominator || !right.Numerator || !right.Denominator)
    return left.Numerator == right.Numerator && left.Denominator == right.Denominator;
  return static_cast<std::uint64_t>(left.Numerator) * right.Denominator ==
         static_cast<std::uint64_t>(right.Numerator) * left.Denominator;
}

bool PhysicalTopologyMatches(const PhysicalTopologySnapshot& expected) {
  if (expected.empty()) return false;
  const auto observed = CapturePhysicalTopology();
  if (observed.empty()) return false;
  for (const auto& [key, entry] : expected) {
    const auto found = observed.find(key);
    if (found == observed.end() || found->second.active != entry.active) return false;
    if ((entry.refresh_rate.Numerator || entry.refresh_rate.Denominator) &&
        !SameRefreshRate(entry.refresh_rate, found->second.refresh_rate)) return false;
  }
  return true;
}

// A newly-created IDD target can be active in CCD while still sharing the
// source group used by the current physical topology.  DXGI then reports no
// HMONITOR for the VDD output, so the capture backend cannot expose it as an
// independent display.  Apply the target as a standalone virtual source while
// supplying every currently active path and its mode table.  SetDisplayConfig
// treats the supplied path array as the complete active topology, so passing
// only the VDD path would turn a "second screen only" layout into a new
// single-display layout.
bool TryActivateIndependentVddPath(const std::wstring& instance,
                                   const PhysicalTopologySnapshot& physical_topology,
                                   VirtualDisplayMode size,
                                   std::string* error) {
  const bool have_physical_snapshot = !physical_topology.empty();
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  // A display hotplug can leave the managed VDD target available but inactive
  // for a short interval. Query every CCD path so the inactive VDD path can be
  // promoted back to the active desktop instead of being treated as removed.
  if (!ReadWindowsDisplayConfig(QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE,
                                paths, modes)) {
    SetError(error, "vdd_topology_query_failed");
    return false;
  }
  // The complete QDC mode table can contain stale inactive entries that make
  // SetDisplayConfig reject an otherwise valid independent VDD path. Build a
  // compact active-only table in the interactive session. Physical target
  // modes are retained with their captured timing, while the VDD target gets
  // a source-only path and its requested refresh hint.
  {
    std::vector<DISPLAYCONFIG_PATH_INFO> queried_paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> queried_modes;
    if (ReadWindowsDisplayConfig(QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE,
                                 queried_paths, queried_modes)) {
      std::vector<DISPLAYCONFIG_PATH_INFO> request_paths;
      std::vector<DISPLAYCONFIG_MODE_INFO> request_modes;
      std::unordered_map<std::string, UINT32> remapped;
      const auto mode_key = [](const DISPLAYCONFIG_PATH_INFO& path, UINT32 index,
                               DISPLAYCONFIG_MODE_INFO_TYPE type) {
        return std::to_string(path.sourceInfo.adapterId.HighPart) + ":" +
               std::to_string(path.sourceInfo.adapterId.LowPart) + ":" +
               std::to_string(path.sourceInfo.id) + ":" + std::to_string(index) + ":" +
               std::to_string(type);
      };
      const auto add_mode = [&](const DISPLAYCONFIG_PATH_INFO& path, UINT32 index,
                                DISPLAYCONFIG_MODE_INFO_TYPE type,
                                const DISPLAYCONFIG_MODE_INFO* replacement) -> UINT32 {
        if (!replacement && (index == DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID ||
                             index >= queried_modes.size() || queried_modes[index].infoType != type))
          return DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID;
        const auto key = mode_key(path, index, type);
        if (!replacement) {
          const auto found = remapped.find(key);
          if (found != remapped.end()) return found->second;
        }
        DISPLAYCONFIG_MODE_INFO mode = replacement ? *replacement : queried_modes[index];
        mode.infoType = type;
        if (type == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
          mode.id = path.sourceInfo.id;
          mode.adapterId = path.sourceInfo.adapterId;
        } else if (type == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET) {
          mode.id = path.targetInfo.id;
          mode.adapterId = path.targetInfo.adapterId;
        }
        const auto result = static_cast<UINT32>(request_modes.size());
        request_modes.push_back(mode);
        if (!replacement) remapped.emplace(key, result);
        return result;
      };
      LONG request_left = 0;
      for (auto path : queried_paths) {
        const auto vdd = VddInstance(path.targetInfo);
        const bool is_target = !_wcsicmp(vdd.c_str(), instance.c_str());
        const auto physical = physical_topology.find(TopologyTargetKey(path.targetInfo));
        if (!is_target && (physical == physical_topology.end() || !physical->second.active)) continue;
        path.flags |= DISPLAYCONFIG_PATH_ACTIVE;
        const UINT32 queried_source = (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE)
            ? path.sourceInfo.sourceModeInfoIdx : path.sourceInfo.modeInfoIdx;
        UINT32 source_index = DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID;
        if (is_target) {
          DISPLAYCONFIG_MODE_INFO source{};
          source.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
          source.sourceMode.width = size.width;
          source.sourceMode.height = size.height;
          source.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
          source_index = add_mode(path, queried_source, DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE, &source);
          if (source_index == DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID) continue;
          request_modes[source_index].sourceMode.position = {request_left, 0};
        } else {
          source_index = add_mode(path, queried_source, DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE, nullptr);
          if (source_index == DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID) continue;
          const auto& source = request_modes[source_index].sourceMode;
          const auto right = static_cast<long long>(source.position.x) + source.width;
          if (right > request_left && right <= LONG_MAX) request_left = static_cast<LONG>(right);
        }
        if (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE) {
          path.sourceInfo.sourceModeInfoIdx = source_index;
          path.targetInfo.desktopModeInfoIdx = DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID;
          if (is_target) {
            path.sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
            path.targetInfo.targetModeInfoIdx = DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID;
            path.targetInfo.refreshRate = {static_cast<UINT32>(VddTargetFrameRate()), 1};
            path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
          } else {
            path.targetInfo.targetModeInfoIdx = DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID;
            if (physical != physical_topology.end()) {
              const auto& entry = physical->second;
              if (entry.refresh_rate.Numerator && entry.refresh_rate.Denominator) {
                path.targetInfo.refreshRate = entry.refresh_rate;
                path.targetInfo.scanLineOrdering = entry.scan_line_ordering;
              }
            }
          }
        } else {
          path.sourceInfo.modeInfoIdx = source_index;
          if (is_target) {
            path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
          } else {
            const auto target_index = add_mode(path, path.targetInfo.modeInfoIdx,
                                               DISPLAYCONFIG_MODE_INFO_TYPE_TARGET, nullptr);
            if (target_index == DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID) continue;
            path.targetInfo.modeInfoIdx = target_index;
          }
        }
        request_paths.push_back(path);
      }
      if (!physical_topology.empty() && !request_paths.empty() && !request_modes.empty()) {
        const auto result = SetDisplayConfig(
            static_cast<UINT32>(request_paths.size()), request_paths.data(),
            static_cast<UINT32>(request_modes.size()), request_modes.data(),
            SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_APPLY | SDC_VIRTUAL_MODE_AWARE);
        if (result == ERROR_SUCCESS) {
          if (PhysicalTopologyMatches(physical_topology)) return true;
          LOG_WARN("VDD: compact topology changed the physical display timing, rejecting it");
        }
      }
    }
  }
  LONG virtual_left = 0;
  for (const auto& path : paths) {
    if (!VddInstance(path.targetInfo).empty() ||
        !(path.flags & DISPLAYCONFIG_PATH_ACTIVE)) continue;
    const UINT32 index = path.sourceInfo.sourceModeInfoIdx;
    if (!(path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE) ||
        index >= modes.size() || modes[index].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)
      continue;
    const auto& mode = modes[index].sourceMode;
    const auto right = static_cast<long long>(mode.position.x) + mode.width;
    if (right > virtual_left && right <= LONG_MAX) virtual_left = static_cast<LONG>(right);
  }
  bool vdd_found = false;
  for (auto& path : paths) {
    const auto vdd = VddInstance(path.targetInfo);
    if (!vdd.empty()) {
      if (_wcsicmp(vdd.c_str(), instance.c_str()) == 0) {
        vdd_found = true;
        path.flags |= DISPLAYCONFIG_PATH_ACTIVE;
        DISPLAYCONFIG_MODE_INFO source{};
        source.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
        source.id = path.sourceInfo.id;
        source.adapterId = path.sourceInfo.adapterId;
        source.sourceMode.width = size.width;
        source.sourceMode.height = size.height;
        source.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
        source.sourceMode.position = {virtual_left, 0};
        auto existing_source = std::find_if(modes.begin(), modes.end(), [&](const auto& mode) {
          return mode.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE &&
                 mode.id == source.id && mode.adapterId.HighPart == source.adapterId.HighPart &&
                 mode.adapterId.LowPart == source.adapterId.LowPart;
        });
        UINT32 source_index = 0;
        if (existing_source == modes.end()) {
          source_index = static_cast<UINT32>(modes.size());
          modes.push_back(source);
        } else {
          source_index = static_cast<UINT32>(std::distance(modes.begin(), existing_source));
          existing_source->sourceMode = source.sourceMode;
        }
        if (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE) {
          // An invalid clone group explicitly says that this path is independent.
          // Supply a fresh source mode so it does not reuse the physical clone
          // group's source image.
          path.sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
          path.sourceInfo.sourceModeInfoIdx = source_index;
          path.targetInfo.desktopModeInfoIdx = DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID;
          path.targetInfo.targetModeInfoIdx = DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID;
          path.targetInfo.refreshRate = {
              static_cast<UINT32>(VddTargetFrameRate()), 1};
          path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
        } else {
          path.sourceInfo.modeInfoIdx = source_index;
          path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        }
      }
      continue;
    }
    if (have_physical_snapshot) {
      const auto found = physical_topology.find(TopologyTargetKey(path.targetInfo));
      // Replay the physical active set captured before SwDeviceCreate. A
      // connector that appeared during provisioning is left at its current
      // Windows state and will still enter MAO's exclusion table as new.
      if (found != physical_topology.end()) {
        if (found->second.active) path.flags |= DISPLAYCONFIG_PATH_ACTIVE;
        else path.flags &= ~DISPLAYCONFIG_PATH_ACTIVE;
        // QDC_ONLY_ACTIVE_PATHS can expose a physical target with a
        // driver-selected fallback refresh after the VDD arrives. Replay the
        // pre-create physical timing so adding a virtual display cannot
        // silently lower the users monitor refresh rate.
        if (found->second.refresh_rate.Numerator != 0 &&
            found->second.refresh_rate.Denominator != 0) {
          path.targetInfo.refreshRate = found->second.refresh_rate;
          path.targetInfo.scanLineOrdering = found->second.scan_line_ordering;
        }
        if (found->second.has_target_mode) {
          const UINT32 target_index = (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE)
              ? path.targetInfo.targetModeInfoIdx : path.targetInfo.modeInfoIdx;
          if (target_index < modes.size() &&
              modes[target_index].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET) {
            modes[target_index].targetMode = found->second.target_mode;
            if (found->second.refresh_rate.Numerator != 0 &&
                found->second.refresh_rate.Denominator != 0)
              modes[target_index].targetMode.targetVideoSignalInfo.vSyncFreq =
                  found->second.refresh_rate;
          }
        }
      }
      // The active path query can carry a target mode for a path whose source
      // mode is intentionally absent. SetDisplayConfig rejects a target-only
      // supplied path, so let best-mode logic regenerate the pair together.
      if (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE) {
        if (path.sourceInfo.sourceModeInfoIdx == DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID) {
          path.sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
          path.targetInfo.desktopModeInfoIdx = DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID;
          path.targetInfo.targetModeInfoIdx = DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID;
        }
      } else if (path.sourceInfo.modeInfoIdx == DISPLAYCONFIG_PATH_MODE_IDX_INVALID) {
        path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
      }
    }
  }
  if (!vdd_found) {
    SetError(error, "vdd_active_path_not_found");
    return false;
  }
  std::vector<DISPLAYCONFIG_PATH_INFO> active_paths;
  active_paths.reserve(paths.size());
  for (const auto& path : paths)
    if (path.flags & DISPLAYCONFIG_PATH_ACTIVE) active_paths.push_back(path);
  if (active_paths.empty()) {
    SetError(error, "vdd_no_active_paths");
    return false;
  }
  LOG_INFO("VDD: applying independent topology, all_paths={}, active_paths={}, modes={}, physical_snapshot={}, virtual_left={}",
           paths.size(), active_paths.size(), modes.size(), physical_topology.size(), virtual_left);
  const auto apply = [&](UINT32 extra_flags) {
    return SetDisplayConfig(
        static_cast<UINT32>(active_paths.size()), active_paths.data(),
        static_cast<UINT32>(modes.size()), modes.data(),
        SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_APPLY | SDC_VIRTUAL_MODE_AWARE | extra_flags);
  };
  LONG result = apply(0);
  if (result == ERROR_BAD_CONFIGURATION || result == ERROR_INVALID_PARAMETER ||
      result == ERROR_GEN_FAILURE) {
    // Retry without the IDD refresh-rate hint while keeping the complete
    // supplied topology before considering the guarded compatibility fallback.
    for (auto& path : active_paths) {
      if (_wcsicmp(VddInstance(path.targetInfo).c_str(), instance.c_str()) != 0) continue;
      path.targetInfo.refreshRate = {};
      path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_UNSPECIFIED;
      break;
    }
    result = apply(0);
    if (result == ERROR_BAD_CONFIGURATION || result == ERROR_INVALID_PARAMETER ||
        result == ERROR_GEN_FAILURE) {
      // Some IDD drivers reject the complete supplied table unless Windows is
      // allowed to fill driver-owned fields. This fallback is safe only when
      // the user's pre-create physical topology is unchanged afterwards.
      if (!physical_topology.empty()) {
        result = apply(SDC_ALLOW_CHANGES);
        if (result == ERROR_SUCCESS && !PhysicalTopologyMatches(physical_topology)) {
          LOG_WARN("VDD: SDC_ALLOW_CHANGES changed the physical display timing, rejecting it");
          result = ERROR_INVALID_PARAMETER;
        }
      }
    }
  }
  if (result != ERROR_SUCCESS) {
    LOG_WARN("VDD: independent topology rejected by SetDisplayConfig, error={}", result);
    SetError(error, "vdd_independent_path_failed:" + std::to_string(result));
    return false;
  }

  std::vector<DISPLAYCONFIG_PATH_INFO> verified_paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> verified_modes;
  if (!ReadWindowsDisplayConfig(QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE,
                                verified_paths, verified_modes)) {
    SetError(error, "vdd_topology_verify_failed");
    return false;
  }
  bool verified_vdd = false;
  PhysicalTopologySnapshot verified_physical;
  for (const auto& path : verified_paths) {
    const auto vdd = VddInstance(path.targetInfo);
    if (!vdd.empty()) {
      if (_wcsicmp(vdd.c_str(), instance.c_str()) == 0) {
        const bool independent = (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE)
            ? path.sourceInfo.cloneGroupId == DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID &&
              path.sourceInfo.sourceModeInfoIdx != DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID
            : path.sourceInfo.modeInfoIdx != DISPLAYCONFIG_PATH_MODE_IDX_INVALID &&
              path.targetInfo.modeInfoIdx == DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        verified_vdd = (path.flags & DISPLAYCONFIG_PATH_ACTIVE) != 0 && independent;
      }
      continue;
    }
    verified_physical.emplace(TopologyTargetKey(path.targetInfo), PhysicalTopologyEntry{true});
  }
  for (const auto& [key, active] : physical_topology) {
    if (active.active != (verified_physical.find(key) != verified_physical.end())) {
      SetError(error, "vdd_physical_topology_verify_failed");
      return false;
    }
  }
  if (!verified_vdd) {
    SetError(error, "vdd_independent_path_verify_failed");
    return false;
  }
  if (!PhysicalTopologyMatches(physical_topology)) {
    SetError(error, "vdd_physical_timing_verify_failed");
    return false;
  }
  LOG_INFO("VDD: independent topology verified, active_paths={}, physical_active={}",
           verified_paths.size(), verified_physical.size());
  return true;
}

bool ActivateIndependentVddPath(const std::wstring& instance,
                                const PhysicalTopologySnapshot& physical_topology,
                                VirtualDisplayMode size,
                                std::string* error) {
  std::string last_error;
  const ULONGLONG deadline = GetTickCount64() + 10000;
  while (true) {
    if (TryActivateIndependentVddPath(instance, physical_topology, size, &last_error)) return true;
    if (GetTickCount64() >= deadline) break;
    Sleep(150);
  }
  SetError(error, last_error.empty() ? "vdd_independent_path_failed" : last_error);
  return false;
}

bool ActivateIndependentVddPath(const std::wstring& instance, VirtualDisplayMode size,
                                std::string* error) {
  // CCD and GDI are session-sensitive. Capture the physical timing in the
  // interactive caller, never in an elevated broker owner running under a
  // different display context.
  return ActivateIndependentVddPath(instance, CapturePhysicalTopology(), size, error);
}

namespace {
bool SameScaleTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& a, const DISPLAYCONFIG_PATH_TARGET_INFO& b) {
  return a.adapterId.HighPart == b.adapterId.HighPart && a.adapterId.LowPart == b.adapterId.LowPart &&
         a.id == b.id;
}

// A cloned source can also drive a physical monitor. Resolve the source
// again on restore, as Windows may have assigned another one after hotplug.
std::optional<DISPLAYCONFIG_PATH_INFO> ScalePath(const DISPLAYCONFIG_PATH_TARGET_INFO* restoring = nullptr) {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  if (!ReadWindowsDisplayConfig(QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE, paths, modes) ||
      (!restoring && paths.size() != 1)) return std::nullopt;
  for (const auto& path : paths) {
    if (!path.targetInfo.targetAvailable ||
        (restoring && !SameScaleTarget(path.targetInfo, *restoring))) continue;
    const auto instance = VddInstance(path.targetInfo);
    if (_wcsicmp(instance.c_str(), kVddHeadlessInstance) &&
        _wcsicmp(instance.c_str(), kVddPrivacyInstance)) continue;
    if (IsClonedSource(paths, path.sourceInfo)) return std::nullopt;
    return path;
  }
  return std::nullopt;
}
}  // namespace

void VddScaleOverride::Apply(int percent, const DISPLAYCONFIG_PATH_TARGET_INFO* expected) {
  if (!percent || applied_) return;
  const auto path = ScalePath();
  if (!path || (expected && !SameScaleTarget(path->targetInfo, *expected))) return;
  const auto scale = ReadSourceScale(path->sourceInfo);
  if (!scale) {
    LOG_WARN("VDD: per-monitor scale unavailable, keeping current scale");
    return;
  }
  target_ = path->targetInfo;
  previous_ = scale->Percent();
  applied_ = SetSourceScale(*scale, percent);
}

void VddScaleOverride::Restore() {
  if (!applied_) return;
  const auto path = ScalePath(&target_);
  if (path) {
    const auto scale = ReadSourceScale(path->sourceInfo);
    // Leave a manual adjustment made during the session alone.
    if (scale && scale->Percent() == applied_) SetSourceScale(*scale, previous_);
  }
  applied_ = 0;
}

std::wstring FindVddDisplayDeviceName(bool for_privacy) {
  if (for_privacy) {
    const auto sources = VddSources(kVddPrivacyInstance);
    if (!sources.empty()) return sources.front();
  }
  // The guard may reuse our existing headless output.
  const auto sources = VddSources(kVddHeadlessInstance);
  return sources.empty() ? std::wstring{} : sources.front();
}

bool IsVddDisplayDevice(const std::wstring& device_name) {
  for (const auto& source : VddSources()) {
    if (_wcsicmp(device_name.c_str(), source.c_str()) == 0) return true;
  }
  return false;
}

bool IsVddDisplayTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& target) {
  return !VddInstance(target).empty();
}

bool ChooseVddDisplayMode(const std::wstring& device, VirtualDisplayMode requested,
                          VirtualDisplayMode* chosen) {
  return ChooseVirtualDisplayMode(EnumerateModes(device), requested, chosen);
}

void SetVddTargetFrameRate(int fps) {
  if (target_frame_rate.load(std::memory_order_relaxed) != fps && IsVideoFrameRate(fps))
    target_frame_rate.store(fps, std::memory_order_relaxed);
}

int VddTargetFrameRate() {
  return target_frame_rate.load(std::memory_order_relaxed);
}

namespace {
// Resolve the PnP instance again before committing a change. Display numbers
// can be reused during hotplug, and clones share the physical output's mode.
std::wstring IndependentVddInstance(const std::wstring& device,
                                    DISPLAYCONFIG_PATH_TARGET_INFO* target = nullptr) {
  if (device.empty()) return {};
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  // A physical hotplug can leave the managed VDD path temporarily inactive
  // while its source name and PnP identity remain valid. Resolve the identity
  // from every CCD path so topology recovery can reactivate that same target.
  if (!ReadWindowsDisplayConfig(QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE, paths, modes))
    return {};
  std::wstring instance;
  for (const auto& path : paths) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
    source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                     path.sourceInfo.adapterId, path.sourceInfo.id};
    if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) return {};
    if (_wcsicmp(device.c_str(), source.viewGdiDeviceName)) continue;
    if (!instance.empty() || !path.targetInfo.targetAvailable) return {};
    instance = VddInstance(path.targetInfo);
    if (instance.empty()) return {};
    if (target) *target = path.targetInfo;
  }
  return instance;
}

bool ApplyVddMode(const std::wstring& device, VirtualDisplayMode size, int fps,
                  bool for_privacy, std::string* error) {
  DISPLAYCONFIG_PATH_TARGET_INFO target{};
  const auto instance = IndependentVddInstance(device, &target);
  if (_wcsicmp(instance.c_str(), kVddHeadlessInstance) != 0 &&
      (!for_privacy || _wcsicmp(instance.c_str(), kVddPrivacyInstance) != 0)) {
    SetError(error, "vdd_source_unavailable_or_shared");
    return false;
  }
  bool changing = false;
  const bool applied = ApplyWindowsResolutionMode(device.c_str(), {size.width, size.height},
      {}, {}, /*defer_verification=*/false, fps, [&] {
        changing = true;
        DISPLAYCONFIG_PATH_TARGET_INFO now{};
        return IndependentVddInstance(device, &now) == instance && target.id == now.id &&
               target.adapterId.LowPart == now.adapterId.LowPart &&
               target.adapterId.HighPart == now.adapterId.HighPart;
      });
  if (!applied) {
    SetError(error, "vdd_mode_change_failed");
    return false;
  }
  DEVMODEW actual{};
  actual.dmSize = sizeof(actual);
  if (changing && EnumDisplaySettingsW(device.c_str(), ENUM_CURRENT_SETTINGS, &actual))
    LOG_INFO("VDD: '{}' set to {}x{} at {} Hz for {} fps", Narrow(device),
             size.width, size.height, actual.dmDisplayFrequency, fps);
  return true;
}
}  // namespace

std::string ManagedVddKey(const std::wstring& device, LUID* adapter) {
  DISPLAYCONFIG_PATH_TARGET_INFO target{};
  const auto instance = IndependentVddInstance(device, &target);
  const char* role = nullptr;
  if (!_wcsicmp(instance.c_str(), kVddHeadlessInstance)) role = kVddHeadlessKey;
  if (!_wcsicmp(instance.c_str(), kVddPrivacyInstance)) role = kVddPrivacyKey;
  if (!role) return {};
  if (adapter) *adapter = target.adapterId;
  return std::string(role) + "/" + std::to_string(target.id);
}

bool SyncVddRefreshRate(bool for_privacy, std::string* error) {
  std::lock_guard lock(windows_display_mode_mutex);
  const auto device = FindVddDisplayDeviceName(for_privacy);
  DEVMODEW current{};
  current.dmSize = sizeof(current);
  if (device.empty() || !EnumDisplaySettingsW(device.c_str(), ENUM_CURRENT_SETTINGS, &current)) {
    SetError(error, "vdd_monitor_not_attached");
    return false;
  }
  const int fps = VddTargetFrameRate();
  if (static_cast<int>(current.dmDisplayFrequency) == fps) return true;
  return ApplyVddMode(device, {static_cast<int>(current.dmPelsWidth),
                              static_cast<int>(current.dmPelsHeight)}, fps, for_privacy, error);
}

bool ResizeFollowDisplay(VirtualDisplayMode requested) {
  std::lock_guard lock(windows_display_mode_mutex);
  const auto device = FindVddDisplayDeviceName(true);
  if (_wcsicmp(IndependentVddInstance(device, nullptr).c_str(), kVddPrivacyInstance)) return false;
  VirtualDisplayMode chosen;
  if (!ChooseVddDisplayMode(device, requested, &chosen) || !(chosen == requested)) return false;
  std::string error;
  return ApplyVddMode(device, requested, VddTargetFrameRate(), true, &error);
}

bool ApplyVddDisplayMode(VirtualDisplayMode requested, std::string* error) {
  std::lock_guard lock(windows_display_mode_mutex);
  const auto device = FindVddDisplayDeviceName();
  if (device.empty()) {
    SetError(error, "vdd_monitor_not_attached");
    return false;
  }
  VirtualDisplayMode chosen;
  if (!ChooseVddDisplayMode(device, requested, &chosen)) {
    SetError(error, "vdd_no_display_modes");
    return false;
  }
  return ApplyVddMode(device, chosen, VddTargetFrameRate(), false, error);
}

bool ReassertHeadlessDisplayTopology(const std::wstring& instance,
                                     std::string* error) {
  std::lock_guard lock(windows_display_mode_mutex);
  if (instance.empty()) {
    SetError(error, "vdd_monitor_not_attached");
    return false;
  }
  if (_wcsicmp(instance.c_str(), kVddHeadlessInstance) != 0) {
    SetError(error, "vdd_monitor_not_attached");
    return false;
  }
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  if (!ReadWindowsDisplayConfig(QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE, paths, modes)) {
    SetError(error, "vdd_topology_query_failed");
    return false;
  }
  VirtualDisplayMode size{};
  for (const auto& path : paths) {
    if (_wcsicmp(VddInstance(path.targetInfo).c_str(), instance.c_str()) != 0) continue;
    const UINT32 index = (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE)
        ? path.sourceInfo.sourceModeInfoIdx : path.sourceInfo.modeInfoIdx;
    if (index < modes.size() && modes[index].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
      size = {static_cast<int>(modes[index].sourceMode.width),
              static_cast<int>(modes[index].sourceMode.height)};
    }
    break;
  }
  if (!ValidDisplayMode(size)) size = ResolveVirtualDisplaySettings(false).mode;
  const auto physical_topology = CapturePhysicalTopology();
  // A fully headless session has no physical paths to replay. The managed VDD
  // remains recoverable on its own, so let the activation helper preserve the
  // active CCD paths it can observe instead of failing permanently here.
  return TryActivateIndependentVddPath(instance, physical_topology, size, error);
}

bool ReassertHeadlessDisplayTopology(std::string* error) {
  // Do not resolve the managed target through the active-only GDI source list.
  // During a hotplug transition the VDD may be inactive even though its PnP
  // instance is still present in CCD and can be reactivated.
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  if (!ReadWindowsDisplayConfig(QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE, paths, modes)) {
    SetError(error, "vdd_topology_query_failed");
    return false;
  }
  std::wstring instance;
  for (const auto& path : paths) {
    const auto candidate = VddInstance(path.targetInfo);
    if (!_wcsicmp(candidate.c_str(), kVddHeadlessInstance)) {
      instance = candidate;
      break;
    }
  }
  return ReassertHeadlessDisplayTopology(instance, error);
}

namespace {

// The privacy guard can borrow a headless output. Both need the same modes
// at device arrival, before the controller can match its desktop or change FPS.
std::string BuildVddModeTable(VirtualDisplayMode requested,
                              const VddViewportModes& viewports = {},
                              const VddViewportModes& recent = {}) {
  // The 26.12.3 driver failed to attach with 105 timings. Stay within
  // the size of its built-in table, including a custom desktop size.
  constexpr size_t max_timings = 36;
  constexpr VirtualDisplayMode presets[] = {
      {1280, 720},  {1920, 1080}, {2560, 1440}, {3840, 2160}, {1920, 1200},
      {2560, 1600}, {3440, 1440}, {1366, 768},  {800, 600}};
  std::string table = "1\n";
  const auto add = [&](VirtualDisplayMode mode, int hz) {
    table += std::to_string(mode.width) + "," + std::to_string(mode.height) + "," +
             std::to_string(hz) + "\n";
  };
  // VDD prefers the first entry. A broker starts at 60 Hz until the
  // interactive desktop applies its own target rate.
  const int preferred = VddTargetFrameRate();
  std::vector<VirtualDisplayMode> sizes{requested};
  const auto include = [&](VirtualDisplayMode mode) {
    if (ValidDisplayMode(mode) && std::find(sizes.begin(), sizes.end(), mode) == sizes.end())
      sizes.push_back(mode);
  };
  for (auto mode : viewports) include(mode);
  for (auto mode : recent) include(mode);
  for (auto mode : presets) include(mode);
  // Reserve one timing per size. Spend the remaining entries on the
  // requested and anticipated viewports before less common presets.
  size_t available = max_timings - sizes.size();
  for (auto mode : sizes) {
    add(mode, preferred);
    for (int fps : kVideoFrameRates) {
      if (!available || fps == preferred) continue;
      add(mode, fps);
      --available;
    }
  }
  return table;
}

// Supply a temporary table only on an unconfigured installation. Never
// open an existing settings file for writing or change VDDPATH.
class ScopedVddMode {
 public:
  explicit ScopedVddMode(const VirtualDisplaySettings& settings) {
    if (!ValidDisplayMode(settings.mode)) return;

    DWORD size = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\MikeTheTech\\VirtualDisplayDriver",
                     L"VDDPATH", RRF_RT_ANY | RRF_SUBKEY_WOW6464KEY, nullptr, nullptr,
                     &size) != ERROR_FILE_NOT_FOUND) return;
    // The upstream fallback location is fixed. A pre-existing directory
    // belongs to the user, even if it has no XML file yet.
    if (!CreateDirectoryW(kDirectory, nullptr)) return;
    created_ = true;
    file_ = CreateFileW(L"C:\\VirtualDisplayDriver\\option.txt", GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
                        FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (file_ == INVALID_HANDLE_VALUE) return;
    const auto table = BuildVddModeTable(settings.mode, settings.viewport_modes, settings.recent_modes);
    DWORD written = 0;
    if (!WriteFile(file_, table.data(), static_cast<DWORD>(table.size()), &written, nullptr) ||
        written != table.size() || !FlushFileBuffers(file_)) {
      Cleanup();
    }
  }

  ~ScopedVddMode() { Cleanup(); }

 private:
  void Cleanup() {
    if (file_ != INVALID_HANDLE_VALUE) {
      // Request deletion by handle after the driver has finished reading.
      // DELETE access during arrival would prevent its ifstream from opening.
      HANDLE remove = ReOpenFile(file_, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE |
                                 FILE_SHARE_DELETE, FILE_FLAG_DELETE_ON_CLOSE);
      if (remove != INVALID_HANDLE_VALUE) CloseHandle(remove);
      else LOG_WARN("VDD: cannot remove temporary mode table, error={}", GetLastError());
      CloseHandle(file_);
      file_ = INVALID_HANDLE_VALUE;
    }
    if (created_) RemoveDirectoryW(kDirectory);
    created_ = false;
  }

  static constexpr wchar_t kDirectory[] = L"C:\\VirtualDisplayDriver";
  HANDLE file_ = INVALID_HANDLE_VALUE;
  bool created_ = false;
};

struct DeviceCreation {
  HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  HRESULT result = E_PENDING;
  std::wstring instance;

  ~DeviceCreation() { if (ready) CloseHandle(ready); }

  static void WINAPI Complete(HSWDEVICE, HRESULT hr, void* context, PCWSTR id) {
    auto& creation = *static_cast<DeviceCreation*>(context);
    creation.result = hr;
    if (id) creation.instance = id;
    SetEvent(creation.ready);
  }
};

bool Connected(const std::wstring& instance) {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  if (!ReadWindowsDisplayConfig(QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE, paths, modes)) return false;
  for (const auto& path : paths) {
    if (path.targetInfo.targetAvailable &&
        _wcsicmp(VddInstance(path.targetInfo).c_str(), instance.c_str()) == 0) return true;
  }
  return false;
}

}  // namespace

VddDisplay::~VddDisplay() {
  if (lease_ != INVALID_HANDLE_VALUE) CloseHandle(lease_);
  if (device_) SwDeviceClose(device_);
}

bool VddDisplay::WaitForTarget(bool for_privacy, const std::atomic<bool>& cancelled) {
  return WaitUntil(10000, [&] {
    return cancelled.load() || (for_privacy ? Connected(instance_) : !VddSources(instance_.c_str()).empty());
  }) && !cancelled.load();
}

bool VddDisplay::Acquire(const VirtualDisplaySettings& settings, bool for_privacy, std::string* error,
                         const std::atomic<bool>& cancelled) {
  if (owned() && !Release(error)) return false;
  if (cancelled.load()) {
    SetError(error, "cancelled");
    return false;
  }
  BYTE sid[SECURITY_MAX_SID_SIZE];
  DWORD size = sizeof(sid);
  BOOL admin = FALSE;
  if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, sid, &size) ||
      !CheckTokenMembership(nullptr, sid, &admin) || !admin)
    return AcquireRemote(settings, for_privacy, error, cancelled);
  const auto installed = InstallVddDriver(error);
  if (installed != ERROR_SUCCESS) {
    if (error && error->empty()) *error = "vdd_driver_install_failed:" + std::to_string(installed);
    return false;
  }
  if (cancelled.load()) {
    SetError(error, "cancelled");
    return false;
  }
  // Capture the user's physical topology before the VDD PnP node appears.
  // Querying after Create() lets the new target leak into the snapshot and
  // makes the complete independent layout fail with ERROR_INVALID_PARAMETER.
  const auto physical_topology = for_privacy ? PhysicalTopologySnapshot{}
                                             : CapturePhysicalTopology();
  if (!Create(settings, for_privacy, error, [&](const std::wstring&) {
    return WaitForTarget(for_privacy, cancelled);
  })) return false;
  if (!for_privacy && !ActivateIndependentVddPath(instance_, physical_topology, settings.mode, error)) {
    Release(nullptr);
    return false;
  }
  return true;
}

bool VddDisplay::Create(const VirtualDisplaySettings& settings, bool for_privacy, std::string* error,
                        const std::function<bool(const std::wstring&)>& arrived) {
  // The INF supports both Root\MttVDD and MttVDD. Use the software device
  // match so setup never leaves a root-enumerated monitor on the desktop.
  ScopedVddMode table(settings);
  DeviceCreation creation;
  if (!creation.ready) {
    SetError(error, "vdd_event_failed:" + std::to_string(GetLastError()));
    return false;
  }
  SW_DEVICE_CREATE_INFO info{};
  info.cbSize = sizeof(info);
  info.pszInstanceId = for_privacy ? L"Privacy" : L"Headless";
  info.pszzHardwareIds = L"MttVDD\0";
  info.pszDeviceDescription = L"CrossDesk Virtual Display";
  info.CapabilityFlags = SWDeviceCapabilitiesRemovable | SWDeviceCapabilitiesSilentInstall |
                         SWDeviceCapabilitiesDriverRequired;
  const HRESULT hr = SwDeviceCreate(L"CrossDeskVDD", L"HTREE\\ROOT\\0", &info, 0, nullptr,
                                    DeviceCreation::Complete, &creation, &device_);
  if (FAILED(hr)) {
    SetError(error, "vdd_create_failed:" + std::to_string(hr));
    return false;
  }
  const DWORD wait = WaitForSingleObject(creation.ready, 8000);
  if (wait != WAIT_OBJECT_0 || FAILED(creation.result) || creation.instance.empty()) {
    // Closing drains the callback before its stack context goes out of scope.
    SwDeviceClose(device_);
    device_ = nullptr;
    SetError(error, wait == WAIT_OBJECT_0 ? "vdd_enumeration_failed:" + std::to_string(creation.result)
                                         : "vdd_enumeration_timeout");
    return false;
  }
  instance_ = std::move(creation.instance);
  // The broker owner only creates the PnP device. The interactive caller
  // activates its path after receiving the instance so physical timing is
  // captured in the correct display session.
  if (!arrived(instance_)) {
    SetError(error, "vdd_monitor_not_attached");
    Release(nullptr);
    return false;
  }
  return true;
}

bool VddDisplay::Release(std::string* error) {
  if (lease_ != INVALID_HANDLE_VALUE) {
    CloseHandle(lease_);
    lease_ = INVALID_HANDLE_VALUE;
  }
  if (device_) {
    // Let UMDF drain any active swap chain before the handle disconnects.
    // Only the process with the creating handle may request ejection.
    DEVINST node;
    if (!instance_.empty() &&
        CM_Locate_DevNodeW(&node, instance_.data(), CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) {
      wchar_t veto_name[MAX_PATH]{};
      PNP_VETO_TYPE veto{};
      auto result = CM_Request_Device_EjectW(node, &veto, veto_name, MAX_PATH, 0);
      // A fast replacement deactivates the IDD first. If DWM still has
      // the output open, give it the normal drain interval and try once
      // more, without imposing that delay on an already idle output.
      if (result == CR_REMOVE_VETOED && !_wcsicmp(instance_.c_str(), kVddPrivacyInstance)) {
        Sleep(500);
        result = CM_Request_Device_EjectW(node, &veto, veto_name, MAX_PATH, 0);
      }
      if (result != CR_SUCCESS)
        LOG_DEBUG("VDD: device eject declined (result={}, veto={}), closing handle",
                  result, static_cast<int>(veto));
    }
    SwDeviceClose(device_);
    device_ = nullptr;
  }
  // PnP removal is asynchronous. Do not race the guard's topology restore,
  // or wait for another application's VDD monitor to disappear.
  if (!instance_.empty() && !WaitUntil(8000, [&] {
        DEVINST node;
        return CM_Locate_DevNodeW(&node, instance_.data(), CM_LOCATE_DEVNODE_NORMAL) ==
               CR_NO_SUCH_DEVNODE;
      })) {
    SetError(error, "vdd_removal_timeout");
    return false;
  }
  instance_.clear();
  return true;
}

bool VddDisplay::ReassertTopology(std::string* error) {
  if (instance_.empty()) {
    SetError(error, "vdd_monitor_not_attached");
    return false;
  }
  return ReassertHeadlessDisplayTopology(instance_, error);
}

}  // namespace crossdesk
