/**
 * @file src/platform/windows/mtt_display.cpp
 * @brief Configure the Sunshine-owned VirtualDrivers 25.7.23 adapter.
 */
#include "mtt_display.h"

// standard includes
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <vector>

// lib includes
#include <boost/property_tree/xml_parser.hpp>

// platform includes
#include <cfgmgr32.h>
#include <setupapi.h>

namespace platf::super_screen {
  namespace {
    namespace fs = std::filesystem;
    using boost::property_tree::ptree;
    constexpr GUID display_class {0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};  ///< GUID_DEVCLASS_DISPLAY
    constexpr GUID unknown_class {0x4d36e97e, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};  ///< GUID_DEVCLASS_UNKNOWN
    constexpr GUID no_class {};  ///< A devnode without an assigned setup class.

    /** @brief Release a SetupAPI device information set. */
    struct close_info_t {
      /** @brief Destroy the owned information set. */
      void operator()(HDEVINFO handle) const {
        SetupDiDestroyDeviceInfoList(handle);
      }
    };

    using device_set_t = std::unique_ptr<void, close_info_t>;  ///< Scoped SetupAPI information set.

    /** @brief Report an operation and its Win32 error including access failures. */
    void win_error(const char *operation, DWORD code) {
      throw std::system_error(static_cast<int>(code), std::system_category(), operation);
    }

    /** @brief Report a ConfigMgr failure through its corresponding Win32 error. */
    void check_cm(const char *operation, CONFIGRET rc) {
      if (rc != CR_SUCCESS) {
        win_error(operation, CM_MapCrToWin32Err(rc, ERROR_GEN_FAILURE));
      }
    }

    /** @brief Validate and take ownership of a SetupAPI device information set. */
    device_set_t own_set(HDEVINFO set) {
      if (set == INVALID_HANDLE_VALUE) {
        win_error("Open device information set", GetLastError());
      }
      return device_set_t(set);
    }

    /** @brief Identify the sole supported device and its owned settings. */
    struct installation_t {
      DEVINST node;  ///< ConfigMgr handle of the root-enumerated display adapter.
      fs::path settings;  ///< Driver configuration selected by the 64-bit VDDPATH value.
    };

