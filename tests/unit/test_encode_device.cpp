/**
 * @file tests/unit/test_encode_device.cpp
 * @brief Tests for typed AVCodec hardware device initialization.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <array>
#include <memory>
#include <optional>
#include <type_traits>

// local includes
#include <src/audio.h>
#include <src/video.h>

namespace video {
  /** @brief Internal encoder selection path shared by probes and live sessions. */
  std::unique_ptr<platf::encode_device_t> make_encode_device(platf::display_t &display, const encoder_t &encoder, const config_t &config, hdr_info_raw_t *hdr);
  util::Either<avcodec_buffer_t, int> vaapi_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device);
#ifdef SUNSHINE_BUILD_VULKAN
  util::Either<avcodec_buffer_t, int> vulkan_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device);
#endif
}  // namespace video

namespace {
  /**
   * @brief Fake backend that records initialization and supplies an FFmpeg buffer.
   */
  struct tracked_encode_device_t: platf::avcodec_encode_device_t {
    int calls = 0;  ///< Number of backend initialization calls.
    int status = 0;  ///< Status returned by the fake backend.
    AVBufferRef *created_buffer = nullptr;  ///< Non-owning identity of the buffer returned to FFmpeg.

    tracked_encode_device_t() {
      hardware = true;
      init_hw_device = &initialize;
    }

    /**
     * @brief Initialize a tracked hardware buffer or return the configured error.
     * @param device Fake encode device whose invocation is recorded.
     * @param buffer Receives the hardware buffer on success.
     * @return Configured failure status or zero on success.
     */
    static int initialize(platf::avcodec_encode_device_t *device, AVBufferRef **buffer) {
      auto *tracked = static_cast<tracked_encode_device_t *>(device);
      ++tracked->calls;
      if (tracked->status) {
        return tracked->status;
      }
      tracked->created_buffer = av_buffer_alloc(1);
      *buffer = tracked->created_buffer;
      return *buffer ? 0 : AVERROR(ENOMEM);
    }
  };

  /** @brief A controllable HDR desktop with no system display, renderer or encoder access. */
  struct color_display_t: platf::display_t {
    bool pq = true;  ///< Observed output colorspace.
    bool metadata_available = true;  ///< The output may disappear between color and metadata queries.
    unsigned queries {};  ///< Probes and SDR streams must not publish HDR metadata.

    /** @brief Initialize a native-resolution test display. */
    color_display_t() {
      width = 3392;
      height = 2400;
    }

    /** @brief Provide only the output color state. */
    bool is_hdr() override {
      return pq;
    }

    /** @brief Supply a distinguishable peak luminance for the client. */
    bool get_hdr_metadata(SS_HDR_METADATA &metadata) override {
      ++queries;
      metadata.maxDisplayLuminance = 1000;
      return metadata_available;
    }

    /** @brief Return an inactive encoder without creating hardware resources. */
    std::unique_ptr<platf::avcodec_encode_device_t> make_avcodec_encode_device(platf::pix_fmt_e) override {
      return std::make_unique<platf::avcodec_encode_device_t>();
    }

    /** @brief This fixture never starts capture. */
    platf::capture_e capture(const push_captured_image_cb_t &, const pull_free_image_cb_t &, bool *) override {
      return platf::capture_e::capture_error;
    }

    /** @brief This fixture allocates no images. */
    std::shared_ptr<platf::img_t> alloc_img() override {
      return {};
    }

    /** @brief This fixture has no dummy image. */
    int dummy_img(platf::img_t *) override {
      return -1;
    }
  };

  /**
   * @brief Supported hardware initialization entry points under test.
   */
  using initializer_t = util::Either<video::avcodec_buffer_t, int> (*)(platf::avcodec_encode_device_t *);

