/**
 * @file tests/unit/test_nvenc_utils.cpp
 * @brief Tests for NVENC SDK 13.1 format conversion, native handles, and encoder configuration.
 */

#ifdef _WIN32
  // test includes
  #include "../tests_common.h"

  // standard includes
  #include <array>
  #include <bit>
  #include <chrono>
  #include <cstdint>
  #include <cstring>
  #include <limits>
  #include <tuple>
  #include <utility>

  // local includes
  #include "src/nvenc/nvenc_base.h"
  #include "src/nvenc/nvenc_d3d11.h"
  #include "src/nvenc/nvenc_utils.h"
  #include "src/nvenc/stage_times.h"

namespace video {
  bool init_nvenc_encoder(platf::nvenc_encode_device_t &encode_device, config_t client_config, int max_bitrate);
}  // namespace video

namespace {
  using namespace nvenc_1301;

  /**
   * @brief Controls and observations for the fake NVENC driver.
   */
  struct driver_state_t {
    NVENCSTATUS open_status = NV_ENC_SUCCESS;  ///< Status returned by the fake session-open callback.
    std::uintptr_t opened_device = 0;  ///< Address of the native device forwarded to NVENC.
    int opens = 0;  ///< Session-open calls observed by the driver.
    int destructions = 0;  ///< Session-destroy calls observed by the driver.
    GUID codec = NV_ENC_CODEC_H264_GUID;  ///< Single codec supported by this fake device.
    int engines = 1;  ///< Available hardware encoder engines.
    NVENCSTATUS split_status = NV_ENC_SUCCESS;  ///< Driver response for an explicit three-strip request.
    unsigned split = 0;  ///< Most recent split mode used to initialize or reconfigure the driver.
    GUID selected_preset {};  ///< Preset GUID forwarded to the driver.
    int preset_queries = 0;  ///< Preset configuration calls observed by the driver.
    NVENCSTATUS preset_status = NV_ENC_ERR_GENERIC;  ///< Status returned after preset selection.
    bool supports_custom_vbv = false;  ///< Whether the driver supports configuring the VBV buffer.
    NV_ENC_RC_PARAMS rate_control {};  ///< Rate control configuration supplied during encoder initialization.
    bool async_supported = false;  ///< Async capability reported for the current session.
    NVENCSTATUS registration_status = NV_ENC_SUCCESS;  ///< Result of registering an async completion event.
    int registrations = 0;  ///< Async event registration attempts.
    int unregistrations = 0;  ///< Async event unregistration attempts.
    bool dynamic = false;  ///< Permit a complete fake session and dynamic rate changes.
    int changes = 0;  ///< Reconfiguration attempts.
    std::uint32_t fps = 0;  ///< Driver's most recent rate-control frame rate numerator.
    int initialization_attempts = 0;  ///< Number of encoder initialization calls received.
  };

  driver_state_t driver;  ///< Fake driver state and opaque session identity.

  /**
   * @brief Return an opaque session and record the underlying native device.
   * @param params NVENC parameters supplied by the base encoder.
   * @param encoder Receives the fake driver's opaque session identity.
   * @return Configured session-open status.
   */
  NVENCSTATUS NVENCAPI open_session(NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS *params, void **encoder) {  // NOSONAR(cpp:S5008): NVENC's session-open callback requires a void double pointer for its opaque encoder handle.
    driver.opened_device = std::bit_cast<std::uintptr_t>(params->device);
    ++driver.opens;
    *encoder = &driver;
    return driver.open_status;
  }

  /**
   * @brief Stop initialization after the session has been opened.
   * @param encoder Opaque session supplied by NVENC.
   * @param count Receives the number of supported codec GUIDs.
   * @return An error that forces the base encoder to release the session.
   */
  NVENCSTATUS NVENCAPI fail_guid_count(void *encoder, std::uint32_t *count) {  // NOSONAR(cpp:S5008): NVENC's GUID-count callback requires a void pointer for its opaque encoder handle.
    EXPECT_EQ(encoder, &driver);
    *count = 0;
    return NV_ENC_ERR_GENERIC;
  }

