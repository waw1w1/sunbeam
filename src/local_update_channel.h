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
#include <optional>
#include <string_view>

// lib includes
#include <boost/endian/conversion.hpp>

// local includes
#include "local_update_fragments.h"
#include "network_feedback.h"
#include "video_budget.h"
#include "video_idle.h"

namespace stream {
  /** @brief Optional per-second draw timing measured entirely on the Moonbeam client. */
  struct renderer_sample_t {
    static constexpr std::uint16_t type = 0x5516;  ///< Client diagnostics on authenticated control V2.
    std::uint32_t sequence;  ///< Report sequence number.
    std::uint32_t window_ms;  ///< Measurement interval in milliseconds.
    std::uint32_t received;  ///< Updates received by the client.
    std::uint32_t drawn;  ///< Drawing calls issued.
    std::uint32_t committed;  ///< Completed overlay submissions.
    std::uint32_t applied_sent;  ///< Version 1 APPLIED feedback attempts.
    std::uint32_t ready_sent;  ///< Version 1 READY feedback attempts.
    std::uint32_t resets;  ///< Renderer resets.
    std::uint32_t throttle;  ///< ENet throttle, or UINT32_MAX if unavailable.
    std::uint32_t patch_mean_us;  ///< Mean arrival-to-commit time in microseconds.
    std::uint32_t patch_p95_us;  ///< 95th percentile arrival-to-commit time in microseconds.
    std::uint32_t video_count;  ///< Timed video frames.
    std::uint32_t video_mean_us;  ///< Mean video submission latency in microseconds.
    std::uint32_t video_p95_us;  ///< 95th percentile video submission latency in microseconds.
    std::uint32_t superseded;  ///< Updates replaced before drawing.
    bool timed = false;  ///< Version 2 replaces two diagnostic counters with a second timing pair.
    std::uint32_t work_mean_us = 0;  ///< Mean commit time excluding verified video waits, in microseconds.
    std::uint32_t work_p95_us = 0;  ///< 95th percentile of the same adjusted times, in microseconds.

    /**
     * @brief Accept complete, fresh samples. Drawing and receipt can occur in different reporting windows.
     *
     * @param payload Network-order renderer statistics.
     * @param previous Last accepted report sequence, if any.
     * @return A validated report, or no value for stale or malformed input.
     */
    static std::optional<renderer_sample_t> decode(std::string_view payload, std::optional<std::uint32_t> previous) {
      std::array<std::uint32_t, 16> values {};
      if (payload.size() != values.size() * 4) {
        return std::nullopt;
      }
      for (std::size_t i = 0; i < values.size(); ++i) {
        values[i] = boost::endian::load_big_u32(reinterpret_cast<const unsigned char *>(payload.data()) + i * 4);
      }
      const auto [version, seq, ms, rx, draw, commit, first, second, reset, limit, mean, p95, frames, video_mean, video_p95, skipped] = values;
      const bool timed = version == 2;
      const bool invalid = timed ? first > mean || second > p95 || (!commit && (mean || p95)) : std::max(first, second) > 100000;
      if ((version != 1 && !timed) || invalid || !ms || ms > 5000 || (previous && !network_feedback_t::newer(seq, *previous)) || (limit != UINT32_MAX && limit > 32) || std::max({rx, draw, commit, reset, frames, skipped}) > 100000 || std::max({mean, p95, video_mean, video_p95}) > 10000000) {
        return std::nullopt;
      }
      return renderer_sample_t {seq, ms, rx, draw, commit, timed ? 0 : first, timed ? 0 : second, reset, limit, mean, p95, frames, video_mean, video_p95, skipped, timed, timed ? first : 0, timed ? second : 0};
    }
  };

