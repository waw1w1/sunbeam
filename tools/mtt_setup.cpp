/**
 * @file tools/mtt_setup.cpp
 * @brief Windows Installer actions for the bundled, signed Super Screen display adapter.
 */
#include "mtt_setup_policy.h"

// standard includes
#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

// platform includes
#include <aclapi.h>
#include <cfgmgr32.h>
#include <devguid.h>
#include <ktmw32.h>
#include <newdev.h>
#include <sddl.h>
#include <setupapi.h>
#include <shlobj.h>
#include <softpub.h>
#include <wincrypt.h>
#include <windows.h>
#include <wintrust.h>

namespace {
  namespace fs = std::filesystem;
  constexpr wchar_t registry_key[] = L"SOFTWARE\\MikeTheTech\\VirtualDisplayDriver";  ///< Machine-wide driver setting.
  constexpr auto marker = "sunshine-super-screen.owner";  ///< Final ownership marker consumed by Sunshine.
  constexpr auto receipt = "instance.txt";  ///< Recorded instance ID, compatible with manual provisioning.
  constexpr auto journal = "setup.transaction";  ///< Operation awaiting Windows Installer commit.
  constexpr auto published = "published-inf.txt";  ///< Driver package created by this installer only.
  constexpr auto path_receipt = "registry-owned";  ///< Created VDDPATH before registration of the new device.
  constexpr auto settings = "vdd_settings.xml";  ///< Single monitor configuration read by the driver.

  /** @brief Verified contents of the upstream 25.7.23 AMD64 driver-only archive. */
  constexpr std::array<std::pair<const char *, const char *>, 4> assets {{{"MttVDD.inf", "550D211FE481E74DFE3F9D724ED78BE48B3A9113405965D683D9373E8D672F5D"}, {"MttVDD.dll", "C9CA837F57A98FBD43BC416A7F535A95843626E7759EAF85CF0CD7CE334DBB05"}, {"mttvdd.cat", "08A0093FC9B2E32B287A6F8A77CA4DE0A31830D29FC33D2B13A918DC859468F6"}, {settings, "EDB2501D6D5DA17F66D15D4B97A6F4A3F0D8963165AC4A6A6259D95118288020"}}};

  /** @brief Report an actionable Win32 status to the installer's log. */
  [[noreturn]] void fail(const char *operation, DWORD code = GetLastError()) {
    throw std::system_error(static_cast<int>(code), std::system_category(), operation);
  }

  /** @brief Throw on a failed SetupAPI or Win32 call. */
  void check(BOOL result, const char *operation) {
    if (!result) {
      fail(operation);
    }
  }

  /** @brief Acquire an owned SetupAPI information set. */
  auto devices(HDEVINFO set) {
    if (set == INVALID_HANDLE_VALUE) {
      fail("Open device information set");
    }
    return std::unique_ptr<void, decltype(&SetupDiDestroyDeviceInfoList)>(set, SetupDiDestroyDeviceInfoList);
  }

  /** @brief Use the OS-defined, ACL-protected Program Files root independently of process environment. */
  fs::path directory() {
    PWSTR value {};
    const auto hr = SHGetKnownFolderPath(FOLDERID_ProgramFilesX64, KF_FLAG_DEFAULT, nullptr, &value);
    if (FAILED(hr)) {
      fail("Locate 64-bit Program Files", hr);
    }
    fs::path result(value);
    CoTaskMemFree(value);
    return result / L"Sunshine Super Screen";
  }

