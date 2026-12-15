/**
 * @file src/stream_diagnostics.cpp
 * @brief Rolling measurements for stream diagnostics.
 */

// standard includes
#include <algorithm>
#include <array>
#include <deque>
#include <limits>
#include <mutex>
#include <vector>

// lib includes
#include <boost/endian/conversion.hpp>
#include <nlohmann/json.hpp>

// local includes
#include "live_modules.h"
#include "logging.h"
#include "stream_diagnostics.h"

namespace stream::diagnostics {
  using namespace std::chrono_literals;

  namespace {
    constexpr auto window_duration = 5000ms;  ///< Width of each monotonic time window.
    constexpr auto window_count = 720;  ///< Number of windows retained per session (one hour).
    constexpr auto recent_session_count = 4;  ///< Maximum number of ended sessions retained.

    /** @brief One Moonlight display-side measurement. Rolling intervals can overlap. */
    struct telemetry_t {
      static constexpr auto unknown = std::numeric_limits<std::uint32_t>::max();  ///< Unavailable measurement on the wire.
      std::array<std::uint32_t, 14> fields {};  ///< Decoded v1 words in protocol order.
      clock::time_point received {};  ///< Arrival on the host's monotonic timeline.

      /** @brief Reject malformed layouts and inconsistent frame counts before advancing the sequence. */
      bool decode(std::string_view payload) {
        if (payload.size() != fields.size() * 4) {
          return false;
        }
        for (size_t i = 0; i < fields.size(); ++i) {
          fields[i] = boost::endian::load_big_u32(reinterpret_cast<const unsigned char *>(payload.data()) + i * 4);
        }
        return fields[0] == 1 && fields[2] != 0 && fields[2] != unknown &&
               (fields[3] == unknown || fields[4] == unknown || fields[3] <= fields[4]) &&
               (fields[12] == unknown || fields[12] <= 10000);
      }

      /** @brief Preserve unavailable fields as null, including an unknown sample age. */
      nlohmann::json json(std::int64_t received_ms) const {
        const auto value = [&](size_t index, bool scaled = false) -> nlohmann::json {
          if (fields[index] == unknown) {
            return nullptr;
          }
          if (scaled) {
            return fields[index] / 100.0;
          }
          return fields[index];
        };
        return {
          {"received_unix_ms", received_ms},
          {"seq", fields[1]},
          {"window_ms", fields[2]},
          {"lost_frames", value(3)},
          {"total_frames", value(4)},
          {"received_fps", value(5, true)},
          {"rendered_fps", value(6, true)},
          {"decode_ms", value(7, true)},
          {"rtt_ms", value(8, true)},
          {"jitter_ms", value(9, true)},
          {"max_consecutive_lost", value(10)},
          {"max_render_gap_ms", value(11)},
          {"loss_percent", value(12, true)},
          {"sample_age_ms", value(13)}
        };
      }
    };

    // Millisecond upper bounds. Finer buckets cover the usual per-frame delays.
    constexpr auto latency_bounds_ms = std::to_array<int>({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 25, 30, 40, 50, 65, 80, 100, 125, 160, 200, 250, 320, 400, 500, 640, 800, 1000, 1500, 2000, 3000, 5000, 10000, 20000, 60000});  ///< Per-window histogram bounds for estimating the 95th percentile.

    /**
     * @brief Convert a wall time to milliseconds since the Unix epoch.
     * @param time Wall-clock timestamp.
     * @return Unix timestamp in milliseconds.
     */
    auto unix_ms(std::chrono::system_clock::time_point time) {
      return std::chrono::floor<std::chrono::milliseconds>(time).time_since_epoch().count();
    }

    /**
     * @brief Fixed-memory latency distribution and the frame that set its maximum.
     */
    struct latency_t {
      std::array<std::uint32_t, latency_bounds_ms.size() + 1> histogram {};  ///< Sample count per duration bucket.
      std::uint32_t samples = 0;  ///< Total valid measurements.
      std::uint32_t max_frame_index = 0;  ///< Video frame index for the maximum.
      clock::duration max = {};  ///< Longest observed duration.
      clock::time_point max_at = {};  ///< End time of the longest measurement.

