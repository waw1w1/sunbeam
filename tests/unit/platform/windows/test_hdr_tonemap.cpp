/**
 * @file tests/unit/platform/windows/test_hdr_tonemap.cpp
 * @brief Render Sunshine's Windows HDR-to-SDR shaders on D3D11 WARP and verify the encoded pixel values.
 */

// test includes
#include "../../../tests_common.h"

#ifdef _WIN32
  // standard includes
  #include <algorithm>
  #include <array>
  #include <cstdint>
  #include <cstring>
  #include <filesystem>
  #include <span>
  #include <vector>

  // lib includes
  #include <boost/endian/conversion.hpp>
  #include <d3dcompiler.h>
  #include <zlib.h>

  // local includes
  #include <src/crypto.h>
  #include <src/platform/windows/display.h>
  #include <src/platform/windows/frame_change.h>
  #include <src/video_colorspace.h>

  #ifdef SUNSHINE_SHADER_CACHE
namespace platf::dxgi {
  /** @brief Check all shipped shader source dependencies. */
  bool shader_cache_matches(const std::filesystem::path &root);
}  // namespace platf::dxgi

namespace {
    #include "sunshine_shaders.h"

  /** @brief Verify all embedded shaders, including six HDR variants, against release compilation. */
  TEST(WindowsHdrTonemapTest, PrecompiledShadersMatchTheRuntimeCompiler) {
    const std::filesystem::path root {SUNSHINE_SHADERS_DIR};
    ASSERT_TRUE(platf::dxgi::shader_cache_matches(root));
    EXPECT_FALSE(platf::dxgi::shader_cache_matches(root / "missing"));
    const auto verify = [&](const char *file, std::string_view mode, std::span<const unsigned char> expected) {
      const D3D_SHADER_MACRO defines[] {{"TONEMAP_HDR_TO_SDR", "1"}, {nullptr, nullptr}};
      const bool vertex = mode == "vertex";
      platf::dxgi::blob_t code;
      ASSERT_EQ(D3DCompileFromFile((root / file).c_str(), mode == "tone_mapped" ? defines : nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, mode == "compute" ? "main_cs" : vertex ? "main_vs" :
                                                                                                                                                                                 "main_ps",
                                   mode == "compute" ? "cs_5_0" : vertex ? "vs_5_0" :
                                                                           "ps_5_0",
                                   D3DCOMPILE_ENABLE_STRICTNESS,
                                   0,
                                   &code,
                                   nullptr),
                S_OK)
        << file;
      ASSERT_EQ(code->GetBufferSize(), expected.size()) << file;
      EXPECT_EQ(std::memcmp(code->GetBufferPointer(), expected.data(), expected.size()), 0) << file;
    };
    #define SHADER(name, file, mode) verify(#file ".hlsl", #mode, name##_bytes);
    #include "src/platform/windows/shaders.inc"
    #undef SHADER
  }
}  // namespace
  #endif

namespace {
  namespace dxgi = platf::dxgi;

  /** @brief Keep two distant edits independent, include filter neighbors and cover screen edges exactly. */
  TEST(WindowsFrameChange, ConversionRectsKeepDistantMotionSeparate) {
    dxgi::conversion_damage_t damage;
    std::array<std::uint32_t, dxgi::conversion_damage_t::bins * 4> bounds {};
    damage.collect(bounds.data(), 1280, 720);
    EXPECT_EQ(damage.count, 0u);
    bounds = {1280, 720, 320, 160, 960, 720, 480, 160, 16, 16, 1280, 720};
    damage.collect(bounds.data(), 1280, 720);
    ASSERT_EQ(damage.count, 2u);
    EXPECT_EQ(damage.regions[0].left, 0);
    EXPECT_EQ(damage.regions[0].right, 482);
    EXPECT_EQ(damage.regions[0].bottom, 162);
    EXPECT_EQ(damage.regions[1].left, 1262);
    EXPECT_EQ(damage.regions[1].top, 702);
    EXPECT_EQ(damage.regions[1].right, 1280);
    EXPECT_EQ(damage.regions[1].bottom, 720);
    bounds = {1280, 720, 1280, 720};
    damage.collect(bounds.data(), 1280, 720);
    EXPECT_EQ(damage.count, 0u);
  }

