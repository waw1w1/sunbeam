/**
 * @file tests/unit/platform/windows/test_super_screen.cpp
 * @brief Exercise virtual-only display switching using an in-memory Windows desktop.
 */
// test includes
#include "../../../tests_common.h"

#ifdef _WIN32
  // standard includes
  #include <algorithm>
  #include <cwchar>
  #include <filesystem>
  #include <fstream>
  #include <limits>
  #include <optional>
  #include <stop_token>
  #include <vector>

  // local includes
  #include <src/platform/windows/super_screen.h>

namespace {
  namespace ss = platf::super_screen;

  /** @brief DXGI must not substitute the primary display when a requested virtual source vanishes. */
  TEST(SuperScreenLayout, MissingSourceHasNoObservedColorSpace) {
    EXPECT_FALSE(ss::output_is_pq("not-a-GDI-display").has_value());
  }

  /** @brief Simulated pair of physical monitors and a separately identified virtual target. */
  struct desktop_t {
    static inline desktop_t *instance;  ///< Current test desktop for Win32-style callbacks.
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;  ///< Active desktop paths.
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;  ///< Active desktop modes.
    bool legacy_names {};  ///< Report the monitor names from a previous desktop.
    bool unknown_replacement {};  ///< Hotplug has not published the replacement parent yet.
    bool old_virtual {};  ///< Both journal identities belong to an offline indirect adapter.
    std::stop_source *cancel_switch {};  ///< Cancel immediately after a successful desktop change.
    bool ignore_handoff {};  ///< The virtual display is still present after Windows accepts the change.
    unsigned invalid_queries {};  ///< Transient hotplug errors.
    bool renumber = false;  ///< Simulate display target re-enumeration.
    bool renumber_source = false;  ///< The surviving secondary has a different CCD source after enumeration.
    bool source_contention = false;  ///< The secondary requires source 0 while the primary can use source 0 or 2.
    bool absent = false;  ///< Simulate an unplugged physical monitor.
    bool primary_absent = false;  ///< Simulate unplugging the original primary monitor.
    bool connected_hdmi = false;  ///< The secondary connector now has a replacement HDMI display.
    bool replacement = false;  ///< Reuse the secondary target identifier for a different monitor.
    bool reject_saved_partial = false;  ///< The surviving physical monitor only accepts a preferred timing.
    bool substitute = false;  ///< Simulate Windows accepting a different refresh rate.
    bool wrong_adapter = false;  ///< A competing adapter keeps the same target ID until topology is explicitly selected.
    bool require_timing = false;  ///< Reject inferred timings like the indirect display driver.
    bool fail_test_mode = false;  ///< Reject the GDI preview without committing a change.
    bool fail_active_query = false;  ///< Fail only verification of active paths after a target is identified.
    bool missing_virtual_source = false;  ///< The target is visible before its GDI source is usable.
    unsigned extension_pending = 0;  ///< Delay publication of the active extended source after target arrival.
    unsigned stale_reads = 0;  ///< Active queries temporarily include a second output after isolation.
    unsigned transient_failures = 0;  ///< GDI temporarily rejects an advertised mode after isolation.
    unsigned gdi_changes = 0;  ///< Count committed advertised-mode switches.
    bool resize_once = true;  ///< Simulate an arrival between query allocation and enumeration.
    bool aware = false;  ///< Enable Windows virtual-mode/dynamic-refresh CCD flags.
    LONG query_error = ERROR_SUCCESS;  ///< Inject a query failure.
    LONG apply_error = ERROR_SUCCESS;  ///< Inject a display change failure.
    unsigned calls = 0;  ///< Count display changes.
    bool preserve_pair = false;  ///< Reject any attempt to drop or reposition either original output.
    unsigned attempts = 0;  ///< Count attempted display changes including rejected layouts.
    unsigned queries = 0;  ///< Count CCD enumerations.
    unsigned missing_names = 0;  ///< Target is available before its interface path is published.
    LONG name_error = ERROR_SUCCESS;  ///< Inject a permanent target name lookup failure.
    unsigned waits = 0;  ///< Count delayed retries without sleeping in tests.
    bool legacy_color {};  ///< Simulate Windows before the HDR-specific CCD query.
    bool supports_hdr = true;  ///< HDR support advertised by the virtual target.
    bool primary_hdr = true;  ///< Existing HDR setting on the original primary monitor.
    std::stop_source *cancel_on_color = nullptr;  ///< Disconnect after reading capabilities but before writing.
    bool policy_limited {};  ///< Windows policy prevents HDR.
    bool wide_only {};  ///< Advanced color is WCG, not HDR.
    bool enabled {};  ///< Requested HDR setting on the virtual display.
    bool active_hdr {};  ///< Current HDR output on the virtual display.
    bool refuse_color {};  ///< Reject the per-target setter.
    bool no_pq {};  ///< DXGI is still reporting SDR.
    bool rebuilt {};  ///< The authenticated adapter was re-created with another LUID.
    bool extend_on_color {};  ///< Windows reloads a persisted extended layout after the HDR API succeeds.
    bool reset_timing {};  ///< A color change restores a different desktop refresh rate.
    bool lose_owner {};  ///< The adapter receipt can no longer be verified.
    unsigned lookups {};  ///< Independent checks of the PnP owner.
    bool rename_source {};  ///< The virtual GDI name changes when HDR takes effect.
    LONG color_error {};  ///< Error returned by the advanced color query.
    unsigned color_delay {};  ///< Number of polling intervals before Windows presents HDR.
    unsigned dxgi_delay {};  ///< Additional intervals before the output can be enumerated.
    std::vector<bool> writes;  ///< Ordered HDR writes, exclusively on the dedicated target.
    std::stop_source *cancel_on_wait = nullptr;  ///< Cancel preparation during the next enumeration wait.

    /** @brief Build a path with an identity known to both query and name lookup. */
    static DISPLAYCONFIG_PATH_INFO make_path(UINT32 id) {
      DISPLAYCONFIG_PATH_INFO path {};
      path.sourceInfo.id = id;
      path.sourceInfo.adapterId.LowPart = 1;
      path.sourceInfo.modeInfoIdx = id;
      path.targetInfo.id = 10 + id;
      path.targetInfo.adapterId.LowPart = 1;
      path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
      path.targetInfo.targetAvailable = TRUE;
      path.targetInfo.outputTechnology = id == 2 ? DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL : id == 1 && instance->connected_hdmi ? DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI :
                                                                                                                                            DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL;
      path.targetInfo.refreshRate = {id == 0 ? 60000U : 120000U, 1001};
      path.targetInfo.rotation = id == 0 ? DISPLAYCONFIG_ROTATION_IDENTITY : DISPLAYCONFIG_ROTATION_ROTATE90;
      path.flags = DISPLAYCONFIG_PATH_ACTIVE;
      return path;
    }

    /** @brief Initialize the primary desktop at the origin and a rotated secondary to its left. */
    desktop_t() {
      instance = this;
      for (UINT32 i : {0U, 1U}) {
        paths.push_back(make_path(i));
        DISPLAYCONFIG_MODE_INFO mode {};
        mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
        mode.adapterId.LowPart = 1;
        mode.id = i;
        mode.sourceMode = {i == 0 ? 1920U : 1080U, i == 0 ? 1080U : 1920U, DISPLAYCONFIG_PIXELFORMAT_32BPP, {i == 0 ? 0 : -1080, 0}};
        modes.push_back(mode);
      }
    }

    /** @brief Publish the driver-provided 60 Hz independent extension to the right of the original desktop. */
    void attach_extension() {
      auto extension = make_path(2);
      extension.targetInfo.refreshRate = {60, 1};
      paths.push_back(extension);
      auto virtual_mode = modes.front();
      virtual_mode.id = 2;
      virtual_mode.sourceMode = {2772, 1272, DISPLAYCONFIG_PIXELFORMAT_32BPP, {1920, 0}};
      modes.push_back(virtual_mode);
    }

    /** @brief Provide ample storage and expose legacy awareness fallback. */
    static LONG WINAPI sizes(UINT32 flags, UINT32 *paths, UINT32 *modes) {
      ++instance->queries;
      *paths = *modes = 8;
      return !instance->aware && (flags & (QDC_VIRTUAL_MODE_AWARE | QDC_VIRTUAL_REFRESH_RATE_AWARE)) ? ERROR_INVALID_PARAMETER : ERROR_SUCCESS;
    }

    /** @brief Return available or active paths, with optional target renumbering. */
    static LONG WINAPI query(UINT32 flags, UINT32 *count, DISPLAYCONFIG_PATH_INFO *paths, UINT32 *mode_count, DISPLAYCONFIG_MODE_INFO *modes, DISPLAYCONFIG_TOPOLOGY_ID *) {
      if (instance->invalid_queries) {
        --instance->invalid_queries;
        return ERROR_INVALID_PARAMETER;
      }
      if (instance->fail_active_query && (flags & QDC_ONLY_ACTIVE_PATHS)) {
        return ERROR_NOT_READY;
      }
      if (instance->query_error != ERROR_SUCCESS) {
        return instance->query_error;
      }
      if (instance->resize_once) {
        instance->resize_once = false;
        return ERROR_INSUFFICIENT_BUFFER;
      }
      if (flags & QDC_ALL_PATHS) {
        *count = 0;
        for (UINT32 i : {0U, 1U, 2U}) {
          if ((i == 0 && instance->primary_absent) || (i == 1 && instance->absent)) {
            continue;
          }
          auto path = make_path(i);
          if (instance->renumber && i == 1) {
            path.targetInfo.id += 100;
          }
          if (instance->renumber_source && i == 1) {
            path.sourceInfo.id = 5;
          }
          path.flags = 0;
          if (instance->source_contention && i == 1) {
            path.sourceInfo.id = 0;
          }
          paths[(*count)++] = path;
          if (instance->source_contention && i == 0) {
            path.sourceInfo.id = 2;
            paths[(*count)++] = path;
          }
        }
      } else {
        *count = static_cast<UINT32>(instance->paths.size());
        std::copy(instance->paths.begin(), instance->paths.end(), paths);
        if (instance->extension_pending && *count == 3) {
          --instance->extension_pending;
          --*count;
        }
        if (instance->require_timing && instance->paths.size() == 1 && instance->stale_reads) {
          --instance->stale_reads;
          paths[(*count)++] = make_path(0);
        }
      }
      *mode_count = static_cast<UINT32>(instance->modes.size());
      std::copy(instance->modes.begin(), instance->modes.end(), modes);
      return ERROR_SUCCESS;
    }

