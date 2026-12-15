/**
 * @file tests/unit/test_video_pacing.cpp
 * @brief Regression tests for video batch scheduling.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

// lib includes
#include <boost/endian/conversion.hpp>

// local includes
#include "src/av1_refinement.h"
#include "src/local_update_channel.h"
#include "src/stream_adaptation.h"
#include "src/thread_safe.h"
#include "src/video_idle.h"
#include "src/video_pacing.h"

using namespace std::chrono_literals;

/** @brief A healthy receiver can reach zero, while missing or stale telemetry cannot. */
TEST(VideoPacing, AutomaticFecRequiresContinuousFeedbackBeforeZero) {
  stream::automatic_fec_t fec;
  const auto start = stream::automatic_fec_t::clock::time_point {10s};
  EXPECT_EQ(10, fec.update(start, 100, 0, false));
  for (int i = 1; i <= 300; ++i) {
    if (i % 10 == 1) {
      fec.phone(0, 120, 5);
    }
    const auto rate = fec.update(start + i * 100ms, 100, 0, false);
    if (i < 300) {
      EXPECT_GT(rate, 0);
    } else {
      EXPECT_EQ(0, rate);
    }
  }
  EXPECT_EQ(10, fec.update(start + 30s, 100, 0, true));
  for (int i = 301; i <= 325; ++i) {
    fec.phone(0, 0, 0);
    fec.phone(0, 50, 2000);
    fec.phone(10001, 50, 0);
    fec.update(start + i * 100ms, 100, 0, false);
  }
  EXPECT_EQ(10, fec.update(start + 32600ms, 100, 0, false));
}

/** @brief Loss rises in one interval and overlapping feedback never counts the same gap twice. */
TEST(VideoPacing, AutomaticFecSeparatesLossFromCongestion) {
  using control = stream::automatic_fec_t;
  EXPECT_EQ(0, control::target(0));
  EXPECT_EQ(3, control::target(0.001));
  EXPECT_EQ(5, control::target(0.005));
  EXPECT_EQ(10, control::target(0.01));
  EXPECT_EQ(15, control::target(0.03));
  EXPECT_EQ(25, control::target(0.05));
  EXPECT_EQ(40, control::target(0.1));
  EXPECT_EQ(60, control::target(0.8));
  control fec;
  const auto t = control::clock::time_point {1s};
  fec.update(t, 100, 0, false);
  fec.block(4, false);
  fec.request(4);
  EXPECT_EQ(25, fec.update(t + 100ms, 100, 0, false));
  fec.request(30);
  EXPECT_EQ(60, fec.update(t + 200ms, 100, 0, false));
  EXPECT_EQ(60, fec.update(t + 300ms, 100, 0, false));
  EXPECT_EQ(10, fec.update(t + 400ms, 100, 1, false));
  EXPECT_EQ(10, fec.update(t + 2s, 1000, 0, false));
  fec.block(1, true);
  EXPECT_EQ(15, fec.update(t + 2100ms, 100, 0, false));
  fec.phone(400, 100, 10);
  EXPECT_EQ(40, fec.update(t + 2200ms, 100, 0, false));
  fec.request(12);
  EXPECT_EQ(60, fec.update(t + 2300ms, 100, 0, false));
}

/** @brief User controls take precedence over legacy formulas without disabling the repair scheduler. */
TEST(VideoPacing, UserSwitchesOverrideLiveFormulasIndependently) {
  const auto profile = stream::live::modules_t::compile("v1 test\nbudget_us 2000\nbatch 1\nsmooth 1\nfec_extra 40\nfec_pct 1\nkey_bonus 15\nrepair_auto 52 45 12 4");
  const auto now = stream::adaptation_t::clock::now();
  for (bool pacing : {false, true}) {
    const auto policy = profile->transport(pacing);
    EXPECT_EQ(policy->recovery.share, 52u);
    EXPECT_EQ(policy->smooth.has_value(), pacing);
    const auto [budget, batch] = policy->plan(120, 50000, 12000, 20, 1, 1ms, 30);
    EXPECT_EQ(budget, pacing ? 2ms : 0ms);
    EXPECT_EQ(batch, pacing ? 1u : 30u);
    stream::adaptation_t controller;
    EXPECT_EQ(20, controller.protect(*policy, now, true, 0, true, 12000, 1200, 0, 50000, 48, 120).percentage);
    for (int manual : {0, 20, 100}) {
      EXPECT_EQ(manual, controller.protect(*policy, now, false, manual, true, 12000, 1200, 0, 0, 48, 120).percentage);
      EXPECT_EQ(10, controller.protect(*policy, now, true, manual, true, 12000, 1200, 0, 50000, 48, 120).percentage);
    }
    const auto large = controller.protect(*policy, now + 2s, true, 0, false, 960 * 1200, 1200, 0, 800000, 48, 120);
    EXPECT_GT(large.percentage, 0);
    EXPECT_LT(large.percentage, 10);
    EXPECT_EQ(controller.protect(*policy, now + 4s, true, 0, false, 1100 * 1200, 1200, 0, 800000, 48, 120).percentage, 0);
  }
  const auto fallback = stream::live::modules_t {}.transport(true);
  EXPECT_EQ(fallback->plan(60, 1000, 2000, 15, 0, 6ms, 20).first, 3ms);
}

/** @brief Loss cannot increase traffic indefinitely on a saturated path with stable RTT. */
TEST(VideoPacing, HoldsBackParityAndOnlySpreadsHeavyPacedFrames) {
  using budget = stream::video_budget_t;
  EXPECT_EQ(40000, budget::encoder_target(50000));
  EXPECT_EQ(0, budget::encoder_target(0));
  EXPECT_EQ(60, budget::limit(60, 0.4, false));
  EXPECT_EQ(0, budget::limit(60, 1.13, false));
  EXPECT_EQ(10, budget::limit(60, 1.13, true));
  EXPECT_EQ(0, budget::limit(0, 0.4, false));
  EXPECT_EQ(0us, budget::spread(0us, 1, 120, 100000, 50000));
  EXPECT_EQ(2ms, budget::spread(2ms, 0.5, 120, 100000, 50000));
  EXPECT_EQ(2ms, budget::spread(2ms, 1, 120, 100000, 0));
  EXPECT_EQ(6ms, budget::spread(2ms, 1, 120, 100000, 50000));
  EXPECT_EQ(12ms, budget::spread(2ms, 1, 30, 100000, 50000));
  EXPECT_EQ(4ms, budget::spread(2ms, 1, 60, 25000, 50000));
}

/** @brief Reserve complete padded packets, including minimum parity, and never double-spend repair credit. */
TEST(VideoPacing, SharesWireCreditAcrossFramesAndRepairs) {
  stream::video_budget_t budget;
  const auto t = stream::video_budget_t::clock::time_point {1s};
  const auto cost = [](int pct) {
    return stream::adaptation_t::cost(15000, 1000, 2, pct);
  };
  EXPECT_FALSE(budget.repair(t, 1000));
  // 8 Mbps, 100 fps: 20 kB burst credit, 15 kB data, 400 B reserve, four affordable parity shards.
  EXPECT_EQ(26, budget.frame(t, 8000, 100, 1000, 15, 60, cost));
  EXPECT_TRUE(budget.repair(t, 1000));
  EXPECT_FALSE(budget.repair(t, 1));
  EXPECT_TRUE(budget.repair(t + 1ms, 1000));
  EXPECT_FALSE(budget.repair(t, 1));
  EXPECT_EQ(0, budget.frame(t + 17ms, 8000, 100, 1000, 15, 1, cost));
  EXPECT_EQ(0, budget.frame(t + 17ms, 8000, 100, 1000, 100, 60, cost));
  EXPECT_FALSE(budget.repair(t + 18ms, 1));
  EXPECT_EQ(26, budget.frame(t + 2s, 8000, 100, 1000, 15, 60, cost));
  EXPECT_FALSE(budget.repair(t + 2s, 1001));
}

/** @brief An oversized frame must repay its full wire cost before parity or repairs resume. */
TEST(VideoPacing, RepaysOversizedFrameBeforeExtraTraffic) {
  stream::video_budget_t budget;
  const auto t = stream::video_budget_t::clock::time_point {1s};
  const auto cost = [](int) {
    return std::optional<size_t> {1};
  };
  // At 1 kB/ms, 100 kB of data consumes the initial 20 kB and leaves 80 ms of debt.
  EXPECT_EQ(0, budget.frame(t, 8000, 100, 1000, 100, 1, cost));
  EXPECT_FALSE(budget.repair(t + 21ms, 1000));
  EXPECT_EQ(0, budget.frame(t + 30ms, 8000, 100, 1000, 1, 1, cost));
  EXPECT_FALSE(budget.repair(t + 81ms, 1));
  EXPECT_TRUE(budget.repair(t + 82ms, 1000));

  // At 100 B/ms, even a one-second idle gap cannot repay this frame.
  stream::video_budget_t slow;
  EXPECT_EQ(0, slow.frame(t, 800, 100, 1000, 120, 1, cost));
  EXPECT_EQ(0, slow.frame(t + 1100ms, 800, 100, 1000, 1, 1, cost));
  EXPECT_TRUE(slow.repair(t + 1200ms, 1000));
}

/** @brief Verify the byte-aligned split and minimum parity at every block boundary. */
TEST(VideoPacing, LayoutMatchesLegacyPacketizer) {
  for (int pct : {0, 1, 20, 55, 100}) {
    const auto max_data = stream::fec::max_data_shards(pct);
    for (size_t bytes = 1; bytes <= 1100 * 1040; bytes += 251) {
      const auto blocks = (bytes + 1040 * max_data - 1) / (1040 * max_data);
      const auto width = (bytes / std::min<size_t>(4, blocks) + 1039) / 1040;
      const stream::fec::layout_t layout {bytes, 1040, pct};
      ASSERT_EQ(layout.blocks, blocks);
      ASSERT_EQ(layout.width, width);
      ASSERT_EQ(layout.data, (bytes + 1039) / 1040);
      ASSERT_EQ(layout.parity(width, pct, 2), pct ? std::max<size_t>(2, (width * pct + 99) / 100) : 0);
    }
  }
}

TEST(VideoPacing, ResponsivePresetScalesAcrossFrameRatesBitratesPacketSizesAndRtt) {
  stream::live::registry_t registry;
  ASSERT_TRUE(registry.refresh(std::filesystem::path(SUNSHINE_SOURCE_DIR) / "tools" / "responsive.live"));
  const auto policy = registry.current();
  using clock = stream::adaptation_t::clock;
  const auto now = clock::time_point {10s};
  for (double fps : {24.0, 30.0, 59.94, 60.0, 90.0, 120.0, 144.0, 240.0}) {
    for (int kbps : {3000, 10000, 35000, 45000, 100000}) {
      for (int base : {0, 10, 20, 40}) {
        for (unsigned block : {512u, 1024u, 1408u}) {
          for (unsigned rtt : {3u, 24u, 90u}) {
            stream::adaptation_t controller;
            const auto bytes = static_cast<size_t>(kbps * 125 / fps);
            controller.rtt(rtt);
            controller.observe(now, false);
            controller.demand(now, 0, kbps);
            for (int i = 1; i <= 8; ++i) {
              controller.demand(now + 125ms * i, 0, kbps);
            }
            const auto light = controller.decide(*policy, base, false, bytes, block, 2);
            controller.resent(kbps * 32);
            controller.demand(now + 1125ms, bytes, kbps);
            controller.rtt(rtt + 20);
            controller.observe(now + 1125ms, true);
            const auto busy = controller.decide(*policy, base, true, bytes, block, 2);
            EXPECT_GT(busy.load, light.load);
            EXPECT_GT(busy.busy, light.busy);
            EXPECT_LE(busy.percentage, light.percentage);
            EXPECT_LE(light.percentage, base ? base + 40 : 0);
            EXPECT_GE(busy.percentage, base / 2);
            for (auto applied : {light, busy}) {
              const auto automatic = stream::video_pacing_t::spread(fps, bytes, kbps, applied.strength * 0.72);
              const auto packets = (bytes + block - 1) / block + applied.parity;
              const auto cap = std::min(64u, 65536u / block);
              const auto [spread, batch] = policy->plan(fps, kbps, bytes, packets, 0, automatic, cap);
              EXPECT_GT(spread, 0us);
              EXPECT_LE(spread, 3ms);
              EXPECT_LE(spread.count(), std::round(720000 / fps));
              EXPECT_GE(batch, 1u);
              EXPECT_LE(batch, cap);
            }
          }
        }
      }
    }
  }
}

