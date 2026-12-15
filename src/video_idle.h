/**
 * @file src/video_idle.h
 * @brief Decide when an unchanged encoder input still needs transmission.
 */
#pragma once

// standard includes
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>

namespace video {
  /** @brief Equality refers to the full picture, including the composited cursor. */
  enum class change_e {
    unknown,  ///< Comparison unavailable. Preserve the original frame cadence.
    full,  ///< A large change requires additional frames for rate control to refine the image.
    local,  ///< A small change still needs immediate transmission.
    unchanged  ///< No input pixels changed.
  };

  /** @brief One independent overlay relative to the last video frame. A zero size requires normal video. */
  struct local_update_t {
    /** @brief Select the reference for this capture before locking the desktop texture. */
    enum class mode_e {
      off,  ///< No negotiated surface or a mandatory video refresh.
      start,  ///< Compare with the last video image and preserve it if the change fits.
      extend  ///< Keep comparing with the same video image until normal encoding resumes.
    };

    /** @brief Pixel representation selected by a matching renderer heartbeat and video surface. */
    enum class color_e {
      legacy,  ///< Versions 1–3 use SDR RGBA8.
      sdr,  ///< Version 4 carrying the unchanged SDR commands.
      hdr  ///< Version 4 carrying BT.2020 PQ R10G10B10A2 pixels.
    };

    static constexpr unsigned hdr_flag = 4;  ///< Version 4 flag on every HDR fragment, including clears.
    static constexpr unsigned header = 20;  ///< Bytes before the zlib stream.
    static constexpr unsigned max_tiles = 96;  ///< Legacy v1 tile limit, independent of adaptive updates.
    static constexpr unsigned tile_words = 257;  ///< One coordinate pair and 256 RGBA pixels.
    static constexpr unsigned capacity = 1100;  ///< Maximum control payload, including the header.
    static constexpr unsigned adaptive_header = 32;  ///< Bytes preceding each v2 fragment.
    static constexpr unsigned fragment = 800;  ///< Payload per fragment before session MTU clamping.
    static constexpr unsigned fragments = 16;  ///< Width of a single selective repair mask.
    static constexpr unsigned packed_capacity = fragment * fragments;  ///< Logical v2 body limit.
    static constexpr unsigned max_pixels = 16384;  ///< Maximum bitmap pixels, excluding solid fills.
    static constexpr unsigned max_rects = 256;  ///< Commands per completed overlay.
    static constexpr unsigned history = 8;  ///< Maximum serial distance to a confirmed bitmap.
    std::array<unsigned char, adaptive_header + packed_capacity> data {};  ///< Logical snapshot in network order.
    unsigned size = 0;  ///< A header alone removes the overlay, restoring the video image.
    mode_e mode = mode_e::off;  ///< Encoder-thread request for the next comparison.
    color_e color = color_e::legacy;  ///< Keep SDR references and HDR references separate.
    bool adaptive = false;  ///< Receiver has explicitly negotiated adaptive updates.
    bool patterns = false;  ///< Renderer can repeat an exact source bitmap over a larger region.
    bool interleaved = false;  ///< One small drawing during motion, followed immediately by video.
    unsigned pattern_count = 0;  ///< Repeated regions in this snapshot, excluding solid fills.
    bool refining = false;  ///< A new video base still needs detail passes before partial coverage.
    std::uint32_t serial = 0;  ///< Serial assigned to the next drawing.
    std::uint32_t reference = 0;  ///< Most recent usable drawing acknowledgment.
    unsigned budget = packed_capacity;  ///< Estimated beneficial packed bytes for this capture.
    unsigned changed_tiles = 0;  ///< Full-grid change count relative to the current video picture.
    unsigned changed_pixels = 0;  ///< Changed drawing samples relative to the selected base.
    unsigned bitmap_pixels = 0;  ///< Literal texels required after GPU pattern reuse, before the atlas capacity check.
    std::uint32_t background = 0;  ///< Confirmed, flat drawing underneath a foreground-only update.
  };

  /** @brief Per-encoder idle policy. No decision delays a changed image or consumes a frame number. */
  class idle_control_t {
  public:
    using clock = std::chrono::steady_clock;  ///< Monotonic clock shared with video capture.

    /**
     * @brief Only a settled video reference may be frozen under a lossless overlay.
     *
     * @return True if no refinement pass is pending.
     */
    bool settled() const {
      return refine == 0;
    }

    /** @brief Retain extra detail passes once before freezing a video base for a negotiated overlay. */
    void prepare_overlay() {
      if (!primed) {
        // Text on a large desktop can still sharpen after the ordinary saver would stop.
        refine += 24;
        primed = true;
      }
    }

    /**
     * @brief Admit all changes and recovery requests, then reduce repeats as the image settles.
     * @param now Time of this input or timeout.
     * @param change Difference from the preceding input.
     * @param recovery Whether a refresh or reference repair is pending.
     * @param confirmed Whether the receiver submitted the last encoded frame to its decoder.
     * @return True if the current input should be encoded.
     */
    bool transmit(clock::time_point now, change_e change, bool recovery, bool confirmed) {
      using namespace std::chrono_literals;
      if (recovery || change == change_e::unknown || change == change_e::full) {
        // Interleaved copies improve scrolling text as well as the final still image.
        // Keep the encoder's normal cadence until the initial quality ramp has settled.
        refine = 60;
      }
      if (change != change_e::unchanged || recovery) {
        interval = 32ms;
      } else if (!refine) {
        // Only stop completely after a recent acknowledgment. Lost final frames and legacy
        // receivers continue to get a refresh, even if capture is completely silent.
        if (now - last < interval || (interval == 250ms && confirmed)) {
          return false;
        }
        interval = std::min(interval * 2, 250ms);
      }
      if (refine) {
        --refine;
      }
      last = now;
      return true;
    }

  private:
    unsigned refine = 60;  ///< Normal-cadence frames after startup, recovery or broad changes.
    bool primed = false;  ///< Only perform the additional reference preparation once per encoder.
    clock::time_point last {};  ///< Last admitted frame.
    std::chrono::milliseconds interval {32};  ///< Delay between optional refinements of a still image.
  };
}  // namespace video
