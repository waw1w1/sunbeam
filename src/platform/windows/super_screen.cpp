/**
 * @file src/platform/windows/super_screen.cpp
 * @brief Save, switch, and restore the Windows CCD desktop around a virtual monitor session.
 */
#include "super_screen.h"

#include "src/logging.h"
#include "src/utility.h"

#include <algorithm>
#include <array>
#include <cfgmgr32.h>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <display_device/windows/win_api_layer.h>
#include <fstream>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// Instantiate the PnP property keys before including their definitions.
// clang-format off
#include <initguid.h>
#include <devpkey.h>
// clang-format on

namespace platf::super_screen {
  monitor_kind_t monitor_kind(const std::wstring &name) {
    // A virtual adapter can advertise HDMI and copy a real panel's EDID.
    const auto suffix = name.rfind(L"#{");
    if (_wcsnicmp(name.c_str(), L"\\\\?\\DISPLAY#", 12) || suffix == std::wstring::npos || suffix <= 12) {
      return monitor_kind_t::unknown;
    }
    auto id = name.substr(4, suffix - 4);
    std::replace(id.begin(), id.end(), L'#', L'\\');
    DEVINST node {};
    wchar_t parent[MAX_DEVICE_ID_LEN] {};
    DEVPROPTYPE type {};
    ULONG size = sizeof(parent);
    if (CM_Locate_DevNodeW(&node, id.data(), CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS || CM_Get_DevNode_PropertyW(node, &DEVPKEY_Device_Parent, &type, reinterpret_cast<PBYTE>(parent), &size, 0) != CR_SUCCESS || type != DEVPROP_TYPE_STRING || !size || parent[MAX_DEVICE_ID_LEN - 1]) {
      return monitor_kind_t::unknown;
    }
    if (!_wcsnicmp(parent, L"PCI\\", 4) || !_wcsnicmp(parent, L"USB\\", 4) || !_wcsnicmp(parent, L"ACPI\\", 5)) {
      return monitor_kind_t::physical;
    }
    wchar_t hardware[512] {};
    size = sizeof(hardware);
    if (!_wcsnicmp(parent, L"ROOT\\DISPLAY\\", 13) && CM_Locate_DevNodeW(&node, parent, CM_LOCATE_DEVNODE_PHANTOM) == CR_SUCCESS && CM_Get_DevNode_PropertyW(node, &DEVPKEY_Device_HardwareIds, &type, reinterpret_cast<PBYTE>(hardware), &size, 0) == CR_SUCCESS && type == DEVPROP_TYPE_STRING_LIST && !hardware[511] && (!_wcsicmp(hardware, L"Root\\GameViewerIddDriver") || !_wcsicmp(hardware, L"Root\\MttVDD"))) {
      return monitor_kind_t::virtual_display;
    }
    return monitor_kind_t::unknown;
  }

  bool set_target_hdr(const DISPLAYCONFIG_PATH_INFO &path, bool enable) {
    using namespace display_device;
    return WinApiLayer {}.setHdrState(path, enable ? HdrState::Enabled : HdrState::Disabled);
  }

  namespace {
    /** @brief Raw CCD paths and their shared mode table, preserving clone groups and desktop images. */
    struct desktop_t {
      std::vector<DISPLAYCONFIG_PATH_INFO> paths;  ///< Display paths in Windows priority order.
      std::vector<DISPLAYCONFIG_MODE_INFO> modes;  ///< Modes referenced by the paths.
    };

    /** @brief Query a consistent desktop despite monitor arrival during buffer allocation. */
    LONG read_desktop(const display_api_t &api, UINT32 flags, desktop_t &desktop) {
      for (int attempt = 0; attempt < 8; ++attempt) {
        UINT32 paths {}, modes {};
        auto status = api.sizes(flags, &paths, &modes);
        if (status != ERROR_SUCCESS) {
          return status;
        }
        desktop.paths.resize(paths);
        desktop.modes.resize(modes);
        status = api.query(flags, &paths, desktop.paths.data(), &modes, desktop.modes.data(), nullptr);
        if (status == ERROR_INSUFFICIENT_BUFFER) {
          continue;
        }
        if (status == ERROR_SUCCESS) {
          desktop.paths.resize(paths);
          desktop.modes.resize(modes);
        }
        return status;
      }
      return ERROR_INSUFFICIENT_BUFFER;
    }

    /** @brief Wait out transient CCD enumeration errors without changing the saved mode-index format. */
    LONG recovery_query(const display_api_t &api, UINT32 flags, desktop_t &desktop) {
      for (unsigned attempt = 0;; ++attempt) {
        const auto status = read_desktop(api, flags, desktop);
        if (attempt == 5 || (status != ERROR_INVALID_PARAMETER && status != ERROR_NOT_READY && status != ERROR_INSUFFICIENT_BUFFER)) {
          return status;
        }
        api.wait(200);
      }
    }

    /** @brief Look up the stable monitor interface path or GDI source name for a CCD endpoint. */
    template<class Name, class Endpoint>
    Name device_info(const display_api_t &api, DISPLAYCONFIG_DEVICE_INFO_TYPE type, const Endpoint &endpoint, LONG *status = nullptr) {
      Name result {};
      result.header = {type, sizeof(Name), endpoint.adapterId, endpoint.id};
      const auto code = api.info(&result.header);
      if (status) {
        *status = code;
      }
      if (code != ERROR_SUCCESS) {
        return {};
      }
      return result;
    }

    /** @brief Distinguish the user's HDR setting from the mode currently driving scan-out. */
    struct color_state_t {
      LONG status;  ///< CCD result, kept for fallback diagnostics.
      bool supported;  ///< Windows advertises High Dynamic Range for this target.
      bool limited;  ///< Advanced color is disabled by policy or the current display configuration.
      bool enabled;  ///< Per-target user HDR preference.
      bool active;  ///< The active output mode is HDR, excluding plain wide gamut.
      UINT32 depth;  ///< Actual bits per channel for diagnostics only.
    };

    /** @brief Read the Windows 11 24H2 HDR-specific flags, falling back on older CCD versions. */
    color_state_t color_state(const display_api_t &api, const DISPLAYCONFIG_PATH_INFO &path) {
      LONG status {};
      const auto color = device_info<DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2>(api, DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2, path.targetInfo, &status);
      if (status != ERROR_INVALID_PARAMETER && status != ERROR_NOT_SUPPORTED && status != ERROR_INVALID_FUNCTION) {
        return {status, !!color.highDynamicRangeSupported, !!color.advancedColorLimitedByPolicy, !!color.highDynamicRangeUserEnabled, color.advancedColorActive && color.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR, color.bitsPerColorChannel};
      }

      // Legacy advanced color can also mean forced wide gamut. Never toggle that as if it were HDR.
      const auto legacy = device_info<DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO>(api, DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, path.targetInfo, &status);
      const bool hdr = legacy.advancedColorEnabled && !legacy.wideColorEnforced;
      return {status, legacy.advancedColorSupported && !legacy.wideColorEnforced, !!legacy.advancedColorForceDisabled, hdr, hdr, legacy.bitsPerColorChannel};
    }

    /** @brief Resolve the ASCII GDI display name used by DXGI (for example DISPLAY1). */
    std::string source_name(const display_api_t &api, const DISPLAYCONFIG_PATH_INFO &path) {
      auto name = device_info<DISPLAYCONFIG_SOURCE_DEVICE_NAME>(api, DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, path.sourceInfo);
      std::wstring_view gdi(name.viewGdiDeviceName);
      std::string ascii(gdi.size(), '\0');
      std::transform(gdi.begin(), gdi.end(), ascii.begin(), [](wchar_t ch) {
        return static_cast<char>(ch);
      });
      return ascii;
    }

    /** @brief Resolve a monitor interface path independently of the transient CCD target identifier. */
    std::wstring monitor_name(const display_api_t &api, const DISPLAYCONFIG_PATH_INFO &path, LONG *status = nullptr) {
      return device_info<DISPLAYCONFIG_TARGET_DEVICE_NAME>(api, DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, path.targetInfo, status).monitorDevicePath;
    }

    /** @brief Compare adapter LUID values. */
    bool same_adapter(LUID lhs, LUID rhs) {
      return lhs.HighPart == rhs.HighPart && lhs.LowPart == rhs.LowPart;
    }

    /** @brief Compare the driver-assigned source endpoints of two current or saved paths. */
    bool same_source(const DISPLAYCONFIG_PATH_INFO &lhs, const DISPLAYCONFIG_PATH_INFO &rhs) {
      return lhs.sourceInfo.id == rhs.sourceInfo.id && same_adapter(lhs.sourceInfo.adapterId, rhs.sourceInfo.adapterId);
    }

    /** @brief Compare target endpoints within one Windows enumeration. */
    bool same_target(const DISPLAYCONFIG_PATH_INFO &lhs, const DISPLAYCONFIG_PATH_INFO &rhs) {
      return lhs.targetInfo.id == rhs.targetInfo.id && same_adapter(lhs.targetInfo.adapterId, rhs.targetInfo.adapterId);
    }

    /** @brief Extract the indexed source or target mode from both legacy and virtual-aware CCD paths. */
    const DISPLAYCONFIG_MODE_INFO *path_mode(const desktop_t &desktop, const DISPLAYCONFIG_PATH_INFO &path, DISPLAYCONFIG_MODE_INFO_TYPE type) {
      UINT32 index = type == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE ? path.sourceInfo.modeInfoIdx : path.targetInfo.modeInfoIdx;
      if (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE) {
        index >>= 16;
        if (index == 0xffff) {
          return nullptr;
        }
      }
      return index < desktop.modes.size() && desktop.modes[index].infoType == type ? &desktop.modes[index] : nullptr;
    }

    /** @brief Convert a CCD rational frequency to Hz. */
    double frequency(DISPLAYCONFIG_RATIONAL rate) {
      return rate.Denominator ? static_cast<double>(rate.Numerator) / rate.Denominator : 0.0;
    }

    /** @brief Return the desktop mode and nominal refresh rate of a path. */
    std::optional<mode_t> current_mode(const desktop_t &desktop, const DISPLAYCONFIG_PATH_INFO &path) {
      auto source = path_mode(desktop, path, DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE);
      auto target = path_mode(desktop, path, DISPLAYCONFIG_MODE_INFO_TYPE_TARGET);
      double hz = frequency(path.targetInfo.refreshRate);
      if (hz == 0.0 && target) {
        hz = frequency(target->targetMode.targetVideoSignalInfo.vSyncFreq);
      }
      if (!source || hz == 0.0) {
        return std::nullopt;
      }
      return mode_t {source->sourceMode.width, source->sourceMode.height, hz};
    }

    /** @brief Preserve millihertz precision while accommodating driver clock rounding. */
    bool same_mode(const mode_t &lhs, const mode_t &rhs) {
      return lhs.width == rhs.width && lhs.height == rhs.height && std::abs(lhs.refresh_rate - rhs.refresh_rate) < 0.01;
    }

    /** @brief Format a Windows error from the failing CCD operation. */
    std::string ccd_error(const char *operation, LONG result) {
      return std::string(operation) + " failed (Windows error " + std::to_string(result) + ")";
    }

    /** @brief Assign distinct current sources to original source groups, allowing earlier choices to move. */
    std::vector<const DISPLAYCONFIG_PATH_INFO *> assign_sources(const desktop_t &original, const std::vector<std::vector<const DISPLAYCONFIG_PATH_INFO *>> &candidates) {
      /** @brief Original source and its feasible bindings in the current topology. */
      struct source_group_t {
        std::vector<size_t> monitors;  ///< Original paths sharing one source, limited to connected monitors.
        std::vector<size_t> sources;  ///< Current sources that can drive every connected member.
      };

      std::vector<source_group_t> groups;
      for (size_t i = 0; i < candidates.size(); ++i) {
        if (candidates[i].empty()) {
          continue;
        }
        const auto group = std::find_if(groups.begin(), groups.end(), [&](const auto &item) {
          return same_source(original.paths[i], original.paths[item.monitors.front()]);
        });
        if (group == groups.end()) {
          groups.push_back({{i}, {}});
        } else {
          group->monitors.push_back(i);
        }
      }

      std::vector<const DISPLAYCONFIG_PATH_INFO *> sources;
      for (auto &group : groups) {
        for (const auto *candidate : candidates[group.monitors.front()]) {
          const bool supports_group = std::all_of(group.monitors.begin(), group.monitors.end(), [&](auto i) {
            return std::any_of(candidates[i].begin(), candidates[i].end(), [&](const auto *path) {
              return same_source(*path, *candidate);
            });
          });
          if (!supports_group) {
            continue;
          }
          const auto existing = std::find_if(sources.begin(), sources.end(), [&](const auto *source) {
            return same_source(*source, *candidate);
          });
          const auto index = static_cast<size_t>(existing - sources.begin());
          if (existing == sources.end()) {
            sources.push_back(candidate);
          }
          if (std::find(group.sources.begin(), group.sources.end(), index) == group.sources.end()) {
            group.sources.push_back(index);
          }
        }
        const auto &saved = original.paths[group.monitors.front()];
        std::stable_partition(group.sources.begin(), group.sources.end(), [&](size_t index) {
          return sources[index]->sourceInfo.id == saved.sourceInfo.id;
        });
        const auto unchanged = std::find_if(group.sources.begin(), group.sources.end(), [&](size_t index) {
          return same_source(*sources[index], saved);
        });
        if (unchanged != group.sources.end()) {
          std::rotate(group.sources.begin(), unchanged, unchanged + 1);
        }
      }

      const auto unassigned = groups.size();
      std::vector<size_t> owner(sources.size(), unassigned);
      std::vector<bool> assigned(groups.size());
      for (size_t i = 0; i < groups.size(); ++i) {
        const auto &group = groups[i];
        // Different original groups cannot share an unchanged source endpoint.
        if (!group.sources.empty() && same_source(*sources[group.sources.front()], original.paths[group.monitors.front()])) {
          owner[group.sources.front()] = i;
          assigned[i] = true;
        }
      }
      const auto assign = [&](const auto &self, size_t group, std::vector<bool> &visited) -> bool {
        // Prefer a free source before moving another group. Each source is visited
        // at most once in this augmenting search, including across clone groups.
        for (const auto source : groups[group].sources) {
          if (!visited[source] && owner[source] == unassigned) {
            owner[source] = group;
            return true;
          }
        }
        for (const auto source : groups[group].sources) {
          if (!visited[source]) {
            visited[source] = true;
            if (self(self, owner[source], visited)) {
              owner[source] = group;
              return true;
            }
          }
        }
        return false;
      };
      for (size_t i = 0; i < groups.size(); ++i) {
        if (!assigned[i]) {
          std::vector<bool> visited(sources.size());
          assign(assign, i, visited);
        }
      }

      std::vector<const DISPLAYCONFIG_PATH_INFO *> selected(candidates.size());
      for (size_t source = 0; source < owner.size(); ++source) {
        if (owner[source] != unassigned) {
          for (const auto index : groups[owner[source]].monitors) {
            selected[index] = *std::find_if(candidates[index].begin(), candidates[index].end(), [&](const auto *path) {
              return same_source(*path, *sources[source]);
            });
          }
        }
      }
      return selected;
    }

    /** @brief Copy only modes referenced by selected paths and bind them to the enumerated endpoints. */
    desktop_t rebind_layout(const desktop_t &original, const std::vector<const DISPLAYCONFIG_PATH_INFO *> &selected) {
      desktop_t rebound;
      std::vector<UINT32> new_index(original.modes.size(), DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
      auto copy_mode = [&](UINT32 index, const auto &endpoint) {
        auto &mapped = new_index[index];
        if (mapped == DISPLAYCONFIG_PATH_MODE_IDX_INVALID) {
          auto mode = original.modes[index];
          mode.id = endpoint.id;
          mode.adapterId = endpoint.adapterId;
          mapped = static_cast<UINT32>(rebound.modes.size());
          rebound.modes.push_back(mode);
        }
        return mapped;
      };
      for (size_t i = 0; i < selected.size(); ++i) {
        if (!selected[i]) {
          continue;
        }
        auto path = original.paths[i];
        path.sourceInfo.id = selected[i]->sourceInfo.id;
        path.sourceInfo.adapterId = selected[i]->sourceInfo.adapterId;
        path.targetInfo.id = selected[i]->targetInfo.id;
        path.targetInfo.adapterId = selected[i]->targetInfo.adapterId;
        path.targetInfo.targetAvailable = TRUE;
        if (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE) {
          const auto source = copy_mode(path.sourceInfo.modeInfoIdx >> 16, path.sourceInfo);
          const auto target = path.targetInfo.modeInfoIdx >> 16;
          const auto image = path.targetInfo.modeInfoIdx & 0xffff;
          auto image_index = image;
          if (image != 0xffff) {
            const auto &image_mode = original.modes[image];
            const auto &old_target = original.paths[i].targetInfo;
            image_index = image_mode.id == old_target.id && same_adapter(image_mode.adapterId, old_target.adapterId) ?
                            copy_mode(image, path.targetInfo) :
                            copy_mode(image, image_mode);
          }
          path.sourceInfo.modeInfoIdx = (source << 16) | (path.sourceInfo.modeInfoIdx & 0xffff);
          path.targetInfo.modeInfoIdx = ((target == 0xffff ? target : copy_mode(target, path.targetInfo)) << 16) | image_index;
        } else {
          path.sourceInfo.modeInfoIdx = copy_mode(path.sourceInfo.modeInfoIdx, path.sourceInfo);
          if (path.targetInfo.modeInfoIdx != DISPLAYCONFIG_PATH_MODE_IDX_INVALID) {
            path.targetInfo.modeInfoIdx = copy_mode(path.targetInfo.modeInfoIdx, path.targetInfo);
          }
        }
        rebound.paths.push_back(path);
      }
      return rebound;
    }

    /** @brief Use one surviving monitor as the primary when the original primary is offline. */
    bool anchor_at_primary(desktop_t &desktop) {
      const auto source = path_mode(desktop, desktop.paths.front(), DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE);
      const auto origin = source->sourceMode.position;
      if (std::any_of(desktop.modes.begin(), desktop.modes.end(), [](const auto &mode) {
            return mode.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE && mode.sourceMode.position.x == 0 && mode.sourceMode.position.y == 0;
          })) {
        return true;
      }
      for (auto &mode : desktop.modes) {
        if (mode.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
          continue;
        }
        auto &position = mode.sourceMode.position;
        const auto x = static_cast<long long>(position.x) - origin.x;
        const auto y = static_cast<long long>(position.y) - origin.y;
        if (x < (std::numeric_limits<LONG>::min)() || x > (std::numeric_limits<LONG>::max)() || y < (std::numeric_limits<LONG>::min)() || y > (std::numeric_limits<LONG>::max)()) {
          return false;
        }
        position = {static_cast<LONG>(x), static_cast<LONG>(y)};
      }
      return true;
    }

    /** @brief Submit a queried layout without changing the Windows display database. */
    LONG apply_layout(const display_api_t &api, desktop_t &layout, UINT32 awareness, UINT32 extra = 0) {
      UINT32 flags = SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | extra;
      if (awareness & QDC_VIRTUAL_MODE_AWARE) {
        flags |= SDC_VIRTUAL_MODE_AWARE;
      }
      if (awareness & QDC_VIRTUAL_REFRESH_RATE_AWARE) {
        flags |= SDC_VIRTUAL_REFRESH_RATE_AWARE;
      }
      return api.apply(static_cast<UINT32>(layout.paths.size()), layout.paths.data(), static_cast<UINT32>(layout.modes.size()), layout.modes.data(), flags);
    }

    /** @brief Require both a hardware parent and a non-virtual connector for a live output. */
    bool physical_output(const display_api_t &api, const DISPLAYCONFIG_PATH_INFO &path) {
      return path.targetInfo.targetAvailable && path.targetInfo.outputTechnology != DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL &&
             api.identify(monitor_name(api, path)) == monitor_kind_t::physical;
    }

    /** @brief Activate a connected hardware target using the driver's preferred timing. */
    LONG activate_physical(const display_api_t &api, DISPLAYCONFIG_PATH_INFO path) {
      path.flags = DISPLAYCONFIG_PATH_ACTIVE;
      path.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
      path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
      path.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
      path.targetInfo.scaling = DISPLAYCONFIG_SCALING_PREFERRED;
      path.targetInfo.refreshRate = {};
      path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_UNSPECIFIED;
      return api.apply(1, &path, 0, nullptr, SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
    }

    /** @brief Verify the original target assignments, rotation, desktop dimensions, refresh and placement. */
    bool matches_layout(const desktop_t &active, const desktop_t &expected) {
      if (active.paths.size() != expected.paths.size()) {
        return false;
      }
      return std::all_of(expected.paths.begin(), expected.paths.end(), [&](const auto &wanted) {
        const auto match = std::find_if(active.paths.begin(), active.paths.end(), [&](const auto &path) {
          return same_target(path, wanted) && same_source(path, wanted);
        });
        if (match == active.paths.end() || match->targetInfo.rotation != wanted.targetInfo.rotation || (match->flags & DISPLAYCONFIG_PATH_BOOST_REFRESH_RATE) != (wanted.flags & DISPLAYCONFIG_PATH_BOOST_REFRESH_RATE)) {
          return false;
        }
        const auto observed = current_mode(active, *match);
        const auto requested = current_mode(expected, wanted);
        if (!observed || !requested || !same_mode(*observed, *requested)) {
          return false;
        }
        const auto &actual_source = path_mode(active, *match, DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)->sourceMode;
        const auto &wanted_source = path_mode(expected, wanted, DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)->sourceMode;
        return actual_source.position.x == wanted_source.position.x && actual_source.position.y == wanted_source.position.y;
      });
    }

    /** @brief Isolate an indirect display using an existing complete timing, then select a driver-advertised mode. */
    bool activate_driver_mode(const display_api_t &api, DISPLAYCONFIG_PATH_INFO path, const mode_t &mode, std::string &error, std::stop_token stop) {
      desktop_t active;
      auto status = read_desktop(api, QDC_ONLY_ACTIVE_PATHS, active);
      if (status != ERROR_SUCCESS) {
        error = ccd_error("Current target timing query", status);
        return false;
      }
      auto same_target = [&](const auto &item) {
        return same_adapter(item.targetInfo.adapterId, path.targetInfo.adapterId) && item.targetInfo.id == path.targetInfo.id;
      };
      const auto current = std::find_if(active.paths.begin(), active.paths.end(), same_target);
      DISPLAYCONFIG_MODE_INFO timing[2] {};
      UINT32 count = 0;
      if (current != active.paths.end() && current->sourceInfo.modeInfoIdx < active.modes.size() && current->targetInfo.modeInfoIdx < active.modes.size()) {
        path = *current;
        timing[0] = active.modes[path.sourceInfo.modeInfoIdx];
        timing[1] = active.modes[path.targetInfo.modeInfoIdx];
        timing[0].sourceMode.position = {};
        path.sourceInfo.modeInfoIdx = 0;
        path.targetInfo.modeInfoIdx = 1;
        count = 2;
      } else {
        path.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        path.targetInfo.refreshRate = {};
        path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_UNSPECIFIED;
      }
      path.flags = DISPLAYCONFIG_PATH_ACTIVE;
      if (stop.stop_requested()) {
        error = "Virtual display preparation was canceled";
        return false;
      }
      status = api.apply(1, &path, count, count ? timing : nullptr, SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
      if (status != ERROR_SUCCESS) {
        error = ccd_error("Isolating virtual display with its driver timing", status);
        return false;
      }
      // An indirect display can publish a mode before GDI is ready to switch to it.
      // Recheck the isolated target before each retry since GDI names can be reused.
      for (unsigned attempt = 0; !stop.stop_requested(); ++attempt) {
        status = read_desktop(api, QDC_ONLY_ACTIVE_PATHS, active);
        if (status == ERROR_SUCCESS && (active.paths.size() != 1 || !same_target(active.paths.front())) && attempt < 10) {
          // Indirect adapters often reuse target 256. Windows may accept the request
          // but leave the other adapter active. Reassert the exact topology once.
          if (attempt == 5 && active.paths.size() == 1 && active.paths.front().targetInfo.id == path.targetInfo.id && !same_target(active.paths.front())) {
            auto exact = path;
            exact.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
            exact.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
            exact.targetInfo.refreshRate = {};
            exact.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_UNSPECIFIED;
            api.apply(1, &exact, 0, nullptr, SDC_APPLY | SDC_TOPOLOGY_SUPPLIED | SDC_ALLOW_PATH_ORDER_CHANGES);
          }
          api.wait(100);
          continue;
        }
        if (status != ERROR_SUCCESS || active.paths.size() != 1 || !same_target(active.paths.front())) {
          error = status == ERROR_SUCCESS ? "Windows did not activate the dedicated virtual adapter" : ccd_error("Verifying isolated virtual display", status);
          error += "; expected adapter " + std::to_string(path.targetInfo.adapterId.LowPart) + " target " + std::to_string(path.targetInfo.id);
          error += ", active paths " + std::to_string(active.paths.size());
          for (const auto &item : active.paths) {
            error += " [" + source_name(api, item) + " adapter " + std::to_string(item.targetInfo.adapterId.LowPart) + " target " + std::to_string(item.targetInfo.id) + "]";
          }
          return false;
        }
        auto observed = current_mode(active, active.paths.front());
        if (observed && same_mode(*observed, mode)) {
          return true;
        }
        auto name = device_info<DISPLAYCONFIG_SOURCE_DEVICE_NAME>(api, DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, active.paths.front().sourceInfo);
        if (!name.viewGdiDeviceName[0]) {
          error = "The isolated virtual monitor has no GDI source";
          return false;
        }
        DEVMODEW advertised {};
        advertised.dmSize = sizeof(advertised);
        bool advertised_mode = false;
        for (DWORD i = 0; api.enum_mode(name.viewGdiDeviceName, i, &advertised); ++i) {
          if (stop.stop_requested()) {
            error = "Virtual display preparation was canceled";
            return false;
          }
          if (advertised.dmPelsWidth != mode.width || advertised.dmPelsHeight != mode.height || advertised.dmDisplayFrequency != static_cast<DWORD>(std::lround(mode.refresh_rate))) {
            continue;
          }
          advertised_mode = true;
          advertised.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
          status = api.change_mode(name.viewGdiDeviceName, &advertised, nullptr, CDS_TEST, nullptr);
          if (status == DISP_CHANGE_SUCCESSFUL && !stop.stop_requested()) {
            status = api.change_mode(name.viewGdiDeviceName, &advertised, nullptr, 0, nullptr);
          }
          if (status == DISP_CHANGE_FAILED && attempt < 10) {
            break;
          }
          if (status != DISP_CHANGE_SUCCESSFUL) {
            error = ccd_error("Setting virtual monitor driver timing", status);
            return false;
          }
          return true;
        }
        if (!advertised_mode) {
          error = "The isolated virtual monitor does not advertise the requested timing";
          return false;
        }
        api.wait(100);
      }
      error = "Virtual display preparation was canceled";
      return false;
    }

    /** @brief Fixed-width journal header. Record sizes reject incompatible Windows SDK ABIs. */
    struct journal_header_t {
      UINT32 magic;  ///< Signature identifying this specific recovery format.
      UINT32 version;  ///< Version of the serialized records.
      UINT32 path_size;  ///< Windows ABI size of one path.
      UINT32 mode_size;  ///< Windows ABI size of one mode.
      UINT32 paths;  ///< Number of paths and stable monitor name records.
      UINT32 modes;  ///< Number of records in the shared mode table.
      UINT32 awareness;  ///< Original CCD query awareness flags.
      UINT32 checksum;  ///< Hash of all bytes with this field cleared.
    };

    constexpr UINT32 journal_magic = 0x44435353;  ///< "SSCD" in little endian.
    constexpr UINT32 max_paths = 256;  ///< Conservative bound before allocating from a file.
    using monitor_record_t = std::array<wchar_t, 128>;  ///< Size of DISPLAYCONFIG_TARGET_DEVICE_NAME::monitorDevicePath.

    /** @brief Detect accidental corruption of the file header and payload. */
    UINT32 checksum(const std::vector<BYTE> &bytes) {
      UINT32 hash = 2166136261u;
      for (auto byte : bytes) {
        hash = (hash ^ byte) * 16777619u;
      }
      return hash;
    }

    /** @brief Append a span of plain Windows records to a journal buffer. */
    template<class T>
    void append(std::vector<BYTE> &bytes, const T *data, size_t count) {
      static_assert(std::is_trivially_copyable_v<T>);
      const auto first = reinterpret_cast<const BYTE *>(data);
      bytes.insert(bytes.end(), first, first + count * sizeof(T));
    }

    /** @brief Close a live session's exclusive recovery-file lease. */
    struct close_handle_t {
      /** @brief Release the Windows handle and its delete-on-close lock file. */
      void operator()(void *handle) const {
        CloseHandle(handle);
      }
    };
  }  // namespace

  /** @brief Original desktop and stable identities needed to rebind re-enumerated monitors. */
  struct layout_t::snapshot_t {
    desktop_t desktop;  ///< Unmodified output from the original active-path query.
    std::vector<std::wstring> monitors;  ///< Monitor interface paths aligned with the original paths.
    UINT32 awareness {};  ///< Query awareness flags supported by this version of Windows.
    mode_t host {};  ///< Selected pre-switch capture mode.
    bool archive {};  ///< Retire a disconnected virtual-only journal without deleting it.
    bool replacement {};  ///< Never reconnect using a different desktop's saved mode.
    bool verified {};  ///< A successful restore has verified that physical monitors are back.
    std::vector<std::optional<bool>> original_hdr;  ///< Read-only checks for the pre-session monitors, indexed by stable identity.
    DISPLAYCONFIG_PATH_INFO virtual_path {};  ///< Last successfully activated adapter and target.
    std::wstring virtual_monitor;  ///< Interface name pinned before activating the owned target.
    mode_t virtual_mode {};  ///< Verified desktop timing required before color changes.
    unsigned hdr_writes {};  ///< Bound reapplication if a driver repeatedly resets HDR during capture creation.
    std::vector<size_t> fallback_online;  ///< Connected original monitors when a usable replacement layout was verified.
    std::unique_ptr<void, close_handle_t> lease;  ///< Prevent a second Sunshine process from recovering a live session.
    std::unique_ptr<snapshot_t> previous;  ///< Live paths before handoff, never serialized into the physical journal.

    /** @brief Reattach the previous desktop only if every original endpoint is still available. */
    void return_outputs(const display_api_t &api) const {
      if (!previous) {
        return;
      }
      desktop_t all;
      if (read_desktop(api, QDC_ALL_PATHS | awareness, all) != ERROR_SUCCESS) {
        BOOST_LOG(warning) << "Super Screen: cannot enumerate previous outputs";
        return;
      }
      std::vector<std::vector<const DISPLAYCONFIG_PATH_INFO *>> candidates(previous->monitors.size());
      for (const auto &path : all.paths) {
        if (path.targetInfo.targetAvailable) {
          const auto name = monitor_name(api, path);
          for (size_t i = 0; i < candidates.size(); ++i) {
            if (!_wcsicmp(previous->monitors[i].c_str(), name.c_str())) {
              candidates[i].push_back(&path);
            }
          }
        }
      }
      auto layout = rebind_layout(previous->desktop, assign_sources(previous->desktop, candidates));
      if (layout.paths.size() != candidates.size()) {
        BOOST_LOG(info) << "Super Screen: previous outputs no longer available, retaining physical desktop";
        return;
      }
      desktop_t active;
      if (apply_layout(api, layout, awareness) != ERROR_SUCCESS || read_desktop(api, QDC_ONLY_ACTIVE_PATHS | awareness, active) != ERROR_SUCCESS || !matches_layout(active, layout)) {
        BOOST_LOG(warning) << "Super Screen: could not verify previous outputs after handoff";
      } else {
        BOOST_LOG(info) << "Super Screen: restored pre-stream display layout";
      }
    }

    /** @brief Remove only positively identified virtual paths before the normal snapshot checks. */
    bool prepare_physical(const display_api_t &api, std::stop_token stop, std::string &error) {
      auto before = std::make_unique<snapshot_t>();
      before->awareness = awareness;
      std::vector<const DISPLAYCONFIG_PATH_INFO *> physical;
      bool has_virtual = false;
      for (const auto &path : desktop.paths) {
        auto name = monitor_name(api, path);
        const auto kind = api.identify(name);
        const bool indirect = path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL;
        if (!path.targetInfo.targetAvailable || name.empty() || (!indirect && kind == monitor_kind_t::unknown)) {
          error = "Cannot identify an active monitor for display handoff";
          return false;
        }
        const bool detach = indirect || kind == monitor_kind_t::virtual_display;
        has_virtual |= detach;
        physical.push_back(detach ? nullptr : &path);
        before->monitors.push_back(std::move(name));
      }
      if (!has_virtual) {
        return true;
      }
      before->desktop = std::move(desktop);
      if (!before->valid() || stop.stop_requested()) {
        error = "Cannot safely switch the current desktop";
        return false;
      }
      auto expected = rebind_layout(before->desktop, physical);
      LONG status;
      if (expected.paths.empty()) {
        desktop_t all;
        if (read_desktop(api, QDC_ALL_PATHS | awareness, all) != ERROR_SUCCESS) {
          error = "Cannot enumerate connected physical monitors";
          return false;
        }
        const auto candidate = std::find_if(all.paths.begin(), all.paths.end(), [&](const auto &path) {
          return physical_output(api, path);
        });
        if (candidate == all.paths.end()) {
          error = "No connected physical monitor for display handoff";
          return false;
        }
        status = activate_physical(api, *candidate);
      } else {
        if (!anchor_at_primary(expected)) {
          error = "Cannot position the physical desktop";
          return false;
        }
        status = apply_layout(api, expected, awareness);
      }
      if (status != ERROR_SUCCESS) {
        error = ccd_error("Physical desktop handoff", status);
        return false;
      }
      previous = std::move(before);
      const auto ready = [&](const auto &path) {
        return physical_output(api, path) && current_mode(desktop, path);
      };
      for (int attempt = 0; attempt < 20 && !stop.stop_requested(); ++attempt) {
        if (read_desktop(api, QDC_ONLY_ACTIVE_PATHS | awareness, desktop) == ERROR_SUCCESS && !desktop.paths.empty() && (expected.paths.empty() || matches_layout(desktop, expected)) && std::all_of(desktop.paths.begin(), desktop.paths.end(), ready)) {
          BOOST_LOG(info) << "Super Screen: virtual outputs detached before physical snapshot";
          return true;
        }
        api.wait(100);
      }
      error = "Physical desktop handoff cancelled or timed out";
      return false;
    }

    /**
     * @brief Verify saved monitor identities, placement and modes.
     * @param api Windows functions used to read the stable monitor interface paths.
     * @param physical Observed desktop containing only the originally active paths.
     * @return True when every original output is still represented by its saved monitor.
     */
    bool matches_originals(const display_api_t &api, const desktop_t &physical) const {
      if (!matches_layout(physical, desktop)) {
        return false;
      }
      for (size_t i = 0; i < desktop.paths.size(); ++i) {
        if (_wcsicmp(monitor_name(api, desktop.paths[i]).c_str(), monitors[i].c_str()) != 0) {
          return false;
        }
      }
      return true;
    }

    /**
     * @brief Re-resolve the exact active virtual path, including its stable identity and timing.
     *
     * @param api Windows display operations for the current desktop.
     * @param extended Require the original displays alongside the virtual target.
     * @param capture Receives the verified GDI source name.
     * @param rediscover Allow a rebuilt target after checking driver ownership.
     * @return The active path if topology, identity and timing agree.
     */
    std::optional<DISPLAYCONFIG_PATH_INFO> capture_path(const display_api_t &api, bool extended, std::string &capture, bool rediscover) {
      desktop_t active;
      if (read_desktop(api, QDC_ONLY_ACTIVE_PATHS | (extended ? awareness : 0), active) != ERROR_SUCCESS || active.paths.size() != (extended ? monitors.size() + 1 : 1)) {
        return std::nullopt;
      }
      const auto find_target = [&](const DISPLAYCONFIG_PATH_INFO &wanted) {
        return std::find_if(active.paths.begin(), active.paths.end(), [&](const auto &path) {
          return path.targetInfo.targetAvailable && same_target(path, wanted);
        });
      };
      auto it = find_target(virtual_path);
      std::wstring replacement;
      if (it == active.paths.end() || _wcsicmp(monitor_name(api, *it).c_str(), virtual_monitor.c_str()) != 0) {
        // An adapter restart can invalidate both the LUID and the monitor path.
        // Only a new match against the owned PnP instance can authorize rebinding.
        DISPLAYCONFIG_PATH_INFO owned {};
        if (!rediscover || !api.locate(owned.targetInfo.adapterId, owned.targetInfo.id)) {
          return std::nullopt;
        }
        it = find_target(owned);
        if (it == active.paths.end()) {
          return std::nullopt;
        }
        replacement = monitor_name(api, *it);
        if (replacement.empty() || std::any_of(monitors.begin(), monitors.end(), [&](const auto &original) {
              return _wcsicmp(original.c_str(), replacement.c_str()) == 0;
            })) {
          return std::nullopt;
        }
      }
      const auto timing = current_mode(active, *it);
      if (!timing || !same_mode(*timing, virtual_mode)) {
        return std::nullopt;
      }
      const auto target = *it;
      if (extended) {
        active.paths.erase(it);
        if (!matches_originals(api, active) || std::any_of(active.paths.begin(), active.paths.end(), [&](const auto &path) {
              return same_source(path, target);
            })) {
          return std::nullopt;
        }
      }
      auto name = source_name(api, target);
      if (name.empty()) {
        return std::nullopt;
      }
      if (!replacement.empty()) {
        virtual_path = target;
        virtual_monitor = std::move(replacement);
        BOOST_LOG(info) << "Super Screen HDR: rebound owned display to " << name << " adapter=" << target.targetInfo.adapterId.HighPart
                        << ':' << target.targetInfo.adapterId.LowPart << " target=" << target.targetInfo.id;
      }
      capture = std::move(name);
      return target;
    }

    /**
     * @brief Check Windows restored the saved per-monitor preference without writing to any original output.
     *
     * @param api Windows display operations for the current desktop.
     * @param active Restored desktop to compare against the snapshot.
     */
    void check_original_hdr(const display_api_t &api, const desktop_t &active) const {
      // Recovery journals predate HDR. They never modify the original monitors' color preferences either.
      if (original_hdr.empty()) {
        return;
      }
      for (const auto &path : active.paths) {
        const auto name = monitor_name(api, path);
        const auto it = std::find_if(monitors.begin(), monitors.end(), [&](const auto &monitor) {
          return _wcsicmp(name.c_str(), monitor.c_str()) == 0;
        });
        if (it == monitors.end()) {
          continue;
        }
        const auto expected = original_hdr[it - monitors.begin()];
        if (!expected) {
          continue;
        }
        const auto state = color_state(api, path);
        if (state.status != ERROR_SUCCESS || !state.supported || state.enabled != *expected || state.active != *expected) {
          BOOST_LOG(warning) << "Super Screen: original HDR not confirmed on " << source_name(api, path) << " saved=" << *expected
                             << " enabled=" << state.enabled << " active=" << state.active << " status=" << state.status << " (original left untouched)";
        } else {
          BOOST_LOG(info) << "Super Screen: original HDR verified on " << source_name(api, path) << " active=" << state.active;
        }
      }
    }

    /**
     * @brief Acquire exclusive ownership; Windows releases this lease even after abrupt termination.
     *
     * @param path Dedicated desktop recovery file.
     * @param error Receives a diagnostic on failure.
     * @return True when this instance holds the exclusive journal lock.
     */
    bool acquire(const std::filesystem::path &path, std::string &error) {
      auto lock = path;
      lock += L".lock";
      const auto handle = CreateFileW(lock.c_str(), GENERIC_READ | DELETE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
      if (handle == INVALID_HANDLE_VALUE) {
        error = ccd_error("Exclusive super screen recovery lock", GetLastError());
        return false;
      }
      lease.reset(handle);
      return true;
    }

    /**
     * @brief Validate every CCD reference and stable identity before replaying a disk snapshot.
     *
     * @return True when all saved paths, modes and monitor identities are consistent.
     */
    bool valid() const {
      if (desktop.paths.empty() || desktop.paths.size() > max_paths || desktop.modes.empty() || desktop.modes.size() > 3 * desktop.paths.size() || monitors.size() != desktop.paths.size() || (awareness & ~(QDC_VIRTUAL_MODE_AWARE | QDC_VIRTUAL_REFRESH_RATE_AWARE))) {
        return false;
      }
      for (size_t i = 0; i < desktop.paths.size(); ++i) {
        const auto &path = desktop.paths[i];
        if (monitors[i].empty() || monitors[i].size() >= monitor_record_t {}.size() || !(path.flags & DISPLAYCONFIG_PATH_ACTIVE) || std::any_of(monitors.begin(), monitors.begin() + i, [&](const auto &name) {
              return _wcsicmp(name.c_str(), monitors[i].c_str()) == 0;
            })) {
          return false;
        }
        const auto source = path_mode(desktop, path, DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE);
        if (!source || source->id != path.sourceInfo.id || !same_adapter(source->adapterId, path.sourceInfo.adapterId) || !source->sourceMode.width || !source->sourceMode.height || !current_mode(desktop, path)) {
          return false;
        }
        const bool virt = path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE;
        if (virt && !(awareness & QDC_VIRTUAL_MODE_AWARE)) {
          return false;
        }
        const UINT32 target_index = virt ? path.targetInfo.modeInfoIdx >> 16 : path.targetInfo.modeInfoIdx;
        if (target_index != (virt ? 0xffffU : DISPLAYCONFIG_PATH_MODE_IDX_INVALID)) {
          const auto target = path_mode(desktop, path, DISPLAYCONFIG_MODE_INFO_TYPE_TARGET);
          if (!target || target->id != path.targetInfo.id || !same_adapter(target->adapterId, path.targetInfo.adapterId)) {
            return false;
          }
        }
        const UINT32 image = path.targetInfo.modeInfoIdx & 0xffff;
        if (virt && image != 0xffff && (image >= desktop.modes.size() || desktop.modes[image].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_DESKTOP_IMAGE)) {
          return false;
        }
      }
      return true;
    }

    /**
     * @brief Flush a complete snapshot to a sibling file and publish it atomically without replacing a pending journal.
     *
     * @param path Dedicated desktop recovery file.
     * @param error Receives a diagnostic on failure.
     * @return True when the complete snapshot has been published.
     */
    bool write(const std::filesystem::path &path, std::string &error) const {
      journal_header_t header {journal_magic, 1, sizeof(DISPLAYCONFIG_PATH_INFO), sizeof(DISPLAYCONFIG_MODE_INFO), static_cast<UINT32>(desktop.paths.size()), static_cast<UINT32>(desktop.modes.size()), awareness, 0};
      std::vector<BYTE> bytes;
      append(bytes, &header, 1);
      append(bytes, desktop.paths.data(), desktop.paths.size());
      append(bytes, desktop.modes.data(), desktop.modes.size());
      for (const auto &monitor : monitors) {
        monitor_record_t name {};
        std::copy(monitor.begin(), monitor.end(), name.begin());
        append(bytes, name.data(), name.size());
      }
      header.checksum = checksum(bytes);
      std::memcpy(bytes.data(), &header, sizeof(header));
      auto temporary = path;
      temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()) + L".tmp";
      HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (file == INVALID_HANDLE_VALUE) {
        error = ccd_error("Recovery file creation", GetLastError());
        return false;
      }
      DWORD written {};
      bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) && written == bytes.size() && FlushFileBuffers(file);
      auto status = GetLastError();
      CloseHandle(file);
      if (ok) {
        ok = MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH);
        status = GetLastError();
      }
      if (!ok) {
        DeleteFileW(temporary.c_str());
        error = ccd_error("Recovery file publication", status);
      }
      return ok;
    }

    /**
     * @brief Decode a bounded, versioned journal without issuing any display configuration calls.
     *
     * @param path Dedicated desktop recovery file.
     * @param error Receives a diagnostic on failure.
     * @return True when the snapshot was read and validated.
     */
    bool read(const std::filesystem::path &path, std::string &error) {
      std::ifstream file(path, std::ios::binary | std::ios::ate);
      const auto size = file.tellg();
      constexpr auto limit = sizeof(journal_header_t) + max_paths * (sizeof(DISPLAYCONFIG_PATH_INFO) + 3 * sizeof(DISPLAYCONFIG_MODE_INFO) + sizeof(monitor_record_t));
      error = "Invalid or unreadable super screen recovery file";
      if (size < static_cast<std::streamoff>(sizeof(journal_header_t)) || size > static_cast<std::streamoff>(limit)) {
        return false;
      }
      std::vector<BYTE> bytes(static_cast<size_t>(size));
      file.seekg(0);
      if (!file.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        return false;
      }
      journal_header_t header;
      std::memcpy(&header, bytes.data(), sizeof(header));
      const auto expected = header.checksum;
      header.checksum = 0;
      std::memcpy(bytes.data(), &header, sizeof(header));
      if (header.magic != journal_magic || header.version != 1 || header.path_size != sizeof(DISPLAYCONFIG_PATH_INFO) || header.mode_size != sizeof(DISPLAYCONFIG_MODE_INFO) || !header.paths || header.paths > max_paths || !header.modes || header.modes > 3 * header.paths || bytes.size() != sizeof(header) + header.paths * (sizeof(DISPLAYCONFIG_PATH_INFO) + sizeof(monitor_record_t)) + header.modes * sizeof(DISPLAYCONFIG_MODE_INFO) || checksum(bytes) != expected) {
        return false;
      }
      auto payload = std::span<const BYTE>(bytes).subspan(sizeof(header));
      auto take = [&]<class T>(T *out, size_t count) {
        const auto length = count * sizeof(T);
        std::memcpy(out, payload.data(), length);
        payload = payload.subspan(length);
      };
      awareness = header.awareness;
      desktop.paths.resize(header.paths);
      desktop.modes.resize(header.modes);
      take(desktop.paths.data(), header.paths);
      take(desktop.modes.data(), header.modes);
      for (UINT32 i = 0; i < header.paths; ++i) {
        monitor_record_t name;
        take(name.data(), name.size());
        auto end = std::find(name.begin(), name.end(), L'\0');
        if (end == name.end()) {
          return false;
        }
        monitors.emplace_back(name.begin(), end);
      }
      if (!valid()) {
        return false;
      }
      // Version 1 journals contain the complete layout but no selected capture source.
      for (const auto &path : desktop.paths) {
        const auto &position = path_mode(desktop, path, DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)->sourceMode.position;
        if (position.x == 0 && position.y == 0) {
          host = *current_mode(desktop, path);
          break;
        }
      }
      error.clear();
      return true;
    }
  };

  layout_t::layout_t(display_api_t api, bool preserve_originals):
      preserve_originals(preserve_originals),
      api(api) {}

  layout_t::~layout_t() {
    if (snapshot && (!snapshot->virtual_monitor.empty() || recovery_path.empty())) {
      std::string error;
      // Only the driver owner can confirm the dedicated adapter has also been disabled.
      restore(error, !recovery_path.empty());
    }
  }

  void layout_t::set_recovery_path(std::filesystem::path path) {
    if (!snapshot) {
      recovery_path = std::move(path);
    }
  }

  bool layout_t::has_saved_layout() const {
    if (snapshot || recovery_path.empty()) {
      return !!snapshot;
    }
    if (GetFileAttributesW(recovery_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
      return true;
    }
    const auto status = GetLastError();
    return status != ERROR_FILE_NOT_FOUND && status != ERROR_PATH_NOT_FOUND;
  }

  bool layout_t::saved_host(mode_t &host_mode, std::string &error) const {
    error.clear();
    if (!snapshot || !snapshot->host.width || snapshot->replacement || snapshot->archive || std::any_of(snapshot->monitors.begin(), snapshot->monitors.end(), [&](const auto &name) {
          return api.identify(name) == monitor_kind_t::virtual_display;
        })) {
      error = "A recovered layout must be restored before saving another";
      return false;
    }
    host_mode = snapshot->host;
    return true;
  }

  bool layout_t::save(const std::string &capture_gdi_name, mode_t &host_mode, std::string &error, std::stop_token stop) {
    error.clear();
    if (snapshot) {
      return saved_host(host_mode, error);
    }
    if (has_saved_layout()) {
      error = "A previous super screen layout must be restored before saving another";
      return false;
    }
    auto original = std::make_unique<snapshot_t>();
    if (!recovery_path.empty() && !original->acquire(recovery_path, error)) {
      return false;
    }
    LONG status = ERROR_INVALID_PARAMETER;
    for (auto awareness : {QDC_VIRTUAL_MODE_AWARE | QDC_VIRTUAL_REFRESH_RATE_AWARE, QDC_VIRTUAL_MODE_AWARE, 0}) {
      original->awareness = awareness;
      status = read_desktop(api, QDC_ONLY_ACTIVE_PATHS | awareness, original->desktop);
      if (status != ERROR_INVALID_PARAMETER && status != ERROR_NOT_SUPPORTED) {
        break;
      }
    }
    if (status != ERROR_SUCCESS) {
      error = ccd_error("Original desktop query", status);
      return false;
    }

    auto rollback = util::fail_guard([&] {
      original->return_outputs(api);
    });
    if (!preserve_originals && !original->prepare_physical(api, stop, error)) {
      return false;
    }
    std::optional<mode_t> primary, selected;
    for (const auto &path : original->desktop.paths) {
      auto name = monitor_name(api, path);
      auto mode = current_mode(original->desktop, path);
      if (!path.targetInfo.targetAvailable || name.empty() || !mode) {
        error = "Cannot identify an active monitor or its mode for restoration";
        return false;
      }
      if (path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL || api.identify(name) != monitor_kind_t::physical) {
        error = "Cannot save a virtual or unidentified display as the original desktop";
        return false;
      }
      original->monitors.push_back(std::move(name));
      const auto color = color_state(api, path);
      original->original_hdr.push_back(color.status == ERROR_SUCCESS && color.supported ? std::optional {color.enabled} : std::nullopt);
      const auto position = path_mode(original->desktop, path, DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)->sourceMode.position;
      if (!primary && position.x == 0 && position.y == 0) {
        primary = mode;
      }
      if (!capture_gdi_name.empty() && _stricmp(capture_gdi_name.c_str(), source_name(api, path).c_str()) == 0) {
        selected = mode;
      }
    }
    if (!selected && !primary) {
      error = "Cannot identify the capture display or primary desktop";
      return false;
    }
    if (!original->valid()) {
      error = "Original display layout cannot be represented in the recovery snapshot";
      return false;
    }
    desktop_t confirmed;
    if (read_desktop(api, QDC_ONLY_ACTIVE_PATHS | original->awareness, confirmed) != ERROR_SUCCESS || !original->matches_originals(api, confirmed)) {
      error = "The original desktop changed while taking the snapshot";
      return false;
    }
    host_mode = original->host = selected ? *selected : *primary;
    if (stop.stop_requested()) {
      error = "Display handoff cancelled";
      return false;
    }
    if (!recovery_path.empty() && !original->write(recovery_path, error)) {
      return false;
    }
    rollback.disable();
    snapshot = std::move(original);
    return true;
  }

  bool layout_t::activate(LUID adapter, UINT32 target, const mode_t &mode, std::string &capture_gdi_name, std::string &error, std::stop_token stop) {
    error.clear();
    capture_gdi_name.clear();
    if (!snapshot) {
      error = "The original desktop has not been saved";
      return false;
    }
    snapshot->verified = false;
    auto fail = [&](std::string reason) {
      error = std::move(reason);
      return false;
    };
    if (!mode.width || !mode.height || !std::isfinite(mode.refresh_rate) || mode.refresh_rate < 0.001 || mode.refresh_rate > (std::numeric_limits<UINT32>::max)() / 1000.0) {
      return fail("Invalid virtual monitor mode");
    }
    auto matches = [&](const DISPLAYCONFIG_PATH_INFO &path) {
      return path.targetInfo.targetAvailable && same_adapter(path.targetInfo.adapterId, adapter) && path.targetInfo.id == target;
    };
    snapshot->virtual_monitor.clear();
    std::optional<DISPLAYCONFIG_PATH_INFO> identified;
    std::wstring identity;
    // On driver restart CCD can publish the target before its monitor interface path.
    // Re-query that exact LUID and target ID; an original physical monitor is a hard failure.
    for (int attempt = 0; attempt < 50 && !identified; ++attempt) {
      if (stop.stop_requested()) {
        return fail("Virtual display preparation was canceled");
      }
      if (attempt) {
        api.wait(100);
      }
      if (stop.stop_requested()) {
        return fail("Virtual display preparation was canceled");
      }
      desktop_t all;
      const auto query = read_desktop(api, QDC_ALL_PATHS, all);
      if (query == ERROR_INSUFFICIENT_BUFFER || query == ERROR_NOT_READY || query == ERROR_RETRY) {
        continue;
      }
      if (query != ERROR_SUCCESS) {
        return fail(ccd_error("Virtual target query", query));
      }
      auto candidate = std::find_if(all.paths.begin(), all.paths.end(), [&](const auto &path) {
        return matches(path) && (path.flags & DISPLAYCONFIG_PATH_ACTIVE);
      });
      if (candidate == all.paths.end()) {
        candidate = std::find_if(all.paths.begin(), all.paths.end(), matches);
      }
      if (candidate == all.paths.end()) {
        continue;
      }
      LONG status {};
      const auto name = monitor_name(api, *candidate, &status);
      if (status == ERROR_NOT_READY || status == ERROR_NOT_FOUND || status == ERROR_DEVICE_NOT_CONNECTED || status == ERROR_GEN_FAILURE || status == ERROR_INVALID_PARAMETER || (status == ERROR_SUCCESS && name.empty())) {
        continue;
      }
      if (status != ERROR_SUCCESS) {
        return fail(ccd_error("Virtual monitor identity query", status));
      }
      if (std::any_of(snapshot->monitors.begin(), snapshot->monitors.end(), [&](const auto &original) {
            return _wcsicmp(original.c_str(), name.c_str()) == 0;
          })) {
        return fail("The specified virtual target belongs to an original monitor");
      }
      identified = *candidate;
      identity = name;
    }
    if (!identified) {
      return fail("Timed out waiting for the specified virtual target's monitor interface path");
    }
    const auto remember_target = [&] {
      snapshot->virtual_path = *identified;
      snapshot->virtual_monitor = std::move(identity);
      snapshot->virtual_mode = mode;
      snapshot->hdr_writes = 0;
      return true;
    };
    if (preserve_originals) {
      return activate_extended(*identified, mode, capture_gdi_name, error, stop) && remember_target();
    }
    auto path = *identified;
    path.flags = DISPLAYCONFIG_PATH_ACTIVE;
    path.sourceInfo.modeInfoIdx = 0;
    path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    path.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
    path.targetInfo.scaling = DISPLAYCONFIG_SCALING_PREFERRED;
    path.targetInfo.refreshRate = {static_cast<UINT32>(std::llround(mode.refresh_rate * 1000)), 1000};
    path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_UNSPECIFIED;
    DISPLAYCONFIG_MODE_INFO source {};
    source.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
    source.id = path.sourceInfo.id;
    source.adapterId = path.sourceInfo.adapterId;
    source.sourceMode = {mode.width, mode.height, DISPLAYCONFIG_PIXELFORMAT_32BPP, {0, 0}};
    if (stop.stop_requested()) {
      return fail("Virtual display preparation was canceled");
    }
    auto status = api.apply(1, &path, 1, &source, SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
    if (status == ERROR_INVALID_PARAMETER || status == ERROR_BAD_CONFIGURATION) {
      if (!activate_driver_mode(api, *identified, mode, error, stop)) {
        return false;
      }
    } else if (status != ERROR_SUCCESS) {
      return fail(ccd_error("Virtual-only layout", status));
    }
    desktop_t active;
    status = read_desktop(api, QDC_ONLY_ACTIVE_PATHS, active);
    if (status != ERROR_SUCCESS) {
      return fail(ccd_error("Virtual monitor verification", status));
    }
    if (stop.stop_requested()) {
      return fail("Virtual display preparation was canceled");
    }
    if (active.paths.size() == 1 && matches(active.paths.front())) {
      auto observed = current_mode(active, active.paths.front());
      if (observed && same_mode(*observed, mode)) {
        capture_gdi_name = source_name(api, active.paths.front());
        if (!capture_gdi_name.empty()) {
          return remember_target();
        }
      }
    }
    return fail("Windows did not activate the requested virtual-only desktop mode");
  }

  bool layout_t::activate_extended(const DISPLAYCONFIG_PATH_INFO &target, const mode_t &mode, std::string &capture, std::string &error, std::stop_token stop) {
    // MttVDD arrives as an extended output on this host. Never resubmit the physical desktop to change its timing.
    bool awaiting_extension = false;
    auto inspect = [&](std::string &name, mode_t &observed) {
      awaiting_extension = false;
      desktop_t active;
      if (read_desktop(api, QDC_ONLY_ACTIVE_PATHS | snapshot->awareness, active) != ERROR_SUCCESS) {
        error = "Cannot read the extended desktop";
        return false;
      }
      const auto it = std::find_if(active.paths.begin(), active.paths.end(), [&](const auto &p) {
        return same_target(p, target) && p.targetInfo.targetAvailable;
      });
      if (it == active.paths.end()) {
        awaiting_extension = snapshot->matches_originals(api, active);
        error = "Dedicated target is not part of the extended desktop";
        return false;
      }
      const auto virtual_path = *it;
      const auto timing = current_mode(active, virtual_path);
      const auto *source = path_mode(active, virtual_path, DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE);
      active.paths.erase(it);
      if (!source || !timing || !snapshot->matches_originals(api, active)) {
        error = "Cannot verify the original monitors and virtual timing";
        return false;
      }
      for (const auto &p : active.paths) {
        const auto &physical = path_mode(active, p, DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)->sourceMode;
        if (same_source(p, virtual_path) || source->sourceMode.position.x < std::int64_t {physical.position.x} + physical.width) {
          error = "Virtual monitor must be a separate extension to the right of the physical desktop";
          return false;
        }
      }
      name = source_name(api, virtual_path);
      observed = *timing;
      if (name.empty()) {
        error = "Virtual monitor has no capture source";
        return false;
      }
      return true;
    };

    std::string name;
    mode_t observed;
    // The target can be enumerable before Windows publishes its extended source.
    for (int attempt = 0; !inspect(name, observed); ++attempt) {
      if (!awaiting_extension || attempt >= 49 || stop.stop_requested()) {
        return false;
      }
      api.wait(100);
    }
    error.clear();
    if (!same_mode(observed, mode) && !stop.stop_requested()) {
      const std::wstring gdi(name.begin(), name.end());
      DEVMODEW advertised {};
      advertised.dmSize = sizeof(advertised);
      bool committed = false;
      for (DWORD i = 0; !stop.stop_requested() && api.enum_mode(gdi.c_str(), i, &advertised); ++i) {
        if (advertised.dmPelsWidth != mode.width || advertised.dmPelsHeight != mode.height || advertised.dmDisplayFrequency != static_cast<DWORD>(std::lround(mode.refresh_rate))) {
          continue;
        }
        advertised.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
        const auto preview = api.change_mode(gdi.c_str(), &advertised, nullptr, CDS_TEST, nullptr);
        if (preview != DISP_CHANGE_SUCCESSFUL) {
          error = ccd_error("Validating the extended virtual monitor timing", preview);
          return false;
        }
        std::string current;
        if (!inspect(current, observed) || current != name || stop.stop_requested()) {
          error = "Extended display changed before timing selection";
          return false;
        }
        const auto result = api.change_mode(gdi.c_str(), &advertised, nullptr, 0, nullptr);
        if (result != DISP_CHANGE_SUCCESSFUL) {
          error = ccd_error("Setting the extended virtual monitor timing", result);
          return false;
        }
        committed = true;
        break;
      }
      if (!committed) {
        error = "Requested extended display timing is unavailable or canceled";
        return false;
      }
    }
    for (int i = 0; i < 10 && !stop.stop_requested(); ++i) {
      std::string current;
      if (!inspect(current, observed) || current != name) {
        error = "Extended desktop changed during timing verification";
        return false;
      }
      if (same_mode(observed, mode)) {
        capture = current;
        return true;
      }
      api.wait(100);
    }
    error = "Requested extended display timing was not verified";
    return false;
  }

  std::optional<bool> layout_t::configure_hdr(bool requested, std::string &capture, std::stop_token stop) {
    if (!snapshot || snapshot->virtual_monitor.empty()) {
      return std::nullopt;
    }
    const auto &target = snapshot->virtual_path.targetInfo;
    BOOST_LOG(info) << "Super Screen HDR: requested=" << requested << " adapter=" << target.adapterId.HighPart << ':' << target.adapterId.LowPart
                    << " target=" << target.id << " mode=" << snapshot->virtual_mode.width << 'x' << snapshot->virtual_mode.height << '@' << snapshot->virtual_mode.refresh_rate;

    // A mode change can replace the GDI source while preserving the CCD monitor.
    // Never use a stale source, a reused target ID or a user preference alone as proof of HDR.
    bool switched = false;
    const auto synchronize = [&](bool enable) -> std::optional<bool> {
      std::optional<DISPLAYCONFIG_PATH_INFO> submitted;
      bool logged = false;
      bool repaired = false;
      color_state_t color {};
      std::optional<bool> pq;
      std::optional<DISPLAYCONFIG_PATH_INFO> path;
      for (unsigned attempt = 0; attempt < 31; ++attempt) {
        if (attempt) {
          api.wait(50);
        }
        if (stop.stop_requested()) {
          return std::nullopt;
        }
        path = snapshot->capture_path(api, preserve_originals, capture, attempt == 3 || attempt == 12 || attempt == 25);
        if (!path) {
          // DisplayConfigSetDeviceInfo can reload the persisted extended desktop. Reassert
          // the virtual-only timing once, after independently locating the owned adapter.
          if (submitted && !preserve_originals && !repaired && (attempt == 2 || attempt == 10 || attempt == 24) && !stop.stop_requested()) {
            LUID adapter {};
            UINT32 id {};
            if (api.locate(adapter, id)) {
              repaired = true;
              const auto mode = snapshot->virtual_mode;
              const auto writes = snapshot->hdr_writes;
              std::string diagnostic;
              BOOST_LOG(info) << "Super Screen HDR: reapplying virtual-only layout after color change";
              if (!activate(adapter, id, mode, capture, diagnostic, stop)) {
                BOOST_LOG(warning) << "Super Screen HDR: layout reapplication failed: " << diagnostic;
                return std::nullopt;
              }
              snapshot->hdr_writes = writes;
            }
          }
          continue;
        }
        color = color_state(api, *path);
        if (color.status != ERROR_SUCCESS) {
          if (attempt < 3 || color.status == ERROR_NOT_READY || color.status == ERROR_RETRY || color.status == ERROR_DEVICE_NOT_CONNECTED) {
            continue;
          }
          BOOST_LOG(warning) << "Super Screen HDR: " << ccd_error("Advanced color query", color.status) << ", using SDR";
          return false;
        }
        if (!logged) {
          BOOST_LOG(info) << "Super Screen HDR: before source=" << capture << " supported=" << color.supported << " policyLimited=" << color.limited
                          << " enabled=" << color.enabled << " active=" << color.active << " bpc=" << color.depth;
          logged = true;
        }
        if (enable && !color.supported && !color.limited && attempt < 3) {
          // Some indirect display drivers publish their timing before the EDID capabilities.
          continue;
        }
        if (!color.supported || (enable && color.limited)) {
          if (enable) {
            BOOST_LOG(warning) << "Super Screen HDR: " << (color.limited ? "blocked by Windows policy" : "target does not support HDR") << ", using SDR";
          }
          return false;
        }
        if ((!submitted || !same_target(*submitted, *path)) && (color.enabled != enable || color.active != enable)) {
          // One initial change, one repair on capture recreation, and at most one SDR rollback.
          if (snapshot->hdr_writes >= (enable ? 2U : 3U)) {
            BOOST_LOG(warning) << "Super Screen HDR: driver did not retain the setting, using SDR";
            return false;
          }
          if (stop.stop_requested()) {
            return std::nullopt;
          }
          ++snapshot->hdr_writes;
          if (!api.set_hdr(*path, enable)) {
            BOOST_LOG(warning) << "Super Screen HDR: Windows rejected HDR=" << enable << " on " << capture << ", using SDR";
            return false;
          }
          submitted = *path;
          switched = true;
          continue;
        }
        if (color.enabled == enable && color.active == enable) {
          pq = api.pq(capture);
          if (pq && *pq == enable) {
            BOOST_LOG(info) << "Super Screen HDR: verified source=" << capture << " enabled=" << color.enabled << " active=" << color.active
                            << " bpc=" << color.depth << " DXGI=" << (*pq ? "PQ/BT.2020" : "SDR");
            return enable;
          }
        }
      }
      if (!path) {
        BOOST_LOG(warning) << "Super Screen HDR: virtual monitor or timing disappeared during verification";
        return std::nullopt;
      }
      BOOST_LOG(warning) << "Super Screen HDR: timed out waiting for HDR=" << enable << " on " << capture << " enabled=" << color.enabled
                         << " active=" << color.active << " status=" << color.status << " DXGI=" << (pq ? (*pq ? "PQ" : "SDR") : "unavailable") << ", using SDR";
      return false;
    };

    auto result = synchronize(requested);
    if (requested && switched && result == false && !stop.stop_requested()) {
      // Undo a partially applied toggle before capture opens. No rollback ever targets a physical monitor.
      result = synchronize(false);
    }
    return result;
  }

  layout_result_t layout_t::restore_physical(std::string &error, bool adapter_released, bool verify_only) {
    error.clear();
    if (!snapshot) {
      if (!has_saved_layout()) {
        return layout_result_t::complete;
      }
      auto pending = std::make_unique<snapshot_t>();
      if (!pending->acquire(recovery_path, error) || !pending->read(recovery_path, error)) {
        return layout_result_t::failed;
      }
      snapshot = std::move(pending);
    }
    snapshot->verified = false;
    snapshot->archive = false;
    snapshot->replacement = false;
    snapshot->virtual_monitor.clear();
    if (preserve_originals) {
      desktop_t active;
      if (recovery_query(api, QDC_ONLY_ACTIVE_PATHS | snapshot->awareness, active) != ERROR_SUCCESS) {
        error = "Cannot verify the physical desktop";
        return layout_result_t::failed;
      }
      if (!adapter_released) {
        return layout_result_t::release_then_verify;
      }
      if (snapshot->matches_originals(api, active)) {
        snapshot->check_original_hdr(api, active);
        snapshot->verified = true;
        return layout_result_t::complete;
      }
      error = "Physical layout differs after virtual adapter release";
      return layout_result_t::failed;
    }
    desktop_t all;
    const auto query = recovery_query(api, QDC_ALL_PATHS | snapshot->awareness, all);
    if (query != ERROR_SUCCESS) {
      error = ccd_error("Restore target query", query);
      return layout_result_t::failed;
    }
    const auto monitor_index = [&](const DISPLAYCONFIG_PATH_INFO &path) {
      const auto name = monitor_name(api, path);
      const auto found = std::find_if(snapshot->monitors.begin(), snapshot->monitors.end(), [&](const auto &original) {
        return _wcsicmp(original.c_str(), name.c_str()) == 0;
      });
      return static_cast<size_t>(found - snapshot->monitors.begin());
    };
    const auto &original = snapshot->desktop;
    const auto count = original.paths.size();
    std::vector<std::vector<const DISPLAYCONFIG_PATH_INFO *>> candidates(count);
    std::vector<std::pair<const DISPLAYCONFIG_PATH_INFO *, size_t>> target_monitors;
    for (const auto &path : all.paths) {
      if (path.targetInfo.targetAvailable) {
        // Each enumerated endpoint belongs to one monitor, even when it has
        // multiple possible source paths or enumeration overlaps a hotplug.
        const auto known = std::find_if(target_monitors.begin(), target_monitors.end(), [&](const auto &entry) {
          return same_target(*entry.first, path);
        });
        const auto index = known == target_monitors.end() ? monitor_index(path) : known->second;
        if (known == target_monitors.end()) {
          target_monitors.emplace_back(&path, index);
          if (index < count && (path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL || api.identify(snapshot->monitors[index]) != monitor_kind_t::physical)) {
            error = "Saved monitor is virtual or its hardware identity cannot be verified";
            return layout_result_t::failed;
          }
        }
        if (index < count) {
          candidates[index].push_back(&path);
        }
      }
    }
    std::vector<size_t> online;
    for (size_t i = 0; i < count; ++i) {
      if (!candidates[i].empty()) {
        online.push_back(i);
      }
    }
    if (online.empty()) {
      error = "No original monitor is available; waiting for its saved layout";
      const auto physical = [&](const DISPLAYCONFIG_PATH_INFO &path) {
        return physical_output(api, path);
      };
      const auto ready = [&](const desktop_t &active) {
        bool primary = false;
        for (const auto &path : active.paths) {
          const auto mode = current_mode(active, path);
          if (!physical(path) || !mode || !mode->width || !mode->height || source_name(api, path).empty()) {
            return false;
          }
          const auto &position = path_mode(active, path, DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)->sourceMode.position;
          primary |= position.x == 0 && position.y == 0;
        }
        return primary;
      };
      desktop_t active;
      const auto read = [&] {
        const auto status = recovery_query(api, QDC_ONLY_ACTIVE_PATHS | snapshot->awareness, active);
        if (status != ERROR_SUCCESS) {
          error = ccd_error("Replacement desktop query", status);
          return false;
        }
        return true;
      };
      if (!read()) {
        return layout_result_t::failed;
      }
      if (!ready(active)) {
        // Never flatten an active desktop on an incomplete identity or mode read.
        if (!active.paths.empty()) {
          LUID adapter {};
          UINT32 target {};
          if (active.paths.size() != 1 || !api.locate(adapter, target) || !same_adapter(active.paths.front().targetInfo.adapterId, adapter) || active.paths.front().targetInfo.id != target) {
            error = "Waiting for a verified physical desktop";
            return layout_result_t::failed;
          }
        }
        const auto candidate = std::find_if(all.paths.begin(), all.paths.end(), physical);
        if (candidate == all.paths.end()) {
          if (std::any_of(all.paths.begin(), all.paths.end(), [&](const auto &path) {
                return path.targetInfo.targetAvailable && path.targetInfo.outputTechnology != DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL &&
                       api.identify(monitor_name(api, path)) == monitor_kind_t::unknown;
              })) {
            error = "Waiting for monitor identities before releasing the virtual display";
            return layout_result_t::failed;
          }
          return layout_result_t::originals_missing;
        }
        if (verify_only) {
          return layout_result_t::failed;
        }
        const auto status = activate_physical(api, *candidate);
        if (status != ERROR_SUCCESS || !read() || !ready(active)) {
          if (status != ERROR_SUCCESS) {
            error = ccd_error("Replacement display activation", status);
          }
          return layout_result_t::failed;
        }
      }
      const auto previous = active;
      std::vector<std::wstring> identities;
      for (const auto &path : previous.paths) {
        identities.push_back(monitor_name(api, path));
      }
      api.wait(250);
      if (!read() || !ready(active) || !matches_layout(active, previous)) {
        error = "Replacement desktop has not settled";
        return layout_result_t::failed;
      }
      for (size_t i = 0; i < previous.paths.size(); ++i) {
        if (identities[i].empty() || _wcsicmp(identities[i].c_str(), monitor_name(api, previous.paths[i]).c_str())) {
          error = "Replacement monitor identity changed during verification";
          return layout_result_t::failed;
        }
      }
      snapshot->replacement = true;
      if (adapter_released && std::all_of(snapshot->monitors.begin(), snapshot->monitors.end(), [&](const auto &name) {
            return api.identify(name) == monitor_kind_t::virtual_display;
          })) {
        snapshot->archive = snapshot->verified = true;
        error.clear();
        return layout_result_t::complete;
      }
      return layout_result_t::replacement_desktop;
    }

    desktop_t active;
    auto read_active = [&] {
      const auto status = recovery_query(api, QDC_ONLY_ACTIVE_PATHS | snapshot->awareness, active);
      if (status != ERROR_SUCCESS) {
        error = ccd_error("Restored layout verification", status);
        return false;
      }
      return true;
    };
    if (!read_active()) {
      return layout_result_t::failed;
    }
    const auto usable_physical_desktop = [&] {
      bool primary = false;
      for (const auto &path : active.paths) {
        const auto index = monitor_index(path);
        const auto mode = current_mode(active, path);
        if (!path.targetInfo.targetAvailable || index == count || !mode || !mode->width || !mode->height || std::none_of(candidates[index].begin(), candidates[index].end(), [&](const auto *candidate) {
              return same_target(path, *candidate);
            })) {
          return false;
        }
        const auto &position = path_mode(active, path, DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)->sourceMode.position;
        if (position.x == 0 && position.y == 0) {
          primary |= !source_name(api, path).empty();
        }
      }
      return primary;
    };

    auto rebound = rebind_layout(original, assign_sources(original, candidates));
    const bool complete = rebound.paths.size() == count;
    const bool can_anchor = complete || (!rebound.paths.empty() && anchor_at_primary(rebound));
    const auto restored = [&] {
      return can_anchor && matches_layout(active, rebound) && usable_physical_desktop();
    };
    const auto verified = [&] {
      // CCD can briefly report the requested layout while a hotplug is still in flight.
      api.wait(250);
      if (!read_active() || !restored()) {
        error = "Restored desktop has not settled";
        return layout_result_t::failed;
      }
      snapshot->check_original_hdr(api, active);
      snapshot->verified = complete;
      if (complete) {
        snapshot->fallback_online.clear();
        error.clear();
        return layout_result_t::complete;
      }
      snapshot->fallback_online = online;
      error = "An original monitor or its source is unavailable for restoration";
      return layout_result_t::physical_only;
    };
    if (restored()) {
      return verified();
    }
    const bool usable = usable_physical_desktop();
    if (verify_only && !usable) {
      error = "Physical desktop not verified after adapter release";
      return layout_result_t::failed;
    }
    if (verify_only || (snapshot->fallback_online == online && usable)) {
      error = "The original display layout remains pending with a usable physical desktop";
      return layout_result_t::physical_only;
    }
    if (can_anchor) {
      const auto status = apply_layout(api, rebound, snapshot->awareness);
      if (!read_active()) {
        return layout_result_t::failed;
      }
      if (restored()) {
        return verified();
      }
      if (status == ERROR_SUCCESS && !usable_physical_desktop()) {
        // An accepted submission is not a reason to immediately force a single output.
        error = "Waiting for Windows to publish the restored desktop";
        return layout_result_t::failed;
      }
    }
    if (!complete && can_anchor && rebound.paths.size() > 1 && active.paths.size() < rebound.paths.size()) {
      // Windows can close gaps and choose supported timings for several surviving monitors.
      apply_layout(api, rebound, snapshot->awareness, SDC_ALLOW_CHANGES);
      if (!read_active()) {
        return layout_result_t::failed;
      }
      if (restored()) {
        return verified();
      }
    }

    std::optional<LONG> fallback_status;
    for (const auto index : online) {
      if (usable_physical_desktop()) {
        break;
      }
      // A disconnected screen can leave gaps or invalidate a saved timing. Ask Windows
      // for a preferred timing on a known original target so capture can resume.
      fallback_status = activate_physical(api, *candidates[index].front());
      if (!read_active()) {
        return layout_result_t::failed;
      }
      if (restored()) {
        return verified();
      }
    }
    if (!usable_physical_desktop()) {
      error = fallback_status && *fallback_status != ERROR_SUCCESS ? ccd_error("Physical display fallback", *fallback_status) : "Windows did not expose a usable physical desktop";
      return layout_result_t::failed;
    }
    snapshot->fallback_online = std::move(online);
    error = "The original display layout remains pending with a usable physical desktop";
    return layout_result_t::physical_only;
  }

  bool layout_t::restore(std::string &error, bool keep_for_driver_release) {
    return restore_physical(error) == layout_result_t::complete && (keep_for_driver_release || finish_recovery(error));
  }

  bool layout_t::finish_recovery(std::string &error) {
    error.clear();
    if (!snapshot || !snapshot->verified) {
      if (has_saved_layout()) {
        error = "The original desktop must be verified before clearing its recovery file";
        return false;
      }
      return true;
    }
    if (!recovery_path.empty() && snapshot->archive) {
      auto archive = recovery_path;
      archive += L".virtual-" + std::to_wstring(GetTickCount64()) + L".bak";
      if (!MoveFileExW(recovery_path.c_str(), archive.c_str(), MOVEFILE_WRITE_THROUGH)) {
        error = ccd_error("Virtual-only recovery file archival", GetLastError());
        return false;
      }
      BOOST_LOG(info) << "Super Screen: archived offline virtual-only layout after verifying the physical desktop";
    } else if (!recovery_path.empty() && !DeleteFileW(recovery_path.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
      error = ccd_error("Restored layout recovery file removal", GetLastError());
      return false;
    }
    snapshot->return_outputs(api);
    snapshot.reset();
    return true;
  }
}  // namespace platf::super_screen
