/**
 * @file src/local_update_channel.h
 * @brief Coordinate video references, independent desktop overlays and renderer feedback.
 */
#pragma once

// standard includes
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string_view>

// lib includes
#include <boost/endian/conversion.hpp>

// local includes
#include "network_feedback.h"
#include "video_idle.h"

namespace stream {
  /** @brief Single latest-value mailbox between the encoder and the ENet control thread. */
  class local_update_channel_t {
  public:
    using clock = std::chrono::steady_clock;  ///< Session observation clock.
    using update_t = video::local_update_t;  ///< A complete snapshot relative to one video picture.
    static constexpr std::uint16_t type = 0x5514;  ///< Host to Moonbeam, encrypted control V2 only.
    static constexpr std::uint16_t feedback = 0x5515;  ///< Moonbeam renderer status.
    static constexpr std::uint8_t channel = 0x0a;  ///< Separate from input and reference recovery.
    static constexpr unsigned overhead = 100;  ///< IPv6, UDP, ENet and authenticated control allowance.
    static constexpr unsigned envelope = 28;  ///< Control header, encrypted prefix and GCM tag.

    /** @brief Action to take immediately with the current converted encoder input. */
    enum class decision_e {
      video,  ///< Use the ordinary static saver and video encoder.
      patch,  ///< Sent to the control thread, keep video numbering unchanged.
      hold,  ///< No new input while a snapshot is pending or displayed.
      restore  ///< Encode the current picture even if capture timed out.
    };

    /** @brief Totals exclude ordinary video and reverse-path client feedback. */
    struct counters_t {
      std::uint64_t packets = 0, bytes = 0, retries = 0;  ///< Encrypted messages successfully queued to ENet.
      std::uint64_t applied = 0, restored = 0, coalesced = 0;  ///< Applied reports, forced video and superseded unsent snapshots.
      std::uint64_t rejected = 0, resets = 0, expired = 0;  ///< Transport failures, client resets and lost draw progress.
      std::uint64_t ack_us = 0, slow = 0;  ///< Time to renderer confirmation and switches triggered by slow draws.
      std::uint64_t queued_us = 0;  ///< Accumulated encoder-to-control delay on first sends.
    };

    /** @brief Reserve room for protocol overhead and never enlarge the smallest ordinary video datagram. */
    local_update_channel_t(int width, int height, int packet_size, int kbps, int fps):
        width(width),
        height(height) {
      const auto allowance = std::min<std::int64_t>(packet_size, std::int64_t(kbps) * 100 / std::max(1, fps));
      limit = static_cast<unsigned>(std::clamp<std::int64_t>(allowance - overhead, 0, update_t::capacity));
      draw_budget = std::chrono::milliseconds(std::clamp(2000 / std::max(1, fps), 16, 34) + 2);
    }

