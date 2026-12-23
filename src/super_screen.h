/**
 * @file src/super_screen.h
 * @brief Session-scoped virtual display settings and platform operations.
 */
#pragma once

#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>

namespace super_screen {
  /** @brief Selects the source of the virtual display dimensions. */
  enum class mode_t {
    host,  ///< Match the host display.
    client,  ///< Match dimensions reported by the client.
    custom  ///< Use the user's requested dimensions.
  };

  /** @brief Validated settings for one virtual display. */
  struct request_t {
    mode_t mode;  ///< Dimension selection policy.
    int width;  ///< Width in pixels, ignored in host mode.
    int height;  ///< Height in pixels, ignored in host mode.
    int hz;  ///< Refresh rate in Hertz.
    bool hdr {};  ///< HDR preference inherited from launch or resume, including live mode changes.
  };

  /** @brief Physical desktop recovery status after Super Screen teardown. */
  enum class restore_result_t {
    complete,  ///< Original layout is restored and the temporary adapter is off.
    physical_only,  ///< Physical capture is available while the original layout or cleanup remains pending.
    replacement_desktop,  ///< A verified physical desktop is available and the adapter is off while the full layout is pending.
    originals_missing,  ///< The locked original layout is valid, but none of its monitors is available.
    failed  ///< Physical capture has not been verified safe.
  };

  namespace backend {
    /**
     * @brief Recover the physical desktop after an interrupted host process and initialize the snapshot path.
     *
     * @param path Dedicated desktop recovery file.
     */
    void recover(const std::filesystem::path &path);
    /** @brief Stop background layout recovery and wait for its worker before display teardown. */
    void stop_retry();
    /** @brief Return the verified virtual desktop pixel dimensions, or zeroes when inactive. */
    std::pair<int, int> viewer_size();
    /**
     * @brief Get the exclusive GDI name or an empty string for an ordinary desktop.
     * @param refresh Revalidate the target at capture creation, including after a DXGI invalidation.
     * @return No value if the previous exclusive target is no longer safe for capture.
     */
    std::optional<std::string> capture_name(bool refresh = false);
    /**
     * @brief Downgrade the current virtual source once after an incompatible capture or encoder probe.
     * @param capture Failed live source, or empty for a probe before any capture is running.
     * @return True if this generation can be retried in SDR.
     */
    bool fallback_to_sdr(const std::string &capture = {});
    /**
     * @brief Return the verified HDR permission for this virtual capture, or no value for an ordinary desktop.
     *
     * @param name Capture source being opened.
     * @return Verified HDR permission, or no value when Super Screen is inactive.
     */
    std::optional<bool> capture_hdr(const std::string &name);
    /**
     * @brief Return whether the platform has a usable super screen driver.
     *
     * @return True when the platform can provide a dedicated virtual display.
     */
    bool available();
    /**
     * @brief Apply a display mode and attempt to preserve a previous virtual mode on failure.
     * @param request Requested virtual desktop settings.
     * @param stop Cancellation from the owning session.
     * @return True if the mode was verified and published.
     * @details The session must restore the desktop after a canceled transition or failed initial activation.
     */
    bool apply(const request_t &request, std::stop_token stop = {});
    /**
     * @brief Restore physical capture and return the stage reached.
     *
     * @return Current recovery stage after the restoration attempt.
     */
    restore_result_t restore_state();
    /**
     * @brief Retry a pending background recovery under the session registry's transition lock.
     *
     * @return Recovery stage reached by this attempt.
     */
    restore_result_t retry_restore();
    /**
     * @brief Restore the original display topology and report whether restoration completed.
     *
     * @return True if restoration is complete.
     */
    bool restore();
  }  // namespace backend
}  // namespace super_screen