  /** @brief Scissoring must preserve all other samples, including the half-resolution UV plane. */
  TEST(WindowsFrameChange, PartialConversionTouchesOnlyTheRequestedLumaAndChromaTexels) {
    dxgi::device_t device;
    dxgi::device_ctx_t ctx;
    ASSERT_EQ(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &ctx), S_OK);
    constexpr char source[] =
      "float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1); }"
      "float ps() : SV_Target { return 1.0; }";
    dxgi::blob_t vs_code, ps_code;
    ASSERT_EQ(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vs_code, nullptr), S_OK);
    ASSERT_EQ(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &ps_code, nullptr), S_OK);
    dxgi::vs_t vs;
    dxgi::ps_t ps;
    ASSERT_EQ(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(), nullptr, &vs), S_OK);
    ASSERT_EQ(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(), nullptr, &ps), S_OK);
    ctx->VSSetShader(vs.get(), nullptr, 0);
    ctx->PSSetShader(ps.get(), nullptr, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D11_RASTERIZER_DESC state {};
    state.FillMode = D3D11_FILL_SOLID;
    state.CullMode = D3D11_CULL_NONE;
    state.DepthClipEnable = TRUE;
    state.ScissorEnable = TRUE;
    dxgi::raster_state_t clip;
    ASSERT_EQ(device->CreateRasterizerState(&state, &clip), S_OK);
    ctx->RSSetState(clip.get());
    dxgi::conversion_damage_t damage;
    damage.count = 2;
    damage.regions[0] = {0, 0, 8, 6};
    damage.regions[1] = {20, 14, 32, 24};
    for (unsigned factor : {1u, 2u}) {
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = 32 / factor;
      desc.Height = 24 / factor;
      desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
      desc.Format = DXGI_FORMAT_R8_UNORM;
      desc.BindFlags = D3D11_BIND_RENDER_TARGET;
      dxgi::texture2d_t target, result;
      dxgi::render_target_t rtv;
      ASSERT_EQ(device->CreateTexture2D(&desc, nullptr, &target), S_OK);
      ASSERT_EQ(device->CreateRenderTargetView(target.get(), nullptr, &rtv), S_OK);
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ASSERT_EQ(device->CreateTexture2D(&desc, nullptr, &result), S_OK);
      const float clear[4] {};
      ctx->ClearRenderTargetView(rtv.get(), clear);
      ctx->OMSetRenderTargets(1, &rtv, nullptr);
      const D3D11_VIEWPORT vp {0, 0, float(desc.Width), float(desc.Height), 0, 1};
      ctx->RSSetViewports(1, &vp);
      damage.draw(ctx.get(), factor == 2);
      ctx->OMSetRenderTargets(0, nullptr, nullptr);
      ctx->CopyResource(result.get(), target.get());
      D3D11_MAPPED_SUBRESOURCE map {};
      ASSERT_EQ(ctx->Map(result.get(), 0, D3D11_MAP_READ, 0, &map), S_OK);
      for (unsigned y = 0; y < desc.Height; ++y) {
        for (unsigned x = 0; x < desc.Width; ++x) {
          const bool changed = (x * factor < 8 && y * factor < 6) || (x * factor >= 20 && y * factor >= 14);
          EXPECT_EQ(static_cast<const std::uint8_t *>(map.pData)[y * map.RowPitch + x], changed ? 255 : 0);
        }
      }
      ctx->Unmap(result.get(), 0);
    }
  }

  /** @brief The real GPU comparison must preserve even a one-level change in the final partial group. */
  TEST(WindowsFrameChange, DetectsEveryVisibleDifferenceAndReprimesAfterMotion) {
    using enum video::change_e;
    dxgi::device_t device;
    dxgi::device_ctx_t context;
    ASSERT_EQ(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context), S_OK);
    dxgi::blob_t code;
    const auto path = std::filesystem::path {SUNSHINE_SHADERS_DIR} / "frame_change_cs.hlsl";
    ASSERT_EQ(D3DCompileFromFile(path.c_str(), nullptr, nullptr, "main_cs", "cs_5_0", 0, 0, &code, nullptr), S_OK);
    D3D11_TEXTURE2D_DESC desc {};
    desc.Width = 65;
    desc.Height = 33;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    dxgi::texture2d_t texture;
    dxgi::shader_res_t view;
    ASSERT_EQ(device->CreateTexture2D(&desc, nullptr, &texture), S_OK);
    ASSERT_EQ(device->CreateShaderResourceView(texture.get(), nullptr, &view), S_OK);
    std::vector<std::uint32_t> pixels(desc.Width * desc.Height, 0xFF101010);
    dxgi::frame_change_t detector;
    const auto check = [&]() {
      context->UpdateSubresource(texture.get(), 0, nullptr, pixels.data(), desc.Width * 4, 0);
      return detector.compare(device.get(), context.get(), code.get(), texture.get(), view.get());
    };
    EXPECT_EQ(check(), full);
    EXPECT_EQ(check(), unchanged);
    pixels.back() ^= 1;
    EXPECT_EQ(check(), local);
    EXPECT_EQ(check(), unchanged);
    pixels.back() ^= 0xFF000000;
    EXPECT_EQ(check(), unchanged);
    pixels.front() ^= 0x100;
    EXPECT_EQ(check(), local);
    std::fill(pixels.begin(), pixels.end(), 0xFF112233);
    EXPECT_EQ(check(), full);
    EXPECT_EQ(check(), unchanged);
    for (int i = 0; i < 4; ++i) {
      std::fill(pixels.begin(), pixels.end(), 0xFF010203 + i);
      EXPECT_EQ(check(), full);
    }
    for (int i = 0; i < 7; ++i) {
      pixels.front() ^= 1;
      EXPECT_EQ(check(), full);
    }
    EXPECT_EQ(check(), unchanged);
    pixels.front() ^= 1;
    EXPECT_EQ(check(), local);
    dxgi::frame_change_t unavailable;
    EXPECT_EQ(unavailable.compare(device.get(), context.get(), nullptr, texture.get(), view.get()), unknown);
    EXPECT_EQ(unavailable.compare(device.get(), context.get(), code.get(), texture.get(), view.get()), unknown);
  }

  /** @brief Exercise the production HDR comparison shader with synthetic, linear scRGB half-floats. */
  struct HdrLocalUpdates: BaseTest {
    using pixel = std::array<std::uint16_t, 4>;  ///< Four binary16 channels.
    using update_t = video::local_update_t;
    static constexpr unsigned width = 514, height = 258;  ///< Cross both 256-pixel cell boundaries.
    static constexpr pixel black {0, 0, 0, 0x3c00};  ///< The unmodified video reference.
    static constexpr pixel white {0x3c00, 0x3c00, 0x3c00, 0x3c00};  ///< 80 nits.
    static constexpr pixel bright {0x4a40, 0x4a40, 0x4a40, 0x3c00};  ///< 1000 nits.
    dxgi::device_t device;
    dxgi::device_ctx_t context;
    dxgi::blob_t count, patterns;
    dxgi::texture2d_t texture;
    dxgi::shader_res_t view;
    dxgi::frame_change_t detector;
    update_t update;
    std::vector<pixel> pixels = std::vector<pixel>(width * height, black);

    /** @brief Create a private WARP device without duplicating the desktop. */
    void SetUp() override {
      BaseTest::SetUp();
      ASSERT_EQ(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context), S_OK);
      const auto root = std::filesystem::path {SUNSHINE_SHADERS_DIR};
      ASSERT_EQ(D3DCompileFromFile((root / "frame_change_cs.hlsl").c_str(), nullptr, nullptr, "main_cs", "cs_5_0", 0, 0, &count, nullptr), S_OK);
      ASSERT_EQ(D3DCompileFromFile((root / "hdr_update_cs.hlsl").c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main_cs", "cs_5_0", 0, 0, &patterns, nullptr), S_OK);
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = width;
      desc.Height = height;
      desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
      desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      ASSERT_EQ(device->CreateTexture2D(&desc, nullptr, &texture), S_OK);
      ASSERT_EQ(device->CreateShaderResourceView(texture.get(), nullptr, &view), S_OK);
      update.patterns = update.adaptive = true;
      update.color = update_t::color_e::hdr;
      ASSERT_EQ(compare(update_t::mode_e::off), video::change_e::full);
    }

    /** @brief Upload the next image and read the same damage and packet data used in live capture. */
    video::change_e compare(update_t::mode_e mode) {
      context->UpdateSubresource(texture.get(), 0, nullptr, pixels.data(), width * sizeof(pixel), 0);
      update.mode = mode;
      ++update.serial;
      return detector.compare(device.get(), context.get(), count.get(), texture.get(), view.get(), &update, patterns.get(), true);
    }
  };

  /** @brief Preserve absolute luminance, primary conversion, opaque black and transparent holes in HDR. */
  TEST_F(HdrLocalUpdates, KeepsHighlightsAndLiteralAlphaInTenBitPq) {
    using enum update_t::mode_e;
    // A clipped negative sample must cover a nonblack base with opaque black.
    pixels[width] = white;
    ASSERT_EQ(compare(off), video::change_e::local);
    std::fill(pixels.begin(), pixels.end(), white);
    ASSERT_EQ(compare(start), video::change_e::full);
    ASSERT_EQ(update.size, 45u);
    const auto *header = update.data.data();
    const auto *body = header + update.adaptive_header;
    EXPECT_EQ(boost::endian::load_big_u32(header), 4u);
    EXPECT_EQ(boost::endian::load_big_u16(header + 18), update.hdr_flag);
    EXPECT_EQ(body[8], 1u);
    EXPECT_EQ(boost::endian::load_little_u32(body + 9), 0xdf17c5f1u);
    std::fill(pixels.begin(), pixels.end(), bright);
    ASSERT_EQ(compare(extend), video::change_e::full);
    EXPECT_EQ(boost::endian::load_little_u32(body + 9), 0xf01c0701u);
    std::fill(pixels.begin(), pixels.end(), black);
    pixels[0] = {0x4400, 0, 0, 0x3c00};
    pixels[1] = {0, 0x4400, 0, 0x3c00};
    pixels[2] = {0, 0, 0x4400, 0x3c00};
    pixels[width] = {0xbc00, 0xbc00, 0xbc00, 0x3c00};
    pixels[width + 2] = bright;
    ASSERT_EQ(compare(extend), video::change_e::full);
    EXPECT_EQ(update.changed_pixels, 5u);
    ASSERT_EQ(update.size, 65u);
    EXPECT_EQ(body[8], 2u);
    // The bottom middle pixel reveals the video. The negative sample clips to opaque black.
    constexpr std::array expected {0xd015da51u, 0xd8c9ea0du, 0xe7739d4eu, 0xc0000000u, 0u, 0xf01c0701u};
    for (unsigned i = 0; i < expected.size(); ++i) {
      EXPECT_EQ(boost::endian::load_little_u32(body + 9 + 4 * i), expected[i]) << i;
    }
    std::fill(pixels.begin(), pixels.end(), black);
    pixels[width] = white;
    EXPECT_EQ(compare(extend), video::change_e::local);
    EXPECT_EQ(update.size, update.adaptive_header);
    EXPECT_EQ(header[19], update.hdr_flag);
    EXPECT_EQ(compare(extend), video::change_e::unchanged);
    EXPECT_EQ(update.size, 0u);
  }

  /** @brief Overlay comparisons use the actual ten-bit samples while the video damage tracks the original half floats. */
  TEST_F(HdrLocalUpdates, FiltersOnlyEquivalentPqValuesAndStillRestoresTheBase) {
    using enum update_t::mode_e;
    constexpr pixel same {0x3c01, 0x3c01, 0x3c01, 0x3c00};
    constexpr pixel next {0x3c0a, 0x3c00, 0x3c00, 0x3c00};  // Only red moves from PQ code 497 to 498.
    std::fill(pixels.begin(), pixels.end(), white);
    ASSERT_EQ(compare(off), video::change_e::full);
    // Widely distributed FP16 noise would overflow the bitmap arena if compared before quantization.
    for (std::size_t i = 0; i < pixels.size(); i += 3) {
      pixels[i] = same;
    }
    ASSERT_EQ(compare(start), video::change_e::full);
    EXPECT_EQ(update.changed_pixels, 0u);
    EXPECT_EQ(update.size, update.adaptive_header);
    pixels[0] = white;
    pixels[width + 3] = next;
    EXPECT_EQ(compare(start), video::change_e::local);
    EXPECT_EQ(update.changed_pixels, 1u);
    ASSERT_EQ(update.size, update.adaptive_header + 13u);
    const auto *body = update.data.data() + update.adaptive_header;
    EXPECT_EQ(boost::endian::load_big_u16(body), 3u);
    EXPECT_EQ(boost::endian::load_big_u16(body + 2), 1u);
    EXPECT_EQ(boost::endian::load_little_u32(body + 9), 0xdf17c5f2u);
    pixels[width + 3] = same;
    EXPECT_EQ(compare(extend), video::change_e::local);
    EXPECT_EQ(update.size, update.adaptive_header);
    EXPECT_EQ(update.changed_pixels, 0u);
    EXPECT_EQ(detector.damage.count, 1u);
    EXPECT_EQ(compare(extend), video::change_e::unchanged);
  }

  /** @brief FP16 never takes the old eight-bit drawing path, even when a stale heartbeat arrives. */
  TEST_F(HdrLocalUpdates, ClipsP010WithoutSendingToAnIncompatibleRenderer) {
    using enum update_t::mode_e;
    update.color = update_t::color_e::legacy;
    pixels.back() = bright;
    EXPECT_EQ(compare(start), video::change_e::local);
    EXPECT_EQ(update.size, 0u);
    ASSERT_EQ(detector.damage.count, 1u);
    EXPECT_EQ(detector.damage.regions[0].left, 510);
    EXPECT_EQ(detector.damage.regions[0].top, 254);
    EXPECT_EQ(detector.damage.regions[0].right, 514);
    EXPECT_EQ(detector.damage.regions[0].bottom, 258);
    EXPECT_EQ(compare(start), video::change_e::unchanged);
    EXPECT_EQ(detector.damage.count, 0u);
    update.color = update_t::color_e::sdr;
    pixels[0] = white;
    EXPECT_EQ(compare(start), video::change_e::local);
    EXPECT_EQ(update.size, 0u);
    update.color = update_t::color_e::hdr;
    update.patterns = false;
    pixels[0] = black;
    EXPECT_EQ(compare(start), video::change_e::local);
    EXPECT_EQ(update.size, 0u);
    update.patterns = true;
    pixels[0] = bright;
    EXPECT_EQ(compare(start), video::change_e::local);
    ASSERT_EQ(update.size, 45u);
    EXPECT_EQ(update.data[19], update.hdr_flag);
    EXPECT_EQ(compare(off), video::change_e::unchanged);
  }

  /** @brief Keep all V3 pattern optimizations, including a reference to a confirmed repeated bitmap. */
  TEST_F(HdrLocalUpdates, RetainsPatternsAndCopiesTheConfirmedSource) {
    using enum update_t::mode_e;
    for (unsigned end : {320u, 336u}) {
      for (unsigned y = 0; y < 192; ++y) {
        for (unsigned x = 0; x < end; ++x) {
          pixels[width * y + x] = (x + y) % 2 ? bright : white;
        }
      }
      update.reference = update.serial;
      compare(end == 320 ? start : extend);
      ASSERT_EQ(update.pattern_count, 1u);
      ASSERT_GT(update.size, update.adaptive_header);
      EXPECT_EQ(update.data[3], 4u);
      EXPECT_EQ(update.data[19] & update.hdr_flag, update.hdr_flag);
      if (end == 336) {
        EXPECT_EQ(boost::endian::load_big_u32(update.data.data() + 20), update.reference);
        EXPECT_EQ(update.data[update.adaptive_header + 8], 6u);
      }
    }
  }

  /** @brief The V4 SDR command body is byte-for-byte V3, including three-byte fills. */
  TEST(WindowsFrameChange, ColorAwareSdrRetainsTheLegacyWireBody) {
    using encoder_t = dxgi::adaptive_update_encoder_t;
    encoder_t encoder;
    video::local_update_t update;
    update.adaptive = update.patterns = true;
    std::vector<std::uint32_t> grid(encoder_t::words(64, 32));
    grid[0] = grid[1] = 8;
    grid[3] = 2 * 64 * 32;
    grid[4] = 0xff332211;
    update.serial = 1;
    ASSERT_TRUE(encoder.encode(update, 64, 32, grid));
    const auto old = update;
    update.serial = 2;
    update.color = video::local_update_t::color_e::sdr;
    ASSERT_TRUE(encoder.encode(update, 64, 32, grid));
    EXPECT_EQ(update.size, 44u);
    EXPECT_EQ(old.size, update.size);
    EXPECT_EQ(old.data[3], 3);
    EXPECT_EQ(update.data[3], 4);
    EXPECT_EQ(std::memcmp(old.data.data() + 4, update.data.data() + 4, update.size - 4), 0);
    update.mode = video::local_update_t::mode_e::extend;
    update.reference = update.background = 2;
    update.serial = 3;
    update.color = video::local_update_t::color_e::hdr;
    EXPECT_FALSE(encoder.encode(update, 64, 32, grid));
    EXPECT_EQ(update.size, 0u);
  }

  /** @brief Decode real GPU output, including a dropped update, a move, a clear and an incomplete edge tile. */
  TEST(WindowsFrameChange, LosslessSnapshotsFollowTheVideoBaseAcrossDroppedUpdates) {
    using enum video::change_e;
    using update_t = video::local_update_t;
    dxgi::device_t device;
    dxgi::device_ctx_t context;
    ASSERT_EQ(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context), S_OK);
    dxgi::blob_t code, tiles;
    const auto root = std::filesystem::path {SUNSHINE_SHADERS_DIR};
    ASSERT_EQ(D3DCompileFromFile((root / "frame_change_cs.hlsl").c_str(), nullptr, nullptr, "main_cs", "cs_5_0", 0, 0, &code, nullptr), S_OK);
    ASSERT_EQ(D3DCompileFromFile((root / "local_update_cs.hlsl").c_str(), nullptr, nullptr, "main_cs", "cs_5_0", 0, 0, &tiles, nullptr), S_OK);
    D3D11_TEXTURE2D_DESC desc {};
    desc.Width = 513;
    desc.Height = 513;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    dxgi::texture2d_t texture;
    dxgi::shader_res_t view;
    ASSERT_EQ(device->CreateTexture2D(&desc, nullptr, &texture), S_OK);
    ASSERT_EQ(device->CreateShaderResourceView(texture.get(), nullptr, &view), S_OK);
    const std::vector<std::uint32_t> base(desc.Width * desc.Height, 0xff101010);
    auto pixels = base;
    dxgi::frame_change_t detector;
    update_t update;
    const auto check = [&](update_t::mode_e mode, bool enable = true) {
      context->UpdateSubresource(texture.get(), 0, nullptr, pixels.data(), desc.Width * 4, 0);
      update.mode = mode;
      return detector.compare(device.get(), context.get(), code.get(), texture.get(), view.get(), &update, enable ? tiles.get() : nullptr);
    };
    using enum update_t::mode_e;
    EXPECT_EQ(check(off), full);
    EXPECT_EQ(check(start, false), unchanged);
    pixels.back() = 0xff010203;
    EXPECT_EQ(check(start), local);
    ASSERT_GT(update.size, update.header);
    EXPECT_EQ(check(extend), unchanged);
    EXPECT_EQ(update.size, 0u);
    // Skip the first snapshot completely. The second must include both changes.
    pixels[desc.Width + 17] = 0xff345678;
    pixels[desc.Width + 18] = 0xff000000;
    EXPECT_EQ(check(extend), local);
    ASSERT_GT(update.size, update.header);
    ASSERT_EQ(update.data[17], 2);
    std::array<unsigned char, 2 * 1028> unpacked {};
    uLongf length = unpacked.size();
    ASSERT_EQ(uncompress(unpacked.data(), &length, update.data.data() + update.header, update.size - update.header), Z_OK);
    ASSERT_EQ(length, unpacked.size());
    std::array<unsigned char, 2 * 1028> expected {};
    expected[1] = 16;
    std::memcpy(expected.data() + 4 + 17 * 4, "\x34\x56\x78\xff\0\0\0\xff", 8);
    std::memcpy(expected.data() + 1028, "\x02\0\x02\0\x01\x02\x03\xff", 8);
    EXPECT_EQ(expected, unpacked);
    pixels.back() = base.back();
    EXPECT_EQ(check(extend), local);
    EXPECT_EQ(update.data[17], 1);
    pixels = base;
    EXPECT_EQ(check(extend), local);
    EXPECT_EQ(update.size, update.header);
    EXPECT_EQ(update.data[17], 0);
    for (unsigned i = 0; i < 97; ++i) {
      pixels[(i / 32 * desc.Width + i % 32) * 16] ^= 1;
    }
    EXPECT_EQ(check(extend), local);
    EXPECT_EQ(update.size, 0u);
    // A forced video picture must become the next base, including all 97 changed tiles.
    pixels[2] ^= 0x100;
    EXPECT_EQ(check(start), local);
    EXPECT_EQ(update.data[17], 1);
    std::fill(pixels.begin(), pixels.end(), 0xff123456);
    EXPECT_EQ(check(extend), full);
    EXPECT_EQ(update.size, 0u);
    dxgi::texture2d_t resized;
    dxgi::shader_res_t resized_view;
    --desc.Width;
    ASSERT_EQ(device->CreateTexture2D(&desc, nullptr, &resized), S_OK);
    ASSERT_EQ(device->CreateShaderResourceView(resized.get(), nullptr, &resized_view), S_OK);
    EXPECT_EQ(detector.compare(device.get(), context.get(), code.get(), resized.get(), resized_view.get(), &update, tiles.get()), unknown);
    EXPECT_EQ(update.size, 0u);
    EXPECT_EQ(check(start), unknown);
  }

  /** @brief A 1,089-tile canvas stays eligible during sustained motion, including the partial edge. */
  TEST(WindowsFrameChange, AdaptiveFillsSpanEntireScreenAndNeverBlindlyBypassMotion) {
    using enum video::change_e;
    using update_t = video::local_update_t;
    using enum update_t::mode_e;
    dxgi::device_t device;
    dxgi::device_ctx_t context;
    ASSERT_EQ(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context), S_OK);
    dxgi::blob_t code, adaptive;
    const auto root = std::filesystem::path {SUNSHINE_SHADERS_DIR};
    ASSERT_EQ(D3DCompileFromFile((root / "frame_change_cs.hlsl").c_str(), nullptr, nullptr, "main_cs", "cs_5_0", 0, 0, &code, nullptr), S_OK);
    ASSERT_EQ(D3DCompileFromFile((root / "adaptive_update_cs.hlsl").c_str(), nullptr, nullptr, "main_cs", "cs_5_0", 0, 0, &adaptive, nullptr), S_OK);
    D3D11_TEXTURE2D_DESC desc {};
    desc.Width = desc.Height = 513;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    dxgi::texture2d_t texture;
    dxgi::shader_res_t view;
    ASSERT_EQ(device->CreateTexture2D(&desc, nullptr, &texture), S_OK);
    ASSERT_EQ(device->CreateShaderResourceView(texture.get(), nullptr, &view), S_OK);
    const std::vector<std::uint32_t> base(desc.Width * desc.Height, 0xff101010);
    auto pixels = base;
    dxgi::frame_change_t detector;
    update_t update;
    update.adaptive = true;
    const auto check = [&](update_t::mode_e mode) {
      context->UpdateSubresource(texture.get(), 0, nullptr, pixels.data(), desc.Width * 4, 0);
      update.mode = mode;
      ++update.serial;
      return detector.compare(device.get(), context.get(), code.get(), texture.get(), view.get(), &update, adaptive.get());
    };
    ASSERT_EQ(check(off), full);
    const auto *body = update.data.data() + update.adaptive_header;
    update.refining = true;
    for (unsigned i = 0; i < 12; ++i) {
      std::fill(pixels.begin(), pixels.end(), 0xff123400 + i);
      ASSERT_EQ(check(i ? extend : start), full);
      ASSERT_EQ(update.size, 44u);
      EXPECT_EQ(update.data[3], 2);
      EXPECT_EQ(update.data[17], 1);
      EXPECT_EQ(boost::endian::load_big_u16(body + 4), desc.Width);
      EXPECT_EQ(boost::endian::load_big_u16(body + 6), desc.Height);
      EXPECT_EQ(body[8], 1);
      EXPECT_EQ(body[9], 0x12);
      EXPECT_EQ(body[10], 0x34);
      EXPECT_EQ(body[11], i);
    }
    ASSERT_EQ(check(extend), unchanged);
    EXPECT_EQ(update.size, 0u);
    update.refining = false;
    pixels = base;
    for (unsigned y = 7; y < 513; ++y) {
      std::fill_n(pixels.begin() + y * desc.Width + 21, 492, 0xff010203);
    }
    ASSERT_EQ(check(extend), full);
    ASSERT_EQ(update.size, 44u);
    EXPECT_EQ(boost::endian::load_big_u16(body), 21u);
    EXPECT_EQ(boost::endian::load_big_u16(body + 2), 7u);
    EXPECT_EQ(boost::endian::load_big_u16(body + 4), 492u);
    EXPECT_EQ(boost::endian::load_big_u16(body + 6), 506u);
    pixels = base;
    EXPECT_EQ(check(extend), full);
    EXPECT_EQ(update.size, 32u);
    EXPECT_EQ(update.data[17], 0);
    // The same nonrectangular sprite translated across both grid axes still has one stable crop.
    const auto sprite = [&](unsigned x, unsigned y) {
      pixels = base;
      for (unsigned j = 0; j < 18; ++j) {
        for (unsigned i = 0; i <= j; ++i) {
          pixels[(y + j) * desc.Width + x + i] = i ? 0xff010203 : 0xff121314;
        }
      }
    };
    sprite(16, 16);
    ASSERT_EQ(check(extend), local);
    ASSERT_GT(update.size, 43u);
    EXPECT_EQ(update.data[17], 1);
    update.reference = update.serial;
    sprite(29, 31);
    ASSERT_EQ(check(extend), local);
    ASSERT_EQ(update.size, 43u);
    EXPECT_EQ(body[8], 3);
    EXPECT_EQ(boost::endian::load_big_u32(update.data.data() + 20), update.reference);
    update.reference = update.serial;
    pixels[32 * desc.Width + 30] = 0xff04fb01;
    ASSERT_EQ(check(extend), local);
    std::array<unsigned char, 11 + 18 * 18 * 4> delta {};
    uLongf n = delta.size();
    ASSERT_EQ(uncompress(delta.data(), &n, body, update.size - 32), Z_OK);
    ASSERT_EQ(n, delta.size());
    EXPECT_EQ(delta[8], 4);
    EXPECT_EQ(delta[11 + 19 * 4], 3);
    EXPECT_EQ(delta[12 + 19 * 4], 249);
    EXPECT_EQ(delta[13 + 19 * 4], 254);
    update.serial += update.history;
    sprite(43, 50);
    ASSERT_EQ(check(extend), local);
    EXPECT_EQ(boost::endian::load_big_u32(update.data.data() + 20), 0u);
    // A large unrepresentable picture must become the new base in time for a one-pixel edit.
    for (unsigned i = 0; i < pixels.size(); ++i) {
      pixels[i] = 0xff000000 | (i * 7351u & 0xffffff);
    }
    EXPECT_EQ(check(extend), full);
    EXPECT_EQ(update.size, 0u);
    pixels.back() ^= 1;
    ASSERT_EQ(check(start), local);
    ASSERT_EQ(detector.damage.count, 1u);
    EXPECT_EQ(detector.damage.regions[0].left, 510);
    EXPECT_EQ(detector.damage.regions[0].right, 513);
    EXPECT_EQ(update.size, 44u);
    EXPECT_EQ(boost::endian::load_big_u16(body), 512u);
    EXPECT_EQ(boost::endian::load_big_u16(body + 2), 512u);
    EXPECT_EQ(boost::endian::load_big_u16(body + 4), 1u);
    // A pixel returning to its video value is transparent in the new drawing
    // but it must still update the NVENC texture used for immediate recovery.
    pixels.back() ^= 1;
    ASSERT_EQ(check(extend), local);
    EXPECT_EQ(update.size, 32u);
    EXPECT_EQ(detector.damage.count, 1u);
    EXPECT_EQ(check(extend), unchanged);
    EXPECT_EQ(detector.damage.count, 0u);
  }

  /** @brief Check v3 repeats, uncropped exceptions and transparent holes against the original desktop. */
  TEST(WindowsFrameChange, VerifiedPatternsCoverLargeMixedRegionsWithoutLosingOnePixelEdits) {
    using update_t = video::local_update_t;
    using enum update_t::mode_e;
    dxgi::device_t device;
    dxgi::device_ctx_t context;
    ASSERT_EQ(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context), S_OK);
    dxgi::blob_t code, patterns;
    const auto root = std::filesystem::path {SUNSHINE_SHADERS_DIR};
    ASSERT_EQ(D3DCompileFromFile((root / "frame_change_cs.hlsl").c_str(), nullptr, nullptr, "main_cs", "cs_5_0", 0, 0, &code, nullptr), S_OK);
    ASSERT_EQ(D3DCompileFromFile((root / "pattern_update_cs.hlsl").c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main_cs", "cs_5_0", 0, 0, &patterns, nullptr), S_OK);
    D3D11_TEXTURE2D_DESC desc {};
    constexpr unsigned width = 385, height = 273;
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    dxgi::texture2d_t texture;
    dxgi::shader_res_t view;
    ASSERT_EQ(device->CreateTexture2D(&desc, nullptr, &texture), S_OK);
    ASSERT_EQ(device->CreateShaderResourceView(texture.get(), nullptr, &view), S_OK);
    const std::vector<std::uint32_t> base(width * height, 0xff101010);
    auto pixels = base;
    dxgi::frame_change_t detector;
    update_t update;
    update.patterns = update.adaptive = true;
    const auto compare = [&](update_t::mode_e mode) {
      context->UpdateSubresource(texture.get(), 0, nullptr, pixels.data(), width * 4, 0);
      update.mode = mode;
      ++update.serial;
      return detector.compare(device.get(), context.get(), code.get(), texture.get(), view.get(), &update, patterns.get());
    };
    ASSERT_EQ(compare(off), video::change_e::full);
    for (unsigned kind = 0; kind < 7; ++kind) {
      pixels = base;
      for (unsigned y = 16; y < 256; ++y) {
        for (unsigned x = 16; x < 368; ++x) {
          const auto color = kind == 0 ? x : kind == 1 ? y :
                                                         ((x & 15) * 31 + (y & 15) * 7);
          if (kind == 5 || kind == 6) {
            if ((x & 15) < 4 && (y & 15) < 4 && (kind == 5 || (x & 15) == (y & 15))) {
              pixels[y * width + x] = 0xff200080;
            }
          } else if (kind != 3 || ((x + y) & 7)) {
            pixels[y * width + x] = 0xff400020 + color;
          }
        }
      }
      if (kind == 4) {
        pixels[173 * width + 139] ^= 1;
      }
      ASSERT_EQ(compare(kind ? extend : start), video::change_e::full);
      ASSERT_GT(update.size, update.adaptive_header);
      ASSERT_GT(update.pattern_count, 0u);
      const auto *header = update.data.data();
      ASSERT_EQ(header[3], 3);
      ASSERT_EQ(boost::endian::load_big_u32(header + 20), 0u);
      const auto *body = header + update.adaptive_header;
      std::array<unsigned char, 65536> raw {};
      uLongf size = raw.size();
      if (header[19]) {
        ASSERT_EQ(uncompress(raw.data(), &size, body, update.size - update.adaptive_header), Z_OK);
        body = raw.data();
      } else {
        size = update.size - update.adaptive_header;
      }
      const auto *end = body + size;
      auto restored = base;
      for (unsigned i = 0; i < boost::endian::load_big_u16(header + 16); ++i) {
        ASSERT_GE(end - body, 9);
        const auto x = boost::endian::load_big_u16(body), y = boost::endian::load_big_u16(body + 2);
        const auto w = boost::endian::load_big_u16(body + 4), h = boost::endian::load_big_u16(body + 6);
        ASSERT_LE(unsigned(x) + w, width);
        ASSERT_LE(unsigned(y) + h, height);
        const auto op = body[8];
        ASSERT_TRUE(op == 5 || op == 2);
        body += 9;
        ASSERT_GE(end - body, 4);
        const unsigned pw = op == 5 ? boost::endian::load_big_u16(body) : w, ph = op == 5 ? boost::endian::load_big_u16(body + 2) : h;
        ASSERT_TRUE(pw && ph && pw <= w && ph <= h);
        body += op == 5 ? 4 : 0;
        ASSERT_GE(end - body, 4 * pw * ph);
        for (unsigned j = 0; j < h; ++j) {
          for (unsigned k = 0; k < w; ++k) {
            const auto value = boost::endian::load_little_u32(body + 4 * ((j % ph) * pw + k % pw));
            if (value) {
              restored[(y + j) * width + x + k] = value;
            }
          }
        }
        body += 4 * pw * ph;
      }
      ASSERT_EQ(body, end);
      ASSERT_EQ(restored, pixels) << kind;
      if (kind == 1) {
        // Edited rows are a difference from a confirmed column, followed by
        // a move of that reconstructed column without another bitmap upload.
        update.reference = update.serial;
        std::fill_n(pixels.begin() + 81 * width + 16, 352, 0xff400020 + 82);
        std::fill_n(pixels.begin() + 129 * width + 16, 352, 0xff400020 + 128);
        ASSERT_EQ(compare(extend), video::change_e::local);
        ASSERT_EQ(header[19], 1);
        size = raw.size();
        ASSERT_EQ(uncompress(raw.data(), &size, header + update.adaptive_header, update.size - update.adaptive_header), Z_OK);
        ASSERT_EQ(size, 15u + 240 * 4);
        EXPECT_EQ(raw[8], 7);
        EXPECT_EQ(raw[15 + (81 - 16) * 4], 1);
        EXPECT_EQ(raw[15 + (129 - 16) * 4], 255);
        EXPECT_EQ(boost::endian::load_big_u32(header + 20), update.reference);
        update.reference = update.serial;
        for (unsigned y = 16; y < 256; ++y) {
          std::fill_n(pixels.begin() + y * width, 16, pixels[y * width + 16]);
        }
        EXPECT_EQ(compare(extend), video::change_e::local);
        ASSERT_EQ(update.size, update.adaptive_header + 11u);
        EXPECT_EQ(header[update.adaptive_header + 8], 6);
        EXPECT_EQ(boost::endian::load_big_u32(header + 20), update.reference);
        // One small edit, even if immediately acknowledged, cannot turn a
        // moving gradient into a background. Three consecutive edits can.
        for (const auto c : {0xffaa0011u, base.back()}) {
          update.reference = update.serial;
          pixels.back() = c;
          ASSERT_EQ(compare(extend), video::change_e::local);
          EXPECT_EQ(update.background, 0u);
          EXPECT_GT(update.pattern_count, 0u);
        }
        const auto background = update.serial;
        pixels.back() = 0xffaa0011;
        EXPECT_EQ(compare(extend), video::change_e::local);
        EXPECT_EQ(update.background, 0u);
        EXPECT_GT(update.pattern_count, 0u);
        update.reference = background;
        pixels.back() = base.back();
        EXPECT_EQ(compare(extend), video::change_e::local);
        EXPECT_EQ(update.size, update.adaptive_header);
        EXPECT_EQ(header[19], 2);
        EXPECT_EQ(boost::endian::load_big_u32(header + 20), background);
        // Once the original command list is evicted, recent confirmed
        // foregrounds still identify the same single background.
        for (unsigned i = 0; i < 2 * update.history; ++i) {
          update.reference = i == 0 ? background + 1 : update.serial;
          pixels.back() = 0xff112200 + i;
          EXPECT_EQ(compare(extend), video::change_e::local);
          ASSERT_EQ(update.size, update.adaptive_header + 12u);
          EXPECT_EQ(update.background, background);
          EXPECT_EQ(header[19], 2);
          EXPECT_EQ(boost::endian::load_big_u32(header + 20), i == 0 ? background : update.reference);
          EXPECT_EQ(update.changed_pixels, 1u);
        }
        // Motion returning over the backing must be compared against the
        // original video before the encoder can replace the lossless layer.
        update.reference = update.serial;
        pixels.back() = base.back();
        for (unsigned y = 16; y < 256; ++y) {
          std::fill_n(pixels.begin() + y * width, 368, 0xff450020 + (y % 2 ? y : 2 * y));
        }
        ASSERT_EQ(compare(extend), video::change_e::full);
        EXPECT_EQ(update.background, 0u);
        EXPECT_EQ(update.changed_pixels, 368u * 240);
        EXPECT_GT(update.pattern_count, 0u);
        ASSERT_GT(update.size, update.adaptive_header);
        for (auto i = 0u; i < 3; ++i) {
          update.reference = update.serial;
          pixels.back() = 0xff00aaf0 + i;
          EXPECT_EQ(compare(extend), video::change_e::local);
        }
        update.serial += update.history;
        update.reference = 0;
        pixels.back() = base.back();
        EXPECT_EQ(compare(extend), video::change_e::local);
        EXPECT_EQ(update.background, 0u);
        EXPECT_GT(update.pattern_count, 0u);
      }
    }
    pixels = base;
    EXPECT_EQ(compare(extend), video::change_e::full);
    EXPECT_EQ(update.size, update.adaptive_header);
    EXPECT_EQ(update.pattern_count, 0u);
    // During the quality ramp, even one missing pixel exposes the underlying video.
    update.refining = true;
    for (unsigned y = 0; y < height; ++y) {
      std::fill_n(pixels.begin() + y * width, width, 0xff770000 + y);
    }
    EXPECT_EQ(compare(extend), video::change_e::full);
    EXPECT_GT(update.pattern_count, 0u);
    EXPECT_EQ(update.changed_pixels, width * height);
    EXPECT_GT(update.size, update.adaptive_header);
    pixels.back() = base.back();
    EXPECT_EQ(compare(extend), video::change_e::local);
    EXPECT_EQ(update.changed_pixels, width * height - 1);
    EXPECT_EQ(update.size, 0u);
  }

  /** @brief Only a tiny intervening edit can use an unfinished picture, and a background needs a live reference. */
  TEST(WindowsFrameChange, LimitsTemporaryEditsAndRequiresTheConfirmedBackground) {
    dxgi::adaptive_update_encoder_t encoder;
    video::local_update_t update;
    update.adaptive = update.patterns = update.refining = update.interleaved = true;
    update.serial = 1;
    update.mode = video::local_update_t::mode_e::start;
    std::vector<std::uint32_t> gpu(encoder.words(128, 128));
    gpu[0] = gpu[1] = 1;
    gpu[3] = 1 | (17 << 1);
    gpu[261] = 0x0f00;
    gpu[262] = 0xff010203;
    EXPECT_FALSE(encoder.encode(update, 128, 128, gpu));
    gpu[3] = 1 | (16 << 1);
    ASSERT_TRUE(encoder.encode(update, 128, 128, gpu));
    EXPECT_TRUE(update.interleaved);
    update.mode = video::local_update_t::mode_e::extend;
    update.serial = 2;
    update.reference = 1;
    update.background = 99;
    update.refining = false;
    EXPECT_FALSE(encoder.encode(update, 128, 128, gpu));
    EXPECT_EQ(update.size, 0u);
    update.background = 0;
    gpu[261] |= 4 << 16;
    EXPECT_FALSE(encoder.encode(update, 128, 128, gpu));
    gpu[261] = 8 << 16;
    EXPECT_FALSE(encoder.encode(update, 128, 128, gpu));
  }

  /** @brief An intervening drawing can retry a near miss without changing any pixels or already fitting packets. */
  TEST(WindowsFrameChange, CompressesBorderlineEditsLosslesslyWithinOnePacket) {
    dxgi::adaptive_update_encoder_t encoder;
    video::local_update_t update;
    update.adaptive = update.patterns = true;
    update.serial = 1;
    update.mode = video::local_update_t::mode_e::start;
    std::vector<std::uint32_t> gpu(encoder.words(1024, 1024));
    gpu[0] = gpu[1] = 2;
    gpu[2] = 512;
    gpu[6] = 1;
    auto *grid = gpu.data() + 261;
    grid[0] = grid[2] = 0xff00;
    grid[1] = 1;
    grid[3] = 257;
    auto *pixels = grid + 2 * 64 * 64;
    unsigned rescued = 0;
    // Vary the entropy around the packet boundary, independent of the
    // compressor version's exact output size.
    for (unsigned count = 180; count <= 245; ++count) {
      gpu[3] = 1 | (count << 1);
      std::uint32_t seed = 1;
      for (unsigned i = 0; i < 512; ++i) {
        seed = seed * 1664525u + 1013904223u;
        pixels[(i * 73) % 512] = i < count ? 0xff000000u | ((seed >> 16) * 0x010101u) | (((i * 3 + 2) % 6) * 0x50203u) : 0;
      }
      update.interleaved = update.refining = false;
      ASSERT_TRUE(encoder.encode(update, 1024, 1024, gpu));
      const auto normal = update;
      update.interleaved = update.refining = true;
      ASSERT_TRUE(encoder.encode(update, 1024, 1024, gpu));
      const auto cap = update.adaptive_header + update.fragment;
      if (normal.size <= cap) {
        ASSERT_EQ(normal.size, update.size);
        EXPECT_EQ(std::memcmp(normal.data.data(), update.data.data(), update.size), 0);
      } else if (update.size <= cap) {
        ++rescued;
      }
      std::array<unsigned char, 9 + 512 * 4> raw {};
      uLongf length = raw.size();
      ASSERT_EQ(uncompress(raw.data(), &length, update.data.data() + update.adaptive_header, update.size - update.adaptive_header), Z_OK);
      ASSERT_EQ(length, raw.size());
      ASSERT_EQ(raw[8], 2);
      for (unsigned y = 0; y < 16; ++y) {
        for (unsigned tile = 0; tile < 2; ++tile) {
          ASSERT_EQ(std::memcmp(raw.data() + 9 + (y * 32 + tile * 16) * 4, pixels + tile * 256 + y * 16, 64), 0);
        }
      }
    }
  #ifdef SUNSHINE_LIBDEFLATE
    EXPECT_GT(rescued, 0u);
  #else
    EXPECT_EQ(rescued, 0u);
  #endif
  }

  /** @brief Exercise both index paths and the format bounds without needing a physical large monitor. */
  TEST(WindowsFrameChange, AdaptiveGridHandlesAll31800TilesAndFailsClosedOnResourceLimits) {
    using update_t = video::local_update_t;
    dxgi::adaptive_update_encoder_t encoder;
    constexpr unsigned width = 3392, height = 2400, count = width * height / 256;
    std::vector<std::uint32_t> gpu(encoder.words(width, height));
    update_t update;
    update.adaptive = true;
    update.serial = 1;
    update.mode = update_t::mode_e::start;
    EXPECT_FALSE(encoder.encode(update, 0, height, gpu));
    EXPECT_FALSE(encoder.encode(update, width, height, {}));
    gpu[0] = gpu[1] = count;
    gpu[3] = 1;
    for (unsigned i = 0; i < count; ++i) {
      gpu[261 + 2 * i] = 0xff00;
      gpu[262 + 2 * i] = i < count / 2 ? 0xff0000ff : 0xff00ff00;
    }
    ASSERT_TRUE(encoder.encode(update, width, height, gpu));
    EXPECT_EQ(update.size, 56u);
    EXPECT_EQ(update.data[17], 2);
    EXPECT_EQ(boost::endian::load_big_u16(update.data.data() + 36), width);
    EXPECT_EQ(boost::endian::load_big_u16(update.data.data() + 38), height / 2);
    update.refining = true;
    EXPECT_FALSE(encoder.encode(update, width, height, gpu));
    update.refining = false;
    update.budget = 23;
    EXPECT_FALSE(encoder.encode(update, width, height, gpu));
    update.budget = update.packed_capacity;
    gpu[2] = update.max_pixels + 1;
    EXPECT_FALSE(encoder.encode(update, width, height, gpu));
    gpu[2] = 0;
    gpu[1] = count + 1;
    EXPECT_FALSE(encoder.encode(update, width, height, gpu));
    gpu[1] = 1;
    gpu[5] = count;
    EXPECT_FALSE(encoder.encode(update, width, height, gpu));
    gpu[5] = 0;
    gpu[262] = 1;
    EXPECT_FALSE(encoder.encode(update, width, height, gpu));
    gpu[262] = 0;
    EXPECT_FALSE(encoder.encode(update, width, height, gpu));
    // 160 individually colored solid tiles are representable. One more than the
    // command capacity cannot be truncated to a visually incomplete overlay.
    for (unsigned i = 0; i < 260; ++i) {
      if (i < 256) {
        gpu[5 + i] = 255 - i;
      }
      gpu[262 + 2 * i] = 0xff000000 + i;
    }
    gpu[1] = 160;
    ASSERT_TRUE(encoder.encode(update, width, height, gpu));
    EXPECT_EQ(update.data[17], 160);
    gpu[1] = count;
    EXPECT_FALSE(encoder.encode(update, width, height, gpu));
    EXPECT_EQ(update.size, 0u);
    // 16,384 literal pixels need even more than 65,536 bytes after command metadata.
    std::fill(gpu.begin(), gpu.end(), 0);
    gpu[1] = 64;
    gpu[2] = 16384;
    gpu[3] = 1;
    for (unsigned i = 0; i < 64; ++i) {
      gpu[5 + i] = i;
      gpu[261 + 2 * i] = 0xff00;
      gpu[262 + 2 * i] = i * 256 + 1;
    }
    EXPECT_FALSE(encoder.encode(update, width, height, gpu));
    gpu[1] = 63;
    ASSERT_TRUE(encoder.encode(update, width, height, gpu));
    EXPECT_EQ(update.data[19], 1);
    update.budget = 1;
    EXPECT_FALSE(encoder.encode(update, width, height, gpu));
  }

  /** @brief A sparse diagonal crop must neither lose a neighbor nor include it in two commands. */
  TEST(WindowsFrameChange, AdaptiveSparseShapesPreserveNeighborsAcrossCacheHits) {
    dxgi::adaptive_update_encoder_t encoder;
    video::local_update_t update;
    std::vector<std::uint32_t> gpu(encoder.words(64, 64));
    gpu[1] = 4;
    gpu[2] = 12;
    gpu[3] = 1;
    gpu[5] = 15;
    gpu[6] = 1;
    gpu[7] = 5;
    gpu[8] = 0;
    auto *grid = gpu.data() + 261;
    grid[0] = 0x11ee;
    grid[1] = 1;
    grid[2] = 0x000e;
    grid[3] = 0xff301020;
    grid[10] = 0x1100;
    grid[11] = 5;
    grid[30] = 0x1100;
    grid[31] = 9;
    for (unsigned i = 0; i < 12; ++i) {
      grid[32 + i] = 0xff020000 + i;
    }
    update.serial = 1;
    update.mode = video::local_update_t::mode_e::start;
    ASSERT_TRUE(encoder.encode(update, 64, 64, gpu));
    EXPECT_EQ(update.data[17], 3);
    update.mode = video::local_update_t::mode_e::extend;
    update.serial = 2;
    update.reference = 1;
    ASSERT_TRUE(encoder.encode(update, 64, 64, gpu));
    EXPECT_EQ(update.data[17], 3);
    EXPECT_EQ(boost::endian::load_big_u32(update.data.data() + 20), 1u);
    EXPECT_LE(update.size, 32 + 12 + 11 * 2);
  }

  /** @brief No truncation, duplicate positions or lossy reduction when a snapshot exceeds the wire cap. */
  TEST(WindowsFrameChange, RejectsUnrepresentableOrOversizedSnapshots) {
    dxgi::local_update_encoder_t encoder;
    video::local_update_t update;
    std::array<std::uint32_t, 514> words {};
    EXPECT_TRUE(encoder.encode(update, 65, 33, {}));
    EXPECT_EQ(update.size, update.header);
    EXPECT_FALSE(encoder.encode(update, 0, 33, words));
    EXPECT_FALSE(encoder.encode(update, 65, 65536, words));
    EXPECT_FALSE(encoder.encode(update, 65, 33, std::span {words}.first(3)));
    EXPECT_FALSE(encoder.encode(update, 65, 33, words));
    words[0] = 1;
    EXPECT_FALSE(encoder.encode(update, 65, 33, words));
    words[0] = 80;
    EXPECT_FALSE(encoder.encode(update, 65, 33, words));
    words[0] = 16;
    EXPECT_TRUE(encoder.encode(update, 65, 33, words));
    std::uint32_t seed = 713;
    for (std::size_t i = 0; i < words.size(); ++i) {
      if (i % 257) {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        words[i] = seed | 0xff000000;
      }
    }
    EXPECT_FALSE(encoder.encode(update, 65, 33, words));
    EXPECT_EQ(update.size, 0u);
  }

  /// RGB channels stored as raw IEEE binary16 values for an scRGB texture.
  using rgb16_t = std::array<std::uint16_t, 3>;

  constexpr std::array<std::uint16_t, 8> gray_steps {0x0000, 0x3000, 0x3800, 0x3C00, 0x4000, 0x4400, 0x4800, 0x4A40};  ///< scRGB 0, 0.125, 0.5, 1, 2, 4, 8, and 12.5 (0 to 1000 nits).

  /// The luminance staircase expressed as neutral RGB patches.
  constexpr auto gray_patches = [] {
    std::array<rgb16_t, gray_steps.size()> patches {};
    for (std::size_t step = 0; step < patches.size(); ++step) {
      patches[step].fill(gray_steps[step]);
    }
    return patches;
  }();

  /**
   * @brief Render FP16 input patches into the same per-pass target formats used by Sunshine.
   */
  class warp_conversion_t {
  public:
    /**
     * @brief Upload 4-by-2 solid patches with room to sample 4:2:0 chroma inside each patch.
     * @param patches Patches ordered from left to right.
     */
    void initialize(std::span<const rgb16_t> patches) {
      ASSERT_EQ(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context), S_OK);
      width = static_cast<UINT>(patches.size() * patch_width);
      std::vector<std::array<std::uint16_t, 4>> row;
      for (const auto &rgb : patches) {
        const std::array<std::uint16_t, 4> rgba {rgb[0], rgb[1], rgb[2], 0x3C00};
        row.insert(row.end(), patch_width, rgba);
      }
      auto pixels = row;
      pixels.insert(pixels.end(), row.begin(), row.end());

      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = width;
      desc.Height = 2;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      desc.SampleDesc.Count = 1;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      const D3D11_SUBRESOURCE_DATA data {pixels.data(), static_cast<UINT>(width * sizeof(row.front())), 0};
      dxgi::texture2d_t texture;
      dxgi::shader_res_t source;
      ASSERT_EQ(device->CreateTexture2D(&desc, &data, &texture), S_OK);
      ASSERT_EQ(device->CreateShaderResourceView(texture.get(), nullptr, &source), S_OK);

      D3D11_SAMPLER_DESC sampler_desc {};
      sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
      sampler_desc.AddressU = sampler_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
      sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
      sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
      sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
      dxgi::sampler_state_t sampler;
      ASSERT_EQ(device->CreateSamplerState(&sampler_desc, &sampler), S_OK);
      auto *sampler_handle = sampler.get();
      auto *source_handle = source.get();
      context->PSSetSamplers(0, 1, &sampler_handle);
      context->PSSetShaderResources(0, 1, &source_handle);
      context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }

    /**
     * @brief Render with the source-tree shaders and sample inside each patch.
     * @tparam Pixel Type matching the render target's pixel size.
     * @param vertex_file Production vertex shader filename.
     * @param pixel_file Production pixel shader filename.
     * @param format Render-target view format.
     * @param chroma_plane Whether to render at half resolution for YUV420 UV.
     * @param tonemap Whether to compile the production HDR-to-SDR permutation.
     * @param inverse_paper_white Reciprocal Windows SDR white level in scRGB units.
     * @param colorspace Colorimetry and quantization used for the pass.
     * @param output First row of patch samples, returned in left-to-right order.
     * @param horizontal_scale Input width divided by output luma width.
     */
    template<class Pixel>
    void render(const char *vertex_file, const char *pixel_file, DXGI_FORMAT format, bool chroma_plane, bool tonemap, float inverse_paper_white, const video::sunshine_colorspace_t &colorspace, std::vector<Pixel> &output, UINT horizontal_scale = 1) {
      dxgi::blob_t vertex_blob, pixel_blob;
      const D3D_SHADER_MACRO tonemap_defines[] {{"TONEMAP_HDR_TO_SDR", "1"}, {nullptr, nullptr}};
      ASSERT_NO_FATAL_FAILURE(compile(vertex_file, "main_vs", "vs_5_0", nullptr, vertex_blob));
      ASSERT_NO_FATAL_FAILURE(compile(pixel_file, "main_ps", "ps_5_0", tonemap ? tonemap_defines : nullptr, pixel_blob));

      dxgi::vs_t vertex;
      dxgi::ps_t pixel;
      ASSERT_EQ(device->CreateVertexShader(vertex_blob->GetBufferPointer(), vertex_blob->GetBufferSize(), nullptr, &vertex), S_OK);
      ASSERT_EQ(device->CreatePixelShader(pixel_blob->GetBufferPointer(), pixel_blob->GetBufferSize(), nullptr, &pixel), S_OK);
      context->VSSetShader(vertex.get(), nullptr, 0);
      context->PSSetShader(pixel.get(), nullptr, 0);

      dxgi::buf_t subsample, rotation, matrix, tonemap_params;
      const auto output_width = width / horizontal_scale;
      const std::array<float, 4> subsample_value {1.f / output_width, 0.5f};
      const std::array<std::int32_t, 4> rotation_value {};
      const std::array<float, 4> tonemap_value {inverse_paper_white, colorspace.colorspace == video::colorspace_e::bt2020sdr ? 1.f : 0.f};
      const auto *matrix_value = video::color_vectors_from_colorspace(colorspace, format != DXGI_FORMAT_R8G8B8A8_UINT);
      ASSERT_NE(matrix_value, nullptr);
      ASSERT_EQ(create_buffer(subsample_value, subsample), S_OK);
      ASSERT_EQ(create_buffer(rotation_value, rotation), S_OK);
      ASSERT_EQ(create_buffer(*matrix_value, matrix), S_OK);
      ASSERT_EQ(create_buffer(tonemap_value, tonemap_params), S_OK);
      ID3D11Buffer *vs_buffers[] {subsample.get(), rotation.get()};
      ID3D11Buffer *ps_buffers[] {matrix.get(), tonemap_params.get()};
      context->VSSetConstantBuffers(0, 2, vs_buffers);
      context->PSSetConstantBuffers(0, 2, ps_buffers);

      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = chroma_plane ? output_width / 2 : output_width;
      desc.Height = chroma_plane ? 1 : 2;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = format;
      desc.SampleDesc.Count = 1;
      desc.BindFlags = D3D11_BIND_RENDER_TARGET;
      dxgi::texture2d_t target, staging;
      dxgi::render_target_t view;
      ASSERT_EQ(device->CreateTexture2D(&desc, nullptr, &target), S_OK);
      ASSERT_EQ(device->CreateRenderTargetView(target.get(), nullptr, &view), S_OK);
      const D3D11_VIEWPORT viewport {0, 0, static_cast<float>(desc.Width), static_cast<float>(desc.Height), 0, 1};
      context->RSSetViewports(1, &viewport);
      auto *view_handle = view.get();
      context->OMSetRenderTargets(1, &view_handle, nullptr);
      context->Draw(3, 0);
      context->OMSetRenderTargets(0, nullptr, nullptr);

      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ASSERT_EQ(device->CreateTexture2D(&desc, nullptr, &staging), S_OK);
      context->CopyResource(staging.get(), target.get());
      D3D11_MAPPED_SUBRESOURCE mapped;
      output.resize(width / patch_width);
      ASSERT_EQ(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped), S_OK);
      const auto *row = static_cast<const std::uint8_t *>(mapped.pData);
      const auto patch_stride = patch_width / horizontal_scale / (chroma_plane ? 2 : 1);
      for (std::size_t patch = 0; patch < output.size(); ++patch) {
        const auto byte_offset = (patch * patch_stride + patch_stride / 2) * sizeof(Pixel);
        std::memcpy(&output[patch], row + byte_offset, sizeof(Pixel));
      }
      context->Unmap(staging.get(), 0);
    }

  private:
    /**
     * @brief Compile a source file using the production compiler settings.
     * @param filename Shader filename relative to the shader asset directory.
     * @param entry Shader entry point.
     * @param profile Shader model.
     * @param defines Optional compiler macros.
     * @param blob Resulting shader bytecode.
     */
    static void compile(const char *filename, const char *entry, const char *profile, const D3D_SHADER_MACRO *defines, dxgi::blob_t &blob) {
      const auto path = std::filesystem::path(SUNSHINE_SHADERS_DIR) / filename;
      dxgi::blob_t diagnostics;
      const auto status = D3DCompileFromFile(path.c_str(), defines, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, profile, D3DCOMPILE_ENABLE_STRICTNESS, 0, &blob, &diagnostics);
      ASSERT_EQ(status, S_OK) << filename << ": " << (diagnostics ? static_cast<const char *>(diagnostics->GetBufferPointer()) : "");
    }

    /**
     * @brief Upload an aligned constant buffer.
     * @tparam T Constant data type.
     * @param value Constants to upload.
     * @param buffer Resulting buffer.
     * @return D3D11 result.
     */
    template<class T>
    HRESULT create_buffer(const T &value, dxgi::buf_t &buffer) {
      static_assert(sizeof(T) % 16 == 0);
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = sizeof(T);
      desc.Usage = D3D11_USAGE_IMMUTABLE;
      desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      const D3D11_SUBRESOURCE_DATA data {&value, 0, 0};
      return device->CreateBuffer(&desc, &data, &buffer);
    }

    dxgi::device_t device;  ///< WARP device.
    dxgi::device_ctx_t context;  ///< Immediate context.
    static constexpr UINT patch_width = 4;  ///< Width of a solid input patch.
    UINT width = 0;  ///< Width of the input texture in pixels.
  };

  constexpr auto luma_vs = "convert_yuv420_planar_y_vs.hlsl";  ///< Y plane vertex shader.
  constexpr auto luma_linear_ps = "convert_yuv420_planar_y_ps_linear.hlsl";  ///< Linear FP16 Y plane pixel shader.
  constexpr auto luma_pq_ps = "convert_yuv420_planar_y_ps_perceptual_quantizer.hlsl";  ///< HDR PQ Y plane pixel shader.
  constexpr auto chroma_vs = "convert_yuv420_packed_uv_type0_vs.hlsl";  ///< UV plane vertex shader.
  constexpr auto chroma_linear_ps = "convert_yuv420_packed_uv_type0_ps_linear.hlsl";  ///< Linear FP16 UV plane pixel shader.
  constexpr video::sunshine_colorspace_t limited_rec709 {video::colorspace_e::rec709, false, 8};  ///< Limited-range SDR video.
}  // namespace

