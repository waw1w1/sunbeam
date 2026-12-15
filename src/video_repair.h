/**
 * @file src/video_repair.h
 * @brief Bounded, per-stream retransmission of already packetized video.
 */
#pragma once

// standard includes
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// lib includes
#include <boost/endian/conversion.hpp>

// local includes
#include "live_modules.h"
#include "video_budget.h"

namespace stream {
  /** @brief Hold recent wire datagrams only after the client opts in on encrypted control. */
  class video_repair_t {
  public:
    using clock = std::chrono::steady_clock;  ///< Cache and request clock.
    static constexpr std::uint16_t type = 0x5511;  ///< Client video repair bitmap.
    static constexpr auto lifetime = std::chrono::milliseconds(100);  ///< Maximum resend age.
    static constexpr size_t capacity = 4096;  ///< Maximum number of retained packet slots.

    /** @brief Cumulative per-session counts. A send does not imply successful recovery. */
    struct stats_t {
      std::uint64_t requested = 0;  ///< Packet bits requested, including repeats.
      std::uint64_t queued = 0;  ///< Requests admitted by the cache and budget.
      std::uint64_t sent = 0;  ///< Successful local sends.
      std::uint64_t failed = 0;  ///< Failed local sends.
      std::uint64_t expired = 0;  ///< Admitted packets that became too old.
      std::uint64_t missing = 0;  ///< Cache misses or overwritten sequences.
      std::uint64_t redundant = 0;  ///< Pending, repeated or superseded requests.
      std::uint64_t late = 0;  ///< Arrivals unlikely to beat the configured deadline.
      std::uint64_t limited = 0;  ///< Insufficient repair credit.
      std::uint64_t full = 0;  ///< Pending queue full.
      std::uint64_t escalated = 0;  ///< Rate-limited recovery keyframes requested.
      unsigned share = 0;  ///< Current refill percentage.
      unsigned burst = 0;  ///< Maximum accumulated datagram credits.
    };

    /**
     * @brief Update the session RTT without blocking the control worker.
     *
     * @param ms Control channel round-trip time in milliseconds.
     */
    void rtt(unsigned ms) {
      if (ms && ms <= 1000) {
        round_trip.store(ms, std::memory_order_relaxed);
      }
    }

    /**
     * @brief Derive credits from actual frame cadence, negotiated rate, datagram size and congestion.
     *
     * @param policy Current repair limits.
     * @param fps Negotiated video frame rate.
     * @param kbps Negotiated video bitrate in kilobits per second.
     * @param bytes Nominal bytes per datagram.
     * @param load Video and retransmission demand relative to the encoder target.
     * @param busy Estimated congestion from zero to one.
     * @param frame Current frame number.
     * @param encoded Time the frame was encoded.
     * @param idr Whether this is an IDR picture.
     */
    void configure(live::repair_policy_t policy, double fps, int kbps, size_t bytes, double load, double busy, std::uint32_t frame, clock::time_point encoded, bool idr) {
      std::lock_guard lock {mutex};
      current = frame;
      origin = encoded;
      if (settings.share != policy.share || settings.deadline != policy.deadline || settings.streak != policy.streak) {
        streak = 0;
        invalid.reset();
      }
      settings = policy;
      if (!settings.share) {
        counters.share = counters.burst = 0;
        return;
      }
      using namespace std::chrono_literals;
      const auto ms = round_trip.load(std::memory_order_relaxed);
      interval = std::chrono::milliseconds(static_cast<int>(std::clamp(1000.0 / std::max(1.0, fps), 1.0, 1000.0)));
      age = std::chrono::milliseconds(settings.deadline - std::min(ms / 2, settings.deadline - 1));
      retry = std::chrono::milliseconds(std::clamp(ms / 2, 4u, 16u));
      const double pressure = std::clamp(busy + std::max(0.0, load - 0.85) * 2, 0.0, 1.0);
      counters.share = static_cast<unsigned>(settings.share * (1 - 0.7 * pressure));
      const double packets = std::max(kbps, 1) * 125.0 / std::max<size_t>(bytes, 1);
      counters.burst = static_cast<unsigned>(std::clamp(packets * std::min<double>(age.count(), interval.count() + ms * 0.5) / 1000, 8.0, 192.0));
      credit = std::min(credit, counters.burst * 100);
      if (idr) {
        invalid = frame - 1;
        streak = 0;
        cooldown = encoded + std::max(500ms, interval * 8);
      }
    }