TEST(VideoPacing, RespondsToLossAndDecaysGradually) {
  stream::video_pacing_t pacing;
  const stream::video_pacing_t::clock::time_point start {};
  EXPECT_EQ(pacing.window(start, 120, 50000, 48000), 800us);
  pacing.report(false);
  EXPECT_EQ(pacing.window(start, 120, 50000, 48000), 2ms);
  pacing.report(true);
  EXPECT_EQ(pacing.window(start, 120, 50000, 48000), 6ms);
  EXPECT_EQ(pacing.strength(), 3u);
  EXPECT_EQ(pacing.window(start + 999ms, 240, 50000, 48000), 3ms);
  EXPECT_EQ(pacing.window(start + 1s, 120, 50000, 48000), 4ms);
  EXPECT_EQ(pacing.window(start + 2s, 120, 50000, 48000), 2ms);
  EXPECT_EQ(pacing.window(start + 3s, 120, 50000, 48000), 800us);
}

TEST(VideoPacing, LimitsSmallFramesAndSpreadsLargeFrames) {
  using pacing = stream::video_pacing_t;
  EXPECT_EQ(pacing::offset(4ms, 0, 40), 0us);
  EXPECT_EQ(pacing::offset(800us, 4, 8), 400us);
  EXPECT_EQ(pacing::offset(4ms, 100, 200), 2ms);
}

TEST(VideoPacing, DetectsQueuedAndStoppedVideo) {
  safe::queue_t<int> packets;
  EXPECT_FALSE(packets.peek());
  packets.raise(1);
  EXPECT_TRUE(packets.peek());
  packets.stop();
  EXPECT_FALSE(packets.peek());
}

TEST(VideoPacing, ScalesWithFrameRateBitrateAndFrameSize) {
  stream::video_pacing_t pacing;
  const stream::video_pacing_t::clock::time_point now {};
  EXPECT_EQ(pacing.window(now, 60, 100000, 48000), 1600us);
  EXPECT_EQ(pacing.window(now, 59.94, 100000, 0), 1602us);
  EXPECT_EQ(pacing.window(now, 144, 100000, 48000), 667us);
  EXPECT_EQ(pacing.window(now, 30, 5000, 48000), 80us);
  EXPECT_EQ(pacing.window(now, 30, 5000, 24000), 160us);
  pacing.report(true);
  pacing.report(true);
  EXPECT_EQ(pacing.window(now, 24, 500000, 48000), 12ms);
}

TEST(VideoPacing, ContinuousResponseTracksSeverityAndStaleRtt) {
  stream::adaptation_t controller;
  using clock = stream::adaptation_t::clock;
  const auto start = clock::time_point {10s};
  auto policy = stream::live::modules_t::compile("v1 test\ncongestion delay 10 / backlog +\nsmooth deficit repair 0.2 * + busy 0.2 * +\nbudget_us auto_us");
  auto sample = [&]() {
    return controller.decide(*policy, 20, false, 120000, 1200, 0);
  };
  controller.rtt(10);
  controller.observe(start, false);
  EXPECT_EQ(sample().strength, 0);
  controller.report(false);
  controller.report(true);
  controller.observe(start + 500ms, true);
  const auto first = sample();
  EXPECT_GT(first.strength, 0);
  EXPECT_LT(first.strength, 0.2);
  controller.rtt(30);
  controller.observe(start + 1s, false);
  EXPECT_EQ(sample().busy, 1);
  controller.rtt(0);
  controller.observe(start + 1500ms, false);
  EXPECT_LT(sample().strength, 0.3);
  controller.observe(start + 5s, false);
  EXPECT_EQ(sample().busy, 0);
  EXPECT_EQ(sample().strength, 0);
  controller.rtt(40);
  controller.observe(start + 6s, false);
  EXPECT_EQ(sample().busy, 0);
  EXPECT_EQ(stream::video_pacing_t::spread(60, 100000, 48000, 0.36), 6ms);
}

TEST(VideoPacing, ParityCreditSurvivesRoundingAndFourBlockLimit) {
  stream::adaptation_t controller;
  const auto policy = stream::live::modules_t::compile("v1 policy\noriginal\nfec_pct base 2 /\nkey_bonus 30");
  const auto original = stream::live::modules_t::compile("v1 stock\noriginal");
  auto choose = [&](bool key, size_t packets) {
    return controller.decide(*policy, 20, key, packets * 1200, 1200, 2);
  };
  EXPECT_EQ(choose(true, 100).percentage, 20);
  EXPECT_EQ(choose(false, 100).percentage, 10);
  const auto key = choose(true, 100);
  EXPECT_TRUE(key.boosted);
  EXPECT_EQ(key.parity, 30);
  EXPECT_EQ(choose(false, 4).parity, 2);
  EXPECT_EQ(controller.decide(*policy, 0, true, 1200, 1200, 2).percentage, 0);
  EXPECT_EQ(controller.decide(*original, 20, false, 120000, 1200, 2).percentage, 20);
  EXPECT_FALSE(stream::adaptation_t::cost(849 * 1200, 1200, 2, 20));
  EXPECT_FALSE(stream::adaptation_t::cost(212 * 1200, 1200, 50, 20));
  EXPECT_EQ(stream::adaptation_t::cost(213 * 1200 - 1, 1200, 2, 20), 44);
  int balance = 0;
  for (size_t n = 1; n <= 848; ++n) {
    const auto frame = choose(n % 3 == 0 || n == 848, n);
    EXPECT_GT(frame.parity, 0);
    balance += frame.baseline - frame.parity;
    ASSERT_GE(balance, 0);
  }
  EXPECT_EQ(choose(true, 848).percentage, 20);
}

TEST(VideoPacing, ExtraParityDoesNotRenegotiateBitrateOrDisableLargeFrameProtection) {
  stream::adaptation_t controller;
  const auto experiment = stream::live::modules_t::compile("v1 extra\noriginal\nfec_extra 20");
  const auto ordinary = controller.decide(*experiment, 20, false, 100 * 1200, 1200, 2);
  EXPECT_EQ(ordinary.percentage, 40);
  EXPECT_EQ(ordinary.baseline, 20);
  EXPECT_EQ(ordinary.parity, 40);
  EXPECT_EQ(controller.decide(*experiment, 20, true, 848 * 1200, 1200, 2).percentage, 20);
  EXPECT_EQ(controller.decide(*experiment, 0, true, 1200, 1200, 2).percentage, 0);
  const auto capped = stream::live::modules_t::compile("v1 capped\noriginal\nfec_extra 1000");
  EXPECT_EQ(controller.decide(*capped, 20, true, 120000, 1200, 2).percentage, 60);
  EXPECT_EQ(controller.decide(*capped, 90, true, 120000, 1200, 2).percentage, 100);
  EXPECT_THROW(stream::live::modules_t::compile("v1 bad\noriginal\nfec_extra 1\nfec_extra 2"), std::invalid_argument);
}

TEST(VideoPacing, LiveRulesUseMeasuredDemandAndExpirePhoneLoss) {
  stream::adaptation_t controller;
  const auto start = stream::adaptation_t::clock::time_point {10s};
  const auto policy = stream::live::modules_t::compile("v1 rate\nbudget_us auto_us\nsmooth phone_loss\nfec_extra 1 load - 40 *");
  auto read = [&]() {
    return controller.decide(*policy, 20, false, 120000, 1200, 0);
  };
  controller.phone(5000);
  controller.demand(start, 31250, 4000);
  EXPECT_DOUBLE_EQ(read().strength, 0.3);
  controller.phone(0xffffffffu);
  controller.demand(start + 125ms, 31250, 4000);
  EXPECT_DOUBLE_EQ(read().load, 0.875);
  EXPECT_EQ(read().percentage, 25);
  controller.resent(31250);
  controller.demand(start + 250ms, 0, 4000);
  EXPECT_GT(read().load, 0.875);
  controller.demand(start + 4s, 0, 0);
  EXPECT_DOUBLE_EQ(read().strength, 0);
  EXPECT_DOUBLE_EQ(read().load, 1);
}

TEST(VideoPacing, IndependentPoliciesAndInvalidFeedbackExpressions) {
  stream::adaptation_t controller;
  using stream::live::modules_t;
  const auto priority = modules_t::compile("v1 priority\noriginal\nkey_bonus 10");
  EXPECT_EQ(controller.decide(*priority, 20, false, 120000, 1200, 0).percentage, 17);
  const auto invalid = modules_t::compile("v1 invalid\noriginal\ncongestion 1 0 /\nfec_pct 1 0 /\nkey_bonus 1 0 /");
  EXPECT_EQ(controller.decide(*invalid, 20, true, 120000, 1200, 0).percentage, 20);
  const auto ordinary = modules_t::compile("v1 normal\noriginal\nfec_pct 12");
  EXPECT_EQ(controller.decide(*ordinary, 20, true, 120000, 1200, 0).percentage, 12);
  EXPECT_THROW(modules_t::compile("v1 bad\noriginal\nsmooth 1"), std::invalid_argument);
  EXPECT_THROW(modules_t::compile("v1 bad\noriginal\ncongestion busy"), std::invalid_argument);
  EXPECT_THROW(modules_t::compile("v1 bad\noriginal\nfec_pct 15\nfec_pct 20"), std::invalid_argument);
}

/** @brief Encode the Android 0x5513 network-order layout independently of the host parser. */
static std::string feedback_packet(std::array<std::uint32_t, 16> words) {
  std::string packet;
  for (auto word : words) {
    for (int shift : {24, 16, 8, 0}) {
      packet.push_back(static_cast<char>(word >> shift));
    }
  }
  return packet;
}

/** @brief Verify all tail timings, indefinite confirmed silence and immediate resume without frame drops. */
TEST(VideoIdle, RefinesStaticTextThenSleepsUntilAChange) {
  using enum video::change_e;
  video::idle_control_t idle;
  auto t = video::idle_control_t::clock::time_point {100s};
  EXPECT_FALSE(idle.settled());
  for (int i = 0; i < 60; ++i) {
    EXPECT_TRUE(idle.transmit(t, i == 0 ? full : unchanged, false, true));
    t += 8ms;
  }
  EXPECT_TRUE(idle.settled());
  t -= 8ms;
  for (auto delay : {32ms, 64ms, 128ms}) {
    t += delay;
    EXPECT_FALSE(idle.transmit(t - 1ms, unchanged, false, true));
    EXPECT_TRUE(idle.transmit(t, unchanged, false, true));
  }
  EXPECT_FALSE(idle.transmit(t + 10s, unchanged, false, true));
  t += 11s;
  EXPECT_TRUE(idle.transmit(t, local, false, true));
  EXPECT_FALSE(idle.transmit(t + 1ms, unchanged, false, true));
  EXPECT_TRUE(idle.transmit(t + 2ms, local, false, true));
  EXPECT_TRUE(idle.transmit(t + 3ms, unchanged, true, true));
  EXPECT_FALSE(idle.settled());
  EXPECT_TRUE(idle.transmit(t + 4ms, unchanged, false, true));
  EXPECT_TRUE(idle.transmit(t + 5ms, unknown, false, true));
}

/** @brief Scrolling keeps normal cadence until fine text settles. Local motion never waits. */
TEST(VideoIdle, PreservesScrollingRefinementsAndEveryCursorUpdate) {
  using enum video::change_e;
  video::idle_control_t idle;
  auto t = video::idle_control_t::clock::time_point {};
  for (int i = 0; i < 240; ++i) {
    EXPECT_TRUE(idle.transmit(t, i % 2 ? unchanged : full, false, true));
    t += 8ms;
  }
  for (int i = 0; i < 58; ++i) {
    EXPECT_TRUE(idle.transmit(t, unchanged, false, true));
    t += 8ms;
  }
  for (int i = 0; i < 24; ++i) {
    EXPECT_TRUE(idle.transmit(t, local, false, true));
    EXPECT_FALSE(idle.transmit(t + 8ms, unchanged, false, true));
    t += 16ms;
  }
}

