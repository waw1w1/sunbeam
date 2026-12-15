/**
 * @file src/stream_diagnostics.h
 * @brief Bounded, per-session host video and client feedback diagnostics.
 */
#pragma once

// standard includes
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

// lib includes
#include <nlohmann/json_fwd.hpp>

// local includes
#include "stream_adaptation.h"

namespace stream::diagnostics {
  constexpr std::uint16_t telemetry_type = 0x5510;  ///< Moonlight client measurement control message.
  constexpr std::uint16_t repair_status_type = 0x5512;  ///< Client repair diagnostics control message.
  using clock = std::chrono::steady_clock;  ///< Monotonic clock used to measure pipeline timings.

  /** @brief Measurements of optional pacing only, excluding the original rate guard. */
  struct pacing_sample_t {
    unsigned level = 0;  ///< Smoothing strength selected for this frame.
    std::chrono::microseconds budget {};  ///< Target spread of this frame.
    clock::duration waited {};  ///< Measured time inside optional sleeps, including scheduler overshoot.
    std::uint32_t batches = 0;  ///< Batch attempts.
    std::uint32_t sleeps = 0;  ///< Optional timer waits.
    std::uint32_t skipped = 0;  ///< Future deadlines skipped because another frame was pending.
    std::shared_ptr<const live::modules_t> modules {};  ///< Module generation pinned at frame start.
    protection_t protection {};  ///< Applied network controls for this frame.
  };

  /**
   * @brief Store rolling diagnostic windows for one stream.
   */
  class session_t {
  public:
    /**
     * @brief Create a session with a fixed mapping from the monotonic clock to UTC.
     * @param id Process-local session identifier.
     * @param width Negotiated stream width in pixels.
     * @param height Negotiated stream height in pixels.
     * @param fps Negotiated frames per second.
     * @param started Monotonic session start time.
     * @param started_utc UTC session start time corresponding to @p started.
     */
    session_t(std::uint64_t id, int width, int height, double fps, clock::time_point started, std::chrono::system_clock::time_point started_utc);

    /**
     * @brief Release the session's diagnostic history.
     */
    ~session_t();

    /**
     * @brief Record encoder output, with a capture measurement for newly captured frames only.
     * @param frame_index Index used by the stream protocol.
     * @param keyframe Whether the output is a keyframe.
     * @param captured Timestamp of the captured input, if known and fresh.
     * @param encoded Timestamp when the encoder emitted the frame.
     */
    void record_encoded(std::uint32_t frame_index, bool keyframe, std::optional<clock::time_point> captured, clock::time_point encoded);

    /**
     * @brief Record an encoder failure before frame output.
     * @param when Time the failure was observed.
     */
    void record_encode_failure(clock::time_point when = clock::now());

    /**
     * @brief Record a frame dequeued by the video sender.
     * @param frame_index Index used by the stream protocol.
     * @param encoded Timestamp when the encoder emitted the frame, if available.
     * @param dequeued Timestamp when the sender popped the frame.
     */
    void record_dequeued(std::uint32_t frame_index, std::optional<clock::time_point> encoded, clock::time_point dequeued);

    /**
     * @brief Record a frame evicted when the host video queue filled, even if its session has ended.
     * @param when Monotonic time when the full queue evicted the frame.
     */
    void record_queue_drop(clock::time_point when);

    /**
     * @brief Record one whole-frame send outcome, after the final send attempt or an exception.
     * @param frame_index Index used by the stream protocol.
     * @param dequeued Timestamp when the sender popped the frame.
     * @param last_send Timestamp immediately after the last packet send was attempted, if reached.
     * @param failed Whether any send attempts failed after fallback, or sending was aborted.
     * @param when Timestamp of the outcome if no final send was reached.
     * @param pacing Optional sender measurements for this frame.
     */
    void record_send(std::uint32_t frame_index, clock::time_point dequeued, std::optional<clock::time_point> last_send, bool failed, clock::time_point when = clock::now(), std::optional<pacing_sample_t> pacing = std::nullopt);

    /**
     * @brief Accept one bounded, sequenced client telemetry sample from this session.
     * @param payload Fourteen big-endian words, excluding the control header.
     * @param when Host receipt time.
     * @return True when the report was retained.
     */
    bool record_telemetry(std::string_view payload, clock::time_point when = clock::now());

    /**
     * @brief Retain the last cumulative phone repair counters for each window.
     *
     * @param payload Network-order repair status message.
     * @param when Local receipt time.
     * @return True when a valid report was recorded.
     */
    bool record_repair_status(std::string_view payload, clock::time_point when = clock::now());

    /**
     * @brief Record one distinct client-reported FEC block.
     * @param missing_data_packets Data packets missing when the client reported the block.
     * @param insufficient_shards Whether the received data and parity count is below the data count.
     * @param when Host receipt time of the report.
     */
    void record_client_fec_block(std::uint16_t missing_data_packets, bool insufficient_shards, clock::time_point when = clock::now());

    /**
     * @brief Record a client request for a new IDR frame.
     * @param when Host receipt time of the request.
     */
    void record_idr_request(clock::time_point when = clock::now());

    /**
     * @brief Record a client request to invalidate previously sent reference frames.
     * @param when Host receipt time of the request.
     */
    void record_ref_invalidation(clock::time_point when = clock::now());

    /**
     * @brief Record ENet's control-channel round-trip estimate from an acknowledged packet.
     * @param milliseconds Estimated round-trip latency in milliseconds.
     * @param when Host time at which the sample was observed.
     */
    void record_control_rtt(std::uint32_t milliseconds, clock::time_point when = clock::now());

    /**
     * @brief End the session, leaving previously queued frames eligible for eviction reporting.
     * @param when Monotonic end time.
     */
    void close(clock::time_point when);

    /**
     * @brief Copy recent diagnostic windows for serialization outside the streaming lock.
     * @param window_limit Maximum number of windows to return, or zero for the full history.
     * @param now Current monotonic time.
     * @return The session identity, video configuration, and requested diagnostic windows.
     */
    nlohmann::json snapshot(std::size_t window_limit, clock::time_point now) const;

  private:
    struct state_t;
    std::unique_ptr<state_t> state;  ///< Window storage and synchronization.
  };

  /**
   * @brief Register a new active session for the administrator's diagnostic view.
   * @param width Negotiated stream width in pixels.
   * @param height Negotiated stream height in pixels.
   * @param fps Negotiated frames per second.
   * @return Diagnostic storage shared with the stream session.
   */
  std::shared_ptr<session_t> start_session(int width, int height, double fps);

  /**
   * @brief Move a streaming session into the bounded recent-session history.
   * @param session Diagnostic storage that was registered for this session.
   */
  void finish_session(const std::shared_ptr<session_t> &session);

  /**
   * @brief Serialize active and recently ended sessions for administrative diagnostics.
   * @param window_limit Maximum windows per session, or zero for full available history.
   * @return Host UTC timestamp, history limits, and sessions with diagnostic windows.
   */
  nlohmann::json snapshot(std::size_t window_limit = 12);
}  // namespace stream::diagnostics