    /** @brief Require ordinary files to avoid following redirected marker or configuration files. */
    bool regular_file(const fs::path &path) {
      const auto attributes = GetFileAttributesW(path.c_str());
      return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY));
    }

    /** @brief Complete the device enumeration before reporting absence or returning a unique match. */
    std::optional<SP_DEVINFO_DATA> find_mtt_device(const device_set_t &devices, bool require_identification) {
      std::optional<SP_DEVINFO_DATA> match;
      for (DWORD index = 0;; ++index) {
        SP_DEVINFO_DATA info {};
        info.cbSize = sizeof(info);
        if (!SetupDiEnumDeviceInfo(devices.get(), index, &info)) {
          const auto status = GetLastError();
          if (status != ERROR_NO_MORE_ITEMS) {
            win_error("Enumerate display devices", status);
          }
          return match;
        }

        DWORD bytes {};
        SetupDiGetDeviceRegistryPropertyW(devices.get(), &info, SPDRP_HARDWAREID, nullptr, nullptr, 0, &bytes);
        if (!bytes) {
          const auto status = GetLastError();
          const bool may_be_display = IsEqualGUID(info.ClassGuid, display_class) ||
                                      IsEqualGUID(info.ClassGuid, unknown_class) ||
                                      IsEqualGUID(info.ClassGuid, no_class);
          if (status == ERROR_INVALID_DATA && (!require_identification || !may_be_display)) {
            continue;
          }
          win_error("Size hardware IDs", status);
        }
        std::vector<wchar_t> ids(bytes / sizeof(wchar_t) + 2, 0);
        DWORD type {}, size {};
        if (!SetupDiGetDeviceRegistryPropertyW(devices.get(), &info, SPDRP_HARDWAREID, &type, reinterpret_cast<BYTE *>(ids.data()), bytes, &size)) {
          win_error("Read hardware IDs", GetLastError());
        }
        const auto length = size / sizeof(wchar_t);
        if (type != REG_MULTI_SZ || size > bytes || size % sizeof(wchar_t) || length < 2 || !ids.front() || ids[length - 1] || ids[length - 2]) {
          if (require_identification) {
            win_error("Validate hardware IDs", ERROR_INVALID_DATA);
          }
          continue;
        }
        bool root = false, alias = false;
        auto id = ids.data();
        for (; *id; id += wcslen(id) + 1) {
          root |= _wcsicmp(id, L"Root\\MttVDD") == 0;
          alias |= _wcsicmp(id, L"MttVDD") == 0;
        }
        if (require_identification && std::any_of(id, ids.data() + length, [](wchar_t ch) {
              return ch != L'\0';
            })) {
          win_error("Validate hardware IDs", ERROR_INVALID_DATA);
        }
        if (require_identification && ((!root && alias) || (root && !IsEqualGUID(info.ClassGuid, display_class)))) {
          throw std::runtime_error("A MttVDD device is installed but its dedicated identity cannot be verified");
        }
        if (root) {
          if (match) {
            throw std::runtime_error("Multiple Root\\MttVDD adapters are installed");
          }
          match = info;
        }
      }
    }

    /** @brief Locate the present root display adapter and validate its ownership. */
    std::optional<installation_t> installation() {
      auto devices = own_set(SetupDiGetClassDevsW(&display_class, L"ROOT", nullptr, DIGCF_PRESENT));
      auto match = find_mtt_device(devices, false);
      if (!match) {
        return std::nullopt;
      }

      BYTE administrators[SECURITY_MAX_SID_SIZE] {};
      DWORD sid_size = sizeof(administrators);
      BOOL admin {};
      if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, administrators, &sid_size) || !CheckTokenMembership(nullptr, administrators, &admin)) {
        win_error("Check permission to manage the MttVDD adapter", GetLastError());
      }
      if (!admin) {
        throw std::runtime_error("Managing the dedicated MttVDD requires Sunbeam to run with administrator rights");
      }
      wchar_t directory[MAX_PATH] {};
      DWORD size = sizeof(directory);
      auto status = RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\MikeTheTech\\VirtualDisplayDriver", L"VDDPATH", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, directory, &size);
      if (status != ERROR_SUCCESS) {
        win_error("Read MttVDD VDDPATH", status);
      }
      const fs::path path(directory);
      auto settings = path / L"vdd_settings.xml";
      if (!path.is_absolute() || !regular_file(path / L"sunshine-super-screen.owner") || !regular_file(settings)) {
        throw std::runtime_error("MttVDD VDDPATH must identify a Sunbeam-owned directory containing the ownership marker and vdd_settings.xml");
      }

      auto key = SetupDiOpenDevRegKey(devices.get(), &*match, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_QUERY_VALUE);
      if (key == INVALID_HANDLE_VALUE) {
        win_error("Open MttVDD driver registry key", GetLastError());
      }
      wchar_t version[64] {};
      size = sizeof(version);
      status = RegGetValueW(key, nullptr, L"DriverVersion", RRF_RT_REG_SZ, nullptr, version, &size);
      RegCloseKey(key);
      if (status != ERROR_SUCCESS || wcscmp(version, L"11.30.4.434") != 0) {
        throw std::runtime_error("Super Screen requires VirtualDrivers 25.7.23 (MttVDD INF version 11.30.4.434)");
      }
      // The installation guide records the assigned PnP instance so a replacement cannot inherit its ownership.
      const auto receipt = path / L"instance.txt";
      if (fs::exists(receipt)) {
        if (!regular_file(receipt)) {
          throw std::runtime_error("The MttVDD installation receipt must be a regular file");
        }
        wchar_t instance[MAX_DEVICE_ID_LEN] {};
        check_cm("Read MttVDD instance ID", CM_Get_Device_IDW(match->DevInst, instance, MAX_DEVICE_ID_LEN, 0));
        std::ifstream input(receipt);
        std::string recorded;
        if (!std::getline(input, recorded) || _wcsicmp(instance, std::wstring(recorded.begin(), recorded.end()).c_str()) != 0) {
          throw std::runtime_error("The current MttVDD instance differs from the Sunbeam installation receipt");
        }
      }
      return installation_t {match->DevInst, std::move(settings)};
    }

    /** @brief Prove removal only when the normal lookup finds no present adapter. */
    void confirm_no_mtt_device() {
      // Include aliases and phantom nodes as the installer does. This scan is
      // unnecessary when the present root adapter has already been verified.
      auto devices = own_set(SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_ALLCLASSES));
      if (find_mtt_device(devices, true)) {
        throw std::runtime_error("A MttVDD device is still installed but no owned adapter is available to disable");
      }
    }

    /** @brief Return whether Windows has disabled the dedicated devnode. */
    bool disabled(DEVINST node) {
      ULONG status {}, problem {};
      check_cm("Read MttVDD status", CM_Get_DevNode_Status(&status, &problem, node, 0));
      return (status & DN_HAS_PROBLEM) && problem == CM_PROB_DISABLED;
    }

    /** @brief Disable just this devnode across reboots, including an already disabled adapter. */
    void disable(DEVINST node) {
      if (!disabled(node)) {
        check_cm("Disable dedicated MttVDD (administrator rights required)", CM_Disable_DevNode(node, CM_DISABLE_PERSIST));
      }
    }

    /** @brief End preparation after session cancellation, leaving any completed changes for recovery. */
    void check_cancellation(std::stop_token stop) {
      if (stop.stop_requested()) {
        throw std::runtime_error("Virtual display preparation was canceled");
      }
    }

    /** @brief Atomically replace the dedicated configuration only when its mode list changes. */
    void configure(const installation_t &device, unsigned width, unsigned height, unsigned hz, std::stop_token stop) {
      const auto &settings = device.settings;
      std::ifstream in(settings, std::ios::binary);
      std::ostringstream xml;
#ifdef SUNSHINE_JOINT_TEST_PRESERVE_DISPLAYS
      constexpr bool allow_new_mode = false;
#else
      constexpr bool allow_new_mode = true;
#endif
      if (!detail::update_mtt_mode(in, xml, width, height, hz, allow_new_mode)) {
        return;
      }
      in.close();
      wchar_t temporary[MAX_PATH] {};
      if (!GetTempFileNameW(settings.parent_path().c_str(), L"vdd", 0, temporary)) {
        win_error("Create temporary MttVDD configuration", GetLastError());
      }
      try {
        std::ofstream out;
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out.open(fs::path(temporary), std::ios::binary);
        out << xml.str();
        out.close();
        check_cancellation(stop);
        disable(device.node);
        if (!ReplaceFileW(settings.c_str(), temporary, nullptr, 0, nullptr, nullptr)) {
          win_error("Replace MttVDD configuration", GetLastError());
        }
      } catch (...) {
        DeleteFileW(temporary);
        throw;
      }
    }

    /** @brief Match a CCD adapter interface to its devnode through SetupAPI. */
    bool matches_adapter(LUID adapter, DEVINST node) {
      DISPLAYCONFIG_ADAPTER_NAME name {};
      name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, sizeof(name), adapter, 0};
      if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS) {
        return false;
      }
      auto devices = own_set(SetupDiCreateDeviceInfoList(nullptr, nullptr));
      SP_DEVICE_INTERFACE_DATA iface {};
      iface.cbSize = sizeof(iface);
      if (!SetupDiOpenDeviceInterfaceW(devices.get(), name.adapterDevicePath, 0, &iface)) {
        return false;
      }
      // The detail sizing call also fills out SP_DEVINFO_DATA.
      SP_DEVINFO_DATA info {};
      info.cbSize = sizeof(info);
      DWORD bytes {};
      SetupDiGetDeviceInterfaceDetailW(devices.get(), &iface, nullptr, 0, &bytes, &info);
      return GetLastError() == ERROR_INSUFFICIENT_BUFFER && info.DevInst == node;
    }

    /** @brief Look for a connected CCD target, including a target outside the current topology. */
    bool locate_target(DEVINST node, LUID &adapter, UINT32 &target) {
      UINT32 paths {}, modes {};
      auto status = GetDisplayConfigBufferSizes(QDC_ALL_PATHS, &paths, &modes);
      if (status != ERROR_SUCCESS) {
        win_error("Get MttVDD display paths in interactive session", status);
      }
      std::vector<DISPLAYCONFIG_PATH_INFO> path_list(paths);
      std::vector<DISPLAYCONFIG_MODE_INFO> mode_list(modes);
      status = QueryDisplayConfig(QDC_ALL_PATHS, &paths, path_list.data(), &modes, mode_list.data(), nullptr);
      if (status == ERROR_INSUFFICIENT_BUFFER) {
        return false;
      }
      if (status != ERROR_SUCCESS) {
        win_error("Query MttVDD display paths in interactive session", status);
      }
      bool found = false;
      for (UINT32 index = 0; index < paths; ++index) {
        const auto &candidate = path_list[index].targetInfo;
        if (!candidate.targetAvailable || !matches_adapter(candidate.adapterId, node)) {
          continue;
        }
        if (found && (candidate.id != target || candidate.adapterId.HighPart != adapter.HighPart || candidate.adapterId.LowPart != adapter.LowPart)) {
          throw std::runtime_error("The dedicated MttVDD adapter exposes multiple connected targets");
        }
        adapter = candidate.adapterId;
        target = candidate.id;
        found = true;
      }
      return found;
    }
  }  // namespace

  bool detail::update_mtt_mode(std::istream &input, std::ostream &output, unsigned width, unsigned height, unsigned hz, bool allow_new_mode) {
    if (!width || !height || !hz) {
      throw std::invalid_argument("MttVDD dimensions and refresh rate must be positive");
    }
    ptree tree;
    boost::property_tree::read_xml(input, tree);
    auto &settings = tree.get_child("vdd_settings");
    if (settings.get<unsigned>("monitors.count") != 1) {
      throw std::runtime_error("The dedicated MttVDD must be configured for one monitor");
    }
    auto &resolutions = settings.get_child("resolutions");
    bool global_rate = false;
    if (auto global = settings.get_child_optional("global")) {
      for (const auto &[key, value] : *global) {
        global_rate |= key == "g_refresh_rate" && value.get_value_optional<double>() == static_cast<double>(hz);
      }
    }
    for (const auto &[key, mode] : resolutions) {
      if (key == "resolution" && mode.get<unsigned>("width") == width && mode.get<unsigned>("height") == height) {
        if (global_rate || std::any_of(mode.begin(), mode.end(), [hz](const ptree::value_type &entry) {
              return entry.first == "refresh_rate" && entry.second.get_value_optional<double>() == static_cast<double>(hz);
            })) {
          return false;
        }
      }
    }
    if (!allow_new_mode) {
      throw std::runtime_error("The requested joint-test mode is not present in the installed driver configuration");
    }
    // Only replace a resolution entry created by Sunshine. Leave vendor and user entries intact.
    for (auto it = resolutions.begin(); it != resolutions.end();) {
      if (it->first == "resolution" && it->second.get<std::string>("<xmlattr>.sunshine", "") == "super-screen") {
        it = resolutions.erase(it);
      } else {
        ++it;
      }
    }
    ptree mode;
    mode.put("<xmlattr>.sunshine", "super-screen");
    mode.put("width", width);
    mode.put("height", height);
    mode.put("refresh_rate", hz);
    resolutions.add_child("resolution", mode);
    boost::property_tree::write_xml(output, tree, boost::property_tree::xml_writer_make_settings<std::string>(' ', 0, "utf-8"));
    return true;
  }

  bool mtt_display_t::available() {
    try {
      return installation().has_value();
    } catch (const std::exception &) {
      return false;
    }
  }

  bool mtt_display_t::current_target(LUID &adapter, UINT32 &target) {
    try {
      const auto device = installation();
      return device && locate_target(device->node, adapter, target);
    } catch (const std::exception &) {
      return false;
    }
  }

  bool mtt_display_t::prepare(unsigned width, unsigned height, unsigned hz, LUID &adapter, UINT32 &target, std::string &error, std::stop_token stop) {
    error.clear();
    try {
      check_cancellation(stop);
      const auto device = installation();
      if (!device) {
        throw std::runtime_error("The dedicated Root\\MttVDD adapter is missing");
      }
      configure(*device, width, height, hz, stop);
      check_cancellation(stop);
      if (disabled(device->node)) {
        check_cm("Enable dedicated MttVDD (administrator rights required)", CM_Enable_DevNode(device->node, 0));
      }
      const auto timeout = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      std::condition_variable_any wake;
      std::mutex mutex;
      std::unique_lock lock(mutex);
      do {
        check_cancellation(stop);
        if (locate_target(device->node, adapter, target)) {
          check_cancellation(stop);
          return true;
        }
        wake.wait_for(lock, stop, std::chrono::milliseconds(100), [] {
          return false;
        });
      } while (std::chrono::steady_clock::now() < timeout);
      check_cancellation(stop);
      throw std::runtime_error("Timed out waiting for the connected target of the dedicated MttVDD adapter");
    } catch (const std::exception &e) {
      error = e.what();
      return false;
    }
  }

  bool detail::release_mtt_adapter(std::optional<DWORD> (*find_owned_adapter)(), void (*disable_adapter)(DWORD), void (*confirm_absence)(), std::string &error) {
    error.clear();
    try {
      if (const auto node = find_owned_adapter()) {
        disable_adapter(*node);
      } else {
        confirm_absence();
      }
      return true;
    } catch (const std::exception &e) {
      error = e.what();
      return false;
    }
  }

  bool mtt_display_t::release(std::string &error) {
    return detail::release_mtt_adapter([]() -> std::optional<DWORD> {
      const auto device = installation();
      return device ? std::optional<DWORD> {device->node} : std::nullopt;
    },
                                       disable,
                                       confirm_no_mtt_device,
                                       error);
  }
}  // namespace platf::super_screen
