/**
 * @file tests/unit/test_stream.cpp
 * @brief Test src/stream.*
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// lib includes
#include <rs.h>

// local includes
#include <src/network.h>
#include <src/platform/common.h>
#include <src/stream_client_feedback.h>

#ifdef _WIN32
  // local includes
  #include <src/platform/windows/control_wake.h>
#endif

namespace stream {
  void concat_and_insert(uint64_t insert_size, uint64_t slice_size, std::string_view data1, std::string_view data2, std::vector<uint8_t> &result);
  std::optional<std::pair<std::uint16_t, std::string_view>> parse_control_packet(const ENetPacket &packet);
  bool test_receive_ping_endpoints(bool session_id_pings);
  /** @brief Return a packed gamepad feedback message before transport encoding. */
  std::string test_feedback_wire(const platf::gamepad_feedback_msg_t &msg);

  namespace fec {
    /**
     * @brief Return the production video FEC data-shard limit.
     *
     * @param percentage Recovery-shard percentage between 0 and 100.
     * @return Maximum data shards in one 8-bit Reed-Solomon block.
     */
    int max_data_shards(int percentage);
    /** @brief Collect data and parity datagrams using the production segmentation runs. */
    std::vector<std::string> test_video_wire(std::string_view frame, size_t blocksize, unsigned parity, bool compact, size_t batch);
    /** @brief Invoke the production FEC sender with one reusable buffer. */
    std::vector<std::string> test_encode_blocks(const std::vector<std::string> &frames, size_t blocksize, size_t percentage, size_t minimum);
  }  // namespace fec
}  // namespace stream

TEST(GamepadFeedbackTest, PreservesTypeLengthIdAndAllPayloadBytes) {
  using msg = platf::gamepad_feedback_msg_t;
  using namespace std::literals;
  EXPECT_EQ(stream::test_feedback_wire(msg::make_rumble(0x1234, 0x8765, 0xabcd)), "\x0b\x01\x0a\x00\xee\xff\xc0\x00\x34\x12\x65\x87\xcd\xab"s);
  EXPECT_EQ(stream::test_feedback_wire(msg::make_rumble_triggers(0x1234, 0x8765, 0xabcd)), "\x00\x55\x06\x00\x34\x12\x65\x87\xcd\xab"s);
  EXPECT_EQ(stream::test_feedback_wire(msg::make_motion_event_state(0x1234, 2, 0x2345)), "\x01\x55\x05\x00\x34\x12\x45\x23\x02"s);
  EXPECT_EQ(stream::test_feedback_wire(msg::make_rgb_led(0x1234, 0, 127, 255)), "\x02\x55\x05\x00\x34\x12\x00\x7f\xff"s);
  EXPECT_EQ(stream::test_feedback_wire(msg::make_player_leds(0x1234, 10, 5)), "\x04\x55\x04\x00\x34\x12\x0a\x05"s);
  const auto effects = msg::make_adaptive_triggers(0x1234, 12, 2, 8, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9}, {10, 11, 12, 13, 14, 15, 16, 17, 18, 255});
  EXPECT_EQ(stream::test_feedback_wire(effects), "\x03\x55\x19\x00\x34\x12\x0c\x02\x08\x00\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0a\x0b\x0c\x0d\x0e\x0f\x10\x11\x12\xff"s);
  msg unknown {};
  unknown.type = static_cast<platf::gamepad_feedback_e>(255);
  EXPECT_TRUE(stream::test_feedback_wire(unknown).empty());
}

/**
 * @brief Preserve the 8-bit shard limits for disabled, default, and maximum FEC.
 */
TEST(StreamFecTests, PreservesVideoShardLimits) {
  EXPECT_EQ(stream::fec::max_data_shards(0), 255);
  EXPECT_EQ(stream::fec::max_data_shards(20), 212);
  EXPECT_EQ(stream::fec::max_data_shards(100), 127);
}