      /**
       * @brief Add a duration when both endpoints are available and ordered.
       * @param frame_index Video frame whose duration was measured.
       * @param begin First endpoint of the measurement, when available.
       * @param end Last endpoint of the measurement.
       */
      void record(std::uint32_t frame_index, std::optional<clock::time_point> begin, clock::time_point end) {
        if (!begin || end < *begin) {
          return;
        }

        const auto elapsed = end - *begin;
        const auto ms = std::chrono::duration<double, std::milli>(elapsed).count();
        const auto bucket = std::ranges::lower_bound(latency_bounds_ms, ms) - latency_bounds_ms.begin();
        ++histogram[bucket];

        if (++samples == 1 || elapsed > max) {
          max = elapsed;
          max_frame_index = frame_index;
          max_at = end;
        }
      }

      /**
       * @brief Compute a bucket-based estimate of p95, bounded by the observed maximum.
       * @param max_ms Exact maximum expressed in milliseconds.
       * @return Upper bound for the 95th percentile bucket.
       */
      double p95(double max_ms) const {
        // The nearest-rank percentile is the first bucket reaching ceil(0.95 * samples).
        const auto rank = samples - samples / 20;
        std::uint32_t count = 0;
        for (std::size_t i = 0; i < latency_bounds_ms.size(); ++i) {
          count += histogram[i];
          if (count >= rank) {
            return std::min(max_ms, static_cast<double>(latency_bounds_ms[i]));
          }
        }
        return max_ms;
      }
    };

    /** @brief Keep decoded counters in the ring and build the JSON tree only when requested. */
    struct repair_report_t {
      std::array<std::uint32_t, 8> words;  ///< Network words converted to native endian.
      std::int64_t received_ms;  ///< Host reception time in Unix milliseconds.

      /** @brief Preserve the telemetry schema, including the unknown gap sentinel. */
      nlohmann::json json() const {
        return {
          {"seq", words[1]},
          {"received_unix_ms", received_ms},
          {"fec_timeouts", words[2]},
          {"gap_timeouts", words[3]},
          {"buffer_rejects", words[4]},
          {"requested", words[5]},
          {"completed_after_request", words[6]},
          {"max_receive_gap_ms", words[7] == telemetry_t::unknown ? nlohmann::json(nullptr) : nlohmann::json(words[7])}
        };
      }
    };

    /**
     * @brief Measurements and counters for one session time window.
     */
    struct window_t {
      std::vector<telemetry_t> client_samples;  ///< Bounded per-second reports, grouped by receipt time.
      std::optional<repair_report_t> repair_status;  ///< Last cumulative Android repair sample in this window.
      bool mixed = false;  ///< Exclude transition windows from algorithm comparisons.
      std::uint32_t priority_frames = 0;  ///< IDR and recovery frames.
      std::uint32_t boosted_frames = 0;  ///< Priority frames with more parity than ordinary frames.
      std::uint32_t priority_pct = 0;  ///< Sum of requested priority FEC percentages.
      std::array<std::uint32_t, 4> levels {};  ///< Frame counts by selected pacing strength.
      std::uint32_t paced_frames = 0;  ///< Frames with at least one optional wait.
      pacing_sample_t totals {};  ///< Per-window sum of budgets, waits and batch counters.
      latency_t waits;  ///< Per-frame optional wait distribution, including zero waits.
      std::int64_t index = -1;  ///< Monotonic window number since session start, or -1 for an unused slot.
      latency_t capture_to_encode;  ///< Fresh capture to encoder output.
      latency_t encode_to_dequeue;  ///< Encoder output to sender dequeue.
      latency_t dequeue_to_send;  ///< Sender dequeue to last packet send attempt, including pacing.
      std::uint32_t encoded_frames = 0;  ///< Encoder outputs including repeats.
      std::uint32_t encode_failed_frames = 0;  ///< Encoder calls that returned failure.
      std::uint32_t dequeued_frames = 0;  ///< Frames popped by the sender.
      std::uint32_t queue_dropped_frames = 0;  ///< Frames evicted when the shared video queue overflowed.
      std::uint32_t send_completed_frames = 0;  ///< Frames whose last packet send was attempted.
      std::uint32_t send_failed_frames = 0;  ///< Frames with at least one locally visible send failure.
      std::uint32_t keyframes = 0;  ///< Keyframes output by the encoder.
      std::uint32_t idr_requests = 0;  ///< Requests for a new keyframe from the client.
      std::uint32_t ref_invalidations = 0;  ///< Reference frame invalidation requests from the client.
      std::uint32_t client_fec_reported_blocks = 0;  ///< Distinct FEC blocks explicitly reported by the client.
      std::uint64_t client_fec_missing_data_packets = 0;  ///< Sum of missing data reported for these blocks.
      std::uint32_t client_fec_insufficient_shard_blocks = 0;  ///< Reported blocks with insufficient data and parity on receipt.
      std::uint32_t control_rtt_samples = 0;  ///< Samples of ENet's control round-trip estimate.
      std::uint64_t control_rtt_total_ms = 0;  ///< Sum of sampled round-trip estimates.
      std::uint32_t control_rtt_max_ms = 0;  ///< Highest sampled round-trip estimate.
    };