    /**
     * @brief Retire abandoned frames. Escalate repeated advancing invalidations once per cooldown.
     *
     * @param frame Latest frame abandoned by the receiver.
     * @param now Current sender time.
     * @return True if consecutive failures warrant a new IDR.
     */
    bool invalidate(std::uint32_t frame, clock::time_point now) {
      using namespace std::chrono_literals;
      std::lock_guard lock {mutex};
      if (!settings.share || newer(frame, current) || (invalid && !newer(frame, *invalid))) {
        return false;
      }
      const auto distance = invalid ? frame - *invalid : 0;
      invalid = frame;
      const auto horizon = std::max(interval * 3, retry * 4);
      streak = distance && distance <= 2 && now - last_loss <= horizon ? streak + 1 : 1;
      last_loss = now;
      if (streak < settings.streak || now < cooldown) {
        return false;
      }
      streak = 0;
      cooldown = now + std::max(500ms, interval * 8);
      ++counters.escalated;
      return true;
    }

    /**
     * @brief Check the fast path without taking a lock on legacy streams.
     *
     * @return True if the session accepts repair requests.
     */
    bool enabled() const {
      return active.load(std::memory_order_acquire);
    }

    /**
     * @brief Cache an original datagram exactly as sent, including its optional encryption prefix.
     *
     * @param seq Datagram sequence number.
     * @param prefix Optional encryption prefix.
     * @param data Transmitted payload without the prefix.
     * @param now Original send time.
     */
    void remember(std::uint16_t seq, std::string_view prefix, std::string_view data, clock::time_point now) {
      remember_batch(seq, 1, now, [&](size_t) {
        return std::pair {prefix, data};
      });
    }

    /**
     * @brief Publish a contiguous send batch under one lock, preserving per-datagram retry budgets and sequence wrap.
     *
     * @param first First datagram sequence number.
     * @param count Number of datagrams to cache.
     * @param now Original send time.
     * @param packet Returns prefix and payload views for a zero-based batch index.
     */
    template<class Packet>
    void remember_batch(std::uint16_t first, size_t count, clock::time_point now, Packet packet) {
      if (!enabled()) {
        return;
      }
      std::lock_guard lock {mutex};
      for (size_t i = 0; i < count; ++i) {
        const auto [prefix, data] = packet(i);
        if (data.empty() || data.size() > 2048 || prefix.size() > 2048 - data.size()) {
          continue;
        }
        const auto seq = static_cast<std::uint16_t>(first + i);
        auto &slot = slots[seq % capacity];
        slot.seq = seq;
        slot.time = now;
        slot.attempts = 0;
        slot.reported = false;
        slot.queued = 0;
        slot.frame = current;
        slot.origin = settings.share ? std::min(origin, now) : now;
        slot.bytes.assign(prefix);
        slot.bytes.append(data);
        // One repair per three original packets, allowing a short burst across frame boundaries.
        if (settings.share) {
          credit = std::min(counters.burst * 100, credit + counters.share);
        } else {
          tokens = std::min(3u * 128, tokens + 1);
        }
      }
    }

    /**
     * @brief Admit a repair bitmap or a zero-mask opt-in.
     * @param payload Client bitmap.
     * @param now Control arrival time.
     * @param first_requests Optional count of distinct cached packets requested before admission limits.
     * @param budget Optional shared wire budget. Cached bytes include encryption but exclude IPv6 and UDP.
     * @return Whether the request was well formed.
     */
    bool request(std::string_view payload, clock::time_point now, unsigned *first_requests = nullptr, video_budget_t *budget = nullptr) {
      if (payload.size() != 12 || payload[0] != 1 || payload[1] != 0) {
        return false;
      }
      const auto *bytes = reinterpret_cast<const unsigned char *>(payload.data());
      const auto base = boost::endian::load_big_u16(bytes + 2);
      auto mask = boost::endian::load_big_u64(bytes + 4);
      if (!mask && base) {
        return false;
      }
      std::unique_lock lock {mutex};
      if (!enabled()) {
        slots.resize(capacity);
        active.store(true, std::memory_order_release);
      }
      counters.requested += std::popcount(mask);
      const auto before = pending.size();
      while (mask) {
        const auto seq = static_cast<std::uint16_t>(base + std::countr_zero(mask));
        mask &= mask - 1;
        auto &slot = slots[seq % capacity];
        if (slot.bytes.empty() || slot.seq != seq || now < slot.time) {
          ++counters.missing;
          continue;
        }
        if (now - slot.time > lifetime || (settings.share && now - slot.origin >= age)) {
          ++counters.late;
          continue;
        }
        if (!slot.reported && first_requests) {
          ++*first_requests;
          slot.reported = true;
        }
        if (slot.attempts >= 2 || (slot.attempts && now - slot.last < (settings.share ? retry : std::chrono::milliseconds(4))) || (settings.share && (slot.queued || abandoned(slot.frame)))) {
          ++counters.redundant;
          continue;
        }
        if (pending.size() >= (settings.share ? counters.burst : 128u)) {
          ++counters.full;
          continue;
        }
        if ((settings.share ? credit < 100 : tokens < 3) || (budget && !budget->repair(now, slot.bytes.size() + 48))) {
          ++counters.limited;
          continue;
        }
        ++slot.attempts;
        ++slot.queued;
        slot.last = now;
        if (settings.share) {
          credit -= 100;
        } else {
          tokens -= 3;
        }
        ++counts[slot.frame];
        pending.push_back({seq, slot.frame, slot.origin, slot.time});
        ++counters.queued;
      }
      if (pending.size() != before) {
        lock.unlock();
        ready.notify_one();
      }
      return true;
    }