  /** @brief Single latest-value mailbox between the encoder and the ENet control thread. */
  class local_update_channel_t {
  public:
    using clock = std::chrono::steady_clock;  ///< Session observation clock.
    using update_t = video::local_update_t;  ///< A complete snapshot relative to one video picture.
    static constexpr std::uint16_t type = 0x5514;  ///< Host to Moonbeam, encrypted control V2 only.
    static constexpr std::uint16_t feedback = 0x5515;  ///< Moonbeam renderer status.
    static constexpr std::uint8_t channel = 0x0a;  ///< Separate from input and reference recovery.
    static constexpr unsigned overhead = local_update_fragments_t::overhead;  ///< Conservative datagram overhead.
    static constexpr unsigned envelope = local_update_fragments_t::envelope;  ///< Authenticated control overhead.

    /** @brief Action to take immediately with the current converted encoder input. */
    enum class decision_e {
      video,  ///< Use the ordinary static saver and video encoder.
      patch,  ///< Sent to the control thread, keep video numbering unchanged.
      hold,  ///< No new input while a snapshot is pending or displayed.
      restore  ///< Encode the current picture even if capture timed out.
    };

    /** @brief Totals exclude ordinary video and reverse-path client feedback. */
    struct counters_t {
      std::uint64_t packets = 0;  ///< Encrypted messages accepted by ENet.
      std::uint64_t bytes = 0;  ///< Total encrypted message bytes.
      std::uint64_t retries = 0;  ///< Repeated transmissions.
      std::uint64_t applied = 0;  ///< Confirmed drawings on the current base.
      std::uint64_t restored = 0;  ///< Forced video refreshes.
      std::uint64_t coalesced = 0;  ///< Unsent snapshots replaced by newer ones.
      std::uint64_t rejected = 0;  ///< Failed transport submissions.
      std::uint64_t resets = 0;  ///< Client reset reports.
      std::uint64_t expired = 0;  ///< Draws abandoned after a timeout.
      std::uint64_t ack_us = 0;  ///< Total time to drawing confirmation in microseconds.
      std::uint64_t slow = 0;  ///< Switches to video due to slow drawing.
      std::uint64_t timely = 0;  ///< Late confirmations explained by bounded return-path jitter.
      std::uint64_t pauses = 0;  ///< Brief video-only periods after measured compositor pressure.
      std::uint64_t retired = 0;  ///< Late confirmations for superseded drawings.
      std::uint64_t retired_us = 0;  ///< Total time to those confirmations in microseconds.
      std::uint64_t queued_us = 0;  ///< Accumulated encoder-to-control delay on first sends.
      std::uint64_t snapshots = 0;  ///< First sends of complete updates.
      std::uint64_t parity = 0;  ///< XOR parity packets.
      std::uint64_t repairs = 0;  ///< Selectively retransmitted fragments.
      std::uint64_t referenced = 0;  ///< Updates using a confirmed reference.
      std::uint64_t broad = 0;  ///< Updates spanning a broad region.
      std::uint64_t costly = 0;  ///< Decisions favoring cheaper video.
      std::uint64_t atlas_full = 0;  ///< Updates exceeding the pixel atlas capacity.
      std::uint64_t refining = 0;  ///< Detail passes kept on video.
      std::uint64_t no_fit = 0;  ///< Draw commands exceeding the available packet size.
      std::uint64_t beyond_legacy = 0;  ///< Updates exceeding the original tile limit.
      std::uint64_t credit_denied = 0;  ///< Updates denied by the shared budget.
      std::uint64_t patterned = 0;  ///< Snapshots sent with at least one verified bitmap repeat.
      std::uint64_t foreground = 0;  ///< Snapshots sent over a confirmed, unchanged drawing.
      std::uint64_t interleaved = 0;  ///< Single-packet drawings admitted between moving pictures.
      std::uint64_t rechecks = 0;  ///< Long pauses shortened after the phone submitted all outstanding drawings.
      std::uint64_t verified = 0;  ///< Rechecks that needed measured base waiting to qualify.
      std::uint64_t patch_pixels = 0;  ///< Changed source pixels sent as drawings.
      std::uint64_t video_pixels = 0;  ///< Changed source pixels sent as video.
      std::uint64_t compared_video = 0;  ///< Video pictures with a measured change count.
      std::uint64_t padding_saved = 0;  ///< FEC tail bytes omitted from successfully sent AV1 pictures.
    };

