/**
 * @file tests/unit/platform/windows/test_display_vram.cpp
 * @brief Tests for Windows capture formats, white-level lookup, shader selection, and cursor masks.
 */

// test includes
#include "../../../tests_common.h"

#ifdef _WIN32
  // standard includes
  #include <algorithm>
  #include <array>
  #include <bit>
  #include <cstdint>
  #include <cstring>
  #include <tuple>

  // local includes
  #include <src/platform/windows/display.h>

using platf::dxgi::cursor_blend_e;
using platf::dxgi::make_cursor_image;

namespace {
  /** @brief Verify probe reuse eligibility without acquiring a desktop frame or modifying a monitor. */
  TEST(SuperScreenProbe, RequiresCurrentDeviceAndMatchingColorOnTheExclusiveDesktop) {
    namespace dxgi = platf::dxgi;
    dxgi::display_ddup_vram_t display;
    EXPECT_FALSE(display.can_reuse_for_probe());
    display.super_screen_hdr = false;
    EXPECT_FALSE(display.can_reuse_for_probe());
    ASSERT_EQ(CreateDXGIFactory1(IID_IDXGIFactory1, reinterpret_cast<void **>(&display.factory)), S_OK);
    EXPECT_FALSE(display.can_reuse_for_probe());
    ASSERT_EQ(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &display.device, nullptr, &display.device_ctx), S_OK);
    EXPECT_FALSE(display.can_reuse_for_probe());
    for (UINT i = 0; !display.output; ++i) {
      dxgi::adapter_t adapter;
      if (display.factory->EnumAdapters1(i, &adapter) != S_OK) {
        break;
      }
      adapter->EnumOutputs(0, &display.output);
    }
    if (display.output) {
      const bool pq = display.is_hdr();
      display.super_screen_hdr = !pq;
      EXPECT_FALSE(display.can_reuse_for_probe());
      display.super_screen_hdr = pq;
      EXPECT_TRUE(display.can_reuse_for_probe());
      display.super_screen_hdr.reset();
      EXPECT_FALSE(display.can_reuse_for_probe());
    }
  }

  /** @brief Restore both clipped cursor passes on SDR and FP16 textures using real D3D11 copy operations. */
  TEST(WindowsCursorTest, PartialRestoreMatchesFullCopyForUnchangedDesktop) {
    namespace dxgi = platf::dxgi;
    dxgi::device_t device;
    dxgi::device_ctx_t context;
    ASSERT_EQ(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context), S_OK);
    const auto box = dxgi::cursor_bounds({-1, 1, 4, 2}, {1, 2, 3, 5}, 8, 4);
    EXPECT_EQ(box.left, 0u);
    EXPECT_EQ(box.right, 4u);
    EXPECT_EQ(box.top, 1u);
    EXPECT_EQ(box.bottom, 4u);
    for (auto format : {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT}) {
      const UINT stride = format == DXGI_FORMAT_B8G8R8A8_UNORM ? 4 : 8;
      const UINT pitch = 8 * stride;
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = 8;
      desc.Height = 4;
      desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
      desc.Format = format;
      std::array<uint8_t, 256> pixels {};
      for (size_t i = 0; i < pixels.size(); ++i) {
        pixels[i] = static_cast<uint8_t>(i);
      }
      D3D11_SUBRESOURCE_DATA data {pixels.data(), pitch, 0};
      dxgi::texture2d_t clean, target, staging;
      ASSERT_EQ(device->CreateTexture2D(&desc, &data, &clean), S_OK);
      ASSERT_EQ(device->CreateTexture2D(&desc, nullptr, &target), S_OK);
      desc.Usage = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ASSERT_EQ(device->CreateTexture2D(&desc, nullptr, &staging), S_OK);
      dxgi::restore_cursor_background(context.get(), target.get(), clean.get(), false, {});
      std::array<uint8_t, 256> overwritten {};
      context->UpdateSubresource(target.get(), 0, &box, overwritten.data(), pitch, 0);
      dxgi::restore_cursor_background(context.get(), target.get(), clean.get(), true, box);
      dxgi::restore_cursor_background(context.get(), target.get(), clean.get(), true, dxgi::cursor_bounds({}, {}, 8, 4));
      context->CopyResource(staging.get(), target.get());
      D3D11_MAPPED_SUBRESOURCE read {};
      ASSERT_EQ(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &read), S_OK);
      for (UINT y = 0; y < 4; ++y) {
        EXPECT_EQ(std::memcmp(static_cast<const uint8_t *>(read.pData) + y * read.RowPitch, pixels.data() + y * pitch, pitch), 0);
      }
      context->Unmap(staging.get(), 0);
    }
  }

  /**
   * @brief Simulate two CCD sources with independent target white levels and configurable query failures.
   */
  struct white_display_api_t {
    static inline thread_local white_display_api_t *active;  ///< State used by WINAPI callbacks on the calling thread.

    LONG size_status = ERROR_SUCCESS;  ///< Result of sizing the topology buffers.
    LONG query_status = ERROR_SUCCESS;  ///< Result after any transient topology changes.
    LONG white_status = ERROR_SUCCESS;  ///< Result of reading the selected display's white level.
    ULONG white_level = 3750;  ///< Selected display's white level in thousandths of 80 nits.
    unsigned changes = 0;  ///< Number of queries that fail because the topology changed.
    unsigned size_calls = 0;  ///< Number of buffer size requests.
    unsigned query_calls = 0;  ///< Number of path queries.
    unsigned white_calls = 0;  ///< Number of target white level requests.

    /** @brief Attach the fake state to callbacks for this test thread. */
    white_display_api_t() {
      active = this;
    }

    /** @brief Detach the fake state before it goes out of scope. */
    ~white_display_api_t() {
      active = nullptr;
    }

    /** @brief Report buffer sizes and verify that the query requests active paths. */
    static LONG WINAPI sizes(UINT32 flags, UINT32 *paths, UINT32 *modes) {
      EXPECT_EQ(flags, QDC_ONLY_ACTIVE_PATHS);
      ++active->size_calls;
      *paths = 3;
      *modes = 2;
      return active->size_status;
    }

    /** @brief Supply two paths in priority order, with different source and target identifiers. */
    static LONG WINAPI query(UINT32 flags, UINT32 *count, DISPLAYCONFIG_PATH_INFO *paths, UINT32 *mode_count, DISPLAYCONFIG_MODE_INFO *, DISPLAYCONFIG_TOPOLOGY_ID *) {
      EXPECT_EQ(flags, QDC_ONLY_ACTIVE_PATHS);
      ++active->query_calls;
      if (active->query_calls <= active->changes) {
        return ERROR_INSUFFICIENT_BUFFER;
      }
      for (UINT32 i = 0; i < 2; ++i) {
        paths[i].sourceInfo.id = 10 + i;
        paths[i].sourceInfo.adapterId.LowPart = 40;
        paths[i].targetInfo.id = 20 + i;
        paths[i].targetInfo.adapterId.LowPart = 50 + i;
      }
      *count = 2;
      *mode_count = 0;
      return active->query_status;
    }

    /** @brief Return the source's GDI name or the matched target's white level. */
    static LONG WINAPI info(DISPLAYCONFIG_DEVICE_INFO_HEADER *header) {
      if (header->type == DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME) {
        EXPECT_EQ(header->adapterId.LowPart, 40U);
        if (header->id != 10 && header->id != 11) {
          return ERROR_NOT_FOUND;
        }
        auto &source = *reinterpret_cast<DISPLAYCONFIG_SOURCE_DEVICE_NAME *>(header);
        std::ranges::copy(header->id == 10 ? std::wstring_view(L"DISPLAY1") : std::wstring_view(L"DISPLAY2"), source.viewGdiDeviceName);
        return ERROR_SUCCESS;
      }
      EXPECT_EQ(header->type, DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL);
      EXPECT_EQ(header->id, 21U);
      EXPECT_EQ(header->adapterId.LowPart, 51U);
      ++active->white_calls;
      auto &white = *reinterpret_cast<DISPLAYCONFIG_SDR_WHITE_LEVEL *>(header);
      white.SDRWhiteLevel = active->white_level;
      return active->white_status;
    }

    /** @brief Return the callbacks used by the production CCD query. */
    static platf::dxgi::sdr_white_display_api_t api() {
      return {sizes, query, info};
    }
  };
}  // namespace

