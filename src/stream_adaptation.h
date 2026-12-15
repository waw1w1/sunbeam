/**
 * @file src/stream_adaptation.h
 * @brief Per-client network measurements and bounded live video protection.
 */
#pragma once

// standard includes
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <optional>

// local includes
#include "automatic_fec.h"
#include "live_modules.h"
#include "network_feedback.h"
#include "video_budget.h"

namespace stream {
  namespace fec {
    /** @brief Maximum data packets per Reed-Solomon block at the given percentage. */
    int max_data_shards(int percentage);

    /** @brief Counts and aligned byte boundaries shared by protection decisions and wire packetization. */
    struct layout_t {
      static constexpr size_t max_blocks = 4;  ///< Two bits encode the block count minus one.
      size_t data;  ///< Total original datagrams.
      size_t blocks;  ///< Required FEC blocks before the oversized-frame fallback.
      size_t width;  ///< Data datagrams in each non-final block.

      /**
       * @brief Compute exactly the packetizer's byte-first split, including its integer truncation.
       *
       * @param bytes Frame size in bytes before padding.
       * @param blocksize Data bytes per shard.
       * @param pct Requested parity percentage.
       */
      layout_t(size_t bytes, size_t blocksize, int pct) {
        const auto limit = max_data_shards(pct);
        data = (bytes + blocksize - 1) / blocksize;
        blocks = (data + limit - 1) / limit;
        width = (bytes / std::clamp<size_t>(blocks, 1, max_blocks) + blocksize - 1) / blocksize;
      }

      /**
       * @brief Count recovery shards after rounding and the client's minimum.
       *
       * @param n Data shards in this block.
       * @param pct Requested parity percentage.
       * @param minimum Minimum recovery shards per protected block.
       * @return Number of parity shards, or zero when FEC is disabled.
       */
      static size_t parity(size_t n, size_t pct, size_t minimum) {
        return pct ? std::max(minimum, (n * pct + 99) / 100) : 0;
      }
    };
  }  // namespace fec

  /** @brief Applied policy for a single encoded frame. */
  struct protection_t {
    double busy = 0;  ///< Estimated congestion, not measured link utilization.
    double strength = 0;  ///< Continuous pacing fraction.
    int percentage = 0;  ///< Requested FEC after the parity budget guard.
    int baseline = 0;  ///< Parity packets with static FEC.
    int parity = 0;  ///< Planned parity packets after rounding and the client minimum.
    bool priority = false;  ///< IDR or recovery frame.
    bool boosted = false;  ///< Priority actually purchased more parity than ordinary protection.
    double load = 0;  ///< Video plus repair bytes relative to the encoder target.
  };

  /** @brief Collect partial client feedback without treating a missing report as proof of delivery. */
  class adaptation_t {
  public:
    using clock = std::chrono::steady_clock;  ///< Same time base as the video sender.
    network_feedback_t receiver;  ///< Authenticated, per-session Android feedback.
    network_feedback_t::policy_t hints;  ///< Snapshot owned by the video thread.
    unsigned encoder_rate = 100;  ///< Last rate requested from the encoder.
    clock::time_point next_batch {};  ///< Bounded pacing carry between adjacent frames.
    int wire_kbps = 0;  ///< Effective budget shared by parity and repair.
    automatic_fec_t automatic;  ///< Session-local loss and repair observations.
    video_budget_t budget;  ///< Shared allowance for padded video, parity and selective repairs.

