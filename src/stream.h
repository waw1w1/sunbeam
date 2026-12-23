/**
 * @file src/stream.h
 * @brief Declarations for the streaming protocols.
 */
#pragma once

// standard includes
#include <memory>
#include <utility>

// lib includes
#include <boost/asio.hpp>

// local includes
#include "audio.h"
#include "crypto.h"
#include "video.h"

namespace stream {
  constexpr auto VIDEO_STREAM_PORT = 9;  ///< GameStream base-port offset used for the video UDP stream.
  constexpr auto CONTROL_PORT = 10;  ///< GameStream base-port offset used for the control channel.
  constexpr auto AUDIO_STREAM_PORT = 11;  ///< GameStream base-port offset used for the audio UDP stream.

  struct session_t;
  class local_update_channel_t;

  /**
   * @brief Stream configuration shared by capture and network senders.
   */
  struct config_t {
    audio::config_t audio;  ///< Audio capture configuration for the stream.
    video::config_t monitor;  ///< Video capture and encoder configuration for the selected monitor.

    int packetsize;  ///< Maximum payload size for network packets.
    int minRequiredFecPackets;  ///< Minimum recovery packets required before FEC is emitted.
    int mlFeatureFlags;  ///< Moonlight feature flags negotiated for this session.
    int controlProtocolType;  ///< GameStream control protocol variant selected by the client.
    int audioQosType;  ///< Audio QoS type.
    int videoQosType;  ///< Video QoS type.

    uint32_t encryptionFlagsEnabled;  ///< Bitmask of GameStream encryption features enabled for the session.

    std::optional<int> gcmap;  ///< Optional game-controller mapping override from the launch request.
    int video_budget_kbps = 0;  ///< Negotiated video wire allowance before automatic FEC headroom.
  };

  namespace session {
    /**
     * @brief Enumerates supported state options.
     */
    enum class state_e : int {
      STOPPED,  ///< The session is stopped
      STOPPING,  ///< The session is stopping
      STARTING,  ///< The session is starting
      RUNNING,  ///< The session is running
    };

    /**
     * @brief Allocate and initialize platform input state for a stream.
     *
     * @param config Configuration values to apply.
     * @param launch_session Launch session.
     * @return Allocated object or identifier, or an error value on failure.
     */
    std::shared_ptr<session_t> alloc(config_t &config, rtsp_stream::launch_session_t &launch_session);
    /**
     * @brief Start a streaming session for the supplied peer address.
     *
     * @param session Active streaming or pairing session for the request.
     * @param addr_string Addr string.
     * @return Start status.
     */
    int start(session_t &session, const std::string &addr_string);
    /**
     * @brief Stop a streaming session and prevent more packets from being queued.
     *
     * @param session Active streaming or pairing session for the request.
     */
    void stop(session_t &session);
    /**
     * @brief Wait for worker threads owned by the session to exit.
     *
     * @param session Active streaming or pairing session for the request.
     * @param cancel_app Whether the caller will stop the app and restore ordinary display configuration.
     */
    void join(session_t &session, bool cancel_app = false);
    /**
     * @brief Platform handle returned from stream setup.
     *
     * @param session Active streaming or pairing session for the request.
     * @return Current lifecycle state for the stream session.
     */
    state_e state(session_t &session);
    /**
     * @brief Return the paired client certificate for a stream session.
     *
     * @param session Active streaming or pairing session for the request.
     * @return PEM certificate associated with the session's client.
     */
    const std::string &client_cert(session_t &session);

    /** @brief Whether this stream must stop before the display owner exits. */
    bool is_viewer(const session_t &session);

    /**
     * @brief Access the diagnostic measurements owned by an active streaming session.
     * @param session Stream receiving video encoder output.
     * @return Shared diagnostic state, or null if @p session is absent or has not started.
     */
    std::shared_ptr<diagnostics::session_t> video_diagnostics(session_t *session);

    /**
     * @brief Check for a current Moonbeam acknowledgment of this exact video frame.
     *
     * @param session Stream that owns the control channel.
     * @param frame Video frame number to check.
     * @return True when fresh feedback confirms decoder submission.
     */
    bool video_submitted(session_t *session, std::uint32_t frame);

    /**
     * @brief Access this session's lossless overlay channel when the control protocol supports it.
     *
     * @param session Stream that owns the control channel.
     * @return The negotiated channel, or null if unavailable.
     */
    local_update_channel_t *local_updates(session_t *session);

    /**
     * @brief Wake the control thread after placing a new lossless snapshot in its mailbox.
     *
     * @param session Stream that owns the control channel.
     */
    void notify_local_update(session_t *session);

    /**
     * @brief Cumulative sent video UDP payload, including FEC, encryption and retransmits when savings are enabled.
     *
     * @param session Stream that owns the control channel.
     * @return Total payload bytes recorded for this stream.
     */
    std::uint64_t video_bytes(session_t *session);
  }  // namespace session
}  // namespace stream
