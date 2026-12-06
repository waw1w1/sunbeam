/**
 * @file tests/unit/test_stream_diagnostics.cpp
 * @brief Tests for rolling host and client video diagnostics.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// lib includes
#include <nlohmann/json.hpp>

// local includes
#include "src/live_modules.h"
#include "src/stream_diagnostics.h"
#include "src/video.h"

#ifdef _WIN32
  // standard includes
  #include <future>
  #include <thread>

  // local includes
  #include "src/platform/windows/misc.h"
#endif

namespace {
  using namespace std::chrono_literals;
  namespace diagnostics = stream::diagnostics;

  constexpr diagnostics::clock::time_point started {25s};  ///< Fixed monotonic start for deterministic timing tests.
  constexpr std::chrono::system_clock::time_point started_utc {1'750'000'000'000ms};  ///< Corresponding wall-clock start time.
  constexpr auto start_unix_ms = 1'750'000'000'000;  ///< Unix timestamp of the test session start, in milliseconds.

  /** @brief Build a network-order sample with configurable sequence and values. */
  std::string client_report(std::uint32_t seq, std::uint32_t lost = 3, std::uint32_t loss = 250) {
    const std::array<std::uint32_t, 14> words {1, seq, 1000, lost, 120, 11700, 11550, 315, 2310, 0xffffffffu, 2, 44, loss, 75};
    std::string payload;
    for (auto word : words) {
      for (int shift = 24; shift >= 0; shift -= 8) {
        payload.push_back(static_cast<char>(word >> shift));
      }
    }
    return payload;
  }

  TEST(StreamDiagnostics, ValidatesIndependentRepairCountersAndUnknownGap) {
    diagnostics::session_t session {1, 1920, 1080, 120, started, started_utc};
    auto message = client_report(5).substr(0, 32);
    message.replace(28, 4, 4, static_cast<char>(0xff));
    EXPECT_FALSE(session.record_repair_status("", started));
    EXPECT_FALSE(session.record_repair_status(std::string(32, 0), started));
    EXPECT_TRUE(session.record_repair_status(message, started));
    EXPECT_TRUE(session.record_telemetry(client_report(5), started));
    EXPECT_FALSE(session.record_repair_status(message, started + 1s));
    EXPECT_FALSE(session.record_repair_status(client_report(4).substr(0, 32), started + 1s));
    EXPECT_FALSE(session.record_repair_status(client_report(6).substr(0, 32), started + 50ms));
    EXPECT_TRUE(session.record_repair_status(client_report(6).substr(0, 32), started + 5s));
    const auto windows = session.snapshot(0, started + 6s).at("windows");
    EXPECT_TRUE(windows[0]["client_repair"]["max_receive_gap_ms"].is_null());
    EXPECT_EQ(windows[1]["client_repair"]["seq"], 6);
    EXPECT_EQ(windows[1]["client_repair"]["max_receive_gap_ms"], 315);
    session.close(started + 6s);
    EXPECT_FALSE(session.record_repair_status(client_report(7).substr(0, 32), started + 7s));
  }

  TEST(StreamDiagnostics, ReadsMoonlightMeasurementsWithoutMixingClientSessions) {
    diagnostics::session_t session {17, 1920, 1080, 120, started, started_utc};
    EXPECT_TRUE(session.record_telemetry(client_report(0xffffffffu), started + 1s));
    EXPECT_TRUE(session.record_telemetry(client_report(0, 0, 0), started + 2s));
    EXPECT_FALSE(session.record_telemetry(client_report(0), started + 3s));
    EXPECT_FALSE(session.record_telemetry(client_report(0xffffffffu), started + 3s));
    EXPECT_TRUE(session.record_telemetry(client_report(2, 0xffffffffu, 0xffffffffu), started + 5s));
    const auto windows = session.snapshot(0, started + 6s).at("windows");
    const auto &reports = windows.at(0).at("client_samples");
    ASSERT_EQ(reports.size(), 2);
    const auto &sample = reports.at(0);
    EXPECT_EQ(sample.at("received_unix_ms"), start_unix_ms + 1000);
    EXPECT_EQ(sample.at("seq"), 0xffffffffu);
    EXPECT_EQ(sample.at("loss_percent"), 2.5);
    EXPECT_EQ(sample.at("rendered_fps"), 115.5);
    EXPECT_EQ(sample.at("received_fps"), 117);
    EXPECT_EQ(sample.at("decode_ms"), 3.15);
    EXPECT_EQ(sample.at("rtt_ms"), 23.1);
    EXPECT_TRUE(sample.at("jitter_ms").is_null());
    EXPECT_EQ(sample.at("max_consecutive_lost"), 2);
    EXPECT_EQ(sample.at("max_render_gap_ms"), 44);
    EXPECT_EQ(sample.at("sample_age_ms"), 75);
    EXPECT_EQ(reports.at(1).at("loss_percent"), 0);
    EXPECT_TRUE(windows.at(1).at("client_samples").at(0).at("loss_percent").is_null());
    session.close(started + 6s);
    EXPECT_FALSE(session.record_telemetry(client_report(3), started + 7s));
    diagnostics::session_t next {18, 1920, 1080, 120, started, started_utc};
    EXPECT_TRUE(next.record_telemetry(client_report(0), started));
  }

  TEST(StreamDiagnostics, AcceptsAndroidEncoderSamplesDuringPlaybackAndStalls) {
    // Byte-for-byte output of Android TelemetryWindow with a deterministic clock.
    constexpr char playback[] = "\x00\x00\x00\x01\x00\x00\x00\x00\x00\x00\x03\xe8\x00\x00\x00\x02\x00\x00\x00\x32\x00\x00\x12\xc0\x00\x00\x12\xc0\x00\x00\x01\x90\x00\x00\x04\xb0\x00\x00\x01\x2c\x00\x00\x00\x02\x00\x00\x00\x28\x00\x00\x01\x90\x00\x00\x00\x28";
    constexpr char stalled[] = "\x00\x00\x00\x01\x00\x00\x00\x01\x00\x00\x03\xe8\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00\x00\x00\x00\x00\x00\x04\x10\xff\xff\xff\xff\x00\x00\x04\x10";
    constexpr char waiting[] = "\x00\x00\x00\x01\x00\x00\x00\x00\x00\x00\x04\xb0\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00\x00\x00\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff";
    diagnostics::session_t first {1, 1920, 1080, 60, started, started_utc};
    diagnostics::session_t second {2, 1920, 1080, 60, started, started_utc};
    ASSERT_TRUE(first.record_telemetry({playback, sizeof(playback) - 1}, started + 1s));
    ASSERT_TRUE(first.record_telemetry({stalled, sizeof(stalled) - 1}, started + 2s));
    ASSERT_TRUE(second.record_telemetry({waiting, sizeof(waiting) - 1}, started + 1200ms));
    const auto samples = first.snapshot(1, started + 2s).at("windows").at(0).at("client_samples");
    EXPECT_EQ(samples.at(0).at("lost_frames"), 2);
    EXPECT_EQ(samples.at(0).at("total_frames"), 50);
    EXPECT_EQ(samples.at(0).at("loss_percent"), 4);
    EXPECT_EQ(samples.at(0).at("received_fps"), 48);
    EXPECT_EQ(samples.at(0).at("jitter_ms"), 3);
    EXPECT_EQ(samples.at(1).at("max_render_gap_ms"), 1040);
    EXPECT_TRUE(samples.at(1).at("loss_percent").is_null());
    EXPECT_TRUE(second.snapshot(1, started + 2s).at("windows").at(0).at("client_samples").at(0).at("max_render_gap_ms").is_null());
  }

  TEST(StreamDiagnostics, RejectsMalformedAndExcessReportsWithoutConsumingSequence) {
    diagnostics::session_t session {1, 1920, 1080, 60, started, started_utc};
    EXPECT_FALSE(session.record_telemetry("", started));
    EXPECT_FALSE(session.record_telemetry(client_report(1) + "x", started));
    EXPECT_FALSE(session.record_telemetry(client_report(1, 121), started));
    EXPECT_FALSE(session.record_telemetry(client_report(1, 1, 10001), started));
    auto invalid = client_report(1);
    invalid[3] = 2;
    EXPECT_FALSE(session.record_telemetry(invalid, started));
    invalid[3] = 1;
    invalid.replace(8, 4, 4, '\0');
    EXPECT_FALSE(session.record_telemetry(invalid, started));
    for (int i = 1; i <= 8; ++i) {
      EXPECT_TRUE(session.record_telemetry(client_report(i), started));
    }
    EXPECT_FALSE(session.record_telemetry(client_report(9), started));
    EXPECT_TRUE(session.record_telemetry(client_report(9), started + 5s));
  }

  TEST(StreamDiagnostics, MeasuresOptionalWaitAndQueueBypassAcrossWindows) {
    diagnostics::session_t session {17, 1920, 1080, 60, started, started_utc};
    session.record_send(1, started, started + 3ms, false, started + 3ms, diagnostics::pacing_sample_t {3, 4ms, 1500us, 6, 3, 1});
    session.record_send(2, started, started + 4ms, false, started + 4ms, diagnostics::pacing_sample_t {0, 1ms, 0us, 2, 0, 1});
    session.record_send(3, started + 5s, std::nullopt, true, started + 5s, diagnostics::pacing_sample_t {});
    session.record_send(4, started + 10s, std::nullopt, true, started + 10s);
    const auto windows = session.snapshot(0, started + 11s).at("windows");
    const auto &stats = windows.at(0).at("pacing");
    EXPECT_EQ(stats.at("level_frames"), nlohmann::json::array({1, 0, 0, 1}));
    EXPECT_EQ(stats.at("waited_frames"), 1);
    EXPECT_EQ(stats.at("batches"), 8);
    EXPECT_EQ(stats.at("sleeps"), 3);
    EXPECT_EQ(stats.at("queue_skips"), 2);
    EXPECT_EQ(stats.at("avg_budget_ms"), 2.5);
    EXPECT_EQ(stats.at("avg_wait_ms"), 0.75);
    EXPECT_EQ(stats.at("wait").at("max_ms"), 1.5);
    EXPECT_EQ(windows.at(1).at("pacing").at("avg_wait_ms"), 0);
    EXPECT_TRUE(windows.at(2).at("pacing").at("avg_wait_ms").is_null());
  }

  TEST(StreamDiagnostics, SeparatesPriorityParityFromOrdinaryParity) {
    diagnostics::session_t session {17, 1920, 1080, 60, started, started_utc};
    diagnostics::pacing_sample_t sample;
    sample.protection = {0.25, 0.5, 12, 20, 12, false, false};
    session.record_send(1, started, started, false, started, sample);
    sample.protection = {0.75, 1, 28, 20, 28, true, true};
    session.record_send(2, started, started + 1ms, false, started + 1ms, sample);
    const auto network = session.snapshot(0, started + 1s).at("windows").at(0).at("network");
    EXPECT_EQ(network.at("ordinary_pct"), 12);
    EXPECT_EQ(network.at("priority_pct"), 28);
    EXPECT_EQ(network.at("priority_frames"), 1);
    EXPECT_EQ(network.at("boosted_frames"), 1);
    EXPECT_EQ(network.at("busy"), 0.5);
    EXPECT_EQ(network.at("strength"), 0.75);
    EXPECT_EQ(network.at("parity_packets"), 40);
    EXPECT_EQ(network.at("static_parity_packets"), 40);
  }

  TEST(StreamDiagnostics, SeparatesPipelineStagesAndSkipsMissingCapture) {
    auto session = diagnostics::session_t {17, 2560, 1440, 59.94, started, started_utc};
    session.record_encoded(10, true, started + 4970ms, started + 4990ms);
    session.record_encoded(11, false, std::nullopt, started + 4995ms);
    session.record_dequeued(10, started + 4990ms, started + 5005ms);
    session.record_send(10, started + 5005ms, started + 5012ms, false);

    const auto snapshot = session.snapshot(0, started + 7s);
    EXPECT_EQ(17, snapshot.at("session_id"));
    EXPECT_EQ(2560, snapshot.at("width"));
    EXPECT_EQ(1440, snapshot.at("height"));
    EXPECT_EQ(59.94, snapshot.at("negotiated_fps"));
    EXPECT_EQ(start_unix_ms, snapshot.at("started_at_unix_ms"));
    EXPECT_EQ(true, snapshot.at("active"));
    EXPECT_TRUE(snapshot.at("ended_at_unix_ms").is_null());

    const auto &windows = snapshot.at("windows");
    ASSERT_EQ(2, windows.size());
    EXPECT_EQ(start_unix_ms, windows.at(0).at("start_unix_ms"));
    EXPECT_EQ(start_unix_ms + 5000, windows.at(0).at("end_unix_ms"));
    EXPECT_EQ(start_unix_ms + 5000, windows.at(1).at("start_unix_ms"));
    EXPECT_EQ(2, windows.at(0).at("encoded_frames"));
    EXPECT_EQ(1, windows.at(0).at("keyframes"));
    EXPECT_EQ(1, windows.at(1).at("dequeued_frames"));
    EXPECT_EQ(1, windows.at(1).at("send_completed_frames"));

    const auto &capture = windows.at(0).at("capture_to_encode");
    EXPECT_EQ(1, capture.at("samples"));
    EXPECT_EQ(20.0, capture.at("p95_ms"));
    EXPECT_EQ(20.0, capture.at("max_ms"));
    EXPECT_EQ(10, capture.at("max_frame_index"));
    EXPECT_EQ(start_unix_ms + 4990, capture.at("max_at_unix_ms"));
    EXPECT_EQ(0, windows.at(1).at("capture_to_encode").at("samples"));
    EXPECT_TRUE(windows.at(1).at("capture_to_encode").at("p95_ms").is_null());
    EXPECT_EQ(15.0, windows.at(1).at("encode_to_dequeue").at("max_ms"));
    EXPECT_EQ(7.0, windows.at(1).at("dequeue_to_send").at("max_ms"));
    EXPECT_EQ(start_unix_ms + 5012, windows.at(1).at("dequeue_to_send").at("max_at_unix_ms"));
  }

  TEST(StreamDiagnostics, RetainsWorstFrameAlongsideP95) {
    auto session = diagnostics::session_t {7, 1280, 720, 60, started, started_utc};
    for (std::uint32_t frame = 1; frame <= 19; ++frame) {
      const auto encoded = started + 10ms * frame;
      session.record_encoded(frame, false, encoded - 1200us, encoded);
    }
    session.record_encoded(20, false, started + 200ms, started + 280ms);
    session.record_encoded(21, false, started + 300ms, started + 290ms);

    const auto snapshot = session.snapshot(1, started + 1s);
    const auto &capture = snapshot.at("windows").at(0).at("capture_to_encode");
    EXPECT_EQ(20, capture.at("samples"));
    EXPECT_EQ(2.0, capture.at("p95_ms"));
    EXPECT_EQ(80.0, capture.at("max_ms"));
    EXPECT_EQ(20, capture.at("max_frame_index"));
  }

  TEST(StreamDiagnostics, DistinguishesFeedbackAndFailuresFromMissingSamples) {
    auto session = diagnostics::session_t {7, 1920, 1080, 60, started, started_utc};
    session.record_idr_request(started + 1s);
    session.record_encode_failure(started + 1s);
    session.record_dequeued(5, std::nullopt, started + 5990ms);
    session.record_send(5, started + 5990ms, std::nullopt, true, started + 6s);
    session.record_send(6, started + 6s, started + 6003ms, true);
    session.record_client_fec_block(0, false, started + 6s);
    session.record_client_fec_block(4, true, started + 6s);
    session.record_ref_invalidation(started + 6s);
    session.record_control_rtt(13, started + 6s);
    session.record_control_rtt(18, started + 6s);

    const auto snapshot = session.snapshot(2, started + 7s);
    const auto &windows = snapshot.at("windows");
    ASSERT_EQ(2, windows.size());
    const auto &first = windows.at(0);
    EXPECT_EQ(1, first.at("idr_requests"));
    EXPECT_EQ(1, first.at("encode_failed_frames"));
    EXPECT_EQ(0, first.at("client_fec_reported_blocks"));
    EXPECT_TRUE(first.at("client_fec_missing_data_packets").is_null());
    EXPECT_TRUE(first.at("client_fec_insufficient_shard_blocks").is_null());
    EXPECT_EQ(0, first.at("control_rtt").at("samples"));
    EXPECT_TRUE(first.at("control_rtt").at("avg_ms").is_null());

    const auto &second = windows.at(1);
    EXPECT_EQ(1, second.at("ref_invalidations"));
    EXPECT_EQ(2, second.at("send_failed_frames"));
    EXPECT_EQ(1, second.at("send_completed_frames"));
    EXPECT_EQ(1, second.at("dequeue_to_send").at("samples"));
    EXPECT_EQ(0, second.at("encode_to_dequeue").at("samples"));
    EXPECT_EQ(2, second.at("client_fec_reported_blocks"));
    EXPECT_EQ(4, second.at("client_fec_missing_data_packets"));
    EXPECT_EQ(1, second.at("client_fec_insufficient_shard_blocks"));
    EXPECT_EQ(2, second.at("control_rtt").at("samples"));
    EXPECT_EQ(15.5, second.at("control_rtt").at("avg_ms"));
    EXPECT_EQ(18, second.at("control_rtt").at("max_ms"));
  }

  TEST(StreamDiagnostics, BoundsHistoryAndRejectsEventsOlderThanRetainedWindows) {
    auto session = diagnostics::session_t {7, 1280, 720, 60, started, started_utc};
    session.record_idr_request(started - 1s);
    session.record_idr_request(started + 1s);
    session.record_idr_request(started + 10s);
    session.record_ref_invalidation(started + 1h);
    session.record_idr_request(started + 2s);
    session.record_ref_invalidation(started + 11s);

    const auto full = session.snapshot(0, started + 1h + 1s);
    const auto &windows = full.at("windows");
    ASSERT_EQ(2, windows.size());
    EXPECT_EQ(start_unix_ms + 10'000, windows.at(0).at("start_unix_ms"));
    EXPECT_EQ(1, windows.at(0).at("idr_requests"));
    EXPECT_EQ(1, windows.at(0).at("ref_invalidations"));
    EXPECT_EQ(start_unix_ms + 3'600'000, windows.at(1).at("start_unix_ms"));
    EXPECT_EQ(0, windows.at(1).at("idr_requests"));

    const auto latest = session.snapshot(1, started + 1h + 1s);
    EXPECT_EQ(1, latest.at("windows").size());
    EXPECT_TRUE(session.snapshot(1, started + 1h + 11s).at("windows").empty());
  }

  TEST(StreamDiagnostics, ClosesAndFreezesRecentHistory) {
    auto session = diagnostics::session_t {7, 1280, 720, 60, started, started_utc};
    session.record_idr_request(started + 1s);
    session.close(started + 3s);
    session.record_idr_request(started + 4s);
    session.close(started + 5s);

    const auto closed = session.snapshot(1, started + 10h);
    EXPECT_EQ(false, closed.at("active"));
    EXPECT_EQ(start_unix_ms + 3000, closed.at("ended_at_unix_ms"));
    EXPECT_EQ(1, closed.at("windows").at(0).at("idr_requests"));
  }

  TEST(StreamDiagnostics, AttributesOnlyOverflowEvictionsToTheQueuedFramesOwners) {
    const auto queue_started = diagnostics::clock::now() - 6s;
    auto first = std::make_shared<diagnostics::session_t>(21, 1280, 720, 60, queue_started, started_utc);
    auto second = std::make_shared<diagnostics::session_t>(22, 1920, 1080, 60, queue_started, started_utc);
    safe::queue_t<video::packet_t> queue {3};

    auto enqueue = [&](std::int64_t frame, const std::shared_ptr<diagnostics::session_t> &owner) {
      auto packet = std::make_unique<video::packet_raw_generic>(std::vector<std::uint8_t> {}, frame, false);
      packet->diagnostics = owner;
      return video::queue_encoded_packet(queue, std::move(packet));
    };
    auto snapshot = [](const auto &owner) {
      return owner->snapshot(0, diagnostics::clock::now());
    };

    EXPECT_TRUE(enqueue(1, first));
    EXPECT_TRUE(enqueue(2, second));
    EXPECT_TRUE(enqueue(3, first));
    EXPECT_TRUE(snapshot(first).at("windows").empty());
    EXPECT_TRUE(snapshot(second).at("windows").empty());

    first->close(queue_started + 4s);
    ASSERT_TRUE(enqueue(4, second));
    const auto survivor = queue.pop(0ms);
    ASSERT_TRUE(survivor);
    EXPECT_EQ(4, survivor->frame_index());
    EXPECT_FALSE(queue.pop(0ms));

    const auto first_snapshot = snapshot(first);
    EXPECT_EQ(false, first_snapshot.at("active"));
    EXPECT_EQ(start_unix_ms + 4000, first_snapshot.at("ended_at_unix_ms"));
    ASSERT_EQ(1, first_snapshot.at("windows").size());
    const auto &first_window = first_snapshot.at("windows").at(0);
    EXPECT_GE(first_window.at("start_unix_ms").get<std::int64_t>(), start_unix_ms + 5000);
    EXPECT_EQ(2, first_window.at("queue_dropped_frames"));
    const auto second_snapshot = snapshot(second);
    ASSERT_EQ(1, second_snapshot.at("windows").size());
    const auto &second_window = second_snapshot.at("windows").at(0);
    EXPECT_EQ(first_window.at("start_unix_ms"), second_window.at("start_unix_ms"));
    EXPECT_EQ(1, second_window.at("queue_dropped_frames"));

    EXPECT_TRUE(enqueue(5, first));
    EXPECT_TRUE(enqueue(6, second));
    EXPECT_TRUE(enqueue(7, second));
    queue.stop();
    EXPECT_FALSE(enqueue(8, second));
    EXPECT_EQ(first_snapshot, snapshot(first));
    EXPECT_EQ(second_snapshot, snapshot(second));
  }

  TEST(StreamDiagnostics, RegistersActiveSessionsAndLimitsEndedSessions) {
    std::vector<nlohmann::json> ids;
    for (int i = 0; i < 5; ++i) {
      const auto session = diagnostics::start_session(1280, 720, 60);
      ids.push_back(session->snapshot(1, diagnostics::clock::now()).at("session_id"));
      diagnostics::finish_session(session);
    }
    const auto active = diagnostics::start_session(2560, 1440, 120);
    const auto active_id = active->snapshot(1, diagnostics::clock::now()).at("session_id");
    const auto snapshot = diagnostics::snapshot();
    diagnostics::finish_session(active);

    EXPECT_EQ(5000, snapshot.at("window_duration_ms"));
    EXPECT_EQ(3'600'000, snapshot.at("history_duration_ms"));
    EXPECT_GT(snapshot.at("generated_at_unix_ms").get<std::int64_t>(), 0);
    const auto &sessions = snapshot.at("sessions");
    ASSERT_GE(sessions.size(), 5);
    for (const auto &session : sessions) {
      EXPECT_NE(ids.front(), session.at("session_id"));
    }
    EXPECT_EQ(active_id, sessions.at(sessions.size() - 5).at("session_id"));
    EXPECT_EQ(true, sessions.at(sessions.size() - 5).at("active"));
    EXPECT_EQ(ids.back(), sessions.at(sessions.size() - 4).at("session_id"));
    EXPECT_EQ(false, sessions.at(sessions.size() - 4).at("active"));
    EXPECT_EQ(ids.at(1), sessions.back().at("session_id"));
  }
}  // namespace