  /**
   * @brief Verify and release the opaque session returned by the fake driver.
   * @param encoder Opaque session identity being destroyed.
   * @return Success after recording the destruction.
   */
  NVENCSTATUS NVENCAPI destroy_session(void *encoder) {  // NOSONAR(cpp:S5008): NVENC's session-destroy callback requires a void pointer for its opaque encoder handle.
    EXPECT_EQ(encoder, &driver);
    ++driver.destructions;
    return NV_ENC_SUCCESS;
  }

  /**
   * @brief Base encoder with a fake driver and a typed D3D11 or CUDA device.
   */
  class fake_session_encoder_t: public nvenc_base {
  public:
    /**
     * @brief Install fake driver callbacks for one native device type.
     * @param cuda Whether the test uses a CUDA context instead of a D3D11 device.
     * @param support_h264 Whether the driver should advertise H.264 and allow encoder initialization.
     * @note Unused session parameter types are inferred from the SDK callback signatures.
     */
    explicit fake_session_encoder_t(bool cuda, bool support_h264 = false):
        nvenc_base(cuda ? NV_ENC_DEVICE_TYPE_CUDA : NV_ENC_DEVICE_TYPE_DIRECTX) {
      nvenc = std::make_shared<NV_ENCODE_API_FUNCTION_LIST>();
      nvenc->nvEncOpenEncodeSessionEx = &open_session;
      nvenc->nvEncGetEncodeGUIDCount = &fail_guid_count;
      nvenc->nvEncDestroyEncoder = &destroy_session;
      if (support_h264) {
        nvenc->nvEncGetEncodeGUIDCount = [](auto *, std::uint32_t *count) {
          *count = 1;
          return NV_ENC_SUCCESS;
        };
        nvenc->nvEncGetEncodeGUIDs = [](auto *, GUID *guids, std::uint32_t, std::uint32_t *count) {
          *guids = driver.codec;
          *count = 1;
          return NV_ENC_SUCCESS;
        };
        nvenc->nvEncGetEncodeCaps = [](auto *, GUID, NV_ENC_CAPS_PARAM *params, int *value) {
          switch (params->capsToQuery) {
            case NV_ENC_CAPS_WIDTH_MAX:
            case NV_ENC_CAPS_HEIGHT_MAX:
              *value = 4096;
              break;
            case NV_ENC_CAPS_NUM_ENCODER_ENGINES:
              *value = driver.engines;
              break;
            case NV_ENC_CAPS_ASYNC_ENCODE_SUPPORT:
              *value = driver.async_supported;
              break;
            case NV_ENC_CAPS_SUPPORT_DYN_BITRATE_CHANGE:
              *value = driver.dynamic;
              break;
            case NV_ENC_CAPS_SUPPORT_CUSTOM_VBV_BUF_SIZE:
              *value = driver.supports_custom_vbv;
              break;
            default:
              *value = 0;
              break;
          }
          return NV_ENC_SUCCESS;
        };
        nvenc->nvEncGetEncodePresetConfigEx = [](auto *, GUID, GUID preset, NV_ENC_TUNING_INFO, NV_ENC_PRESET_CONFIG *) {
          driver.selected_preset = preset;
          ++driver.preset_queries;
          return driver.preset_status;
        };
        nvenc->nvEncInitializeEncoder = [](auto *, NV_ENC_INITIALIZE_PARAMS *params) {
          driver.rate_control = params->encodeConfig->rcParams;
          ++driver.initialization_attempts;
          driver.split = params->splitEncodeMode;
          if (driver.split == NV_ENC_SPLIT_THREE_FORCED_MODE && driver.split_status != NV_ENC_SUCCESS) {
            return driver.split_status;
          }
          return driver.dynamic ? NV_ENC_SUCCESS : NV_ENC_ERR_GENERIC;
        };
        nvenc->nvEncCreateBitstreamBuffer = [](auto *, NV_ENC_CREATE_BITSTREAM_BUFFER *) {
          return NV_ENC_SUCCESS;
        };
        nvenc->nvEncReconfigureEncoder = [](auto *, NV_ENC_RECONFIGURE_PARAMS *params) {
          EXPECT_EQ(params->forceIDR, 0u);
          EXPECT_EQ(params->resetEncoder, 0u);
          driver.rate_control = params->reInitEncodeParams.encodeConfig->rcParams;
          driver.split = params->reInitEncodeParams.splitEncodeMode;
          driver.fps = params->reInitEncodeParams.frameRateNum;
          ++driver.changes;
          return driver.dynamic ? NV_ENC_SUCCESS : NV_ENC_ERR_GENERIC;
        };
      }
      constexpr std::uintptr_t device_address = 0x1234;
      if (cuda) {
        device = std::bit_cast<CUcontext>(device_address);
      } else {
        device = std::bit_cast<ID3D11Device *>(device_address);
      }
    }