    /**
     * @brief Apply explicit user modes without mixing legacy live FEC expressions into the result.
     *
     * @param transport Live policy selected for this frame.
     * @param now Current sender time.
     * @param auto_fec Whether the sender manages protection automatically.
     * @param manual Configured fixed FEC percentage.
     * @param priority Whether this is an IDR or recovery picture.
     * @param bytes Frame size in bytes before padding.
     * @param blocksize Data bytes per shard.
     * @param minimum Minimum recovery shards per protected block.
     * @param kbps Negotiated video bitrate in kilobits per second.
     * @param overhead Additional bytes charged per datagram.
     * @param fps Negotiated video frame rate.
     * @return Protection and pacing settings for this frame.
     */
    protection_t protect(const live::modules_t &transport, clock::time_point now, bool auto_fec, int manual, bool priority, size_t bytes, size_t blocksize, int minimum, int kbps, size_t overhead, double fps) {
      // Keep a fixed 20% comparison baseline in automatic diagnostics, independent of the manual setting.
      auto result = decide(transport, auto_fec ? 20 : manual, priority, bytes, blocksize, minimum);
      if (!auto_fec) {
        hints = {};
        return result;
      }
      if (!transport.congestion) {
        result.busy = std::clamp(delay / 15 + backlog * 3, 0.0, 1.0);
      }
      const auto data = (bytes + blocksize - 1) / blocksize;
      hints = receiver.snapshot(now);
      // Do not squeeze parity out of a fixed-rate encoder when a driver cannot reconfigure.
      const int share = std::clamp(std::max(int(hints.rate) + 20, int(result.load * 100)), 60, 100);
      wire_kbps = static_cast<int>(std::int64_t(kbps) * share / 100);
      const int base = automatic.update(now, data, result.busy, priority);
      int requested = std::max(base, hints.parity);
      if (hints.congested) {
        requested = std::min(requested, 15);
      }
      if (priority && (hints.parity || hints.recovery)) {
        requested = std::min(60, requested + 10);
      }
      // The receiver has no usable reference or loss history until the first IDR arrives.
      int desired = first_frame && priority ? 20 : video_budget_t::limit(requested, result.load, priority);
      // Never borrow future credit. Let a recovery frame spend already earned parity credit.
      if (priority && hints.parity) {
        desired = std::max(desired, std::min(requested, 25));
      }
      first_frame = false;
      const int pct = budget.frame(now, wire_kbps, fps, blocksize + overhead, data, desired, [&](int rate) {
        return cost(bytes, blocksize, minimum, rate);
      });
      result.percentage = pct;
      result.parity = cost(bytes, blocksize, minimum, pct).value_or(0);
      result.boosted = priority && result.parity > cost(bytes, blocksize, minimum, video_budget_t::limit(base, result.load, false)).value_or(0);
      return result;
    }

    /**
     * @brief Publish one validated phone frame-loss sample in hundredths of a percent.
     *
     * @param hundredths Lost frames in hundredths of a percent.
     */
    void phone(std::uint32_t hundredths) {
      if (hundredths <= 10000) {
        latest_loss.store(hundredths, std::memory_order_relaxed);
      }
    }

    /**
     * @brief Include resend traffic in the next sender load estimate.
     *
     * @param bytes Retransmitted bytes.
     */
    void resent(size_t bytes) {
      retry_bytes.fetch_add(bytes, std::memory_order_relaxed);
    }

    /**
     * @brief Track 125 ms of actual compressed video and retransmission demand, excluding discretionary parity.
     *
     * @param now Current sender time.
     * @param bytes Compressed frame size in bytes.
     * @param kbps Encoder target in kilobits per second.
     */
    void demand(clock::time_point now, size_t bytes, int kbps) {
      using namespace std::chrono_literals;
      if (!load_start) {
        load_start = now;
      }
      const auto elapsed = now - *load_start;
      if (elapsed >= 125ms) {
        const auto total = original_bytes + retry_bytes.exchange(0, std::memory_order_relaxed);
        if (kbps > 0 && elapsed <= 1s) {
          const double sample = total * 8.0 / std::chrono::duration<double, std::milli>(elapsed).count() / kbps;
          load = blend(load, std::min(3.0, sample));
        } else {
          load = 1;
        }
        original_bytes = 0;
        load_start = now;
      }
      original_bytes += bytes;
      const auto loss = latest_loss.exchange(10001, std::memory_order_relaxed);
      if (loss <= 10000) {
        phone_loss = blend(phone_loss, loss / 10000.0);
        phone_time = now;
      } else if (now - phone_time > 3s) {
        phone_loss = 0;
      }
    }