    /**
     * @brief Reserve room for protocol overhead and never enlarge the smallest ordinary video datagram.
     *
     * @param width Input width in pixels.
     * @param height Input height in pixels.
     * @param packet_size Negotiated video datagram size in bytes.
     * @param kbps Negotiated video bitrate in kilobits per second.
     * @param fps Negotiated video frame rate.
     * @param credit Optional budget shared with video and repair.
     */
    local_update_channel_t(int width, int height, int packet_size, int kbps, int fps, video_budget_t *credit = nullptr):
        width(width),
        height(height),
        credit(credit) {
      frame_budget = static_cast<unsigned>(std::clamp<std::int64_t>(std::int64_t(kbps) * 100 / std::max(1, fps), 0, 65536));
      const auto allowance = std::min<std::int64_t>(packet_size, frame_budget);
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
      if (version < 1 || version > 4) {
        return false;
      }
      std::lock_guard lock(mutex);
      if (protocol && version != protocol) {
        return false;
      }
      if (status == 4) {
        if (protocol < 2 || !available(now) || !seq || !base || seq != sequence || seq != sent || seq == acknowledged || frame != base || !w || h || (w & ~layout.mask()) || requested || attempts >= 3 || layout.count < 2) {
          return false;
        }
        requested = true;
        missing = w;
        protect_until = now + 2s;
        return true;
      }
      if (status == 3) {
        // A surface may already have changed dimensions or disappeared.
        cancel_pending();
        ready_until = {};
        recheck.reset();
        last_mixed = stats.interleaved;
        last_snapshots = stats.snapshots;
        failed = base != 0;
        ++stats.resets;
        slow_draws = 0;
        timely_until = paced_until = {};
        cooldown = now + 1s;
        return true;
      }
      if (w != width || h != height || !frame) {
        return false;
      }
      // Only READY uses the sequence field as a surface selector. An old renderer or
      // a delayed heartbeat must never re-enable SDR drawing over a PQ picture.
      if (status == 1 && seq == unsigned(hdr) && (!hdr || version == 4) && now >= cooldown) {
        protocol = version;
        // The ENet control MTU is independent of the (often larger) RTP packet size.
        limit = std::min(limit, body_limit);
        if (base && network_feedback_t::newer(frame, base)) {
          failed = true;
        }
        ready_until = now + 2500ms;
        return true;
      }
      auto &receipt = history[seq % history.size()];
      if (status != 2 || !seq || receipt.sequence != seq || frame != receipt.frame || now < receipt.time || now - receipt.time > 500ms) {
        return false;
      }
      receipt.sequence = 0;  // Account for a given submission once, including duplicate feedback on a retry.
      const auto elapsed = now - receipt.time;
      const auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
      // A normal video frame often replaces a patch before its ACK crosses the network.
      // Count that draw, but never let it advance or reactivate an unrelated video base.
      if (frame != base || !sent || failed || now < cooldown || network_feedback_t::newer(seq, sent) || !network_feedback_t::newer(seq, acknowledged)) {
        ++stats.retired;
        stats.retired_us += elapsed_us;
        return true;
      }
      acknowledged = seq;
      drawn = true;
      progress = now;
      ready_until = now + 2500ms;
      ++stats.applied;
      stats.ack_us += elapsed_us;
      // The ACK includes the return trip. A persistently late compositor should get
      // ordinary video instead of accumulating work on the phone's UI thread.
      if (now - last_draw > 100ms) {
        slow_draws = 0;
      }
      last_draw = now;
      if (warmup) {
        --warmup;
      } else {
        // A round trip includes transport jitter and the wait for a compositor callback.
        // A healthy renderer can absorb one short ACK variation, never a stalled submission.
        const auto target = receipt.rtt + draw_budget;
        const bool late = elapsed > target;
        const bool timely = late && now < timely_until && elapsed <= std::min(45ms, target + 8ms);
        stats.timely += timely;
        slow_draws = late && !timely ? slow_draws + 1 : 0;
      }
      if (slow_draws >= 4) {
        // A renderer that just demonstrated sustained throughput can briefly drain
        // on video without renegotiating its surface. Never extend a repeated stall.
        if (now < paced_until && elapsed <= 45ms && now - video_only_until >= 1500ms) {
          video_only_until = now + 2 * draw_budget;
          slow_draws = 0;
          ++stats.pauses;
          return true;
        }
        ++stats.slow;
        failed = true;
        cooldown = now + 3s;
      }
      return true;
    }