TEST(WindowsSdrWhiteTest, ReadsWhiteLevelFromTheTargetOfTheMatchingGdiSource) {
  white_display_api_t display;
  display.changes = 1;
  EXPECT_FLOAT_EQ(platf::dxgi::query_sdr_white_scrgb(L"DISPLAY2", display.api()), 3.75f);
  EXPECT_EQ(display.size_calls, 2U);
  EXPECT_EQ(display.query_calls, 2U);
  EXPECT_EQ(display.white_calls, 1U);

  EXPECT_FLOAT_EQ(platf::dxgi::query_sdr_white_scrgb(L"DISPLAY3", display.api()), 2.5f);
  EXPECT_EQ(display.white_calls, 1U);
}

TEST(WindowsSdrWhiteTest, FallsBackWhenWindowsReportsZeroOrAQueryFails) {
  white_display_api_t display;
  display.white_level = 0;
  EXPECT_FLOAT_EQ(platf::dxgi::query_sdr_white_scrgb(L"DISPLAY2", display.api()), 2.5f);
  display.white_level = 3750;
  display.white_status = ERROR_ACCESS_DENIED;
  EXPECT_FLOAT_EQ(platf::dxgi::query_sdr_white_scrgb(L"DISPLAY2", display.api()), 2.5f);

  display.query_status = ERROR_ACCESS_DENIED;
  EXPECT_FLOAT_EQ(platf::dxgi::query_sdr_white_scrgb(L"DISPLAY2", display.api()), 2.5f);
  display.size_status = ERROR_ACCESS_DENIED;
  EXPECT_FLOAT_EQ(platf::dxgi::query_sdr_white_scrgb(L"DISPLAY2", display.api()), 2.5f);
  EXPECT_FLOAT_EQ(platf::dxgi::query_sdr_white_scrgb({}, display.api()), 2.5f);
  EXPECT_EQ(display.white_calls, 2U);
  EXPECT_EQ(display.size_calls, 4U);
  EXPECT_EQ(display.query_calls, 3U);
}

