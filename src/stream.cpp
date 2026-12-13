/**
 * @file src/stream.cpp
 * @brief Definitions for the streaming protocols.
 */

// standard includes
#include <array>
#include <cstring>
#include <fstream>
#include <future>
#include <optional>
#include <queue>
#include <utility>

// lib includes
#include <boost/endian/arithmetic.hpp>
#include <boost/endian/conversion.hpp>
#include <openssl/err.h>
#include <rs.h>

// Keep this separate so clang-format preserves the include order.
#include "compat/moonlight.h"

// local includes
#include "config.h"
#include "display_device.h"
#include "globals.h"
#include "input.h"
#include "live_modules.h"
#include "local_update_channel.h"
#include "logging.h"
#include "network.h"
#include "platform/common.h"
#ifdef _WIN32
  #include "platform/windows/control_wake.h"
  #include "platform/windows/stream_assist.h"
#endif
#include "process.h"
#include "stream.h"
#include "stream_adaptation.h"
#include "stream_client_feedback.h"
#include "stream_diagnostics.h"
#include "super_screen_session.h"
#include "sync.h"
#include "system_tray.h"
#include "thread_safe.h"
#include "utility.h"
#include "video_pacing.h"
#include "video_repair.h"

constexpr int IDX_START_A = 0;  ///< Control-stream message index for the first stream-start packet.
constexpr int IDX_START_B = 1;  ///< Control-stream message index for the second stream-start packet.
constexpr int IDX_INVALIDATE_REF_FRAMES = 2;  ///< Control-stream message index for invalidate ref frames.
constexpr int IDX_LOSS_STATS = 3;  ///< Control-stream message index for loss stats.
constexpr int IDX_INPUT_DATA = 5;  ///< Control-stream message index for input data.
constexpr int IDX_RUMBLE_DATA = 6;  ///< Control-stream message index for rumble data.
constexpr int IDX_TERMINATION = 7;  ///< Control-stream message index for termination.
constexpr int IDX_PERIODIC_PING = 8;  ///< Control-stream message index for periodic ping.
constexpr int IDX_REQUEST_IDR_FRAME = 9;  ///< Control-stream message index for request idr frame.
constexpr int IDX_ENCRYPTED = 10;  ///< Control-stream message index for encrypted.
constexpr int IDX_HDR_MODE = 11;  ///< Control-stream message index for hdr mode.
constexpr int IDX_RUMBLE_TRIGGER_DATA = 12;  ///< Control-stream message index for rumble trigger data.
constexpr int IDX_SET_MOTION_EVENT = 13;  ///< Control-stream message index for set motion event.
constexpr int IDX_SET_RGB_LED = 14;  ///< Control-stream message index for set rgb led.
constexpr int IDX_SET_ADAPTIVE_TRIGGERS = 15;  ///< Control-stream message index for set adaptive triggers.
constexpr int IDX_SET_PLAYER_LEDS = 16;  ///< Control-stream message index for set player indicator LEDs.

static const std::array<short, 17> packetTypes = {
  0x0305,  // Start A
  0x0307,  // Start B
  0x0301,  // Invalidate reference frames
  0x0201,  // Loss Stats
  0x0204,  // Frame Stats (unused)
  0x0206,  // Input data
  0x010b,  // Rumble data
  0x0109,  // Termination
  0x0200,  // Periodic Ping
  0x0302,  // IDR frame
  0x0001,  // fully encrypted
  0x010e,  // HDR mode
  0x5500,  // Rumble triggers (Sunshine protocol extension)
  0x5501,  // Set motion event (Sunshine protocol extension)
  0x5502,  // Outbound Set RGB LED (inbound 0x5502 is SS_FRAME_FEC_PTYPE)
  0x5503,  // Set Adaptive triggers (Sunshine protocol extension)
  0x5504,  // Set player indicator LEDs (Sunshine protocol extension)
};

namespace asio = boost::asio;
namespace sys = boost::system;

using asio::ip::tcp;
using asio::ip::udp;

using namespace std::literals;

namespace stream {

  /**
   * @brief Enumerates supported socket options.
   */
  enum class socket_e : int {
    video,  ///< Video
    audio  ///< Audio
  };

#pragma pack(push, 1)

  /**
   * @brief Packed short video frame header sent before video payload bytes.
   */
  struct video_short_frame_header_t {
    /**
     * @brief Return a pointer to the protocol payload following the packet header.
     *
     * @return Parsed or serialized payload data.
     */
    uint8_t *payload() {
      return (uint8_t *) (this + 1);
    }

    std::uint8_t headerType;  ///< Always 0x01 for short headers.

    // Sunshine extension
    // Frame processing latency, in 1/10 ms units
    //     zero when the frame is repeated or there is no backend implementation
    boost::endian::little_uint16_at frame_processing_latency;  ///< Frame processing latency.

    // Currently known values:
    // 1 = Normal P-frame
    // 2 = IDR-frame
    // 4 = P-frame with intra-refresh blocks
    // 5 = P-frame after reference frame invalidation
    std::uint8_t frameType;  ///< Frame type.

    // Length of the final packet payload for codecs that cannot handle
    // zero padding, such as AV1 (Sunshine extension).
    boost::endian::little_uint16_at lastPayloadLen;  ///< Last payload len.

    std::array<std::uint8_t, 2> unknown;  ///< Reserved bytes with no known client-visible meaning.
  };

  static_assert(
    sizeof(video_short_frame_header_t) == 8,
    "Short frame header must be 8 bytes"
  );

  /**
   * @brief Packed RTP and video headers for an unencrypted video packet.
   */
  struct video_packet_raw_t {
    /**
     * @brief Return a pointer to the protocol payload following the packet header.
     *
     * @return Parsed or serialized payload data.
     */
    uint8_t *payload() {
      return (uint8_t *) (this + 1);
    }

    RTP_PACKET rtp;  ///< RTP header that prefixes this payload.
    std::array<char, 4> reserved;  ///< Reserved protocol padding bytes.

    NV_VIDEO_PACKET packet;  ///< GameStream video packet header.
  };

  /**
   * @brief AES-GCM prefix written before encrypted video packet payloads.
   */
  struct video_packet_enc_prefix_t {
    /**
     * @brief IV.
     */
    std::array<std::uint8_t, 12> iv;  // 12-byte IV is ideal for AES-GCM
    std::uint32_t frameNumber;  ///< Frame number.
    std::array<std::uint8_t, 16> tag;  ///< Authentication tag appended to the encrypted payload.
  };

  /**
   * @brief Packed RTP header for an audio packet.
   */
  struct audio_packet_t {
    RTP_PACKET rtp;  ///< RTP header that prefixes this payload.
  };

  /**
   * @brief Packed control-channel header used before control payloads.
   */
  struct control_header_v2 {
    std::uint16_t type;  ///< Control message type.
    std::uint16_t payloadLength;  ///< Payload length.

    /**
     * @brief Return a pointer to the protocol payload following the packet header.
     *
     * @return Parsed or serialized payload data.
     */
    uint8_t *payload() {
      return (uint8_t *) (this + 1);
    }
  };

  /**
   * @brief Control-channel termination message payload.
   */
  struct control_terminate_t {
    control_header_v2 header;  ///< Control message header preceding this payload.

    std::uint32_t ec;  ///< Error code reported by the termination message.
  };

  /**
   * @brief Control payload that sets controller rumble motors.
   */
  struct control_rumble_t {
    control_header_v2 header;  ///< Control message header preceding this payload.

    std::uint32_t useless;  ///< Reserved field kept for protocol compatibility.

    std::uint16_t id;  ///< Controller identifier associated with this message.
    std::uint16_t lowfreq;  ///< Low-frequency rumble motor intensity.
    std::uint16_t highfreq;  ///< High-frequency rumble motor intensity.
  };

  /**
   * @brief Control payload that sets trigger rumble motors.
   */
  struct control_rumble_triggers_t {
    control_header_v2 header;  ///< Control message header preceding this payload.

    std::uint16_t id;  ///< Controller identifier associated with this message.
    std::uint16_t left;  ///< Left trigger or motor intensity.
    std::uint16_t right;  ///< Right trigger or motor intensity.
  };

  /**
   * @brief Control payload that enables or disables motion reports.
   */
  struct control_set_motion_event_t {
    control_header_v2 header;  ///< Control message header preceding this payload.

    std::uint16_t id;  ///< Controller identifier associated with this message.
    std::uint16_t reportrate;  ///< Requested motion report rate.
    std::uint8_t type;  ///< Protocol or controller type discriminator.
  };

  /**
   * @brief Control payload that sets controller RGB LED color.
   */
  struct control_set_rgb_led_t {
    control_header_v2 header;  ///< Control message header preceding this payload.

    std::uint16_t id;  ///< Controller identifier associated with this message.
    std::uint8_t r;  ///< Red LED channel.
    std::uint8_t g;  ///< Green LED channel.
    std::uint8_t b;  ///< Blue LED channel.
  };

  /**
   * @brief Control payload that sets controller player indicator LEDs.
   */
  struct control_set_player_leds_t {
    control_header_v2 header;  ///< Control message header preceding this payload.

    std::uint16_t id;  ///< Controller identifier associated with this message.
    std::uint8_t solid;  ///< Four-bit mask of solid player indicators.
    std::uint8_t flashing;  ///< Four-bit mask of flashing player indicators.
  };

  /**
   * @brief Control payload that configures DualSense adaptive triggers.
   */
  struct control_adaptive_triggers_t {
    control_header_v2 header;  ///< Control message header preceding this payload.

    std::uint16_t id;  ///< Controller identifier associated with this message.
    /**
     * 0x04 - Right trigger
     * 0x08 - Left trigger
     */
    std::uint8_t event_flags;
    std::uint8_t type_left;  ///< Adaptive-trigger mode for the left trigger.
    std::uint8_t type_right;  ///< Adaptive-trigger mode for the right trigger.
    std::array<std::uint8_t, DS_EFFECT_PAYLOAD_SIZE> left;  ///< Left adaptive-trigger effect payload.
    std::array<std::uint8_t, DS_EFFECT_PAYLOAD_SIZE> right;  ///< Right adaptive-trigger effect payload.
  };

  /**
   * @brief Control payload that toggles HDR mode and carries metadata.
   */
  struct control_hdr_mode_t {
    control_header_v2 header;  ///< Control message header preceding this payload.

    std::uint8_t enabled;  ///< Nonzero when HDR should be enabled.

    // Sunshine protocol extension
    SS_HDR_METADATA metadata;  ///< HDR10 metadata sent with the control message.
  };

  /**
   * @brief Packed encrypted control-channel envelope.
   */
  struct control_encrypted_t {
    std::uint16_t encryptedHeaderType;  ///< Always LE 0x0001.
    std::uint16_t length;  ///< Size of seq, tag, secondary header, and data.

    // seq is accepted as an arbitrary value in Moonlight
    std::uint32_t seq;  ///< Monotonically increasing sequence number used as the AES-GCM IV.

    /**
     * @brief Return a pointer to the protocol payload following the packet header.
     *
     * @return Parsed or serialized payload data.
     */
    uint8_t *payload() {
      return (uint8_t *) (this + 1);
    }

    // encrypted control_header_v2 and payload data follow
  };

  /**
   * @brief Pointer to a packed encrypted control-channel envelope.
   */
  using control_encrypted_p = control_encrypted_t *;

  /**
   * @brief Packed RTP and FEC headers for an audio recovery packet.
   */
  struct audio_fec_packet_t {
    RTP_PACKET rtp;  ///< RTP header that prefixes this payload.
    AUDIO_FEC_HEADER fecHeader;  ///< Audio forward-error-correction header.
  };

#pragma pack(pop)

  static_assert(sizeof(video_packet_raw_t) == sizeof(RTP_PACKET) + 4 + sizeof(NV_VIDEO_PACKET));
  static_assert(offsetof(video_packet_raw_t, packet) == sizeof(RTP_PACKET) + 4);
  static_assert(sizeof(video_packet_enc_prefix_t) == 32);
  static_assert(offsetof(video_packet_enc_prefix_t, frameNumber) == 12);
  static_assert(offsetof(video_packet_enc_prefix_t, tag) == 16);
  static_assert(sizeof(control_adaptive_triggers_t) == 9 + 2 * DS_EFFECT_PAYLOAD_SIZE);
  static_assert(offsetof(control_adaptive_triggers_t, left) == 9);
  static_assert(offsetof(control_adaptive_triggers_t, right) == 9 + DS_EFFECT_PAYLOAD_SIZE);

  /**
   * @brief Round a byte count up to the next PKCS#7 padding boundary.
   *
   * @param size Number of bytes or elements requested.
   * @return `size` rounded up to the next PKCS#7 block boundary.
   */
  constexpr std::size_t round_to_pkcs7_padded(std::size_t size) {
    return ((size + 15) / 16) * 16;
  }

  constexpr std::size_t MAX_AUDIO_PACKET_SIZE = 1400;  ///< Protocol or platform constant for max audio packet size.

  /**
   * @brief AES key storage used for audio packet encryption.
   */
  using audio_aes_t = std::array<char, round_to_pkcs7_padded(MAX_AUDIO_PACKET_SIZE)>;

  /**
   * @brief Audio/video session identifier carried by GameStream packets.
   */
  using av_session_id_t = std::variant<asio::ip::address, std::string>;  // IP address or SS-Ping-Payload from RTSP handshake
  /**
   * @brief Mail queue carrying encoded stream packets to sender threads.
   */
  using message_queue_t = std::shared_ptr<safe::queue_t<std::pair<udp::endpoint, std::string>>>;
  /**
   * @brief Shared queue set used to distribute packet queues to broadcast workers.
   */
  using message_queue_queue_t = std::shared_ptr<safe::queue_t<std::tuple<socket_e, av_session_id_t, message_queue_t>>>;

  // return bytes written on success
  // return -1 on error
  static inline int encode_audio(bool encrypted, const audio::buffer_t &plaintext, uint8_t *destination, crypto::aes_t &iv, crypto::cipher::cbc_t &cbc) {
    // If encryption isn't enabled
    if (!encrypted) {
      std::ranges::copy(plaintext, destination);
      return (int) plaintext.size();
    }

    return cbc.encrypt(std::string_view {(char *) std::begin(plaintext), plaintext.size()}, destination, &iv);
  }

  static inline void while_starting_do_nothing(std::atomic<session::state_e> &state) {
    while (state.load(std::memory_order_acquire) == session::state_e::STARTING) {
      std::this_thread::sleep_for(1ms);
    }
  }

  /**
   * @brief ENet control server that routes incoming control packets to stream sessions.
   */
  class control_server_t {
  public:
    /**
     * @brief Bind the underlying socket or graphics resource to its target.
     *
     * @param address_family Address family.
     * @param port TCP or UDP port number.
     * @return Network operation status.
     */
    int bind(net::af_e address_family, std::uint16_t port) {
      _host = net::host_create(address_family, _addr, port);
#ifdef _WIN32
      if (_host && config::video.nv.local_updates && config::video.nv.static_saver && !wake.init(_host->socket)) {
        BOOST_LOG(warning) << "Local update notifications unavailable, using timed control service";
      }
#endif

      return !(bool) _host;
    }

    // Get session associated with address.
    // If none are found, try to find a session not yet claimed. (It will be marked by a port of value 0
    // If none of those are found, return nullptr
    /**
     * @brief Return the session value from the backend.
     *
     * @param peer Remote endpoint associated with the socket.
     * @param connect_data Connect data.
     * @return Existing session for the peer/connect-data pair, or nullptr when none matches.
     */
    session_t *get_session(const net::peer_t peer, uint32_t connect_data);