    /**
     * @brief Accept a renderer heartbeat, the completion of a draw or a request to abandon the overlay.
     * @param payload Six network-order words from the current encrypted session.
     * @param now Local receive time.
     * @param body_limit Remaining space after the ENet and encrypted control headers.
     * @return Whether a valid status was consumed.
     */
    bool accept(std::string_view payload, clock::time_point now, unsigned body_limit = update_t::capacity) {
      using namespace std::chrono_literals;
      std::array<std::uint32_t, 6> fields {};
      if (payload.size() != fields.size() * 4) {
        return false;
      }
      for (std::size_t i = 0; i < fields.size(); ++i) {
        fields[i] = boost::endian::load_big_u32(reinterpret_cast<const unsigned char *>(payload.data()) + 4 * i);
      }
      const auto [version, status, seq, frame, w, h] = fields;
      if (version != 1) {
        return false;
      }
      std::lock_guard lock(mutex);
      if (status == 3) {
        // A surface may already have changed dimensions or disappeared.
        ready_until = {};
        failed = base != 0;
        ++stats.resets;
        slow_draws = 0;
        cooldown = now + 1s;
        return true;
      }
      if (w != width || h != height || !frame || now < cooldown) {
        return false;
      }
      if (status == 1 && !seq) {
        // The ENet control MTU is independent of the (often larger) RTP packet size.
        limit = std::min(limit, body_limit);
        if (base && network_feedback_t::newer(frame, base)) {
          failed = true;
        }
        ready_until = now + 2500ms;
        return true;
      }
      const auto &receipt = history[seq % history.size()];
      if (status != 2 || !seq || !base || frame != base || !sent || failed || receipt.sequence != seq || now < receipt.time || network_feedback_t::newer(seq, sent) || !network_feedback_t::newer(seq, acknowledged)) {
        return false;
      }
      acknowledged = seq;
      progress = now;
      ++stats.applied;
      const auto elapsed = now - receipt.time;
      stats.ack_us += std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
      // The ACK includes the return trip. A persistently late compositor should get
      // ordinary video instead of accumulating work on the phone's UI thread.
      slow_draws = elapsed > receipt.rtt + draw_budget ? slow_draws + 1 : 0;
      if (slow_draws >= 4) {
        ++stats.slow;
        failed = true;
        cooldown = now + 3s;
      }
      return true;
    }

    /** @brief Avoid GPU work on legacy clients, during the warm-up and while recovering. */
    update_t::mode_e prepare(clock::time_point now) {
      std::lock_guard lock(mutex);
      if (!available(now) || now < video_only_until) {
        return update_t::mode_e::off;
      }
      return base ? update_t::mode_e::extend : update_t::mode_e::start;
    }

    /**
     * @brief Decide whether the converted frame may bypass the encoder. Never suppress a recovery request.
     * @param now Current capture time.
     * @param frame Last video sequence number, excluding any overlay packets.
     * @param change Exact difference from the last captured input.
     * @param update Current GPU result, empty for unsuited inputs or excess data.
     * @param recovery True for IDR, reference repair or encoder restart.
     * @return A decision for the current capture or idle polling interval.
     */
    decision_e submit(clock::time_point now, std::uint32_t frame, video::change_e change, const update_t &update, bool recovery) {
      using namespace std::chrono_literals;
      std::lock_guard lock(mutex);
      const bool lost = base && !available(now);
      if (!lost && !recovery && frame && (!base || base == frame)) {
        if (base && change == video::change_e::unchanged) {
          return decision_e::hold;
        }
        if (change == video::change_e::local && update.mode == (base ? update_t::mode_e::extend : update_t::mode_e::start) && update.size >= update_t::header && update.size <= limit && available(now)) {
          oversize = 0;
          if (!base || acknowledged == sequence) {
            progress = now;
          }
          if (!base) {
            base = frame;
            acknowledged = sequence;
            sent = 0;
          } else if (sequence != sent) {
            ++stats.coalesced;
          }
          if (!++sequence) {
            ++sequence;  // Zero is reserved for READY.
          }
          latest = update;
          boost::endian::store_big_u32(latest.data.data() + 4, sequence);
          boost::endian::store_big_u32(latest.data.data() + 8, base);
          queued = now;
          attempts = 0;
          return decision_e::patch;
        }
        // Avoid repeated extraction and compression on an entropy-heavy video inset.
        // Normal video stays at full cadence, with brief probes for a return to desktop work.
        if (change == video::change_e::local && update.mode != update_t::mode_e::off && (!update.size || update.size > limit) && ++oversize >= 4) {
          video_only_until = now + 60ms;
          oversize = 0;
        }
      }
      // The next video frame automatically retires the overlay at the receiver.
      const bool force = base && (lost || change == video::change_e::unchanged);
      if (lost) {
        stats.expired += !failed;
        ready_until = {};
        cooldown = std::max(cooldown, now + 1s);
        slow_draws = 0;
        ++stats.restored;
      }
      if (base && sequence != sent) {
        ++stats.coalesced;
      }
      base = 0;
      failed = false;
      return force ? decision_e::restore : decision_e::video;
    }