    /** @brief Provide a fake completion event and stop initialization at bitstream allocation. */
    void enable_test_event() {
      async_event_handle = std::bit_cast<completion_event_t *>(&driver);
      nvenc->nvEncInitializeEncoder = [](auto *, NV_ENC_INITIALIZE_PARAMS *) {
        return NV_ENC_SUCCESS;
      };
      nvenc->nvEncRegisterAsyncEvent = [](auto *, NV_ENC_EVENT_PARAMS *params) {
        EXPECT_EQ(params->completionEvent, &driver);
        ++driver.registrations;
        return driver.registration_status;
      };
      nvenc->nvEncUnregisterAsyncEvent = [](auto *, NV_ENC_EVENT_PARAMS *params) {
        EXPECT_EQ(params->completionEvent, &driver);
        ++driver.unregistrations;
        return NV_ENC_SUCCESS;
      };
      nvenc->nvEncCreateBitstreamBuffer = [](auto *, NV_ENC_CREATE_BITSTREAM_BUFFER *) {
        return NV_ENC_ERR_GENERIC;
      };
    }

  protected:
    bool init_library() override {
      return false;
    }

    bool create_and_register_input_buffer() override {
      if (driver.dynamic) {
        return true;
      }
      ADD_FAILURE() << "Initialization should stop before registering an input buffer";
      return false;
    }
  };

  /**
   * @brief Platform encode device that forwards initialization to a fake NVENC driver.
   */
  class fake_encode_device_t: public platf::nvenc_encode_device_t {
  public:
    /**
     * @brief Configure the driver's requested VBV buffer increase.
     * @param vbv_increase Percentage increase over a one-frame buffer.
     */
    explicit fake_encode_device_t(int vbv_increase) {
      config.vbv_percentage_increase = vbv_increase;
    }

    bool init_encoder(const video::config_t &client_config, const video::sunshine_colorspace_t &encoder_colorspace) override {
      return encoder.create_encoder(config, client_config, encoder_colorspace, platf::pix_fmt_e::nv12);
    }

    int convert(platf::img_t &) override {
      ADD_FAILURE() << "The test driver stops before encoding frames";
      return -1;
    }

  private:
    fake_session_encoder_t encoder {false, true};  ///< Native SDK setup under test.
    ::nvenc::nvenc_config config;  ///< Encoder options passed to the SDK setup.
  };

  /**
   * @brief Device type and session-open status exercised by the fake driver.
   */
  struct NvencNativeHandleTest: testing::TestWithParam<std::tuple<bool, NVENCSTATUS>> {};

  /**
   * @brief Native encoder exposing its typed completion event for lifetime checks.
   */
  class completion_event_encoder_t: public nvenc_d3d11 {
  public:
    completion_event_encoder_t():
        nvenc_d3d11(NV_ENC_DEVICE_TYPE_DIRECTX, {}) {
    }

    ID3D11Texture2D *get_input_texture() override {
      return nullptr;
    }

    /**
     * @brief Borrow the event registered for asynchronous encoding.
     * @return Native completion event owned by this encoder.
     */
    completion_event_t *completion_event() const {
      return async_event_handle;
    }

  protected:
    bool create_and_register_input_buffer() override {
      return false;
    }
  };
}  // namespace

/**
 * @brief Check window boundaries, averaging and reset after an idle period.
 */