    /** @brief Resolve stable source and monitor names for both sets of transient identifiers. */
    static LONG WINAPI info(DISPLAYCONFIG_DEVICE_INFO_HEADER *header) {
      if (header->type == DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2) {
        if (instance->legacy_color) {
          return ERROR_INVALID_PARAMETER;
        }
        auto &color = *reinterpret_cast<DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 *>(header);
        const bool owned = header->id == 12;
        if (owned && instance->cancel_on_color) {
          instance->cancel_on_color->request_stop();
        }
        const bool primary = header->id % 100 == 10;
        const bool active = owned ? instance->active_hdr : primary && instance->primary_hdr;
        const bool wide = owned && instance->wide_only;
        color.highDynamicRangeSupported = owned ? instance->supports_hdr : primary;
        color.highDynamicRangeUserEnabled = owned ? instance->enabled : active;
        color.advancedColorLimitedByPolicy = owned && instance->policy_limited;
        color.advancedColorActive = active || wide;
        color.activeColorMode = wide ? DISPLAYCONFIG_ADVANCED_COLOR_MODE_WCG : active ? DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR :
                                                                                        DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR;
        color.bitsPerColorChannel = active || wide ? 10 : 8;
        return owned ? instance->color_error : ERROR_SUCCESS;
      }
      if (header->type == DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO) {
        auto &color = *reinterpret_cast<DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO *>(header);
        const bool owned = header->id == 12;
        color.advancedColorSupported = !owned || instance->supports_hdr;
        color.advancedColorEnabled = owned ? instance->active_hdr : header->id % 100 == 10;
        color.wideColorEnforced = owned && instance->wide_only;
        color.advancedColorForceDisabled = owned && instance->policy_limited;
        color.bitsPerColorChannel = color.advancedColorEnabled ? 10 : 8;
        return owned ? instance->color_error : ERROR_SUCCESS;
      }
      if (header->type == DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME) {
        auto &name = *reinterpret_cast<DISPLAYCONFIG_TARGET_DEVICE_NAME *>(header);
        if (instance->legacy_names && header->id != 12) {
          std::swprintf(name.monitorDevicePath, 128, L"Legacy%u", header->id);
          return ERROR_SUCCESS;
        }
        if (header->id % 100 == 11 && instance->replacement) {
          std::swprintf(name.monitorDevicePath, 128, L"Replacement");
          return ERROR_SUCCESS;
        }
        if (header->id == 12) {
          if (instance->name_error != ERROR_SUCCESS) {
            return instance->name_error;
          }
          if (instance->missing_names) {
            --instance->missing_names;
            return instance->missing_names % 2 ? ERROR_SUCCESS : ERROR_DEVICE_NOT_CONNECTED;
          }
        }
        std::swprintf(name.monitorDevicePath, 128, L"Monitor%u", header->id % 100);
      } else {
        if (instance->missing_virtual_source && header->id == 2) {
          return ERROR_NOT_READY;
        }
        auto &name = *reinterpret_cast<DISPLAYCONFIG_SOURCE_DEVICE_NAME *>(header);
        const bool renamed = header->id == 2 && instance->rename_source && instance->active_hdr;
        std::swprintf(name.viewGdiDeviceName, 32, L"Display%u", renamed ? 42U : header->id + 1);
      }
      return ERROR_SUCCESS;
    }

    /** @brief Record the supplied layout as the active desktop without calling Windows. */
    static LONG WINAPI apply(UINT32 count, DISPLAYCONFIG_PATH_INFO *paths, UINT32 mode_count, DISPLAYCONFIG_MODE_INFO *modes, UINT32 flags) {
      EXPECT_FALSE(flags & SDC_SAVE_TO_DATABASE);
      ++instance->attempts;
      if (instance->preserve_pair) {
        ADD_FAILURE() << "The extended test mode must never submit a global layout";
        return ERROR_ACCESS_DENIED;
      }
      if (instance->apply_error != ERROR_SUCCESS) {
        return instance->apply_error;
      }
      if (instance->require_timing && count == 1 && mode_count == 1) {
        return ERROR_INVALID_PARAMETER;
      }
      if (instance->reject_saved_partial && count == 1 && !(flags & SDC_ALLOW_CHANGES)) {
        return ERROR_BAD_CONFIGURATION;
      }
      if (instance->aware && count == 2) {
        EXPECT_TRUE(flags & SDC_VIRTUAL_MODE_AWARE);
        EXPECT_TRUE(flags & SDC_VIRTUAL_REFRESH_RATE_AWARE);
      }
      if (instance->wrong_adapter && (flags & SDC_TOPOLOGY_SUPPLIED)) {
        EXPECT_EQ(count, 1U);
        EXPECT_EQ(mode_count, 0U);
        EXPECT_EQ(paths[0].targetInfo.adapterId.LowPart, 1U);
        instance->paths.front().targetInfo.adapterId = paths[0].targetInfo.adapterId;
        instance->wrong_adapter = false;
        return ERROR_SUCCESS;
      }
      if (flags & SDC_VALIDATE) {
        return ERROR_SUCCESS;
      }
      ++instance->calls;
      if (instance->cancel_switch) {
        instance->cancel_switch->request_stop();
      }
      if (instance->ignore_handoff && count == 2) {
        return ERROR_SUCCESS;
      }
      instance->paths.assign(paths, paths + count);
      if (instance->wrong_adapter && count == 1) {
        instance->paths.front().targetInfo.adapterId.LowPart = 2;
      }
      instance->modes.clear();
      if (mode_count) {
        instance->modes.assign(modes, modes + mode_count);
      } else if (instance->reject_saved_partial || instance->paths[0].targetInfo.id == 10) {
        EXPECT_TRUE(flags & SDC_ALLOW_CHANGES);
        EXPECT_EQ(instance->paths[0].targetInfo.id % 100, instance->reject_saved_partial ? 11U : 10U);
        auto &path = instance->paths[0];
        EXPECT_EQ(path.targetInfo.rotation, DISPLAYCONFIG_ROTATION_IDENTITY);
        EXPECT_EQ(path.sourceInfo.modeInfoIdx, DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
        path.sourceInfo.modeInfoIdx = 0;
        path.targetInfo.refreshRate = {60, 1};
        DISPLAYCONFIG_MODE_INFO preferred {};
        preferred.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
        preferred.id = path.sourceInfo.id;
        preferred.adapterId = path.sourceInfo.adapterId;
        preferred.sourceMode = {1024, 768, DISPLAYCONFIG_PIXELFORMAT_32BPP, {0, 0}};
        instance->modes.push_back(preferred);
      }
      if (count == 1 && instance->substitute) {
        instance->paths.front().targetInfo.refreshRate = {60, 1};
      }
      return ERROR_SUCCESS;
    }

    /** @brief Advertise two display rates, exclusively on the isolated virtual monitor. */
    static BOOL WINAPI enum_mode(LPCWSTR name, DWORD i, DEVMODEW *mode) {
      EXPECT_EQ(std::wstring(name), L"Display3");
      if (i > 1) {
        return FALSE;
      }
      mode->dmPelsWidth = 2772;
      mode->dmPelsHeight = 1272;
      mode->dmDisplayFrequency = i ? 120 : 60;
      return TRUE;
    }

    /** @brief Preview or commit a virtual timing without writing persistent Windows configuration. */
    static LONG WINAPI change_mode(LPCWSTR name, DEVMODEW *mode, HWND, DWORD flags, LPVOID) {
      EXPECT_EQ(std::wstring(name), L"Display3");
      EXPECT_EQ(instance->paths.size(), instance->preserve_pair ? 3U : 1U);
      if (instance->preserve_pair) {
        EXPECT_EQ(instance->paths[0].targetInfo.id, 10U);
        EXPECT_EQ(instance->paths[1].targetInfo.id, 11U);
        EXPECT_EQ(instance->modes[0].sourceMode.position.x, 0);
        EXPECT_EQ(instance->modes[1].sourceMode.position.x, -1080);
      }
      EXPECT_EQ(mode->dmFields, DWORD(DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY));
      if (instance->transient_failures) {
        --instance->transient_failures;
        return DISP_CHANGE_FAILED;
      }
      if (flags == CDS_TEST) {
        return instance->fail_test_mode ? DISP_CHANGE_BADMODE : DISP_CHANGE_SUCCESSFUL;
      }
      EXPECT_EQ(flags, 0U);
      ++instance->gdi_changes;
      auto &source_mode = instance->modes.at(instance->paths.back().sourceInfo.modeInfoIdx).sourceMode;
      source_mode.width = mode->dmPelsWidth;
      source_mode.height = mode->dmPelsHeight;
      instance->paths.back().targetInfo.refreshRate = {mode->dmDisplayFrequency, 1};
      return DISP_CHANGE_SUCCESSFUL;
    }

    /** @brief Accept writes only on the exact adapter, target and active timing. */
    static bool set_hdr(const DISPLAYCONFIG_PATH_INFO &path, bool enable) {
      EXPECT_EQ(path.targetInfo.id, 12U);
      EXPECT_EQ(path.targetInfo.adapterId.LowPart, instance->rebuilt ? 9U : 1U);
      EXPECT_EQ(path.targetInfo.adapterId.HighPart, 0);
      EXPECT_TRUE(path.flags & DISPLAYCONFIG_PATH_ACTIVE);
      instance->writes.push_back(enable);
      if (instance->refuse_color) {
        return false;
      }
      instance->enabled = enable;
      if (instance->extend_on_color) {
        instance->paths.push_back(make_path(0));
        instance->paths.push_back(make_path(1));
        instance->modes.front().sourceMode.position = {3840, 0};
      }
      if (instance->reset_timing) {
        instance->paths.front().targetInfo.refreshRate = {60, 1};
      }
      if (!enable || !instance->color_delay) {
        instance->active_hdr = enable;
      }
      return true;
    }

    /** @brief Simulate delayed DXGI publication after Windows has already committed a color change. */
    static std::optional<bool> pq(const std::string &name) {
      EXPECT_EQ(name, instance->rename_source && instance->active_hdr ? "Display42" : "Display3");
      if (instance->dxgi_delay) {
        --instance->dxgi_delay;
        return std::nullopt;
      }
      return instance->active_hdr && !instance->no_pq;
    }

    /** @brief Only the simulated owned adapter can resolve to a replacement endpoint. */
    static bool locate(LUID &adapter, UINT32 &target) {
      ++instance->lookups;
      adapter = {instance->rebuilt ? 9U : 1U, 0};
      target = 12;
      return !instance->lose_owner;
    }

    /** @brief Return entry points that only operate on the simulated desktop. */
    static ss::display_api_t api() {
      return {sizes, query, info, apply, enum_mode, change_mode, wait, set_hdr, pq, [](const std::wstring &name) {
                if (name == L"Replacement" && instance->unknown_replacement) {
                  return ss::monitor_kind_t::unknown;
                }
                return name == L"Monitor12" || (instance->old_virtual && name.starts_with(L"Legacy")) ? ss::monitor_kind_t::virtual_display : ss::monitor_kind_t::physical;
              },
              locate};
    }

    /** @brief Advance simulated monitor enumeration without sleeping. */
    static void WINAPI wait(DWORD) {
      ++instance->waits;
      if (instance->enabled && instance->color_delay && !--instance->color_delay) {
        instance->active_hdr = true;
      }
      if (instance->cancel_on_wait) {
        instance->cancel_on_wait->request_stop();
      }
    }
  };

