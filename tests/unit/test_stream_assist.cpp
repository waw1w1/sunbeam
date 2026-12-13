/**
 * @file tests/unit/test_stream_assist.cpp
 * @brief Windows stream assistant protocol and device selection tests.
 */

// test includes
#include "../tests_common.h"

#ifdef _WIN32
  // standard includes
  #include <chrono>
  #include <string>
  #include <thread>

  // local includes
  #include "src/platform/windows/stream_assist.h"

namespace {
  using namespace stream::assist;

  TEST(StreamAssist, LimitsChatFallbackToKnownClientsAndEditorTokens) {
    EXPECT_TRUE(chat_application(L"qq.EXE"));
    EXPECT_TRUE(chat_application(L"Weixin.exe"));
    EXPECT_TRUE(chat_application(L"WeChat.exe"));
    EXPECT_FALSE(chat_application(L"QQMusic.exe"));
    EXPECT_FALSE(chat_application(L"NotWeChat.exe"));
    EXPECT_TRUE(chat_editor(L"ProseMirror is-empty ExEditor-qq-msg-editor"));
    EXPECT_TRUE(chat_editor(L"active ExEditor-qq-msg-editor"));
    EXPECT_TRUE(chat_editor(L"mmui::ChatInputField"));
    EXPECT_FALSE(chat_editor(L"chat-msg-area__tip--top-btn"));
    EXPECT_FALSE(chat_editor(L"ProseMirror-readonly"));
    EXPECT_FALSE(chat_editor(L""));
  }

  TEST(StreamAssist, RespondsOnlyToVersionOneAndHonorsDisabledKeyboard) {
    session_t session;
    std::string settings_packet(12, 0);
    session.configure("", true);
    session.configure(settings_packet, true);
    EXPECT_FALSE(session.poll());
    settings_packet[3] = 1;
    settings_packet[7] = 4;
    session.configure(settings_packet, true);
    EXPECT_FALSE(session.pending());
    settings_packet[7] = 1;
    settings_packet[11] = 42;
    session.configure(settings_packet, false);
    auto status_packet = session.poll();
    ASSERT_TRUE(status_packet);
    std::array<std::uint8_t, 16> expected {};
    expected[3] = 1;
    expected[7] = 42;
    EXPECT_EQ(*status_packet, expected);
    EXPECT_FALSE(session.poll());
  }