    /**
     * @brief Wait for requests outside the capture and control threads, releasing the lock before I/O.
     *
     * @param stop Session cancellation token.
     * @param send Sends the cached bytes and reports success.
     */
    template<class Sender>
    void run(std::stop_token stop, Sender send) {
      std::unique_lock lock {mutex};
      while (ready.wait(lock, stop, [&]() {
        return !pending.empty();
      })) {
        if (stop.stop_requested()) {
          break;
        }
        auto selected = pending.begin();
        if (settings.share && counts.size() > 1) {
          // The bitmap is partial. Rank only outstanding requests, never infer exact client loss.
          const auto urgent = clock::now() + std::chrono::milliseconds(2);
          const auto score = [&](const key_t &item) {
            const auto deadline = item.origin + age;
            if (deadline <= urgent) {
              return deadline;
            }
            const auto n = std::min(4u, counts.at(item.frame) - 1);
            return deadline + std::chrono::microseconds(settings.preference * 250 * n);
          };
          selected = std::min_element(pending.begin(), pending.end(), [&](const auto &a, const auto &b) {
            return score(a) < score(b);
          });
        }
        const auto item = *selected;
        pending.erase(selected);
        if (!--counts.at(item.frame)) {
          counts.erase(item.frame);
        }
        auto &slot = slots[item.seq % capacity];
        if (slot.seq != item.seq || slot.time != item.time) {
          ++counters.expired;
          continue;
        }
        --slot.queued;
        const auto now = clock::now();
        if (now - item.time > lifetime || (settings.share && (now - item.origin >= age || abandoned(item.frame)))) {
          ++counters.expired;
          continue;
        }
        if (settings.share) {
          slot.last = now;
        }
        const auto packet = slot.bytes;
        lock.unlock();
        const bool success = send(packet);
        lock.lock();
        ++(success ? counters.sent : counters.failed);
      }
    }

    /**
     * @brief Read a consistent snapshot for the existing phone telemetry log.
     *
     * @return Cumulative repair statistics for this stream.
     */
    stats_t stats() const {
      std::lock_guard lock {mutex};
      return counters;
    }

  private:
    /** @brief Compare serial numbers across 32-bit wrap. */
    static bool newer(std::uint32_t a, std::uint32_t b) {
      return a != b && a - b < 0x80000000u;
    }

    /** @brief The receiver has already invalidated this frame or a later one. */
    bool abandoned(std::uint32_t frame) const {
      return invalid && !newer(frame, *invalid);
    }

    /** @brief Sequence and original send time identify one slot generation. */
    struct key_t {
      std::uint16_t seq {};  ///< RTP sequence, modulo 65536.
      std::uint32_t frame {};  ///< Encoded frame identifier.
      clock::time_point origin {};  ///< Encoded frame availability.
      clock::time_point time {};  ///< Monotonic first transmission time.
    };

    /** @brief One reusable packet buffer and its retry history. */
    struct slot_t: key_t {
      std::string bytes;  ///< Complete original wire data.
      unsigned queued = 0;  ///< Outstanding work for this generation.
      unsigned attempts = 0;  ///< Admitted requests for this packet.
      bool reported = false;  ///< Count each cache generation once even when a repair is retried.
      clock::time_point last {};  ///< Last admission for duplicate suppression.
    };

    std::atomic<bool> active {false};  ///< Set after successful opt-in.
    mutable std::mutex mutex;  ///< Serializes the sender, control and repair worker.
    std::condition_variable_any ready;  ///< Interruptible wakeup during shutdown.
    std::vector<slot_t> slots;  ///< Lazily allocated sequence ring.
    std::deque<key_t> pending;  ///< Bounded work queue with no payload copies.
    unsigned tokens = 192;  ///< Initial burst of 64 resends in thirds of a packet.
    live::repair_policy_t settings;  ///< Active live repair limits.
    std::map<std::uint32_t, unsigned> counts;  ///< Outstanding requests per frame, bounded by the queue.
    std::atomic<unsigned> round_trip {12};  ///< Initial estimate until the first control ACK.
    unsigned credit = 6400;  ///< Hundredths of an adaptive resend.
    std::uint32_t current = 0;  ///< Most recently configured frame.
    std::optional<std::uint32_t> invalid;  ///< Latest abandoned frame.
    unsigned streak = 0;  ///< Consecutive newly abandoned frames.
    clock::time_point origin {}, last_loss {}, cooldown {};  ///< Session timestamps for scheduling and recovery.
    std::chrono::milliseconds interval {16}, age {39}, retry {6};  ///< Derived cadence and bounds.
    stats_t counters;  ///< Statistics for this connection only.
  };
}  // namespace stream