/** @brief A short final AV1 packet restores the original bytes after any single data loss. */
TEST(StreamFecTests, CompactTailKeepsParityAndReconstructsDroppedDataExactly) {
  constexpr size_t block = 1408;
  for (const auto length : {41u, 1407u, 1408u, 1441u, 2815u, 39457u}) {
    std::string frame(length, '\0');
    for (unsigned i = 0; i < length; ++i) {
      frame[i] = static_cast<char>((i * 17 + i / 256) & 255);
    }
    frame.back() = '\0';  // A real final zero byte must be kept.
    const auto n = (length + block - 1) / block;
    for (const auto pct : {0u, 10u, 60u}) {
      const auto padded = stream::fec::test_video_wire(frame, block, pct, false, 64);
      for (const auto batch : {1u, 2u, 4u, 64u}) {
        auto wire = stream::fec::test_video_wire(frame, block, pct, true, batch);
        ASSERT_EQ(wire.size(), padded.size());
        ASSERT_GE(wire.size(), n);
        std::string joined;
        for (size_t i = 0; i < wire.size(); ++i) {
          EXPECT_EQ(wire[i].size(), i + 1 == n ? length - (n - 1) * block : block);
          if (i < n) {
            joined += wire[i];
          }
          wire[i].resize(block, '\0');
          EXPECT_EQ(wire[i], padded[i]);
        }
        EXPECT_EQ(joined, frame);
        if (pct && batch == 4) {
          auto rs = reed_solomon_new(static_cast<int>(n), static_cast<int>(wire.size() - n));
          ASSERT_NE(rs, nullptr);
          for (size_t lost = 0; lost < n; ++lost) {
            auto received = wire;
            received[lost].assign(block, '\0');
            std::vector<std::uint8_t> missing(wire.size());
            missing[lost] = 1;
            std::vector<std::uint8_t *> parts;
            for (auto &shard : received) {
              parts.push_back(reinterpret_cast<std::uint8_t *>(shard.data()));
            }
            EXPECT_EQ(reed_solomon_decode(rs, parts.data(), missing.data(), static_cast<int>(wire.size()), block), 0);
            EXPECT_EQ(received[lost], padded[lost]);
          }
          reed_solomon_release(rs);
        }
      }
    }
  }
}

/** @brief Compare reused parity matrices and padded tails with fresh Reed-Solomon output. */
TEST(StreamFecTests, ReusedBlocksMatchFreshParityAndNeverRetainOldPadding) {
  constexpr size_t block = 1040;
  const std::vector<std::string> frames {std::string(block * 6, 'a'), std::string(block * 5 + 1, 'b'), "tiny", std::string(block, 'x'), std::string(block * 4 - 1, 'y')};
  for (int pct : {0, 20, 100}) {
    const auto wire = stream::fec::test_encode_blocks(frames, block, pct, 2);
    ASSERT_EQ(wire.size(), frames.size());
    for (size_t i = 0; i < frames.size(); ++i) {
      const int n = static_cast<int>((frames[i].size() + block - 1) / block);
      const int parity = pct ? std::max(2, (n * pct + 99) / 100) : 0;
      auto expected = frames[i];
      expected.resize((n + parity) * block, '\0');
      if (parity) {
        std::vector<uint8_t *> pointers;
        for (int k = 0; k < n + parity; ++k) {
          pointers.push_back(reinterpret_cast<uint8_t *>(expected.data()) + k * block);
        }
        auto encoder = reed_solomon_new(n, parity);
        ASSERT_NE(encoder, nullptr);
        EXPECT_EQ(reed_solomon_encode(encoder, pointers.data(), n + parity, block), 0);
        reed_solomon_release(encoder);
      }
      EXPECT_EQ(wire[i], expected);
    }
  }
}

/**
 * @brief Every supported FEC percentage fills the encoder without exceeding its shard limit.
 */
TEST(StreamFecTests, FitsDataAndRoundedParityWithinEncoderLimit) {
  for (int percentage = 1; percentage <= 100; ++percentage) {
    SCOPED_TRACE(percentage);
    const auto data_shards = stream::fec::max_data_shards(percentage);
    const auto parity_shards = (data_shards * percentage + 99) / 100;
    auto encoder = reed_solomon_new(data_shards, parity_shards);
    ASSERT_NE(encoder, nullptr);
    reed_solomon_release(encoder);

    const auto next_data_shards = data_shards + 1;
    const auto next_parity_shards = (next_data_shards * percentage + 99) / 100;
    EXPECT_GT(next_data_shards + next_parity_shards, RS8_DATA_SHARDS_MAX);
  }
}

TEST(StreamPingTests, KeepsLegacyAudioAndVideoSenderEndpointsSeparate) {
  for (int attempt = 0; attempt < 20; ++attempt) {
    ASSERT_TRUE(stream::test_receive_ping_endpoints(false)) << "Attempt " << attempt;
  }
}

TEST(StreamPingTests, KeepsSessionIdAudioAndVideoSenderEndpointsSeparate) {
  for (int attempt = 0; attempt < 20; ++attempt) {
    ASSERT_TRUE(stream::test_receive_ping_endpoints(true)) << "Attempt " << attempt;
  }
}

