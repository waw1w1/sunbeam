/**
 * @file tests/unit/test_video_repair.cpp
 * @brief Video repair protocol, packet retention and worker lifetime tests.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <chrono>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

// lib includes
#include <boost/endian/conversion.hpp>

// local includes
#include "src/video_repair.h"

namespace {
  using namespace std::chrono_literals;
  using repair_t = stream::video_repair_t;  ///< Cache under test.

  /** @brief Encode a repair bitmap using the client wire layout. */
  std::string bitmap(std::uint16_t base, std::uint64_t bits) {
    std::string result(12, '\0');
    result[0] = 1;
    auto *data = reinterpret_cast<unsigned char *>(result.data());
    boost::endian::store_big_u16(data + 2, base);
    boost::endian::store_big_u64(data + 4, bits);
    return result;
  }

  TEST(VideoRepair, RequiresValidOptInAndSeparatesSessions) {
    repair_t cache, other;
    const auto now = repair_t::clock::now();
    cache.remember(1, {}, "before", now);
    EXPECT_FALSE(cache.request("", now));
    EXPECT_FALSE(cache.request(std::string(12, 0), now));
    EXPECT_FALSE(cache.request(std::string(12, 1), now));
    EXPECT_FALSE(cache.request(bitmap(1, 0), now));
    EXPECT_FALSE(cache.enabled());
    EXPECT_TRUE(cache.request(bitmap(0, 0), now));
    EXPECT_TRUE(cache.enabled());
    cache.remember(2, {}, {}, now);
    cache.remember(3, {}, std::string(2049, 'a'), now);
    cache.remember(4, {}, "ok", now);
    EXPECT_TRUE(cache.request(bitmap(1, 15), now));
    EXPECT_TRUE(other.request(bitmap(1, 15), now));
    EXPECT_EQ(cache.stats().requested, 4);
    EXPECT_EQ(cache.stats().queued, 1);
    EXPECT_EQ(other.stats().queued, 0);
  }

  /** @brief Retries and uncached packets must not inflate the automatic loss estimate. */
  TEST(VideoRepair, TracksFirstRequestsAcrossCacheGenerations) {
    repair_t cache;
    const auto now = repair_t::clock::now();
    unsigned count = 0;
    ASSERT_TRUE(cache.request(bitmap(0, 0), now, &count));
    cache.remember(5, {}, "data", now);
    ASSERT_TRUE(cache.request(bitmap(5, 3), now + 1ms, &count));
    ASSERT_TRUE(cache.request(bitmap(5, 1), now + 6ms, &count));
    EXPECT_EQ(1u, count);
    cache.remember(5, {}, "new", now + 10ms);
    ASSERT_TRUE(cache.request(bitmap(5, 1), now + 11ms, &count));
    EXPECT_EQ(2u, count);
  }

  /** @brief A refused repair remains eligible once the wire budget has replenished. */
  TEST(VideoRepair, DeniedCreditDoesNotSpendAnAttempt) {
    repair_t cache;
    stream::video_budget_t budget;
    const auto t = repair_t::clock::now();
    ASSERT_TRUE(cache.request(bitmap(0, 0), t));
    cache.remember(3, {}, "data", t);
    unsigned first = 0;
    ASSERT_TRUE(cache.request(bitmap(3, 1), t, &first, &budget));
    EXPECT_EQ(cache.stats().limited, 1u);
    EXPECT_EQ(cache.stats().queued, 0u);
    budget.frame(t, 8000, 100, 1000, 1, 0, [](int) {
      return std::optional<int>(0);
    });
    ASSERT_TRUE(cache.request(bitmap(3, 1), t + 1ms, &first, &budget));
    EXPECT_EQ(cache.stats().queued, 1u);
    EXPECT_EQ(first, 1u);
  }

  TEST(VideoRepair, AcceptsAndroidEncoderBitmapAtWrap) {
    // Produced by the Android 12.2.14 repair sender for missing 65534 and 0.
    constexpr char hello[] = "\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00";
    constexpr char missing[] = "\x01\x00\xff\xfe\x00\x00\x00\x00\x00\x00\x00\x05";
    repair_t cache;
    const auto now = repair_t::clock::now();
    ASSERT_TRUE(cache.request({hello, 12}, now));
    cache.remember(65534, {}, "first", now);
    cache.remember(0, {}, "second", now);
    ASSERT_TRUE(cache.request({missing, 12}, now + 25ms));
    EXPECT_EQ(cache.stats().requested, 2);
    EXPECT_EQ(cache.stats().queued, 2);
  }

  /** @brief Batch admission preserves wire bytes, per-packet validation, wrapped sequence numbers and credit. */
  TEST(VideoRepair, BatchMatchesIndividualPacketsAcrossWrap) {
    repair_t cache;
    const auto now = repair_t::clock::now();
    const std::vector<std::string> bodies {"first", "", std::string(2048, 'x'), std::string("a\0b", 3)};
    size_t reads = 0;
    auto get = [&](size_t i) {
      ++reads;
      return std::pair {std::string_view {"iv"}, std::string_view {bodies[i]}};
    };
    cache.remember_batch(65534, bodies.size(), now, get);
    EXPECT_EQ(reads, 0u);
    ASSERT_TRUE(cache.request(bitmap(0, 0), now));
    cache.remember_batch(65534, bodies.size(), now, get);
    ASSERT_EQ(reads, 4u);
    ASSERT_TRUE(cache.request(bitmap(65534, 15), now));
    EXPECT_EQ(cache.stats().missing, 2u);
    ASSERT_EQ(cache.stats().queued, 2u);
    std::stop_source stop;
    std::vector<std::string> sent;
    cache.run(stop.get_token(), [&](const std::string &packet) {
      sent.push_back(packet);
      if (sent.size() == 2) {
        stop.request_stop();
      }
      return true;
    });
    EXPECT_EQ(sent, (std::vector<std::string> {"ivfirst", std::string("iva\0b", 5)}));
  }

  TEST(VideoRepair, CopiesExactBytesAcrossSequenceWrapAndSuppressesDuplicateRequests) {
    repair_t cache;
    const auto now = repair_t::clock::now();
    cache.request(bitmap(0, 0), now);
    cache.remember(65535, "prefix", std::string("a\0b", 3), now);
    cache.remember(0, {}, "next", now);
    cache.remember(62, {}, "last", now);
    auto request = bitmap(65535, (std::uint64_t {1} << 63) | 3);
    cache.request(request, now + 1ms);
    cache.request(request, now + 2ms);
    cache.request(bitmap(0, 1), now + 6ms);
    cache.request(bitmap(0, 1), now + 12ms);
    ASSERT_EQ(cache.stats().queued, 4);
    std::stop_source stop;
    std::vector<std::string> sent;
    cache.run(stop.get_token(), [&](const std::string &bytes) {
      sent.push_back(bytes);
      if (sent.size() == 4) {
        stop.request_stop();
      }
      return bytes != "last";
    });
    EXPECT_EQ(sent, (std::vector<std::string> {std::string("prefixa\0b", 9), "next", "last", "next"}));
    EXPECT_EQ(cache.stats().sent, 3);
    EXPECT_EQ(cache.stats().failed, 1);
  }

  TEST(VideoRepair, DropsExpiredAndOverwrittenSlotsAndBoundsBurst) {
    repair_t cache;
    const auto now = repair_t::clock::now();
    cache.request(bitmap(0, 0), now);
    cache.remember(1, {}, "lost", now - 110ms);
    cache.request(bitmap(1, 1), now);
    EXPECT_EQ(cache.stats().queued, 0);
    cache.request(bitmap(1, 1), now - 105ms);
    cache.remember(2, {}, "old", now);
    cache.request(bitmap(2, 1), now);
    cache.remember(2 + repair_t::capacity, {}, "replacement", now);
    cache.request(bitmap(2, 1), now);
    cache.remember(3, {}, "fresh", now);
    cache.request(bitmap(3, 1), now);
    std::stop_source stop;
    cache.run(stop.get_token(), [&](const std::string &bytes) {
      EXPECT_EQ(bytes, "fresh");
      stop.request_stop();
      return true;
    });
    EXPECT_EQ(cache.stats().expired, 2);
    repair_t burst;
    burst.request(bitmap(0, 0), now);
    for (int i = 0; i < 256; ++i) {
      burst.remember(i, {}, "x", now);
    }
    for (int i = 0; i < 256; i += 64) {
      burst.request(bitmap(i, UINT64_MAX), now);
    }
    EXPECT_EQ(burst.stats().queued, 128);
    std::jthread worker([&](std::stop_token token) {
      cache.run(token, [](const auto &) {
        return false;
      });
    });
  }

  TEST(VideoRepair, ValidatesLiveLimits) {
    using stream::live::modules_t;
    const std::string header = "v1 test\noriginal\n";
    EXPECT_EQ(modules_t::compile(header)->recovery.share, 0u);
    const auto policy = modules_t::compile(header + "repair_auto 52 45 8 4")->recovery;
    EXPECT_EQ(policy.share, 52u);
    EXPECT_EQ(policy.deadline, 45u);
    EXPECT_EQ(policy.preference, 8u);
    EXPECT_EQ(policy.streak, 4u);
    for (const auto *bad : {"0 45 8 4", "76 45 8 4", "50 46 8 4", "50 14 8 4", "50 45 13 4", "50 45 8 1", "50 45 8 31", "50 45", "50 45 8 4\nrepair_auto 50 45 8 4"}) {
      EXPECT_THROW(modules_t::compile(header + "repair_auto " + bad), std::invalid_argument);
    }
  }

  TEST(VideoRepair, AdjustsCreditAndRejectsLateOrDuplicatePackets) {
    repair_t cache;
    const auto now = repair_t::clock::now();
    cache.request(bitmap(0, 0), now);
    cache.rtt(20);
    cache.rtt(0);
    cache.configure({52, 45, 8, 4}, 60, 3000, 1200, 0.2, 0, 1, now, false);
    EXPECT_EQ(cache.stats().burst, 8u);
    EXPECT_EQ(cache.stats().share, 52u);
    for (int i = 0; i < 10; ++i) {
      cache.remember(i, {}, "x", now);
    }
    cache.request(bitmap(0, 511), now);
    EXPECT_EQ(cache.stats().queued, 8u);
    EXPECT_EQ(cache.stats().full, 1u);
    cache.request(bitmap(0, 1), now + 11ms);
    EXPECT_EQ(cache.stats().redundant, 1u);
    cache.request(bitmap(9, 1), now + 35ms);
    EXPECT_EQ(cache.stats().late, 1u);
    cache.configure({52, 45, 8, 4}, 144, 100000, 1024, 1.5, 1, 2, now, false);
    EXPECT_LT(cache.stats().share, 20u);
    EXPECT_GT(cache.stats().burst, 8u);
    cache.request(bitmap(9, 3), now);
    EXPECT_EQ(cache.stats().limited, 1u);
    EXPECT_EQ(cache.stats().missing, 1u);
    cache.configure({}, 60, 3000, 1200, 1, 0, 3, now, false);
    cache.request(bitmap(9, 1), now + 50ms);
    EXPECT_EQ(cache.stats().queued, 9u);
  }

  TEST(VideoRepair, PrioritizesSmallerRepairsAndRetiresInvalidFrames) {
    repair_t cache;
    const auto now = repair_t::clock::now();
    cache.request(bitmap(0, 0), now);
    for (unsigned frame = 1; frame <= 3; ++frame) {
      cache.configure({50, 45, 8, 4}, 120, 45000, 1024, 0.8, 0, frame, now, false);
      for (unsigned i = 0; i < (frame == 2 ? 3u : 1u); ++i) {
        cache.remember(frame * 10 + i, {}, std::to_string(frame), now);
      }
      cache.request(bitmap(frame * 10, frame == 2 ? 7 : 1), now);
    }
    EXPECT_FALSE(cache.invalidate(1, now));
    std::vector<std::string> sent;
    std::jthread worker([&](std::stop_token token) {
      cache.run(token, [&](const auto &packet) {
        sent.push_back(packet);
        return true;
      });
    });
    for (int i = 0; i < 100 && cache.stats().sent < 4; ++i) {
      std::this_thread::sleep_for(1ms);
    }
    worker.request_stop();
    worker.join();
    EXPECT_EQ(sent, (std::vector<std::string> {"3", "2", "2", "2"}));
    EXPECT_EQ(cache.stats().expired, 1u);
  }

  TEST(VideoRepair, RecoveryHonorsFrameWrapAndCooldown) {
    repair_t cache;
    const auto now = repair_t::clock::now();
    EXPECT_FALSE(cache.invalidate(1, now));
    cache.configure({52, 45, 8, 3}, 120, 45000, 1024, 1, 0, 10, now, false);
    EXPECT_FALSE(cache.invalidate(11, now));
    EXPECT_FALSE(cache.invalidate(UINT32_MAX - 1, now));
    EXPECT_FALSE(cache.invalidate(UINT32_MAX, now + 8ms));
    EXPECT_FALSE(cache.invalidate(UINT32_MAX, now + 9ms));
    EXPECT_TRUE(cache.invalidate(0, now + 16ms));
    for (unsigned i = 1; i <= 3; ++i) {
      EXPECT_FALSE(cache.invalidate(i, now + 16ms + 8ms * i));
    }
    EXPECT_FALSE(cache.invalidate(4, now + 600ms));
    EXPECT_FALSE(cache.invalidate(5, now + 608ms));
    EXPECT_TRUE(cache.invalidate(6, now + 616ms));
    EXPECT_EQ(cache.stats().escalated, 2u);
    cache.configure({52, 45, 8, 3}, 120, 45000, 1024, 1, 0, 11, now + 1200ms, true);
    for (unsigned i = 7; i <= 9; ++i) {
      EXPECT_FALSE(cache.invalidate(i, now + 1200ms + 8ms * i));
    }
  }
}  // namespace