  /** @brief Exercise the production layout and color controller without opening real Windows displays. */
  struct SuperScreenHdr: BaseTest {
    desktop_t desktop;  ///< Two physical monitors and the owned virtual target.
    ss::layout_t layout {desktop.api()};  ///< Layout configured entirely with synthetic CCD and DXGI calls.
    std::string error, capture;  ///< Operation results.
    ss::mode_t host;  ///< Saved primary display mode.

    /** @brief Start in the tablet's landscape mode with a verified desktop. */
    void SetUp() override {
      BaseTest::SetUp();
      EXPECT_FALSE(layout.configure_hdr(true, capture).has_value());
      ASSERT_TRUE(layout.save({}, host, error)) << error;
      ASSERT_TRUE(layout.activate({1, 0}, 12, {3392, 2400, 120}, capture, error)) << error;
    }
  };

  /** @brief Wait for the real color mode, the new GDI source, and PQ rather than just a successful setter. */
  TEST_F(SuperScreenHdr, WaitsForActivePqAndRebindsBeforeCapture) {
    desktop.color_delay = 3;
    desktop.dxgi_delay = 2;
    desktop.rename_source = true;
    EXPECT_EQ(layout.configure_hdr(true, capture), true);
    EXPECT_EQ(capture, "Display42");
    EXPECT_EQ(desktop.waits, 5U);
    EXPECT_EQ(layout.configure_hdr(true, capture), true);
    EXPECT_EQ(desktop.writes, std::vector<bool> {true});
    EXPECT_EQ(layout.configure_hdr(false, capture), false);
    EXPECT_EQ(capture, "Display3");
    EXPECT_EQ(layout.configure_hdr(false, capture), false);
    EXPECT_EQ(desktop.writes, (std::vector<bool> {true, false}));
    ASSERT_TRUE(layout.restore(error)) << error;
    EXPECT_FALSE(layout.configure_hdr(true, capture).has_value());
    EXPECT_EQ(desktop.paths.size(), 2U);
  }

  /** @brief Rotation, new timings and a reset during capture recreation can each require a new HDR write. */
  TEST_F(SuperScreenHdr, ReappliesAfterRotationAndRecreationWithoutAnInfiniteLoop) {
    ASSERT_EQ(layout.configure_hdr(true, capture), true);
    for (const auto &mode : {ss::mode_t {2400, 3392, 120}, ss::mode_t {3392, 2400, 60}}) {
      desktop.enabled = desktop.active_hdr = false;
      ASSERT_TRUE(layout.activate({1, 0}, 12, mode, capture, error)) << error;
      ASSERT_EQ(layout.configure_hdr(true, capture), true);
    }
    desktop.enabled = desktop.active_hdr = false;
    ASSERT_EQ(layout.configure_hdr(true, capture), true);
    desktop.enabled = desktop.active_hdr = false;
    EXPECT_EQ(layout.configure_hdr(true, capture), false);
    EXPECT_EQ(desktop.writes.size(), 4U);
    EXPECT_EQ(desktop.calls, 3U);
    desktop.renumber = true;
    ASSERT_TRUE(layout.restore(error)) << error;
    EXPECT_EQ(desktop.paths[1].targetInfo.id, 111U);
  }

  /** @brief HDR failure is an SDR decision on a still usable desktop, including policy and query failures. */
  TEST_F(SuperScreenHdr, UnsupportedBlockedAndUnreadableTargetsStayUsable) {
    desktop.supports_hdr = false;
    EXPECT_EQ(layout.configure_hdr(true, capture), false);
    desktop.supports_hdr = true;
    desktop.policy_limited = true;
    EXPECT_EQ(layout.configure_hdr(true, capture), false);
    desktop.policy_limited = false;
    desktop.color_error = ERROR_ACCESS_DENIED;
    EXPECT_EQ(layout.configure_hdr(true, capture), false);
    EXPECT_TRUE(desktop.writes.empty());
    desktop.color_error = ERROR_SUCCESS;
    desktop.refuse_color = true;
    EXPECT_EQ(layout.configure_hdr(true, capture), false);
    EXPECT_EQ(desktop.writes, std::vector<bool> {true});
    EXPECT_EQ(capture, "Display3");
    EXPECT_EQ(desktop.calls, 1U);
    EXPECT_TRUE(layout.restore(error));
  }

  /** @brief Enabling HDR must be undone if scan-out or DXGI never leaves SDR. */
  TEST_F(SuperScreenHdr, RollsBackAStalledWindowsOrDxgiSwitch) {
    for (bool stale_dxgi : {false, true}) {
      desktop.no_pq = stale_dxgi;
      desktop.color_delay = stale_dxgi ? 0 : 100;
      desktop.waits = 0;
      desktop.writes.clear();
      ASSERT_TRUE(layout.activate({1, 0}, 12, {3392, 2400, 120}, capture, error)) << error;
      EXPECT_EQ(layout.configure_hdr(true, capture), false);
      EXPECT_EQ(desktop.writes, (std::vector<bool> {true, false}));
      EXPECT_FALSE(desktop.enabled);
      EXPECT_FALSE(desktop.active_hdr);
      EXPECT_LE(desktop.waits, 32U);
    }
  }

  /** @brief Modern WCG and legacy wide-color flags cannot be mistaken for HDR, even with 10-bit output. */
  TEST_F(SuperScreenHdr, DistinguishesWideGamutFromPqAndSupportsLegacyCcd) {
    desktop.wide_only = true;
    desktop.supports_hdr = false;
    EXPECT_EQ(layout.configure_hdr(true, capture), false);
    desktop.legacy_color = true;
    desktop.supports_hdr = true;
    EXPECT_EQ(layout.configure_hdr(true, capture), false);
    EXPECT_TRUE(desktop.writes.empty());
    desktop.wide_only = false;
    EXPECT_EQ(layout.configure_hdr(true, capture), true);
    EXPECT_EQ(layout.configure_hdr(false, capture), false);
    EXPECT_EQ(desktop.writes, (std::vector<bool> {true, false}));
  }