    /**
     * @brief Use the phone's recent control measurement when the host's ACK interval understates network time.
     *
     * @param hundredths Round-trip time in hundredths of a millisecond.
     * @param now Local receipt time.
     */
    void observe_rtt(std::uint32_t hundredths, clock::time_point now) {
      if (hundredths && hundredths <= 6000) {
        std::lock_guard lock(mutex);
        client_rtt = std::chrono::milliseconds((hundredths + 50) / 100);
        client_sample = now;
      }
    }

    /**
     * @brief Learn typical transported non-key picture size without encoding a second version of the frame.
     *
     * @param bytes Padded video cost in bytes, or zero to skip the sample.
     * @param protect Whether recent loss warrants fragment protection.
     * @param congested Whether to limit optional traffic.
     * @param now Current sender time.
     * @param omitted Tail padding excluded from the transmitted frame.
     */
    void observe_video(std::uint64_t bytes, bool protect, bool congested, clock::time_point now, std::uint64_t omitted = 0) {
      using namespace std::chrono_literals;
      std::lock_guard lock(mutex);
      stats.padding_saved += omitted;
      if (protocol >= 3) {
        // Compare a new drawing against what the compact video actually sent.
        bytes -= std::min(bytes, omitted);
      }
      if (bytes) {
        const auto sample = static_cast<unsigned>(std::min<std::uint64_t>(bytes, 65536));
        video_cost = video_cost ? (7 * video_cost + sample + 4) / 8 : sample;
      }
      if (protect) {
        protect_until = now + 2s;
      }
      if (congested) {
        busy_until = now + 1s;
      }
    }