    std::mutex sessions_mutex;  ///< Synchronizes access to the active and ended session lists.
    std::uint64_t next_session_id = 1;  ///< Process-local identifier for the next session.
    std::vector<std::shared_ptr<session_t>> active_sessions;  ///< Diagnostics for live sessions.
    std::deque<std::shared_ptr<session_t>> recent_sessions;  ///< Diagnostics retained from ended sessions.
  }  // namespace

  /**
   * @brief Window storage and time base for one diagnostic session.
   */
  struct session_t::state_t {
    const std::uint64_t id;  ///< Process-local identifier.
    const int width;  ///< Negotiated width in pixels.
    const int height;  ///< Negotiated height in pixels.
    const double fps;  ///< Negotiated frames per second.
    const clock::time_point started;  ///< Monotonic start time.
    const std::chrono::system_clock::time_point started_utc;  ///< Wall time corresponding to @p started.
    std::mutex mutex;  ///< Protects the rolling windows and end time.
    std::optional<clock::time_point> ended;  ///< End time for the live stream.
    std::int64_t newest = -1;  ///< Highest window index recorded, for rejecting outdated events.
    std::int64_t last_sender_window = -1;  ///< Most recent window with a pacing sample.
    std::optional<std::uint32_t> last_client_seq;  ///< Last accepted sequence for this connection only.
    std::optional<std::uint32_t> last_repair_seq;  ///< Independent sequence for the second telemetry stream.
    std::optional<clock::time_point> last_repair_time;  ///< Rate limit diagnostic logging.
    std::array<std::unique_ptr<window_t>, window_count> windows {};  ///< Allocate only populated five-second windows.

    /**
     * @brief Look up an existing window without materializing gaps or stale ring entries.
     *
     * @param index Absolute session window index.
     * @return A retained window, or null if the slot is empty or has been reused.
     */
    const window_t *find(std::int64_t index) const {
      const auto &slot = windows[index % window_count];
      return slot && slot->index == index ? slot.get() : nullptr;
    }

    /**
     * @brief Initialize the identity, negotiated video settings, and UTC time base.
     * @param id Process-local session identifier.
     * @param width Negotiated width in pixels.
     * @param height Negotiated height in pixels.
     * @param fps Negotiated frames per second.
     * @param started Monotonic start time.
     * @param started_utc UTC start time.
     */
    state_t(std::uint64_t id, int width, int height, double fps, clock::time_point started, std::chrono::system_clock::time_point started_utc):
        id {id},
        width {width},
        height {height},
        fps {fps},
        started {started},
        started_utc {started_utc} {}