TEST(WindowsSdrWhiteTest, StopsRetryingWhenTheTopologyKeepsChanging) {
  white_display_api_t display;
  display.changes = 20;
  EXPECT_FLOAT_EQ(platf::dxgi::query_sdr_white_scrgb(L"DISPLAY2", display.api()), 2.5f);
  EXPECT_EQ(display.size_calls, 8U);
  EXPECT_EQ(display.query_calls, 8U);
  EXPECT_EQ(display.white_calls, 0U);
}

TEST(WindowsWgcFormatTest, PreservesTheSdrRamFormatAndSelectsFp16ForHighDepthOrGpuHdrCapture) {
  using platf::dxgi::select_wgc_capture_format;
  EXPECT_EQ(select_wgc_capture_format(false, false), DXGI_FORMAT_B8G8R8A8_UNORM);
  EXPECT_EQ(select_wgc_capture_format(true, false), DXGI_FORMAT_R16G16B16A16_FLOAT);
  EXPECT_EQ(select_wgc_capture_format(false, true), DXGI_FORMAT_R16G16B16A16_FLOAT);
  EXPECT_EQ(select_wgc_capture_format(true, true), DXGI_FORMAT_R16G16B16A16_FLOAT);
}

/** @brief A color cursor retains its alpha channel and needs no inversion texture. */
TEST(WindowsCursorTest, CopiesOnlyTheAlphaPassForColorPointers) {
  util::buffer_t<std::uint8_t> input {4, 0x7f};
  DXGI_OUTDUPL_POINTER_SHAPE_INFO shape {.Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR, .Width = 1, .Height = 1, .Pitch = 4};
  const auto image = make_cursor_image(input, shape, cursor_blend_e::alpha);
  EXPECT_TRUE(std::ranges::equal(image, input));
  EXPECT_NE(image.begin(), input.begin());
  EXPECT_EQ(make_cursor_image(input, shape, cursor_blend_e::invert).size(), 0U);
  shape.Type = 0;
  EXPECT_EQ(make_cursor_image(input, shape, cursor_blend_e::alpha).size(), 0U);
}