namespace {
  using namespace std::chrono_literals;
  using stream::live::modules_t;

  TEST(LiveModules, OriginalAdaptiveAndCustomSchedules) {
    const auto original = modules_t::compile("v1 base\noriginal\nlog off");
    EXPECT_FALSE(original->log);
    const auto adaptive = modules_t::compile("v1 adaptive\nbudget_us auto_us");
    const auto custom = modules_t::compile("# test\nv1 experiment\nbudget_us level 1 > auto_us 2 * 200 if\nbatch packets 2 / 8 min 2 max");
    auto plan = [](const auto &module, unsigned level) {
      return module->plan(120, 48000, 50000, 40, level, 4000us, 46);
    };
    EXPECT_EQ(plan(original, 3), std::make_pair(0us, size_t(46)));
    EXPECT_EQ(plan(adaptive, 3), std::make_pair(4000us, size_t(4)));
    EXPECT_EQ(plan(custom, 0), std::make_pair(200us, size_t(8)));
    EXPECT_EQ(plan(custom, 2), std::make_pair(6000us, size_t(8)));
    EXPECT_EQ(plan(modules_t::compile("v1 bad\nbudget_us 1 0 /"), 2), plan(original, 2));
    EXPECT_EQ(plan(modules_t::compile("v1 bad\nbudget_us 10\nbatch 0"), 2), plan(original, 2));
  }

