/**
 * @file src/super_screen.cpp
 * @brief Coordinate the virtual adapter, the Windows desktop snapshot and capture reselection.
 */
#include "super_screen.h"

#ifdef _WIN32
  #include "config.h"
  #include "display_device.h"
  #include "globals.h"
  #include "logging.h"
  #include "platform/windows/mtt_display.h"
  #include "platform/windows/super_screen.h"
  #include "super_screen_retry.h"
  #include "super_screen_session.h"

  #include <mutex>
  #include <optional>
  #include <system_error>
#endif

namespace super_screen::backend {
#ifdef _WIN32
  namespace {
    namespace win = platf::super_screen;

    struct desktop_t;  ///< Shared Windows desktop and recovery state.

    /** @brief Ask the session registry to grant a background desktop recovery attempt. */
    void retry_recovery(desktop_t &state);

    /** @brief State shared between HTTPS session setup, teardown and the video capture worker. */
    struct desktop_t {
      std::mutex mutex;  ///< Serializes adapter and layout operations.
      win::mtt_display_t driver;  ///< Dedicated Sunshine virtual adapter.
  #ifdef SUNSHINE_JOINT_TEST_PRESERVE_DISPLAYS
      win::layout_t layout {{}, true};  ///< Use only an exact extended desktop in the dedicated joint-test build.
  #else
      win::layout_t layout;  ///< Original physical desktop before driver arrival.
  #endif
      win::mode_t host {};  ///< Original capture device dimensions for host mode.
      std::optional<win::mode_t> current;  ///< Previously verified mode for rolling back a failed live edit.
      std::string capture;  ///< GDI device name resolved from the specific virtual adapter and target.
      bool hdr {};  ///< Permit PQ only after Windows and DXGI agree on the active output.
      bool requested_hdr {};  ///< Client intent to restore when a live mode change fails.
      bool saved {};  ///< An original snapshot remains available for recovery.
      bool restoring {};  ///< Retry an unfinished restoration even when no new client connects.
      bool driver_released {};  ///< The temporary adapter has been disabled since the last activation.
      bool partial_layout {};  ///< Capture has been switched to a verified subset of the original desktop.
      std::string last_recovery_error;  ///< Avoid repeating the same diagnostic on every recovery attempt.
      retry_worker_t retry_worker {std::chrono::seconds(5), [this] {
                                     retry_recovery(*this);
                                   }};  ///< Dedicated worker, joined before the desktop state is destroyed.
    };

    /** @brief Lazily allocate the single desktop controller shared by active sessions. */
    desktop_t &desktop() {
      static desktop_t state;
      return state;
    }

    /** @brief Recreate capture on its configured output after a live topology change. */
    void reselect_output() {
      if (mail::man) {
        mail::man->event<int>(mail::switch_display)->raise(-1);
      }
    }

    /** @brief Verify the desktop before publishing its source and HDR state together, under the desktop lock. */
    bool set_mode(desktop_t &state, const win::mode_t &mode, bool hdr, std::stop_token stop) {
      LUID adapter {};
      UINT32 target {};
      std::string diagnostic, capture;
      state.driver_released = false;
      if (!state.driver.prepare(mode.width, mode.height, static_cast<unsigned>(mode.refresh_rate), adapter, target, diagnostic, stop) || !state.layout.activate(adapter, target, mode, capture, diagnostic, stop)) {
        if (!stop.stop_requested()) {
          BOOST_LOG(error) << "Super screen: " << diagnostic;
        }
        return false;
      }
      const auto verified = state.layout.configure_hdr(hdr, capture, stop);
      if (!verified || stop.stop_requested()) {
        return false;
      }
      state.capture = std::move(capture);
      state.current = mode;
      state.requested_hdr = hdr;
      state.hdr = *verified;
      reselect_output();
      return true;
    }

    /** @brief Schedule one restoration attempt when the session registry can grant desktop ownership. */
    void queue_retry(desktop_t &state) {
      if (state.restoring) {
        try {
          state.retry_worker.schedule();
        } catch (const std::system_error &e) {
          BOOST_LOG(error) << "Could not schedule Super Screen display restoration: " << e.what();
        }
      }
    }