    /**
     * @brief Find or initialize an event's window under the session lock.
     * @param when Monotonic time of the event.
     * @param allow_ended Whether this event can still occur after the session ends.
     * @return Writable window, or null if closed or outside the retained history.
     */
    window_t *window_at(clock::time_point when, bool allow_ended = false) {
      if ((ended && !allow_ended) || when < started) {
        return nullptr;
      }

      const auto index = static_cast<std::int64_t>((when - started) / window_duration);
      if (index <= newest - window_count) {
        return nullptr;
      }

      newest = std::max(newest, index);
      auto &slot = windows[index % window_count];
      if (!slot) {
        slot = std::make_unique<window_t>();
      } else if (slot->index != index) {
        *slot = {};
      }
      slot->index = index;
      return slot.get();
    }

    /**
     * @brief Project a monotonic point onto the host's UTC clock at session start.
     * @param time Monotonic time to map to wall time.
     * @return Unix timestamp in milliseconds.
     */
    auto to_unix_ms(clock::time_point time) const {
      return unix_ms(started_utc + std::chrono::duration_cast<std::chrono::system_clock::duration>(time - started));
    }

    /**
     * @brief Serialize a timing distribution and its worst frame.
     * @param latency Distribution to serialize.
     * @return Sample count, approximate p95, maximum, and the maximum's frame and host UTC time.
     */
    nlohmann::json latency_json(const latency_t &latency) const {
      const auto max_ms = std::chrono::duration<double, std::milli>(latency.max).count();
      return {
        {"samples", latency.samples},
        {"p95_ms", latency.samples ? nlohmann::json(latency.p95(max_ms)) : nlohmann::json(nullptr)},
        {"max_ms", latency.samples ? nlohmann::json(max_ms) : nlohmann::json(nullptr)},
        {"max_frame_index", latency.samples ? nlohmann::json(latency.max_frame_index) : nlohmann::json(nullptr)},
        {"max_at_unix_ms", latency.samples ? nlohmann::json(to_unix_ms(latency.max_at)) : nlohmann::json(nullptr)},
      };
    }

