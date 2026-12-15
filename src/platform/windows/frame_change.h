/**
 * @file src/platform/windows/frame_change.h
 * @brief Compare composited desktop textures and optionally extract bounded lossless updates.
 */
#pragma once

// standard includes
#include <bit>

// local includes
#include "adaptive_update.h"
#include "display.h"
#include "local_update.h"

namespace platf::dxgi {
  /** @brief Bounds relative to the last RGB capture for the persistent NVENC input, independent of overlay coverage. */
  struct conversion_damage_t {
    static constexpr unsigned bins = 8;  ///< At most four columns by two rows of separate clips.
    std::array<D3D11_RECT, bins> regions {};  ///< Even-aligned luma rectangles including chroma filter neighbors.
    unsigned count = 0;  ///< Empty selects the ordinary full-surface draw.

    /**
     * @brief Reduce projected GPU masks to a bounded number of draws for widely separated edits.
     *
     * @param mask Per-region row and column masks from the GPU.
     * @param width Input width in pixels.
     * @param height Input height in pixels.
     */
    void read(const std::uint32_t *mask, unsigned width, unsigned height) {
      std::array<std::uint32_t, bins * 4> bounds {};
      for (unsigned y = 0; y < height; y += 256) {
        for (unsigned x = 0; x < width; x += 256) {
          const auto bits = *mask++;
          if (bits) {
            const auto cols = bits & 0xffffu, rows = bits >> 16;
            auto *r = bounds.data() + 4 * ((y * 2 / height) * 4 + x * 4 / width);
            r[0] = std::max(r[0], width - x - 16u * std::countr_zero(cols));
            r[1] = std::max(r[1], height - y - 16u * std::countr_zero(rows));
            r[2] = std::max(r[2], x + 16u * std::bit_width(cols));
            r[3] = std::max(r[3], y + 16u * std::bit_width(rows));
          }
        }
      }
      collect(bounds.data(), width, height);
    }

    /**
     * @brief Collect changed groups, combining nearby draws only when the extra work is small.
     *
     * @param bounds Per-group change bounds from the GPU.
     * @param width Input width in pixels.
     * @param height Input height in pixels.
     */
    void collect(const std::uint32_t *bounds, unsigned width, unsigned height) {
      count = 0;
      const auto area = [](D3D11_RECT r) {
        return (r.right - r.left) * (r.bottom - r.top);
      };
      for (unsigned i = 0; i < bins; ++i, bounds += 4) {
        if (!bounds[0]) {
          continue;
        }
        const auto w = static_cast<LONG>(width), h = static_cast<LONG>(height);
        // The UV pass samples horizontally adjacent RGB texels. Refresh one
        // extra chroma sample on each side, even for a single boundary pixel.
        D3D11_RECT r {std::max(0L, w - LONG(bounds[0]) - 2), std::max(0L, h - LONG(bounds[1]) - 2), std::min(w, LONG(bounds[2]) + 2), std::min(h, LONG(bounds[3]) + 2)};
        for (unsigned j = 0; j < count;) {
          const auto &other = regions[j];
          const D3D11_RECT merged {std::min(other.left, r.left), std::min(other.top, r.top), std::max(other.right, r.right), std::max(other.bottom, r.bottom)};
          if (area(merged) <= area(other) + area(r) + 4096) {
            r = merged;
            regions[j] = regions[--count];
            j = 0;
          } else {
            ++j;
          }
        }
        regions[count++] = r;
      }
      if (count == 1 && static_cast<unsigned>(area(regions[0])) == width * height) {
        count = 0;
      }
    }

    /**
     * @brief Draw the original full viewport clipped to the matching luma or chroma texels.
     *
     * @param context Device context containing the conversion pipeline.
     * @param chroma Whether to project the region onto the subsampled chroma plane.
     */
    void draw(ID3D11DeviceContext *context, bool chroma) const {
      for (unsigned i = 0; i < count; ++i) {
        const auto &r = regions[i];
        const D3D11_RECT uv {r.left / 2, r.top / 2, r.right / 2, r.bottom / 2};
        context->RSSetScissorRects(1, chroma ? &uv : &r);
        context->Draw(3, 0);
      }
    }
  };

