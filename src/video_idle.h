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

    static constexpr unsigned header = 20;  ///< Bytes before the zlib stream.
    static constexpr unsigned max_tiles = 96;  ///< Bound GPU output and client decompression.
    static constexpr unsigned tile_words = 257;  ///< One coordinate pair and 256 RGBA pixels.
    static constexpr unsigned capacity = 1100;  ///< Maximum control payload, including the header.
    std::array<unsigned char, capacity> data {};  ///< Complete update in network order once sequenced.
    unsigned size = 0;  ///< A header alone removes the overlay, restoring the video image.
    mode_e mode = mode_e::off;  ///< Encoder-thread request for the next comparison.
  };

  /** @brief Per-encoder idle policy. No decision delays a changed image or consumes a frame number. */
  class idle_control_t {
  public:
    using clock = std::chrono::steady_clock;  ///< Monotonic clock shared with video capture.

    /** @brief Only a settled video reference may be frozen under a lossless overlay. */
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