/** @brief Legacy receivers and lost feedback keep a sparse refresh without waiting on a new capture. */
TEST(VideoIdle, KeepsRefreshingUnconfirmedFrames) {
  using enum video::change_e;
  video::idle_control_t idle;
  const auto t = video::idle_control_t::clock::time_point {1s};
  for (int i = 0; i < 63; ++i) {
    ASSERT_TRUE(idle.transmit(t + i * 250ms, unchanged, false, false));
  }
  const auto end = t + 63 * 250ms;
  EXPECT_FALSE(idle.transmit(end - 1ms, unchanged, false, false));
  EXPECT_TRUE(idle.transmit(end, unchanged, false, false));
  EXPECT_FALSE(idle.transmit(end + 250ms, unchanged, false, true));
  EXPECT_TRUE(idle.transmit(end + 251ms, full, false, true));
  EXPECT_TRUE(idle.transmit(end + 252ms, unchanged, false, true));
  EXPECT_TRUE(idle.transmit(end + 275ms, unchanged, false, true));
}

/** @brief Do not borrow a video slot from expensive, irregular or already inexpensive changes. */
TEST(VideoIdle, InterleavesOnlyRepeatedSharpMotionWithExpensiveSmallEdits) {
  using enum video::change_e;
  video::av1_cadence_t cadence(8000000, 35000);
  const auto broad = [&] {
    cadence.observe(full, 600000, 43, 5500000, 21000);
  };
  const auto pairs = [&](unsigned count, unsigned cost) {
    for (unsigned i = 0; i < count; ++i) {
      broad();
      cadence.observe(local, 1000, 35, 5000000, cost);
    }
  };
  EXPECT_FALSE(cadence.moving(100));
  EXPECT_FALSE(cadence.moving(2100000));
  EXPECT_TRUE(cadence.moving(600000));
  pairs(20, 18000);
  broad();
  EXPECT_FALSE(cadence.ready());
  pairs(12, 3000);
  broad();
  EXPECT_FALSE(cadence.ready());
  pairs(6, 17000);
  broad();
  ASSERT_TRUE(cadence.ready());
  cadence.drawing();
  EXPECT_FALSE(cadence.ready());
  EXPECT_TRUE(cadence.after_drawing());
  cadence.observe(local, 500000, 39, 5500000, 26000);
  EXPECT_FALSE(cadence.after_drawing());
  EXPECT_TRUE(cadence.ready());
  cadence.observe(full, 600000, 70, 5500000, 20000);
  EXPECT_FALSE(cadence.ready());
  pairs(6, 17000);
  broad();
  ASSERT_TRUE(cadence.ready());
  cadence.observe(local, 500, 36, 8500000, 18000);
  EXPECT_FALSE(cadence.ready());
  pairs(6, 17000);
  broad();
  cadence.observe(full, 500000, 41, 6000000, 29000);
  EXPECT_FALSE(cadence.ready());
  cadence.observe(unknown, 0, 0, 0, 0);
  pairs(6, 17000);
  broad();
  EXPECT_FALSE(cadence.ready());
  // Even a sharp result is not useful when it costs as much as the original pair.
  video::av1_cadence_t costly(8000000, 28000);
  for (unsigned i = 0; i < 31; ++i) {
    costly.observe(full, 600000, 43, 5500000, 12000);
    costly.observe(local, 500, 36, 5000000, 10000);
  }
  costly.observe(full, 600000, 43, 5500000, 12000);
  ASSERT_TRUE(costly.ready());
  costly.drawing();
  costly.observe(full, 600000, 38, 5500000, 21500);
  EXPECT_FALSE(costly.ready());
  EXPECT_FALSE(costly.after_drawing());
}

/** @brief Keep real pair evidence across short motion runs and expire it when tiny edits stop. */
TEST(VideoIdle, LearnsSmallEditsBetweenSeveralMotionPictures) {
  using enum video::change_e;
  for (const unsigned count : {1u, 2u, 4u}) {
    video::av1_cadence_t cadence(8000000, 28000);
    const auto move = [&] {
      cadence.observe(full, 500000, 42, 5500000, 17000);
    };
    for (unsigned i = 0; i < 60; ++i) {
      move();
    }
    for (unsigned pair = 0; pair < 4; ++pair) {
      for (unsigned i = 0; i < count; ++i) {
        move();
        EXPECT_FALSE(cadence.ready());
      }
      cadence.observe(local, 254, 33, 5000000, 15000);
    }
    for (unsigned i = 0; i < 4; ++i) {
      move();
      EXPECT_TRUE(cadence.ready());
    }
    move();
    EXPECT_FALSE(cadence.ready());
    cadence.observe(local, 254, 33, 5000000, 15000);
    move();
    ASSERT_TRUE(cadence.ready());
    cadence.drawing();
    move();
    EXPECT_TRUE(cadence.ready());
    cadence.observe(full, 500000, 62, 5500000, 17000);
    move();
    EXPECT_FALSE(cadence.ready());
  }
}

/** @brief Prevent an unfinished page, an old reference or unsupported output stats from being frozen. */
TEST(VideoIdle, PostMotionAv1DetailUsesAFullWindowAndKeepsStartupAndRecovery) {
  using enum video::change_e;
  video::av1_refinement_t quality;
  EXPECT_TRUE(quality.refining(true));
  EXPECT_FALSE(quality.refining(false));
  quality.observe(full, false, false, 37, 2000000);
  for (unsigned i = 0; i < 60; ++i) {
    quality.observe(local, false, i == 59, 37, 2000000);
    EXPECT_TRUE(quality.refining(true));
  }
  quality.observe(full, false, false, 39, 2800000);
  for (unsigned i = 1; i < 30; ++i) {
    EXPECT_TRUE(quality.refining(true));
    quality.observe(local, false, false, 37 + i % 2, 2000000 + i % 2 * 20000);
  }
  EXPECT_FALSE(quality.refining(true));
  quality.observe(local, false, false, 37, 2020001);
  EXPECT_TRUE(quality.refining(true));
  for (unsigned i = 0; i < 12; ++i) {
    quality.observe(local, false, false, 37, 2000000);
  }
  EXPECT_FALSE(quality.refining(true));
  quality.observe(local, false, false, 35, 2000000);
  EXPECT_TRUE(quality.refining(true));
  for (unsigned i = 0; i < 12; ++i) {
    quality.observe(local, false, false, 39, 2000000);
  }
  EXPECT_TRUE(quality.refining(true));
  // Newly exposed text is still resolving after sixty ordinary video pictures.
  for (unsigned i = 0; i < 144; ++i) {
    quality.observe(i ? local : full, false, i >= 59, 90 - i / 4, 30000000 - i * 170000);
    if (i >= 59) {
      EXPECT_EQ(quality.refining(false), i < 143);
    }
  }
  quality.observe(unchanged, false, true, 37, 1);
  EXPECT_FALSE(quality.refining(false));
  for (unsigned reason = 0; reason < 5; ++reason) {
    quality.observe(local, false, true, 37, UINT32_MAX);
    quality.observe(full, false, false, 37, UINT32_MAX);
    for (unsigned i = 0; i < 29; ++i) {
      quality.observe(unchanged, false, false, 37, UINT32_MAX);
    }
    ASSERT_FALSE(quality.refining(true));
    quality.observe(reason == 1 ? unknown : local, reason == 0, false, reason == 2 ? 0 : reason == 3 ? 256 :
                                                                                                       37,
                    reason == 4 ? 0 : 1);
    EXPECT_TRUE(quality.refining(true));
  }
}

namespace {
  using overlay_t = stream::local_update_channel_t;
  using mode_e = video::local_update_t::mode_e;
  using decision_e = overlay_t::decision_e;

  /** @brief Serialize the six big-endian fields emitted by Moonbeam Android. */
  std::string overlay_status(unsigned status, unsigned seq = 0, unsigned base = 101, unsigned width = 65, unsigned height = 33) {
    return feedback_packet({1, status, seq, base, width, height}).substr(0, 24);
  }

  /** @brief Generate a header-only update restoring the unmodified base. */
  video::local_update_t clear_update(mode_e mode = mode_e::start) {
    video::local_update_t result;
    result.mode = mode;
    result.size = result.header;
    result.data[3] = 1;
    result.data[13] = 65;
    result.data[15] = 33;
    return result;
  }

  /** @brief Compare actual Android control vectors with the host parser, including a lost intermediate ACK. */
  TEST(LocalUpdates, AndroidRendererFeedbackAndClear) {
    using enum video::change_e;
    overlay_t channel(65, 33, 1392, 33962, 120);
    const auto start = overlay_t::clock::time_point {30s};
    EXPECT_EQ(channel.prepare(start), mode_e::off);
    EXPECT_EQ(channel.submit(start, 101, local, clear_update(), false), decision_e::video);
    EXPECT_FALSE(channel.accept("", start));
    EXPECT_FALSE(channel.accept(overlay_status(1) + "x", start));
    auto wrong = overlay_status(1);
    wrong[3] = 5;
    EXPECT_FALSE(channel.accept(wrong, start));
    EXPECT_FALSE(channel.accept(overlay_status(4), start));
    EXPECT_FALSE(channel.accept(overlay_status(1, 5), start));
    EXPECT_FALSE(channel.accept(overlay_status(1, 0, 0), start));
    EXPECT_FALSE(channel.accept(overlay_status(1, 0, 101, 64), start));
    EXPECT_FALSE(channel.accept(overlay_status(1, 0, 101, 65, 32), start));
    EXPECT_FALSE(channel.accept(overlay_status(2, 1), start));
    ASSERT_TRUE(channel.accept(overlay_status(1), start));
    EXPECT_EQ(channel.prepare(start), mode_e::start);
    EXPECT_EQ(channel.submit(start, 0, local, clear_update(), false), decision_e::video);
    for (unsigned i = 1; i <= 10; ++i) {
      const auto now = start + i * 8ms;
      ASSERT_EQ(channel.submit(now, 101, local, clear_update(channel.prepare(now)), false), decision_e::patch);
      EXPECT_EQ(channel.prepare(now), mode_e::extend);
      EXPECT_FALSE(channel.accept(overlay_status(2, i), now));
      ASSERT_TRUE(channel.service(now + 1ms, 12, [i](std::string_view body) {
        EXPECT_EQ(body.size(), 20u);
        EXPECT_EQ(body, feedback_packet({1, i, 101, 0x00410021, 0}).substr(0, 20));
        return true;
      }));
      if (i == 5) {
        EXPECT_TRUE(channel.accept(overlay_status(2, 4), now + 2ms));
      }
    }
    EXPECT_FALSE(channel.accept(overlay_status(2, 10, 100), start + 81ms));
    EXPECT_FALSE(channel.accept(overlay_status(2, 11), start + 81ms));
    EXPECT_TRUE(channel.accept(overlay_status(2, 9), start + 82ms));
    EXPECT_FALSE(channel.accept(overlay_status(2, 9), start + 83ms));
    EXPECT_TRUE(channel.accept(overlay_status(2, 10), start + 86ms));
    EXPECT_EQ(channel.submit(start + 2s, 101, unchanged, {}, false), decision_e::hold);
    EXPECT_TRUE(channel.service(start + 2s, 15, [](auto) {
      ADD_FAILURE() << "Already drawn";
      return false;
    }));
    const auto totals = channel.counters();
    EXPECT_EQ(totals.queued_us, 10000u);
    EXPECT_EQ(totals.packets, 10u);
    EXPECT_EQ(totals.bytes, 480u);
    EXPECT_EQ(totals.applied, 3u);
    EXPECT_EQ(totals.ack_us, 26000u);
    // The last actual draw at +86 ms supersedes the initial heartbeat.
    EXPECT_EQ(channel.submit(start + 2585ms, 101, unchanged, {}, false), decision_e::hold);
    EXPECT_EQ(channel.submit(start + 2586ms, 101, unchanged, {}, false), decision_e::restore);
    EXPECT_EQ(channel.prepare(start + 2586ms), mode_e::off);
    EXPECT_FALSE(channel.accept(overlay_status(1), start + 2600ms));
  }