  TEST(LiveModules, RejectsInvalidBundles) {
    for (const auto *source : {"", "v2 name\noriginal", "v1 a\noriginal\nbatch 1", "v1 a\nbudget_us 1 +", "v1 a\nbudget_us 1 2", "v1 a\nbudget_us bad", "v1 a\nbudget_us nan", "v1 a\noriginal extra", "v1 a\noriginal\nmetric a 1\nmetric a 2", "v1 a\noriginal\noriginal"}) {
      EXPECT_THROW(modules_t::compile(source), std::invalid_argument);
    }
    std::string large = "v1 a\nbudget_us 1";
    for (int i = 0; i < 32; ++i) {
      large += " 1 +";
    }
    EXPECT_THROW(modules_t::compile(large), std::invalid_argument);
  }

#ifdef _WIN32
  /** @brief A replacement is discovered without polling and stop wakes an idle watcher. */
  TEST(LiveModules, ObservesAtomicPublicationAndInterruptsTheWait) {
    const auto dir = std::filesystem::current_path() / ("watch-" + std::to_string(diagnostics::clock::now().time_since_epoch().count()));
    ASSERT_TRUE(std::filesystem::create_directory(dir));
    std::promise<void> ready, loaded;
    stream::live::registry_t registry;
    std::jthread worker([&](std::stop_token stop) {
      bool first = true;
      platf::watch_config(dir, stop, [&] {
        if (registry.refresh(dir / "stream.live")) {
          loaded.set_value();
        }
        if (std::exchange(first, false)) {
          ready.set_value();
        }
      });
    });
    ASSERT_EQ(ready.get_future().wait_for(3s), std::future_status::ready);
    std::ofstream(dir / "staged") << "v1 changed\noriginal";
    std::filesystem::rename(dir / "staged", dir / "stream.live");
    EXPECT_EQ(loaded.get_future().wait_for(3s), std::future_status::ready);
    const auto before = diagnostics::clock::now();
    worker.request_stop();
    worker.join();
    EXPECT_LT(diagnostics::clock::now() - before, 2s);
    EXPECT_EQ(registry.current()->version, "changed");
    std::filesystem::remove(dir / "stream.live");
    std::filesystem::remove(dir);
  }
#endif