TEST(NvencStageTimesTest, AveragesCompletedFramesAndRestartsAfterAnIdleGap) {
  using namespace std::chrono_literals;
  nvenc::stage_times times;
  const nvenc::stage_times::clock::time_point t {};
  EXPECT_FALSE(times.record({t, t + 1ms, t + 3ms, t + 6ms}));
  auto result = times.record({t + 4988ms, t + 4991ms, t + 4995ms, t + 5s});
  ASSERT_TRUE(result);
  EXPECT_EQ(*result, (std::array<double, 3> {2, 3, 4}));
  EXPECT_FALSE(times.record({t + 20s, t + 20s, t + 20s, t + 20s}));
  result = times.record({t + 25s, t + 25s, t + 25s, t + 25s});
  ASSERT_TRUE(result);
  EXPECT_EQ(*result, (std::array<double, 3> {}));
}

/**
 * @brief Preset selection forwards every supported GUID and both boundary fallbacks to the driver.
 */
TEST(NvencPresetTest, PreservesGuidMappingsAndBoundaryFallbacks) {
  using namespace nvenc_1301;
  const std::array cases {
    std::pair {0, NV_ENC_PRESET_P1_GUID},
    std::pair {1, NV_ENC_PRESET_P1_GUID},
    std::pair {2, NV_ENC_PRESET_P2_GUID},
    std::pair {3, NV_ENC_PRESET_P3_GUID},
    std::pair {4, NV_ENC_PRESET_P4_GUID},
    std::pair {5, NV_ENC_PRESET_P5_GUID},
    std::pair {6, NV_ENC_PRESET_P6_GUID},
    std::pair {7, NV_ENC_PRESET_P7_GUID},
    std::pair {8, NV_ENC_PRESET_P7_GUID},
    std::pair {-1, NV_ENC_PRESET_P7_GUID},
    std::pair {std::numeric_limits<int>::max(), NV_ENC_PRESET_P7_GUID},
  };
  for (const auto &[number, expected] : cases) {
    driver = {};
    fake_session_encoder_t encoder {false, true};
    nvenc::nvenc_config config {};
    config.quality_preset = number;
    video::config_t client_config {};
    client_config.width = 64;
    client_config.height = 64;
    const auto colorspace = video::colorspace_from_client_config(client_config, false);
    EXPECT_FALSE(encoder.create_encoder(config, client_config, colorspace, platf::pix_fmt_e::nv12));
    EXPECT_EQ(driver.preset_queries, 1);
    EXPECT_EQ(std::memcmp(&driver.selected_preset, &expected, sizeof(GUID)), 0) << number;
    EXPECT_EQ(driver.destructions, 1);
  }
}

/**
 * @brief Verify the effective bitrate and VBV size submitted to the native driver.
 */
TEST(NvencRateControlTest, UsesTheHostBitrateCeilingForCbrAndVbv) {
  struct rate_control_test_case_t {
    int requested_bitrate;  ///< Client stream target in kbps.
    int max_bitrate;  ///< Host ceiling in kbps.
    int vbv_increase;  ///< Percentage increase of the one-frame VBV size.
    bool supports_custom_vbv;  ///< Whether the driver supports a custom VBV size.
    std::uint32_t expected_bitrate;  ///< Expected target in bits per second.
    std::uint32_t expected_vbv_size;  ///< Expected VBV size in bits.
  };

  const std::array cases {
    rate_control_test_case_t {12000, 6000, 0, true, 6000000, 100000},
    rate_control_test_case_t {12000, 6000, 25, true, 6000000, 125000},
    rate_control_test_case_t {12000, 6000, 25, false, 6000000, 0},
    rate_control_test_case_t {3000, 6000, 0, true, 3000000, 50000},
    rate_control_test_case_t {12000, 0, 0, true, 12000000, 200000},
  };
  for (const auto &test_case : cases) {
    SCOPED_TRACE(testing::Message() << "requested=" << test_case.requested_bitrate << " max=" << test_case.max_bitrate << " VBV increase=" << test_case.vbv_increase << " custom VBV=" << test_case.supports_custom_vbv);
    driver = {};
    driver.preset_status = NV_ENC_SUCCESS;
    driver.supports_custom_vbv = test_case.supports_custom_vbv;
    fake_encode_device_t encode_device {test_case.vbv_increase};

    video::config_t client_config {};
    client_config.width = 64;
    client_config.height = 64;
    client_config.framerate = 60;
    client_config.bitrate = test_case.requested_bitrate;
    encode_device.colorspace = video::colorspace_from_client_config(client_config, false);

    EXPECT_FALSE(video::init_nvenc_encoder(encode_device, client_config, test_case.max_bitrate));
    ASSERT_EQ(driver.initialization_attempts, 1);
    EXPECT_EQ(driver.rate_control.rateControlMode, NV_ENC_PARAMS_RC_CBR);
    EXPECT_EQ(driver.rate_control.averageBitRate, test_case.expected_bitrate);
    EXPECT_EQ(driver.rate_control.vbvBufferSize, test_case.expected_vbv_size);
    EXPECT_EQ(client_config.bitrate, test_case.requested_bitrate);
  }
}