  /** @brief Windows may re-enable both original displays when the virtual target changes color mode. */
  TEST_F(SuperScreenHdr, RestoresExclusiveLayoutInTheSameLaunchForBothColorDirections) {
    desktop.extend_on_color = true;
    for (bool hdr : {true, false}) {
      ASSERT_EQ(layout.configure_hdr(hdr, capture), hdr);
      ASSERT_EQ(desktop.paths.size(), 1U);
      EXPECT_EQ(desktop.paths.front().targetInfo.id, 12U);
      EXPECT_EQ(desktop.modes.front().sourceMode.position.x, 0);
      EXPECT_EQ(desktop.modes.front().sourceMode.width, 3392U);
      EXPECT_EQ(desktop.modes.front().sourceMode.height, 2400U);
    }
    EXPECT_EQ(desktop.writes, (std::vector<bool> {true, false}));
    EXPECT_EQ(desktop.calls, 3U);
    ASSERT_TRUE(layout.restore(error)) << error;
    ASSERT_EQ(desktop.paths.size(), 2U);
    EXPECT_EQ(desktop.modes[1].sourceMode.position.x, -1080);
  }

  /** @brief Reapply the requested refresh without spending another color write or losing the original snapshot. */
  TEST_F(SuperScreenHdr, RepairsResetTimingAndKeepsTheColorRetryLimit) {
    desktop.reset_timing = true;
    for (int i = 0; i < 2; ++i) {
      desktop.active_hdr = desktop.enabled = false;
      EXPECT_EQ(layout.configure_hdr(true, capture), true);
      EXPECT_EQ(desktop.paths.front().targetInfo.refreshRate.Numerator, 120000U);
    }
    desktop.active_hdr = desktop.enabled = false;
    EXPECT_EQ(layout.configure_hdr(true, capture), false);
    EXPECT_EQ(desktop.writes.size(), 2U);
    EXPECT_EQ(desktop.calls, 3U);
  }

  /** @brief The persisted layout cannot be changed again without a fresh match to the owned PnP device. */
  TEST_F(SuperScreenHdr, DoesNotRepairAnUnauthenticatedAdapter) {
    desktop.extend_on_color = desktop.lose_owner = true;
    EXPECT_FALSE(layout.configure_hdr(true, capture).has_value());
    EXPECT_EQ(desktop.calls, 1U);
    EXPECT_TRUE(layout.restore(error));
  }

  /** @brief A failed topology repair cannot publish an unverified source or overwrite the physical snapshot. */
  TEST_F(SuperScreenHdr, FailedReisolationPreservesOriginalSnapshot) {
    desktop.extend_on_color = true;
    desktop.apply_error = ERROR_ACCESS_DENIED;
    EXPECT_FALSE(layout.configure_hdr(true, capture).has_value());
    EXPECT_EQ(desktop.writes, std::vector<bool> {true});
    EXPECT_TRUE(layout.has_saved_layout());
    desktop.apply_error = ERROR_SUCCESS;
    desktop.primary_hdr = false;
    ASSERT_TRUE(layout.restore(error)) << error;
    EXPECT_EQ(desktop.paths.size(), 2U);
    EXPECT_EQ(desktop.writes.size(), 1U);
    EXPECT_FALSE(desktop.primary_hdr);
  }

  /** @brief Never submit the color change if a newer display request supersedes the capability query. */
  TEST_F(SuperScreenHdr, CancellationDuringCapabilityReadPreventsWriting) {
    std::stop_source cancel;
    desktop.cancel_on_color = &cancel;
    EXPECT_FALSE(layout.configure_hdr(true, capture, cancel.get_token()).has_value());
    EXPECT_EQ(desktop.waits, 0U);
    EXPECT_TRUE(desktop.writes.empty());
  }

  /** @brief A newly enumerated endpoint is usable only after confirming the dedicated driver again. */
  TEST_F(SuperScreenHdr, RebindsAnOwnedReplacementButNotAnotherAdapter) {
    desktop.rebuilt = true;
    desktop.paths.front().targetInfo.adapterId.LowPart = 7;
    EXPECT_FALSE(layout.configure_hdr(true, capture).has_value());
    EXPECT_TRUE(desktop.writes.empty());
    EXPECT_EQ(desktop.lookups, 3U);
    desktop.paths.front().targetInfo.adapterId.LowPart = 9;
    EXPECT_EQ(layout.configure_hdr(true, capture), true);
    EXPECT_EQ(desktop.lookups, 4U);
    EXPECT_EQ(layout.configure_hdr(true, capture), true);
    EXPECT_EQ(desktop.lookups, 4U);
    EXPECT_EQ(desktop.writes, std::vector<bool> {true});
  }

  /** @brief A stale LUID, monitor, GDI source or timing must never select another device. */
  TEST_F(SuperScreenHdr, RejectsReusedTargetOrUnverifiedTimingBeforeWriting) {
    auto &path = desktop.paths.front();
    path.targetInfo.adapterId.HighPart = 1;
    EXPECT_FALSE(layout.configure_hdr(true, capture).has_value());
    path.targetInfo.adapterId.HighPart = 0;
    desktop.name_error = ERROR_NOT_FOUND;
    EXPECT_FALSE(layout.configure_hdr(true, capture).has_value());
    desktop.name_error = ERROR_SUCCESS;
    desktop.missing_virtual_source = true;
    EXPECT_FALSE(layout.configure_hdr(true, capture).has_value());
    desktop.missing_virtual_source = false;
    path.targetInfo.refreshRate = {60, 1};
    EXPECT_FALSE(layout.configure_hdr(true, capture).has_value());
    EXPECT_TRUE(desktop.writes.empty());
  }

  /** @brief Stop polling immediately on disconnect and let the serialized owner restore the desktop. */
  TEST_F(SuperScreenHdr, DisconnectCancelsPendingSwitchAndRestoresLayout) {
    std::stop_source cancel;
    desktop.cancel_on_wait = &cancel;
    desktop.color_delay = 5;
    EXPECT_FALSE(layout.configure_hdr(true, capture, cancel.get_token()).has_value());
    EXPECT_EQ(desktop.waits, 1U);
    EXPECT_EQ(desktop.writes, std::vector<bool> {true});
    EXPECT_TRUE(layout.restore(error)) << error;
    EXPECT_EQ(desktop.paths.size(), 2U);
  }

  /** @brief Only an independent extension may receive an HDR request in the physical-display-preserving build. */
  TEST(SuperScreenLayout, ExtendedHdrNeverTouchesAnOriginalOrMirroredOutput) {
    desktop_t desktop;
    desktop.preserve_pair = true;
    ss::layout_t layout(desktop.api(), true);
    ss::mode_t host;
    std::string capture, error;
    ASSERT_TRUE(layout.save({}, host, error));
    desktop.attach_extension();
    ASSERT_TRUE(layout.activate({1, 0}, 12, {2772, 1272, 60}, capture, error)) << error;
    EXPECT_EQ(layout.configure_hdr(true, capture), true);
    desktop.paths.back().sourceInfo.id = 0;
    EXPECT_FALSE(layout.configure_hdr(false, capture).has_value());
    EXPECT_EQ(desktop.writes, std::vector<bool> {true});
    EXPECT_EQ(desktop.attempts, 0U);
    desktop.paths.pop_back();
    desktop.modes.pop_back();
    EXPECT_EQ(layout.restore_physical(error, true), ss::layout_result_t::complete);
    EXPECT_TRUE(layout.finish_recovery(error));
  }

  /** @brief Own a temporary journal under the test working directory. */
  struct recovery_file_t {
    std::filesystem::path path = std::filesystem::current_path() / ("test-ccd-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()) + ".bin");  ///< Private file for this test.

    /** @brief Remove residual test data after assertion failures. */
    ~recovery_file_t() {
      std::error_code ec;
      std::filesystem::remove(path, ec);
      for (const auto &file : std::filesystem::directory_iterator(path.parent_path())) {
        if (file.path().wstring().starts_with(path.wstring() + L".virtual-") && file.path().extension() == L".bak") {
          std::filesystem::remove(file, ec);
        }
      }
    }
  };

  /** @brief The safe test variant can extend, update and release without submitting any exclusive topology. */
  TEST(SuperScreenLayout, ExtendedTestRequiresBothPhysicalMonitorsOnEverySubmission) {
    desktop_t desktop;
    desktop.preserve_pair = true;
    ss::layout_t layout(desktop.api(), true);
    ss::mode_t host;
    std::string error, capture;
    ASSERT_TRUE(layout.save("", host, error)) << error;
    EXPECT_FALSE(layout.activate({2, 0}, 12, {1280, 720, 60}, capture, error));
    EXPECT_TRUE(capture.empty());
    EXPECT_FALSE(layout.activate({1, 0}, 12, {2772, 1272, 60}, capture, error));
    desktop.attach_extension();
    desktop.replacement = true;
    EXPECT_FALSE(layout.activate({1, 0}, 12, {1280, 720, 60}, capture, error));
    EXPECT_TRUE(capture.empty());
    EXPECT_EQ(desktop.attempts, 0U);
    desktop.replacement = false;
    EXPECT_FALSE(layout.activate({1, 0}, 12, {1280, 720, 60}, capture, error));
    EXPECT_TRUE(capture.empty());
    EXPECT_EQ(desktop.calls, 0U);
    std::stop_source stop;
    desktop.missing_names = 1;
    desktop.cancel_on_wait = &stop;
    EXPECT_FALSE(layout.activate({1, 0}, 12, {1280, 720, 60}, capture, error, stop.get_token()));
    EXPECT_EQ(desktop.calls, 0U);
    desktop.fail_test_mode = true;
    EXPECT_FALSE(layout.activate({1, 0}, 12, {2772, 1272, 120}, capture, error));
    EXPECT_EQ(desktop.gdi_changes, 0U);
    desktop.fail_test_mode = false;
    desktop.extension_pending = 3;
    const auto waits_before = desktop.waits;
    for (auto rate : {60.0, 120.0, 120.0}) {
      ASSERT_TRUE(layout.activate({1, 0}, 12, {2772, 1272, rate}, capture, error)) << error;
      EXPECT_EQ(capture, "Display3");
      EXPECT_EQ(desktop.modes.back().sourceMode.position.x, 1920);
    }
    EXPECT_EQ(layout.restore_physical(error), ss::layout_result_t::release_then_verify);
    EXPECT_EQ(layout.restore_physical(error, true), ss::layout_result_t::failed);
    desktop.paths.pop_back();
    EXPECT_EQ(layout.restore_physical(error, true), ss::layout_result_t::complete);
    EXPECT_TRUE(layout.finish_recovery(error));
    EXPECT_EQ(desktop.calls, 0U);
    EXPECT_EQ(desktop.gdi_changes, 1U);
    EXPECT_EQ(desktop.waits, waits_before + 3);
  }