    /**
     * @brief Serialize a single copied diagnostic window.
     * @param window Window to serialize.
     * @return Timestamp boundaries, counters, and timing distributions for the window.
     */
    nlohmann::json window_json(const window_t &window) const {
      const auto start = started + window.index * window_duration;
      auto client_samples = nlohmann::json::array();
      for (const auto &sample : window.client_samples) {
        client_samples.push_back(sample.json(to_unix_ms(sample.received)));
      }
      const auto &modules = window.totals.modules;
      const auto &protection = window.totals.protection;
      const auto average = [](double sum, unsigned count) {
        return count ? nlohmann::json(sum / count) : nlohmann::json(nullptr);
      };
      auto metrics = nlohmann::json::object();
      if (modules && !window.mixed) {
        const auto unknown = std::numeric_limits<double>::quiet_NaN();
        const std::array<double, 9> inputs {
          double(window.send_completed_frames),
          double(window.send_failed_frames),
          double(window.queue_dropped_frames),
          double(window.client_fec_reported_blocks),
          window.client_fec_reported_blocks ? double(window.client_fec_missing_data_packets) : unknown,
          window.client_fec_reported_blocks ? double(window.client_fec_insufficient_shard_blocks) : unknown,
          std::chrono::duration<double, std::milli>(window.totals.waited).count(),
          double(window.paced_frames),
          double(window.totals.skipped)
        };
        for (const auto &[name, formula] : modules->metrics) {
          const auto value = formula.run(inputs);
          metrics[name] = value ? nlohmann::json(*value) : nlohmann::json(nullptr);
        }
      }
      return {
        {"module_version", modules ? nlohmann::json(modules->version) : nlohmann::json(nullptr)},
        {"client_samples", std::move(client_samples)},
        {"client_repair", window.repair_status ? window.repair_status->json() : nlohmann::json(nullptr)},
        {"mixed_versions", window.mixed},
        {"pacing_enabled", modules && modules->budget.has_value()},
        {"network", {
                      {"busy", average(protection.busy, window.waits.samples)},
                      {"load", average(protection.load, window.waits.samples)},
                      {"strength", average(protection.strength, window.waits.samples)},
                      {"ordinary_pct", average(protection.percentage - window.priority_pct, window.waits.samples - window.priority_frames)},
                      {"priority_pct", average(window.priority_pct, window.priority_frames)},
                      {"priority_frames", window.priority_frames},
                      {"boosted_frames", window.boosted_frames},
                      {"parity_packets", protection.parity},
                      {"static_parity_packets", protection.baseline},
                    }},
        {"metrics", std::move(metrics)},
        {"start_unix_ms", to_unix_ms(start)},
        {"end_unix_ms", to_unix_ms(start + window_duration)},
        {"encoded_frames", window.encoded_frames},
        {"encode_failed_frames", window.encode_failed_frames},
        {"dequeued_frames", window.dequeued_frames},
        {"queue_dropped_frames", window.queue_dropped_frames},
        {"send_completed_frames", window.send_completed_frames},
        {"send_failed_frames", window.send_failed_frames},
        {"pacing", {
                     {"level_frames", window.levels},
                     {"waited_frames", window.paced_frames},
                     {"batches", window.totals.batches},
                     {"sleeps", window.totals.sleeps},
                     {"queue_skips", window.totals.skipped},
                     {"avg_budget_ms", window.waits.samples ? nlohmann::json(window.totals.budget.count() / (1000.0 * window.waits.samples)) : nlohmann::json(nullptr)},
                     {"avg_wait_ms", window.waits.samples ? nlohmann::json(std::chrono::duration<double, std::milli>(window.totals.waited).count() / window.waits.samples) : nlohmann::json(nullptr)},
                     {"wait", latency_json(window.waits)},
                   }},
        {"keyframes", window.keyframes},
        {"idr_requests", window.idr_requests},
        {"ref_invalidations", window.ref_invalidations},
        {"client_fec_reported_blocks", window.client_fec_reported_blocks},
        {"client_fec_missing_data_packets", window.client_fec_reported_blocks ? nlohmann::json(window.client_fec_missing_data_packets) : nlohmann::json(nullptr)},
        {"client_fec_insufficient_shard_blocks", window.client_fec_reported_blocks ? nlohmann::json(window.client_fec_insufficient_shard_blocks) : nlohmann::json(nullptr)},
        {"control_rtt", {
                          {"samples", window.control_rtt_samples},
                          {"avg_ms", window.control_rtt_samples ? nlohmann::json(static_cast<double>(window.control_rtt_total_ms) / window.control_rtt_samples) : nlohmann::json(nullptr)},
                          {"max_ms", window.control_rtt_samples ? nlohmann::json(window.control_rtt_max_ms) : nlohmann::json(nullptr)},
                        }},
        {"capture_to_encode", latency_json(window.capture_to_encode)},
        {"encode_to_dequeue", latency_json(window.encode_to_dequeue)},
        {"dequeue_to_send", latency_json(window.dequeue_to_send)},
      };
    }
  };

  session_t::session_t(std::uint64_t id, int width, int height, double fps, clock::time_point started, std::chrono::system_clock::time_point started_utc):
      state {std::make_unique<state_t>(id, width, height, fps, started, started_utc)} {}

  session_t::~session_t() = default;

  void session_t::record_encoded(std::uint32_t frame_index, bool keyframe, std::optional<clock::time_point> captured, clock::time_point encoded) {
    std::lock_guard lock {state->mutex};
    if (auto *window = state->window_at(encoded)) {
      ++window->encoded_frames;
      window->keyframes += keyframe;
      window->capture_to_encode.record(frame_index, captured, encoded);
    }
  }

  void session_t::record_encode_failure(clock::time_point when) {
    std::lock_guard lock {state->mutex};
    if (auto *window = state->window_at(when)) {
      ++window->encode_failed_frames;
    }
  }

  void session_t::record_dequeued(std::uint32_t frame_index, std::optional<clock::time_point> encoded, clock::time_point dequeued) {
    std::lock_guard lock {state->mutex};
    if (auto *window = state->window_at(dequeued)) {
      ++window->dequeued_frames;
      window->encode_to_dequeue.record(frame_index, encoded, dequeued);
    }
  }

  void session_t::record_queue_drop(clock::time_point when) {
    std::lock_guard lock {state->mutex};
    if (auto *window = state->window_at(when, true)) {
      ++window->queue_dropped_frames;
    }
  }

