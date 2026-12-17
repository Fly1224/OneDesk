/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef CROSSDESK_DISPLAY_LABEL_H_
#define CROSSDESK_DISPLAY_LABEL_H_

#include <Windows.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace crossdesk {

inline std::string WideToUtf8(const std::wstring& wstr) {
  if (wstr.empty()) return {};
  const int size_needed =
      WideCharToMultiByte(CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()),
                          nullptr, 0, nullptr, nullptr);
  if (size_needed <= 0) return {};
  std::string result(static_cast<size_t>(size_needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()),
                      result.data(), size_needed, nullptr, nullptr);
  return result;
}

// "\\.\DISPLAY1" -> "DISPLAY1": the label every Windows backend reports so
// the wrapper can alias older plugins that identify streams by name.
inline std::string GetDisplayLabel(const std::wstring& wide_name) {
  std::string name = WideToUtf8(wide_name);
  constexpr char kDevicePrefix[] = "\\\\.\\";
  if (name.rfind(kDevicePrefix, 0) == 0) {
    name.erase(0, sizeof(kDevicePrefix) - 1);
  }
  return name;
}

// Physical connector of an active output. Used when the panel exposes no EDID
// model name, matching what users see on the monitor cable. The SDK has no VGA
// or USB members: analog VGA is reported as HD15, and USB display adapters
// surface through other technologies, so they keep the device label.
inline std::string MonitorInterfaceLabel(LONG technology) {
  switch (technology) {
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI:
      return "HDMI";
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DVI:
      return "DVI";
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED:
      return "DP";
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HD15:
      return "VGA";
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL:
      return "Internal";
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_UDI_EXTERNAL:
    case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_UDI_EMBEDDED:
      return "UDI";
    default:
      return {};
  }
}

// Reads the EDID name descriptor (tag 0xFC) from the monitor device path the
// DisplayConfig API reports, e.g.
// "\\?\DISPLAY#GSM5B7F#5&2f0f0a1&0&UID4352#{e6f07b5f-...}".
inline std::string EdidMonitorName(const std::wstring& monitor_device_path) {
  if (monitor_device_path.empty()) return {};
  std::string path = WideToUtf8(monitor_device_path);
  constexpr char kPrefix[] = "\\\\?\\";
  if (path.rfind(kPrefix, 0) == 0) path.erase(0, sizeof(kPrefix) - 1);

  std::vector<std::string> parts;
  size_t start = 0;
  while (true) {
    const size_t position = path.find('#', start);
    if (position == std::string::npos) {
      parts.push_back(path.substr(start));
      break;
    }
    parts.push_back(path.substr(start, position - start));
    start = position + 1;
  }
  if (parts.size() < 3) return {};

  std::wstring key_path = L"SYSTEM\\CurrentControlSet\\Enum\\";
  for (size_t index = 0; index < 3; ++index) {
    if (index > 0) key_path.push_back(L'\\');
    const std::string& part = parts[index];
    key_path.append(part.begin(), part.end());
  }
  key_path += L"\\Device Parameters";

  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key_path.c_str(), 0, KEY_READ, &key) !=
      ERROR_SUCCESS) {
    return {};
  }
  // EDID base block is 128 bytes and drivers append extension blocks, so the
  // value can exceed 256 (384 is common). A small buffer makes
  // RegQueryValueExW fail with ERROR_MORE_DATA and lose the name.
  std::uint8_t edid[512] = {};
  DWORD size = sizeof(edid);
  DWORD type = 0;
  const LONG status =
      RegQueryValueExW(key, L"EDID", nullptr, &type, edid, &size);
  RegCloseKey(key);
  if (status != ERROR_SUCCESS || type != REG_BINARY || size < 128) return {};

  // The four 18-byte descriptors start at offset 54 in the base block.
  for (int offset = 54; offset + 18 <= 126 && offset + 18 <= int(size);
       offset += 18) {
    if (edid[offset] != 0 || edid[offset + 1] != 0 || edid[offset + 2] != 0) {
      continue;
    }
    if (edid[offset + 3] != 0xfc) continue;
    std::string name;
    for (int index = offset + 5; index < offset + 18; ++index) {
      const char glyph = static_cast<char>(edid[index]);
      if (glyph == '\n' || glyph == '\0') break;
      name.push_back(glyph);
    }
    while (!name.empty() &&
           (name.back() == ' ' || name.back() == '\r' || name.back() == '\n')) {
      name.pop_back();
    }
    return name;
  }
  return {};
}

// Maps the "DISPLAY1" style label to the monitor model, falling back to the
// interface type. Displays without either are omitted so the caller keeps the
// existing device label.
inline std::unordered_map<std::string, std::string> QueryMonitorLabels() {
  std::unordered_map<std::string, std::string> labels;
  UINT32 path_count = 0;
  UINT32 mode_count = 0;
  if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count,
                                 &mode_count) != ERROR_SUCCESS ||
      path_count == 0) {
    return labels;
  }
  std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
  std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
  if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(),
                         &mode_count, modes.data(), nullptr) != ERROR_SUCCESS) {
    return labels;
  }

  for (UINT32 index = 0; index < path_count; ++index) {
    const auto& path = paths[index];
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
    source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source.header.size = sizeof(source);
    source.header.adapterId = path.sourceInfo.adapterId;
    source.header.id = path.sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) continue;

    std::string label;
    DISPLAYCONFIG_TARGET_DEVICE_NAME target = {};
    target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    target.header.size = sizeof(target);
    target.header.adapterId = path.targetInfo.adapterId;
    target.header.id = path.targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS) {
      label = EdidMonitorName(target.monitorDevicePath);
    }
    if (label.empty()) {
      label = MonitorInterfaceLabel(path.targetInfo.outputTechnology);
    }
    if (label.empty()) continue;
    labels[GetDisplayLabel(source.viewGdiDeviceName)] = label;
  }
  return labels;
}


}  // namespace crossdesk

#endif  // CROSSDESK_DISPLAY_LABEL_H_