  /** @brief Encoder-local GPU comparison. A missing or failed comparison always sends the frame. */
  class frame_change_t {
    using update_t = ::video::local_update_t;  ///< Optional overlay output.

    /** @brief One compute kernel with its own typed output and staging buffer. */
    struct kernel_t {
      /** @brief Create the shader and exactly the number of output words it may write. */
      bool init(ID3D11Device *device, ID3DBlob *code, UINT words) {
        D3D11_BUFFER_DESC buffer {};
        buffer.ByteWidth = words * sizeof(UINT);
        buffer.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        D3D11_UNORDERED_ACCESS_VIEW_DESC uav {};
        uav.Format = DXGI_FORMAT_R32_UINT;
        uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        uav.Buffer.NumElements = words;
        if (!code || FAILED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader)) || FAILED(device->CreateBuffer(&buffer, nullptr, &data)) || FAILED(device->CreateUnorderedAccessView(data.get(), &uav, &output))) {
          return false;
        }
        buffer.Usage = D3D11_USAGE_STAGING;
        buffer.BindFlags = 0;
        buffer.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        return SUCCEEDED(device->CreateBuffer(&buffer, nullptr, &readback));
      }

      buf_t data, readback;  ///< Kernel output and its CPU-readable copy.
      com_ptr_t<ID3D11ComputeShader> shader;  ///< Group comparison kernel.
      com_ptr_t<ID3D11UnorderedAccessView> output;  ///< Typed output view.
    };

  public:
    conversion_damage_t damage;  ///< Regions to refresh in the retained YUV texture for this comparison only.

    /**
     * @brief Compare the locked texture with the previous conversion on this encoder.
     * @param device Encoder's D3D11 device.
     * @param context Immediate context holding the shared texture lock.
     * @param code Compiled comparison shader, or null if unavailable.
     * @param input Composited source, prior to RGB conversion.
     * @param view View also used by the conversion shaders.
     * @param update Optional result relative to the most recent normal video frame.
     * @param tile_code Optional compacting shader matching the negotiated renderer version.
     * @param clip_hdr Track conversion damage for an unscaled HDR video surface independently of overlay support.
     * @return Scope of the change, or unknown if comparison is unavailable.
     */
    ::video::change_e compare(ID3D11Device *device, ID3D11DeviceContext *context, ID3DBlob *code, ID3D11Texture2D *input, ID3D11ShaderResourceView *view, update_t *update = nullptr, ID3DBlob *tile_code = nullptr, bool clip_hdr = false) {
      using enum ::video::change_e;
      damage.count = 0;
      if (update) {
        update->size = 0;
        update->changed_tiles = 0;
        update->changed_pixels = 0;
        update->background = 0;
      }
      if (disabled) {
        return unknown;
      }
      D3D11_TEXTURE2D_DESC desc {};
      input->GetDesc(&desc);
      if (!previous) {
        if (!code || !init(device, code, desc, clip_hdr)) {
          disabled = true;
          return unknown;
        }
        context->CopyResource(previous.get(), input);
        return full;
      }
      if (desc.Width != width || desc.Height != height || desc.Format != format) {
        disabled = true;
        return unknown;
      }
      // Avoid repeated GPU synchronization during motion. Re-prime before the next comparison.
      const bool adaptive = update && update->adaptive;
      if (bypass) {
        if (!--bypass || adaptive) {
          bypass = 0;
          context->CopyResource(previous.get(), input);
        }
        return full;
      }

      const bool extract = update && update->mode != update_t::mode_e::off && tiles_available(device, tile_code, *update);
      const bool extending = extract && update->mode == update_t::mode_e::extend;
      if (!extending || !update->patterns) {
        candidate = confirmed = small_edits = 0;
      } else if (candidate) {
        if (rectangles.shares_background(update->reference, candidate)) {
          confirmed = update->reference;
        }
        // Complete drawings can still be in flight when the first foreground
        // arrives. Use only a confirmed reference which retains this exact base.
        if (update->serial - (confirmed ? confirmed : candidate) > update_t::history) {
          candidate = confirmed = small_edits = 0;
        } else if (confirmed) {
          update->reference = confirmed;
          update->background = candidate;
        }
      }
      auto &kernel = !extract ? count : adaptive ? grid :
                                                   tiles;
      const UINT zero[4] {};
      context->ClearUnorderedAccessViewUint(kernel.output.get(), zero);
      auto *underlay = !extending ? reference.get() : confirmed ? background_view.get() :
                                                                  base_view.get();
      ID3D11ShaderResourceView *sources[] {view, reference.get(), underlay};
      context->CSSetShaderResources(0, extract ? 3 : 2, sources);
      context->CSSetUnorderedAccessViews(0, 1, &kernel.output, nullptr);
      context->CSSetShader(kernel.shader.get(), nullptr, 0);
      const UINT columns = (width + 15) / 16;
      const UINT rows = (height + 15) / 16;
      context->Dispatch(columns, rows, 1);
      ID3D11ShaderResourceView *empty[3] {};
      ID3D11UnorderedAccessView *none = nullptr;
      context->CSSetShaderResources(0, extract ? 3 : 2, empty);
      context->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
      context->CSSetShader(nullptr, nullptr, 0);
      context->CopyResource(kernel.readback.get(), kernel.data.get());
      D3D11_MAPPED_SUBRESOURCE result {};
      if (FAILED(context->Map(kernel.readback.get(), 0, D3D11_MAP_READ, 0, &result))) {
        disabled = true;
        return unknown;
      }
      const auto *words = static_cast<const std::uint32_t *>(result.pData);
      const auto changed = words[0];
      const bool large = changed * 8 >= columns * rows;
      if (candidate && changed * 8 >= background_tiles) {
        // A cursor-only capture can arrive between two moving gradients.
        // Compare a returning animation against the original video once,
        // before modifying either RGB texture or publishing any drawing.
        candidate = small_edits = 0;
        if (confirmed) {
          confirmed = 0;
          context->Unmap(kernel.readback.get(), 0);
          return compare(device, context, code, input, view, update, tile_code, clip_hdr);
        }
      }
      if (!extract && changed && hdr_damage) {
        damage.read(words + 1, width, height);
      } else if (extract && changed && adaptive) {
        update->changed_tiles = words[1];
        const auto length = adaptive_update_encoder_t::words(width, height);
        damage.read(words + length - adaptive_update_encoder_t::damage_words(width, height), width, height);
        rectangles.encode(*update, width, height, {words, length});
      } else if (extract && changed && !large && words[1] <= update_t::max_tiles) {
        packer.encode(*update, width, height, {words + 2, words[1] * update_t::tile_words});
      }
      context->Unmap(kernel.readback.get(), 0);
      // A 60 Hz application on a 120 Hz desktop often alternates motion and exact repeats.
      // Only bypass comparisons after a run of genuinely different images.
      motion = large && !adaptive ? motion + 1 : 0;
      if (motion >= 4) {
        bypass = 7;
        motion = 0;
        return full;
      }
      if (!changed) {
        return unchanged;
      }
      if (extending && !candidate && update->size && update->pattern_count && !update->refining && changed * 8 < update->changed_tiles) {
        ++small_edits;
      } else {
        small_edits = 0;
      }
      if (small_edits == 3) {
        // Keep a backing only after consecutive small edits. Never wait for its ACK.
        if (!background_view && !backing_failed) {
          previous->GetDesc(&desc);
          backing_failed = FAILED(device->CreateTexture2D(&desc, nullptr, &background)) ||
                           FAILED(device->CreateShaderResourceView(background.get(), nullptr, &background_view));
        }
        if (background_view) {
          context->CopyResource(background.get(), input);
          candidate = update->serial;
          background_tiles = update->changed_tiles;
        }
      }
      const bool preserve = extract && !extending && update->size;
      if (preserve) {
        // Retain the exact RGB base while continuing to keep a current fallback video texture.
        std::swap(previous, base);
        std::swap(reference, base_view);
      }
      if (!preserve && damage.count) {
        for (unsigned i = 0; i < damage.count; ++i) {
          const auto &r = damage.regions[i];
          const D3D11_BOX box {UINT(r.left), UINT(r.top), 0, UINT(r.right), UINT(r.bottom), 1};
          context->CopySubresourceRegion(previous.get(), 0, box.left, box.top, 0, input, 0, &box);
        }
      } else {
        // The spare texture swapped in above may contain an unrelated older frame.
        context->CopyResource(previous.get(), input);
      }
      return large ? full : local;
    }

  private:
    /** @brief Allocate the comparison reference, group counter and optional HDR conversion mask. */
    bool init(ID3D11Device *device, ID3DBlob *code, D3D11_TEXTURE2D_DESC desc, bool clip_hdr) {
      if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || desc.MipLevels != 1 || (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM && desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT)) {
        return false;
      }
      width = desc.Width;
      height = desc.Height;
      format = desc.Format;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      desc.MiscFlags = 0;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.CPUAccessFlags = 0;
      hdr_damage = clip_hdr && format == DXGI_FORMAT_R16G16B16A16_FLOAT;
      const unsigned words = 1 + (hdr_damage ? adaptive_update_encoder_t::damage_words(width, height) : 0);
      return count.init(device, code, words) && SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &previous)) && SUCCEEDED(device->CreateShaderResourceView(previous.get(), nullptr, &reference));
    }

    /** @brief Only allocate a second reference after an eligible receiver has reported a rendered frame. */
    bool tiles_available(ID3D11Device *device, ID3DBlob *code, const update_t &update) {
      const bool hdr = update.color == update_t::color_e::hdr;
      const bool adaptive = update.adaptive;
      if (tiles_disabled || !code || hdr != (format == DXGI_FORMAT_R16G16B16A16_FLOAT) || (hdr && (!adaptive || !update.patterns))) {
        return false;
      }
      auto &kernel = adaptive ? grid : tiles;
      if (kernel.readback) {
        return true;
      }
      D3D11_TEXTURE2D_DESC desc {};
      previous->GetDesc(&desc);
      const auto size = adaptive ? adaptive_update_encoder_t::words(width, height) : 2 + update_t::max_tiles * update_t::tile_words;
      tiles_disabled = !kernel.init(device, code, size) ||
                       (!base_view && (FAILED(device->CreateTexture2D(&desc, nullptr, &base)) || FAILED(device->CreateShaderResourceView(base.get(), nullptr, &base_view))));
      return !tiles_disabled;
    }

    texture2d_t previous;  ///< Last compared RGB input.
    shader_res_t reference;  ///< View of the retained RGB input.
    texture2d_t base;  ///< Most recent video picture while a local update is visible.
    shader_res_t base_view;  ///< Immutable source for independent, loss-tolerant deltas.
    texture2d_t background;  ///< One optional settled pattern and its surrounding RGB desktop.
    shader_res_t background_view;  ///< Used only after a matching draw acknowledgment.
    std::uint32_t candidate = 0, confirmed = 0;  ///< Background and latest confirmed update using that background.
    unsigned small_edits = 0, background_tiles = 0;  ///< Qualifying run and the coverage to compare against on resume.
    bool backing_failed = false;  ///< Preserve independent drawings if the extra texture is unavailable.
    kernel_t count, tiles, grid;  ///< Static detection, legacy tiles and adaptive grid.
    local_update_encoder_t packer;  ///< Encoder-local compression scratch.
    adaptive_update_encoder_t rectangles;  ///< Complete-grid merger with confirmed bitmap reuse.
    bool hdr_damage = false;  ///< The counter also contains a mask relative to the last FP16 conversion.
    bool tiles_disabled = false;  ///< Preserve ordinary static savings when tile allocation fails.
    UINT width = 0, height = 0;  ///< Dimensions of the retained input.
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;  ///< Format of the retained input.
    unsigned motion = 0;  ///< Consecutive large changes.
    unsigned bypass = 0;  ///< Frames to encode without testing after a large update.
    bool disabled = false;  ///< Stay on the original path after a resource failure.
  };
}  // namespace platf::dxgi