  /** @brief Missed changes cannot consume the recovery window forever. */
  TEST(LocalUpdates, RetriesOnlyNewestThenRestoresOnIdleOrDuringMotion) {
    using enum video::change_e;
    const auto start = overlay_t::clock::time_point {30s};
    for (const auto change : {local, unchanged}) {
      overlay_t channel(65, 33, 1392, 33962, 120);
      ASSERT_TRUE(channel.accept(overlay_status(1), start));
      EXPECT_EQ(channel.submit(start, 101, local, clear_update(), false), decision_e::patch);
      EXPECT_EQ(channel.submit(start + 2ms, 101, local, clear_update(mode_e::extend), false), decision_e::patch);
      auto send = [](std::string_view body) {
        EXPECT_EQ(body[7], 2);
        return true;
      };
      for (auto delay : {1ms, 3ms, 18ms, 20ms, 37ms, 41ms}) {
        EXPECT_TRUE(channel.service(start + delay, 5, send));
      }
      EXPECT_EQ(channel.counters().packets, 3u);
      EXPECT_EQ(channel.counters().coalesced, 1u);
      EXPECT_EQ(channel.counters().retries, 2u);
      EXPECT_FALSE(channel.accept(overlay_status(2, 1), start + 42ms));
      EXPECT_EQ(channel.submit(start + 44ms, 101, change, clear_update(mode_e::extend), false), change == local ? decision_e::patch : decision_e::hold);
      EXPECT_FALSE(channel.service(start + 45ms, 10, send));
      EXPECT_EQ(channel.submit(start + 45ms, 101, change, {}, false), decision_e::restore);
      EXPECT_EQ(channel.counters().restored, 1u);
      EXPECT_EQ(channel.counters().expired, 1u);
      EXPECT_EQ(channel.prepare(start + 999ms), mode_e::off);
      EXPECT_EQ(channel.prepare(start + 1100ms), mode_e::off);
      EXPECT_TRUE(channel.accept(overlay_status(1, 0, 102), start + 1100ms));
      EXPECT_EQ(channel.prepare(start + 1100ms), mode_e::start);
      EXPECT_FALSE(channel.accept(overlay_status(2, 2), start + 1101ms));
    }
  }

  /** @brief A repeatedly stalled UI returns to video, even if each individual confirmation beats its deadline. */
  TEST(LocalUpdates, FallsBackAfterSlowDrawsWithoutConfusingNetworkRttWithDrawTime) {
    const auto t = overlay_t::clock::time_point {20s};
    overlay_t channel(65, 33, 1024, 45000, 120);
    ASSERT_TRUE(channel.accept(overlay_status(1), t));
    for (unsigned i = 1; i <= 8; ++i) {
      const auto now = t + 55ms * i;
      ASSERT_EQ(channel.submit(now, 101, video::change_e::local, clear_update(channel.prepare(now)), false), decision_e::patch);
      ASSERT_TRUE(channel.service(now, i <= 4 ? 26 : 7, [](auto) {
        return true;
      }));
      ASSERT_TRUE(channel.accept(overlay_status(2, i), now + 32ms));
      EXPECT_EQ(channel.counters().slow, i == 8 ? 1u : 0u);
    }
    EXPECT_EQ(channel.submit(t + 480ms, 101, video::change_e::unchanged, {}, false), decision_e::restore);
    EXPECT_FALSE(channel.accept(overlay_status(1, 0, 102), t + 3s));
    EXPECT_TRUE(channel.accept(overlay_status(1, 0, 102), t + 4s));
    EXPECT_EQ(channel.prepare(t + 4s), mode_e::start);
  }

  /** @brief Negotiation extends the initial text refinement once, without delaying changed inputs. */
  TEST(LocalUpdates, PreservesDetailOnAReferenceThatWillRemainOnScreen) {
    video::idle_control_t idle;
    const auto t = overlay_t::clock::time_point {5s};
    for (unsigned i = 0; i < 84; ++i) {
      if (i >= 20) {
        idle.prepare_overlay();
      }
      EXPECT_FALSE(idle.settled());
      EXPECT_TRUE(idle.transmit(t + 8ms * i, i == 0 ? video::change_e::full : video::change_e::unchanged, false, true));
    }
    idle.prepare_overlay();
    EXPECT_TRUE(idle.settled());
  }

  /** @brief Every form of reference damage must get back to normal video without a new desktop event. */
  TEST(LocalUpdates, GuardReferenceLifetimeAndTransportBudget) {
    using enum video::change_e;
    const auto t = overlay_t::clock::time_point {10s};
    overlay_t insufficient(65, 33, 1024, 50, 120);
    ASSERT_TRUE(insufficient.accept(overlay_status(1), t));
    EXPECT_EQ(insufficient.prepare(t), mode_e::off);
    overlay_t small_mtu(65, 33, 1392, 45000, 120);
    ASSERT_TRUE(small_mtu.accept(overlay_status(1), t, 844));
    auto packet = clear_update();
    packet.size = 845;
    EXPECT_EQ(small_mtu.submit(t, 101, local, packet, false), decision_e::video);
    EXPECT_EQ(small_mtu.counters().rejected, 0u);
    --packet.size;
    EXPECT_EQ(small_mtu.submit(t, 101, local, packet, false), decision_e::patch);
    for (unsigned i = 1; i <= 4; ++i) {
      packet.size = 845;
      packet.mode = small_mtu.prepare(t + i * 8ms);
      EXPECT_EQ(small_mtu.submit(t + i * 8ms, 100 + i, local, packet, false), decision_e::video);
    }
    EXPECT_EQ(small_mtu.prepare(t + 91ms), mode_e::off);
    EXPECT_EQ(small_mtu.prepare(t + 92ms), mode_e::start);
    for (unsigned reason = 0; reason < 7; ++reason) {
      overlay_t channel(65, 33, 1024, 45000, 120);
      ASSERT_TRUE(channel.accept(overlay_status(1), t));
      auto large = clear_update();
      large.size = 925;
      EXPECT_EQ(channel.submit(t, 101, local, large, false), decision_e::video);
      EXPECT_EQ(channel.submit(t, 101, local, clear_update(mode_e::extend), false), decision_e::video);
      ASSERT_EQ(channel.submit(t, 101, local, clear_update(), false), decision_e::patch);
      if (reason == 0) {
        EXPECT_TRUE(channel.accept(overlay_status(3, 9), t + 1ms));
      } else if (reason == 1) {
        EXPECT_FALSE(channel.service(t + 1ms, 12, [](auto) {
          return false;
        }));
      } else if (reason == 2) {
        EXPECT_TRUE(channel.accept(overlay_status(1, 0, 102), t + 1ms));
      }
      const auto change = reason == 5 ? full : reason == 6 ? local :
                                                             unchanged;
      EXPECT_EQ(channel.submit(t + 2ms, reason == 4 ? 102 : 101, change, {}, reason == 3), reason < 5 ? decision_e::restore : decision_e::video);
      EXPECT_EQ(channel.submit(t + 3ms, 102, unchanged, {}, false), decision_e::video);
    }
  }

  /** @brief A draw receipt can arrive after video has replaced it. Count it once without authorizing a new base. */
  TEST(LocalUpdates, AccountsForPreviousDrawsWithoutReactivatingTheRetiredBase) {
    using enum video::change_e;
    overlay_t channel(65, 33, 1024, 45000, 120);
    const auto t = overlay_t::clock::time_point {10s};
    const auto sent = [](auto) {
      return true;
    };
    ASSERT_TRUE(channel.accept(overlay_status(1), t));
    ASSERT_EQ(channel.submit(t, 101, local, clear_update(), false), decision_e::patch);
    ASSERT_TRUE(channel.service(t, 10, sent));
    ASSERT_EQ(channel.submit(t + 8ms, 101, local, {}, false), decision_e::video);
    ASSERT_EQ(channel.submit(t + 16ms, 102, local, clear_update(), false), decision_e::patch);
    ASSERT_TRUE(channel.service(t + 16ms, 10, sent));
    EXPECT_FALSE(channel.accept(overlay_status(2, 1, 102), t + 24ms));
    EXPECT_TRUE(channel.accept(overlay_status(2, 1, 101), t + 25ms));
    EXPECT_FALSE(channel.accept(overlay_status(2, 1, 101), t + 26ms));
    EXPECT_EQ(channel.counters().retired, 1u);
    EXPECT_EQ(channel.counters().retired_us, 25000u);
    EXPECT_EQ(channel.counters().applied, 0u);
    EXPECT_EQ(channel.submit(t + 61ms, 102, unchanged, {}, false), decision_e::restore);
    EXPECT_TRUE(channel.accept(overlay_status(2, 2, 102), t + 62ms));
    EXPECT_EQ(channel.counters().retired, 2u);
    EXPECT_EQ(channel.prepare(t + 2s), mode_e::off);
    ASSERT_TRUE(channel.accept(overlay_status(1, 0, 103), t + 2s));
    ASSERT_EQ(channel.submit(t + 2s, 103, local, clear_update(), false), decision_e::patch);
    ASSERT_TRUE(channel.service(t + 2s, 10, sent));
    channel.retire();
    EXPECT_EQ(channel.prepare(t + 2s), mode_e::off);
    EXPECT_FALSE(channel.service(t + 2030ms, 10, sent));
    EXPECT_TRUE(channel.accept(overlay_status(2, 3, 103), t + 2030ms));
    EXPECT_EQ(channel.prepare(t + 2030ms), mode_e::off);
  }

  /** @brief Phone RTT accounts for the return trip and a real draw renews the surface during a lost heartbeat. */
  TEST(LocalUpdates, UsesFreshPhoneRttAndRenderProgressWithoutWaitingForFeedback) {
    const auto start = overlay_t::clock::time_point {3s};
    overlay_t channel(65, 33, 1024, 45000, 120);
    ASSERT_TRUE(channel.accept(overlay_status(1), start));
    channel.observe_rtt(1400, start + 1900ms);
    channel.observe_rtt(0, start + 1901ms);
    channel.observe_rtt(UINT32_MAX, start + 1902ms);
    for (unsigned i = 1; i <= 10; ++i) {
      const auto now = start + 2s + i * 65ms;
      ASSERT_EQ(channel.submit(now, 101, video::change_e::local, clear_update(channel.prepare(now)), false), decision_e::patch);
      ASSERT_TRUE(channel.service(now, 5, [](auto) {
        return true;
      }));
      ASSERT_TRUE(channel.accept(overlay_status(2, i), now + (i <= 4 ? 36ms : 29ms)));
    }
    EXPECT_EQ(channel.counters().applied, 10u);
    EXPECT_EQ(channel.counters().slow, 0u);
    EXPECT_EQ(channel.prepare(start + 4800ms), mode_e::extend);
    EXPECT_EQ(channel.prepare(start + 5200ms), mode_e::off);
  }

  /** @brief Generate the v2 renderer's READY, APPLIED, RESET and selective repair bodies. */
  std::string adaptive_status(unsigned status, unsigned seq = 0, unsigned frame = 101, unsigned w = 65, unsigned h = 33) {
    return feedback_packet({2, status, seq, frame, w, h}).substr(0, 24);
  }

  /** @brief READY must describe the active color surface, even for delayed heartbeats across reinitialization. */
  TEST(LocalUpdates, HdrRequiresAnExplicitMatchingRendererAndDropsOldWorkOnModeChanges) {
    using color_t = video::local_update_t::color_e;
    const auto now = overlay_t::clock::time_point {12s};
    overlay_t channel(3392, 2400, 900, 80000, 120);
    const auto ready = [](unsigned version, unsigned surface) {
      return feedback_packet({version, 1, surface, 101, 3392, 2400}).substr(0, 24);
    };
    video::local_update_t patch;
    channel.set_hdr(true);
    for (unsigned legacy : {1U, 2U, 3U}) {
      EXPECT_FALSE(channel.accept(ready(legacy, 0), now));
      EXPECT_FALSE(channel.accept(ready(legacy, 1), now));
    }
    EXPECT_FALSE(channel.accept(ready(4, 0), now));
    EXPECT_FALSE(channel.accept(ready(4, 2), now));
    EXPECT_EQ(channel.prepare(now, &patch), mode_e::off);
    ASSERT_TRUE(channel.accept(ready(4, 1), now));
    channel.set_hdr(true);
    patch.mode = channel.prepare(now, &patch);
    EXPECT_EQ(patch.mode, mode_e::start);
    ASSERT_TRUE(patch.adaptive && patch.patterns);
    ASSERT_EQ(patch.color, color_t::hdr);
    patch.size = patch.adaptive_header;
    patch.data[3] = 4;
    EXPECT_EQ(channel.submit(now, 101, video::change_e::local, patch, false), decision_e::video);
    patch.data[19] = patch.hdr_flag;
    patch.data[3] = 3;
    EXPECT_EQ(channel.submit(now, 101, video::change_e::local, patch, false), decision_e::video);
    patch.data[3] = 4;
    ASSERT_EQ(channel.submit(now, 101, video::change_e::local, patch, false), decision_e::patch);
    channel.set_hdr(false);
    EXPECT_FALSE(channel.service(now, 7, [](auto) {
      ADD_FAILURE() << "A pending PQ update survived the SDR switch";
      return false;
    }));
    EXPECT_EQ(channel.prepare(now), mode_e::off);
    EXPECT_FALSE(channel.accept(ready(3, 0), now));
    EXPECT_FALSE(channel.accept(ready(4, 1), now));
    ASSERT_TRUE(channel.accept(ready(4, 0), now));
    EXPECT_EQ(channel.submit(now, 101, video::change_e::local, patch, false), decision_e::video);
    patch.mode = channel.prepare(now, &patch);
    ASSERT_EQ(patch.color, color_t::sdr);
    EXPECT_EQ(patch.reference, 0u);
    EXPECT_EQ(patch.serial, 2u);
    patch.data[19] = 0;
    ASSERT_EQ(channel.submit(now, 101, video::change_e::local, patch, false), decision_e::patch);
    EXPECT_TRUE(channel.service(now, 7, [](std::string_view packet) {
      EXPECT_EQ(packet[3], 4);
      EXPECT_EQ(packet[19], 0);
      return true;
    }));
    channel.retire();
    channel.set_hdr(true);
    EXPECT_EQ(channel.prepare(now), mode_e::off);
    EXPECT_TRUE(channel.accept(ready(4, 1), now));
    EXPECT_EQ(channel.prepare(now, &patch), mode_e::start);
    EXPECT_EQ(patch.color, color_t::hdr);
    EXPECT_EQ(patch.serial, 3u);
    EXPECT_EQ(patch.reference, 0u);
  }