    /**
     * @brief Count one deduplicated block with missing video data on the control thread.
     *
     * @param insufficient Whether the block could not be reconstructed.
     */
    void report(bool insufficient) {
      (insufficient ? failures : repairs).fetch_add(1, std::memory_order_relaxed);
    }

    /**
     * @brief Publish a fresh control acknowledgement, ignoring uninitialized RTT.
     *
     * @param ms Control channel round-trip time in milliseconds.
     */
    void rtt(unsigned ms) {
      if (ms) {
        latest.store(ms, std::memory_order_relaxed);
      }
    }

    /**
     * @brief Update normalized evidence twice per second on the sender thread.
     *
     * @param now Current sender time.
     * @param queued Whether another frame is already waiting to be sent.
     */
    void observe(clock::time_point now, bool queued) {
      using namespace std::chrono_literals;
      if (!start) {
        start = now;
      }
      if (now - *start >= 500ms) {
        const double bad = failures.exchange(0, std::memory_order_relaxed);
        const double fixed = repairs.exchange(0, std::memory_order_relaxed);
        if (now - *start > 2s) {
          deficit = repair = backlog = delay = floor_ms = 0;
          credit = 0;
        } else {
          const double count = std::max(8u, frames);
          deficit = blend(deficit, std::min(1.0, bad / count));
          repair = blend(repair, std::min(1.0, fixed / count));
          backlog = blend(backlog, pending / count);
        }
        frames = pending = 0;
        start = now;
      }
      if (const auto sample = latest.exchange(0, std::memory_order_relaxed)) {
        // Age out an obsolete route minimum slowly, but adopt a faster path immediately.
        if (!floor_ms || now - last_ack > 3s) {
          floor_ms = sample;
          delay = 0;
        }
        floor_ms = std::min(double(sample), floor_ms + 0.25 * std::chrono::duration<double>(now - last_ack).count());
        delay = blend(delay, sample - floor_ms);
        last_ack = now;
      } else if (now - last_ack > 3s) {
        delay = 0;
      }
      ++frames;
      pending += queued;
    }

    /**
     * @brief Compute parity costs with the same aligned block split as the packetizer.
     *
     * @param bytes Frame size in bytes before padding.
     * @param blocksize Data bytes per shard.
     * @param minimum Minimum recovery shards per protected block.
     * @param pct Requested parity percentage.
     * @return Total parity shards, or no value for an unsupported block layout.
     */
    static std::optional<int> cost(size_t bytes, size_t blocksize, int minimum, int pct) {
      if (!bytes || !blocksize || !pct) {
        return 0;
      }
      const fec::layout_t layout {bytes, blocksize, pct};
      if (layout.blocks > fec::layout_t::max_blocks) {
        return {};
      }
      int total = 0;
      for (size_t i = 0; i < layout.blocks; ++i) {
        const auto n = i + 1 == layout.blocks ? layout.data - i * layout.width : layout.width;
        const auto parity = fec::layout_t::parity(n, pct, std::max(0, minimum));
        if (!n || n + parity > 255) {
          return {};
        }
        total += static_cast<int>(parity);
      }
      return total;
    }

