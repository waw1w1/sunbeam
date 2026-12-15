/**
 * @file src/video_budget.h
 * @brief Per-session wire budget shared by video parity and retransmissions.
 */
#pragma once

// standard includes
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace stream {
  /** @brief Debit original traffic first. Only discretionary traffic can be refused. */
  class video_budget_t {
  public:
    using clock = std::chrono::steady_clock;  ///< Same clock as the video sender.

    /**
     * @brief Reserve one fifth of negotiated video capacity for transport overhead, parity and repair.
     *
     * @param kbps Negotiated video bitrate in kilobits per second.
     * @return Encoder target in kilobits per second.
     */
    static std::int64_t encoder_target(std::int64_t kbps) {
      return kbps > 0 ? kbps - kbps / 5 : kbps;
    }

    /**
     * @brief Cap the loss request using filtered video plus resend demand relative to the encoder target.
     *
     * @param requested Desired FEC percentage.
     * @param load Video and retransmission demand relative to the encoder target.
     * @param priority Whether this is an IDR or recovery picture.
     * @return FEC percentage limited by the estimated headroom.
     */
    static int limit(int requested, double load, bool priority) {
      // 80% encoder share times 1.07 leaves about 14% for padding, wire headers and short bursts.
      const int room = std::clamp(int((1.07 / std::max(0.1, load) - 1) * 100), 0, 60);
      return std::min(requested, priority ? std::max(10, room) : room);
    }

    /**
     * @brief Spread heavy frames across part of their wire time without delaying a queued successor.
     *
     * @param planned Pacing duration selected by the current policy.
     * @param load Video and retransmission demand relative to the encoder target.
     * @param fps Negotiated video frame rate.
     * @param bytes Frame size in bytes.
     * @param kbps Negotiated video bitrate in kilobits per second.
     * @return Pacing duration including any extra spread for a heavy frame.
     */
    static std::chrono::microseconds spread(std::chrono::microseconds planned, double load, double fps, size_t bytes, int kbps) {
      if (!planned.count() || load < 0.7 || kbps <= 0) {
        return planned;
      }
      const double us = std::min({12000.0, 720000.0 / std::max(1.0, fps), 8000.0 * bytes / kbps});
      return std::max(planned, std::chrono::microseconds(static_cast<int>(us)));
    }

    /**
     * @brief Admit whole parity groups using the packetizer's actual cost after rounding.
     * @param now Frame dequeue time.
     * @param kbps Video transport budget after audio and control allowances.
     * @param fps Negotiated frame cadence.
     * @param wire_bytes Bytes per padded datagram including transport headers.
     * @param data Number of original shards.
     * @param desired Loss-driven upper bound in percentage points.
     * @param cost Return the exact parity count or no value for an invalid layout.
     * @return Highest affordable valid percentage, or zero.
     */
    template<class Cost>
    int frame(clock::time_point now, int kbps, double fps, size_t wire_bytes, size_t data, int desired, Cost cost) {
      std::lock_guard lock(mutex);
      const double interval = 1.0 / std::max(1.0, fps);
      const double rate = std::max(0, kbps) * 125.0;
      const double capacity = rate * std::clamp(2.0 * interval, 0.015, 0.08);
      if (!speed) {
        balance = capacity;
        updated = now;
      }
      speed = rate;
      ceiling = capacity;
      refill(now);
      // Cap unused credit in refill(), but charge oversized frames in full even across idle gaps.
      balance -= double(data) * wire_bytes;
      // Keep a small reserve for a repair arriving before the next frame.
      const double available = balance - rate * interval * 0.04;
      for (int pct = desired; pct > 0 && available >= wire_bytes; --pct) {
        const auto count = cost(pct);
        if (count && *count * wire_bytes <= available) {
          balance -= *count * wire_bytes;
          return pct;
        }
      }
      return 0;
    }

    /**
     * @brief Reserve bytes at queue admission so concurrent requests cannot spend the same credit.
     *
     * @param now Current sender time.
     * @param bytes Requested transmission cost.
     * @return True when the cost was deducted from the available balance.
     */
    bool repair(clock::time_point now, size_t bytes) {
      std::lock_guard lock(mutex);
      refill(now);
      if (balance < bytes) {
        return false;
      }
      balance -= bytes;
      return true;
    }

    /**
     * @brief Return an unsent reservation without exceeding the current burst limit.
     *
     * @param bytes Previously reserved bytes that were not sent.
     */
    void refund(size_t bytes) {
      std::lock_guard lock(mutex);
      balance = std::min(ceiling, balance + bytes);
    }

  private:
    /** @brief Ignore reordered timestamps and discard idle credit above the short burst cap. */
    void refill(clock::time_point now) {
      if (now > updated) {
        balance = std::min(ceiling, balance + speed * std::chrono::duration<double>(now - updated).count());
        updated = now;
      }
    }

    std::mutex mutex;  ///< Protect credit shared by the sender and control threads.
    clock::time_point updated {};  ///< Last credit update.
    double speed = 0, ceiling = 0, balance = 0;  ///< Bytes per second, burst ceiling and remaining bytes.
  };
}  // namespace stream