  /** @brief A responsive compositor must not spend three seconds in video for a few milliseconds of ACK jitter. */
  TEST(LocalUpdates, TimesContinuousDrawsOnTheReceiverWithoutExtendingRealStalls) {
    using namespace std::chrono_literals;
    const auto start = overlay_t::clock::time_point {100s};
    const auto feedback = [](unsigned kind, unsigned serial) {
      return feedback_packet({4, kind, serial, 117, 3392, 2400}).substr(0, 24);
    };
    const auto run = [&](bool hdr, stream::renderer_sample_t sample, std::chrono::milliseconds lag, unsigned steps, bool renew) {
      overlay_t channel(3392, 2400, 900, 80000, 120);
      channel.set_hdr(hdr);
      EXPECT_TRUE(channel.accept(feedback(1, hdr), start, 844));
      video::local_update_t patch;
      patch.size = patch.adaptive_header;
      patch.data[3] = 4;
      patch.data[19] = hdr ? patch.hdr_flag : 0;
      for (unsigned i = 0; i < steps; ++i) {
        const auto now = start + i * 50ms;
        if (i == 20 || (renew && i && i % 20 == 0)) {
          ++sample.sequence;
          channel.observe_renderer(sample, now);
        }
        patch.mode = channel.prepare(now, &patch);
        if (patch.mode == mode_e::off) {
          EXPECT_EQ(channel.submit(now, 117, video::change_e::unchanged, {}, false), decision_e::restore);
          break;
        }
        EXPECT_EQ(channel.submit(now, 117, video::change_e::local, patch, false), decision_e::patch);
        EXPECT_TRUE(channel.service(now, 12, [](auto) {
          return true;
        }));
        EXPECT_TRUE(channel.accept(feedback(2, patch.serial), now + lag));
      }
      return channel.counters();
    };
    stream::renderer_sample_t phone {};
    phone.timed = true;
    phone.window_ms = 1000;
    phone.throttle = 32;
    phone.received = phone.drawn = phone.committed = 20;
    phone.patch_mean_us = phone.work_mean_us = 16258;
    phone.patch_p95_us = phone.work_p95_us = 17574;
    for (const bool hdr : {false, true}) {
      const auto ok = run(hdr, phone, 32ms, 100, true);
      EXPECT_EQ(ok.applied, 100u);
      EXPECT_EQ(ok.timely, 96u);
      EXPECT_EQ(ok.restored, 0u);
      EXPECT_EQ(ok.slow, 0u);
      EXPECT_EQ(run(hdr, phone, 39ms, 12, true).slow, 1u);
      EXPECT_EQ(run(hdr, phone, 32ms, 60, false).slow, 1u);
    }
    const auto check = [&](stream::renderer_sample_t bad) {
      const auto stats = run(true, bad, 32ms, 30, true);
      EXPECT_EQ(stats.slow, 1u);
      EXPECT_EQ(stats.restored, 1u);
      EXPECT_EQ(stats.applied, 24u);
    };
    auto bad = phone;
    bad.committed = 16;
    check(bad);
    bad = phone;
    bad.resets = 1;
    check(bad);
    bad = phone;
    bad.timed = false;
    check(bad);
    bad = phone;
    bad.patch_p95_us = 24000;
    check(bad);
    bad = phone;
    bad.patch_mean_us = bad.patch_p95_us = 19000;
    check(bad);
    bad = phone;
    bad.superseded = 3;
    check(bad);
  }

  /** @brief A 120 Hz sequence with four overlapping submissions stays local until real progress stops. */
  TEST(LocalUpdates, SustainsHdrWithoutInjectingPeriodicVideoFrames) {
    const auto start = overlay_t::clock::time_point {70s};
    const auto status = [](unsigned kind, unsigned serial) {
      return feedback_packet({4, kind, serial, 117, 3392, 2400}).substr(0, 24);
    };
    overlay_t channel(3392, 2400, 900, 80000, 120);
    channel.set_hdr(true);
    video::local_update_t patch;
    patch.size = patch.adaptive_header + 13;
    patch.data[3] = 4;
    patch.data[19] = patch.hdr_flag;
    stream::renderer_sample_t phone {};
    phone.timed = true;
    phone.throttle = 32;
    phone.window_ms = 1000;
    phone.received = 120;
    phone.drawn = phone.committed = 118;
    phone.superseded = 1;
    phone.patch_mean_us = phone.work_mean_us = 20954;
    phone.patch_p95_us = phone.work_p95_us = 23575;
    for (unsigned i = 0; i < 720; ++i) {
      const auto now = start + std::chrono::microseconds(i * 1000000ull / 120);
      if (i % 120 == 0) {
        ASSERT_TRUE(channel.accept(status(1, 1), now, 844));
        if (i) {
          ++phone.sequence;
          channel.observe_renderer(phone, now);
        }
      }
      if (i >= 4) {
        ASSERT_TRUE(channel.accept(status(2, i - 3), now));
      }
      patch.mode = channel.prepare(now, &patch);
      ASSERT_EQ(patch.mode, i ? mode_e::extend : mode_e::start);
      ASSERT_EQ(patch.budget, 65536u);
      ASSERT_EQ(channel.submit(now, 117, video::change_e::local, patch, false), decision_e::patch);
      ASSERT_TRUE(channel.service(now, 12, [](auto) {
        return true;
      }));
    }
    const auto counts = channel.counters();
    EXPECT_EQ(counts.snapshots, 720u);
    EXPECT_EQ(counts.applied, 716u);
    EXPECT_EQ(counts.timely, 712u);
    EXPECT_EQ(counts.slow, 0u);
    EXPECT_EQ(channel.submit(start + 6050ms, 117, video::change_e::unchanged, {}, false), decision_e::restore);
    EXPECT_EQ(channel.counters().expired, 1u);
  }

  /** @brief Only one transient hiccup can use a short video break before normal backoff is mandatory. */
  TEST(LocalUpdates, RelievesTransientPressureOnceAndHonorsPersistentStalls) {
    const auto start = overlay_t::clock::time_point {70s};
    overlay_t channel(3392, 2400, 900, 80000, 120);
    const auto status = [](unsigned kind, unsigned serial, unsigned frame) {
      return feedback_packet({4, kind, serial, frame, 3392, 2400}).substr(0, 24);
    };
    ASSERT_TRUE(channel.accept(status(1, 0, 117), start, 844));
    stream::renderer_sample_t phone {};
    phone.timed = true;
    phone.window_ms = 1000;
    phone.received = phone.drawn = phone.committed = 120;
    phone.patch_mean_us = 17000;
    phone.patch_p95_us = 21000;
    channel.observe_renderer(phone, start);
    video::local_update_t patch;
    patch.size = patch.adaptive_header;
    patch.data[3] = 4;
    const auto draw = [&](unsigned first, unsigned last, unsigned frame) {
      for (unsigned i = first; i <= last; ++i) {
        const auto now = start + i * 50ms;
        patch.mode = channel.prepare(now, &patch);
        ASSERT_EQ(channel.submit(now, frame, video::change_e::local, patch, false), decision_e::patch);
        ASSERT_TRUE(channel.service(now, 12, [](auto) {
          return true;
        }));
        ASSERT_TRUE(channel.accept(status(2, patch.serial, frame), now + 40ms));
      }
    };
    draw(1, 8, 117);
    EXPECT_EQ(channel.counters().pauses, 1u);
    EXPECT_EQ(channel.counters().slow, 0u);
    patch.mode = channel.prepare(start + 450ms, &patch);
    EXPECT_EQ(patch.mode, mode_e::off);
    EXPECT_EQ(channel.submit(start + 450ms, 117, video::change_e::local, patch, false), decision_e::video);
    EXPECT_EQ(channel.prepare(start + 476ms), mode_e::start);
    draw(10, 13, 118);
    EXPECT_EQ(channel.counters().pauses, 1u);
    EXPECT_EQ(channel.counters().slow, 1u);
    EXPECT_EQ(channel.submit(start + 700ms, 118, video::change_e::unchanged, {}, false), decision_e::restore);
    EXPECT_FALSE(channel.accept(status(1, 0, 119), start + 2s));
    EXPECT_TRUE(channel.accept(status(1, 0, 119), start + 4s));
  }

  /** @brief Separate a crowded bitmap from ongoing detail work and a command stream that did not fit. */
  TEST(LocalUpdates, DistinguishesVideoFallbackReasonsWithoutCountingRecovery) {
    const auto now = overlay_t::clock::time_point {40s};
    overlay_t channel(3392, 2400, 900, 80000, 120);
    channel.set_hdr(true);
    ASSERT_TRUE(channel.accept(feedback_packet({4, 1, 1, 105, 3392, 2400}).substr(0, 24), now, 844));
    video::local_update_t update;
    for (unsigned i = 0; i < 4; ++i) {
      update.mode = channel.prepare(now, &update);
      ASSERT_EQ(update.bitmap_pixels, 0u);
      update.changed_pixels = 100;
      update.bitmap_pixels = i < 2 ? update.max_pixels + 1 : 100;
      update.refining = i == 1;
      EXPECT_EQ(channel.submit(now, 105, video::change_e::local, update, i == 3), decision_e::video);
    }
    const auto stats = channel.counters();
    EXPECT_EQ(stats.compared_video, 3u);
    EXPECT_EQ(stats.atlas_full, 1u);
    EXPECT_EQ(stats.refining, 1u);
    EXPECT_EQ(stats.no_fit, 1u);
  }