    // Circular dependency:
    //   iterate refers to session
    //   session refers to broadcast_ctx_t
    //   broadcast_ctx_t refers to control_server_t
    // Therefore, iterate is implemented further down the source file
    /**
     * @brief Visit each active control server session.
     *
     * @param interactive Whether a renderer is ready for low-latency desktop updates.
     * @param awaiting_focus Whether a click or microphone setup is awaiting a reply.
     */
    void iterate(bool interactive, bool awaiting_focus);

    /**
     * @brief Call the handler for a given control stream message.
     * @param type The message type.
     * @param session The session the message was received on.
     * @param payload The payload of the message.
     * @param reinjected `true` if this message is being reprocessed after decryption.
     */
    void call(std::uint16_t type, session_t *session, const std::string_view &payload, bool reinjected);

    /**
     * @brief Register or visit handlers stored in the map.
     *
     * @param type Protocol, message, or resource type selector.
     * @param cb Callback invoked for each matching message or session.
     */
    void map(uint16_t type, std::function<void(session_t *, const std::string_view &)> cb) {
      _map_type_cb.try_emplace(type, std::move(cb));
    }

    /**
     * @brief Send the serialized response over the active socket.
     *
     * @param payload Optional payload body to include in the response.
     * @param peer Remote endpoint associated with the socket.
     * @return Network operation status.
     */
    int send(const std::string_view &payload, net::peer_t peer) {
      if (auto packet = enet_packet_create(payload.data(), payload.size(), ENET_PACKET_FLAG_RELIABLE); enet_peer_send(peer, 0, packet)) {
        enet_packet_destroy(packet);

        return -1;
      }

      return 0;
    }

    /**
     * @brief Flush pending packets to the stream socket.
     */
    void flush() {
      enet_host_flush(_host.get());
    }

    // Callbacks
    std::unordered_map<std::uint16_t, std::function<void(session_t *, const std::string_view &)>> _map_type_cb;  ///< Control-message handlers keyed by packet type.

    // All active sessions (including those still waiting for a peer to connect)
    sync_util::sync_t<std::vector<session_t *>> _sessions;  ///< Active sessions registered with the control server.

    // ENet peer to session mapping for sessions with a peer connected
    sync_util::sync_t<std::map<net::peer_t, session_t *>> _peer_to_session;  ///< Peer to session.

    ENetAddress _addr;  ///< Local ENet address used by the control channel.
#ifdef _WIN32
    platf::control_wake_t wake;  ///< Let the encoder interrupt the incoming network wait.
#endif
    net::host_t _host;  ///< ENet host object that owns the control socket.
  };

  /**
   * @brief UDP broadcast socket and target address state.
   */
  struct broadcast_ctx_t {
    message_queue_queue_t message_queue_queue;  ///< Queues carrying encoded video and audio packets to sender threads.

    std::jthread recv_thread;  ///< Thread that receives incoming control-channel messages.
    std::jthread video_thread;  ///< Thread that sends encoded video packets.
    std::jthread audio_thread;  ///< Thread that sends encoded audio packets.
    std::jthread control_thread;  ///< Thread that runs the ENet control server.

    asio::io_context io_context;  ///< Asio context used by the UDP broadcast sockets.

    udp::socket video_sock {io_context};  ///< UDP socket bound for video packet transmission.
    udp::socket audio_sock {io_context};  ///< UDP socket bound for audio packet transmission.

    control_server_t control_server;  ///< ENet server for GameStream control packets.
  };

  /**
   * @brief Runtime state for one audio/video streaming session.
   */
  struct session_t {
    video_pacing_t pacing;  ///< Independent video pacing for this client.
    video_repair_t repair;  ///< Short-lived packet cache scoped to this connection.
    adaptation_t adaptation;  ///< Per-client link observations and parity budget.
#ifdef _WIN32
    std::unique_ptr<assist::session_t> assistant;  ///< Optional encrypted Moonbeam microphone and focus channel.
#endif
    std::unique_ptr<local_update_channel_t> overlays;  ///< Optional V2 session mailbox, owned until both workers exit.
    std::atomic<std::uint64_t> video_bytes {0};  ///< UDP payload including parity and repairs for idle reporting.
    std::atomic<bool> compact_av1 {false};  ///< A negotiated Moonbeam receiver can restore omitted FEC tail zeros.
    config_t config;  ///< Stream or encoder configuration captured for the worker.
    std::shared_ptr<diagnostics::session_t> diagnostics;  ///< Rolling host and client feedback measurements for this stream.

    safe::mail_t mail;  ///< Mailbox used to distribute packets and lifecycle events.

    std::shared_ptr<input::input_t> input;  ///< Platform input device state for this stream.

    std::jthread audioThread;  ///< Audio thread.
    std::jthread videoThread;  ///< Video thread.

    std::chrono::steady_clock::time_point pingTimeout;  ///< Deadline for receiving the next client ping.

    safe::shared_t<broadcast_ctx_t>::ptr_t broadcast_ref;  ///< Shared broadcast context retained while the session is active.

    boost::asio::ip::address localAddress;  ///< Local address.

    struct {
      std::string ping_payload;  ///< Payload expected from video-channel ping packets.

      int lowseq;  ///< Next base sequence number for video RTP packets.
      udp::endpoint peer;  ///< Client UDP endpoint for the video channel.

      std::optional<crypto::cipher::gcm_t> cipher;  ///< Optional AES-GCM cipher for encrypted video packets.
      std::uint64_t gcm_iv_counter;  ///< Counter incorporated into video AES-GCM initialization vectors.

      safe::mail_raw_t::event_t<unsigned> rate;  ///< Encoder-thread bitrate adjustment.
      safe::mail_raw_t::event_t<bool> idr_events;  ///< Event requesting an instantaneous decoder refresh frame.
      safe::mail_raw_t::event_t<std::pair<int64_t, int64_t>> invalidate_ref_frames_events;  ///< Event carrying the reference-frame range to invalidate.

      std::unique_ptr<platf::deinit_t> qos;  ///< Lifetime guard for video-socket QoS configuration.
    } video;  ///< Video worker thread state for the active stream.

    struct {
      crypto::cipher::cbc_t cipher;  ///< AES-CBC cipher used for audio-packet encryption.
      std::string ping_payload;  ///< Payload expected from audio-channel ping packets.

      std::uint16_t sequenceNumber;  ///< Next RTP sequence number for an audio packet.
      std::uint32_t avRiKeyId;  ///< Base audio encryption key identifier decoded from the first four IV bytes in big-endian order.
      std::uint32_t timestamp;  ///< RTP timestamp for the next audio packet.
      udp::endpoint peer;  ///< Client UDP endpoint for the audio channel.

      util::buffer_t<char> shards;  ///< Backing storage for audio data and parity shards.
      util::buffer_t<uint8_t *> shards_p;  ///< Pointer table passed to the audio Reed-Solomon encoder.

      audio_fec_packet_t fec_packet;  ///< Reusable packet header for audio forward-error-correction shards.
      std::unique_ptr<platf::deinit_t> qos;  ///< Lifetime guard for audio-socket QoS configuration.
    } audio;  ///< Audio capture configuration for the stream..

    struct {
      crypto::cipher::gcm_t cipher;  ///< AES-GCM cipher for the encrypted control channel.
      crypto::aes_t legacy_input_enc_iv;  ///< Input IV used when full control-stream encryption is unavailable.
      crypto::aes_t incoming_iv;  ///< Initialization vector for incoming control messages.
      crypto::aes_t outgoing_iv;  ///< Initialization vector for outgoing control messages.

      std::uint32_t connect_data;  ///< Session identifier used by clients supporting `ML_FF_SESSION_ID_V1`.
      std::string expected_peer_address;  ///< Expected address for legacy clients without `ML_FF_SESSION_ID_V1`.

      net::peer_t peer;  ///< Connected ENet peer for the control channel.
      std::uint32_t seq;  ///< Sequence number for the next encrypted control message.
      client_fec_feedback_t client_fec_feedback;  ///< Deduplication state for inbound FEC reports.
      enet_uint32 last_rtt_ack = 0;  ///< ENet ACK timestamp of the last control RTT observation.
      bool local_renderer = false;  ///< Log only the first negotiated renderer for this session.
      std::optional<std::uint32_t> renderer_sequence;  ///< Last valid local renderer diagnostics serial.

      platf::feedback_queue_t feedback_queue;  ///< Queue of controller feedback awaiting control-channel delivery.
      safe::mail_raw_t::event_t<video::hdr_info_t> hdr_queue;  ///< Queue of HDR metadata awaiting control-channel delivery.
    } control;  ///< Runtime state for the encrypted GameStream control channel.

    bool super_screen_launch;  ///< The stream bypassed normal display configuration at launch.
    std::uint32_t launch_session_id;  ///< RTSP launch-session ID associated with this stream.
    std::string client_cert;  ///< PEM certificate for the paired client owning the stream.
    std::string input_session_id;  ///< Stable client identity used to retain input devices across resume.

    safe::mail_raw_t::event_t<bool> shutdown_event;  ///< Event raised when the stream should shut down.
    safe::signal_t controlEnd;  ///< Signal raised when the control channel exits.

    std::atomic<session::state_e> state;  ///< Current lifecycle state observed by stream workers.
  };

  /**
   * First part of cipher must be struct of type control_encrypted_t
   *
   * returns empty string_view on failure
   * returns string_view pointing to payload data
   */
  template<std::size_t max_payload_size>
  static inline std::string_view encode_control(session_t *session, const std::string_view &plaintext, std::array<std::uint8_t, max_payload_size> &tagged_cipher) {
    static_assert(
      max_payload_size >= sizeof(control_encrypted_t) + sizeof(crypto::cipher::tag_size),
      "max_payload_size >= sizeof(control_encrypted_t) + sizeof(crypto::cipher::tag_size)"
    );

    if (session->config.controlProtocolType != 13) {
      return plaintext;
    }

    auto seq = session->control.seq++;

    auto &iv = session->control.outgoing_iv;
    if (session->config.encryptionFlagsEnabled & SS_ENC_CONTROL_V2) {
      // We use the deterministic IV construction algorithm specified in NIST SP 800-38D
      // Section 8.2.1. The sequence number is our "invocation" field and the 'CH' in the
      // high bytes is the "fixed" field. Because each client provides their own unique
      // key, our values in the fixed field need only uniquely identify each independent
      // use of the client's key with AES-GCM in our code.
      //
      // The sequence number is 32 bits long which allows for 2^32 control stream messages
      // to be sent to each client before the IV repeats.
      iv.resize(12);
      std::copy_n((uint8_t *) &seq, sizeof(seq), std::begin(iv));
      iv[10] = 'H';  // Host originated
      iv[11] = 'C';  // Control stream
    } else {
      // Nvidia's old style encryption uses a 16-byte IV
      iv.resize(16);

      iv[0] = (std::uint8_t) seq;
    }

    auto packet = (control_encrypted_p) tagged_cipher.data();

    auto bytes = session->control.cipher.encrypt(plaintext, packet->payload(), &iv);
    if (bytes <= 0) {
      BOOST_LOG(error) << "Couldn't encrypt control data"sv;
      return {};
    }

    std::uint16_t packet_length = bytes + crypto::cipher::tag_size + sizeof(control_encrypted_t::seq);

    packet->encryptedHeaderType = util::endian::little(0x0001);
    packet->length = util::endian::little(packet_length);
    packet->seq = util::endian::little(seq);

    return std::string_view {(char *) tagged_cipher.data(), packet_length + sizeof(control_encrypted_t) - sizeof(control_encrypted_t::seq)};
  }

  /**
   * @brief Start periodic mDNS and service-discovery broadcasts.
   *
   * @param ctx Native context object used by the operation or callback.
   * @return 0 on success; nonzero when broadcast setup fails.
   */
  int start_broadcast(broadcast_ctx_t &ctx);
  /**
   * @brief Stop broadcast processing.
   *
   * @param ctx Native context object used by the operation or callback.
   */
  void end_broadcast(broadcast_ctx_t &ctx);

  static auto broadcast = safe::make_shared<broadcast_ctx_t>(start_broadcast, end_broadcast);

  /**
   * @brief Parse a control message from an ENet packet.
   *
   * @param packet ENet packet containing the control message type and payload.
   * @return The message type and payload view, or `std::nullopt` when the packet lacks a complete type.
   */
  std::optional<std::pair<std::uint16_t, std::string_view>> parse_control_packet(const ENetPacket &packet) {
    if (packet.data == nullptr || packet.dataLength < sizeof(std::uint16_t)) {
      return std::nullopt;
    }

    std::uint16_t type;
    std::memcpy(&type, packet.data, sizeof(type));

    return std::pair {
      type,
      std::string_view {
        reinterpret_cast<const char *>(packet.data) + sizeof(type),
        packet.dataLength - sizeof(type),
      },
    };
  }

  std::optional<client_fec_evidence_t> client_fec_feedback_t::accept(std::string_view payload) noexcept {
    static_assert(sizeof(SS_FRAME_FEC_STATUS) == 21);
    if (payload.size() != sizeof(SS_FRAME_FEC_STATUS)) {
      return std::nullopt;
    }

    SS_FRAME_FEC_STATUS status;
    std::memcpy(&status, payload.data(), sizeof(status));
    const auto frame = util::endian::big(status.frameIndex);
    const auto data = util::endian::big(status.totalDataPackets);
    const auto parity = util::endian::big(status.totalParityPackets);
    const auto received_data = util::endian::big(status.receivedDataPackets);
    const auto received_parity = util::endian::big(status.receivedParityPackets);
    if (status.multiFecBlockCount > 4 || status.multiFecBlockIndex >= status.multiFecBlockCount || data == 0 || received_data > data || received_parity > parity) {
      return std::nullopt;
    }

    if (!newest_frame_) {
      newest_frame_ = frame;
    }
    // Moonlight sends these reports unsequenced. Use serial-number arithmetic so reports can arrive
    // out of order, even near frame-number wraparound, without counting a recent block twice.
    const auto ahead = frame - *newest_frame_;
    if (ahead < (std::uint32_t {1} << 31)) {
      if (ahead >= recent_blocks_.size()) {
        recent_blocks_.fill(0);
      } else {
        for (std::uint32_t step = 1; step <= ahead; ++step) {
          recent_blocks_[(*newest_frame_ + step) % recent_blocks_.size()] = 0;
        }
      }
      newest_frame_ = frame;
    } else if (*newest_frame_ - frame >= recent_blocks_.size()) {
      return std::nullopt;
    }

    auto &blocks = recent_blocks_[frame % recent_blocks_.size()];
    const auto mask = static_cast<std::uint8_t>(1u << status.multiFecBlockIndex);
    if (blocks & mask) {
      return std::nullopt;
    }
    blocks |= mask;

    return client_fec_evidence_t {
      static_cast<std::uint16_t>(data - received_data),
      received_data + received_parity < data,
    };
  }