/**
 * @brief Check that 8-bit SDR preserves distinct HDR highlight levels and correctly handles both video ranges.
 */
TEST(WindowsHdrTonemapTest, RetainsHighlightStepsAcrossSdrRanges) {
  warp_conversion_t warp;
  ASSERT_NO_FATAL_FAILURE(warp.initialize(gray_patches));
  std::vector<std::uint8_t> limited, full, legacy, higher_paper_white;
  ASSERT_NO_FATAL_FAILURE(warp.render(luma_vs, luma_linear_ps, DXGI_FORMAT_R8_UNORM, false, true, 1.f, limited_rec709, limited));
  ASSERT_NO_FATAL_FAILURE(warp.render(luma_vs, luma_linear_ps, DXGI_FORMAT_R8_UNORM, false, true, 1.f, {video::colorspace_e::rec709, true, 8}, full));
  ASSERT_NO_FATAL_FAILURE(warp.render(luma_vs, luma_linear_ps, DXGI_FORMAT_R8_UNORM, false, false, 1.f, limited_rec709, legacy));
  ASSERT_NO_FATAL_FAILURE(warp.render(luma_vs, luma_linear_ps, DXGI_FORMAT_R8_UNORM, false, true, 0.5f, limited_rec709, higher_paper_white));
  // Reference code values for the highlight curve followed by the exact sRGB transfer function.
  constexpr std::array expected_limited {16, 101, 177, 214, 226, 231, 233, 234};
  constexpr std::array expected_full {0, 99, 188, 231, 245, 250, 253, 254};
  for (std::size_t step = 0; step < gray_steps.size(); ++step) {
    EXPECT_NEAR(limited[step], expected_limited[step], 1) << "step " << step;
    EXPECT_NEAR(full[step], expected_full[step], 1) << "step " << step;
  }
  EXPECT_EQ(limited[0], 16);
  EXPECT_EQ(full[0], 0);
  EXPECT_EQ(limited[1], legacy[1]);
  EXPECT_EQ(limited[2], legacy[2]);
  EXPECT_EQ(limited[2], higher_paper_white[3]);
  EXPECT_EQ(limited[3], higher_paper_white[4]);
  EXPECT_EQ(limited[4], higher_paper_white[5]);
  for (std::size_t step = 4; step < gray_steps.size(); ++step) {
    EXPECT_GT(limited[step], limited[step - 1]) << "step " << step;
    EXPECT_GT(full[step], full[step - 1]) << "step " << step;
    EXPECT_EQ(legacy[step], legacy[3]) << "step " << step;
  }
}