  TEST(LiveModules, PinsActiveVersionAndRejectsBrokenUpdates) {
    stream::live::registry_t registry;
    const auto file = std::filesystem::current_path() / ("live-test-" + std::to_string(diagnostics::clock::now().time_since_epoch().count()));
    EXPECT_FALSE(registry.refresh(file));
    std::ofstream(file) << "v1 first\noriginal";
    ASSERT_TRUE(registry.refresh(file));
    auto pinned = registry.current();
    EXPECT_FALSE(registry.refresh(file));
    std::ofstream(file) << "invalid";
    EXPECT_THROW(registry.refresh(file), std::invalid_argument);
    EXPECT_FALSE(registry.refresh(file));
    std::ofstream(file) << std::string(17000, 'x');
    EXPECT_THROW(registry.refresh(file), std::invalid_argument);
    EXPECT_EQ(registry.current(), pinned);
    std::ofstream(file) << "v1 next\nbudget_us auto_us";
    EXPECT_TRUE(registry.refresh(file));
    EXPECT_EQ(registry.current()->version, "next");
    EXPECT_EQ(pinned->version, "first");
    std::ofstream(file) << "v1 first\noriginal";
    EXPECT_TRUE(registry.refresh(file));
    EXPECT_FALSE(registry.current()->budget);
    std::filesystem::remove(file);
  }