  session_t *control_server_t::get_session(const net::peer_t peer, uint32_t connect_data) {
    {
      // Fast path - look up existing session by peer
      auto lg = _peer_to_session.lock();
      auto it = _peer_to_session->find(peer);
      if (it != _peer_to_session->end()) {
        return it->second;
      }
    }

    // Slow path - process new session
    TUPLE_2D(peer_port, peer_addr, platf::from_sockaddr_ex((sockaddr *) &peer->address.address));
    auto lg = _sessions.lock();
    for (auto pos = std::begin(*_sessions); pos != std::end(*_sessions); ++pos) {
      auto session_p = *pos;

      // Skip sessions that are already established
      if (session_p->control.peer) {
        continue;
      }

      // Identify the connection by the unique connect data if the client supports it.
      // Only fall back to IP address matching for clients without session ID support.
      if (session_p->config.mlFeatureFlags & ML_FF_SESSION_ID_V1) {
        if (session_p->control.connect_data != connect_data) {
          continue;
        } else {
          BOOST_LOG(debug) << "Initialized new control stream session by connect data match [v2]"sv;
        }
      } else {
        if (session_p->control.expected_peer_address != peer_addr) {
          continue;
        } else {
          BOOST_LOG(debug) << "Initialized new control stream session by IP address match [v1]"sv;
        }
      }

      // Once the control stream connection is established, RTSP session state can be torn down
      rtsp_stream::launch_session_clear(session_p->launch_session_id);
      super_screen::sessions().connect(session_p->launch_session_id);

      session_p->control.peer = peer;

      // Use the local address from the control connection as the source address
      // for other communications to the client. This is necessary to ensure
      // proper routing on multi-homed hosts.
      auto local_address = platf::from_sockaddr((sockaddr *) &peer->localAddress.address);
      try {
        session_p->localAddress = boost::asio::ip::make_address(local_address);
      } catch (const boost::system::system_error &e) {
        BOOST_LOG(error) << "boost::system::system_error in address parsing: " << e.what() << " (code: " << e.code() << ")"sv;
        throw;
      }

      BOOST_LOG(debug) << "Control local address ["sv << local_address << ']';
      BOOST_LOG(debug) << "Control peer address ["sv << peer_addr << ':' << peer_port << ']';

      // Insert this into the map for O(1) lookups in the future
      auto ptslg = _peer_to_session.lock();
      _peer_to_session->emplace(peer, session_p);
      return session_p;
    }

    return nullptr;
  }

  /**
   * @brief Call the handler for a given control stream message.
   * @param type The message type.
   * @param session The session the message was received on.
   * @param payload The payload of the message.
   * @param reinjected `true` if this message is being reprocessed after decryption.
   */
  void control_server_t::call(std::uint16_t type, session_t *session, const std::string_view &payload, bool reinjected) {
    // If we are using the encrypted control stream protocol, drop any messages that come off the wire unencrypted
    if (session->config.controlProtocolType == 13 && !reinjected && type != packetTypes[IDX_ENCRYPTED]) {
      BOOST_LOG(error) << "Dropping unencrypted message on encrypted control stream: "sv << util::hex(type).to_string_view();
      return;
    }

    auto cb = _map_type_cb.find(type);
    if (cb == std::end(_map_type_cb)) {
      BOOST_LOG(debug)
        << "type [Unknown] { "sv << util::hex(type).to_string_view() << " }"sv << std::endl
        << "---data---"sv << std::endl
        << util::hex_vec(payload) << std::endl
        << "---end data---"sv;
    } else {
      cb->second(session, payload);
    }
  }

  void control_server_t::iterate(bool interactive, bool awaiting_focus) {
    ENetEvent event;
    enet_uint32 timeout = interactive ? 1 : (awaiting_focus ? 8 : 150);
#ifdef _WIN32
    if (interactive && wake) {
      timeout = 0;
    }
#endif
    auto res = enet_host_service(_host.get(), &event, timeout);
#ifdef _WIN32
    if (res == 0 && !timeout) {
      if (wake.wait(_host->socket)) {
        res = enet_host_service(_host.get(), &event, 0);
      }
    }
#endif

    if (res > 0) {
      auto session = get_session(event.peer, event.data);
      if (!session) {
        BOOST_LOG(warning) << "Rejected connection from ["sv << platf::from_sockaddr((sockaddr *) &event.peer->address.address) << "]: it's not properly set up"sv;
        enet_peer_disconnect_now(event.peer, 0);

        return;
      }

      session->pingTimeout = std::chrono::steady_clock::now() + config::stream.ping_timeout;

      switch (event.type) {
        case ENET_EVENT_TYPE_RECEIVE:
          {
            net::packet_t packet {event.packet};
            auto message = parse_control_packet(*packet);
            if (message) {
              call(message->first, session, message->second, false);
            }
          }
          break;
        case ENET_EVENT_TYPE_CONNECT:
          BOOST_LOG(info) << "CLIENT CONNECTED"sv;
          break;
        case ENET_EVENT_TYPE_DISCONNECT:
          BOOST_LOG(info) << "CLIENT DISCONNECTED"sv;
          // No more clients to send video data to ^_^
          if (session->state == session::state_e::RUNNING) {
            session::stop(*session);
          }
          break;
        case ENET_EVENT_TYPE_NONE:
          break;
      }
    }
  }

  namespace fec {
    /**
     * @brief Limit data shards so data and parity fit in an 8-bit Reed-Solomon block.
     *
     * @param percentage Recovery-shard percentage between 0 and 100.
     * @return Maximum data shards with room for the requested parity shards.
     */
    int max_data_shards(int percentage) {
      // The 8-bit Reed-Solomon encoder allows 255 data and parity shards combined.
      // The max number of data shards per block is found by solving this system of equations for D:
      // D = 255 - P
      // P = D * F
      // which results in the solution:
      // D = 255 / (1 + F)
      // multiplied by 100 since F is the percentage as an integer:
      // D = (255 * 100) / (100 + F)
      return (RS8_DATA_SHARDS_MAX * 100) / (100 + percentage);
    }

    /**
     * @brief Owning pointer for a Reed-Solomon encoder instance.
     */
    using rs_t = util::safe_ptr<reed_solomon, [](reed_solomon *rs) {
      reed_solomon_release(rs);
    }>;

    /**
     * @brief Reed-Solomon FEC encoder state for video packets.
     */
    struct fec_t {
      size_t data_shards;  ///< Number of original packet shards in each FEC block.
      size_t nr_shards;  ///< Total data and recovery shards generated for each FEC block.
      size_t percentage;  ///< Recovery-shard percentage requested for the stream.

      size_t blocksize;  ///< Bytes reserved for the payload portion of each shard.
      size_t prefixsize;  ///< Bytes reserved before each shard payload for protocol headers.
      size_t padding = 0;  ///< Trailing FEC zeros omitted only from the final data shard.
      std::vector<char> shards;  ///< Reusable zero-padded tail and parity storage.
      std::vector<char> headers;  ///< Optional encrypted prefixes.
      std::vector<uint8_t *> shards_p;  ///< Reusable Reed-Solomon pointer table.
      rs_t encoder;  ///< Last matrix, reused while shard counts match.
      std::vector<platf::buffer_descriptor_t> payload_buffers;  ///< Platform send descriptors for FEC payload buffers.

      /**
       * @brief Return the FEC shard data pointer for a packet-group element.
       *
       * @param el Packet-group element index.
       * @return Pointer to the shard bytes for the requested element.
       */
      char *data(size_t el) {
        return (char *) shards_p[el];
      }

      /**
       * @brief Return the FEC prefix bytes for the current packet group.
       *
       * @param el Packet-group element index.
       * @return Pointer to the element's prefix bytes, or nullptr when no prefix is used.
       */
      char *prefix(size_t el) {
        return prefixsize ? &headers[el * prefixsize] : nullptr;
      }

      /**
       * @brief Return the serialized size of the current object.
       *
       * @return Number of elements currently stored.
       */
      size_t size() const {
        return nr_shards;
      }

      /** @brief Authenticated and transmitted payload length, excluding the encryption prefix. */
      size_t wire_size(size_t index) const {
        return index + 1 == data_shards ? blocksize - padding : blocksize;
      }

      /** @brief Split a scheduled send only where an unequal datagram needs its own socket call. */
      size_t run(size_t first, size_t count) const {
        if (!padding || first >= data_shards) {
          return count;
        }
        return first + 1 == data_shards ? 1 : std::min(count, data_shards - 1 - first);
      }
    };

    /** @brief Build a block in sender-owned storage. Views survive until the next synchronous batch completes. */
    static void encode(fec_t &out, std::string_view payload, size_t blocksize, size_t pct, size_t minimum, size_t prefixsize, bool compact = false) {
      const auto full = payload.size() / blocksize;
      const auto tail = payload.size() % blocksize;
      const auto data = full + (tail != 0);
      const auto parity = layout_t::parity(data, pct, minimum);
      if (parity && (!out.encoder || out.data_shards != data || out.nr_shards != data + parity)) {
        out.encoder.reset(reed_solomon_new(static_cast<int>(data), static_cast<int>(parity)));
      } else if (!parity) {
        out.encoder.reset();
      }
      out.data_shards = data;
      out.nr_shards = data + parity;
      out.percentage = pct && parity == minimum && (data * pct + 99) / 100 < minimum ? 100 * parity / data : pct;
      out.blocksize = blocksize;
      out.padding = compact && tail ? blocksize - tail : 0;
      out.prefixsize = prefixsize;
      out.headers.resize(out.nr_shards * prefixsize);
      out.shards.resize((parity + (tail != 0)) * blocksize);
      out.shards_p.resize(out.nr_shards);
      out.payload_buffers.clear();
      out.payload_buffers.emplace_back(payload.data(), full * blocksize);
      out.payload_buffers.emplace_back(out.shards.data(), out.shards.size());
      for (size_t i = 0; i < out.nr_shards; ++i) {
        auto *bytes = i < full ? const_cast<char *>(payload.data()) + i * blocksize : out.shards.data() + (i - full) * blocksize;
        out.shards_p[i] = reinterpret_cast<uint8_t *>(bytes);
      }
      if (tail) {
        std::memcpy(out.shards.data(), payload.data() + full * blocksize, tail);
        std::memset(out.shards.data() + tail, 0, blocksize - tail);
      }
      if (parity && (!out.encoder || reed_solomon_encode(out.encoder.get(), out.shards_p.data(), static_cast<int>(out.nr_shards), static_cast<int>(blocksize)))) {
        throw std::runtime_error("Failed to encode video FEC block");
      }
    }
#ifdef SUNSHINE_TESTS
    /** @brief Collect actual datagram bodies and segmentation runs with or without optional tail trimming. */
    std::vector<std::string> test_video_wire(std::string_view frame, size_t blocksize, unsigned parity, bool compact, size_t batch) {
      fec_t block {};
      encode(block, frame, blocksize, parity, 1, 32, compact);
      std::vector<std::string> wire;
      for (size_t first = 0; first < block.size();) {
        const auto end = std::min(block.size(), first + batch);
        while (first < end) {
          const auto count = block.run(first, end - first);
          if (count == 0 || first + count > end) {
            return {};
          }
          const auto size = block.wire_size(first);
          for (size_t i = 0; i < count; ++i) {
            wire.emplace_back(block.data(first++), size);
          }
        }
      }
      return wire;
    }

    /** @brief Return the data and parity bytes after reusing a sender buffer across several frames. */
    std::vector<std::string> test_encode_blocks(const std::vector<std::string> &frames, size_t blocksize, size_t percentage, size_t minimum) {
      fec_t block {};
      std::vector<std::string> wire;
      for (const auto &frame : frames) {
        encode(block, frame, blocksize, percentage, minimum, wire.size() % 2 ? 32 : 0);
        std::string bytes;
        for (size_t i = 0; i < block.size(); ++i) {
          bytes.append(block.data(i), blocksize);
        }
        wire.emplace_back(std::move(bytes));
      }
      return wire;
    }
#endif
  }  // namespace fec

  /**
   * @brief Combines two buffers and inserts new buffers at each slice boundary of the result.
   * @param insert_size The number of bytes to insert.
   * @param slice_size The number of bytes between insertions.
   * @param data1 The first data buffer.
   * @param data2 The second data buffer.
   *
   * @param result Reusable storage, with every inserted header cleared on reuse.
   */
  void concat_and_insert(uint64_t insert_size, uint64_t slice_size, std::string_view data1, std::string_view data2, std::vector<uint8_t> &result) {
    const auto bytes = data1.size() + data2.size();
    result.resize(bytes + ((bytes + slice_size - 1) / slice_size) * insert_size);
    size_t offset = 0;
    while (!data1.empty() || !data2.empty()) {
      std::memset(result.data() + offset, 0, insert_size);
      offset += insert_size;
      const auto first = std::min<size_t>(slice_size, data1.size());
      const auto second = std::min<size_t>(slice_size - first, data2.size());
      if (first) {
        std::memcpy(result.data() + offset, data1.data(), first);
        data1.remove_prefix(first);
      }
      if (second) {
        std::memcpy(result.data() + offset + first, data2.data(), second);
        data2.remove_prefix(second);
      }
      offset += first + second;
    }
  }

  /**
   * @brief Replace a byte sequence in an encoded packet.
   *
   * @param original Original text value used when reporting a parsing failure.
   * @param old Byte sequence to replace in encoded packets.
   * @param _new Replacement byte sequence inserted into encoded packets.
   * @return Copy of the original buffer with each matching byte sequence replaced.
   */
  std::vector<uint8_t> replace(const std::string_view &original, const std::string_view &old, const std::string_view &_new) {
    std::vector<uint8_t> replaced;
    replaced.reserve(original.size() + _new.size() - old.size());

    auto begin = std::begin(original);
    auto end = std::end(original);
    auto next = std::search(begin, end, std::begin(old), std::end(old));

    std::copy(begin, next, std::back_inserter(replaced));
    if (next != end) {
      std::ranges::copy(_new, std::back_inserter(replaced));
      std::copy(next + old.size(), end, std::back_inserter(replaced));
    }

    return replaced;
  }