  void session_t::record_send(std::uint32_t frame_index, clock::time_point dequeued, std::optional<clock::time_point> last_send, bool failed, clock::time_point when, std::optional<pacing_sample_t> pacing) {
    std::unique_lock lock {state->mutex};
    if (auto *window = state->window_at(last_send.value_or(when))) {
      window->send_failed_frames += failed;
      if (last_send) {
        ++window->send_completed_frames;
        window->dequeue_to_send.record(frame_index, dequeued, *last_send);
      }
      if (pacing && pacing->level < window->levels.size()) {
        if (window->waits.samples && window->totals.modules != pacing->modules) {
          window->mixed = true;
        }
        window->totals.modules = pacing->modules;
        const auto &applied = pacing->protection;
        auto &sum = window->totals.protection;
        sum.load += applied.load;
        sum.busy += applied.busy;
        sum.strength += applied.strength;
        sum.percentage += applied.percentage;
        sum.baseline += applied.baseline;
        sum.parity += applied.parity;
        window->priority_frames += applied.priority;
        window->boosted_frames += applied.boosted;
        window->priority_pct += applied.priority ? applied.percentage : 0;
        ++window->levels[pacing->level];
        window->paced_frames += pacing->sleeps != 0;
        window->totals.budget += pacing->budget;
        window->totals.waited += pacing->waited;
        window->totals.batches += pacing->batches;
        window->totals.sleeps += pacing->sleeps;
        window->totals.skipped += pacing->skipped;
        const auto end = last_send.value_or(when);
        window->waits.record(frame_index, end - pacing->waited, end);
        if (window->index > state->last_sender_window) {
          const auto previous = state->last_sender_window;
          state->last_sender_window = window->index;
          const auto *last = previous >= 0 ? state->find(previous) : nullptr;
          if (last && (!last->totals.modules || last->totals.modules->log)) {
            const auto completed = *last;
            lock.unlock();
            BOOST_LOG(info) << "Video pacing session=" << state->id << " " << state->window_json(completed).dump();
          }
        }
      }
    }
  }

  bool session_t::record_repair_status(std::string_view payload, clock::time_point when) {
    if (payload.size() != 32) {
      return false;
    }
    repair_report_t report {{}, state->to_unix_ms(when)};
    for (size_t i = 0; i < report.words.size(); ++i) {
      report.words[i] = boost::endian::load_big_u32(reinterpret_cast<const unsigned char *>(payload.data()) + i * 4);
    }
    if (report.words[0] != 1) {
      return false;
    }
    std::unique_lock lock {state->mutex};
    const auto seq = report.words[1];
    if (state->last_repair_seq) {
      const auto step = seq - *state->last_repair_seq;
      if (!step || step >= (std::uint32_t {1} << 31) || when - *state->last_repair_time < 100ms) {
        return false;
      }
    }
    auto *window = state->window_at(when);
    if (!window) {
      return false;
    }
    state->last_repair_seq = seq;
    state->last_repair_time = when;
    window->repair_status = report;
    lock.unlock();
    BOOST_LOG(info) << "Moonlight repair session=" << state->id << " " << report.json().dump();
    return true;
  }

  bool session_t::record_telemetry(std::string_view payload, clock::time_point when) {
    telemetry_t sample;
    if (!sample.decode(payload)) {
      return false;
    }
    sample.received = when;
    {
      std::lock_guard lock {state->mutex};
      if (state->last_client_seq) {
        const auto delta = sample.fields[1] - *state->last_client_seq;
        if (!delta || delta >= (std::uint32_t {1} << 31)) {
          return false;
        }
      }
      auto *window = state->window_at(when);
      if (!window || window->client_samples.size() >= 8) {
        return false;
      }
      window->client_samples.push_back(sample);
      state->last_client_seq = sample.fields[1];
    }
    // Keep reporting even when video stops and no send completion closes the window.
    BOOST_LOG(info) << "Moonlight telemetry session=" << state->id << " " << sample.json(state->to_unix_ms(when)).dump();
    return true;
  }