  TEST(StreamAssist, KeepsLatestTapAcrossSettingsOnlyAndCancelsOnDisplayChange) {
    session_t session;
    std::string packet(12, 0);
    packet[3] = packet[7] = packet[11] = 1;
    session.configure(packet, true);
    packet[11] = 2;
    session.configure(packet, true);
    packet[11] = 0;
    session.configure(packet, true);
    EXPECT_TRUE(session.pending());
    // No capture bounds yet. Even a focused editor must return zero.
    for (int i = 0; i < 300 && session.pending(); ++i) {
      if (auto reply = session.poll(); reply && (*reply)[7]) {
        EXPECT_EQ((*reply)[7], 2);
        EXPECT_EQ((*reply)[11], 0);
        EXPECT_FALSE(session.pending());
        packet[11] = 3;
        session.configure(packet, true);
        session.display({0, 0, 1920, 1080});
        EXPECT_FALSE(session.pending());
        EXPECT_FALSE(session.poll());
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    FAIL() << "Missing tap reply";
  }

  TEST(StreamAssist, RejectsStaleAudioBoundsLatencyAndRestartsSequence) {
    microphone_queue_t queue;
    std::string frame(168, 0);
    EXPECT_FALSE(queue.push(""));
    frame.replace(0, 4, 4, static_cast<char>(0xff));
    ASSERT_TRUE(queue.push(frame));
    frame.replace(0, 4, 4, 0);
    ASSERT_TRUE(queue.push(frame));
    EXPECT_FALSE(queue.push(frame));
    for (int i = 1; i <= 3; ++i) {
      frame[3] = frame[4] = i;
      ASSERT_TRUE(queue.push(frame));
    }
    for (int i = 1; i <= 3; ++i) {
      ASSERT_FALSE(queue.empty());
      EXPECT_EQ(queue.pop()[0], i);
    }
    EXPECT_TRUE(queue.empty());
    frame[3] = 0;
    EXPECT_FALSE(queue.push(frame));
    queue = {};
    EXPECT_TRUE(queue.push(frame));
  }

  TEST(StreamAssist, ReportsCableAvailabilityAndClosesOnDisable) {
    session_t session;
    std::string packet(12, 0);
    packet[3] = 1;
    packet[7] = 2;
    session.configure(packet, false);
    auto reply = session.poll();
    for (int i = 0; !reply && i < 300; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      reply = session.poll();
    }
    ASSERT_TRUE(reply);
    EXPECT_TRUE((*reply)[15] == 1 || (*reply)[15] == 2);
    RecordProperty("mic_status", static_cast<int>((*reply)[15]));
    packet[7] = 0;
    session.configure(packet, false);
    reply = session.poll();
    ASSERT_TRUE(reply);
    EXPECT_EQ((*reply)[15], 0);
  }

  TEST(StreamAssist, UsesCapturedDisplayAndRejectsOtherMonitors) {
    screen_t screen {1920, 120, 1280, 800};
    EXPECT_EQ(screen.position(1919, 320), 0u);
    EXPECT_EQ(screen.position(3200, 320), 0u);
    EXPECT_EQ(screen.position(1920, 120), 0u);
    EXPECT_EQ(screen.position(1920, 320), 2500u);
    EXPECT_EQ(screen.position(3199, 920), 10000u);
    EXPECT_EQ(screen.position(1920, 921), 0u);
  }

  TEST(StreamAssist, OnlyMatchesVirtualCableInput) {
    EXPECT_TRUE(cable(L"VB-Audio Virtual Cable", L"CABLE Input"));
    EXPECT_FALSE(cable(L"Speakers", L"CABLE Input"));
    EXPECT_FALSE(cable(L"VB-Audio Virtual Cable", L"CABLE Output"));
    EXPECT_FALSE(cable(L"VB-Audio Virtual Cable", L"CABLE In 16 Ch"));
    EXPECT_FALSE(cable(L"VB-Audio Cable A", L"CABLE Input"));
  }

  TEST(StreamAssist, RequiresStandardCableOutputForRecording) {
    EXPECT_TRUE(cable(L"VB-Audio Virtual Cable", L"CABLE Output", true));
    EXPECT_FALSE(cable(L"VB-Audio Virtual Cable", L"CABLE Input", true));
    EXPECT_FALSE(cable(L"Microphone", L"CABLE Output", true));
    EXPECT_FALSE(cable(L"VB-Audio Virtual Cable", L"", true));
  }

  TEST(StreamAssist, DecodesIndependentBlocksAndValidatesHeaders) {
    samples_t samples;
    std::string frame(168, 0);
    frame[4] = -2;
    frame[5] = -1;
    frame[8] = 0x17;
    ASSERT_TRUE(decode(frame, samples));
    EXPECT_EQ(samples[0], -2);
    EXPECT_EQ(samples[1], 9);
    EXPECT_EQ(samples[2], 15);
    const auto original = samples;
    frame.back() = static_cast<char>(0xf0);
    ASSERT_TRUE(decode(frame, samples));
    EXPECT_EQ(samples, original);
    frame[6] = 88;
    frame[8] = static_cast<char>(0xf7);
    ASSERT_TRUE(decode(frame, samples));
    EXPECT_EQ(samples[1], 32767);
    EXPECT_EQ(samples[2], -28669);
    frame[6] = 89;
    EXPECT_FALSE(decode(frame, samples));
    frame[6] = 0;
    frame[7] = 1;
    EXPECT_FALSE(decode(frame, samples));
    EXPECT_FALSE(decode("", samples));
  }
}  // namespace
#endif