    void retry_recovery(desktop_t &state) {
      {
        std::lock_guard lock(state.mutex);
        if (!state.restoring) {
          return;
        }
      }
      // Release the desktop lock before asking the registry for device ownership.
      if (!sessions().try_background_restore(retry_restore)) {
        std::lock_guard lock(state.mutex);
        queue_retry(state);
      }
    }

    /** @brief Restore available outputs and unplug the owned adapter, retaining the snapshot until full recovery. */
    restore_result_t restore_locked(desktop_t &state) {
      if (!state.saved) {
        if (!state.layout.has_saved_layout()) {
          return restore_result_t::complete;
        }
        state.saved = true;
      }
      display_device::pause_configuration(true);

      std::string diagnostic;
      auto layout = state.layout.restore_physical(diagnostic, state.driver_released);
      auto result = restore_result_t::failed;
      if (layout != win::layout_result_t::failed) {
        const bool capture_changed = !state.capture.empty();
        state.capture.clear();
        state.hdr = state.requested_hdr = false;
        state.current.reset();
        std::string cleanup_error;
        if (!state.driver_released) {
          state.driver_released = state.driver.release(cleanup_error);
          if (state.driver_released) {
            // Adapter removal is asynchronous. Never submit another layout during this check.
            layout = state.layout.restore_physical(diagnostic, true, true);
          }
        }
        const bool complete = state.driver_released && layout == win::layout_result_t::complete && state.layout.finish_recovery(cleanup_error);
        if (!cleanup_error.empty()) {
          diagnostic = std::move(cleanup_error);
        }
        if (complete) {
          // A deferred ordinary revert can run immediately. Keep it paused
          // until the Super Screen snapshot no longer owns the physical layout.
          display_device::pause_configuration(false);
        }
        const bool partial = layout == win::layout_result_t::physical_only || layout == win::layout_result_t::replacement_desktop;
        const bool layout_changed = state.partial_layout != partial;
        state.partial_layout = partial;
        if (capture_changed || layout_changed) {
          reselect_output();
        }
        if (layout == win::layout_result_t::failed) {
          result = restore_result_t::failed;
        } else if (layout == win::layout_result_t::originals_missing) {
          result = state.driver_released ? restore_result_t::originals_missing : restore_result_t::failed;
        } else if (partial && state.driver_released) {
          result = restore_result_t::replacement_desktop;
        } else {
          result = complete ? restore_result_t::complete : restore_result_t::physical_only;
        }
      }

      state.restoring = result != restore_result_t::complete;
      state.saved = state.restoring;
      if (state.restoring) {
        if (diagnostic != state.last_recovery_error) {
          BOOST_LOG(warning) << "Super screen restoration: " << diagnostic;
          state.last_recovery_error = std::move(diagnostic);
        }
        queue_retry(state);
      } else {
        state.last_recovery_error.clear();
      }
      return result;
    }
  }  // namespace

  bool available() {
    return win::mtt_display_t::available();
  }

  void recover(const std::filesystem::path &path) {
    auto &state = desktop();
    std::lock_guard lock(state.mutex);
    state.layout.set_recovery_path(path);
    restore_locked(state);
  }

  void stop_retry() {
    desktop().retry_worker.stop();
  }

  std::pair<int, int> viewer_size() {
    auto &state = desktop();
    std::lock_guard lock(state.mutex);
    if (!state.current || state.restoring || state.capture.empty()) {
      return {};
    }
    return {state.current->width, state.current->height};
  }

  std::optional<std::string> capture_name(bool refresh) {
    auto &state = desktop();
    // Capture initialization must not observe a half-applied desktop during a live switch.
    std::lock_guard lock(state.mutex);
    if (refresh && state.current && !state.restoring) {
      // Recheck only at capture creation, never on the per-frame path. A failed HDR attempt
      // remains SDR until the next mode change or new connection.
      const auto verified = state.layout.configure_hdr(state.hdr, state.capture);
      if (!verified) {
        return std::nullopt;
      }
      state.hdr = *verified;
    }
    return state.capture;
  }