  /** @brief An unreadable, overlapping or unidentified extension is never published to capture. */
  TEST(SuperScreenLayout, ExtendedTestRejectsUnverifiedOrOverlappingSources) {
    desktop_t desktop;
    desktop.preserve_pair = true;
    ss::layout_t layout(desktop.api(), true);
    ss::mode_t host;
    std::string error, capture;
    ASSERT_TRUE(layout.save("", host, error));
    desktop.attach_extension();
    desktop.fail_active_query = true;
    EXPECT_FALSE(layout.activate({1, 0}, 12, {2772, 1272, 60}, capture, error));
    EXPECT_EQ(layout.restore_physical(error), ss::layout_result_t::failed);
    desktop.fail_active_query = false;
    desktop.missing_virtual_source = true;
    EXPECT_FALSE(layout.activate({1, 0}, 12, {2772, 1272, 60}, capture, error));
    desktop.missing_virtual_source = false;
    desktop.modes.back().sourceMode.position.x = 0;
    EXPECT_FALSE(layout.activate({1, 0}, 12, {2772, 1272, 60}, capture, error));
    EXPECT_TRUE(capture.empty());
    EXPECT_EQ(desktop.attempts, 0U);
  }

  /** @brief Driver rejection and topology races between preview, commit and readback preserve the physical desktop. */
  TEST(SuperScreenLayout, ExtendedTestRechecksIdentityAndTimingAcrossDriverCalls) {
    const auto reject = [](decltype(ss::display_api_t::change_mode) hook) {
      desktop_t desktop;
      desktop.preserve_pair = true;
      auto api = desktop.api();
      api.change_mode = hook;
      ss::layout_t layout(api, true);
      ss::mode_t host;
      std::string error, capture;
      ASSERT_TRUE(layout.save("", host, error));
      desktop.attach_extension();
      EXPECT_FALSE(layout.activate({1, 0}, 12, {2772, 1272, 120}, capture, error));
      EXPECT_FALSE(error.empty());
      EXPECT_TRUE(capture.empty());
      EXPECT_EQ(desktop.attempts, 0U);
    };
    reject([](LPCWSTR, DEVMODEW *, HWND, DWORD flags, LPVOID) -> LONG {
      if (flags == CDS_TEST) {
        desktop_t::instance->replacement = true;
      } else {
        ADD_FAILURE() << "Cannot commit after the physical monitor identity changed";
      }
      return DISP_CHANGE_SUCCESSFUL;
    });
    reject([](LPCWSTR, DEVMODEW *, HWND, DWORD flags, LPVOID) -> LONG {
      return flags == CDS_TEST ? DISP_CHANGE_SUCCESSFUL : DISP_CHANGE_FAILED;
    });
    reject([](LPCWSTR, DEVMODEW *, HWND, DWORD flags, LPVOID) -> LONG {
      if (flags == 0) {
        desktop_t::instance->replacement = true;
      }
      return DISP_CHANGE_SUCCESSFUL;
    });
    reject([](LPCWSTR, DEVMODEW *, HWND, DWORD, LPVOID) -> LONG {
      // A successful GDI result can still leave the old virtual timing active.
      return DISP_CHANGE_SUCCESSFUL;
    });
  }

  /** @brief A later mode change restores the original two-screen layout even when target IDs change. */
  TEST(SuperScreenLayout, SwitchTwiceAndRestoreRenumberedExtendedDesktop) {
    desktop_t desktop;
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error, capture;
    ASSERT_TRUE(layout.save("display2", host, error)) << error;
    EXPECT_EQ(host.width, 1080U);
    EXPECT_EQ(host.height, 1920U);
    EXPECT_DOUBLE_EQ(host.refresh_rate, 120000.0 / 1001);
    ASSERT_TRUE(layout.activate({1, 0}, 12, {2560, 1440, 119.88}, capture, error)) << error;
    EXPECT_EQ(capture, "Display3");
    const auto queries = desktop.queries;
    ASSERT_TRUE(layout.save(capture, host, error));
    EXPECT_EQ(desktop.queries, queries);
    EXPECT_EQ(host.width, 1080U);
    ASSERT_TRUE(layout.activate({1, 0}, 12, {1280, 720, 90}, capture, error)) << error;
    desktop.renumber = true;
    desktop.absent = true;
    EXPECT_EQ(layout.restore_physical(error), ss::layout_result_t::physical_only);
    EXPECT_FALSE(error.empty());
    ASSERT_EQ(desktop.paths.size(), 1U);
    EXPECT_EQ(desktop.paths[0].targetInfo.id, 10U);
    EXPECT_FALSE(layout.finish_recovery(error));
    EXPECT_EQ(layout.restore_physical(error), ss::layout_result_t::physical_only);
    EXPECT_EQ(desktop.calls, 3U);
    desktop.absent = false;
    ASSERT_TRUE(layout.restore(error)) << error;
    ASSERT_EQ(desktop.paths.size(), 2U);
    EXPECT_EQ(desktop.paths[1].targetInfo.id, 111U);
    EXPECT_EQ(desktop.paths[1].targetInfo.rotation, DISPLAYCONFIG_ROTATION_ROTATE90);
    EXPECT_EQ(desktop.modes[1].sourceMode.position.x, -1080);
    EXPECT_TRUE(layout.restore(error));
    EXPECT_EQ(desktop.calls, 4U);
  }

  /** @brief A substituted frequency leaves both the previous virtual mode and original desktop recoverable. */
  TEST(SuperScreenLayout, SubstitutedRefreshKeepsSnapshotForCallerRollback) {
    desktop_t desktop;
    desktop.substitute = true;
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error, capture;
    ASSERT_TRUE(layout.save("Disconnected display", host, error)) << error;
    EXPECT_EQ(host.width, 1920U);
    ASSERT_TRUE(layout.activate({1, 0}, 12, {1280, 720, 60}, capture, error));
    EXPECT_FALSE(layout.activate({1, 0}, 12, {1920, 1080, 59.94}, capture, error));
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(capture.empty());
    ASSERT_TRUE(layout.activate({1, 0}, 12, {1280, 720, 60}, capture, error));
    EXPECT_EQ(desktop.modes[0].sourceMode.width, 1280U);
    ASSERT_TRUE(layout.restore(error));
    EXPECT_EQ(desktop.paths.size(), 2U);
    EXPECT_EQ(desktop.calls, 4U);
  }

  /** @brief Missing snapshots, adapter mismatches and invalid rates never activate an unintended display. */
  TEST(SuperScreenLayout, RejectInvalidModeAndStaleTargetIdentity) {
    desktop_t desktop;
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error, capture;
    EXPECT_FALSE(layout.activate({1, 0}, 12, {800, 600, 60}, capture, error));
    EXPECT_EQ(desktop.calls, 0U);
    ASSERT_TRUE(layout.save("", host, error));
    EXPECT_FALSE(layout.activate({2, 0}, 12, {800, 600, 60}, capture, error));
    EXPECT_FALSE(layout.activate({1, 0}, 10, {800, 600, 60}, capture, error));
    ASSERT_TRUE(layout.save("", host, error));
    EXPECT_FALSE(layout.activate({1, 0}, 12, {800, 600, std::numeric_limits<double>::quiet_NaN()}, capture, error));
    EXPECT_EQ(desktop.paths.size(), 2U);
  }

  /** @brief Virtual-aware targets retain mode table links, physical timings and dynamic refresh settings. */
  TEST(SuperScreenLayout, PreserveVirtualAwareModesAcrossRecoveryRetries) {
    desktop_t desktop;
    desktop.aware = true;
    for (size_t i = 0; i < desktop.paths.size(); ++i) {
      auto &path = desktop.paths[i];
      path.flags |= DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE | DISPLAYCONFIG_PATH_BOOST_REFRESH_RATE;
      path.sourceInfo.modeInfoIdx = (static_cast<UINT32>(i) << 16) | 0xffff;
      path.targetInfo.modeInfoIdx = (static_cast<UINT32>(desktop.modes.size()) << 16) | 0xffff;
      DISPLAYCONFIG_MODE_INFO timing {};
      timing.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
      timing.id = path.targetInfo.id;
      timing.adapterId = path.targetInfo.adapterId;
      timing.targetMode.targetVideoSignalInfo.vSyncFreq = {60000, 1001};
      path.targetInfo.refreshRate = {};
      desktop.modes.push_back(timing);
    }
    ss::layout_t layout(desktop.api());
    std::string capture, error;
    ss::mode_t host;
    desktop.query_error = ERROR_ACCESS_DENIED;
    EXPECT_FALSE(layout.save("", host, error));
    desktop.query_error = ERROR_SUCCESS;
    ASSERT_TRUE(layout.save("", host, error)) << error;
    EXPECT_DOUBLE_EQ(host.refresh_rate, 60000.0 / 1001);
    desktop.apply_error = ERROR_GEN_FAILURE;
    EXPECT_FALSE(layout.activate({1, 0}, 12, {640, 480, 60}, capture, error));
    desktop.apply_error = ERROR_SUCCESS;
    ASSERT_TRUE(layout.activate({1, 0}, 12, {640, 480, 60}, capture, error));
    desktop.apply_error = ERROR_GEN_FAILURE;
    EXPECT_FALSE(layout.restore(error));
    desktop.apply_error = ERROR_SUCCESS;
    desktop.renumber = true;
    desktop.query_error = ERROR_GEN_FAILURE;
    EXPECT_FALSE(layout.restore(error));
    desktop.query_error = ERROR_SUCCESS;
    ASSERT_TRUE(layout.restore(error)) << error;
    EXPECT_EQ(desktop.modes[3].id, 111U);
    EXPECT_EQ(desktop.paths[1].targetInfo.modeInfoIdx >> 16, 3U);
    EXPECT_TRUE(desktop.paths[1].flags & DISPLAYCONFIG_PATH_BOOST_REFRESH_RATE);
  }