  TEST(LiveModules, LabelsMixedWindowsAndPreservesUnknownFeedback) {
    diagnostics::session_t session {7, 1920, 1080, 60, started, started_utc};
    diagnostics::pacing_sample_t sample;
    sample.modules = modules_t::compile("v1 A\noriginal\nmetric loss insufficient reports /\nmetric delta sent failed - 2 +\nmetric absent missing");
    auto send = [&](auto t) {
      session.record_send(1, t, t, false, t, sample);
    };
    send(started);
    send(started + 5s);
    sample.modules = modules_t::compile("v1 B\nbudget_us auto_us\nmetric loss insufficient reports /\nlog off");
    send(started + 6s);
    session.record_client_fec_block(2, true, started + 10s);
    send(started + 10s);
    send(started + 15s);
    const auto windows = session.snapshot(0, started + 16s).at("windows");
    EXPECT_TRUE(windows[0]["metrics"]["loss"].is_null());
    EXPECT_TRUE(windows[0]["metrics"]["absent"].is_null());
    EXPECT_EQ(windows[0]["metrics"]["delta"], 3);
    EXPECT_TRUE(windows[1]["mixed_versions"]);
    EXPECT_TRUE(windows[1]["metrics"].empty());
    EXPECT_EQ(windows[2]["module_version"], "B");
    EXPECT_EQ(windows[2]["metrics"]["loss"], 1);
    EXPECT_TRUE(windows[2]["pacing_enabled"]);
  }
}  // namespace