    /**
     * @brief Reduce the optional work on a slow UI and protect fragmented updates during loss.
     *
     * @param sample Validated rendering statistics.
     * @param now Local receipt time.
     */
    void observe_renderer(const renderer_sample_t &sample, clock::time_point now) {
      using namespace std::chrono_literals;
      std::lock_guard lock(mutex);
      // The phone's ENet throttle applies to its return path. It still calls
      // for parity, but does not prove that the display fell behind.
      const auto inserted = stats.interleaved - last_mixed;
      const bool mixed = inserted != 0;
      const bool only_mixed = inserted == stats.snapshots - last_snapshots;
      last_mixed = stats.interleaved;
      last_snapshots = stats.snapshots;
      const auto video_wait = mixed && sample.video_count ? std::min(std::chrono::microseconds(sample.video_mean_us), std::chrono::duration_cast<std::chrono::microseconds>(draw_budget) / 2) : 0us;
      const auto mean = std::chrono::microseconds(sample.patch_mean_us);
      const auto tail = std::chrono::microseconds(sample.patch_p95_us);
      bool paced = false;
      if (protocol == 4 && (sample.received >= 4 || sample.resets)) {
        // Callback latency can include several overlapping presentation intervals.
        // Count real commits as well. Two submissions may straddle a report boundary.
        const bool drained = sample.timed && sample.window_ms >= 500 && sample.window_ms <= 1500 &&
                             !sample.resets && sample.committed >= 4 && sample.superseded <= sample.received / 8 &&
                             sample.received <= sample.committed + sample.superseded + 2 && sample.committed <= sample.received + 2 &&
                             sample.drawn + 2 >= sample.committed && mean > 0us && tail > 0us;
        // A busy but stable surface presents at least three frames per two draw
        // budgets without a growing queue. Allow a single extra display interval.
        paced = drained && sample.committed * draw_budget * 2 >= 3ms * sample.window_ms &&
                mean <= draw_budget + 4ms && tail <= draw_budget + 8ms;
        paced_until = paced ? now + 1500ms : clock::time_point {};
        const bool timely = paced || (drained && mean <= draw_budget && tail <= draw_budget + 4ms);
        timely_until = timely ? now + 1500ms : clock::time_point {};
      }
      const bool smooth = sample.video_count && sample.video_p95_us && std::chrono::microseconds(sample.video_p95_us) <= draw_budget;
      const bool stalled = mixed && sample.committed && std::max(mean, tail) > 45ms;
      const bool backlog = sample.committed + 1 < sample.received || sample.superseded > 1;
      const bool accounted = inserted >= 4 && inserted + 1 >= sample.received && inserted <= sample.received + 1 &&
                             sample.committed >= 4 && sample.drawn + 1 >= sample.received && !backlog;
      // Only credit time the phone spent with a finished drawing waiting
      // for this exact video picture. Keep the raw tail and pressure limits.
      const auto work = std::chrono::microseconds(sample.work_mean_us);
      const bool measured = protocol >= 3 && sample.timed && only_mixed && accounted && !stalled && sample.work_mean_us && sample.work_p95_us &&
                            sample.committed <= sample.received + 1 && sample.video_count + 1 >= sample.received &&
                            work < mean && work <= draw_budget && std::chrono::microseconds(sample.work_p95_us) <= draw_budget;
      const auto base_wait = measured ? std::min({mean - work, video_wait / 2, 4000us}) : 0us;
      const bool late = mean > draw_budget || tail > draw_budget + video_wait;
      // A report can end with one drawing waiting for its video base. Pause
      // immediately, but let the very next full report prove that it drained.
      // Neither a missing report nor a later heartbeat can release a stall.
      const bool clean = smooth && sample.video_mean_us && !sample.resets && !sample.superseded &&
                         sample.window_ms >= 500 && sample.window_ms <= 1500 && mean <= draw_budget + std::max(2000us, base_wait);
      if (recheck) {
        const bool next = sample.sequence == recheck->sequence && now - recheck->since >= 500ms && now - recheck->since <= 1500ms;
        const bool drained = !mixed && sample.received <= 1 && sample.committed == sample.received + recheck->pending;
        if (clean && next && drained && tail <= draw_budget + 2ms) {
          defer_mixing = recheck->since + 1500ms;
          ++stats.rechecks;
          stats.verified += recheck->measured;
        }
        recheck.reset();
      }
      if (sample.resets || stalled || (sample.received >= 4 && (backlog || late))) {
        if (clean && accounted && !stalled && mean > draw_budget && tail <= draw_budget + video_wait && now >= defer_mixing && now >= busy_until) {
          recheck = recheck_t {now, sample.sequence + 1, sample.received > sample.committed, mean > draw_budget + 2ms};
        }
        defer_mixing = now + 5s;
      }
      if (smooth) {
        smooth_until = now + 1500ms;
      } else {
        smooth_until = {};
      }
      if (sample.throttle < 32) {
        protect_until = now + 2s;
      }
      if ((sample.committed >= 4 && late && !paced) || (sample.received >= 8 && sample.superseded > sample.received / 2)) {
        busy_until = now + 1500ms;
      }
    }

    /**
     * @brief Require a fresh READY for the actual output after an SDR/HDR transition.
     *
     * @param enabled Whether the active stream carries HDR10.
     */
    void set_hdr(bool enabled) {
      std::lock_guard lock(mutex);
      if (hdr != enabled) {
        retire_locked();
        hdr = enabled;
      }
    }

    /** @brief Stop retransmission when the encoder or its capture device is replaced. Retain the session serial. */
    void retire() {
      std::lock_guard lock(mutex);
      retire_locked();
    }