  /** @brief Retire a disconnected HDMI-emulating adapter only after release and recapture the real desktop. */
  TEST(SuperScreenLayout, ArchivesOnlyProvenVirtualJournalAndRecapturesDual4K) {
    recovery_file_t journal;
    ss::mode_t host;
    std::string error, capture;
    {
      desktop_t desktop;
      ss::layout_t old(desktop.api());
      old.set_recovery_path(journal.path);
      desktop.legacy_names = true;
      desktop.paths.resize(1);
      desktop.paths.front().targetInfo.outputTechnology = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI;
      desktop.paths.front().targetInfo.refreshRate = {144, 1};
      ASSERT_TRUE(old.save("", host, error));
      desktop.query_error = ERROR_ACCESS_DENIED;
    }
    desktop_t desktop;
    desktop.modes[0].sourceMode = {3840, 2160, DISPLAYCONFIG_PIXELFORMAT_32BPP, {0, 0}};
    desktop.modes[1].sourceMode = {2160, 3840, DISPLAYCONFIG_PIXELFORMAT_32BPP, {-2160, 0}};
    desktop.paths[0].targetInfo.refreshRate = {240, 1};
    desktop.paths[1].targetInfo.refreshRate = {60, 1};
    ss::layout_t startup(desktop.api());
    startup.set_recovery_path(journal.path);
    desktop.invalid_queries = 4;
    EXPECT_EQ(startup.restore_physical(error, true), ss::layout_result_t::replacement_desktop);
    EXPECT_FALSE(startup.finish_recovery(error));
    EXPECT_FALSE(startup.save("", host, error));
    desktop.old_virtual = desktop.legacy_names = true;
    EXPECT_EQ(startup.restore_physical(error, true), ss::layout_result_t::failed);
    EXPECT_FALSE(startup.save("", host, error));
    desktop.legacy_names = false;
    EXPECT_EQ(startup.restore_physical(error), ss::layout_result_t::replacement_desktop);
    EXPECT_FALSE(startup.finish_recovery(error));
    ASSERT_EQ(startup.restore_physical(error, true, true), ss::layout_result_t::complete) << error;
    ASSERT_TRUE(startup.finish_recovery(error));
    EXPECT_FALSE(std::filesystem::exists(journal.path));
    EXPECT_TRUE(std::any_of(std::filesystem::directory_iterator(journal.path.parent_path()), std::filesystem::directory_iterator {}, [&](const auto &file) {
      return file.path().wstring().starts_with(journal.path.wstring() + L".virtual-") && file.path().extension() == L".bak" && file.file_size() > 0;
    }));
    EXPECT_EQ(desktop.attempts, 0U);
    ASSERT_TRUE(startup.save("", host, error));
    EXPECT_EQ(host.width, 3840U);
    EXPECT_DOUBLE_EQ(host.refresh_rate, 240);
    ASSERT_TRUE(startup.activate({1, 0}, 12, {2560, 1440, 90}, capture, error));
    ASSERT_EQ(startup.restore_physical(error), ss::layout_result_t::complete);
    ASSERT_EQ(desktop.paths.size(), 2U);
    EXPECT_EQ(desktop.paths[0].targetInfo.refreshRate.Numerator, 240U);
    EXPECT_EQ(desktop.paths[1].targetInfo.refreshRate.Numerator, 60U);
    EXPECT_EQ(desktop.paths[1].targetInfo.rotation, DISPLAYCONFIG_ROTATION_ROTATE90);
    EXPECT_EQ(desktop.modes[1].sourceMode.position.x, -2160);
    EXPECT_TRUE(desktop.primary_hdr);
    EXPECT_TRUE(desktop.writes.empty());
    const auto attempts = desktop.attempts;
    desktop.invalid_queries = 6;
    EXPECT_EQ(startup.restore_physical(error, true, true), ss::layout_result_t::failed);
    EXPECT_FALSE(startup.finish_recovery(error));
    EXPECT_EQ(desktop.attempts, attempts);
    EXPECT_TRUE(startup.restore(error));
    EXPECT_EQ(desktop.attempts, attempts);
  }

  /** @brief Idle recovery and reconnect checks cannot capture a new desktop between explicit enables. */
  TEST(SuperScreenLayout, OnlyExplicitEnableCreatesANewJournal) {
    recovery_file_t journal;
    desktop_t desktop;
    ss::layout_t layout(desktop.api());
    layout.set_recovery_path(journal.path);
    ss::mode_t host;
    std::string error;
    EXPECT_EQ(layout.restore_physical(error), ss::layout_result_t::complete);
    EXPECT_FALSE(layout.saved_host(host, error));
    EXPECT_EQ(desktop.queries, 0U);
    EXPECT_FALSE(layout.has_saved_layout());
    ASSERT_TRUE(layout.save("", host, error));
    const auto queries = desktop.queries;
    ASSERT_TRUE(layout.saved_host(host, error));
    EXPECT_EQ(desktop.queries, queries);
    ASSERT_TRUE(layout.restore(error));
    desktop.paths.front().targetInfo.refreshRate = {240, 1};
    const auto restored_queries = desktop.queries;
    EXPECT_EQ(layout.restore_physical(error), ss::layout_result_t::complete);
    EXPECT_FALSE(layout.saved_host(host, error));
    EXPECT_EQ(desktop.queries, restored_queries);
    EXPECT_FALSE(layout.has_saved_layout());
    ASSERT_TRUE(layout.save("", host, error));
    EXPECT_DOUBLE_EQ(host.refresh_rate, 240);
    EXPECT_TRUE(layout.restore(error));
  }

  /** @brief A virtual-only desktop without available hardware or an unknown output cannot be replaced. */
  TEST(SuperScreenLayout, RefusesUnsafeBaselines) {
    desktop_t desktop;
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error;
    desktop.legacy_names = desktop.old_virtual = true;
    EXPECT_FALSE(layout.save("", host, error));
    desktop.legacy_names = false;
    desktop.replacement = desktop.unknown_replacement = true;
    desktop.attach_extension();
    EXPECT_FALSE(layout.save("", host, error));
    EXPECT_FALSE(layout.has_saved_layout());
    EXPECT_EQ(desktop.attempts, 0U);
  }

  /** @brief Only the physical pair survives journal recovery, while normal teardown restores all three. */
  TEST(SuperScreenLayout, DetachesVirtualExtensionBeforeSaving) {
    recovery_file_t journal;
    desktop_t desktop;
    desktop.attach_extension();
    ss::mode_t host;
    std::string error;
    ss::layout_t layout(desktop.api());
    layout.set_recovery_path(journal.path);
    ASSERT_TRUE(layout.save("", host, error)) << error;
    EXPECT_EQ(desktop.paths.size(), 2U);
    EXPECT_EQ(host.width, 1920U);
    recovery_file_t copy;
    copy.path += ".copy";
    std::filesystem::copy_file(journal.path, copy.path);
    ASSERT_TRUE(layout.restore(error)) << error;
    EXPECT_EQ(desktop.paths.size(), 3U);
    ss::layout_t restarted(desktop.api());
    restarted.set_recovery_path(copy.path);
    ASSERT_TRUE(restarted.restore(error)) << error;
    EXPECT_EQ(desktop.paths.size(), 2U);
  }

  /** @brief Wake an inactive hardware output before saving a virtual-only desktop. */
  TEST(SuperScreenLayout, TemporarilyWakesConnectedPhysicalMonitor) {
    desktop_t desktop;
    desktop.attach_extension();
    desktop.paths = {desktop.paths.back()};
    desktop.paths.front().sourceInfo.modeInfoIdx = 0;
    desktop.modes = {desktop.modes.back()};
    desktop.modes.front().sourceMode.position = {};
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error;
    ASSERT_TRUE(layout.save("", host, error)) << error;
    EXPECT_EQ(host.width, 1024U);
    ASSERT_TRUE(layout.restore(error)) << error;
    ASSERT_EQ(desktop.paths.size(), 1U);
    EXPECT_EQ(desktop.paths.front().targetInfo.id, 12U);
  }