/**
 * @brief Check that gray stays neutral, extended scRGB colors retain their hue, and limited-range codes stay legal.
 */
TEST(WindowsHdrTonemapTest, PreservesHueAndNeutralChromaIn420And444) {
  // Neutral gray, extended red with a negative green channel, and extended blue with a negative red channel.
  constexpr std::array patches {rgb16_t {0x4400, 0x4400, 0x4400}, rgb16_t {0x4800, 0xB400, 0x3800}, rgb16_t {0xB400, 0x3800, 0x4800}};
  warp_conversion_t warp;
  ASSERT_NO_FATAL_FAILURE(warp.initialize(patches));
  std::vector<std::uint8_t> luma;
  std::vector<std::array<std::uint8_t, 2>> chroma;
  std::vector<std::array<std::uint8_t, 4>> packed;
  ASSERT_NO_FATAL_FAILURE(warp.render(luma_vs, luma_linear_ps, DXGI_FORMAT_R8_UNORM, false, true, 1.f, limited_rec709, luma));
  ASSERT_NO_FATAL_FAILURE(warp.render(chroma_vs, chroma_linear_ps, DXGI_FORMAT_R8G8_UNORM, true, true, 1.f, limited_rec709, chroma));
  ASSERT_NO_FATAL_FAILURE(warp.render("convert_yuv444_packed_vs.hlsl", "convert_yuv444_packed_ayuv_ps_linear.hlsl", DXGI_FORMAT_R8G8B8A8_UINT, false, true, 1.f, limited_rec709, packed));
  EXPECT_EQ(chroma[0][0], 128);
  EXPECT_EQ(chroma[0][1], 128);
  EXPECT_GT(chroma[1][1], 128);
  EXPECT_GT(chroma[2][0], 128);
  for (std::size_t patch = 0; patch < patches.size(); ++patch) {
    EXPECT_GE(luma[patch], 16);
    EXPECT_LE(luma[patch], 235);
    EXPECT_NEAR(luma[patch], packed[patch][2], 1);
    EXPECT_NEAR(chroma[patch][0], packed[patch][1], 1);
    EXPECT_NEAR(chroma[patch][1], packed[patch][0], 1);
    for (const auto code : chroma[patch]) {
      EXPECT_GE(code, 16);
      EXPECT_LE(code, 240);
    }
  }
}