  /** @brief HDR keeps selective repair, pattern references, the shared budget and the single-frame mixing limit. */
  TEST(LocalUpdates, HdrPatternUpdatesCarryTheSameRepairAndTimingContracts) {
    using enum video::change_e;
    const auto now = overlay_t::clock::time_point {40s};
    overlay_t channel(3392, 2400, 900, 80000, 120);
    channel.set_hdr(true);
    const auto status = [](unsigned kind, unsigned serial, unsigned w = 3392, unsigned h = 2400) {
      return feedback_packet({4, kind, serial, 105, w, h}).substr(0, 24);
    };
    ASSERT_TRUE(channel.accept(status(1, 1), now, 844));
    channel.observe_video(3500, false, false, now, 300);
    video::local_update_t update;
    update.mode = channel.prepare(now, &update);
    ASSERT_EQ(update.budget, 3200u);
    update.data[3] = 4;
    update.data[19] = update.hdr_flag | 1;
    update.size = 1024;
    update.changed_pixels = 4096;
    update.pattern_count = 1;
    ASSERT_EQ(channel.submit(now, 105, full, update, false), decision_e::patch);
    unsigned packets = 0;
    const auto check = [&](std::string_view packet) {
      EXPECT_EQ(packet[3], 4);
      EXPECT_EQ(packet[19], 5);
      EXPECT_EQ(packet[31], 2);
      EXPECT_LE(packet.size(), 832u);
      ++packets;
      return true;
    };
    ASSERT_TRUE(channel.service(now, 10, check));
    ASSERT_TRUE(channel.accept(status(4, 1, 1, 0), now + 4ms));
    ASSERT_TRUE(channel.service(now + 5ms, 10, check));
    EXPECT_EQ(packets, 3u);
    ASSERT_TRUE(channel.accept(status(2, 1), now + 9ms));
    EXPECT_EQ(channel.counters().patterned, 1u);
    EXPECT_EQ(channel.counters().repairs, 1u);
    EXPECT_EQ(channel.prepare(now + 10ms, &update), mode_e::extend);
    EXPECT_EQ(update.reference, 1u);
    EXPECT_EQ(channel.submit(now + 10ms, 105, full, update, true), decision_e::video);
    stream::renderer_sample_t phone {};
    phone.throttle = 32;
    phone.video_count = 120;
    phone.video_p95_us = 10000;
    channel.observe_renderer(phone, now + 12ms);
    update.mode = channel.prepare(now + 15ms, &update);
    EXPECT_TRUE(update.interleaved);
    // The 900-byte video datagram leaves only 800 bytes after the common wire allowance.
    update.size = 901 - overlay_t::overhead;
    EXPECT_EQ(channel.submit(now + 15ms, 106, local, update, false), decision_e::video);
    update.size = 900 - overlay_t::overhead;
    ASSERT_EQ(channel.submit(now + 16ms, 106, local, update, false), decision_e::patch);
    EXPECT_EQ(channel.submit(now + 24ms, 106, unchanged, update, false), decision_e::restore);
  }

  /** @brief Protocol 3 retains authenticated slices, selective repair and an immutable renderer version. */
  TEST(LocalUpdates, PatternRendererKeepsAdaptiveTransportAndRejectsVersionChanges) {
    using enum video::change_e;
    const auto now = overlay_t::clock::time_point {12s};
    overlay_t channel(65, 33, 1392, 33962, 120);
    auto message = [](unsigned status, unsigned id = 0, unsigned width = 65, unsigned height = 33) {
      return feedback_packet({3, status, id, 101, width, height}).substr(0, 24);
    };
    ASSERT_TRUE(channel.accept(message(1), now, 844));
    EXPECT_FALSE(channel.accept(adaptive_status(1), now));
    channel.observe_video(2400, false, false, now, 600);
    video::local_update_t update;
    update.mode = channel.prepare(now, &update);
    ASSERT_TRUE(update.adaptive && update.patterns);
    ASSERT_EQ(update.budget, 1800u);
    update.changed_pixels = 1024;
    update.size = 1600;
    EXPECT_EQ(channel.submit(now, 101, full, update, false), decision_e::video);
    EXPECT_EQ(channel.counters().video_pixels, 1024u);
    EXPECT_EQ(channel.counters().compared_video, 1u);
    update.changed_pixels = 0;
    update.patterns = false;
    update.size = 1000;
    EXPECT_EQ(channel.submit(now, 101, full, update, false), decision_e::video);
    update.patterns = true;
    update.data[3] = 3;
    update.changed_pixels = 1000;
    update.pattern_count = 1;
    ASSERT_EQ(channel.submit(now, 101, full, update, false), decision_e::patch);
    auto send = [](std::string_view packet) {
      EXPECT_EQ(packet[3], 3);
      EXPECT_EQ(packet[31], 2);
      return true;
    };
    ASSERT_TRUE(channel.service(now, 10, send));
    EXPECT_FALSE(channel.accept(adaptive_status(4, 1, 101, 1, 0), now + 2ms));
    ASSERT_TRUE(channel.accept(message(4, 1, 1, 0), now + 4ms));
    ASSERT_TRUE(channel.service(now + 5ms, 10, send));
    ASSERT_TRUE(channel.accept(message(2, 1), now + 9ms));
    EXPECT_EQ(channel.counters().patterned, 1u);
    EXPECT_EQ(channel.counters().patch_pixels, 1000u);
    EXPECT_EQ(channel.counters().repairs, 1u);
    EXPECT_EQ(channel.prepare(now + 10ms, &update), mode_e::extend);
    EXPECT_EQ(update.pattern_count, 0u);
    EXPECT_EQ(update.changed_pixels, 0u);
    EXPECT_EQ(update.reference, 1u);
  }

  /** @brief A one-slot edit requires a healthy renderer and always releases its base on the next capture. */
  TEST(LocalUpdates, InterleavedDrawingCannotFreezeVideoOrRunOnAStalledPhone) {
    using enum video::change_e;
    const auto now = overlay_t::clock::time_point {20s};
    const auto ready = feedback_packet({3, 1, 0, 101, 65, 33}).substr(0, 24);
    overlay_t channel(65, 33, 1392, 33962, 120);
    video::local_update_t update;
    ASSERT_TRUE(channel.accept(ready, now, 844));
    update.mode = channel.prepare(now, &update);
    EXPECT_FALSE(update.interleaved);
    stream::renderer_sample_t phone {};
    phone.throttle = 32;
    phone.video_count = 120;
    phone.video_p95_us = 10000;
    channel.observe_renderer(phone, now);
    update.mode = channel.prepare(now, &update);
    ASSERT_TRUE(update.interleaved);
    update.data[3] = 3;
    update.size = 833;
    EXPECT_EQ(channel.submit(now, 101, local, update, false), decision_e::video);
    update.size = 80;
    ASSERT_EQ(channel.submit(now, 101, local, update, false), decision_e::patch);
    ASSERT_TRUE(channel.service(now, 5, [](auto) {
      return true;
    }));
    EXPECT_EQ(channel.counters().interleaved, 1u);
    EXPECT_EQ(channel.prepare(now + 8ms, &update), mode_e::extend);
    EXPECT_FALSE(update.interleaved);
    EXPECT_EQ(channel.submit(now + 8ms, 101, unchanged, update, false), decision_e::restore);
    update.mode = channel.prepare(now + 16ms, &update);
    ASSERT_EQ(channel.submit(now + 16ms, 102, local, update, false), decision_e::patch);
    EXPECT_EQ(channel.submit(now + 24ms, 102, full, update, false), decision_e::video);
    channel.observe_video(15000, false, true, now + 25ms);
    channel.prepare(now + 30ms, &update);
    EXPECT_FALSE(update.interleaved);
    channel.prepare(now + 1100ms, &update);
    EXPECT_TRUE(update.interleaved);
    channel.prepare(now + 1500ms, &update);
    EXPECT_FALSE(update.interleaved);
    phone.received = 10;
    phone.committed = 6;
    channel.observe_renderer(phone, now + 1600ms);
    channel.prepare(now + 1700ms, &update);
    EXPECT_FALSE(update.interleaved);
    phone.committed = 10;
    ASSERT_TRUE(channel.accept(ready, now + 6s, 844));
    channel.observe_renderer(phone, now + 6s);
    channel.prepare(now + 6599ms, &update);
    EXPECT_FALSE(update.interleaved);
    channel.prepare(now + 6600ms, &update);
    EXPECT_TRUE(update.interleaved);
    phone.video_p95_us = 25000;
    channel.observe_renderer(phone, now + 7s);
    channel.prepare(now + 7s, &update);
    EXPECT_FALSE(update.interleaved);
  }

  /** @brief Throttle on the ACK link does not imply a blocked renderer or require stopping the forward path. */
  TEST(LocalUpdates, UsesActualPresentationPressureOnAnAsymmetricLink) {
    using enum video::change_e;
    const auto t = overlay_t::clock::time_point {20s};
    const auto ready = feedback_packet({3, 1, 0, 101, 65, 33}).substr(0, 24);
    overlay_t channel(65, 33, 1392, 33962, 120);
    ASSERT_TRUE(channel.accept(ready, t, 844));
    stream::renderer_sample_t phone {};
    phone.video_count = 60;
    phone.video_mean_us = 8500;
    phone.video_p95_us = 10600;
    phone.throttle = 6;
    channel.observe_renderer(phone, t);
    video::local_update_t update;
    update.mode = channel.prepare(t, &update);
    ASSERT_TRUE(update.interleaved);
    update.size = 82;
    update.data[3] = 3;
    ASSERT_EQ(channel.submit(t, 101, local, update, false), decision_e::patch);
    ASSERT_TRUE(channel.service(t, 14, [](auto) {
      return true;
    }));
    EXPECT_EQ(channel.submit(t + 8ms, 101, full, {}, false), decision_e::video);
    phone.committed = phone.received = 12;
    phone.patch_mean_us = 17200;
    phone.patch_p95_us = 22500;
    channel.observe_renderer(phone, t + 1s);
    channel.prepare(t + 1s, &update);
    EXPECT_TRUE(update.interleaved);
    // The same timing without waiting for a video base is a genuine slow draw.
    channel.observe_renderer(phone, t + 2s);
    channel.prepare(t + 2s, &update);
    EXPECT_FALSE(update.interleaved);
  }

  /** @brief Only the next healthy report may clear a mild timeout, including a draw spanning two reports. */
  TEST(LocalUpdates, InterleavedRecheckRequiresTheExactOutstandingDrawCount) {
    using enum video::change_e;
    const auto start = overlay_t::clock::time_point {20s};
    const auto ready = feedback_packet({3, 1, 0, 101, 65, 33}).substr(0, 24);
    stream::renderer_sample_t first {};
    first.sequence = UINT32_MAX;
    first.window_ms = 1000;
    first.video_count = 114;
    first.video_mean_us = 8500;
    first.video_p95_us = 10600;
    auto next = first;
    next.sequence = 0;
    next.committed = next.drawn = 1;
    next.patch_mean_us = next.patch_p95_us = 19200;
    first.received = 6;
    first.committed = first.drawn = 5;
    first.patch_mean_us = 19100;
    first.patch_p95_us = 21100;

    const auto check = [&](stream::renderer_sample_t a, stream::renderer_sample_t b, bool resume, auto delay, bool congested = false, bool verified = false) {
      overlay_t channel(65, 33, 1392, 33962, 120);
      ASSERT_TRUE(channel.accept(ready, start, 844));
      auto initial = stream::renderer_sample_t {};
      initial.video_count = 120;
      initial.video_p95_us = 9500;
      channel.observe_renderer(initial, start);
      video::local_update_t update;
      for (unsigned i = 0; i < 6; ++i) {
        const auto now = start + i * 16ms;
        update.mode = channel.prepare(now, &update);
        ASSERT_TRUE(update.interleaved);
        update.size = 82;
        update.data[3] = 3;
        ASSERT_EQ(channel.submit(now, 101 + i, local, update, false), decision_e::patch);
        ASSERT_TRUE(channel.service(now, 12, [](auto) {
          return true;
        }));
        ASSERT_EQ(channel.submit(now + 8ms, 101 + i, full, {}, false), decision_e::video);
      }
      channel.observe_renderer(a, start + 1s);
      channel.prepare(start + 1200ms, &update);
      EXPECT_FALSE(update.interleaved);
      EXPECT_EQ(channel.counters().verified, 0u);
      const auto reported = start + 1s + delay;
      ASSERT_TRUE(channel.accept(ready, reported, 844));
      channel.observe_renderer(b, reported);
      if (congested) {
        channel.observe_video(20000, true, true, reported);
      }
      EXPECT_EQ(channel.counters().rechecks, unsigned(resume));
      EXPECT_EQ(channel.counters().verified, unsigned(verified));
      if (delay == 1s) {
        channel.prepare(start + 2499ms, &update);
        EXPECT_FALSE(update.interleaved);
      }
      channel.prepare(std::max(start + 2500ms, reported), &update);
      EXPECT_EQ(update.interleaved, resume && !congested);
      channel.observe_renderer(b, start + 3s);
      EXPECT_EQ(channel.counters().rechecks, unsigned(resume));
    };
    check(first, next, true, 1s);
    check(first, next, true, 1s, true);
    check(first, next, false, 499ms);
    check(first, next, false, 1501ms);
    auto bad = next;
    ++bad.sequence;
    check(first, bad, false, 1s);
    bad = next;
    bad.committed = 0;
    check(first, bad, false, 1s);
    auto complete = first;
    complete.drawn = complete.committed = complete.received;
    bad.drawn = bad.patch_mean_us = bad.patch_p95_us = 0;
    check(complete, bad, true, 1s);
    for (const auto field : {&stream::renderer_sample_t::superseded, &stream::renderer_sample_t::resets}) {
      bad = next;
      bad.*field = 1;
      check(first, bad, false, 1s);
    }
    bad = first;
    bad.patch_mean_us = 20001;
    check(bad, next, false, 1s);
    bad = first;
    bad.patch_p95_us = 27000;
    check(bad, next, false, 1s);
    bad = first;
    bad.committed = 4;
    check(bad, next, false, 1s);
    bad = first;
    bad.received = bad.committed = bad.drawn = 1;
    bad.patch_mean_us = bad.patch_p95_us = 46000;
    check(bad, next, false, 1s);

    // A measured wait can only qualify for a recheck. Even a fast drawing
    // must pause and wait for confirmation, with no change to the raw limit.
    auto timed = first;
    timed.timed = true;
    timed.patch_mean_us = 21000;
    timed.patch_p95_us = 23500;
    timed.work_mean_us = 8333;
    timed.work_p95_us = 15200;
    check(timed, next, true, 1s, false, true);
    bad = timed;
    bad.work_mean_us = 12400;
    check(bad, next, true, 1s, false, true);
    bad = timed;
    bad.video_mean_us = 5000;
    check(bad, next, false, 1s);
    bad = next;
    bad.committed = 0;
    check(timed, bad, false, 1s);
    bad = timed;
    bad.work_mean_us = 18001;
    check(bad, next, false, 1s);
    bad = timed;
    bad.patch_mean_us = 22001;
    check(bad, next, false, 1s);
    bad = timed;
    bad.work_p95_us = 18001;
    check(bad, next, false, 1s);
    bad = timed;
    bad.patch_p95_us = 27000;
    check(bad, next, false, 1s);
    bad = timed;
    bad.superseded = 1;
    check(bad, next, false, 1s);
    bad = timed;
    bad.timed = false;
    check(bad, next, false, 1s);
  }