/** @brief Check strip selection, recovery from layout rejection, and rate changes on the same session. */
TEST(NvencSplitTest, HonorsExplicitThreeWaySplittingWhenSupported) {
  using enum nvenc::nvenc_split_frame_encoding;
  const auto check = [](int codec, int engines, nvenc::nvenc_split_frame_encoding mode, NVENCSTATUS response, unsigned expected, int attempts) {
    SCOPED_TRACE(testing::Message() << "codec=" << codec << " engines=" << engines << " response=" << response);
    driver = {};
    driver.codec = codec == 2 ? NV_ENC_CODEC_AV1_GUID : codec == 1 ? NV_ENC_CODEC_HEVC_GUID :
                                                                     NV_ENC_CODEC_H264_GUID;
    driver.engines = engines;
    driver.dynamic = true;
    driver.preset_status = NV_ENC_SUCCESS;
    driver.split_status = response;
    fake_session_encoder_t encoder {false, true};
    nvenc::nvenc_config config {};
    config.split_frame_encoding = mode;
    config.quality_preset = 7;
    config.two_pass = nvenc::nvenc_two_pass::full_resolution;
    config.adaptive_quantization = true;
    video::config_t client {};
    client.width = 3392;
    client.height = 2400;
    client.framerate = 120;
    client.videoFormat = codec;
    client.slicesPerFrame = 1;
    client.bitrate = 33962;
    const bool created = encoder.create_encoder(config, client, video::colorspace_from_client_config(client, false), platf::pix_fmt_e::nv12);
    EXPECT_EQ(driver.initialization_attempts, attempts);
    EXPECT_EQ(driver.split, expected);
    EXPECT_EQ(driver.rate_control.averageBitRate, 33962000u);
    EXPECT_EQ(driver.rate_control.multiPass, NV_ENC_TWO_PASS_FULL_RESOLUTION);
    EXPECT_TRUE(driver.rate_control.enableAQ);
    EXPECT_EQ(std::memcmp(&driver.selected_preset, &NV_ENC_PRESET_P7_GUID, sizeof(GUID)), 0);
    EXPECT_EQ(created, response != NV_ENC_ERR_GENERIC);
    if (created) {
      encoder.set_rate_percent(80);
      EXPECT_EQ(driver.split, expected);
      EXPECT_EQ(driver.changes, 1);
      encoder.destroy_encoder();
    }
  };
  check(0, 3, force_three, NV_ENC_SUCCESS, NV_ENC_SPLIT_AUTO_MODE, 1);
  check(1, 1, force_three, NV_ENC_SUCCESS, NV_ENC_SPLIT_AUTO_MODE, 1);
  check(1, 2, force_three, NV_ENC_SUCCESS, NV_ENC_SPLIT_AUTO_FORCED_MODE, 1);
  check(1, 3, force_three, NV_ENC_SUCCESS, NV_ENC_SPLIT_THREE_FORCED_MODE, 1);
  check(2, 3, force_three, NV_ENC_SUCCESS, NV_ENC_SPLIT_THREE_FORCED_MODE, 1);
  check(2, 3, force_enabled, NV_ENC_SUCCESS, NV_ENC_SPLIT_AUTO_FORCED_MODE, 1);
  check(2, 3, disabled, NV_ENC_SUCCESS, NV_ENC_SPLIT_DISABLE_MODE, 1);
  check(2, 3, driver_decides, NV_ENC_SUCCESS, NV_ENC_SPLIT_AUTO_MODE, 1);
  check(2, 3, force_three, NV_ENC_ERR_UNSUPPORTED_PARAM, NV_ENC_SPLIT_AUTO_FORCED_MODE, 2);
  check(2, 3, force_three, NV_ENC_ERR_INVALID_PARAM, NV_ENC_SPLIT_AUTO_FORCED_MODE, 2);
  check(2, 3, force_three, NV_ENC_ERR_GENERIC, NV_ENC_SPLIT_THREE_FORCED_MODE, 1);
}

