/**
 * @file src/network_feedback.h
 * @brief Receive Moonbeam's incremental network observations and share the wire budget with recovery.
 */
#pragma once

// standard includes
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string_view>

// lib includes
#include <boost/endian/conversion.hpp>

namespace stream {
  /** @brief Session-local feedback. The control thread accepts samples, the video thread snapshots policy. */
  class network_feedback_t {
  public:
    using clock = std::chrono::steady_clock;  ///< Local observation clock.
    static constexpr std::uint16_t type = 0x5513;  ///< Encrypted client feedback v1.

    /** @brief Hints bounded by the negotiated encoder ceiling and the existing wire budget. */
    struct policy_t {
      unsigned rate = 100;  ///< Percent of the initial capped encoder target.
      int parity = 0;  ///< Minimum requested parity before wire admission.
      bool recovery = false;  ///< Receiver is waiting for a usable reference.
      bool late = false;  ///< Retransmissions are unlikely to arrive in time.
      bool congested = false;  ///< Loss accompanied by excess delay.
      unsigned fixed = 0;  ///< Blocks recovered in the last report.
      unsigned failed = 0;  ///< Blocks abandoned in the last report.
      unsigned used = 0;  ///< Requested packets used by the receiver.
      unsigned overdue = 0;  ///< Packets arriving too late.
      unsigned reordered = 0;  ///< Packets received out of order.
      unsigned received_kbps = 0;  ///< Observed delivery rate, not path capacity.
    };

    /**
     * @brief Compare serial numbers modulo 2^32, including a wrapped sequence.
     *
     * @param a Candidate sequence number.
     * @param b Reference sequence number.
     * @return True if the candidate follows the reference within half the sequence space.
     */
    static bool newer(std::uint32_t a, std::uint32_t b) {
      return a != b && a - b < 0x80000000u;
    }

    /**
     * @brief Read a complete network-order report. Reject duplicate reports before changing any state.
     *
     * @param payload Network-order client feedback.
     * @param now Local receipt time.
     * @return True if the report was accepted.
     */
    bool accept(std::string_view payload, clock::time_point now) {
      using namespace std::chrono_literals;
      std::array<std::uint32_t, 16> fields {};
      if (payload.size() != fields.size() * 4) {
        return false;
      }
      for (size_t i = 0; i < fields.size(); ++i) {
        fields[i] = boost::endian::load_big_u32(reinterpret_cast<const unsigned char *>(payload.data()) + i * 4);
      }
      const auto [version, seq, ms, bytes, data, missing, burst, fixed, failed, used, late, reordered, good, lost, rtt, jitter] = fields;
      if (version != 1 || !ms || ms > 5000 || missing > data || burst > missing) {
        return false;
      }
      std::lock_guard lock(mutex);
      if (last && !newer(seq, sequence)) {
        return false;
      }
      if (!last || now - *last > 2s) {
        policy = {};
        floor = 0;
        protection_until = now;
        healthy = now;
        changed = now - 1s;
      }
      last = now;
      sequence = seq;
      if (rtt && rtt < 5000) {
        floor = floor ? std::min(floor, rtt) : rtt;
      }
      policy.received_kbps = static_cast<unsigned>(std::min<std::uint64_t>(UINT32_MAX, std::uint64_t(bytes) * 8 / ms));
      policy.fixed = fixed;
      policy.failed = failed;
      policy.used = used;
      policy.overdue = late;
      policy.reordered = reordered;
      confirmed = good;
      policy.recovery = lost && (!good || newer(lost, good));
      policy.late = (late >= 2 && late > used) || (rtt >= 40 && rtt < 5000);
      const bool loss = failed || policy.recovery;
      const bool pressure = (floor && rtt < 5000 && rtt >= floor + 12) || (jitter >= 12 && jitter < 5000);
      policy.congested = pressure && (loss || missing);
      // One successful repair is not a reason to cut quality. Prefer parity when a retry costs most of the deadline.
      const bool severe = failed >= 3 || policy.congested || (policy.recovery && failed);
      const bool repeated = loss && now < protection_until;
      if (loss || policy.congested || burst >= 4 || (data && std::uint64_t(missing) * 100 >= std::uint64_t(data) * 3)) {
        protection_until = now + 600ms;
        policy.parity = policy.congested ? 10 : (severe || policy.late || burst >= 8 ? 35 : 20);
      } else if (now >= protection_until) {
        policy.parity = 0;
      }
      if (severe || repeated) {
        healthy = now;
        if (now - changed >= 400ms) {
          policy.rate = std::max(40u, policy.rate * (severe ? 80 : 90) / 100);
          changed = now;
        }
      } else if (loss) {
        healthy = now;
      } else if (data && now - healthy >= 2s && now - changed >= 1s && policy.rate < 100) {
        policy.rate = std::min(100u, policy.rate + 5);
        changed = now;
      }
      return true;
    }

    /**
     * @brief Only a recent, successful decoder submission can silence the last static refresh.
     *
     * @param frame Video frame awaiting confirmation.
     * @param now Current sender time.
     * @return True if fresh feedback confirms this frame without a pending recovery.
     */
    bool submitted(std::uint32_t frame, clock::time_point now) {
      std::lock_guard lock(mutex);
      return frame && last && now >= *last && now - *last <= std::chrono::seconds(2) &&
             confirmed == frame && !policy.recovery && !policy.failed;
    }

    /**
     * @brief Remember the last fully sent IDR without assuming the receiver has decoded it.
     *
     * @param frame Number of the IDR just sent.
     * @param now Time of the last datagram.
     */
    void refresh(std::uint32_t frame, clock::time_point now) {
      std::lock_guard lock(mutex);
      idr = frame;
      sent = now;
    }

    /**
     * @brief Coalesce stale invalidations for one repair deadline, then require receiver confirmation.
     *
     * @param frame Frame invalidated by the receiver.
     * @param now Current sender time.
     * @return True if a newer IDR already covers this request.
     */
    bool superseded(std::uint32_t frame, clock::time_point now) {
      using namespace std::chrono_literals;
      std::lock_guard lock(mutex);
      return last && now - *last <= 2s && idr && newer(idr, frame) &&
             (now - sent < 45ms || (confirmed && (confirmed == idr || newer(confirmed, idr))));
    }

    /**
     * @brief Ignore stale evidence and gradually release a previous rate cut if feedback stops.
     *
     * @param now Current sender time.
     * @return Receiver policy adjusted for the age of the last report.
     */
    policy_t snapshot(clock::time_point now) {
      using namespace std::chrono_literals;
      std::lock_guard lock(mutex);
      if (!last || now - *last > 2s) {
        policy_t result;
        if (last) {
          const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(now - *last - 2s).count();
          result.rate = std::min<std::int64_t>(100, policy.rate + 5 * seconds);
        }
        return result;
      }
      return policy;
    }

  private:
    std::mutex mutex;  ///< Protect reports and the sender snapshot.
    policy_t policy;  ///< Latest validated decision.
    std::optional<clock::time_point> last;  ///< Local receipt time.
    clock::time_point changed {}, healthy {}, protection_until {};  ///< Rate and protection hysteresis.
    clock::time_point sent {};  ///< Completion of the latest IDR.
    std::uint32_t idr = 0, confirmed = 0;  ///< Last sent IDR and receiver submission watermark.
    std::uint32_t sequence = 0, floor = 0;  ///< Last report serial and minimum RTT in milliseconds.
  };
}  // namespace stream
