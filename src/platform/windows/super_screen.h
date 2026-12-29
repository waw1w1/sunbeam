/**
 * @file src/platform/windows/super_screen.h
 * @brief Temporary, reversible Windows display layout for a virtual streaming monitor.
 */
#pragma once

#include "mtt_display.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <windows.h>

namespace platf::super_screen {
  /** @brief Desktop layouts that can be verified against the recovery snapshot. */
  enum class layout_result_t {
    complete,  ///< Verified original layout or confirmed obsolete virtual-only journal ready for archival.
    physical_only,  ///< A usable desktop is active on known physical monitors.
    replacement_desktop,  ///< A different physical monitor provides a verified desktop while the original layout is absent.
    release_then_verify,  ///< Release the dedicated test adapter before verifying the preserved desktop.
    originals_missing,  ///< The locked original layout is valid, but none of its monitors is available.
    failed  ///< Windows has not exposed a verified physical desktop.
  };

  /** @brief Desktop resolution and refresh rate in Hz. */
  struct mode_t {
    unsigned width {};  ///< Desktop width in pixels.
    unsigned height {};  ///< Desktop height in pixels.
    double refresh_rate {};  ///< Refresh rate in Hz, including fractional rates.
  };

  /**
   * @brief Set HDR on just one CCD target through libdisplaydevice.
   *
   * @param path Verified virtual display path.
   * @param enable Whether to enable HDR on this target.
   * @return True if Windows accepted the request.
   */
  bool set_target_hdr(const DISPLAYCONFIG_PATH_INFO &path, bool enable);

  /**
   * @brief Read a fresh DXGI output descriptor, returning no value if the source is unavailable.
   *
   * @param name GDI name of the capture source.
   * @return Whether DXGI reports BT.2020 with PQ, or no value if unavailable.
   */
  std::optional<bool> output_is_pq(const std::string &name);

  /** @brief Monitor provenance independent of the connector advertised by the driver. */
  enum class monitor_kind_t {
    physical,  ///< Hardware-backed display.
    virtual_display,  ///< Explicitly identified software output.
    unknown  ///< Insufficient evidence to replace a journal.
  };

  /** @brief Resolve the PnP parent even for a disconnected monitor interface. */
  monitor_kind_t monitor_kind(const std::wstring &name);

  /** @brief Windows CCD operations, replaceable for tests on simulated topologies. */
  struct display_api_t {
    decltype(&GetDisplayConfigBufferSizes) sizes = GetDisplayConfigBufferSizes;  ///< Size the query buffers.
    decltype(&QueryDisplayConfig) query = QueryDisplayConfig;  ///< Enumerate paths and modes.
    decltype(&DisplayConfigGetDeviceInfo) info = DisplayConfigGetDeviceInfo;  ///< Identify monitors and sources.
    decltype(&SetDisplayConfig) apply = SetDisplayConfig;  ///< Apply a supplied display layout.
    decltype(&EnumDisplaySettingsW) enum_mode = EnumDisplaySettingsW;  ///< Enumerate timings exposed by a GDI source.
    decltype(&ChangeDisplaySettingsExW) change_mode = ChangeDisplaySettingsExW;  ///< Select an advertised timing on an isolated source.
    decltype(&Sleep) wait = Sleep;  ///< Yield between bounded target-enumeration retries.
    decltype(&set_target_hdr) set_hdr = set_target_hdr;  ///< Per-path HDR setter.
    decltype(&output_is_pq) pq = output_is_pq;  ///< Independently verify the capture output.
    decltype(&monitor_kind) identify = monitor_kind;  ///< Inspect the saved or live monitor's PnP ancestry.
    decltype(&mtt_display_t::current_target) locate = mtt_display_t::current_target;  ///< Authenticate a replacement CCD endpoint through SetupAPI.
  };