  /** @brief Cancellation after handoff rolls back without publishing a physical journal. */
  TEST(SuperScreenLayout, CancelledHandoffReturnsVirtualExtension) {
    desktop_t desktop;
    desktop.attach_extension();
    std::stop_source stop;
    desktop.cancel_switch = &stop;
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error;
    EXPECT_FALSE(layout.save("", host, error, stop.get_token()));
    EXPECT_FALSE(layout.has_saved_layout());
    EXPECT_EQ(desktop.calls, 2U);
    EXPECT_EQ(desktop.paths.size(), 3U);
  }

  /** @brief A virtual output that stays active cannot slip into the physical snapshot. */
  TEST(SuperScreenLayout, PersistentVirtualOutputTimesOutWithoutSaving) {
    desktop_t desktop;
    desktop.attach_extension();
    desktop.ignore_handoff = true;
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error;
    EXPECT_FALSE(layout.save("", host, error));
    EXPECT_FALSE(layout.has_saved_layout());
    EXPECT_EQ(desktop.waits, 20U);
    EXPECT_EQ(desktop.paths.size(), 3U);
  }

  /** @brief Never replace a verified desktop with an incomplete pre-stream layout. */
  TEST(SuperScreenLayout, RemovedVirtualExtensionLeavesPhysicalPairActive) {
    desktop_t desktop;
    desktop.attach_extension();
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error;
    ASSERT_TRUE(layout.save("", host, error)) << error;
    desktop.name_error = ERROR_DEVICE_NOT_CONNECTED;
    ASSERT_TRUE(layout.restore(error)) << error;
    EXPECT_EQ(desktop.paths.size(), 2U);
    EXPECT_EQ(desktop.calls, 1U);
  }

  /** @brief A fresh process recovers the first desktop after interrupted teardown and removes its journal. */
  TEST(SuperScreenLayout, StartupRecoversOriginalDesktopFromDurableJournal) {
    recovery_file_t journal;
    desktop_t desktop;
    ss::mode_t host;
    std::string error, capture;
    {
      ss::layout_t streaming(desktop.api());
      streaming.set_recovery_path(journal.path);
      EXPECT_FALSE(streaming.has_saved_layout());
      ASSERT_TRUE(streaming.save("Display2", host, error)) << error;
      ASSERT_TRUE(std::filesystem::exists(journal.path));
      ASSERT_TRUE(streaming.activate({1, 0}, 12, {2560, 1440, 90}, capture, error));
      ss::layout_t competing(desktop.api());
      competing.set_recovery_path(journal.path);
      EXPECT_TRUE(competing.has_saved_layout());
      const auto queries = desktop.queries;
      EXPECT_FALSE(competing.restore(error));
      EXPECT_EQ(desktop.queries, queries);
      desktop.absent = true;
      desktop.apply_error = ERROR_GEN_FAILURE;
    }
    desktop.apply_error = ERROR_SUCCESS;
    ASSERT_EQ(desktop.paths.size(), 1U);
    ASSERT_EQ(desktop.paths[0].targetInfo.id, 12U);
    ss::layout_t startup(desktop.api());
    startup.set_recovery_path(journal.path);
    ASSERT_TRUE(startup.has_saved_layout());
    EXPECT_FALSE(startup.save("", host, error));
    desktop.primary_absent = true;
    ASSERT_EQ(startup.restore_physical(error), ss::layout_result_t::originals_missing);
    ASSERT_TRUE(startup.save("", host, error)) << error;
    EXPECT_EQ(host.width, 1920U);
    ASSERT_TRUE(startup.activate({1, 0}, 12, {2772, 1272, 120}, capture, error)) << error;
    EXPECT_FALSE(startup.finish_recovery(error));
    EXPECT_TRUE(std::filesystem::exists(journal.path));
    desktop.primary_absent = false;
    const auto partial_calls = desktop.calls;
    EXPECT_EQ(startup.restore_physical(error), ss::layout_result_t::physical_only);
    EXPECT_EQ(desktop.calls, partial_calls + 1);
    ASSERT_EQ(desktop.paths.size(), 1U);
    ASSERT_EQ(desktop.paths[0].targetInfo.id, 10U);
    EXPECT_EQ(startup.restore_physical(error), ss::layout_result_t::physical_only);
    EXPECT_EQ(desktop.calls, partial_calls + 1);
    ASSERT_TRUE(std::filesystem::exists(journal.path));
    desktop.absent = false;
    desktop.renumber = true;
    EXPECT_FALSE(startup.finish_recovery(error));
    ASSERT_TRUE(startup.restore(error, true)) << error;
    EXPECT_TRUE(std::filesystem::exists(journal.path));
    const auto full_calls = desktop.calls;
    EXPECT_TRUE(startup.restore(error, true));
    EXPECT_EQ(desktop.calls, full_calls);
    ASSERT_TRUE(startup.finish_recovery(error)) << error;
    EXPECT_FALSE(startup.has_saved_layout());
    EXPECT_FALSE(std::filesystem::exists(journal.path));
    EXPECT_EQ(desktop.paths.size(), 2U);
    EXPECT_EQ(desktop.modes[1].sourceMode.position.x, -1080);
  }

  /** @brief An unplugged primary leaves the rotated secondary at the origin under its rebound source. */
  TEST(SuperScreenLayout, PromoteSurvivingSecondaryUntilPrimaryReconnects) {
    desktop_t desktop;
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error, capture;
    ASSERT_TRUE(layout.save("", host, error));
    ASSERT_TRUE(layout.activate({1, 0}, 12, {2560, 1440, 90}, capture, error));
    desktop.primary_absent = true;
    desktop.renumber = true;
    desktop.renumber_source = true;
    ASSERT_EQ(layout.restore_physical(error), ss::layout_result_t::physical_only);
    ASSERT_EQ(desktop.paths.size(), 1U);
    EXPECT_EQ(desktop.paths[0].targetInfo.id, 111U);
    EXPECT_EQ(desktop.paths[0].targetInfo.rotation, DISPLAYCONFIG_ROTATION_ROTATE90);
    EXPECT_EQ(desktop.modes[0].id, 5U);
    EXPECT_EQ(desktop.modes[0].sourceMode.position.x, 0);
    EXPECT_EQ(desktop.modes[0].sourceMode.width, 1080U);
    EXPECT_EQ(layout.restore_physical(error), ss::layout_result_t::physical_only);
    EXPECT_EQ(desktop.calls, 2U);
    desktop.primary_absent = false;
    ASSERT_TRUE(layout.restore(error)) << error;
    EXPECT_EQ(desktop.modes[1].sourceMode.position.x, -1080);
    EXPECT_EQ(desktop.calls, 3U);
  }

  /** @brief Reconnecting a target with only one source can require moving an earlier target to another source. */
  TEST(SuperScreenLayout, ReassignsSourcesToRestoreAllReconnectedDisplays) {
    desktop_t desktop;
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error, capture;
    ASSERT_TRUE(layout.save("", host, error));
    ASSERT_TRUE(layout.activate({1, 0}, 12, {2560, 1440, 90}, capture, error));
    desktop.absent = true;
    ASSERT_EQ(layout.restore_physical(error), ss::layout_result_t::physical_only);
    ASSERT_EQ(desktop.paths.size(), 1U);
    EXPECT_EQ(desktop.paths[0].sourceInfo.id, 0U);

    desktop.absent = false;
    desktop.renumber = true;
    desktop.source_contention = true;
    ASSERT_EQ(layout.restore_physical(error), ss::layout_result_t::complete) << error;
    ASSERT_EQ(desktop.paths.size(), 2U);
    ASSERT_EQ(desktop.modes.size(), 2U);
    EXPECT_EQ(desktop.paths[0].targetInfo.id, 10U);
    EXPECT_EQ(desktop.paths[0].sourceInfo.id, 2U);
    EXPECT_EQ(desktop.modes[0].id, 2U);
    EXPECT_EQ(desktop.modes[0].sourceMode.position.x, 0);
    EXPECT_EQ(desktop.paths[1].targetInfo.id, 111U);
    EXPECT_EQ(desktop.paths[1].sourceInfo.id, 0U);
    EXPECT_EQ(desktop.modes[1].id, 0U);
    EXPECT_EQ(desktop.modes[1].sourceMode.position.x, -1080);
    EXPECT_EQ(layout.restore_physical(error), ss::layout_result_t::complete);
    EXPECT_EQ(desktop.calls, 3U);
    EXPECT_TRUE(layout.finish_recovery(error));
  }

  /** @brief Distinct targets originally mirrored on one source keep sharing that source after a reconnect. */
  TEST(SuperScreenLayout, RestoresMirroredTargetsOnTheirSharedSource) {
    desktop_t desktop;
    desktop.paths[1].sourceInfo = desktop.paths[0].sourceInfo;
    desktop.modes.resize(1);
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error, capture;
    ASSERT_TRUE(layout.save("", host, error));
    ASSERT_TRUE(layout.activate({1, 0}, 12, {2560, 1440, 90}, capture, error));
    desktop.renumber = true;
    desktop.source_contention = true;
    ASSERT_TRUE(layout.restore(error)) << error;
    ASSERT_EQ(desktop.paths.size(), 2U);
    ASSERT_EQ(desktop.modes.size(), 1U);
    EXPECT_EQ(desktop.paths[0].targetInfo.id, 10U);
    EXPECT_EQ(desktop.paths[1].targetInfo.id, 111U);
    EXPECT_EQ(desktop.paths[0].sourceInfo.id, 0U);
    EXPECT_EQ(desktop.paths[1].sourceInfo.id, 0U);
    EXPECT_EQ(desktop.paths[0].sourceInfo.modeInfoIdx, desktop.paths[1].sourceInfo.modeInfoIdx);
  }

