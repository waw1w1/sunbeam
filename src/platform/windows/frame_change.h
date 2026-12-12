/**
 * @file src/platform/windows/frame_change.h
 * @brief Compare consecutive composited desktop textures without downloading desktop pixels.
 */
#pragma once

// local includes
#include "display.h"

namespace platf::dxgi {
  /** @brief Encoder-local GPU comparison. A missing or failed comparison always sends the frame. */
  class frame_change_t {
  public:
    /**
     * @brief Compare the locked texture with the previous conversion on this encoder.
     * @param device Encoder's D3D11 device.
     * @param context Immediate context holding the shared texture lock.
     * @param code Compiled comparison shader, or null if unavailable.
     * @param input Composited source, prior to RGB conversion.
     * @param view View also used by the conversion shaders.
     * @return Scope of the change, or unknown if comparison is unavailable.
     */
    ::video::change_e compare(ID3D11Device *device, ID3D11DeviceContext *context, ID3DBlob *code, ID3D11Texture2D *input, ID3D11ShaderResourceView *view) {
      using enum ::video::change_e;
      if (disabled) {
        return unknown;
      }
      D3D11_TEXTURE2D_DESC desc {};
      input->GetDesc(&desc);
      if (!previous) {
        if (!code || !init(device, code, desc)) {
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
      if (bypass) {
        if (!--bypass) {
          context->CopyResource(previous.get(), input);
        }
        return full;
      }

      const UINT zero[4] {};
      context->ClearUnorderedAccessViewUint(output.get(), zero);
      ID3D11ShaderResourceView *sources[] {view, reference.get()};
      context->CSSetShaderResources(0, 2, sources);
      context->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
      context->CSSetShader(shader.get(), nullptr, 0);
      const UINT columns = (width + 15) / 16;
      const UINT rows = (height + 15) / 16;
      context->Dispatch(columns, rows, 1);
      ID3D11ShaderResourceView *empty[2] {};
      ID3D11UnorderedAccessView *none = nullptr;
      context->CSSetShaderResources(0, 2, empty);
      context->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
      context->CSSetShader(nullptr, nullptr, 0);
      context->CopyResource(readback.get(), counter.get());
      D3D11_MAPPED_SUBRESOURCE result {};
      if (FAILED(context->Map(readback.get(), 0, D3D11_MAP_READ, 0, &result))) {
        disabled = true;
        return unknown;
      }
      const auto changed = *static_cast<const UINT *>(result.pData);
      context->Unmap(readback.get(), 0);
      const bool large = changed * 8 >= columns * rows;
      // A 60 Hz application on a 120 Hz desktop often alternates motion and exact repeats.
      // Only bypass comparisons after a run of genuinely different images.
      motion = large ? motion + 1 : 0;
      if (motion >= 4) {
        bypass = 7;
        motion = 0;
        return full;
      }
      if (!changed) {
        return unchanged;
      }
      context->CopyResource(previous.get(), input);
      return large ? full : local;
    }

  private:
    /** @brief Allocate one reference texture and a four-byte GPU counter for this capture format. */
    bool init(ID3D11Device *device, ID3DBlob *code, D3D11_TEXTURE2D_DESC desc) {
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
      if (FAILED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader)) || FAILED(device->CreateTexture2D(&desc, nullptr, &previous)) || FAILED(device->CreateShaderResourceView(previous.get(), nullptr, &reference))) {
        return false;
      }
      D3D11_BUFFER_DESC buffer {};
      buffer.ByteWidth = sizeof(UINT);
      buffer.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
      D3D11_UNORDERED_ACCESS_VIEW_DESC uav {};
      uav.Format = DXGI_FORMAT_R32_UINT;
      uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
      uav.Buffer.NumElements = 1;
      if (FAILED(device->CreateBuffer(&buffer, nullptr, &counter)) || FAILED(device->CreateUnorderedAccessView(counter.get(), &uav, &output))) {
        return false;
      }
      buffer.Usage = D3D11_USAGE_STAGING;
      buffer.BindFlags = 0;
      buffer.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      return SUCCEEDED(device->CreateBuffer(&buffer, nullptr, &readback));
    }

    texture2d_t previous;  ///< Last compared RGB input.
    shader_res_t reference;  ///< View of the retained RGB input.
    buf_t counter, readback;  ///< Number of changed groups on GPU and staging copy.
    util::safe_ptr<ID3D11ComputeShader, &Release<ID3D11ComputeShader>> shader;  ///< Group comparison kernel.
    util::safe_ptr<ID3D11UnorderedAccessView, &Release<ID3D11UnorderedAccessView>> output;  ///< Typed counter view.
    UINT width = 0, height = 0;  ///< Dimensions of the retained input.
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;  ///< Format of the retained input.
    unsigned motion = 0;  ///< Consecutive large changes.
    unsigned bypass = 0;  ///< Frames to encode without testing after a large update.
    bool disabled = false;  ///< Stay on the original path after a resource failure.
  };
}  // namespace platf::dxgi