  /** @brief Own one snapshot across virtual monitor creation and subsequent mode changes. Serialize calls. */
  class layout_t {
  public:
    /**
     * @brief Create an empty desktop snapshot owner.
     * @param api Display configuration functions for the real or simulated Windows desktop.
     * @param preserve_originals Require a verified extension of all original outputs in the joint-test build.
     */
    explicit layout_t(display_api_t api = {}, bool preserve_originals = false);
    /** @brief Attempt to restore an outstanding active virtual display. Prefer explicit restore for error handling. */
    ~layout_t();
    /**
     * @brief Set the dedicated recovery file before starting a session or recovering on startup.
     *
     * @param path Dedicated desktop recovery file.
     */
    void set_recovery_path(std::filesystem::path path);
    /**
     * @brief Report an in-memory snapshot or a recovery file requiring inspection.
     *
     * @return True if recovery state exists in memory or on disk.
     */
    bool has_saved_layout() const;
    /**
     * @brief Read the locked mode on reconnect without creating a new snapshot.
     * @param host_mode Receives the original capture dimensions and refresh rate.
     * @param error Receives a diagnostic when this layout cannot be reused.
     * @return True for a reusable snapshot.
     */
    bool saved_host(mode_t &host_mode, std::string &error) const;
    /**
     * @brief Temporarily detach virtual outputs and capture only the verified physical desktop.
     * @param capture_gdi_name Current capture source name or empty for the primary display.
     * @param host_mode Receives the selected source mode, falling back to the primary display.
     * @param error Receives a diagnostic on failure.
     * @param stop Cancel the temporary switch before publishing the snapshot.
     * @return True when the original layout is available for restoration.
     */
    bool save(const std::string &capture_gdi_name, mode_t &host_mode, std::string &error, std::stop_token stop = {});
    /**
     * @brief Activate the virtual target and verify its mode, retaining original outputs in the test layout. On failure, the caller must restore or reapply its previous mode.
     * @param adapter Adapter LUID reported by the virtual monitor driver.
     * @param target Target identifier reported by the driver.
     * @param mode Requested desktop size and refresh rate.
     * @param capture_gdi_name Receives the verified Windows capture source name.
     * @param error Receives a diagnostic on failure. The original snapshot remains available.
     * @param stop Cancellation from the owning session.
     * @return True if Windows exposes exactly the requested target and mode.
     */
    bool activate(LUID adapter, UINT32 target, const mode_t &mode, std::string &capture_gdi_name, std::string &error, std::stop_token stop = {});
    /**
     * @brief Synchronize the verified virtual target with the client's HDR preference.
     * @param requested True to request HDR10, false to request SDR.
     * @param capture Receives the current GDI name after any display re-enumeration.
     * @param stop Cancellation from the owning display transition.
     * @return Whether PQ capture is verified, or no value if the target or its timing was lost or canceled.
     */
    std::optional<bool> configure_hdr(bool requested, std::string &capture, std::stop_token stop = {});
    /**
     * @brief Restore as much of the original desktop as Windows can verify.
     * @param error Receives a diagnostic when full restoration is pending.
     * @param adapter_released Confirm that the dedicated adapter has been disabled.
     * @param verify_only Never submit a layout during the post-release check.
     * @return Whether the full layout or a verified physical subset is active.
     */
    layout_result_t restore_physical(std::string &error, bool adapter_released = false, bool verify_only = false);
    /**
     * @brief Restore original paths and modes, retaining the snapshot when monitors are missing.
     * @param error Receives a diagnostic on failure.
     * @param keep_for_driver_release Keep the journal until the caller confirms driver teardown.
     * @return True if the original layout has been restored or no snapshot is pending.
     */
    bool restore(std::string &error, bool keep_for_driver_release = false);
    /**
     * @brief Remove a restored journal or archive a proven obsolete virtual journal after teardown.
     *
     * @param error Receives a diagnostic on failure.
     * @return True if no recovery file remains.
     */
    bool finish_recovery(std::string &error);

  private:
    /**
     * @brief Select a timing on the independently extended virtual source in a joint test.
     * @param target Driver adapter and target identified by the controller.
     * @param mode Requested desktop dimensions and refresh rate.
     * @param capture Receives the GDI source name after the complete layout is verified.
     * @param error Receives the first failure preventing verification.
     * @param stop Cancels pending driver enumeration before a mode change.
     * @return True when the virtual mode and every original display have been verified.
     */
    bool activate_extended(const DISPLAYCONFIG_PATH_INFO &target, const mode_t &mode, std::string &capture, std::string &error, std::stop_token stop);
    struct snapshot_t;
    const bool preserve_originals;  ///< Require every saved output during joint testing.
    display_api_t api;  ///< Display configuration entry points.
    std::filesystem::path recovery_path;  ///< Private recovery file in the Sunshine configuration directory.
    std::unique_ptr<snapshot_t> snapshot;  ///< Original desktop state before driver arrival.
  };
}  // namespace platf::super_screen