  bool fallback_to_sdr(const std::string &capture) {
    auto &state = desktop();
    std::lock_guard lock(state.mutex);
    if (!state.hdr || !state.current || state.restoring || (!capture.empty() && capture != state.capture)) {
      return false;
    }
    state.hdr = false;
    if (!capture.empty()) {
      // Release the failing duplicator before the next capture initialization applies SDR.
      return true;
    }
    BOOST_LOG(warning) << "Super Screen HDR: encoder probe failed on the HDR desktop, retrying once in SDR";
    return state.layout.configure_hdr(false, state.capture).has_value();
  }

  std::optional<bool> capture_hdr(const std::string &name) {
    auto &state = desktop();
    std::lock_guard lock(state.mutex);
    if (state.capture.empty()) {
      return std::nullopt;
    }
    return state.hdr && state.capture == name;
  }

  bool apply(const request_t &request, std::stop_token stop) {
    auto &state = desktop();
    std::lock_guard lock(state.mutex);
    if (stop.stop_requested()) {
      return false;
    }
    if (state.restoring) {
      // An exclusive reconnect inherits the locked snapshot. Recheck the device even
      // for the same requested mode: Windows may have changed it during recovery.
      std::string diagnostic;
      if (!state.layout.saved_host(state.host, diagnostic)) {
        BOOST_LOG(error) << "Super screen reconnect: " << diagnostic;
        return false;
      }
      state.current.reset();
    }
    // Only an explicit enable reaches this capture point. Live edits retain the original snapshot.
    if (!state.saved) {
      display_device::pause_configuration(true);
      std::string diagnostic;
      if (!state.layout.save(display_device::map_output_name(config::video.output_name), state.host, diagnostic, stop)) {
        BOOST_LOG(error) << "Super screen snapshot: " << diagnostic;
        display_device::pause_configuration(false);
        return false;
      }
      state.saved = true;
    }
    const win::mode_t mode {
      request.mode == mode_t::host ? state.host.width : static_cast<unsigned>(request.width),
      request.mode == mode_t::host ? state.host.height : static_cast<unsigned>(request.height),
      static_cast<double>(request.hz)
    };
    auto previous = state.current;
    if (previous && request.hdr == state.requested_hdr && previous->width == mode.width && previous->height == mode.height && previous->refresh_rate == mode.refresh_rate) {
      return !stop.stop_requested();
    }
    if (set_mode(state, mode, request.hdr, stop)) {
      state.restoring = false;
      state.partial_layout = false;
      return true;
    }
    if (previous && !stop.stop_requested() && !set_mode(state, *previous, state.requested_hdr, stop) && !stop.stop_requested()) {
      restore_locked(state);
    }
    return false;
  }

  restore_result_t restore_state() {
    auto &state = desktop();
    std::lock_guard lock(state.mutex);
    state.retry_worker.reset_attempts();
    return restore_locked(state);
  }

  restore_result_t retry_restore() {
    auto &state = desktop();
    std::lock_guard lock(state.mutex);
    return state.restoring ? restore_locked(state) : restore_result_t::complete;
  }
#else
  void recover(const std::filesystem::path &) {}

  void stop_retry() {}

  std::pair<int, int> viewer_size() {
    return {};
  }

  bool available() {
    return false;
  }

  std::optional<std::string> capture_name(bool) {
    return std::string {};
  }

  bool fallback_to_sdr(const std::string &) {
    return false;
  }

  std::optional<bool> capture_hdr(const std::string &) {
    return std::nullopt;
  }

  bool apply(const request_t &, std::stop_token) {
    return false;
  }

  restore_result_t restore_state() {
    return restore_result_t::complete;
  }

  restore_result_t retry_restore() {
    return restore_result_t::complete;
  }
#endif

  bool restore() {
    return restore_state() == restore_result_t::complete;
  }
}  // namespace super_screen::backend