  /** @brief Inspect only ordinary files/directories and refuse junctions or symlinks. */
  bool exists_as(const fs::path &path, bool want_directory = false) {
    const auto attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
      const auto e = GetLastError();
      if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
        return false;
      }
      fail("Inspect setup path", e);
    }
    if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) || static_cast<bool>(attr & FILE_ATTRIBUTE_DIRECTORY) != want_directory) {
      throw std::runtime_error("Unexpected file type in the dedicated Super Screen directory");
    }
    return true;
  }

  /** @brief Recognize the principals which may own or modify privileged installer receipts. */
  bool trusted_writer(PSID sid) {
    if (IsWellKnownSid(sid, WinLocalSystemSid) || IsWellKnownSid(sid, WinBuiltinAdministratorsSid)) {
      return true;
    }
    LPWSTR text {};
    check(ConvertSidToStringSidW(sid, &text), "Inspect installer security principal");
    std::unique_ptr<void, decltype(&LocalFree)> release(text, LocalFree);
    // The TrustedInstaller service SID inherited from a standard Program Files directory.
    return std::wstring_view(text) == L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464";
  }

  /** @brief Reject writable or user-owned legacy folders before trusting their stored instance IDs. */
  void check_acl(const fs::path &path) {
    PSECURITY_DESCRIPTOR descriptor {};
    PSID owner {};
    PACL dacl {};
    auto rc = GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr, &dacl, nullptr, &descriptor);
    if (rc != ERROR_SUCCESS) {
      fail("Read dedicated installation permissions", rc);
    }
    std::unique_ptr<void, decltype(&LocalFree)> release(descriptor, LocalFree);
    if (!dacl || !owner || !trusted_writer(owner)) {
      throw std::runtime_error("The dedicated Super Screen installation must be owned and protected by administrators");
    }
    constexpr DWORD writable = GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_DELETE_CHILD |
                               FILE_WRITE_ATTRIBUTES | DELETE | WRITE_DAC | WRITE_OWNER;
    for (DWORD i = 0; i < dacl->AceCount; ++i) {
      void *ace {};
      check(GetAce(dacl, i, &ace), "Read dedicated installation ACL");
      auto *entry = static_cast<ACCESS_ALLOWED_ACE *>(ace);
      if (entry->Header.AceType == ACCESS_DENIED_ACE_TYPE) {
        continue;
      }
      if (entry->Header.AceType != ACCESS_ALLOWED_ACE_TYPE) {
        throw std::runtime_error("Unsupported ACL on the dedicated Super Screen installation");
      }
      auto *sid = &entry->SidStart;
      if ((entry->Mask & writable) && !trusted_writer(sid) && !((entry->Header.AceFlags & INHERIT_ONLY_ACE) && IsWellKnownSid(sid, WinCreatorOwnerSid))) {
        throw std::runtime_error("An unprivileged principal can modify Super Screen installation files");
      }
    }
  }

  /** @brief Check every existing identity, transaction and XML file before any privileged operation. */
  void check_private_paths(const fs::path &dir) {
    if (!exists_as(dir, true)) {
      return;
    }
    check_acl(dir);
    for (const auto *file : {marker, receipt, journal, published, path_receipt, settings}) {
      if (exists_as(dir / file)) {
        check_acl(dir / file);
      }
    }
    const auto stage = dir / "setup-payload";
    if (exists_as(stage, true)) {
      check_acl(stage);
      for (const auto &asset : assets) {
        if (exists_as(stage / asset.first)) {
          check_acl(stage / asset.first);
        }
      }
    }
  }

  /** @brief Read an ASCII receipt or status word from a protected directory. */
  std::string read(const fs::path &path) {
    if (!exists_as(path)) {
      return {};
    }
    if (fs::file_size(path) > 512) {
      throw std::runtime_error("Invalid Super Screen receipt size");
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
      throw std::runtime_error("Cannot read Super Screen receipt");
    }
    std::string value {std::istreambuf_iterator<char>(stream), {}};
    while (!value.empty() && (value.back() == '\n' || value.back() == '\r')) {
      value.pop_back();
    }
    return value;
  }

  /** @brief Create a distinct durable receipt, failing on any preexisting file. */
  void write(const fs::path &path, const std::string &data) {
    HANDLE raw = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
      fail("Create Super Screen receipt");
    }
    std::unique_ptr<void, decltype(&CloseHandle)> file(raw, CloseHandle);
    DWORD bytes {};
    if (!WriteFile(raw, data.data(), static_cast<DWORD>(data.size()), &bytes, nullptr) || bytes != data.size() || !FlushFileBuffers(raw)) {
      const auto error = GetLastError();
      file.reset();
      DeleteFileW(path.c_str());
      fail("Write Super Screen setup file", error);
    }
  }

  /** @brief Delete a single ordinary owned file, tolerating an already completed phase. */
  void erase(const fs::path &path) {
    if (exists_as(path)) {
      check(DeleteFileW(path.c_str()), "Delete Super Screen setup file");
    }
  }

  /** @brief Compute the SHA-256 digest of a bounded driver payload file. */
  std::string digest(const fs::path &path) {
    if (!exists_as(path) || fs::file_size(path) > 8 * 1024 * 1024) {
      throw std::runtime_error("Missing or oversized Super Screen driver file");
    }
    std::ifstream stream(path, std::ios::binary);
    const std::vector<BYTE> data {std::istreambuf_iterator<char>(stream), {}};
    BYTE hash[32] {};
    DWORD length = sizeof(hash);
    check(CryptHashCertificate2(L"SHA256", 0, nullptr, data.data(), static_cast<DWORD>(data.size()), hash, &length), "Hash Super Screen payload");
    constexpr char digits[] = "0123456789ABCDEF";
    std::string hex;
    for (BYTE byte : hash) {
      hex += digits[byte >> 4];
      hex += digits[byte & 15];
    }
    return hex;
  }

  /** @brief Pin every payload byte and verify the catalog through Windows' existing trust policy. */
  void verify(const fs::path &payload) {
    for (const auto &[file, expected] : assets) {
      if (digest(payload / file) != expected) {
        throw std::runtime_error(std::string("Super Screen package SHA-256 mismatch: ") + file);
      }
    }
    const auto cat = payload / "mttvdd.cat";
    WINTRUST_FILE_INFO file {};
    file.cbStruct = sizeof(file);
    file.pcwszFilePath = cat.c_str();
    WINTRUST_DATA trust {};
    trust.cbStruct = sizeof(trust);
    trust.dwUIChoice = WTD_UI_NONE;
    trust.fdwRevocationChecks = WTD_REVOKE_NONE;
    trust.dwUnionChoice = WTD_CHOICE_FILE;
    trust.pFile = &file;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const auto status = WinVerifyTrust(nullptr, &action, &trust);
    if (status != ERROR_SUCCESS) {
      fail("Verify MttVDD catalog signature", status);
    }
  }

  /** @brief Get the vendor configuration without creating or adopting a foreign key. */
  std::optional<std::wstring> configured_path() {
    HKEY key {};
    auto rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE, registry_key, 0, KEY_READ | KEY_WOW64_64KEY, &key);
    if (rc == ERROR_FILE_NOT_FOUND) {
      return std::nullopt;
    }
    if (rc != ERROR_SUCCESS) {
      fail("Open MttVDD registry key", rc);
    }
    wchar_t path[MAX_PATH] {};
    DWORD size = sizeof(path);
    rc = RegGetValueW(key, nullptr, L"VDDPATH", RRF_RT_REG_SZ, nullptr, path, &size);
    RegCloseKey(key);
    if (rc == ERROR_FILE_NOT_FOUND) {
      return L"";
    }
    if (rc != ERROR_SUCCESS) {
      fail("Read MttVDD configuration path", rc);
    }
    return path;
  }

  /** @brief Create the previously unused vendor key and point it at the protected private XML. */
  void register_path(const fs::path &dir) {
    HANDLE raw = CreateTransaction(nullptr, nullptr, 0, 0, 0, 0, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
      fail("Create registry transaction for MttVDD");
    }
    std::unique_ptr<void, decltype(&CloseHandle)> transaction(raw, CloseHandle);
    HKEY key {};
    DWORD disposition {};
    auto rc = RegCreateKeyTransactedW(HKEY_LOCAL_MACHINE, registry_key, 0, nullptr, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, &disposition, raw, nullptr);
    if (rc != ERROR_SUCCESS) {
      fail("Create MttVDD registry key", rc);
    }
    if (disposition != REG_CREATED_NEW_KEY) {
      RegCloseKey(key);
      throw std::runtime_error("A different installation claimed the MttVDD registry key");
    }
    rc = RegSetValueExW(key, L"VDDPATH", 0, REG_SZ, reinterpret_cast<const BYTE *>(dir.c_str()), static_cast<DWORD>((dir.native().size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS) {
      fail("Set private MttVDD configuration", rc);
    }
    check(CommitTransaction(raw), "Commit dedicated MttVDD registry settings");
  }

  /** @brief Remove only the owned VDDPATH and the vendor key if it is empty. */
  void unregister_path(const fs::path &dir) {
    const auto path = configured_path();
    if (!path || _wcsicmp(path->c_str(), dir.c_str()) != 0) {
      return;
    }
    HKEY key {};
    auto rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE, registry_key, 0, KEY_READ | KEY_SET_VALUE | KEY_WOW64_64KEY, &key);
    if (rc != ERROR_SUCCESS) {
      fail("Open owned MttVDD settings", rc);
    }
    DWORD subkeys {}, values {};
    rc = RegDeleteValueW(key, L"VDDPATH");
    if (rc == ERROR_SUCCESS) {
      rc = RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, &values, nullptr, nullptr, nullptr, nullptr);
    }
    RegCloseKey(key);
    if (rc == ERROR_SUCCESS && !subkeys && !values) {
      rc = RegDeleteKeyExW(HKEY_LOCAL_MACHINE, registry_key, KEY_WOW64_64KEY, 0);
    }
    if (rc != ERROR_SUCCESS) {
      fail("Remove owned MttVDD registry settings", rc);
    }
  }

  /** @brief A candidate adapter including its instance identity and selected package. */
  struct adapter {
    std::string id;  ///< OS-assigned device instance ID.
    DEVINST node;  ///< ConfigMgr device handle.
    bool root;  ///< Has the exact dedicated hardware ID.
    std::string inf;  ///< Published INF basename, empty for an unbound device.
    bool version;  ///< Matches the pinned INF driver version.
  };

  /** @brief Return the system INF location for a validated published filename. */
  fs::path inf_path(const std::string &name) {
    if (!mtt_setup::oem_inf(name)) {
      throw std::runtime_error("Invalid published INF receipt");
    }
    wchar_t windows[MAX_PATH] {};
    if (!GetWindowsDirectoryW(windows, MAX_PATH)) {
      fail("Locate Windows INF directory");
    }
    return fs::path(windows) / "INF" / name;
  }

  /** @brief Enumerate installed and phantom hardware IDs before claiming a machine-wide vendor setting. */
  std::vector<adapter> adapters() {
    auto set = devices(SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_ALLCLASSES));
    SP_DEVINFO_DATA info {};
    info.cbSize = sizeof(info);
    std::vector<adapter> result;
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set.get(), i, &info); ++i) {
      DWORD bytes {};
      SetupDiGetDeviceRegistryPropertyW(set.get(), &info, SPDRP_HARDWAREID, nullptr, nullptr, 0, &bytes);
      if (!bytes) {
        if (GetLastError() == ERROR_INVALID_DATA) {
          continue;
        }
        fail("Read installed hardware IDs");
      }
      std::vector<wchar_t> ids(bytes / sizeof(wchar_t) + 2);
      check(SetupDiGetDeviceRegistryPropertyW(set.get(), &info, SPDRP_HARDWAREID, nullptr, reinterpret_cast<BYTE *>(ids.data()), bytes, nullptr), "Enumerate installed hardware IDs");
      bool root = false, match = false;
      for (auto id = ids.data(); *id; id += wcslen(id) + 1) {
        root |= !_wcsicmp(id, L"Root\\MttVDD");
        match |= root || !_wcsicmp(id, L"MttVDD");
      }
      if (!match) {
        continue;
      }
      char id[MAX_DEVICE_ID_LEN] {};
      check(SetupDiGetDeviceInstanceIdA(set.get(), &info, id, sizeof(id), nullptr), "Read MttVDD instance ID");
      char inf[MAX_PATH] {}, version[64] {};
      const auto key = SetupDiOpenDevRegKey(set.get(), &info, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_READ);
      if (key != INVALID_HANDLE_VALUE) {
        DWORD size = sizeof(inf);
        RegGetValueA(key, nullptr, "InfPath", RRF_RT_REG_SZ, nullptr, inf, &size);
        size = sizeof(version);
        RegGetValueA(key, nullptr, "DriverVersion", RRF_RT_REG_SZ, nullptr, version, &size);
        RegCloseKey(key);
      }
      std::string basename(inf);
      std::transform(basename.begin(), basename.end(), basename.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
      });
      result.push_back({id, info.DevInst, root, basename, std::string_view(version) == "11.30.4.434"});
    }
    if (GetLastError() != ERROR_NO_MORE_ITEMS) {
      fail("Enumerate installed devices");
    }
    return result;
  }

  /** @brief Identify clean, already-owned and compatible older Sunshine configurations. */
  mtt_setup::disposition inspect(const fs::path &dir, const std::vector<adapter> &nodes) {
    const auto reg = configured_path();
    const bool has_dir = exists_as(dir, true);
    const bool owned = has_dir && reg && !_wcsicmp(reg->c_str(), dir.c_str()) && exists_as(dir / marker) && exists_as(dir / settings);
    const bool supported = nodes.size() == 1 && nodes[0].root && mtt_setup::instance_id(nodes[0].id) && nodes[0].version &&
                           mtt_setup::oem_inf(nodes[0].inf) && digest(inf_path(nodes[0].inf)) == assets.front().second;
    const bool has_receipt = owned && exists_as(dir / receipt);
    const auto owner = owned ? read(dir / marker) : std::string {};
    const bool matching = supported && has_receipt && read(dir / receipt) == nodes[0].id && (owner.empty() || owner == nodes[0].id);
    return mtt_setup::classify(has_dir, reg.has_value(), owned, nodes.size(), supported, matching, owned && !has_receipt && owner.empty());
  }

  /** @brief Create the dedicated directory with read access for UMDF and write access for administrators/SYSTEM. */
  void create_owned_directory(const fs::path &dir) {
    PSECURITY_DESCRIPTOR descriptor {};
    check(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)(A;OICI;GRGX;;;LS)", SDDL_REVISION_1, &descriptor, nullptr), "Build protected Super Screen directory ACL");
    std::unique_ptr<void, decltype(&LocalFree)> owner(descriptor, LocalFree);
    SECURITY_ATTRIBUTES security {sizeof(security), descriptor, FALSE};
    check(CreateDirectoryW(dir.c_str(), &security), "Create protected Super Screen directory");
  }

  /** @brief Copy only bounded file contents and inherit the private directory's permissions. */
  void copy_contents(const fs::path &source, const fs::path &destination) {
    if (!exists_as(source) || fs::file_size(source) > 8 * 1024 * 1024) {
      throw std::runtime_error("Missing or oversized bundled driver file");
    }
    std::ifstream input(source, std::ios::binary);
    if (!input) {
      throw std::runtime_error("Cannot read bundled driver file");
    }
    const std::string data {std::istreambuf_iterator<char>(input), {}};
    write(destination, data);
  }

  /** @brief Verify only a private snapshot while the driver store reads the payload. */
  fs::path snapshot(const fs::path &dir, const fs::path &payload) {
    const auto stage = dir / "setup-payload";
    check(CreateDirectoryW(stage.c_str(), nullptr), "Create private driver staging directory");
    for (const auto &[file, hash] : assets) {
      copy_contents(payload / file, stage / file);
    }
    verify(stage);
    return stage;
  }

  /** @brief Remove only the fixed private staging files created by snapshot(). */
  void drop_snapshot(const fs::path &dir) {
    auto stage = dir / "setup-payload";
    if (!exists_as(stage, true)) {
      return;
    }
    for (const auto &asset : assets) {
      erase(stage / asset.first);
    }
    check(RemoveDirectoryW(stage.c_str()), "Remove private staging directory");
  }

  /** @brief Preinstall the signed package and remember whether this operation introduced it. */
  fs::path stage_package(const fs::path &dir, const fs::path &stage) {
    wchar_t destination[MAX_PATH] {};
    const auto ok = SetupCopyOEMInfW((stage / "MttVDD.inf").c_str(), stage.c_str(), SPOST_PATH, SP_COPY_NOOVERWRITE, destination, MAX_PATH, nullptr, nullptr);
    if (!ok && GetLastError() != ERROR_FILE_EXISTS) {
      fail("Windows rejected the bundled MttVDD driver; see setupapi.dev.log for the signature policy result");
    }
    fs::path result(destination);
    if (!mtt_setup::oem_inf(result.filename().string()) || digest(result) != assets.front().second) {
      throw std::runtime_error("Windows returned an unexpected published driver package");
    }
    if (ok) {
      try {
        write(dir / published, result.filename().string());
      } catch (...) {
        SetupUninstallOEMInfW(result.filename().c_str(), 0, nullptr);
        throw;
      }
    }
    return result;
  }

  /** @brief Bind the verified single INF to a single new root-enumerated device and persistently disable it. */
  void create_adapter(const fs::path &dir, const fs::path &inf) {
    auto set = devices(SetupDiCreateDeviceInfoList(&GUID_DEVCLASS_DISPLAY, nullptr));
    SP_DEVINFO_DATA info {};
    info.cbSize = sizeof(info);
    check(SetupDiCreateDeviceInfoW(set.get(), L"Display", &GUID_DEVCLASS_DISPLAY, nullptr, nullptr, DICD_GENERATE_ID, &info), "Allocate a dedicated display device");
    constexpr wchar_t hardware[] = L"Root\\MttVDD\0";
    check(SetupDiSetDeviceRegistryPropertyW(set.get(), &info, SPDRP_HARDWAREID, reinterpret_cast<const BYTE *>(hardware), sizeof(hardware)), "Set dedicated hardware ID");
    char id[MAX_DEVICE_ID_LEN] {};
    check(SetupDiGetDeviceInstanceIdA(set.get(), &info, id, sizeof(id), nullptr), "Read new instance ID");
    if (!mtt_setup::instance_id(id)) {
      throw std::runtime_error("Windows allocated an unexpected root display instance");
    }
    write(dir / receipt, id);
    check(SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set.get(), &info), "Register dedicated display device");
    SP_DEVINSTALL_PARAMS_W params {};
    params.cbSize = sizeof(params);
    check(SetupDiGetDeviceInstallParamsW(set.get(), &info, &params), "Get driver selection parameters");
    params.Flags |= DI_ENUMSINGLEINF | DI_QUIETINSTALL;
    if (wcscpy_s(params.DriverPath, inf.c_str()) != 0) {
      throw std::runtime_error("Published INF path is too long");
    }
    check(SetupDiSetDeviceInstallParamsW(set.get(), &info, &params), "Select published driver package");
    check(SetupDiBuildDriverInfoList(set.get(), &info, SPDIT_COMPATDRIVER), "Find supported display driver");
    SP_DRVINFO_DATA_W driver {};
    driver.cbSize = sizeof(driver);
    check(SetupDiEnumDriverInfoW(set.get(), &info, SPDIT_COMPATDRIVER, 0, &driver), "Select dedicated display driver");
    BOOL reboot {};
    check(DiInstallDevice(nullptr, set.get(), &info, &driver, 0, &reboot), "Install dedicated display driver");
    if (reboot) {
      throw std::runtime_error("Windows requires a restart to finish installing the display adapter");
    }
    const auto rc = CM_Disable_DevNode(info.DevInst, CM_DISABLE_PERSIST | CM_DISABLE_UI_NOT_OK);
    if (rc != CR_SUCCESS) {
      fail("Disable new dedicated display adapter", CM_MapCrToWin32Err(rc, ERROR_GEN_FAILURE));
    }
    ULONG status {}, problem {};
    if (CM_Get_DevNode_Status(&status, &problem, info.DevInst, 0) != CR_SUCCESS || !(status & DN_HAS_PROBLEM) || problem != CM_PROB_DISABLED) {
      throw std::runtime_error("Windows did not leave the new display adapter disabled");
    }
    write(dir / marker, id);
  }

  /** @brief Remove the recorded devnode by its exact instance and hardware IDs. */
  void remove_adapter(const std::string &id) {
    if (!mtt_setup::instance_id(id)) {
      throw std::runtime_error("Invalid dedicated adapter receipt");
    }
    auto set = devices(SetupDiCreateDeviceInfoList(nullptr, nullptr));
    SP_DEVINFO_DATA info {};
    info.cbSize = sizeof(info);
    if (!SetupDiOpenDeviceInfoA(set.get(), id.c_str(), nullptr, 0, &info)) {
      if (GetLastError() == ERROR_NO_SUCH_DEVINST) {
        return;
      }
      fail("Open owned display adapter");
    }
    const auto nodes = adapters();
    if (std::none_of(nodes.begin(), nodes.end(), [&](const adapter &node) {
          return node.id == id && node.root;
        })) {
      throw std::runtime_error("The recorded device is no longer a Root\\MttVDD adapter");
    }
    BOOL reboot {};
    check(DiUninstallDevice(nullptr, set.get(), &info, 0, &reboot), "Remove dedicated display adapter");
  }

  /** @brief Remove only artifacts represented by this transaction's private receipts. */
  void cleanup(const fs::path &dir) {
    const auto id = read(dir / receipt);
    if (!id.empty() && !adapters().empty()) {
      remove_adapter(id);
    }
    if (!id.empty() || exists_as(dir / path_receipt)) {
      unregister_path(dir);
      erase(dir / path_receipt);
    }
    const auto inf = read(dir / published);
    // A partial install receipt cannot prove ownership of an OEM package, so leave that package staged.
    if (!inf.empty() && (mtt_setup::oem_inf(inf) || read(dir / journal) != "install")) {
      const auto file = inf_path(inf);
      if (exists_as(file)) {
        if (digest(file) != assets.front().second) {
          throw std::runtime_error("Published INF changed since installation");
        }
        if (!SetupUninstallOEMInfW(file.filename().c_str(), 0, nullptr) && GetLastError() != ERROR_INF_IN_USE_BY_DEVICES) {
          fail("Remove owned driver package");
        }
      }
    }
    erase(dir / published);
    drop_snapshot(dir);
    erase(dir / marker);
    erase(dir / receipt);
    erase(dir / settings);
    erase(dir / journal);
    if (!RemoveDirectoryW(dir.c_str()) && GetLastError() != ERROR_DIR_NOT_EMPTY) {
      fail("Remove dedicated Super Screen directory");
    }
  }

  /** @brief Validate an interrupted transaction against live devices, the vendor key and its private package. */
  mtt_setup::recovery recovery_state(const fs::path &dir, const std::vector<adapter> &nodes, bool allow_resume) {
    const auto id = read(dir / receipt);
    const auto reg = configured_path();
    const bool own_key = !reg || (exists_as(dir / path_receipt) && !_wcsicmp(reg->c_str(), dir.c_str()));
    const bool own_device = nodes.size() == 1 && nodes[0].root && nodes[0].id == id && mtt_setup::instance_id(id);
    bool pristine = allow_resume && !reg && nodes.empty() && !exists_as(dir / receipt) && !exists_as(dir / marker) &&
                    !exists_as(dir / settings) && !exists_as(dir / path_receipt) && exists_as(dir / "setup-payload", true);
    if (pristine) {
      // A crash during the private copy can leave a directory with an incomplete payload.
      try {
        verify(dir / "setup-payload");
      } catch (const std::exception &) {
        pristine = false;
      }
    }
    return mtt_setup::recover(own_key, nodes.size(), own_device, pristine);
  }

  /** @brief Roll back a failed installation while preserving previously working devices. */
  void rollback_install(const fs::path &dir) {
    const auto operation = read(dir / journal);
    if (operation == "install") {
      if (recovery_state(dir, adapters(), false) == mtt_setup::recovery::conflict) {
        throw std::runtime_error("The interrupted Super Screen installation conflicts with a foreign device or registry key");
      }
      cleanup(dir);
    } else if (operation == "adopt") {
      erase(dir / receipt);
      erase(dir / journal);
    }
  }

  /** @brief Stage the private signed package and optionally create its dedicated devnode. */
  void install(const fs::path &dir, const fs::path &payload, bool staging) {
    verify(payload);
    const auto op = read(dir / journal);
    if (op != "" && op != "install" && op != "adopt") {
      throw std::runtime_error("Another Super Screen installer transaction is pending");
    }
    auto nodes = adapters();
    auto disposition = inspect(dir, nodes);
    if (op == "adopt" && disposition == mtt_setup::disposition::conflict && exists_as(dir / receipt) && !mtt_setup::instance_id(read(dir / receipt)) && exists_as(dir / marker) && read(dir / marker).empty()) {
      // Interrupted legacy adoption only creates this receipt and never modifies the device or its XML.
      rollback_install(dir);
      disposition = inspect(dir, nodes);
    }
    if (disposition == mtt_setup::disposition::retain) {
      return;
    }
    if (disposition == mtt_setup::disposition::adopt) {
      if (!staging) {
        if (!exists_as(dir / journal)) {
          write(dir / journal, "adopt");
        }
        try {
          write(dir / receipt, nodes.front().id);
        } catch (...) {
          rollback_install(dir);
          throw;
        }
      }
      return;
    }
    bool staged = false;
    if (op == "install") {
      const auto recovery = recovery_state(dir, nodes, true);
      staged = recovery == mtt_setup::recovery::resume_staging;
      if (recovery == mtt_setup::recovery::restart) {
        rollback_install(dir);
        disposition = inspect(dir, adapters());
      }
    }
    if (!staged && disposition != mtt_setup::disposition::create) {
      throw std::runtime_error("Super Screen conflicts with an existing MttVDD installation or unrelated driver settings");
    }
    if (!staged) {
      create_owned_directory(dir);
      try {
        write(dir / journal, "install");
      } catch (...) {
        RemoveDirectoryW(dir.c_str());
        throw;
      }
    }
    try {
      const auto files = staged ? dir / "setup-payload" : snapshot(dir, payload);
      verify(files);
      const auto inf = stage_package(dir, files);
      if (staging) {
        return;
      }
      copy_contents(files / settings, dir / settings);
      write(dir / path_receipt, "VDDPATH");
      try {
        register_path(dir);
      } catch (...) {
        erase(dir / path_receipt);
        throw;
      }
      create_adapter(dir, inf);
      if (inspect(dir, adapters()) != mtt_setup::disposition::retain) {
        throw std::runtime_error("Could not confirm dedicated display driver ownership after installation");
      }
      drop_snapshot(dir);
    } catch (...) {
      rollback_install(dir);
      throw;
    }
  }

  /** @brief Defer destructive uninstallation until Windows Installer commits. */
  void uninstall(const fs::path &dir) {
    const auto op = read(dir / journal);
    if (op == "uninstall") {
      return;
    }
    if (!op.empty()) {
      throw std::runtime_error("Another Super Screen transaction is pending");
    }
    if (!exists_as(dir, true) || !exists_as(dir / marker)) {
      return;
    }
    if (inspect(dir, adapters()) != mtt_setup::disposition::retain) {
      throw std::runtime_error("The recorded Super Screen installation no longer matches the installed driver");
    }
    write(dir / journal, "uninstall");
  }
}  // namespace