  /**
   * @brief Pass gamepad feedback data back to the client.
   * @param session The session object.
   * @param msg The message to pass.
   * @return 0 on success.
   */
  int send_feedback_msg(session_t *session, platf::gamepad_feedback_msg_t &msg) {
    if (!session->control.peer) {
      BOOST_LOG(warning) << "Couldn't send gamepad feedback data, still waiting for PING from Moonbeam"sv;
      // Still waiting for PING from Moonlight
      return -1;
    }

    std::string payload;
    if (msg.type == platf::gamepad_feedback_e::rumble) {
      control_rumble_t plaintext;
      plaintext.header.type = packetTypes[IDX_RUMBLE_DATA];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      auto &data = msg.data.rumble;

      plaintext.useless = 0xC0FFEE;
      plaintext.id = util::endian::little(msg.id);
      plaintext.lowfreq = util::endian::little(data.lowfreq);
      plaintext.highfreq = util::endian::little(data.highfreq);

      BOOST_LOG(verbose) << "Rumble: "sv << msg.id << " :: "sv << util::hex(data.lowfreq).to_string_view() << " :: "sv << util::hex(data.highfreq).to_string_view();
      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else if (msg.type == platf::gamepad_feedback_e::rumble_triggers) {
      control_rumble_triggers_t plaintext;
      plaintext.header.type = packetTypes[IDX_RUMBLE_TRIGGER_DATA];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      auto &data = msg.data.rumble_triggers;

      plaintext.id = util::endian::little(msg.id);
      plaintext.left = util::endian::little(data.left_trigger);
      plaintext.right = util::endian::little(data.right_trigger);

      BOOST_LOG(verbose) << "Rumble triggers: "sv << msg.id << " :: "sv << util::hex(data.left_trigger).to_string_view() << " :: "sv << util::hex(data.right_trigger).to_string_view();
      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else if (msg.type == platf::gamepad_feedback_e::set_motion_event_state) {
      control_set_motion_event_t plaintext;
      plaintext.header.type = packetTypes[IDX_SET_MOTION_EVENT];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      auto &data = msg.data.motion_event_state;

      plaintext.id = util::endian::little(msg.id);
      plaintext.reportrate = util::endian::little(data.report_rate);
      plaintext.type = data.motion_type;

      BOOST_LOG(verbose) << "Motion event state: "sv << msg.id << " :: "sv << util::hex(data.report_rate).to_string_view() << " :: "sv << util::hex(data.motion_type).to_string_view();
      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else if (msg.type == platf::gamepad_feedback_e::set_rgb_led) {
      control_set_rgb_led_t plaintext;
      plaintext.header.type = packetTypes[IDX_SET_RGB_LED];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      auto &data = msg.data.rgb_led;

      plaintext.id = util::endian::little(msg.id);
      plaintext.r = data.r;
      plaintext.g = data.g;
      plaintext.b = data.b;

      BOOST_LOG(verbose) << "RGB: "sv << msg.id << " :: "sv << util::hex(data.r).to_string_view() << util::hex(data.g).to_string_view() << util::hex(data.b).to_string_view();
      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else if (msg.type == platf::gamepad_feedback_e::set_player_leds) {
      control_set_player_leds_t plaintext;
      plaintext.header.type = packetTypes[IDX_SET_PLAYER_LEDS];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      auto &data = msg.data.player_leds;

      plaintext.id = util::endian::little(msg.id);
      plaintext.solid = data.solid;
      plaintext.flashing = data.flashing;

      BOOST_LOG(verbose) << "Player LEDs: "sv << msg.id << " :: solid "sv << util::hex(data.solid).to_string_view() << " :: flashing "sv << util::hex(data.flashing).to_string_view();
      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else if (msg.type == platf::gamepad_feedback_e::set_adaptive_triggers) {
      control_adaptive_triggers_t plaintext;
      plaintext.header.type = packetTypes[IDX_SET_ADAPTIVE_TRIGGERS];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      plaintext.id = util::endian::little(msg.id);
      plaintext.event_flags = msg.data.adaptive_triggers.event_flags;
      plaintext.type_left = msg.data.adaptive_triggers.type_left;
      std::ranges::copy(msg.data.adaptive_triggers.left, plaintext.left.begin());
      plaintext.type_right = msg.data.adaptive_triggers.type_right;
      std::ranges::copy(msg.data.adaptive_triggers.right, plaintext.right.begin());

      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else {
      BOOST_LOG(error) << "Unknown gamepad feedback message type"sv;
      return -1;
    }

    if (session->broadcast_ref->control_server.send(payload, session->control.peer)) {
      TUPLE_2D(port, addr, platf::from_sockaddr_ex((sockaddr *) &session->control.peer->address.address));
      BOOST_LOG(warning) << "Couldn't send gamepad feedback to ["sv << addr << ':' << port << ']';

      return -1;
    }

    return 0;
  }

  /**
   * @brief Send the selected HDR mode to the connected client over the control channel.
   *
   * @param session Active streaming or pairing session for the request.
   * @param hdr_info HDR info.
   * @return 0 when the control message is queued; nonzero when no control peer is ready.
   */
  int send_hdr_mode(session_t *session, video::hdr_info_t hdr_info) {
    if (!session->control.peer) {
      BOOST_LOG(warning) << "Couldn't send HDR mode, still waiting for PING from Moonbeam"sv;
      // Still waiting for PING from Moonlight
      return -1;
    }

    control_hdr_mode_t plaintext {};
    plaintext.header.type = packetTypes[IDX_HDR_MODE];
    plaintext.header.payloadLength = sizeof(control_hdr_mode_t) - sizeof(control_header_v2);

    plaintext.enabled = hdr_info->enabled;
    plaintext.metadata = hdr_info->metadata;

    std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
      encrypted_payload;

    auto payload = encode_control(session, util::view(plaintext), encrypted_payload);
    if (session->broadcast_ref->control_server.send(payload, session->control.peer)) {
      TUPLE_2D(port, addr, platf::from_sockaddr_ex((sockaddr *) &session->control.peer->address.address));
      BOOST_LOG(warning) << "Couldn't send HDR mode to ["sv << addr << ':' << port << ']';

      return -1;
    }

    BOOST_LOG(debug) << "Sent HDR mode: " << hdr_info->enabled;
    return 0;
  }

  /** @brief Mirror enet_peer_send's single-packet limit before accepting an overlay on the encoder thread. */
  static unsigned local_payload_limit(net::peer_t peer) {
    const auto reserved = sizeof(ENetProtocolHeader) + sizeof(ENetProtocolSendFragment) +
                          (peer->host->checksum ? sizeof(enet_uint32) : 0) + local_update_channel_t::envelope;
    return peer->mtu > reserved ? static_cast<unsigned>(peer->mtu - reserved) : 0;
  }

  /**
   * @brief Send one previously budgeted desktop datagram on the control thread using the existing V2 cipher.
   * @param session Negotiated Moonbeam session.
   * @param body Network-order 0x5514 body, never split across datagrams.
   * @return True if the encrypted packet was admitted to the peer's independent ENet channel.
   */
  static bool send_local_update(session_t *session, std::string_view body) {
    const auto peer = session->control.peer;
    if (!peer || peer->channelCount <= local_update_channel_t::channel || body.size() > video::local_update_t::capacity || body.size() > local_payload_limit(peer)) {
      return false;
    }
    std::array<unsigned char, sizeof(control_header_v2) + video::local_update_t::capacity> message;
    boost::endian::store_little_u16(message.data(), local_update_channel_t::type);
    boost::endian::store_little_u16(message.data() + 2, static_cast<std::uint16_t>(body.size()));
    std::memcpy(message.data() + sizeof(control_header_v2), body.data(), body.size());
    const auto wire = body.size() + local_update_channel_t::overhead;
    std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(message.size()) + crypto::cipher::tag_size> encrypted;
    const auto payload = encode_control(session, {reinterpret_cast<const char *>(message.data()), sizeof(control_header_v2) + body.size()}, encrypted);
    if (payload.empty()) {
      return false;
    }
    // The newest complete snapshot wins. Never queue stale pixels behind a reliable resend.
    net::packet_t packet {enet_packet_create(payload.data(), payload.size(), ENET_PACKET_FLAG_UNSEQUENCED)};
    if (!packet || enet_peer_send(peer, local_update_channel_t::channel, packet.get())) {
      return false;
    }
    packet.release();
    session->broadcast_ref->control_server.flush();
    session->adaptation.resent(wire);
    return true;
  }

#ifdef _WIN32
  /** @brief Return the latest asynchronous focus or microphone status on reliable channel zero. */
  static void send_assist_status(session_t *session) {
    if (session->assistant) {
      if (auto reply = session->assistant->poll()) {
        std::array<std::uint8_t, sizeof(control_header_v2) + 16> message {};
        boost::endian::store_little_u16(message.data(), assist::status);
        boost::endian::store_little_u16(message.data() + 2, reply->size());
        std::copy(reply->begin(), reply->end(), message.begin() + sizeof(control_header_v2));
        std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(message)) + crypto::cipher::tag_size> encrypted;
        session->broadcast_ref->control_server.send(encode_control(session, util::view(message), encrypted), session->control.peer);
      }
    }
  }
#endif
  /**
   * @brief Run the broadcast control-channel worker thread.
   *
   * @param server RTSP server instance handling the request.
   */
  void controlBroadcastThread(control_server_t *server) {
    server->map(packetTypes[IDX_PERIODIC_PING], [](session_t *session, const std::string_view &payload) {
      BOOST_LOG(verbose) << "type [IDX_PERIODIC_PING]"sv;
    });

#ifdef _WIN32
    server->map(assist::settings, [](session_t *session, const std::string_view &payload) {
      if (session->assistant) {
        session->assistant->configure(payload, config::input.keyboard);
      }
    });
    server->map(assist::audio, [](session_t *session, const std::string_view &payload) {
      if (session->assistant) {
        session->assistant->receive(payload);
      }
    });
#endif

    // Protocol 13 is dispatched only after control channel authentication.
    server->map(video_repair_t::type, [](session_t *session, const std::string_view &payload) {
      if (session->config.controlProtocolType == 13) {
        const bool started = session->repair.enabled();
        unsigned first = 0;
        if (session->repair.request(payload, video_repair_t::clock::now(), &first, config::stream.auto_fec ? &session->adaptation.budget : nullptr)) {
          if (first) {
            session->adaptation.automatic.request(first);
          }
          if (!started) {
            BOOST_LOG(info) << "Moonbeam video repair enabled";
          }
        }
      }
    });

    server->map(diagnostics::repair_status_type, [](session_t *session, const std::string_view &payload) {
      if (session->config.controlProtocolType == 13 && session->diagnostics) {
        session->diagnostics->record_repair_status(payload);
      }
    });

    server->map(network_feedback_t::type, [](session_t *session, const std::string_view &payload) {
      if (session->config.controlProtocolType == 13 && (config::stream.auto_fec || config::video.nv.static_saver)) {
        session->adaptation.receiver.accept(payload, network_feedback_t::clock::now());
      }
    });

    server->map(local_update_channel_t::feedback, [](session_t *session, const std::string_view &payload) {
      if (session->overlays && session->control.peer && session->control.peer->channelCount > local_update_channel_t::channel) {
        const auto limit = local_payload_limit(session->control.peer);
        const auto now = local_update_channel_t::clock::now();
        if (session->overlays->accept(payload, now, limit) && !session->control.local_renderer && session->overlays->prepare(now) != video::local_update_t::mode_e::off) {
          session->control.local_renderer = true;
          const auto version = boost::endian::load_big_u32(reinterpret_cast<const unsigned char *>(payload.data()));
          session->compact_av1.store(version >= 2 && session->config.monitor.videoFormat == 2, std::memory_order_relaxed);
          BOOST_LOG(info) << "Moonbeam local renderer ready: control_payload_limit=" << limit
                          << " version=" << version;
        }
      }
    });

    server->map(renderer_sample_t::type, [](session_t *session, const std::string_view &payload) {
      if (!session->overlays) {
        return;
      }
      if (const auto sample = renderer_sample_t::decode(payload, session->control.renderer_sequence)) {
        session->control.renderer_sequence = sample->sequence;
        session->overlays->observe_renderer(*sample, local_update_channel_t::clock::now());
        if (sample->received || sample->committed || sample->resets || sample->superseded || sample->sequence % 5 == 0) {
          BOOST_LOG(info) << "Moonbeam renderer: seq=" << sample->sequence << " window_ms=" << sample->window_ms
                          << " rx=" << sample->received << " drawn=" << sample->drawn << " committed=" << sample->committed
                          << " superseded=" << sample->superseded
                          << (sample->timed ? " work_ms=" : " ack=") << (sample->timed ? sample->work_mean_us * 0.001 : sample->applied_sent)
                          << (sample->timed ? " work_p95_ms=" : " ready=") << (sample->timed ? sample->work_p95_us * 0.001 : sample->ready_sent)
                          << " resets=" << sample->resets
                          << " throttle=" << sample->throttle << " patch_ms=" << sample->patch_mean_us * 0.001 << " patch_p95_ms=" << sample->patch_p95_us * 0.001
                          << " video=" << sample->video_count << " video_ms=" << sample->video_mean_us * 0.001 << " video_p95_ms=" << sample->video_p95_us * 0.001;
        }
      }
    });

    // Moonlight sends v1 measurements only after discovering the serverinfo capability.
    server->map(diagnostics::telemetry_type, [](session_t *session, const std::string_view &payload) {
      if (!session->diagnostics || !session->diagnostics->record_telemetry(payload)) {
        return;
      }
      const auto *words = reinterpret_cast<const unsigned char *>(payload.data());
      const auto loss = boost::endian::load_big_u32(words + 48);
      if (session->overlays) {
        session->overlays->observe_rtt(boost::endian::load_big_u32(words + 32), local_update_channel_t::clock::now());
      }
      session->adaptation.phone(loss);
      session->adaptation.automatic.phone(loss, boost::endian::load_big_u32(words + 16), boost::endian::load_big_u32(words + 52));
      if (config::stream.auto_fec) {
        const auto report = session->adaptation.receiver.snapshot(network_feedback_t::clock::now());
        if (report.received_kbps || report.failed) {
          BOOST_LOG(info) << "Moonbeam latest window received_kbps=" << report.received_kbps << " recovered=" << report.fixed
                          << " failed=" << report.failed << " used=" << report.used << " overdue=" << report.overdue
                          << " reordered=" << report.reordered << " recovery=" << report.recovery << " rate_pct=" << report.rate;
        }
      }
      if (session->repair.enabled()) {
        const auto stats = session->repair.stats();
        BOOST_LOG(info) << "Video repair totals requested=" << stats.requested << " queued=" << stats.queued << " sent=" << stats.sent << " failed=" << stats.failed << " expired=" << stats.expired
                        << " missing=" << stats.missing << " redundant=" << stats.redundant << " late=" << stats.late
                        << " limited=" << stats.limited << " full=" << stats.full << " escalated=" << stats.escalated
                        << " share=" << stats.share << " burst=" << stats.burst;
      }
    });

    // The same type is used in the opposite direction for RGB LED feedback.
    server->map(SS_FRAME_FEC_PTYPE, [](session_t *session, const std::string_view &payload) {
      if (const auto evidence = session->control.client_fec_feedback.accept(payload)) {
        if (evidence->missing_data_packets) {
          session->pacing.report(evidence->insufficient_shards);
          session->adaptation.report(evidence->insufficient_shards);
          session->adaptation.automatic.block(evidence->missing_data_packets, evidence->insufficient_shards);
        }
        if (session->diagnostics) {
          session->diagnostics->record_client_fec_block(evidence->missing_data_packets, evidence->insufficient_shards);
        }
      }
    });

    server->map(packetTypes[IDX_START_A], [&](session_t *session, const std::string_view &payload) {
      BOOST_LOG(debug) << "type [IDX_START_A]"sv;
    });

    server->map(packetTypes[IDX_START_B], [&](session_t *session, const std::string_view &payload) {
      BOOST_LOG(debug) << "type [IDX_START_B]"sv;
    });

    server->map(packetTypes[IDX_LOSS_STATS], [&](session_t *session, const std::string_view &payload) {
      auto stats = (int32_t *) payload.data();
      auto count = stats[0];
      std::chrono::milliseconds t {stats[1]};

      auto lastGoodFrame = stats[3];

      BOOST_LOG(verbose)
        << "type [IDX_LOSS_STATS]"sv << std::endl
        << "---begin stats---" << std::endl
        << "loss count since last report [" << count << ']' << std::endl
        << "time in milli since last report [" << t.count() << ']' << std::endl
        << "last good frame [" << lastGoodFrame << ']' << std::endl
        << "---end stats---";
    });

    server->map(packetTypes[IDX_REQUEST_IDR_FRAME], [&](session_t *session, const std::string_view &payload) {
      BOOST_LOG(debug) << "type [IDX_REQUEST_IDR_FRAME]"sv;

      if (session->diagnostics) {
        session->diagnostics->record_idr_request();
      }
      session->video.idr_events->raise(true);
    });

    server->map(packetTypes[IDX_INVALIDATE_REF_FRAMES], [&](session_t *session, const std::string_view &payload) {
      if (payload.size() < 2 * sizeof(std::int64_t)) {
        return;
      }
      std::int64_t firstFrame, lastFrame;
      std::memcpy(&firstFrame, payload.data(), sizeof(firstFrame));
      std::memcpy(&lastFrame, payload.data() + sizeof(firstFrame), sizeof(lastFrame));

      BOOST_LOG(debug)
        << "type [IDX_INVALIDATE_REF_FRAMES]"sv << std::endl
        << "firstFrame [" << firstFrame << ']' << std::endl
        << "lastFrame [" << lastFrame << ']';

      if (session->diagnostics) {
        session->diagnostics->record_ref_invalidation();
      }
      // Always allow loss of the refresh frame itself.
      if (config::stream.auto_fec && lastFrame >= 0 && session->adaptation.receiver.superseded(static_cast<std::uint32_t>(lastFrame), network_feedback_t::clock::now())) {
        return;
      }
      if (session->repair.enabled() && firstFrame >= 0 && lastFrame >= firstFrame && session->repair.invalidate(static_cast<std::uint32_t>(lastFrame), video_repair_t::clock::now())) {
        session->video.idr_events->raise(true);
      }
      session->video.invalidate_ref_frames_events->raise(std::make_pair(firstFrame, lastFrame));
    });

    server->map(packetTypes[IDX_INPUT_DATA], [&](session_t *session, const std::string_view &payload) {
      BOOST_LOG(debug) << "type [IDX_INPUT_DATA]"sv;

      auto tagged_cipher_length = util::endian::big(*(int32_t *) payload.data());
      std::string_view tagged_cipher {payload.data() + sizeof(tagged_cipher_length), (size_t) tagged_cipher_length};

      std::vector<uint8_t> plaintext;

      auto &cipher = session->control.cipher;
      auto &iv = session->control.legacy_input_enc_iv;
      if (cipher.decrypt(tagged_cipher, plaintext, &iv)) {
        // something went wrong :(

        BOOST_LOG(error) << "Failed to verify tag"sv;

        session::stop(*session);
        return;
      }

      if (tagged_cipher_length >= 16 + iv.size()) {
        std::copy(payload.end() - 16, payload.end(), std::begin(iv));
      }

      input::passthrough(session->input, std::move(plaintext));
    });

    server->map(packetTypes[IDX_ENCRYPTED], [server](session_t *session, const std::string_view &payload) {
      BOOST_LOG(verbose) << "type [IDX_ENCRYPTED]"sv;

      auto header = (control_encrypted_p) (payload.data() - 2);

      auto length = util::endian::little(header->length);
      auto seq = util::endian::little(header->seq);

      if (length < (16 + 4 + 4)) {
        BOOST_LOG(warning) << "Control: Runt packet"sv;
        return;
      }

      auto tagged_cipher_length = length - 4;
      std::string_view tagged_cipher {(char *) header->payload(), (size_t) tagged_cipher_length};

      auto &cipher = session->control.cipher;
      auto &iv = session->control.incoming_iv;
      if (session->config.encryptionFlagsEnabled & SS_ENC_CONTROL_V2) {
        // We use the deterministic IV construction algorithm specified in NIST SP 800-38D
        // Section 8.2.1. The sequence number is our "invocation" field and the 'CC' in the
        // high bytes is the "fixed" field. Because each client provides their own unique
        // key, our values in the fixed field need only uniquely identify each independent
        // use of the client's key with AES-GCM in our code.
        //
        // The sequence number is 32 bits long which allows for 2^32 control stream messages
        // to be received from each client before the IV repeats.
        iv.resize(12);
        std::copy_n((uint8_t *) &seq, sizeof(seq), std::begin(iv));
        iv[10] = 'C';  // Client originated
        iv[11] = 'C';  // Control stream
      } else {
        // Nvidia's old style encryption uses a 16-byte IV
        iv.resize(16);

        iv[0] = (std::uint8_t) seq;
      }

      std::vector<uint8_t> plaintext;
      if (cipher.decrypt(tagged_cipher, plaintext, &iv)) {
        // something went wrong :(

        BOOST_LOG(error) << "Failed to verify tag"sv;

        session::stop(*session);
        return;
      }

      auto type = *(std::uint16_t *) plaintext.data();
      std::string_view next_payload {(char *) plaintext.data() + 4, plaintext.size() - 4};

      if (type == packetTypes[IDX_ENCRYPTED]) {
        BOOST_LOG(error) << "Bad packet type [IDX_ENCRYPTED] found"sv;
        session::stop(*session);
        return;
      }

      // IDX_INPUT_DATA callback will attempt to decrypt unencrypted data, therefore we need pass it directly
      if (type == packetTypes[IDX_INPUT_DATA]) {
        plaintext.erase(std::begin(plaintext), std::begin(plaintext) + 4);
        input::passthrough(session->input, std::move(plaintext));
      } else {
        server->call(type, session, next_payload, true);
      }
    });

    // This thread handles latency-sensitive control messages
    platf::set_thread_name("stream::controlBroadcast");
    platf::adjust_thread_priority(platf::thread_priority_e::critical);

    // Check for both the full shutdown event and the shutdown event for this
    // broadcast to ensure we can inform connected clients of our graceful
    // termination when we shut down.
    auto shutdown_event = mail::man->event<bool>(mail::shutdown);
    auto broadcast_shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);
    while (!shutdown_event->peek() && !broadcast_shutdown_event->peek()) {
      bool has_session_awaiting_peer = false;
      bool servicing_overlays = false;
      bool awaiting_focus = false;

      {
        auto lg = server->_sessions.lock();

        auto now = std::chrono::steady_clock::now();

        KITTY_WHILE_LOOP(auto pos = std::begin(*server->_sessions), pos != std::end(*server->_sessions), {
          // Don't perform additional session processing if we're shutting down
          if (shutdown_event->peek() || broadcast_shutdown_event->peek()) {
            break;
          }

          auto session = *pos;

          if (now > session->pingTimeout) {
            auto address = session->control.peer ? platf::from_sockaddr((sockaddr *) &session->control.peer->address.address) : session->control.expected_peer_address;
            BOOST_LOG(info) << address << ": Ping Timeout"sv;
            session::stop(*session);
          }

          if (session->state.load(std::memory_order_acquire) == session::state_e::STOPPING) {
            pos = server->_sessions->erase(pos);

            if (session->control.peer) {
              {
                auto ptslg = server->_peer_to_session.lock();
                server->_peer_to_session->erase(session->control.peer);
              }

              enet_peer_disconnect_now(session->control.peer, 0);
            }

            session->controlEnd.raise(true);
            continue;
          }

          // Remember if we have a session that's waiting for a peer to connect to the
          // control stream. This ensures the clients are properly notified even when
          // the app terminates before they finish connecting.
          if (!session->control.peer) {
            has_session_awaiting_peer = true;
          } else {
            // ENet updates lastReceiveTime when it measures a reliable control packet's ACK.
            // Sample on a new ACK so idle windows do not inherit the last observation.
            const auto ack_time = session->control.peer->lastReceiveTime;
            if (ack_time != 0 && ack_time != session->control.last_rtt_ack) {
              session->control.last_rtt_ack = ack_time;
              session->adaptation.rtt(session->control.peer->roundTripTime);
              session->repair.rtt(session->control.peer->roundTripTime);
              if (session->diagnostics) {
                session->diagnostics->record_control_rtt(session->control.peer->roundTripTime);
              }
            }

            auto &feedback_queue = session->control.feedback_queue;
            while (feedback_queue->peek()) {
              auto feedback_msg = feedback_queue->pop();

              send_feedback_msg(session, *feedback_msg);
            }

            auto &hdr_queue = session->control.hdr_queue;
            while (session->control.peer && hdr_queue->peek()) {
              auto hdr_info = hdr_queue->pop();

              send_hdr_mode(session, std::move(hdr_info));
            }
#ifdef _WIN32
            send_assist_status(session);
            awaiting_focus |= session->assistant && session->assistant->pending();
#endif
            if (session->overlays) {
              servicing_overlays |= session->overlays->service(local_update_channel_t::clock::now(), session->control.peer->roundTripTime, [session](std::string_view body) {
                return send_local_update(session, body);
              });
            }
          }

          ++pos;
        })
      }

      // Don't break until any pending sessions either expire or connect
      if (proc::proc.running() == 0 && !has_session_awaiting_peer) {
        BOOST_LOG(info) << "Process terminated"sv;
        break;
      }

      // The encoder produces overlays independently of incoming input. Keep the original
      // wait for clients without a live renderer, including all legacy Moonlight clients.
      server->iterate(servicing_overlays, awaiting_focus);
    }

    // Let all remaining connections know the server is shutting down
    // reason: graceful termination
    std::uint32_t reason = 0x80030023;

    control_terminate_t plaintext;
    plaintext.header.type = packetTypes[IDX_TERMINATION];
    plaintext.header.payloadLength = sizeof(plaintext.ec);
    plaintext.ec = util::endian::big<uint32_t>(reason);

    std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
      encrypted_payload;

    auto lg = server->_sessions.lock();
    for (auto pos = std::begin(*server->_sessions); pos != std::end(*server->_sessions); ++pos) {
      auto session = *pos;

      // We may not have gotten far enough to have an ENet connection yet
      if (session->control.peer) {
        auto payload = encode_control(session, util::view(plaintext), encrypted_payload);

        if (server->send(payload, session->control.peer)) {
          TUPLE_2D(port, addr, platf::from_sockaddr_ex((sockaddr *) &session->control.peer->address.address));
          BOOST_LOG(warning) << "Couldn't send termination code to ["sv << addr << ':' << port << ']';
        }
      }

      session->shutdown_event->raise(true);
      session->controlEnd.raise(true);
    }

    server->flush();
  }

  /**
   * @brief Receive thread data.
   *
   * @param ctx Native context object used by the operation or callback.
   */
  void recvThread(broadcast_ctx_t &ctx) {
    std::map<av_session_id_t, message_queue_t> peer_to_video_session;
    std::map<av_session_id_t, message_queue_t> peer_to_audio_session;

    auto &video_sock = ctx.video_sock;
    auto &audio_sock = ctx.audio_sock;

    auto &message_queue_queue = ctx.message_queue_queue;
    auto broadcast_shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);

    auto &io = ctx.io_context;

    // Pending audio and video receives must not write into the same endpoint.
    std::array<udp::endpoint, 2> peers;

    std::array<std::array<char, 2048>, 2> buf;
    std::array<std::function<void(const boost::system::error_code, size_t)>, 2> recv_func;

    platf::set_thread_name("stream::recv");

    auto populate_peer_to_session = [&]() {
      while (message_queue_queue->peek()) {
        auto message_queue_opt = message_queue_queue->pop();
        TUPLE_3D_REF(socket_type, session_id, message_queue, *message_queue_opt);

        switch (socket_type) {
          case socket_e::video:
            if (message_queue) {
              peer_to_video_session.try_emplace(session_id, message_queue);
            } else {
              peer_to_video_session.erase(session_id);
            }
            break;
          case socket_e::audio:
            if (message_queue) {
              peer_to_audio_session.try_emplace(session_id, message_queue);
            } else {
              peer_to_audio_session.erase(session_id);
            }
            break;
        }
      }
    };

    auto recv_func_init = [&](udp::socket &sock, int buf_elem, std::map<av_session_id_t, message_queue_t> &peer_to_session) {
      recv_func[buf_elem] = [&, buf_elem](const boost::system::error_code &ec, size_t bytes) {
        auto &peer = peers[buf_elem];
        auto fg = util::fail_guard([&sock, &buf, &peer, &recv_func, &buf_elem]() {
          sock.async_receive_from(asio::buffer(buf[buf_elem]), peer, 0, recv_func[buf_elem]);
        });

        auto type_str = buf_elem ? "AUDIO"sv : "VIDEO"sv;
        BOOST_LOG(verbose) << "Recv: "sv << peer.address().to_string() << ':' << peer.port() << " :: " << type_str;

        populate_peer_to_session();

        // No data, yet no error
        if (ec == boost::system::errc::connection_refused || ec == boost::system::errc::connection_reset) {
          return;
        }

        if (ec || !bytes) {
          BOOST_LOG(error) << "Couldn't receive data from udp socket: "sv << ec.message();
          return;
        }

        if (bytes == 4) {
          // For legacy PING packets, find the matching session by address.
          auto it = peer_to_session.find(peer.address());
          if (it != std::end(peer_to_session)) {
            BOOST_LOG(debug) << "RAISE: "sv << peer.address().to_string() << ':' << peer.port() << " :: " << type_str;
            it->second->raise(peer, std::string {buf[buf_elem].data(), bytes});
          }
        } else if (bytes >= sizeof(SS_PING)) {
          auto ping = (PSS_PING) buf[buf_elem].data();

          // For new PING packets that include a client identifier, search by payload.
          auto it = peer_to_session.find(std::string {ping->payload, sizeof(ping->payload)});
          if (it != std::end(peer_to_session)) {
            BOOST_LOG(debug) << "RAISE: "sv << peer.address().to_string() << ':' << peer.port() << " :: " << type_str;
            it->second->raise(peer, std::string {buf[buf_elem].data(), bytes});
          }
        }
      };
    };

    recv_func_init(video_sock, 0, peer_to_video_session);
    recv_func_init(audio_sock, 1, peer_to_audio_session);

    video_sock.async_receive_from(asio::buffer(buf[0]), peers[0], 0, recv_func[0]);
    audio_sock.async_receive_from(asio::buffer(buf[1]), peers[1], 0, recv_func[1]);

    while (!broadcast_shutdown_event->peek()) {
      io.run();
    }
  }

#ifdef SUNSHINE_TESTS
  /**
   * @brief Exercise production ping routing with concurrent loopback audio and video receives.
   * @param session_id_pings Use session-ID pings instead of legacy address-based pings.
   * @return True when every ping retains its sending channel's endpoint and payload.
   */
  bool test_receive_ping_endpoints(bool session_id_pings) {
    broadcast_ctx_t ctx;
    const auto loopback = asio::ip::address_v4::loopback();
    ctx.video_sock.open(udp::v4());
    ctx.audio_sock.open(udp::v4());
    ctx.video_sock.bind(udp::endpoint {loopback, 0});
    ctx.audio_sock.bind(udp::endpoint {loopback, 0});
    ctx.message_queue_queue = std::make_shared<message_queue_queue_t::element_type>(4);

    udp::socket video_sender {ctx.io_context, udp::endpoint {loopback, 0}};
    udp::socket audio_sender {ctx.io_context, udp::endpoint {loopback, 0}};
    const std::array expected {video_sender.local_endpoint(), audio_sender.local_endpoint()};
    const std::string token {"abcdefghijklmnop"};
    const auto packet = session_id_pings ? token + std::string(4, '\0') : "PING"s;
    std::array<message_queue_t, 2> queues;
    for (std::size_t channel = 0; channel < queues.size(); ++channel) {
      queues[channel] = std::make_shared<message_queue_t::element_type>(4);
      const auto id = session_id_pings ? av_session_id_t {token} : av_session_id_t {asio::ip::address {loopback}};
      ctx.message_queue_queue->raise(static_cast<socket_e>(channel), id, queues[channel]);
    }

    // Queued packets exercise both initial receives and callback rearming before the next handler runs.
    for (int packet_index = 0; packet_index < 2; ++packet_index) {
      video_sender.send_to(asio::buffer(packet), ctx.video_sock.local_endpoint());
      audio_sender.send_to(asio::buffer(packet), ctx.audio_sock.local_endpoint());
    }

    auto shutdown = mail::man->event<bool>(mail::broadcast_shutdown);
    shutdown->reset();
    auto reset_shutdown = util::fail_guard([&shutdown]() {
      shutdown->reset();
    });
    bool matched = true;
    std::jthread observer {[&]() {
      for (std::size_t channel = 0; channel < queues.size(); ++channel) {
        for (int packet_index = 0; packet_index < 2; ++packet_index) {
          auto received = queues[channel]->pop(1s);
          if (!received || received->first != expected[channel] || received->second != packet) {
            matched = false;
          }
        }
      }
      shutdown->raise(true);
      ctx.io_context.stop();
    }};
    recvThread(ctx);
    observer.join();
    return matched;
  }
#endif

  /**
   * @brief Run the broadcast video sender thread.
   *
   * @param sock Socket used to read or write the protocol message.
   */
  void videoBroadcastThread(udp::socket &sock) {
    auto shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);
    auto packets = mail::man->queue<video::packet_t>(mail::video_packets);
    auto video_epoch = std::chrono::steady_clock::now();

    // Video traffic is sent on this thread
    platf::set_thread_name("stream::videoBroadcast");
    platf::adjust_thread_priority(platf::thread_priority_e::high);

    logging::min_max_avg_periodic_logger<double> frame_processing_latency_logger(debug, "Frame processing latency", "ms");

    logging::time_delta_periodic_logger frame_send_batch_latency_logger(debug, "Network: each send_batch() latency");
    logging::time_delta_periodic_logger frame_fec_latency_logger(debug, "Network: each FEC block latency");
    logging::time_delta_periodic_logger frame_network_latency_logger(debug, "Network: frame's overall network latency");

    crypto::aes_t iv(12);

    auto timer = platf::create_high_precision_timer();
    if (!timer || !*timer) {
      BOOST_LOG(error) << "Failed to create timer, aborting video broadcast thread";
      return;
    }

    BOOST_LOG(info) << "Video sender live modules: " << live::registry.current()->version;
    std::shared_ptr<const live::modules_t> published, transport;
    fec::fec_t shards {};
    std::vector<uint8_t> payload_new;
    auto ratecontrol_next_frame_start = std::chrono::steady_clock::now();

    while (auto packet = packets->pop()) {
      const auto dequeued = diagnostics::clock::now();
      if (shutdown_event->peek()) {
        break;
      }

      frame_network_latency_logger.first_point_now();

      auto *session = packet->channel_data;
      auto *packet_diagnostics = packet->diagnostics.get();
      const auto frame_index = static_cast<std::uint32_t>(packet->frame_index());
      if (packet_diagnostics) {
        packet_diagnostics->record_dequeued(frame_index, packet->encoded_at, dequeued);
      }
      auto lowseq = session->video.lowseq;
      std::uint64_t sent_bytes = 0;
      std::uint64_t omitted_bytes = 0;

      std::string_view payload {(char *) packet->data(), packet->data_size()};
      std::vector<uint8_t> payload_with_replacements;

      // Apply replacements on the packet payload before performing any other operations.
      // We need to know the final frame size to calculate the last packet size, and we
      // must avoid matching replacements against the frame header or any other non-video
      // part of the payload.
      if (packet->is_idr() && packet->replacements) {
        for (auto &replacement : *packet->replacements) {
          auto frame_old = replacement.old;
          auto frame_new = replacement._new;

          payload_with_replacements = replace(payload, frame_old, frame_new);
          payload = {(char *) payload_with_replacements.data(), payload_with_replacements.size()};
        }
      }

      video_short_frame_header_t frame_header = {};
      frame_header.headerType = 0x01;  // Short header type
      frame_header.frameType = packet->is_idr()                     ? 2 :
                               packet->after_ref_frame_invalidation ? 5 :
                                                                      1;
      frame_header.lastPayloadLen = (payload.size() + sizeof(frame_header)) % (session->config.packetsize - sizeof(NV_VIDEO_PACKET));
      if (frame_header.lastPayloadLen == 0) {
        frame_header.lastPayloadLen = session->config.packetsize - sizeof(NV_VIDEO_PACKET);
      }

      if (packet->frame_timestamp) {
        auto duration_to_latency = [](const std::chrono::steady_clock::duration &duration) {
          const auto duration_us = std::chrono::duration_cast<std::chrono::microseconds>(duration).count();
          return (uint16_t) std::clamp<decltype(duration_us)>((duration_us + 50) / 100, 0, std::numeric_limits<uint16_t>::max());
        };

        uint16_t latency = duration_to_latency(std::chrono::steady_clock::now() - *packet->frame_timestamp);
        frame_header.frame_processing_latency = latency;
        frame_processing_latency_logger.collect_and_log(latency / 10.);
      } else {
        frame_header.frame_processing_latency = 0;
      }

      diagnostics::pacing_sample_t pacing;
      if (auto active = live::registry.current(); active != published) {
        published = std::move(active);
        transport = published->transport(config::stream.packet_pacing);
      }
      pacing.modules = transport;
      session->adaptation.observe(dequeued, packets->peek());
      session->adaptation.demand(dequeued, packet->data_size(), session->config.monitor.bitrate);

      // Insert space for packet headers
      auto blocksize = session->config.packetsize + MAX_RTP_HEADER_SIZE;
      auto payload_blocksize = blocksize - sizeof(video_packet_raw_t);
      concat_and_insert(sizeof(video_packet_raw_t), payload_blocksize, std::string_view {(char *) &frame_header, sizeof(frame_header)}, payload, payload_new);

      payload = std::string_view {(char *) payload_new.data(), payload_new.size()};

      // There are 2 bits for FEC block count for a maximum of 4 FEC blocks
      constexpr auto MAX_FEC_BLOCKS = fec::layout_t::max_blocks;

      const auto &monitor = session->config.monitor;
      const auto fps = monitor.framerateX100 > 0 ? monitor.framerateX100 / 100.0 : monitor.framerate;
      // Allow for IPv6/UDP and the optional encryption prefix on every padded shard.
      const size_t overhead = 48 + (session->video.cipher ? sizeof(video_packet_enc_prefix_t) : 0);
      pacing.protection = session->adaptation.protect(*pacing.modules, dequeued, config::stream.auto_fec, config::stream.fec_percentage, packet->is_idr() || packet->after_ref_frame_invalidation, payload.size(), blocksize, session->config.minRequiredFecPackets, session->config.video_budget_kbps, overhead, fps);
      auto &adaptation = session->adaptation;
      const auto &hints = adaptation.hints;
      // Reapply the current cut after a capture restart creates a new encoder.
      if (hints.rate != adaptation.encoder_rate || (hints.rate < 100 && packet->is_idr())) {
        session->video.rate->raise(hints.rate);
      }
      if (hints.rate != adaptation.encoder_rate) {
        adaptation.encoder_rate = hints.rate;
        BOOST_LOG(info) << "Moonbeam network encoder_pct=" << hints.rate << " received_kbps=" << hints.received_kbps
                        << " wire_kbps=" << adaptation.wire_kbps << " parity=" << hints.parity << " recovery=" << hints.recovery
                        << " late=" << hints.late << " congested=" << hints.congested;
      }
      auto fecPercentage = pacing.protection.percentage;

      const fec::layout_t layout {payload.size(), static_cast<size_t>(blocksize), fecPercentage};
      auto fec_blocks_needed = layout.blocks;

      // If the number of FEC blocks needed exceeds the protocol limit, turn off FEC for this frame.
      // For normal FEC percentages, this should only happen for enormous frames (over 800 packets at 20%).
      if (fec_blocks_needed > MAX_FEC_BLOCKS) {
        BOOST_LOG(warning) << "Skipping FEC for abnormally large encoded frame (needed "sv << fec_blocks_needed << " FEC blocks)"sv;
        fecPercentage = 0;
        pacing.protection.percentage = 0;
        fec_blocks_needed = MAX_FEC_BLOCKS;
      }

      std::array<std::string_view, MAX_FEC_BLOCKS> fec_blocks;
      auto fec_blocks_begin = std::begin(fec_blocks);
      auto fec_blocks_end = std::begin(fec_blocks) + fec_blocks_needed;

      BOOST_LOG(verbose) << "Generating "sv << fec_blocks_needed << " FEC blocks"sv;

      // Align individual FEC blocks to blocksize
      const auto aligned_size = layout.width * blocksize;

      // If we exceed the 10-bit FEC packet index (which means our frame exceeded 4096 packets),
      // the frame will be unrecoverable. Log an error for this case.
      if (aligned_size / blocksize >= 1024) {
        BOOST_LOG(error) << "Encoder produced a frame too large to send! Is the encoder broken? (needed "sv << (aligned_size / blocksize) << " packets)"sv;
      }

      // Split the data into aligned FEC blocks
      for (int x = 0; x < fec_blocks_needed; ++x) {
        if (x == fec_blocks_needed - 1) {
          // The last block must extend to the end of the payload
          fec_blocks[x] = payload.substr(x * aligned_size);
        } else {
          // Earlier blocks just extend to the next block offset
          fec_blocks[x] = payload.substr(x * aligned_size, aligned_size);
        }
      }

      std::optional<diagnostics::clock::time_point> last_send;
      bool send_failed = false;
      try {
        // Use around 80% of 1Gbps          1Gbps            percent    ms     packet      byte
        size_t ratecontrol_packets_in_1ms = std::giga::num * 80 / 100 / 1000 / blocksize / 8;

        // Send less than 64K in a single batch.
        // On Windows, batches above 64K seem to bypass SO_SNDBUF regardless of its size,
        // appear in "Other I/O" and begin waiting for interrupts.
        // This gives inconsistent performance so we'd rather avoid it.
        size_t send_batch_size = 64 * 1024 / blocksize;
        // Also don't exceed 64 packets, which can happen when Moonlight requests
        // unusually small packet size.
        // Generic Segmentation Offload on Linux can't do more than 64.
        send_batch_size = std::min<size_t>(64, send_batch_size);

        if (session->repair.enabled()) {
          session->repair.configure(pacing.modules->recovery, fps, monitor.bitrate, blocksize, pacing.protection.load, hints.late ? 1.0 : pacing.protection.busy, frame_index, packet->encoded_at.value_or(dequeued), packet->is_idr());
        }
        auto automatic = session->pacing.window(dequeued, fps, packet->data_size(), monitor.bitrate);
        pacing.level = pacing.modules->budget ? session->pacing.strength() : 0;
        if (pacing.modules->smooth) {
          automatic = video_pacing_t::spread(fps, packet->data_size(), monitor.bitrate, 0.72 * pacing.protection.strength);
          pacing.level = static_cast<unsigned>(std::round(3 * pacing.protection.strength));
        }
        auto origin = packet->encoded_at.value_or(dequeued);
        size_t total_packets = 0;
        for (auto it = fec_blocks_begin; it != fec_blocks_end; ++it) {
          const auto data = (it->size() + blocksize - 1) / blocksize;
          total_packets += data + fec::layout_t::parity(data, fecPercentage, session->config.minRequiredFecPackets);
        }
        const auto [planned, batch] = pacing.modules->plan(fps, monitor.bitrate, packet->data_size(), total_packets, pacing.level, automatic, send_batch_size);
        const auto budget = config::stream.auto_fec ? video_budget_t::spread(planned, hints.parity ? 1.0 : pacing.protection.load, fps, total_packets * (blocksize + overhead), adaptation.wire_kbps) : planned;
        if (budget.count() && hints.parity && !packets->peek()) {
          // Carry at most 1 ms of the previous frame's last batch, never an unbounded queue.
          origin = std::max(origin, std::min(adaptation.next_batch, dequeued + 1ms));
          adaptation.next_batch = origin + budget;
        } else {
          adaptation.next_batch = {};
        }
        pacing.budget = budget;
        send_batch_size = batch;

        // Don't ignore the last ratecontrol group of the previous frame
        auto ratecontrol_frame_start = std::max(ratecontrol_next_frame_start, std::chrono::steady_clock::now());

        size_t ratecontrol_frame_packets_sent = 0;
        size_t ratecontrol_group_packets_sent = 0;

        auto blockIndex = 0;
        std::for_each(fec_blocks_begin, fec_blocks_end, [&](std::string_view &current_payload) {
          auto payload_packets = (current_payload.size() + (blocksize - 1)) / blocksize;

          for (int x = 0; x < payload_packets; ++x) {
            auto *inspect = (video_packet_raw_t *) &current_payload[x * blocksize];

            inspect->packet.frameIndex = (uint32_t) packet->frame_index();
            inspect->packet.streamPacketIndex = ((uint32_t) lowseq + x) << 8;

            // Match multiFecFlags with Moonlight
            inspect->packet.multiFecFlags = 0x10;
            inspect->packet.multiFecBlocks = (blockIndex << 4) | ((fec_blocks_needed - 1) << 6);

            inspect->packet.flags = FLAG_CONTAINS_PIC_DATA;
            if (x == 0) {
              inspect->packet.flags |= FLAG_SOF;
            }
            if (x == payload_packets - 1) {
              inspect->packet.flags |= FLAG_EOF;
            }
          }

          frame_fec_latency_logger.first_point_now();
          // If video encryption is enabled, we allocate space for the encryption header before each shard
          const bool compact = blockIndex + 1 == fec_blocks_needed && session->compact_av1.load(std::memory_order_relaxed);
          fec::encode(shards, current_payload, blocksize, fecPercentage, session->config.minRequiredFecPackets, session->video.cipher ? sizeof(video_packet_enc_prefix_t) : 0, compact);
          omitted_bytes += shards.padding;
          frame_fec_latency_logger.second_point_now_and_log();

          auto peer_address = session->video.peer.address();
          auto batch_info = platf::batched_send_info_t {
            shards.prefix(0),
            shards.prefixsize,
            shards.payload_buffers,
            shards.blocksize,
            0,
            0,
            (uintptr_t) sock.native_handle(),
            peer_address,
            session->video.peer.port(),
            session->localAddress,
          };

          size_t next_shard_to_send = 0;

          // RTP video timestamps use a 90 KHz clock and the frame_timestamp from when the frame was captured
          // When a timestamp isn't available (duplicate frames), the timestamp from rate control is used instead.
          bool frame_is_dupe = false;
          if (!packet->frame_timestamp) {
            // After an idle interval the previous packet deadline can be seconds out of date.
            packet->frame_timestamp = config::video.nv.static_saver && config::video.minimum_fps_target == 0 ? dequeued : ratecontrol_next_frame_start;
            frame_is_dupe = true;
          }
          using rtp_tick = std::chrono::duration<uint32_t, std::ratio<1, 90000>>;
          uint32_t timestamp = std::chrono::round<rtp_tick>(*packet->frame_timestamp - video_epoch).count();

          // set FEC info now that we know for sure what our percentage will be for this frame
          for (auto x = 0; x < shards.size(); ++x) {
            auto *inspect = (video_packet_raw_t *) shards.data(x);

            inspect->packet.fecInfo =
              (uint32_t) (x << 12 |
                          shards.data_shards << 22 |
                          shards.percentage << 4);

            inspect->rtp.header = 0x80 | FLAG_EXTENSION;
            inspect->rtp.sequenceNumber = util::endian::big<uint16_t>(lowseq + x);
            inspect->rtp.timestamp = util::endian::big<uint32_t>(timestamp);

            inspect->packet.multiFecBlocks = (blockIndex << 4) | ((fec_blocks_needed - 1) << 6);
            inspect->packet.frameIndex = (uint32_t) packet->frame_index();

            // Encrypt this shard if video encryption is enabled
            if (session->video.cipher) {
              // We use the deterministic IV construction algorithm specified in NIST SP 800-38D
              // Section 8.2.1. The sequence number is our "invocation" field and the 'V' in the
              // high bytes is the "fixed" field. Because each client provides their own unique
              // key, our values in the fixed field need only uniquely identify each independent
              // use of the client's key with AES-GCM in our code.
              //
              // The IV counter is 64 bits long which allows for 2^64 encrypted video packets
              // to be sent to each client before the IV repeats.
              std::copy_n((uint8_t *) &session->video.gcm_iv_counter, sizeof(session->video.gcm_iv_counter), std::begin(iv));
              iv[11] = 'V';  // Video stream
              session->video.gcm_iv_counter++;

              // Encrypt the target buffer in place
              auto *prefix = (video_packet_enc_prefix_t *) shards.prefix(x);
              prefix->frameNumber = (std::uint32_t) packet->frame_index();
              std::copy(std::begin(iv), std::end(iv), prefix->iv.begin());
              session->video.cipher->encrypt(std::string_view {(char *) inspect, shards.wire_size(x)}, prefix->tag.data(), (uint8_t *) inspect, &iv);
            }

            if (x - next_shard_to_send + 1 >= send_batch_size || x + 1 == shards.size()) {
              // Do pacing within the frame.
              // Also trigger pacing before the first send_batch() of the frame
              // to account for the last send_batch() of the previous frame.
              if (ratecontrol_group_packets_sent >= ratecontrol_packets_in_1ms || ratecontrol_frame_packets_sent == 0) {
                auto due = ratecontrol_frame_start +
                           std::chrono::duration_cast<std::chrono::nanoseconds>(1ms) *
                             ratecontrol_frame_packets_sent / ratecontrol_packets_in_1ms;

                auto now = std::chrono::steady_clock::now();
                if (now < due) {
                  timer->sleep_for(due - now);
                }

                ratecontrol_group_packets_sent = 0;
              }

              // Keep the original gigabit guard. Additional deadlines expire with this frame.
              const auto target = origin + video_pacing_t::offset(budget, ratecontrol_frame_packets_sent, total_packets);
              const auto current = std::chrono::steady_clock::now();
              ++pacing.batches;
              if (current < target) {
                if (packets->peek()) {
                  ++pacing.skipped;
                } else {
                  const auto before = diagnostics::clock::now();
                  if (before < target) {
                    timer->sleep_for(target - before);
                    pacing.waited += diagnostics::clock::now() - before;
                    ++pacing.sleeps;
                  }
                }
              }

              size_t current_batch_size = x - next_shard_to_send + 1;

              if (session->repair.enabled()) {
                session->repair.remember_batch(static_cast<std::uint16_t>(lowseq + next_shard_to_send), current_batch_size, video_repair_t::clock::now(), [&](size_t offset) {
                  const auto index = next_shard_to_send + offset;
                  const auto prefix = shards.prefixsize ? std::string_view {shards.prefix(index), shards.prefixsize} : std::string_view {};
                  return std::pair {prefix, std::string_view {shards.data(index), shards.wire_size(index)}};
                });
              }

              frame_send_batch_latency_logger.first_point_now();
              // Keep the same pacing deadline and parity layout. Only the short data
              // packet is excluded from fixed-stride UDP segmentation.
              for (auto first = next_shard_to_send; first <= x;) {
                const auto count = shards.run(first, x + 1 - first);
                batch_info.block_offset = first;
                batch_info.block_count = count;
                if (shards.wire_size(first) == shards.blocksize && platf::send_batch(batch_info)) {
                  sent_bytes += count * (shards.blocksize + shards.prefixsize);
                  first += count;
                  continue;
                }
                for (const auto end = first + count; first < end; ++first) {
                  auto send_info = platf::send_info_t {
                    shards.prefix(first),
                    shards.prefixsize,
                    shards.data(first),
                    shards.wire_size(first),
                    (uintptr_t) sock.native_handle(),
                    peer_address,
                    session->video.peer.port(),
                    session->localAddress,
                  };

                  if (platf::send(send_info)) {
                    sent_bytes += shards.wire_size(first) + shards.prefixsize;
                  } else {
                    send_failed = true;
                  }
                }
              }
              if (blockIndex + 1 == fec_blocks_needed && x + 1 == shards.size()) {
                last_send = diagnostics::clock::now();
              }
              frame_send_batch_latency_logger.second_point_now_and_log();

              ratecontrol_group_packets_sent += current_batch_size;
              ratecontrol_frame_packets_sent += current_batch_size;
              next_shard_to_send = x + 1;
            }
          }

          // remember this in case the next frame comes immediately
          ratecontrol_next_frame_start = ratecontrol_frame_start +
                                         std::chrono::duration_cast<std::chrono::nanoseconds>(1ms) *
                                           ratecontrol_frame_packets_sent / ratecontrol_packets_in_1ms;

          BOOST_LOG(verbose) << "Sent Frame seq ["sv << packet->frame_index() << "] pts ["sv << timestamp
                             << "] shards ["sv << shards.size() << "/"sv << shards.percentage << "%]"sv
                             << (frame_is_dupe ? " Dupe" : "")
                             << (packet->is_idr() ? " Key" : "")
                             << (packet->after_ref_frame_invalidation ? " RFI" : "");

          ++blockIndex;
          lowseq += shards.size();
        });

        session->video.lowseq = lowseq;
        if (config::video.nv.static_saver) {
          session->video_bytes.fetch_add(sent_bytes, std::memory_order_relaxed);
          if (session->overlays && !send_failed) {
            // Keep the same patch selection and parity budget as before compaction.
            const bool ordinary = !packet->is_idr() && !packet->after_ref_frame_invalidation;
            session->overlays->observe_video(ordinary ? sent_bytes + omitted_bytes : 0, ordinary && pacing.protection.percentage > 0, ordinary && hints.congested, dequeued, omitted_bytes);
          }
        }
        if (config::stream.auto_fec && packet->is_idr() && !send_failed && (hints.received_kbps || hints.recovery)) {
          adaptation.receiver.refresh(frame_index, network_feedback_t::clock::now());
        }
        frame_network_latency_logger.second_point_now_and_log();
      } catch (const std::exception &e) {
        if (packet_diagnostics) {
          packet_diagnostics->record_send(frame_index, dequeued, last_send, true, diagnostics::clock::now(), pacing);
        }
        BOOST_LOG(error) << "Broadcast video failed "sv << e.what();
        std::this_thread::sleep_for(100ms);
        continue;
      }

      if (packet_diagnostics) {
        packet_diagnostics->record_send(frame_index, dequeued, last_send, send_failed, diagnostics::clock::now(), pacing);
      }
    }

    shutdown_event->raise(true);
  }

  /**
   * @brief Run the broadcast audio sender thread.
   *
   * @param sock Socket used to read or write the protocol message.
   */
  void audioBroadcastThread(udp::socket &sock) {
    auto shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);
    auto packets = mail::man->queue<audio::packet_t>(mail::audio_packets);

    audio_packet_t audio_packet;
    fec::rs_t rs {reed_solomon_new(RTPA_DATA_SHARDS, RTPA_FEC_SHARDS)};
    crypto::aes_t iv(16);

    // For unknown reasons, the RS parity matrix computed by our RS implementation
    // doesn't match the one Nvidia uses for audio data. I'm not exactly sure why,
    // but we can simply replace it with the matrix generated by OpenFEC which
    // works correctly. This is possible because the data and FEC shard count is
    // constant and known in advance.
    constexpr std::array<unsigned char, 8> parity {0x77, 0x40, 0x38, 0x0e, 0xc7, 0xa7, 0x0d, 0x6c};
    memcpy(rs.get()->p, parity.data(), parity.size());

    audio_packet.rtp.header = 0x80;
    audio_packet.rtp.packetType = 97;
    audio_packet.rtp.ssrc = 0;

    // Audio traffic is sent on this thread
    platf::set_thread_name("stream::audioBroadcast");
    platf::adjust_thread_priority(platf::thread_priority_e::high);

    while (auto packet = packets->pop()) {
      if (shutdown_event->peek()) {
        break;
      }

      TUPLE_2D_REF(channel_data, packet_data, *packet);
      auto *session = channel_data;

      auto sequenceNumber = session->audio.sequenceNumber;
      auto timestamp = session->audio.timestamp;

      *(std::uint32_t *) iv.data() = util::endian::big<std::uint32_t>(session->audio.avRiKeyId + sequenceNumber);

      auto &shards_p = session->audio.shards_p;

      auto bytes = encode_audio(session->config.encryptionFlagsEnabled & SS_ENC_AUDIO, packet_data, shards_p[sequenceNumber % RTPA_DATA_SHARDS], iv, session->audio.cipher);
      if (bytes < 0) {
        BOOST_LOG(error) << "Couldn't encode audio packet"sv;
        break;
      }

      BOOST_LOG(verbose) << "Audio [seq "sv << sequenceNumber << ", pts "sv << timestamp << "] ::  send..."sv;

      audio_packet.rtp.sequenceNumber = util::endian::big(sequenceNumber);
      audio_packet.rtp.timestamp = util::endian::big(timestamp);

      session->audio.sequenceNumber++;
      session->audio.timestamp += session->config.audio.packetDuration;

      auto peer_address = session->audio.peer.address();
      try {
        auto send_info = platf::send_info_t {
          (const char *) &audio_packet,
          sizeof(audio_packet),
          (const char *) shards_p[sequenceNumber % RTPA_DATA_SHARDS],
          (size_t) bytes,
          (uintptr_t) sock.native_handle(),
          peer_address,
          session->audio.peer.port(),
          session->localAddress,
        };
        platf::send(send_info);

        auto &fec_packet = session->audio.fec_packet;
        // initialize the FEC header at the beginning of the FEC block
        if (sequenceNumber % RTPA_DATA_SHARDS == 0) {
          fec_packet.fecHeader.baseSequenceNumber = util::endian::big(sequenceNumber);
          fec_packet.fecHeader.baseTimestamp = util::endian::big(timestamp);
        }

        // generate parity shards at the end of the FEC block
        if ((sequenceNumber + 1) % RTPA_DATA_SHARDS == 0) {
          reed_solomon_encode(rs.get(), shards_p.begin(), RTPA_TOTAL_SHARDS, bytes);

          for (auto x = 0; x < RTPA_FEC_SHARDS; ++x) {
            fec_packet.rtp.sequenceNumber = util::endian::big<std::uint16_t>(sequenceNumber + x + 1);
            fec_packet.fecHeader.fecShardIndex = x;

            auto fec_send_info = platf::send_info_t {
              (const char *) &fec_packet,
              sizeof(fec_packet),
              (const char *) shards_p[RTPA_DATA_SHARDS + x],
              (size_t) bytes,
              (uintptr_t) sock.native_handle(),
              peer_address,
              session->audio.peer.port(),
              session->localAddress,
            };
            platf::send(fec_send_info);
            BOOST_LOG(verbose) << "Audio FEC ["sv << (sequenceNumber & ~(RTPA_DATA_SHARDS - 1)) << ' ' << x << "] ::  send..."sv;
          }
        }
      } catch (const std::exception &e) {
        BOOST_LOG(error) << "Broadcast audio failed "sv << e.what();
        std::this_thread::sleep_for(100ms);
      }
    }

    shutdown_event->raise(true);
  }

  /**
   * @brief Bind the GameStream UDP and control sockets used for a streaming session.
   */
  int start_broadcast(broadcast_ctx_t &ctx) {
    auto address_family = net::get_effective_address_family(net::af_from_enum_string(config::sunshine.address_family));
    auto protocol = address_family == net::IPV4 ? udp::v4() : udp::v6();
    auto control_port = net::map_port(CONTROL_PORT);
    auto video_port = net::map_port(VIDEO_STREAM_PORT);
    auto audio_port = net::map_port(AUDIO_STREAM_PORT);

    if (ctx.control_server.bind(address_family, control_port)) {
      BOOST_LOG(error) << "Couldn't bind Control server to port ["sv << control_port << "], likely another process already bound to the port"sv;

      return -1;
    }

    boost::system::error_code ec;
    ctx.video_sock.open(protocol, ec);
    if (ec) {
      BOOST_LOG(fatal) << "Couldn't open socket for Video server: "sv << ec.message();

      return -1;
    }

    // Set video socket send buffer size (SO_SENDBUF) to 1MB
    try {
      ctx.video_sock.set_option(boost::asio::socket_base::send_buffer_size(1024 * 1024));
    } catch (...) {
      BOOST_LOG(error) << "Failed to set video socket send buffer size (SO_SENDBUF)";
    }

    auto bind_addr_str = net::get_bind_address(address_family);
    const auto bind_addr = boost::asio::ip::make_address(bind_addr_str, ec);
    if (ec) {
      BOOST_LOG(fatal) << "Invalid bind address: "sv << bind_addr_str << " - " << ec.message();
      return -1;
    }

    ctx.video_sock.bind(udp::endpoint(bind_addr, video_port), ec);
    if (ec) {
      BOOST_LOG(fatal) << "Couldn't bind Video server to port ["sv << video_port << "]: "sv << ec.message();

      return -1;
    }

    ctx.audio_sock.open(protocol, ec);
    if (ec) {
      BOOST_LOG(fatal) << "Couldn't open socket for Audio server: "sv << ec.message();

      return -1;
    }

    ctx.audio_sock.bind(udp::endpoint(bind_addr, audio_port), ec);
    if (ec) {
      BOOST_LOG(fatal) << "Couldn't bind Audio server to port ["sv << audio_port << "]: "sv << ec.message();

      return -1;
    }

    ctx.message_queue_queue = std::make_shared<message_queue_queue_t::element_type>(30);

    ctx.video_thread = std::jthread {videoBroadcastThread, std::ref(ctx.video_sock)};
    ctx.audio_thread = std::jthread {audioBroadcastThread, std::ref(ctx.audio_sock)};
    ctx.control_thread = std::jthread {controlBroadcastThread, &ctx.control_server};

    ctx.recv_thread = std::jthread {recvThread, std::ref(ctx)};

    return 0;
  }

  /**
   * @brief Stop broadcast processing.
   */
  void end_broadcast(broadcast_ctx_t &ctx) {
    auto broadcast_shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);

    broadcast_shutdown_event->raise(true);

    auto video_packets = mail::man->queue<video::packet_t>(mail::video_packets);
    auto audio_packets = mail::man->queue<audio::packet_t>(mail::audio_packets);

    // Minimize delay stopping video/audio threads
    video_packets->stop();
    audio_packets->stop();

    ctx.message_queue_queue->stop();
    ctx.io_context.stop();

    ctx.video_sock.close();
    ctx.audio_sock.close();

    video_packets.reset();
    audio_packets.reset();

    BOOST_LOG(debug) << "Waiting for main listening thread to end..."sv;
    ctx.recv_thread.join();
    BOOST_LOG(debug) << "Waiting for main video thread to end..."sv;
    ctx.video_thread.join();
    BOOST_LOG(debug) << "Waiting for main audio thread to end..."sv;
    ctx.audio_thread.join();
    BOOST_LOG(debug) << "Waiting for main control thread to end..."sv;
    ctx.control_thread.join();
    BOOST_LOG(debug) << "All broadcasting threads ended"sv;

    broadcast_shutdown_event->reset();
  }

