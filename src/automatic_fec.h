/**
 * @file src/automatic_fec.h
 * @brief Receiver-driven protection for one video stream.
 */
#pragma once

// standard includes
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>

namespace stream {
  /** @brief Control callbacks publish evidence. Only the sender updates the rolling window. */
  class automatic_fec_t {
  public:
    using clock = std::chrono::steady_clock;  ///< Sender clock.

    /**
     * @brief Record missing data before reconstruction, once per reported block.
     *
     * @param missing Data shards absent before FEC recovery.
     * @param insufficient Whether the block could not be reconstructed.
     */
    void block(unsigned missing, bool insufficient) {
      gaps.fetch_add(missing, std::memory_order_relaxed);
      if (insufficient) {
        failed.fetch_add(1, std::memory_order_relaxed);
      }
    }

    /**
     * @brief Count first requests only, including those denied by the repair budget.
     *
     * @param count Newly requested data shards.
     */
    void request(unsigned count) {
      requests.fetch_add(count, std::memory_order_relaxed);
    }

    /**
     * @brief Accept fresh reports with real frame samples. Frame loss is a separate distress signal.
     *
     * @param hundredths Lost frames in hundredths of a percent.
     * @param frames Number of frames sampled.
     * @param age_ms Age of the last frame in milliseconds.
     */
    void phone(unsigned hundredths, unsigned frames, unsigned age_ms) {
      if (hundredths <= 10000 && frames && frames != UINT32_MAX && age_ms <= 1500) {
        feedback.store(hundredths, std::memory_order_relaxed);
      }
    }

    /**
     * @brief Map estimated missing data fraction to ordinary parity points.
     *
     * @param loss Estimated fraction of missing data shards.
     * @return Requested parity percentage for an ordinary frame.
     */
    static int target(double loss) {
      if (loss <= 0) {
        return 0;
      }
      constexpr std::array boundaries {0.001, 0.005, 0.01, 0.03, 0.05, 0.1};
      constexpr std::array points {3, 5, 10, 15, 25, 40, 60};
      return points[std::lower_bound(boundaries.begin(), boundaries.end(), loss) - boundaries.begin()];
    }

    /**
     * @brief Update every 100 ms using approximately one second of data. Rise quickly, decay only on fresh feedback.
     * @param now Sender timestamp.
     * @param packets Original data shards in the current frame.
     * @param busy Congestion estimate from excess RTT and queue pressure.
     * @param priority Whether this frame repairs the prediction chain.
     * @return Requested parity percentage before packet layout constraints.
     */
    int update(clock::time_point now, size_t packets, double busy, bool priority) {
      using namespace std::chrono_literals;
      if (!start || now - *start > 1s) {
        start = quiet = decrease = now;
        recent = {};
        sent = 0;
        rate = 10;
        last_feedback.reset();
      }
      if (now - *start >= 100ms) {
        const auto sample = feedback.exchange(UINT32_MAX, std::memory_order_relaxed);
        if (sample != UINT32_MAX) {
          last_feedback = now;
        }
        const bool fresh = last_feedback && now - *last_feedback <= 3s;
        auto &bucket = recent[next++ % recent.size()];
        bucket = {now, sent, gaps.exchange(0), requests.exchange(0), failed.exchange(0)};
        sent = 0;
        start = now;
        std::uint64_t data = 0, missing = 0, requested = 0;
        for (const auto &entry : recent) {
          if (now - entry.time < 1s) {
            data += entry.data;
            missing += entry.missing;
            requested += entry.requested;
          }
        }
        // Block reports and repair bitmaps overlap. Adding them would double-count losses.
        int desired = target(double(std::max(missing, requested)) / std::max<std::uint64_t>(data, 100));
        // A burst can disappear into a second of healthy traffic. Do not amplify isolated late packets.
        const auto burst = std::max(bucket.missing, bucket.requested);
        if (burst >= 4) {
          desired = std::max(desired, target(double(burst) / std::max<size_t>(bucket.data, 100)));
        }
        if (bucket.failed || (sample != UINT32_MAX && sample)) {
          desired = std::max(desired, bucket.failed >= 3 || (sample != UINT32_MAX && sample >= 300) ? 40 : 15);
        }
        if (!fresh || bucket.missing || bucket.requested || desired) {
          quiet = now;
        }
        if (!fresh) {
          desired = std::max(10, desired);
        }
        // Don't amplify a congested path. Keep a small recovery floor even under pressure.
        const int cap = 60 - int(std::round(50 * std::clamp(busy, 0.0, 1.0)));
        desired = std::min(desired, cap);
        if (desired >= rate) {
          rate = desired;
          decrease = now;
        } else if (now - decrease >= 5s) {
          rate = std::max(desired, rate - (rate > 10 ? 10 : 3));
          decrease = now;
        }
        rate = std::min(rate, cap);
        if (!rate && now - quiet < 30s) {
          rate = 1;
        }
      }
      sent += packets;
      return priority ? std::max(10, rate) : rate;
    }

  private:
    /** @brief One short observation interval, timestamped to age out idle gaps. */
    struct interval_t {
      clock::time_point time {};  ///< End of interval.
      size_t data = 0;  ///< Original data packets.
      unsigned missing = 0;  ///< Missing data in client block reports.
      unsigned requested = 0;  ///< Distinct repair requests.
      unsigned failed = 0;  ///< Blocks with insufficient received shards.
    };

    std::array<interval_t, 10> recent {};  ///< Rolling evidence.
    std::atomic<unsigned> gaps {0}, requests {0}, failed {0}, feedback {UINT32_MAX};  ///< Control thread mailbox.
    std::optional<clock::time_point> start, last_feedback;  ///< Sampling and feedback freshness.
    clock::time_point quiet {}, decrease {};  ///< Last loss and decay boundary.
    size_t sent = 0, next = 0;  ///< Sender packet count and ring index.
    int rate = 10;  ///< Ordinary parity percentage.
  };
}  // namespace stream