/**
 * @brief Check that 10-bit HDR still encodes absolute luminance as BT.2020/PQ.
 */
TEST(WindowsHdrTonemapTest, KeepsPqOutputInTenBitHdr) {
  warp_conversion_t warp;
  ASSERT_NO_FATAL_FAILURE(warp.initialize(gray_patches));
  std::vector<std::uint16_t> luma;
  ASSERT_NO_FATAL_FAILURE(warp.render(luma_vs, luma_pq_ps, DXGI_FORMAT_R16_UNORM, false, false, 1.f, {video::colorspace_e::bt2020, false, 10}, luma));
  constexpr std::array expected_codes {64, 327, 431, 490, 551, 615, 680, 723};
  for (std::size_t step = 0; step < gray_steps.size(); ++step) {
    EXPECT_NEAR(luma[step] >> 6, expected_codes[step], 1) << "step " << step;
  }
}

/**
 * @brief Verify 10-bit Rec.2020 SDR color conversion and downscale chroma after tone mapping.
 */
TEST(WindowsHdrTonemapTest, DownscalesToneMappedChromaInTenBitRec2020Sdr) {
  // Black, a bright red highlight, dim blue, and gray.
  constexpr std::array patches {rgb16_t {}, rgb16_t {0x4800, 0x3400, 0x3800}, rgb16_t {0, 0x3000, 0x3800}, rgb16_t {0x3400, 0x3400, 0x3400}};
  constexpr video::sunshine_colorspace_t rec2020_sdr {video::colorspace_e::bt2020sdr, false, 10};
  constexpr video::sunshine_colorspace_t rec709_sdr {video::colorspace_e::rec709, false, 10};
  warp_conversion_t warp;
  ASSERT_NO_FATAL_FAILURE(warp.initialize(patches));
  std::vector<std::array<std::uint16_t, 2>> rec2020, rec709, downscaled;
  ASSERT_NO_FATAL_FAILURE(warp.render(chroma_vs, chroma_linear_ps, DXGI_FORMAT_R16G16_UNORM, true, true, 1.f, rec2020_sdr, rec2020));
  ASSERT_NO_FATAL_FAILURE(warp.render(chroma_vs, chroma_linear_ps, DXGI_FORMAT_R16G16_UNORM, true, true, 1.f, rec709_sdr, rec709));
  ASSERT_NO_FATAL_FAILURE(warp.render("convert_yuv420_packed_uv_type0s_vs.hlsl", "convert_yuv420_packed_uv_type0s_ps_linear.hlsl", DXGI_FORMAT_R16G16_UNORM, true, true, 1.f, rec2020_sdr, downscaled, 2));

  EXPECT_EQ(rec2020[0], rec709[0]);
  EXPECT_GT(rec2020[1][1], rec2020[0][1]);
  EXPECT_GT(rec2020[2][0], rec2020[0][0]);
  // Reference UNORM readback after converting the dim blue patch to Rec.2020.
  EXPECT_NEAR(rec2020[2][0], 43075, 2);
  EXPECT_NEAR(rec2020[2][1], 29085, 2);
  EXPECT_LT(rec2020[2][0], rec709[2][0]);
  EXPECT_GT(rec2020[2][1], rec709[2][1]);

  ASSERT_EQ(downscaled.size(), patches.size());
  for (std::size_t channel = 0; channel < downscaled[0].size(); ++channel) {
    // The 1:2:1 horizontal kernel clamps the left tap at the edge. Subsequent
    // left taps hit the previous patch, while center and right hit the current patch.
    EXPECT_EQ(downscaled[0][channel], rec2020[0][channel]);
    for (std::size_t patch = 1; patch < patches.size(); ++patch) {
      EXPECT_NEAR(downscaled[patch][channel], (rec2020[patch - 1][channel] + 3 * rec2020[patch][channel]) / 4.0, 1);
    }
  }
}
#endif