/** @brief Reconfigure relative to the original ceiling, with no IDR, duplicate calls or repeated driver failures. */
TEST(NvencRateControlTest, ChangesRateWithoutResetAndStopsOnFailure) {
  driver = {};
  driver.dynamic = true;
  driver.preset_status = NV_ENC_SUCCESS;
  fake_session_encoder_t encoder {false, true};
  video::config_t client {};
  client.width = client.height = 64;
  client.framerate = 60;
  client.bitrate = 30000;
  encoder.set_rate_percent(80);
  ASSERT_TRUE(encoder.create_encoder({}, client, video::colorspace_from_client_config(client, false), platf::pix_fmt_e::nv12));
  encoder.set_rate_percent(39);
  encoder.set_rate_percent(101);
  encoder.set_rate_percent(80);
  encoder.set_rate_percent(80);
  EXPECT_EQ(driver.changes, 1);
  EXPECT_EQ(driver.rate_control.averageBitRate, 24000000u);
  encoder.set_rate_percent(100);
  EXPECT_EQ(driver.rate_control.averageBitRate, 30000000u);
  driver.dynamic = false;
  encoder.set_rate_percent(40);
  encoder.set_rate_percent(50);
  EXPECT_EQ(driver.changes, 3);
  encoder.destroy_encoder();
}

/** @brief Drawing cadence does not raise bitrate or VBV or interfere with a rate reduction. */
TEST(NvencRateControlTest, DrawingSlotKeepsBitCeilingsAndRestoresNominalTiming) {
  driver = {};
  driver.dynamic = driver.supports_custom_vbv = true;
  driver.preset_status = NV_ENC_SUCCESS;
  driver.codec = NV_ENC_CODEC_AV1_GUID;
  fake_session_encoder_t encoder {false, true};
  video::config_t client {};
  client.width = client.height = 128;
  client.framerate = 120;
  client.videoFormat = 2;
  client.bitrate = 30000;
  EXPECT_FALSE(encoder.set_mixed_cadence(true));
  ASSERT_TRUE(encoder.create_encoder({}, client, video::colorspace_from_client_config(client, false), platf::pix_fmt_e::nv12));
  ASSERT_TRUE(encoder.set_mixed_cadence(true));
  ASSERT_TRUE(encoder.set_mixed_cadence(true));
  EXPECT_EQ(driver.changes, 1);
  EXPECT_EQ(driver.fps, 105u);
  EXPECT_EQ(driver.rate_control.averageBitRate, 30000000u);
  EXPECT_EQ(driver.rate_control.vbvBufferSize, 250000u);
  ASSERT_TRUE(encoder.set_mixed_cadence(false));
  EXPECT_EQ(driver.fps, 120u);
  ASSERT_TRUE(encoder.set_mixed_cadence(true));
  encoder.set_rate_percent(80);
  EXPECT_EQ(driver.fps, 120u);
  EXPECT_EQ(driver.rate_control.averageBitRate, 24000000u);
  EXPECT_FALSE(encoder.set_mixed_cadence(true));
  encoder.set_rate_percent(100);
  driver.dynamic = false;
  EXPECT_FALSE(encoder.set_mixed_cadence(true));
  driver.dynamic = true;
  EXPECT_FALSE(encoder.set_mixed_cadence(true));
  encoder.set_rate_percent(60);
  EXPECT_EQ(driver.rate_control.averageBitRate, 18000000u);
  encoder.destroy_encoder();
}