  /**
   * @brief Receive ping data.
   *
   * @param session Active streaming or pairing session for the request.
   * @param ref Reference frame metadata used by the encoder.
   * @param type Protocol, message, or resource type selector.
   * @param expected_payload Expected payload.
   * @param peer Remote endpoint associated with the socket.
   * @param timeout Maximum time to wait for the operation.
   * @return Network operation status.
   */
  int recv_ping(session_t *session, decltype(broadcast)::ptr_t ref, socket_e type, std::string_view expected_payload, udp::endpoint &peer, std::chrono::milliseconds timeout) {
    auto messages = std::make_shared<message_queue_t::element_type>(30);
    av_session_id_t session_id = std::string {expected_payload};

    // Only allow matches on the peer address for legacy clients
    if (!(session->config.mlFeatureFlags & ML_FF_SESSION_ID_V1)) {
      ref->message_queue_queue->raise(type, peer.address(), messages);
    }
    ref->message_queue_queue->raise(type, session_id, messages);

    auto fg = util::fail_guard([&]() {
      messages->stop();

      // remove message queue from session
      if (!(session->config.mlFeatureFlags & ML_FF_SESSION_ID_V1)) {
        ref->message_queue_queue->raise(type, peer.address(), nullptr);
      }
      ref->message_queue_queue->raise(type, session_id, nullptr);
    });

    auto start_time = std::chrono::steady_clock::now();
    auto current_time = start_time;

    while (current_time - start_time < config::stream.ping_timeout) {
      auto delta_time = current_time - start_time;

      auto msg_opt = messages->pop(config::stream.ping_timeout - delta_time);
      if (!msg_opt) {
        break;
      }

      TUPLE_2D_REF(recv_peer, msg, *msg_opt);
      if (msg.contains(expected_payload)) {
        // Match the new PING payload format
        BOOST_LOG(debug) << "Received ping [v2] from "sv << recv_peer.address() << ':' << recv_peer.port() << " ["sv << util::hex_vec(msg) << ']';
      } else if (!(session->config.mlFeatureFlags & ML_FF_SESSION_ID_V1) && msg == "PING"sv) {
        // Match the legacy fixed PING payload only if the new type is not supported
        BOOST_LOG(debug) << "Received ping [v1] from "sv << recv_peer.address() << ':' << recv_peer.port() << " ["sv << util::hex_vec(msg) << ']';
      } else {
        BOOST_LOG(debug) << "Received non-ping from "sv << recv_peer.address() << ':' << recv_peer.port() << " ["sv << util::hex_vec(msg) << ']';
        current_time = std::chrono::steady_clock::now();
        continue;
      }

      // Update connection details.
      peer = recv_peer;
      return 0;
    }

    BOOST_LOG(error) << "Initial Ping Timeout"sv;
    return -1;
  }