  /**
   * @brief Hardware initialization entry points available in this build.
   */
  constexpr std::array hardware_initializers {
    &video::vaapi_init_avcodec_hardware_input_buffer,
#ifdef SUNSHINE_BUILD_VULKAN
    &video::vulkan_init_avcodec_hardware_input_buffer,
#endif
  };

  /**
   * @brief Exercise the same typed backend contract for each hardware entry point.
   */
  struct EncodeDeviceInitializationTest: testing::TestWithParam<initializer_t> {};
}  // namespace

static_assert(std::is_same_v<audio::packet_t::first_type, stream::session_t *>);
static_assert(std::is_same_v<decltype(video::packet_raw_t::channel_data), stream::session_t *>);

/** @brief Verify both 10-bit codecs, SDR fallback and ordinary behavior through the live color selection path. */
TEST(EncodeDeviceStateTest, SuperScreenRequiresVerifiedPqAndMetadataOnEachEncoderCreation) {
  for (int codec : {1, 2}) {
    color_display_t display;
    video::config_t config {.width = 3392, .height = 2400, .framerate = 120, .encoderCscMode = 2, .videoFormat = codec, .dynamicRange = 1};
    display.super_screen_hdr = true;
    EXPECT_FALSE(display.can_reuse_for_probe());
    ASSERT_TRUE(video::make_encode_device(display, video::software, config, nullptr));
    EXPECT_EQ(display.queries, 0U);
    const auto check = [&](bool expect_pq, bool notify) {
      video::hdr_info_raw_t hdr(false);
      auto device = video::make_encode_device(display, video::software, config, &hdr);
      ASSERT_NE(device, nullptr);
      EXPECT_EQ(device->colorspace.colorspace, expect_pq ? video::colorspace_e::bt2020 : video::colorspace_e::rec709);
      EXPECT_EQ(device->colorspace.bit_depth, config.dynamicRange ? 10U : 8U);
      EXPECT_EQ(hdr.enabled, notify);
      if (hdr.enabled) {
        EXPECT_EQ(hdr.metadata.maxDisplayLuminance, 1000);
      }
    };
    check(true, true);
    display.pq = false;
    check(false, false);
    display.pq = true;
    display.super_screen_hdr = false;
    check(false, false);
    EXPECT_EQ(display.queries, 1U);
    display.super_screen_hdr = true;
    display.metadata_available = false;
    check(false, false);
    display.super_screen_hdr.reset();
    check(true, false);
    display.metadata_available = true;
    check(true, true);
    config.dynamicRange = 0;
    check(false, false);
    EXPECT_EQ(display.queries, 4U);
  }
}

TEST(EncodeDeviceStateTest, SoftwareDeviceDoesNotAdvertiseHardwareResources) {
  platf::avcodec_encode_device_t device;
  EXPECT_FALSE(device.hardware);
  EXPECT_EQ(device.init_hw_device, nullptr);
#ifdef _WIN32
  EXPECT_EQ(device.d3d11_device, nullptr);
#endif
}

TEST_P(EncodeDeviceInitializationTest, UsesBackendBufferWithoutOpeningAnotherDevice) {
  tracked_encode_device_t device;
  auto result = GetParam()(&device);
  ASSERT_TRUE(result.has_left());
  ASSERT_NE(result.left().get(), nullptr);
  EXPECT_EQ(result.left().get(), device.created_buffer);
  EXPECT_EQ(device.calls, 1);
}

TEST_P(EncodeDeviceInitializationTest, PropagatesBackendFailureWithoutUsingFallback) {
  tracked_encode_device_t device;
  device.status = AVERROR(EINVAL);
  auto result = GetParam()(&device);
  ASSERT_FALSE(result.has_left());
  EXPECT_EQ(result.right(), -1);
  EXPECT_EQ(device.created_buffer, nullptr);
  EXPECT_EQ(device.calls, 1);
}

INSTANTIATE_TEST_SUITE_P(
  HardwareBackends,
  EncodeDeviceInitializationTest,
  testing::ValuesIn(hardware_initializers)
);