/**
 * @brief Run one Windows Installer action or read-only diagnostic.
 * @param argc Number of arguments including the executable name.
 * @param argv Action and optional packaged payload directory.
 * @return Zero on success, nonzero with a diagnostic on failure.
 */
int wmain(int argc, wchar_t **argv) try {
  const std::wstring action = argc >= 2 ? argv[1] : L"";
  const bool files = action == L"install" || action == L"stage" || action == L"verify";
  const bool silent_stage = action == L"stage" && argc == 4 && std::wstring_view(argv[3]) == L"--noninteractive";
  if (!silent_stage && argc != (files ? 3 : 2)) {
    throw std::invalid_argument("Expected install|stage|verify <driver-directory>, inspect, uninstall, rollback-install, rollback-uninstall, or commit");
  }
  const auto dir = directory();
  if (action == L"verify") {
    verify(fs::absolute(argv[2]));
    std::cout << "Verified the four pinned MttVDD files and the catalog signature.\n";
    return 0;
  }
  if (action == L"inspect") {
    check_private_paths(dir);
    const auto result = inspect(dir, adapters());
    constexpr const char *labels[] {"clean", "owned", "compatible older Sunshine installation", "conflict"};
    std::cout << labels[static_cast<unsigned>(result)] << '\n';
    return result == mtt_setup::disposition::conflict ? 1 : 0;
  }
  HANDLE raw = CreateMutexW(nullptr, FALSE, L"Global\\LizardByte.Sunshine.SuperScreen.Setup");
  if (!raw) {
    fail("Open Super Screen installer lock");
  }
  std::unique_ptr<void, decltype(&CloseHandle)> mutex(raw, CloseHandle);
  const auto wait = WaitForSingleObject(raw, 30000);
  if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
    throw std::runtime_error("Another Super Screen setup operation is in progress");
  }
  SetupSetNonInteractiveMode(action != L"stage" || silent_stage);
  check_private_paths(dir);
  if (action == L"install" || action == L"stage") {
    install(dir, fs::absolute(argv[2]), action == L"stage");
  } else if (action == L"uninstall") {
    uninstall(dir);
  } else if (action == L"rollback-install") {
    if (exists_as(dir, true)) {
      rollback_install(dir);
    }
  } else if (action == L"commit" || action == L"rollback-uninstall") {
    if (exists_as(dir, true)) {
      const auto op = read(dir / journal);
      if (action == L"commit" && op == "uninstall") {
        const auto nodes = adapters();
        if (!nodes.empty() && inspect(dir, nodes) != mtt_setup::disposition::retain) {
          throw std::runtime_error("The owned adapter changed after uninstall was requested");
        }
        cleanup(dir);
      } else if (action == L"commit" && (op == "install" || op == "adopt")) {
        if (inspect(dir, adapters()) != mtt_setup::disposition::retain) {
          throw std::runtime_error("Driver setup has not completed");
        }
        erase(dir / journal);
      } else if (action == L"rollback-uninstall" && op == "uninstall") {
        erase(dir / journal);
      }
    }
  } else {
    throw std::invalid_argument("Unknown Super Screen setup action");
  }
  ReleaseMutex(raw);
  return 0;
} catch (const std::exception &e) {
  std::cerr << "Sunbeam Super Screen setup: " << e.what() << '\n';
  return 1;
}