  /**
   * @brief Run the session video capture and encode thread.
   *
   * @param session Active streaming or pairing session for the request.
   */
  void videoThread(session_t *session) {
    platf::set_thread_name("session::video");
    auto fg = util::fail_guard([&]() {
      session::stop(*session);
    });

    while_starting_do_nothing(session->state);

    auto ref = broadcast.ref();
    auto error = recv_ping(session, ref, socket_e::video, session->video.ping_payload, session->video.peer, config::stream.ping_timeout);
    if (error < 0) {
      return;
    }

    // Enable local prioritization and QoS tagging on video traffic if requested by the client
    auto address = session->video.peer.address();
    session->video.qos = platf::enable_socket_qos(ref->video_sock.native_handle(), address, session->video.peer.port(), platf::qos_data_type_e::video, config::stream.dscp_tagging && session->config.videoQosType != 0);

    // Join before releasing the broadcast socket or the session's video endpoint.
    std::jthread repair_worker {[&, socket = static_cast<std::uintptr_t>(ref->video_sock.native_handle())](std::stop_token stop) {
      platf::set_thread_name("session::repair");
      session->repair.run(stop, [&](const std::string &packet) {
        platf::send_info_t info {nullptr, 0, packet.data(), packet.size(), socket, address, session->video.peer.port(), session->localAddress};
        const bool sent = platf::send(info);
        if (sent) {
          session->adaptation.resent(packet.size());
          if (config::video.nv.static_saver) {
            session->video_bytes.fetch_add(packet.size(), std::memory_order_relaxed);
          }
        }
        return sent;
      });
    }};
    BOOST_LOG(debug) << "Start capturing Video"sv;
    video::capture(session->mail, session->config.monitor, session);
  }