  /** @brief A replacement physical output can take over when the original remote screen disappears. */
  TEST(SuperScreenLayout, MissingOriginalRestoresConnectedHdmiWithoutDiscardingSnapshot) {
    desktop_t desktop;
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error, capture;
    ASSERT_TRUE(layout.save("", host, error));
    ASSERT_TRUE(layout.activate({1, 0}, 12, {2560, 1440, 90}, capture, error));
    desktop.primary_absent = desktop.replacement = desktop.connected_hdmi = desktop.reject_saved_partial = true;
    desktop.fail_active_query = true;
    EXPECT_EQ(layout.restore_physical(error), ss::layout_result_t::failed);
    desktop.fail_active_query = false;
    EXPECT_EQ(layout.restore_physical(error, true, true), ss::layout_result_t::failed);
    desktop.lose_owner = true;
    EXPECT_EQ(layout.restore_physical(error), ss::layout_result_t::failed);
    desktop.lose_owner = false;
    desktop.unknown_replacement = true;
    EXPECT_EQ(layout.restore_physical(error), ss::layout_result_t::failed);
    desktop.unknown_replacement = false;
    EXPECT_EQ(desktop.attempts, 1U);
    desktop.apply_error = ERROR_ACCESS_DENIED;
    EXPECT_EQ(layout.restore_physical(error), ss::layout_result_t::failed);
    desktop.apply_error = ERROR_SUCCESS;
    EXPECT_EQ(layout.restore_physical(error), ss::layout_result_t::replacement_desktop);
    EXPECT_EQ(layout.restore_physical(error, true), ss::layout_result_t::replacement_desktop);
    EXPECT_EQ(desktop.paths.front().targetInfo.id, 11U);
    const auto attempts = desktop.attempts;
    EXPECT_EQ(layout.restore_physical(error, true), ss::layout_result_t::replacement_desktop);
    EXPECT_EQ(desktop.attempts, attempts);
    EXPECT_FALSE(layout.finish_recovery(error));
    desktop.primary_absent = desktop.replacement = false;
    EXPECT_TRUE(layout.restore(error)) << error;
  }

  /** @brief Windows can choose a safe timing for an original monitor while its saved timing is unavailable. */
  TEST(SuperScreenLayout, UsePreferredTimingOnKnownSurvivingMonitor) {
    desktop_t desktop;
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error, capture;
    ASSERT_TRUE(layout.save("", host, error));
    ASSERT_TRUE(layout.activate({1, 0}, 12, {2560, 1440, 90}, capture, error));
    desktop.primary_absent = true;
    desktop.replacement = true;
    desktop.absent = true;
    desktop.reject_saved_partial = true;
    EXPECT_EQ(layout.restore_physical(error), ss::layout_result_t::originals_missing);
    EXPECT_EQ(desktop.calls, 1U);
    EXPECT_EQ(desktop.paths[0].targetInfo.id, 12U);
    desktop.absent = desktop.replacement = false;
    ASSERT_EQ(layout.restore_physical(error), ss::layout_result_t::physical_only);
    EXPECT_EQ(desktop.paths[0].targetInfo.id, 11U);
    EXPECT_EQ(desktop.modes[0].sourceMode.width, 1024U);
    const auto fallback_attempts = desktop.attempts;
    EXPECT_EQ(layout.restore_physical(error), ss::layout_result_t::physical_only);
    EXPECT_EQ(desktop.calls, 2U);
    EXPECT_EQ(desktop.attempts, fallback_attempts);
    desktop.primary_absent = false;
    ASSERT_TRUE(layout.restore(error)) << error;
    EXPECT_EQ(desktop.calls, 3U);
  }

  /** @brief Invalid and truncated journals survive startup untouched and never reach CCD. */
  TEST(SuperScreenLayout, DamagedJournalBlocksChangesWithoutCallingWindows) {
    recovery_file_t journal;
    desktop_t desktop;
    ss::mode_t host;
    std::string error;
    {
      ss::layout_t original(desktop.api());
      original.set_recovery_path(journal.path);
      ASSERT_TRUE(original.save("", host, error)) << error;
    }
    ss::layout_t startup(desktop.api());
    startup.set_recovery_path(journal.path);
    auto enumerations = desktop.queries;
    {
      std::fstream damaged(journal.path, std::ios::binary | std::ios::in | std::ios::out);
      damaged.seekp(-1, std::ios::end);
      damaged.put('x');
    }
    ASSERT_TRUE(startup.has_saved_layout());
    EXPECT_FALSE(startup.restore(error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(startup.save("", host, error));
    ASSERT_TRUE(std::filesystem::exists(journal.path));
    std::filesystem::resize_file(journal.path, 3);
    EXPECT_FALSE(startup.restore(error));
    EXPECT_EQ(std::filesystem::file_size(journal.path), 3U);
    EXPECT_EQ(desktop.queries, enumerations);
    EXPECT_EQ(desktop.calls, 0U);
  }

  /** @brief An indirect driver requiring a complete target timing selects the advertised 120 Hz mode. */
  TEST(SuperScreenLayout, IsolateDriverTimingBeforeApplyingAdvertisedMode) {
    desktop_t desktop;
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error, capture;
    ASSERT_TRUE(layout.save("", host, error));
    ASSERT_TRUE(layout.activate({1, 0}, 12, {1280, 720, 60}, capture, error));
    DISPLAYCONFIG_MODE_INFO timing {};
    timing.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
    timing.id = 12;
    timing.adapterId.LowPart = 1;
    desktop.modes.push_back(timing);
    desktop.paths[0].targetInfo.modeInfoIdx = 1;
    desktop.require_timing = true;
    desktop.wrong_adapter = true;
    desktop.transient_failures = 2;
    desktop.stale_reads = 3;
    ASSERT_TRUE(layout.activate({1, 0}, 12, {2772, 1272, 120}, capture, error)) << error;
    EXPECT_FALSE(desktop.wrong_adapter);
    EXPECT_EQ(desktop.waits, 8U);
    EXPECT_EQ(desktop.gdi_changes, 1U);
    ASSERT_TRUE(layout.activate({1, 0}, 12, {2772, 1272, 120}, capture, error)) << error;
    EXPECT_EQ(desktop.gdi_changes, 1U);
    EXPECT_FALSE(layout.activate({1, 0}, 12, {2772, 1272, 90}, capture, error));
    desktop.transient_failures = 11;
    EXPECT_FALSE(layout.activate({1, 0}, 12, {2772, 1272, 60}, capture, error));
    EXPECT_NE(error.find("timing"), std::string::npos);
    desktop.stale_reads = 12;
    EXPECT_FALSE(layout.activate({1, 0}, 12, {2772, 1272, 60}, capture, error));
    EXPECT_NE(error.find("active paths"), std::string::npos);
    desktop.fail_test_mode = true;
    EXPECT_FALSE(layout.activate({1, 0}, 12, {2772, 1272, 60}, capture, error));
    EXPECT_EQ(desktop.gdi_changes, 1U);
    ASSERT_TRUE(layout.restore(error));
    EXPECT_EQ(desktop.paths.size(), 2U);
  }

  /** @brief Monitor restart may expose an owned target before its stable interface name can be read. */
  TEST(SuperScreenLayout, RetryMissingIdentityWithoutAcceptingAnOriginalMonitor) {
    desktop_t desktop;
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error, capture;
    ASSERT_TRUE(layout.save("", host, error));
    desktop.missing_names = 2;
    ASSERT_TRUE(layout.activate({1, 0}, 12, {1920, 1080, 120}, capture, error)) << error;
    EXPECT_EQ(desktop.waits, 2U);
    EXPECT_EQ(capture, "Display3");
    auto applied = desktop.calls;
    EXPECT_FALSE(layout.activate({1, 0}, 10, {1920, 1080, 60}, capture, error));
    EXPECT_EQ(desktop.waits, 2U);
    desktop.name_error = ERROR_ACCESS_DENIED;
    EXPECT_FALSE(layout.activate({1, 0}, 12, {1920, 1080, 60}, capture, error));
    EXPECT_EQ(desktop.waits, 2U);
    desktop.name_error = ERROR_SUCCESS;
    desktop.missing_names = 100;
    EXPECT_FALSE(layout.activate({1, 0}, 12, {1920, 1080, 60}, capture, error));
    EXPECT_EQ(desktop.waits, 51U);
    EXPECT_EQ(desktop.calls, applied);
    ASSERT_TRUE(layout.restore(error));
  }

  /** @brief Cancellation during target enumeration leaves the original desktop in place. */
  TEST(SuperScreenLayout, StopCancelsVirtualTargetEnumerationBeforeApplying) {
    desktop_t desktop;
    ss::layout_t layout(desktop.api());
    ss::mode_t host;
    std::string error, capture;
    ASSERT_TRUE(layout.save("", host, error));
    desktop.missing_names = 100;
    std::stop_source cancellation;
    desktop.cancel_on_wait = &cancellation;
    EXPECT_FALSE(layout.activate({1, 0}, 12, {1920, 1080, 120}, capture, error, cancellation.get_token()));
    EXPECT_TRUE(cancellation.stop_requested());
    EXPECT_TRUE(capture.empty());
    EXPECT_EQ(desktop.waits, 1U);
    EXPECT_EQ(desktop.calls, 0U);
    ASSERT_TRUE(layout.restore(error)) << error;
    EXPECT_EQ(desktop.calls, 0U);
  }
}  // namespace
#endif