TEST(WindowsCursorTest, DecodesEveryMonochromeMaskCombinationAcrossByteBoundaries) {
  // Each pair of AND/XOR bits selects black, white, transparent, or inverted.
  util::buffer_t<std::uint8_t> masks {4};
  masks[0] = 0x33;
  masks[1] = 0x33;
  masks[2] = 0x55;
  masks[3] = 0x55;
  const DXGI_OUTDUPL_POINTER_SHAPE_INFO shape {
    .Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME,
    .Width = 16,
    .Height = 2,
    .Pitch = 2,
  };
  const auto alpha = make_cursor_image(masks, shape, cursor_blend_e::alpha);
  const auto xor_image = make_cursor_image(masks, shape, cursor_blend_e::invert);
  ASSERT_EQ(alpha.size(), 16U * sizeof(std::uint32_t));
  ASSERT_EQ(xor_image.size(), alpha.size());
  const std::array<std::uint32_t, 4> expected_alpha {0xFF000000, 0xFFFFFFFF, 0, 0};
  const std::array<std::uint32_t, 4> expected_xor {0, 0, 0, 0xFFFFFFFF};
  for (std::size_t pixel = 0; pixel < 16; ++pixel) {
    std::array<std::uint8_t, 4> alpha_bytes;
    std::array<std::uint8_t, 4> xor_bytes;
    std::copy_n(alpha.begin() + pixel * 4, 4, alpha_bytes.begin());
    std::copy_n(xor_image.begin() + pixel * 4, 4, xor_bytes.begin());
    EXPECT_EQ(std::bit_cast<std::uint32_t>(alpha_bytes), expected_alpha[pixel % 4]);
    EXPECT_EQ(std::bit_cast<std::uint32_t>(xor_bytes), expected_xor[pixel % 4]);
  }
}

TEST(WindowsCursorTest, StopsAtTheLastPixelInAPartialMaskByte) {
  util::buffer_t<std::uint8_t> masks {2};
  masks[0] = 0xFF;
  masks[1] = 0xFF;
  const DXGI_OUTDUPL_POINTER_SHAPE_INFO shape {
    .Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME,
    .Width = 3,
    .Height = 2,
    .Pitch = 1,
  };
  const auto alpha = make_cursor_image(masks, shape, cursor_blend_e::alpha);
  const auto xor_image = make_cursor_image(masks, shape, cursor_blend_e::invert);
  EXPECT_EQ(alpha.size(), 12U);
  EXPECT_EQ(xor_image.size(), 12U);
  EXPECT_TRUE(std::all_of(alpha.begin(), alpha.end(), [](auto byte) {
    return byte == 0;
  }));
  EXPECT_TRUE(std::all_of(xor_image.begin(), xor_image.end(), [](auto byte) {
    return byte == 0xFF;
  }));
}

TEST(WindowsCursorTest, ProcessesEveryMaskedColorPixelAndPreservesTheInput) {
  const std::array<std::uint32_t, 3> pixels {0xFF112233, 0x00123456, 0x7F445566};
  const auto bytes = std::bit_cast<std::array<std::uint8_t, 12>>(pixels);
  util::buffer_t<std::uint8_t> input {bytes.size()};
  std::ranges::copy(bytes, input.begin());
  const DXGI_OUTDUPL_POINTER_SHAPE_INFO shape {
    .Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR,
    .Width = 3,
    .Height = 1,
    .Pitch = 12,
  };

  const auto alpha = make_cursor_image(input, shape, cursor_blend_e::alpha);
  const auto xor_image = make_cursor_image(input, shape, cursor_blend_e::invert);
  const std::array<std::uint32_t, 3> expected_alpha {0, 0xFF123456, 0x7F445566};
  const std::array<std::uint32_t, 3> expected_xor {0xFF112233, 0, 0x7F445566};
  EXPECT_TRUE((std::ranges::equal(alpha, std::bit_cast<std::array<std::uint8_t, 12>>(expected_alpha))));
  EXPECT_TRUE((std::ranges::equal(xor_image, std::bit_cast<std::array<std::uint8_t, 12>>(expected_xor))));
  EXPECT_TRUE(std::ranges::equal(input, bytes));
}

using platf::dxgi::fp16_transfer_e;
using platf::dxgi::select_fp16_transfer;

/**
 * @brief Encoder output format, display and stream HDR states, option state, and expected FP16 transfer.
 */
using Fp16TransferParam = std::tuple<DXGI_FORMAT, bool, bool, bool, fp16_transfer_e>;

/**
 * @brief Parameterized coverage for every output format with HDR and the opt-in option toggled.
 */
struct Fp16TransferTest: testing::TestWithParam<Fp16TransferParam> {};

TEST_P(Fp16TransferTest, SelectsExpectedTransfer) {
  const auto &[format, display_hdr, stream_hdr, gamma_encoded_sdr, expected] = GetParam();

  EXPECT_EQ(expected, select_fp16_transfer(format, display_hdr, stream_hdr, gamma_encoded_sdr));
}