  /** @brief Exercise every permitted layout, uneven tails and the exact per-packet charge. */
  TEST(LocalUpdates, AdaptiveFragmentsReassembleWithAnyOneMissingAndRejectInvalidLayouts) {
    using layout_t = stream::local_update_fragments_t;
    using update_t = video::local_update_t;
    update_t update;
    for (unsigned i = 0; i < update.packed_capacity; ++i) {
      update.data[32 + i] = static_cast<unsigned char>((i * 13 + i / 256) & 255);
    }
    for (const auto length : {0u, 1u, 800u, 801u, 1599u, 1601u, 12800u}) {
      update.size = update.adaptive_header + length;
      const auto layout = layout_t::plan(update.size, 844, true);
      ASSERT_EQ(layout.count, std::max(1u, (length + 799) / 800));
      EXPECT_EQ(layout.parity, length > 800);
      std::vector<std::string> pieces;
      unsigned wire = 0;
      ASSERT_TRUE(layout.each(update, 0, [&](std::string_view p) {
        EXPECT_LE(p.size(), 832u);
        EXPECT_EQ(boost::endian::load_big_u16(reinterpret_cast<const unsigned char *>(p.data()) + 28), pieces.size());
        EXPECT_EQ(boost::endian::load_big_u16(reinterpret_cast<const unsigned char *>(p.data()) + 30), layout.count);
        pieces.emplace_back(p.substr(32));
        wire += static_cast<unsigned>(p.size()) + overlay_t::overhead;
        return true;
      }));
      EXPECT_EQ(layout.wire(), wire);
      for (unsigned lost = 0; lost < layout.count; ++lost) {
        if (layout.parity) {
          auto restored = pieces.back();
          for (unsigned i = 0; i < layout.count; ++i) {
            if (i != lost) {
              for (std::size_t j = 0; j < pieces[i].size(); ++j) {
                restored[j] ^= pieces[i][j];
              }
            }
          }
          EXPECT_EQ(restored.substr(0, pieces[lost].size()), pieces[lost]);
        }
        EXPECT_EQ(pieces[lost], std::string(reinterpret_cast<const char *>(update.data.data()) + 32 + layout.stride * lost, layout.bytes(lost)));
        EXPECT_EQ(layout.wire(1u << lost), pieces[lost].size() + 32 + overlay_t::overhead);
      }
      EXPECT_FALSE(layout.each(update, 0, [](auto) {
        return false;
      }));
    }
    EXPECT_EQ(layout_t::plan(31, 832, true).count, 0u);
    EXPECT_EQ(layout_t::plan(12833, 832, false).count, 0u);
    EXPECT_EQ(layout_t::plan(32, 31, false).count, 0u);
    EXPECT_EQ(layout_t::plan(33, 32, false).count, 0u);
    EXPECT_EQ(layout_t::plan(12832, 831, false).count, 0u);
    EXPECT_EQ(layout_t::plan(12032, 782, true).count, 16u);
  }

  /** @brief Send a large change, selectively repair it once, then reuse only a confirmed same-base snapshot. */
  TEST(LocalUpdates, AdaptiveSelectsByWireCostAndNeverWaitsForOldRepairs) {
    using enum video::change_e;
    overlay_t channel(65, 33, 1392, 33962, 120);
    const auto now = overlay_t::clock::time_point {30s};
    video::local_update_t update;
    ASSERT_TRUE(channel.accept(adaptive_status(1), now, 844));
    EXPECT_FALSE(channel.accept(overlay_status(1), now));
    channel.observe_video(6000, true, false, now);
    update.mode = channel.prepare(now, &update);
    EXPECT_TRUE(update.adaptive);
    EXPECT_EQ(update.serial, 1u);
    EXPECT_EQ(update.reference, 0u);
    EXPECT_EQ(update.budget, 6000u);
    update.data[3] = 2;
    update.size = 32 + 2101;
    EXPECT_EQ(channel.submit(now, 101, full, update, false), decision_e::patch);
    EXPECT_FALSE(channel.accept(adaptive_status(4, 1, 101, 5, 0), now));
    std::vector<unsigned> sent;
    auto take = [&](std::string_view p) {
      const auto *body = reinterpret_cast<const unsigned char *>(p.data());
      EXPECT_EQ(boost::endian::load_big_u32(body + 4), 1u);
      EXPECT_EQ(boost::endian::load_big_u32(body + 8), 101u);
      sent.push_back(boost::endian::load_big_u16(body + 28));
      // Sending across a slow link must not hold up the encoder's next preparation.
      EXPECT_EQ(channel.prepare(now), mode_e::extend);
      return true;
    };
    ASSERT_TRUE(channel.service(now, 20, take));
    EXPECT_EQ(sent, (std::vector<unsigned> {0, 1, 2, 3}));
    EXPECT_FALSE(channel.accept(adaptive_status(4, 1, 101, 8, 0), now));
    EXPECT_FALSE(channel.accept(adaptive_status(4, 1, 102, 1, 0), now));
    EXPECT_FALSE(channel.accept(adaptive_status(4, 1, 101, 0, 0), now));
    EXPECT_FALSE(channel.accept(adaptive_status(4, 1, 101, 1, 1), now));
    EXPECT_TRUE(channel.accept(adaptive_status(4, 1, 101, 5, 0), now + 6ms));
    EXPECT_FALSE(channel.accept(adaptive_status(4, 1, 101, 1, 0), now + 7ms));
    ASSERT_TRUE(channel.service(now + 7ms, 20, take));
    EXPECT_EQ(sent, (std::vector<unsigned> {0, 1, 2, 3, 0, 2}));
    EXPECT_EQ(channel.counters().parity, 1u);
    EXPECT_EQ(channel.counters().snapshots, 1u);
    EXPECT_EQ(channel.counters().repairs, 2u);
    EXPECT_EQ(channel.counters().broad, 1u);
    update.mode = channel.prepare(now + 8ms, &update);
    EXPECT_EQ(update.reference, 0u);
    ASSERT_TRUE(channel.accept(adaptive_status(2, 1), now + 9ms));
    update.mode = channel.prepare(now + 10ms, &update);
    EXPECT_EQ(update.reference, 1u);
    update.size = 43;
    boost::endian::store_big_u32(update.data.data() + 20, 1);
    EXPECT_EQ(channel.submit(now + 10ms, 101, local, update, false), decision_e::patch);
    EXPECT_EQ(channel.counters().referenced, 1u);
    EXPECT_FALSE(channel.accept(adaptive_status(4, 1, 101, 1, 0), now + 11ms));
    EXPECT_EQ(channel.submit(now + 12ms, 101, unknown, {}, false), decision_e::video);
    EXPECT_EQ(channel.prepare(now + 13ms, &update), mode_e::start);
    EXPECT_EQ(update.reference, 0u);
  }

  /** @brief A single snapshot's credit can be reused until the control thread takes ownership. */
  TEST(LocalUpdates, RefundsOnlyUnsentSnapshots) {
    const auto now = overlay_t::clock::time_point {30s};
    for (const bool adaptive : {false, true}) {
      stream::video_budget_t credit;
      overlay_t channel(65, 33, 1392, 33962, 120, &credit);
      ASSERT_TRUE(channel.accept(adaptive ? adaptive_status(1) : overlay_status(1), now));
      auto update = clear_update();
      if (adaptive) {
        update.size = update.adaptive_header + 900;
        channel.observe_video(4000, true, false, now);
      }
      const auto cost = adaptive ? stream::local_update_fragments_t::plan(update.size, 1100, true).wire() : update.size + overlay_t::overhead;
      // 800 kbps at 100 fps gives a two-frame credit ceiling of 2000 bytes.
      credit.frame(now, 800, 100, 2000 - cost, 1, 0, [](int) {
        return std::optional<unsigned> {};
      });
      const auto queue = [&] {
        update.mode = channel.prepare(now, &update);
        return channel.submit(now, 101, video::change_e::local, update, false);
      };
      ASSERT_EQ(queue(), decision_e::patch);
      EXPECT_EQ(channel.submit(now, 101, video::change_e::unchanged, {}, false), decision_e::hold);
      EXPECT_FALSE(credit.repair(now, 1));
      ASSERT_EQ(queue(), decision_e::patch);
      EXPECT_EQ(channel.counters().coalesced, 1u);
      EXPECT_EQ(channel.submit(now, 101, video::change_e::unchanged, {}, true), decision_e::restore);
      ASSERT_EQ(queue(), decision_e::patch);
      channel.retire();
      ASSERT_TRUE(channel.accept(adaptive ? adaptive_status(1) : overlay_status(1), now));
      ASSERT_EQ(queue(), decision_e::patch);
      ASSERT_TRUE(channel.service(now, 5, [&](auto) {
        channel.retire();
        EXPECT_FALSE(credit.repair(now, 1));
        return true;
      }));
      EXPECT_FALSE(credit.repair(now, 1));
    }
  }

  /** @brief A stale or reset renderer must restore motion bypass even when reusing the same request. */
  TEST(LocalUpdates, DisablesAdaptiveComparisonUntilRendererReturns) {
    const auto now = overlay_t::clock::time_point {30s};
    overlay_t channel(65, 33, 1392, 33962, 120);
    video::local_update_t update;
    const auto ready = feedback_packet({3, 1, 0, 101, 65, 33}).substr(0, 24);
    ASSERT_TRUE(channel.accept(ready, now));
    ASSERT_EQ(channel.prepare(now, &update), mode_e::start);
    EXPECT_TRUE(update.adaptive);
    EXPECT_TRUE(update.patterns);
    EXPECT_EQ(channel.prepare(now + 2500ms, &update), mode_e::off);
    EXPECT_FALSE(update.adaptive);
    EXPECT_FALSE(update.patterns);
    ASSERT_TRUE(channel.accept(ready, now + 3s));
    EXPECT_EQ(channel.prepare(now + 3s, &update), mode_e::start);
    EXPECT_TRUE(update.adaptive);
    ASSERT_TRUE(channel.accept(feedback_packet({3, 3, 0, 0, 0, 0}).substr(0, 24), now + 3s));
    EXPECT_EQ(channel.prepare(now + 3s, &update), mode_e::off);
    EXPECT_FALSE(update.adaptive);
    EXPECT_FALSE(update.patterns);
    EXPECT_FALSE(update.interleaved);
  }

