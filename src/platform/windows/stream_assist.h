/**
 * @file src/platform/windows/stream_assist.h
 * @brief Per-stream Moonbeam microphone and text focus control messages.
 */
#pragma once

// standard includes
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

struct IMMDeviceEnumerator;

namespace stream {
  struct session_t;
}

namespace stream::assist {
  constexpr std::uint16_t settings = 0x5517;  ///< Version, enabled features and tap identifier.
  constexpr std::uint16_t audio = 0x5518;  ///< Sequence and independent IMA block.
  constexpr std::uint16_t status = 0x5519;  ///< Version, tap identifier, caret height and microphone state.
  using samples_t = std::array<std::int16_t, 320>;  ///< Twenty milliseconds at 16 kHz.

  /** @brief Captured display relative to the virtual desktop origin, in physical pixels. */
  struct screen_t {
    int x;  ///< Left edge relative to the virtual desktop.
    int y;  ///< Top edge relative to the virtual desktop.
    int width;  ///< Captured width in pixels.
    int height;  ///< Captured height in pixels.
    /**
     * @brief Convert the caret bottom to ten-thousandths of the captured display height.
     *
     * @param left Caret left edge in desktop pixels.
     * @param bottom Caret bottom edge in desktop pixels.
     * @return Position from 1 to 10000, or zero outside the captured display.
     */
    std::uint32_t position(int left, int bottom) const;
  };

  /**
   * @brief Publish fresh capture bounds from either video capture path.
   *
   * @param session Stream that owns the control channel.
   * @param screen Current capture rectangle in desktop pixels.
   */
  void display(stream::session_t *session, screen_t screen);

  /**
   * @brief Decode one validated microphone packet without referring to earlier audio.
   *
   * @param packet Independent IMA block and header.
   * @param samples Receives 20 ms of mono PCM.
   * @return True if the packet was valid and decoded.
   */
  bool decode(std::string_view packet, samples_t &samples);

  /**
   * @brief Match the standard VB-CABLE endpoint for a capture or render device.
   *
   * @param adapter Audio adapter name.
   * @param endpoint Endpoint name.
   * @param capture Select the recording side instead of playback.
   * @return True for the requested side of standard VB-CABLE.
   */
  bool cable(std::wstring_view adapter, std::wstring_view endpoint, bool capture = false);

  /**
   * @brief Resolve the recording endpoint only when both sides of standard VB-CABLE are active.
   *
   * @param devices Windows endpoint enumerator.
   * @return Recording endpoint ID, or an empty string if either side is unavailable.
   */
  std::wstring cable_capture_id(IMMDeviceEnumerator *devices);

  /**
   * @brief Recognize the foreground chat executable by its complete basename.
   *
   * @param name Foreground executable basename.
   * @return True for a supported QQ or WeChat process.
   */
  bool chat_application(std::wstring_view name);

  /**
   * @brief Match editor class tokens reported by Chromium and Weixin accessibility providers.
   *
   * @param classes Space-separated accessibility class names.
   * @return True when a known message editor is present.
   */
  bool chat_editor(std::wstring_view classes);

  /** @brief Keep up to 60 ms of fresh audio for one microphone activation. */
  class microphone_queue_t {
  public:
    /**
     * @brief Accept independent blocks in ascending sequence order, allowing wraparound.
     *
     * @param packet Microphone packet with a sequence number.
     * @return True if the queue accepted the block.
     */
    bool push(std::string_view packet);

    /**
     * @brief Return whether the render worker should wait for another packet.
     *
     * @return True if no decoded block is waiting.
     */
    bool empty() const {
      return frames.empty();
    }

    /**
     * @brief Consume the oldest available frame from a nonempty queue.
     *
     * @return The decoded block removed from the front of the queue.
     */
    samples_t pop();

  private:
    std::optional<std::uint32_t> last_sequence;  ///< Newest accepted packet, even after playback.
    std::deque<samples_t> frames;  ///< Decoded blocks waiting for WASAPI.
  };

  /** @brief Keep UI Automation and WASAPI waits off the ENet thread and independent of each other. */
  class session_t {
  public:
    /** @brief Cancel workers and discard queued audio before stream teardown. */
    ~session_t();
    /**
     * @brief Update the capture bounds on display changes.
     *
     * @param screen Current capture rectangle in desktop pixels.
     */
    void display(screen_t screen);
    /**
     * @brief Apply a versioned request from the encrypted control channel.
     *
     * @param packet Client feature settings and tap identifier.
     * @param keyboard Whether the host accepts keyboard input.
     */
    void configure(std::string_view packet, bool keyboard);
    /**
     * @brief Enqueue only valid, newer packets while a virtual cable is open.
     *
     * @param packet Microphone payload received on the control channel.
     */
    void receive(std::string_view packet);
    /**
     * @brief Request a shorter network wait only while a worker is preparing a response.
     *
     * @return True while a response is in progress.
     */
    bool pending();
    /**
     * @brief Collect responses for reliable transmission by the control thread.
     *
     * @return A pending status message, or no value if no update is ready.
     */
    std::optional<std::array<std::uint8_t, 16>> poll();

  private:
    /** @brief Probe only the latest click after the foreground application processes it. */
    void focus(std::stop_token stop);
    /** @brief Own the render endpoint and drain the bounded queue on a dedicated COM thread. */
    void render(std::stop_token stop);

    std::mutex mutex;
    std::condition_variable changed;
    screen_t screen {};
    std::uint32_t tap = 0;
    std::chrono::steady_clock::time_point deadline;
    std::optional<std::pair<std::uint32_t, std::uint32_t>> result;
    bool enabled = false;
    bool report = false;
    std::uint32_t mic = 0;
    std::uint64_t generation = 0;
    microphone_queue_t frames;
    std::jthread focus_worker;
    std::jthread audio_worker;
  };
}  // namespace stream::assist