  /**
   * @brief Run the session audio capture and encode thread.
   *
   * @param session Active streaming or pairing session for the request.
   */
  void audioThread(session_t *session) {
    platf::set_thread_name("session::audio");
    auto fg = util::fail_guard([&]() {
      session::stop(*session);
    });

    while_starting_do_nothing(session->state);

    auto ref = broadcast.ref();
    auto error = recv_ping(session, ref, socket_e::audio, session->audio.ping_payload, session->audio.peer, config::stream.ping_timeout);
    if (error < 0) {
      return;
    }

    // Enable local prioritization and QoS tagging on audio traffic if requested by the client
    auto address = session->audio.peer.address();
    session->audio.qos = platf::enable_socket_qos(ref->audio_sock.native_handle(), address, session->audio.peer.port(), platf::qos_data_type_e::audio, config::stream.dscp_tagging && session->config.audioQosType != 0);

    BOOST_LOG(debug) << "Start capturing Audio"sv;
    audio::capture(session->mail, session->config.audio, session);
  }

#ifdef _WIN32
  void assist::display(stream::session_t *session, screen_t screen) {
    if (session && session->assistant) {
      session->assistant->display(screen);
    }
  }
#endif

  namespace session {
    std::atomic_uint running_sessions;  ///< Running sessions.