  void session_t::record_client_fec_block(std::uint16_t missing_data_packets, bool insufficient_shards, clock::time_point when) {
    std::lock_guard lock {state->mutex};
    if (auto *window = state->window_at(when)) {
      ++window->client_fec_reported_blocks;
      window->client_fec_missing_data_packets += missing_data_packets;
      window->client_fec_insufficient_shard_blocks += insufficient_shards;
    }
  }

  void session_t::record_idr_request(clock::time_point when) {
    std::lock_guard lock {state->mutex};
    if (auto *window = state->window_at(when)) {
      ++window->idr_requests;
    }
  }

  void session_t::record_ref_invalidation(clock::time_point when) {
    std::lock_guard lock {state->mutex};
    if (auto *window = state->window_at(when)) {
      ++window->ref_invalidations;
    }
  }

  void session_t::record_control_rtt(std::uint32_t milliseconds, clock::time_point when) {
    std::lock_guard lock {state->mutex};
    if (auto *window = state->window_at(when)) {
      ++window->control_rtt_samples;
      window->control_rtt_total_ms += milliseconds;
      window->control_rtt_max_ms = std::max(window->control_rtt_max_ms, milliseconds);
    }
  }

  void session_t::close(clock::time_point when) {
    std::lock_guard lock {state->mutex};
    if (!state->ended) {
      state->ended = when;
    }
  }

  nlohmann::json session_t::snapshot(std::size_t window_limit, clock::time_point now) const {
    const auto limit = static_cast<std::int64_t>(window_limit == 0 ? window_count : std::min<std::size_t>(window_count, window_limit));
    std::vector<window_t> windows;
    std::optional<clock::time_point> ended;
    {
      std::lock_guard lock {state->mutex};
      ended = state->ended;
      auto last = static_cast<std::int64_t>((ended.value_or(now) - state->started) / window_duration);
      if (ended) {
        // The shared queue may evict packets that were left pending when this session ended.
        last = std::max(last, state->newest);
      }
      windows.reserve(std::clamp<std::int64_t>(state->newest + 1, 0, limit));
      for (auto index = std::max<std::int64_t>(0, last - limit + 1); index <= last; ++index) {
        if (const auto *window = state->find(index)) {
          windows.push_back(*window);
        }
      }
    }

    auto history = nlohmann::json::array();
    for (const auto &window : windows) {
      history.push_back(state->window_json(window));
    }
    return {
      {"session_id", state->id},
      {"active", !ended},
      {"started_at_unix_ms", state->to_unix_ms(state->started)},
      {"ended_at_unix_ms", ended ? nlohmann::json(state->to_unix_ms(*ended)) : nlohmann::json(nullptr)},
      {"width", state->width},
      {"height", state->height},
      {"negotiated_fps", state->fps},
      {"windows", std::move(history)},
    };
  }

  std::shared_ptr<session_t> start_session(int width, int height, double fps) {
    std::lock_guard lock {sessions_mutex};
    auto session = std::make_shared<session_t>(next_session_id++, width, height, fps, clock::now(), std::chrono::system_clock::now());
    active_sessions.push_back(session);
    return session;
  }

  void finish_session(const std::shared_ptr<session_t> &session) {
    std::lock_guard lock {sessions_mutex};
    if (std::erase(active_sessions, session) != 0) {
      session->close(clock::now());
      recent_sessions.push_front(session);
      if (recent_sessions.size() > recent_session_count) {
        recent_sessions.pop_back();
      }
    }
  }

  nlohmann::json snapshot(std::size_t window_limit) {
    std::vector<std::shared_ptr<session_t>> sessions;
    {
      std::lock_guard lock {sessions_mutex};
      sessions = active_sessions;
      sessions.insert(sessions.end(), recent_sessions.begin(), recent_sessions.end());
    }

    const auto now = clock::now();
    auto history = nlohmann::json::array();
    for (const auto &session : sessions) {
      history.push_back(session->snapshot(window_limit, now));
    }

    return {
      {"generated_at_unix_ms", unix_ms(std::chrono::system_clock::now())},
      {"window_duration_ms", window_duration.count()},
      {"history_duration_ms", (window_count * window_duration).count()},
      {"sessions", std::move(history)},
    };
  }
}  // namespace stream::diagnostics