TEST(ConcatAndInsertTests, ConcatNoInsertionTest) {
  std::array<char, 2> b1 = {'a', 'b'};
  std::array<char, 3> b2 = {'c', 'd', 'e'};
  std::vector<uint8_t> res(40, 0xff);
  stream::concat_and_insert(0, 2, std::string_view {b1.data(), b1.size()}, std::string_view {b2.data(), b2.size()}, res);
  auto expected = std::vector<uint8_t> {'a', 'b', 'c', 'd', 'e'};
  ASSERT_EQ(res, expected);
}

TEST(ConcatAndInsertTests, ConcatLargeStrideTest) {
  std::array<char, 2> b1 = {'a', 'b'};
  std::array<char, 3> b2 = {'c', 'd', 'e'};
  std::vector<uint8_t> res(40, 0xff);
  stream::concat_and_insert(1, b1.size() + b2.size() + 1, std::string_view {b1.data(), b1.size()}, std::string_view {b2.data(), b2.size()}, res);
  auto expected = std::vector<uint8_t> {0, 'a', 'b', 'c', 'd', 'e'};
  ASSERT_EQ(res, expected);
}

TEST(ConcatAndInsertTests, ConcatSmallStrideTest) {
  std::array<char, 2> b1 = {'a', 'b'};
  std::array<char, 3> b2 = {'c', 'd', 'e'};
  std::vector<uint8_t> res(40, 0xff);
  stream::concat_and_insert(1, 1, std::string_view {b1.data(), b1.size()}, std::string_view {b2.data(), b2.size()}, res);
  auto expected = std::vector<uint8_t> {0, 'a', 0, 'b', 0, 'c', 0, 'd', 0, 'e'};
  ASSERT_EQ(res, expected);
}

TEST(ControlPacketTests, RejectsZeroLengthPacket) {
  net::packet_t packet {enet_packet_create(nullptr, 0, 0)};

  ASSERT_NE(packet, nullptr);
  EXPECT_EQ(packet->data, nullptr);
  EXPECT_EQ(stream::parse_control_packet(*packet), std::nullopt);
}

TEST(ControlPacketTests, RejectsOneBytePacket) {
  const std::uint8_t data {0x06};
  net::packet_t packet {enet_packet_create(&data, sizeof(data), 0)};

  ASSERT_NE(packet, nullptr);
  EXPECT_EQ(stream::parse_control_packet(*packet), std::nullopt);
}

TEST(ControlPacketTests, AcceptsTypeWithoutPayload) {
  const std::array<std::uint8_t, 2> data {0x06, 0x02};
  net::packet_t packet {enet_packet_create(data.data(), data.size(), 0)};

  ASSERT_NE(packet, nullptr);
  auto message = stream::parse_control_packet(*packet);
  ASSERT_TRUE(message);
  EXPECT_EQ(message->first, 0x0206);
  EXPECT_TRUE(message->second.empty());
}

TEST(ControlPacketTests, AcceptsTypeAndPayload) {
  const std::array<std::uint8_t, 5> data {0x06, 0x02, 'a', 'b', 'c'};
  net::packet_t packet {enet_packet_create(data.data(), data.size(), 0)};

  ASSERT_NE(packet, nullptr);
  auto message = stream::parse_control_packet(*packet);
  ASSERT_TRUE(message);
  EXPECT_EQ(message->first, 0x0206);
  EXPECT_EQ(message->second, "abc");
}

namespace {
  /**
   * @brief Make a Moonlight FEC report with three missing data packets and enough parity for recovery.
   * @param frame Frame index encoded in big-endian order.
   * @param block Zero-based FEC block index.
   * @param block_count Number of FEC blocks in the frame.
   * @return Encoded control payload.
   */
  std::string fec_report(std::uint32_t frame, char block = 0, char block_count = 1) {
    using namespace std::string_literals;
    auto report =
      "\x00\x00\x00\x00"  // Frame index.
      "\x00\x14"  // Highest received sequence number.
      "\x00\x11"  // Next contiguous sequence number.
      "\x00\x01"  // Missing packets before the highest received sequence number.
      "\x00\x14"  // Total data packets.
      "\x00\x04"  // Total parity packets.
      "\x00\x11"  // Received data packets.
      "\x00\x03"  // Received parity packets.
      "\x14\x00\x01"s;  // FEC percentage, block index, and block count.
    report[0] = static_cast<char>(frame >> 24);
    report[1] = static_cast<char>(frame >> 16);
    report[2] = static_cast<char>(frame >> 8);
    report[3] = static_cast<char>(frame);
    report[19] = block;
    report[20] = block_count;
    return report;
  }
}  // namespace