/** @brief Early probe rejection, synchronous fallback, and an async retry release only registered events. */
TEST(NvencCompletionEventTest, UnregistersOnlyAfterRegistrationOnTheCurrentSession) {
  driver = {};
  driver.preset_status = NV_ENC_SUCCESS;
  fake_session_encoder_t encoder {false, true};
  encoder.enable_test_event();
  nvenc::nvenc_config config {};
  video::config_t client {};
  client.width = client.height = 64;
  client.framerate = 60;
  const auto colorspace = video::colorspace_from_client_config(client, false);
  EXPECT_FALSE(encoder.create_encoder(config, client, colorspace, platf::pix_fmt_e::yuv444p16));
  EXPECT_EQ(driver.unregistrations, 0);
  EXPECT_FALSE(encoder.create_encoder(config, client, colorspace, platf::pix_fmt_e::nv12));
  EXPECT_EQ(driver.unregistrations, 0);
  driver.async_supported = true;
  driver.registration_status = NV_ENC_ERR_GENERIC;
  EXPECT_FALSE(encoder.create_encoder(config, client, colorspace, platf::pix_fmt_e::nv12));
  EXPECT_EQ(driver.registrations, 1);
  EXPECT_EQ(driver.unregistrations, 0);
  driver.registration_status = NV_ENC_SUCCESS;
  EXPECT_FALSE(encoder.create_encoder(config, client, colorspace, platf::pix_fmt_e::nv12));
  encoder.destroy_encoder();
  EXPECT_EQ(driver.registrations, 2);
  EXPECT_EQ(driver.unregistrations, 1);
}

TEST(NvencCompletionEventTest, TypedEventCanBeSignaledAndIsClosedWithTheEncoder) {
  nvenc_1301::completion_event_t *event = nullptr;
  {
    completion_event_encoder_t encoder;
    event = encoder.completion_event();
    ASSERT_NE(event, nullptr);
    EXPECT_EQ(WaitForSingleObject(event, 0), WAIT_TIMEOUT);
    ASSERT_TRUE(SetEvent(event));
    EXPECT_EQ(WaitForSingleObject(event, 0), WAIT_OBJECT_0);
  }
  EXPECT_EQ(WaitForSingleObject(event, 0), WAIT_FAILED);
  EXPECT_EQ(GetLastError(), ERROR_INVALID_HANDLE);
}

TEST_P(NvencNativeHandleTest, PreservesNativeDeviceAndReleasesReturnedSessionOnFailure) {
  const auto &[cuda, status] = GetParam();
  driver = {};
  driver.open_status = status;
  fake_session_encoder_t encoder {cuda};
  video::config_t client_config {};
  client_config.width = 64;
  client_config.height = 64;
  const auto colorspace = video::colorspace_from_client_config(client_config, false);
  EXPECT_FALSE(encoder.create_encoder({}, client_config, colorspace, platf::pix_fmt_e::nv12));
  EXPECT_EQ(driver.opened_device, 0x1234U);
  EXPECT_EQ(driver.opens, 1);
  EXPECT_EQ(driver.destructions, 1);
}

INSTANTIATE_TEST_SUITE_P(
  DeviceTypesAndOpenStatuses,
  NvencNativeHandleTest,
  testing::Combine(testing::Bool(), testing::Values(NV_ENC_SUCCESS, NV_ENC_ERR_GENERIC))
);

TEST(NvencFormatMappingTest, MapsSupportedFormatsAndRejectsUnsupportedOnes) {
  using enum platf::pix_fmt_e;
  using enum nvenc_1301::NV_ENC_BUFFER_FORMAT;
  const std::array cases {
    std::pair {nv12, NV_ENC_BUFFER_FORMAT_NV12},
    std::pair {p010, NV_ENC_BUFFER_FORMAT_YUV420_10BIT},
    std::pair {ayuv, NV_ENC_BUFFER_FORMAT_AYUV},
    std::pair {yuv444p, NV_ENC_BUFFER_FORMAT_YUV444},
    std::pair {yuv444p16, NV_ENC_BUFFER_FORMAT_YUV444_10BIT},
    std::pair {unknown, NV_ENC_BUFFER_FORMAT_UNDEFINED},
    std::pair {y410, NV_ENC_BUFFER_FORMAT_UNDEFINED},
    std::pair {yuv420p, NV_ENC_BUFFER_FORMAT_UNDEFINED},
    std::pair {yuv420p10, NV_ENC_BUFFER_FORMAT_UNDEFINED},
  };
  for (const auto &[format, expected] : cases) {
    EXPECT_EQ(nvenc_1301::nvenc_format_from_sunshine_format(format), expected) << std::to_underlying(format);
  }
}
#endif
