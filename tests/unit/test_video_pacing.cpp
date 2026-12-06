/**
 * @file tests/unit/test_video_pacing.cpp
 * @brief Regression tests for video batch scheduling.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>

// local includes
#include "src/stream_adaptation.h"
#include "src/thread_safe.h"
#include "src/video_pacing.h"

using namespace std::chrono_literals;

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