    /**
     * @brief Evaluate live policies, charging priority boosts against savings and extra FEC separately.
     *
     * @param policy Active live policy bundle.
     * @param base Baseline FEC percentage.
     * @param priority Whether this is an IDR or recovery picture.
     * @param bytes Frame size in bytes before padding.
     * @param blocksize Data bytes per shard.
     * @param minimum Minimum recovery shards per protected block.
     * @return Per-frame policy decision before automatic budget adjustment.
     */
    protection_t decide(const live::modules_t &policy, int base, bool priority, size_t bytes, size_t blocksize, int minimum) {
      protection_t result;
      result.priority = priority;
      result.percentage = base;
      const std::array<double, 5> signals {deficit, repair, delay, backlog, double(base)};
      if (policy.congestion) {
        result.busy = std::clamp(policy.congestion->run(signals).value_or(0), 0.0, 1.0);
      }
      result.load = load;
      const std::array<double, 8> inputs {deficit, repair, delay, backlog, double(base), result.busy, load, phone_loss};
      if (policy.smooth) {
        result.strength = std::clamp(policy.smooth->run(inputs).value_or(0), 0.0, 1.0);
      }
      const auto normal = cost(bytes, blocksize, minimum, base);
      if (!normal || !base || (!policy.fec_pct && !policy.key_bonus && !policy.fec_extra)) {
        credit = 0;
        result.baseline = result.parity = normal.value_or(0);
        return result;
      }
      result.baseline = result.parity = *normal;
      const auto target = policy.fec_pct ? policy.fec_pct->run(inputs).value_or(base) : policy.key_bonus ? base * 0.85 :
                                                                                                           double(base);
      const int ordinary = int(std::round(std::clamp(target, std::max(1.0, base * 0.5), double(base))));
      const double extra = priority && policy.key_bonus ? policy.key_bonus->run(inputs).value_or(0) : 0;
      // Priority frames keep at least the configured protection. Large frames must
      // never lose FEC merely because a requested boost would require a fifth block.
      const int wanted = priority && policy.key_bonus ? base + int(std::round(std::clamp(extra, 0.0, std::min(30.0, 100.0 - base)))) : ordinary;
      const auto ordinary_cost = cost(bytes, blocksize, minimum, ordinary);
      for (int pct = wanted; pct >= (wanted > base ? base : wanted); --pct) {
        const auto required = cost(bytes, blocksize, minimum, pct);
        if (required && *required <= *normal + credit) {
          result.percentage = pct;
          result.parity = *required;
          result.boosted = priority && policy.key_bonus && *required > ordinary_cost.value_or(*normal);
          credit = std::min(128, credit + *normal - *required);
          break;
        }
      }
      if (policy.fec_extra) {
        const auto points = int(std::round(std::clamp(policy.fec_extra->run(inputs).value_or(0), 0.0, 40.0)));
        // Never reduce an existing rate or trigger the packetizer's oversized-frame fallback.
        for (int pct = std::min(100, result.percentage + points); pct > result.percentage; --pct) {
          const auto count = cost(bytes, blocksize, minimum, pct);
          if (count && *count >= result.parity) {
            result.percentage = pct;
            result.parity = *count;
            break;
          }
        }
      }
      return result;
    }

  private:
    /** @brief Follow worsening evidence faster than recovery. */
    static double blend(double previous, double sample) {
      return previous + (sample - previous) * (sample > previous ? 0.6 : 0.25);
    }

    std::atomic<unsigned> failures {0}, repairs {0}, latest {0};  ///< Control-to-video counters and latest RTT.
    std::atomic<std::uint32_t> latest_loss {10001};  ///< Phone-to-video mailbox, 10001 denotes no update.
    std::atomic<size_t> retry_bytes {0};  ///< Wire bytes sent by the repair worker.
    std::optional<clock::time_point> load_start;  ///< Start of a load sampling interval.
    clock::time_point phone_time {};  ///< Last usable phone sample arrival.
    size_t original_bytes = 0;  ///< Sum of encoder output bytes in the current interval.
    double load = 1, phone_loss = 0;  ///< Filtered sender demand and observed phone loss.
    bool first_frame = true;  ///< Allow one startup IDR request within the same hard packet budget.
    std::optional<clock::time_point> start;  ///< Beginning of the sender observation interval.
    clock::time_point last_ack {};  ///< Expire stale delay evidence.
    unsigned frames = 0, pending = 0;  ///< Frames and observed sender queue pressure.
    double deficit = 0, repair = 0, backlog = 0;  ///< Filtered per-frame evidence.
    double floor_ms = 0, delay = 0;  ///< Recent RTT floor and smoothed excess.
    int credit = 0;  ///< Saved parity packets, bounded across frames.
  };
}  // namespace stream