    /**
     * @brief Send at most one new snapshot or retry. Newer snapshots supersede unsent and missing ones.
     * @param now Monotonic send time.
     * @param rtt_ms Recent control round-trip estimate.
     * @param send Sender taking an immutable payload and returning true on successful queueing.
     * @return True while the control thread should service this negotiated channel promptly.
     */
    template<class Send>
    bool service(clock::time_point now, unsigned rtt_ms, Send send) {
      using namespace std::chrono_literals;
      std::lock_guard lock(mutex);
      if (!available(now)) {
        return false;
      }
      if (!base || sequence == acknowledged || attempts >= 3 || now < queued) {
        return true;
      }
      const auto rtt = std::chrono::milliseconds(std::min(60u, rtt_ms));
      const auto retry = std::clamp(rtt, 5ms, 30ms) + 12ms;
      if (attempts && now - last_send < retry) {
        return true;
      }
      if (!send(std::string_view {reinterpret_cast<const char *>(latest.data.data()), latest.size})) {
        ++stats.rejected;
        failed = true;
        return false;
      }
      if (attempts++) {
        ++stats.retries;
      } else {
        stats.queued_us += std::chrono::duration_cast<std::chrono::microseconds>(now - queued).count();
        history[sequence % history.size()] = {sequence, queued, rtt};
        deadline = std::max(45ms, rtt + 30ms);
      }
      sent = sequence;
      last_send = now;
      ++stats.packets;
      stats.bytes += latest.size + envelope;
      return true;
    }

    /** @brief Snapshot session counters without touching the video packet counters. */
    counters_t counters() {
      std::lock_guard lock(mutex);
      return stats;
    }

  private:
    /** @brief A stream of unacknowledged changes cannot postpone recovery indefinitely. */
    bool available(clock::time_point now) const {
      return !failed && now >= cooldown && now < ready_until && limit >= update_t::header &&
             (!base || acknowledged == sequence || now - progress < deadline);
    }

    /** @brief Only actually transmitted serials may advance the renderer watermark. */
    struct receipt_t {
      std::uint32_t sequence = 0;  ///< Sent snapshot serial.
      clock::time_point time {};  ///< First submission, retained across retries.
      std::chrono::milliseconds rtt {};  ///< Recent network round-trip estimate at submission.
    };

    std::array<receipt_t, 32> history {};  ///< Several in-flight draws at high refresh rates.
    std::chrono::milliseconds deadline {45}, draw_budget {};  ///< Maximum stall and normal compositor allowance.
    unsigned slow_draws = 0;  ///< Successive acknowledgments exceeding two display intervals plus jitter.
    unsigned oversize = 0;  ///< Recent candidates too large for an independent overlay.
    clock::time_point video_only_until {};  ///< Short backoff during high-entropy local motion.
    std::mutex mutex;  ///< Serializes renderer reports with the two producers of transport work.
    const std::uint32_t width, height;  ///< Expected visible dimensions.
    unsigned limit;  ///< Session-specific single-packet allowance.
    std::uint32_t sequence = 0, base = 0;  ///< Overlay serial and underlying video frame.
    std::uint32_t sent = 0, acknowledged = 0;  ///< Sent and rendered watermarks for the active base.
    clock::time_point ready_until {}, cooldown {}, progress {};  ///< Renderer liveness and failure hysteresis.
    clock::time_point queued {}, last_send {};  ///< Latest submission and retry timing.
    bool failed = false;  ///< Force video even on an otherwise idle capture.
    unsigned attempts = 0;  ///< Transmissions of the current snapshot only.
    update_t latest;  ///< Only the newest image is retained, independently of input rate.
    counters_t stats;  ///< Cumulative diagnostics for this connection.
  };
}  // namespace stream