    /**
     * @brief Supply a confirmed reference and byte estimate without waiting for a newer acknowledgment.
     *
     * @param now Capture time for the next decision.
     * @param update Optional request to populate with the format, reference and budget.
     * @return Local update mode permitted for this capture.
     */
    update_t::mode_e prepare(clock::time_point now, update_t *update = nullptr) {
      std::lock_guard lock(mutex);
      const bool active = available(now) && now >= video_only_until;
      if (update) {
        update->color = color();
        update->adaptive = active && protocol >= 2;
        update->patterns = active && protocol >= 3;
        update->interleaved = update->patterns && !base && now < smooth_until && now >= defer_mixing && now >= busy_until;
        update->pattern_count = 0;
        update->changed_pixels = update->bitmap_pixels = 0;
        update->background = 0;
        update->serial = next_serial();
        update->reference = base && drawn && update->serial - acknowledged <= update_t::history ? acknowledged : 0;
        update->budget = allowance(now);
      }
      if (!active) {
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
      const bool eligible = !lost && !recovery && frame && (!base || (base == frame && !latest.interleaved));
      if (eligible && base && change == video::change_e::unchanged) {
        return decision_e::hold;
      }
      // Both a replacement drawing and a return to video discard the queued snapshot.
      cancel_pending();
      if (eligible) {
        if (update.mode == (base ? update_t::mode_e::extend : update_t::mode_e::start) && available(now) && admit(update, change, now)) {
          oversize = 0;
          if (!base || acknowledged == sequence) {
            progress = now;
          }
          if (!base) {
            base = frame;
            drawn = false;
            acknowledged = sequence;
            sent = 0;
          } else if (sequence != sent) {
            ++stats.coalesced;
          }
          sequence = next_serial();
          latest = update;
          boost::endian::store_big_u32(latest.data.data() + 4, sequence);
          boost::endian::store_big_u32(latest.data.data() + 8, base);
          queued = now;
          attempts = 0;
          requested = false;
          missing = 0;
          return decision_e::patch;
        }
        // Avoid repeated extraction and compression on an entropy-heavy video inset.
        // Normal video stays at full cadence, with brief probes for a return to desktop work.
        if (protocol < 2 && change == video::change_e::local && update.mode != update_t::mode_e::off && (!update.size || update.size > limit) && ++oversize >= 4) {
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
      if (update.changed_pixels && !recovery && update.mode != update_t::mode_e::off) {
        stats.video_pixels += update.changed_pixels;
        ++stats.compared_video;
        if (!update.size) {
          if (update.refining) {
            ++stats.refining;
          } else if (update.bitmap_pixels > update_t::max_pixels) {
            ++stats.atlas_full;
          } else {
            ++stats.no_fit;
          }
        }
      }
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
      std::unique_lock lock(mutex);
      if (!available(now)) {
        return false;
      }
      if (!base || sequence == acknowledged || attempts >= 3 || now < queued) {
        return true;
      }
      const auto rtt = std::chrono::milliseconds(std::min(60u, rtt_ms));
      const auto retry = std::clamp(rtt, 5ms, 30ms) + 12ms;
      if (attempts && !missing && now - last_send < retry) {
        return true;
      }
      const auto selective = missing;
      const auto parts = layout;
      const auto wire = latest.adaptive ? parts.wire(selective) : latest.size + overhead;
      if (attempts && credit && !credit->repair(now, wire)) {
        return true;
      }
      const bool repeat = attempts++ != 0;
      missing = 0;
      if (!repeat) {
        stats.queued_us += std::chrono::duration_cast<std::chrono::microseconds>(now - queued).count();
        ++stats.snapshots;
        stats.patterned += latest.pattern_count != 0;
        stats.foreground += latest.background != 0;
        stats.interleaved += latest.interleaved;
        stats.patch_pixels += latest.changed_pixels;
        if (!last_send.time_since_epoch().count() || now - last_send > 500ms) {
          warmup = 4;
          // A new run needs a chance to produce its first one-second timing report.
          if (protocol == 4) {
            timely_until = now + 1200ms;
          }
        }
        const auto network = now - client_sample < 2s ? std::max(client_rtt, rtt) : rtt;
        history[sequence % history.size()] = {sequence, base, queued, network};
        deadline = std::max(45ms, rtt + 30ms);
      }
      sent = sequence;
      reserved = 0;  // The control thread owns this transmission even while the mutex is released.
      last_send = now;
      // The encoder may publish the next snapshot while ENet encrypts and queues this one.
      // A failed, already superseded transmission must not invalidate the new snapshot.
      const auto snapshot = latest;
      const auto serial = sequence;
      lock.unlock();
      unsigned packets = 0, bytes = 0;
      const auto enqueue = [&](std::string_view payload) {
        if (!send(payload)) {
          return false;
        }
        ++packets;
        bytes += static_cast<unsigned>(payload.size()) + envelope;
        return true;
      };
      const auto success = snapshot.adaptive ? parts.each(snapshot, selective, enqueue) :
                                               enqueue({reinterpret_cast<const char *>(snapshot.data.data()), snapshot.size});
      lock.lock();
      stats.packets += packets;
      stats.bytes += bytes;
      stats.retries += repeat ? packets : 0;
      stats.repairs += selective ? packets : 0;
      stats.parity += success && snapshot.adaptive && !selective && parts.parity;
      if (!success) {
        ++stats.rejected;
        failed |= base && sequence == serial;
      }
      return success;
    }

    /**
     * @brief Snapshot session counters without touching the video packet counters.
     *
     * @return A consistent copy of the accumulated channel statistics.
     */
    counters_t counters() {
      std::lock_guard lock(mutex);
      return stats;
    }

  private:
    /** @brief Select the command encoding while holding the channel lock. */
    update_t::color_e color() const {
      using color_t = update_t::color_e;
      return protocol < 4 ? color_t::legacy : hdr ? color_t::hdr :
                                                    color_t::sdr;
    }

    /** @brief Release queued work and the old video reference without changing the connection protocol. */
    void retire_locked() {
      cancel_pending();
      base = 0;
      ready_until = {};
      timely_until = paced_until = video_only_until = {};
      smooth_until = {};
      recheck.reset();
      last_mixed = stats.interleaved;
      last_snapshots = stats.snapshots;
      failed = false;
      slow_draws = oversize = 0;
    }

    /** @brief Zero is reserved for READY, including at wraparound. */
    std::uint32_t next_serial() const {
      return sequence == UINT32_MAX ? 1 : sequence + 1;
    }

    /** @brief Compare against recent video cost and keep within the negotiated per-frame wire share. */
    unsigned allowance(clock::time_point now) const {
      const auto bytes = video_cost ? std::min(video_cost, frame_budget) : frame_budget;
      return now < busy_until ? bytes / 2 : bytes;
    }

    /** @brief Charge only the snapshot waiting for its first send. Retries are charged separately. */
    bool reserve(clock::time_point now, unsigned bytes) {
      if (!credit) {
        return true;
      }
      if (!credit->repair(now, bytes)) {
        ++stats.credit_denied;
        return false;
      }
      reserved = bytes;
      return true;
    }

    /** @brief Release unused credit before replacing the mailbox contents, under the channel mutex. */
    void cancel_pending() {
      if (reserved) {
        credit->refund(reserved);
        reserved = 0;
      }
    }

    /** @brief Reserve the complete transmission before suppressing video. Never send half a budget. */
    bool admit(const update_t &update, video::change_e change, clock::time_point now) {
      if (protocol >= 2) {
        if (update.color != color() || !update.adaptive || update.patterns != (protocol >= 3) || (change != video::change_e::local && change != video::change_e::full) || update.serial != next_serial()) {
          return false;
        }
        if (protocol == 4 && (boost::endian::load_big_u32(update.data.data()) != 4 || bool(update.data[19] & update_t::hdr_flag) != hdr)) {
          return false;
        }
        layout = local_update_fragments_t::plan(update.size, limit, now < protect_until);
        if (!layout.count || (update.interleaved && (protocol < 3 || base || layout.count != 1 || now >= smooth_until || now < defer_mixing || now < busy_until))) {
          return false;
        }
        const auto cost = layout.wire();
        if (cost >= allowance(now)) {
          ++stats.costly;
          return false;
        }
        if (!reserve(now, cost)) {
          return false;
        }
        stats.broad += change == video::change_e::full;
        stats.beyond_legacy += update.changed_tiles > update_t::max_tiles;
        stats.referenced += boost::endian::load_big_u32(update.data.data() + 20) != 0;
        return true;
      }
      return !update.adaptive && change == video::change_e::local && update.size >= update_t::header && update.size <= limit &&
             reserve(now, update.size + overhead);
    }

    /** @brief A stream of unacknowledged changes cannot postpone recovery indefinitely. */
    bool available(clock::time_point now) const {
      return !failed && now >= cooldown && now < ready_until && limit >= (protocol >= 2 ? update_t::adaptive_header : update_t::header) &&
             (!base || acknowledged == sequence || now - progress < deadline);
    }

    /** @brief Only actually transmitted serials may advance the renderer watermark. */
    struct receipt_t {
      std::uint32_t sequence = 0;  ///< Sent snapshot serial.
      std::uint32_t frame = 0;  ///< Video base that must match this specific report.
      clock::time_point time {};  ///< First submission, retained across retries.
      std::chrono::milliseconds rtt {};  ///< Recent network round-trip estimate at submission.
    };

    /** @brief A slight mean overrun may be cleared only by the next complete renderer report. */
    struct recheck_t {
      clock::time_point since;  ///< Arrival of the report that stopped mixing.
      std::uint32_t sequence;  ///< Next expected report, including wraparound.
      bool pending;  ///< One submission may have crossed the reporting boundary.
      bool measured;  ///< The first report needed the confirmed base wait for early recovery.
    };

    std::array<receipt_t, 64> history {};  ///< Keep recently retired metadata only, never their pixel contents.
    std::chrono::milliseconds deadline {45}, draw_budget {};  ///< Maximum stall and normal compositor allowance.
    std::chrono::milliseconds client_rtt {};  ///< Network component of a phone draw acknowledgment.
    clock::time_point client_sample {}, last_draw {};  ///< Freshness of latency and renderer progress.
    clock::time_point timely_until {};  ///< Expiration of the v4 renderer timing sample.
    clock::time_point paced_until {};  ///< Expiration of sustained draw throughput evidence.
    unsigned warmup = 0;  ///< Do not treat the first few compositor starts as sustained slow drawing.
    unsigned slow_draws = 0;  ///< Successive acknowledgments exceeding two display intervals plus jitter.
    unsigned oversize = 0;  ///< Recent candidates too large for an independent overlay.
    clock::time_point video_only_until {};  ///< Bounded pause for legacy high entropy or transient compositor pressure.
    std::mutex mutex;  ///< Serializes renderer reports with the two producers of transport work.
    const std::uint32_t width, height;  ///< Expected visible dimensions.
    video_budget_t *const credit;  ///< Session-owned transport credit, when automatic protection is enabled.
    unsigned reserved = 0;  ///< Unsent first transmission, including all fragments and parity.
    unsigned protocol = 0;  ///< Renderer version selected by the first valid READY.
    bool hdr = false;  ///< Actual stream transfer, independent of 10-bit SDR and launch intent.
    unsigned frame_budget = 0, video_cost = 0;  ///< Negotiated wire cap and moving average of non-key pictures.
    clock::time_point protect_until {}, busy_until {};  ///< Fresh loss reports and pressure on the renderer or link.
    clock::time_point smooth_until {}, defer_mixing {};  ///< Recent healthy video timing and compositor backoff.
    std::uint64_t last_mixed = 0;  ///< Intervening drawings already accounted for at the previous phone report.
    std::uint64_t last_snapshots = 0;  ///< Exclude windows which also carried continuous drawing sequences.
    std::optional<recheck_t> recheck;  ///< A timed follow-up never extends the normal backoff.
    local_update_fragments_t layout;  ///< Immutable split for the currently published snapshot.
    unsigned missing = 0;  ///< Pending selective retransmission mask for the latest drawing.
    bool requested = false, drawn = false;  ///< One request per serial and actual render progress on this base.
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