INSTANTIATE_TEST_SUITE_P(
  LinearSdrByDefault,
  Fp16TransferTest,
  testing::Values(
    Fp16TransferParam {DXGI_FORMAT_NV12, false, false, false, fp16_transfer_e::linear},
    Fp16TransferParam {DXGI_FORMAT_P010, false, false, false, fp16_transfer_e::linear},
    Fp16TransferParam {DXGI_FORMAT_R16_UINT, false, false, false, fp16_transfer_e::linear},
    Fp16TransferParam {DXGI_FORMAT_AYUV, false, false, false, fp16_transfer_e::linear},
    Fp16TransferParam {DXGI_FORMAT_Y410, false, false, false, fp16_transfer_e::linear}
  )
);

INSTANTIATE_TEST_SUITE_P(
  GammaEncodedSdrWhenEnabled,
  Fp16TransferTest,
  testing::Values(
    Fp16TransferParam {DXGI_FORMAT_NV12, false, false, true, fp16_transfer_e::gamma_encoded},
    Fp16TransferParam {DXGI_FORMAT_P010, false, false, true, fp16_transfer_e::gamma_encoded},
    Fp16TransferParam {DXGI_FORMAT_R16_UINT, false, false, true, fp16_transfer_e::gamma_encoded},
    Fp16TransferParam {DXGI_FORMAT_AYUV, false, false, true, fp16_transfer_e::gamma_encoded},
    Fp16TransferParam {DXGI_FORMAT_Y410, false, false, true, fp16_transfer_e::gamma_encoded}
  )
);

INSTANTIATE_TEST_SUITE_P(
  PqStreamUnaffectedByGammaOverride,
  Fp16TransferTest,
  testing::Values(
    Fp16TransferParam {DXGI_FORMAT_NV12, true, true, false, fp16_transfer_e::linear},
    Fp16TransferParam {DXGI_FORMAT_NV12, true, true, true, fp16_transfer_e::linear},
    Fp16TransferParam {DXGI_FORMAT_P010, true, true, false, fp16_transfer_e::perceptual_quantizer},
    Fp16TransferParam {DXGI_FORMAT_P010, true, true, true, fp16_transfer_e::perceptual_quantizer},
    Fp16TransferParam {DXGI_FORMAT_R16_UINT, true, true, false, fp16_transfer_e::perceptual_quantizer},
    Fp16TransferParam {DXGI_FORMAT_R16_UINT, true, true, true, fp16_transfer_e::perceptual_quantizer},
    Fp16TransferParam {DXGI_FORMAT_AYUV, true, true, false, fp16_transfer_e::linear},
    Fp16TransferParam {DXGI_FORMAT_AYUV, true, true, true, fp16_transfer_e::linear},
    Fp16TransferParam {DXGI_FORMAT_Y410, true, true, false, fp16_transfer_e::perceptual_quantizer},
    Fp16TransferParam {DXGI_FORMAT_Y410, true, true, true, fp16_transfer_e::perceptual_quantizer}
  )
);
INSTANTIATE_TEST_SUITE_P(
  HdrToSdrAcrossFormats,
  Fp16TransferTest,
  testing::Values(
    Fp16TransferParam {DXGI_FORMAT_NV12, true, false, false, fp16_transfer_e::tone_mapped},
    Fp16TransferParam {DXGI_FORMAT_NV12, true, false, true, fp16_transfer_e::tone_mapped},
    Fp16TransferParam {DXGI_FORMAT_P010, true, false, false, fp16_transfer_e::tone_mapped},
    Fp16TransferParam {DXGI_FORMAT_P010, true, false, true, fp16_transfer_e::tone_mapped},
    Fp16TransferParam {DXGI_FORMAT_R16_UINT, true, false, false, fp16_transfer_e::tone_mapped},
    Fp16TransferParam {DXGI_FORMAT_R16_UINT, true, false, true, fp16_transfer_e::tone_mapped},
    Fp16TransferParam {DXGI_FORMAT_AYUV, true, false, false, fp16_transfer_e::tone_mapped},
    Fp16TransferParam {DXGI_FORMAT_AYUV, true, false, true, fp16_transfer_e::tone_mapped},
    Fp16TransferParam {DXGI_FORMAT_Y410, true, false, false, fp16_transfer_e::tone_mapped},
    Fp16TransferParam {DXGI_FORMAT_Y410, true, false, true, fp16_transfer_e::tone_mapped}
  )
);
#endif