  /** @brief Prefer video when it costs less, without a tile cooldown or consuming unearned FEC credit. */
  TEST(LocalUpdates, AdaptiveReevaluatesEveryCaptureAndSharesTheTransportBudget) {
    using enum video::change_e;
    const auto now = overlay_t::clock::time_point {30s};
    stream::video_budget_t credit;
    overlay_t channel(65, 33, 1392, 33962, 120, &credit);
    video::local_update_t update;
    ASSERT_TRUE(channel.accept(adaptive_status(1), now, 844));
    channel.observe_video(4000, false, false, now);
    channel.observe_video(4000, false, true, now);
    update.mode = channel.prepare(now, &update);
    EXPECT_EQ(update.budget, 2000u);
    update.size = 32;
    EXPECT_EQ(channel.submit(now, 101, local, update, false), decision_e::video);
    credit.frame(now, 45000, 120, 1392, 1, 0, [](int) {
      return std::optional<unsigned> {};
    });
    for (unsigned i = 1; i <= 10; ++i) {
      const auto at = now + i * 8ms;
      update.mode = channel.prepare(at, &update);
      ASSERT_EQ(update.mode, mode_e::start);
      update.size = i <= 5 ? 0 : 1800;
      EXPECT_EQ(channel.submit(at, 101 + i, local, update, false), decision_e::video);
    }
    EXPECT_EQ(channel.counters().costly, 5u);
    EXPECT_EQ(channel.counters().credit_denied, 1u);
    update.size = 44;
    EXPECT_EQ(channel.submit(now + 85ms, 112, full, update, false), decision_e::patch);
    ASSERT_TRUE(channel.service(now + 85ms, 10, [](auto) {
      return true;
    }));
    EXPECT_EQ(channel.submit(now + 86ms, 112, unchanged, {}, true), decision_e::restore);
    stream::renderer_sample_t sample {};
    sample.received = 10;
    sample.committed = 5;
    sample.patch_p95_us = 30000;
    channel.observe_renderer(sample, now + 1100ms);
    EXPECT_EQ(channel.prepare(now + 1100ms, &update), mode_e::start);
    EXPECT_EQ(update.budget, 2000u);
    sample.committed = 0;
    sample.superseded = 8;
    sample.throttle = 32;
    channel.observe_renderer(sample, now + 1200ms);
    ASSERT_TRUE(channel.accept(adaptive_status(1, 0, 113), now + 2100ms));
    update.mode = channel.prepare(now + 2800ms, &update);
    EXPECT_EQ(update.budget, 4000u);
    EXPECT_EQ(channel.submit(now + 2800ms, 113, unknown, update, false), decision_e::video);
    update.size = 32;
    EXPECT_EQ(channel.submit(now + 2800ms, 113, local, update, false), decision_e::patch);
    EXPECT_TRUE(channel.accept(adaptive_status(3), now + 2801ms));
    EXPECT_EQ(channel.submit(now + 2801ms, 113, unchanged, {}, false), decision_e::restore);
  }

  /** @brief Parse optional timing from Android, including idle samples, rollover and unknown throttle. */
  TEST(LocalUpdates, ValidatesRendererSamplesIndependentlyFromDeliveryAcknowledgments) {
    using sample = stream::renderer_sample_t;
    std::array<std::uint32_t, 16> fields {1, 0, 1000, 70, 68, 69, 68, 1, 0, 32, 9750, 13000, 50, 8250, 11100, 2};
    const auto packet = feedback_packet(fields);
    EXPECT_FALSE(sample::decode(packet.substr(0, 63), {}));
    EXPECT_FALSE(sample::decode(packet, 0));
    const auto result = sample::decode(packet, UINT32_MAX);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->committed, 69u);
    EXPECT_EQ(result->video_count, 50u);
    EXPECT_EQ(result->patch_p95_us, 13000u);
    EXPECT_EQ(result->superseded, 2u);
    EXPECT_TRUE(sample::decode(feedback_packet({1, 1, 1000, 0, 0, 0, 0, 1, 0, UINT32_MAX}), 0));
    EXPECT_FALSE(result->timed);
    EXPECT_EQ(result->applied_sent, 68u);
    for (const auto &[field, invalid] : {std::pair {0, 3u}, {2, 0u}, {2, 5001u}, {9, 33u}, {4, 100001u}, {6, 100001u}, {13, UINT32_MAX}}) {
      auto bad = fields;
      bad[field] = invalid;
      EXPECT_FALSE(sample::decode(feedback_packet(bad), {}));
    }
  }

  /** @brief A second clock pair fits the v1 packet and must be bounded by the corresponding raw measurement. */
  TEST(LocalUpdates, ValidatesMeasuredBaseWaitWithoutIncreasingFeedbackSize) {
    using sample = stream::renderer_sample_t;
    std::array<std::uint32_t, 16> fields {2, 1, 1000, 42, 41, 41, 8000, 13600, 0, 2, 19500, 21700, 78, 8540, 9870, 0};
    const auto packet = feedback_packet(fields);
    ASSERT_EQ(packet.size(), 64u);
    const auto timed = sample::decode(packet, 0);
    ASSERT_TRUE(timed);
    EXPECT_TRUE(timed->timed);
    EXPECT_EQ(timed->applied_sent, 0u);
    EXPECT_EQ(timed->ready_sent, 0u);
    EXPECT_EQ(timed->work_mean_us, 8000u);
    EXPECT_EQ(timed->work_p95_us, 13600u);
    EXPECT_EQ(timed->patch_mean_us, 19500u);
    EXPECT_EQ(timed->patch_p95_us, 21700u);
    EXPECT_TRUE(sample::decode(feedback_packet({2, 2, 1000}), 1));
    for (const auto &[field, invalid] : {std::pair {5, 0u}, {6, 19501u}, {7, 21701u}, {10, UINT32_MAX}}) {
      auto bad = fields;
      bad[field] = invalid;
      EXPECT_FALSE(sample::decode(feedback_packet(bad), {}));
    }
  }
}  // namespace

/** @brief Missing, stale, failed and mismatched submissions cannot silence the video channel. */
TEST(VideoIdle, RequiresExactFreshConfirmation) {
  stream::network_feedback_t feedback;
  const auto t = stream::network_feedback_t::clock::time_point {10s};
  EXPECT_FALSE(feedback.submitted(1, t));
  ASSERT_TRUE(feedback.accept(feedback_packet({1, 1, 200, 1000, 1, 0, 0, 0, 0, 0, 0, 0, 15}), t));
  EXPECT_FALSE(feedback.submitted(0, t));
  EXPECT_FALSE(feedback.submitted(16, t));
  EXPECT_FALSE(feedback.submitted(15, t - 1ms));
  EXPECT_TRUE(feedback.submitted(15, t + 2s));
  EXPECT_FALSE(feedback.submitted(15, t + 2001ms));
  ASSERT_TRUE(feedback.accept(feedback_packet({1, 2, 200, 0, 0, 0, 0, 0, 0, 0, 0, 0, 15, 16}), t + 3s));
  EXPECT_FALSE(feedback.submitted(15, t + 3s));
  ASSERT_TRUE(feedback.accept(feedback_packet({1, 3, 200, 0, 0, 0, 0, 0, 1, 0, 0, 0, 15}), t + 4s));
  EXPECT_FALSE(feedback.submitted(15, t + 4s));
  ASSERT_TRUE(feedback.accept(feedback_packet({1, 4, 200, 0, 0, 0, 0, 0, 0, 0, 0, 0, 16}), t + 5s));
  EXPECT_TRUE(feedback.submitted(16, t + 5s));
}

/** @brief Reject malformed windows and duplicate serials, but allow wrap and stale feedback recovery. */
TEST(VideoPacing, MoonbeamFeedbackValidationAndWrap) {
  stream::network_feedback_t feedback;
  const auto t = stream::network_feedback_t::clock::time_point {30s};
  EXPECT_EQ(100u, feedback.snapshot(t).rate);
  EXPECT_FALSE(feedback.accept("", t));
  EXPECT_FALSE(feedback.accept(feedback_packet({2, 1, 200}), t));
  EXPECT_FALSE(feedback.accept(feedback_packet({1, 1, 0}), t));
  EXPECT_FALSE(feedback.accept(feedback_packet({1, 1, 5001}), t));
  EXPECT_FALSE(feedback.accept(feedback_packet({1, 1, 200, 0, 3, 4}), t));
  EXPECT_FALSE(feedback.accept(feedback_packet({1, 1, 200, 0, 3, 2, 3}), t));
  const auto first = feedback_packet({1, UINT32_MAX, 200, 500000, 400, 10, 8, 2, 3, 1, 4, 7, 55, 57, 23, 1});
  ASSERT_TRUE(feedback.accept(first, t));
  EXPECT_FALSE(feedback.accept(first, t));
  auto status = feedback.snapshot(t);
  EXPECT_EQ(20000u, status.received_kbps);
  EXPECT_EQ(80u, status.rate);
  EXPECT_TRUE(status.recovery);
  EXPECT_TRUE(status.late);
  EXPECT_EQ(35, status.parity);
  EXPECT_EQ(2u, status.fixed);
  EXPECT_EQ(7u, status.reordered);
  feedback.refresh(58, t);
  EXPECT_TRUE(feedback.superseded(57, t + 10ms));
  EXPECT_FALSE(feedback.superseded(58, t + 10ms));
  EXPECT_FALSE(feedback.superseded(57, t + 45ms));
  EXPECT_TRUE(feedback.accept(feedback_packet({1, 0, 200, 300000, 300, 4, 2, 1, 0, 1, 0, 0, 58, 57, 45}), t + 500ms));
  status = feedback.snapshot(t + 500ms);
  EXPECT_FALSE(status.recovery);
  EXPECT_TRUE(status.congested);
  EXPECT_EQ(10, status.parity);
  EXPECT_EQ(64u, status.rate);
  EXPECT_TRUE(feedback.superseded(57, t + 600ms));
  EXPECT_FALSE(feedback.superseded(57, t + 3s));
  EXPECT_FALSE(feedback.accept(first, t + 1s));
  EXPECT_EQ(69u, feedback.snapshot(t + 3600ms).rate);
  EXPECT_EQ(100u, feedback.snapshot(t + 15s).rate);
  EXPECT_TRUE(feedback.accept(feedback_packet({1, 1, 200, 0, 1}), t + 15s));
  EXPECT_FALSE(feedback.snapshot(t + 15s).late);
}

/** @brief A single abandoned block need not cut bitrate. Repeated loss cuts quickly, then recovers slowly. */
TEST(VideoPacing, MoonbeamRecoveryHysteresis) {
  stream::network_feedback_t feedback;
  auto t = stream::network_feedback_t::clock::time_point {20s};
  for (unsigned i = 1; i <= 12; ++i) {
    ASSERT_TRUE(feedback.accept(feedback_packet({1, i, 200, 200000, 100, 2, 1, 0, 1, 0, 0, 0, 5, 4, 20}), t));
    if (i == 1) {
      EXPECT_EQ(100u, feedback.snapshot(t).rate);
      EXPECT_EQ(20, feedback.snapshot(t).parity);
    }
    t += 400ms;
  }
  EXPECT_EQ(40u, feedback.snapshot(t).rate);
  for (unsigned i = 13; i <= 16; ++i) {
    ASSERT_TRUE(feedback.accept(feedback_packet({1, i, 500, 200000, 100}), t));
    t += 500ms;
  }
  EXPECT_EQ(40u, feedback.snapshot(t).rate);
  EXPECT_EQ(0, feedback.snapshot(t).parity);
  EXPECT_TRUE(feedback.accept(feedback_packet({1, 17, 500, 200000, 100}), t));
  EXPECT_EQ(45u, feedback.snapshot(t).rate);
}

/** @brief Recovery can spend saved credit, while manual FEC and exhausted credit still win. */
TEST(VideoPacing, MoonbeamRecoveryRespectsWireAndManualLimits) {
  stream::adaptation_t controller;
  const auto t = stream::adaptation_t::clock::time_point {10s};
  const auto profile = stream::live::modules_t {}.transport(true);
  ASSERT_TRUE(controller.receiver.accept(feedback_packet({1, 1, 200, 400000, 320, 20, 10, 0, 4, 0, 0, 0, 90, 91}), t));
  const auto frame = [&](bool automatic, size_t bytes) {
    return controller.protect(*profile, t, automatic, 7, true, bytes, 1000, 0, 50000, 48, 120);
  };
  EXPECT_EQ(7, frame(false, 20000).percentage);
  const auto recovery = frame(true, 20000);
  EXPECT_EQ(25, recovery.percentage);
  EXPECT_TRUE(recovery.boosted);
  EXPECT_EQ(0, frame(true, 100000).percentage);
  EXPECT_EQ(7, frame(false, 20000).percentage);
  EXPECT_EQ(100u, controller.hints.rate);
}
