/**
 * @file src/video_pacing.h
 * @brief Per-session scheduling of video packet batches.
 */
#pragma once

// standard includes
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>

namespace stream {
  /** @brief Distribute a frame over a bounded window without accumulating pacing debt. */
  class video_pacing_t {
  public:
    using clock = std::chrono::steady_clock;  ///< Sender's monotonic clock.

    /**
     * @brief Record deduplicated client loss evidence on the control thread.
     *
     * @param insufficient Whether the block could not be reconstructed.
     */
    void report(bool insufficient) {
      pressure.fetch_add(insufficient ? 2u : 1u, std::memory_order_relaxed);
    }

    /**
     * @brief Update the sender's window, fading one level per quiet second.
     *
     * @param now Current sender time.
     * @param fps Negotiated video frame rate.
     * @param encoded_bytes Compressed picture size in bytes.
     * @param kbps Negotiated video bitrate in kilobits per second.
     * @return Pacing duration selected for this frame.
     */
    std::chrono::microseconds window(clock::time_point now, double fps, std::size_t encoded_bytes, int kbps) {
      const auto signals = pressure.exchange(0, std::memory_order_relaxed);
      if (signals) {
        level = std::min(3u, level + std::min(3u, signals));
        decay = now + std::chrono::seconds(1);
      } else if (level && now >= decay) {
        --level;
        decay = now + std::chrono::seconds(1);
      }
      constexpr double fractions[] = {0.096, 0.24, 0.48, 0.72};
      return spread(fps, encoded_bytes, kbps, fractions[level]);
    }

    /**
     * @brief Scale a selected fraction by frame duration and compressed size.
     *
     * @param fps Negotiated video frame rate.
     * @param encoded_bytes Compressed picture size in bytes.
     * @param kbps Negotiated video bitrate in kilobits per second.
     * @param fraction Fraction of the available interval to use.
     * @return Bounded time over which to send the frame.
     */
    static std::chrono::microseconds spread(double fps, std::size_t encoded_bytes, int kbps, double fraction) {
      // Scale by the shorter of a frame interval and the time this frame consumes
      // at the negotiated video bitrate. Tiny updates should leave promptly.
      const auto interval = 1000000.0 / std::max(1.0, fps);
      const auto duration = kbps > 0 ? std::min(interval, encoded_bytes * 8000.0 / kbps) : interval;
      return std::chrono::microseconds(static_cast<int>(std::min(12000.0, duration * fraction) + 0.5));
    }

    /**
     * @brief Return the absolute offset of a batch within a nonempty frame.
     *
     * @param budget Pacing duration for the entire frame.
     * @param sent Number of datagrams already sent.
     * @param total Number of datagrams in the frame.
     * @return Time from frame start to the next batch.
     */
    static std::chrono::microseconds offset(std::chrono::microseconds budget, std::size_t sent, std::size_t total) {
      return budget * static_cast<long long>(sent) / static_cast<long long>(total);
    }

    /**
     * @brief Return the sender's current smoothing level from zero through three.
     *
     * @return Current smoothing level in the range 0 through 3.
     */
    unsigned strength() const {
      return level;
    }

  private:
    std::atomic<unsigned> pressure {0};  ///< Feedback passed from control to video.
    unsigned level = 0;  ///< Sender-only smoothing strength.
    clock::time_point decay {};  ///< Earliest next reduction in smoothing.
  };
}  // namespace stream