    /**
     * @brief Platform handle returned from stream setup.
     */
    state_e state(session_t &session) {
      return session.state.load(std::memory_order_relaxed);
    }

    /**
     * @brief Return the paired client certificate for this session.
     */
    const std::string &client_cert(session_t &session) {
      return session.client_cert;
    }

    std::uint64_t video_bytes(session_t *session) {
      return session ? session->video_bytes.load(std::memory_order_relaxed) : 0;
    }

    bool video_submitted(session_t *session, std::uint32_t frame) {
      return session && session->adaptation.receiver.submitted(frame, network_feedback_t::clock::now());
    }

    local_update_channel_t *local_updates(session_t *session) {
      return session ? session->overlays.get() : nullptr;
    }

    void notify_local_update(session_t *session) {
#ifdef _WIN32
      session->broadcast_ref->control_server.wake.notify();
#endif
    }

    std::shared_ptr<diagnostics::session_t> video_diagnostics(session_t *session) {
      return session ? session->diagnostics : nullptr;
    }

    /**
     * @brief Stop the active streaming session and prevent new packets from being queued.
     */
    void stop(session_t &session) {
      while_starting_do_nothing(session.state);
      auto expected = state_e::RUNNING;
      auto already_stopping = !session.state.compare_exchange_strong(expected, state_e::STOPPING);
      if (already_stopping) {
        return;
      }

      super_screen::sessions().disconnect(session.launch_session_id);
      session.shutdown_event->raise(true);
    }

    /**
     * @brief Wait for worker threads owned by the session to exit.
     */
    void join(session_t &session, bool cancel_app) {
      // Current Nvidia drivers have a bug where NVENC can deadlock the encoder thread with hardware-accelerated
      // GPU scheduling enabled. If this happens, we will terminate ourselves and the service can restart.
      // The alternative is that Sunshine can never start another session until it's manually restarted.
      auto task = []() {
        BOOST_LOG(fatal) << "Hang detected! Session failed to terminate in 10 seconds."sv;
        logging::log_flush();
        lifetime::debug_trap();
      };
      auto force_kill = task_pool.pushDelayed(task, 10s).task_id;
      auto fg = util::fail_guard([&force_kill]() {
        // Cancel the kill task if we manage to return from this function
        task_pool.cancel(force_kill);
      });

      BOOST_LOG(debug) << "Waiting for video to end..."sv;
      session.videoThread.join();
      BOOST_LOG(debug) << "Waiting for audio to end..."sv;
      session.audioThread.join();
      BOOST_LOG(debug) << "Waiting for control to end..."sv;
      session.controlEnd.view();
      diagnostics::finish_session(session.diagnostics);
      // Reset input on session stop to avoid stuck repeated keys
      BOOST_LOG(debug) << "Resetting Input..."sv;
      input::reset(session.input);

      // Display restoration may wait for Windows to enumerate the original monitors.
      // The encoder watchdog only covers worker shutdown.
      task_pool.cancel(force_kill);
      fg.disable();
      rtsp_stream::launch_session_clear(session.launch_session_id);
      const bool display_restored = super_screen::sessions().end(session.launch_session_id);

      // If this is the last session, invoke the platform callbacks
      if (--running_sessions == 0) {
        // /cancel performs application and ordinary display cleanup on its HTTPS thread.
        if (!cancel_app) {
          bool revert_display_config {config::video.dd.config_revert_on_disconnect};
          if (proc::proc.running()) {
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
            system_tray::update_tray_pausing(proc::proc.get_last_run_app_name());
#endif
          } else {
            // We have no app running and also no clients anymore.
            revert_display_config = true;
            input::terminate_gamepads();
          }

          if (display_restored && !session.super_screen_launch && revert_display_config) {
            display_device::revert_configuration();
          }
        }

        platf::streaming_will_stop();
      }

      BOOST_LOG(debug) << "Session ended"sv;
    }

    /**
     * @brief Start the audio, video, and control workers for a streaming session.
     */
    int start(session_t &session, const std::string &addr_string) {
      session.input = input::alloc(session.mail, session.input_session_id);

      session.broadcast_ref = broadcast.ref();
      if (!session.broadcast_ref) {
        return -1;
      }

      session.control.expected_peer_address = addr_string;
      BOOST_LOG(debug) << "Expecting incoming session connections from "sv << addr_string;

      auto addr = boost::asio::ip::make_address(addr_string);
      const auto &monitor = session.config.monitor;
      const auto fps = monitor.framerateX100 > 0 ? monitor.framerateX100 / 100.0 : monitor.framerate;
      session.diagnostics = diagnostics::start_session(monitor.width, monitor.height, fps);

      // Insert this session into the session list
      {
        auto lg = session.broadcast_ref->control_server._sessions.lock();
        session.broadcast_ref->control_server._sessions->push_back(&session);
      }

      session.video.peer.address(addr);
      session.video.peer.port(0);

      session.audio.peer.address(addr);
      session.audio.peer.port(0);

      session.pingTimeout = std::chrono::steady_clock::now() + config::stream.ping_timeout;

      session.audioThread = std::jthread {audioThread, &session};
      session.videoThread = std::jthread {videoThread, &session};

      session.state.store(state_e::RUNNING, std::memory_order_relaxed);

      // If this is the first session, invoke the platform callbacks
      if (++running_sessions == 1) {
        platf::streaming_will_start();
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
        system_tray::update_tray_playing(proc::proc.get_last_run_app_name());
#endif
      }

      return 0;
    }

    /**
     * @brief Allocate and initialize platform input state for a stream.
     */
    std::shared_ptr<session_t> alloc(config_t &config, rtsp_stream::launch_session_t &launch_session) {
      auto session = std::make_shared<session_t>();

      auto mail = std::make_shared<safe::mail_raw_t>();

      session->shutdown_event = mail->event<bool>(mail::shutdown);
      session->launch_session_id = launch_session.id;
      session->super_screen_launch = launch_session.super_screen_launch;
      session->client_cert = launch_session.client_cert;
      session->input_session_id = launch_session.client_cert.empty() ? launch_session.unique_id : launch_session.client_cert;

      session->config = config;
#ifdef _WIN32
      if (config.controlProtocolType == 13 && (config.encryptionFlagsEnabled & SS_ENC_CONTROL_V2)) {
        session->assistant = std::make_unique<assist::session_t>();
      }
      if (config::video.nv.local_updates && config::video.nv.static_saver && config::video.minimum_fps_target == 0 && config.controlProtocolType == 13 && (config.encryptionFlagsEnabled & SS_ENC_CONTROL_V2)) {
        session->overlays = std::make_unique<local_update_channel_t>(config.monitor.width, config.monitor.height, config.packetsize, config.monitor.bitrate, config.monitor.framerate, config::stream.auto_fec ? &session->adaptation.budget : nullptr);
      }
#endif

      session->control.connect_data = launch_session.control_connect_data;
      session->control.feedback_queue = mail->queue<platf::gamepad_feedback_msg_t>(mail::gamepad_feedback);
      session->control.hdr_queue = mail->event<video::hdr_info_t>(mail::hdr);
      session->control.legacy_input_enc_iv = launch_session.iv;
      session->control.cipher = crypto::cipher::gcm_t {
        launch_session.gcm_key,
        false
      };

      session->video.rate = mail->event<unsigned>(mail::video_rate);
      session->video.idr_events = mail->event<bool>(mail::idr);
      session->video.invalidate_ref_frames_events = mail->event<std::pair<int64_t, int64_t>>(mail::invalidate_ref_frames);
      session->video.lowseq = 0;
      session->video.ping_payload = launch_session.av_ping_payload;
      if (config.encryptionFlagsEnabled & SS_ENC_VIDEO) {
        BOOST_LOG(info) << "Video encryption enabled"sv;
        session->video.cipher = crypto::cipher::gcm_t {
          launch_session.gcm_key,
          false
        };
        session->video.gcm_iv_counter = 0;
      }

      constexpr auto max_block_size = crypto::cipher::round_to_pkcs7_padded(2048);

      util::buffer_t<char> shards {RTPA_TOTAL_SHARDS * max_block_size};
      util::buffer_t<uint8_t *> shards_p {RTPA_TOTAL_SHARDS};

      for (auto x = 0; x < RTPA_TOTAL_SHARDS; ++x) {
        shards_p[x] = (uint8_t *) &shards[x * max_block_size];
      }

      // Audio FEC spans multiple audio packets,
      // therefore its session specific
      session->audio.shards = std::move(shards);
      session->audio.shards_p = std::move(shards_p);

      session->audio.fec_packet.rtp.header = 0x80;
      session->audio.fec_packet.rtp.packetType = 127;
      session->audio.fec_packet.rtp.timestamp = 0;
      session->audio.fec_packet.rtp.ssrc = 0;

      session->audio.fec_packet.fecHeader.payloadType = 97;
      session->audio.fec_packet.fecHeader.ssrc = 0;

      session->audio.cipher = crypto::cipher::cbc_t {
        launch_session.gcm_key,
        true
      };

      session->audio.ping_payload = launch_session.av_ping_payload;
      session->audio.avRiKeyId = util::endian::big(*(std::uint32_t *) launch_session.iv.data());
      session->audio.sequenceNumber = 0;
      session->audio.timestamp = 0;

      session->control.peer = nullptr;
      session->state.store(state_e::STOPPED, std::memory_order_relaxed);

      session->mail = std::move(mail);

      return session;
    }
  }  // namespace session
}  // namespace stream