TEST(ClientFecFeedbackTests, ClassifiesDeficitFromBigEndianDataAndParityCounts) {
  stream::client_fec_feedback_t feedback;

  const auto recovery_threshold_met = feedback.accept(fec_report(0x12345678));
  ASSERT_TRUE(recovery_threshold_met);
  EXPECT_EQ(recovery_threshold_met->missing_data_packets, 3);
  EXPECT_FALSE(recovery_threshold_met->insufficient_shards);

  auto report = fec_report(0x12345679);
  report[10] = 1;  // 276 data packets in a large block with FEC disabled.
  report[14] = 1;  // 273 received data packets.
  report[13] = report[17] = report[18] = 0;
  const auto recovery_threshold_not_met = feedback.accept(report);
  ASSERT_TRUE(recovery_threshold_not_met);
  EXPECT_EQ(recovery_threshold_not_met->missing_data_packets, 3);
  EXPECT_TRUE(recovery_threshold_not_met->insufficient_shards);
}

TEST(ClientFecFeedbackTests, RejectsInvalidReportsWithoutConsumingTheBlock) {
  stream::client_fec_feedback_t feedback;
  const auto valid = fec_report(123);
  for (std::size_t length = 0; length < valid.size(); ++length) {
    EXPECT_FALSE(feedback.accept(std::string_view {valid}.substr(0, length)));
  }
  EXPECT_FALSE(feedback.accept(valid + '\0'));
  EXPECT_FALSE(feedback.accept(fec_report(123, 0, 0)));
  EXPECT_FALSE(feedback.accept(fec_report(123, 0, 5)));
  EXPECT_FALSE(feedback.accept(fec_report(123, 1, 1)));

  auto report = valid;
  report[11] = report[15] = 0;
  EXPECT_FALSE(feedback.accept(report));
  report = valid;
  report[15] = 21;
  EXPECT_FALSE(feedback.accept(report));
  report = valid;
  report[17] = 5;
  EXPECT_FALSE(feedback.accept(report));
  EXPECT_TRUE(feedback.accept(valid));
}

TEST(ClientFecFeedbackTests, CountsEachBlockOnceAcrossUnsequencedReportsAndFrameWraparound) {
  stream::client_fec_feedback_t feedback;
  EXPECT_TRUE(feedback.accept(fec_report(0xFFFFFFFF, 1, 4)));
  EXPECT_TRUE(feedback.accept(fec_report(0)));
  EXPECT_FALSE(feedback.accept(fec_report(0xFFFFFFFF, 1, 4)));
  EXPECT_TRUE(feedback.accept(fec_report(0xFFFFFFFF, 3, 4)));
  EXPECT_TRUE(feedback.accept(fec_report(0xFFFFFFFE)));
  EXPECT_FALSE(feedback.accept(fec_report(0)));
}

TEST(ClientFecFeedbackTests, ExpiresFramesOutsideTheDeduplicationWindow) {
  stream::client_fec_feedback_t feedback;
  EXPECT_TRUE(feedback.accept(fec_report(100)));
  EXPECT_TRUE(feedback.accept(fec_report(355)));
  EXPECT_FALSE(feedback.accept(fec_report(100)));
  EXPECT_TRUE(feedback.accept(fec_report(356)));
  EXPECT_FALSE(feedback.accept(fec_report(100, 1, 2)));
  EXPECT_TRUE(feedback.accept(fec_report(612)));
  EXPECT_TRUE(feedback.accept(fec_report(611)));
  EXPECT_FALSE(feedback.accept(fec_report(356, 1, 2)));
}

#ifdef _WIN32
/** @brief A patch wakes the control owner directly. Reading the notification must leave incoming data intact. */
TEST(ControlPacketTests, WakesForBothNewPixelsAndNormalInput) {
  using boost::asio::ip::udp;
  boost::asio::io_context io;
  platf::control_wake_t wake;
  EXPECT_FALSE(wake.init(INVALID_SOCKET));
  EXPECT_FALSE(wake);
  wake.notify();
  udp::socket receiver(io, {boost::asio::ip::address_v4::loopback(), 0});
  udp::socket sender(io, udp::v4());
  const auto socket = receiver.native_handle();
  ASSERT_TRUE(wake.init(socket));
  EXPECT_TRUE(wake);
  wake.notify();
  wake.notify();
  EXPECT_TRUE(wake.wait(socket));
  EXPECT_FALSE(wake.wait(socket));
  const std::array<char, 3> data {'a', 'b', 'c'};
  ASSERT_EQ(sender.send_to(boost::asio::buffer(data), receiver.local_endpoint()), data.size());
  ASSERT_TRUE(wake.wait(socket));
  std::array<char, 3> copy {};
  udp::endpoint source;
  ASSERT_EQ(receiver.receive_from(boost::asio::buffer(copy), source), copy.size());
  EXPECT_EQ(data, copy);
}
#endif
