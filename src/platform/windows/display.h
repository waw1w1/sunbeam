/**
 * @file src/platform/windows/display.h
 * @brief Declarations for the Windows display backend.
 */
#pragma once

// standard includes
#include <optional>
#include <string_view>

// platform includes
#include <d3d11.h>
#include <d3d11_4.h>
#include <d3dcommon.h>
#include <dwmapi.h>
#include <dxgi.h>
#include <dxgi1_6.h>
#include <Unknwn.h>
#include <winrt/windows.graphics.capture.h>

// local includes
#include "com_ptr.h"
#include "src/platform/common.h"
#include "src/utility.h"
#include "src/video.h"

namespace platf::dxgi {
  /** @brief Texture pass used to draw a DXGI pointer shape. */
  enum class cursor_blend_e {
    alpha,  ///< Copy opaque pixels and blend normal color cursors.
    invert  ///< XOR the cursor with pixels from the desktop.
  };

  /**
   * @brief Decode the pixels for one pass over a DXGI pointer shape.
   * @param data Pointer-shape bytes supplied by desktop duplication.
   * @param shape Format and dimensions of the cursor.
   * @param blend Which texture to produce.
   * @return BGRA pixels or an empty buffer when this pass is unused.
   */
  util::buffer_t<std::uint8_t> make_cursor_image(const util::buffer_t<std::uint8_t> &data, const DXGI_OUTDUPL_POINTER_SHAPE_INFO &shape, cursor_blend_e blend);

  /**
   * @brief Bound both cursor passes in unrotated texture coordinates, clipping off-screen pixels.
   *
   * @param alpha Viewport for the alpha-blended cursor.
   * @param xor_view Viewport for the XOR cursor.
   * @param width Texture width in pixels.
   * @param height Texture height in pixels.
   * @return Clipped texture region touched by either pass.
   */
  D3D11_BOX cursor_bounds(const D3D11_VIEWPORT &alpha, const D3D11_VIEWPORT &xor_view, UINT width, UINT height);

  /**
   * @brief Restore the previous cursor pixels or the whole texture when the desktop changed.
   *
   * @param context Copy command context.
   * @param target Previously composited desktop.
   * @param clean Desktop without the cursor.
   * @param same_desktop Whether both textures represent the same desktop frame.
   * @param damage Region covered by the previous cursor.
   */
  void restore_cursor_background(ID3D11DeviceContext *context, ID3D11Texture2D *target, ID3D11Texture2D *clean, bool same_desktop, const D3D11_BOX &damage);
  /**
   * @brief Diagnostic names indexed by DXGI_FORMAT.
   */
  extern const std::array<const char *, 133> format_str;

  // Add D3D11_CREATE_DEVICE_DEBUG here to enable the D3D11 debug runtime.
  // You should have a debugger like WinDbg attached to receive debug messages.
  auto constexpr D3D11_CREATE_DEVICE_FLAGS = 0;  ///< Protocol or platform constant for d3 d11 create device flags.

  using factory1_t = com_ptr_t<IDXGIFactory1>;  ///< DXGI factory used to enumerate adapters.
  using dxgi_t = com_ptr_t<IDXGIDevice>;  ///< DXGI device interface.
  using dxgi1_t = com_ptr_t<IDXGIDevice1>;  ///< DXGI 1.1 device interface.
  using device_t = com_ptr_t<ID3D11Device>;  ///< D3D11 device used by capture and conversion.
  using device1_t = com_ptr_t<ID3D11Device1>;  ///< D3D11.1 device interface.
  using device_ctx_t = com_ptr_t<ID3D11DeviceContext>;  ///< Immediate D3D11 device context.
  using adapter_t = com_ptr_t<IDXGIAdapter1>;  ///< DXGI display adapter.
  using output_t = com_ptr_t<IDXGIOutput>;  ///< DXGI output.
  using output1_t = com_ptr_t<IDXGIOutput1>;  ///< DXGI output that supports duplication.
  using output5_t = com_ptr_t<IDXGIOutput5>;  ///< DXGI output with HDR metadata support.
  using output6_t = com_ptr_t<IDXGIOutput6>;  ///< DXGI output with modern display descriptors.
  using dup_t = com_ptr_t<IDXGIOutputDuplication>;  ///< DXGI desktop duplication session.
  using texture2d_t = com_ptr_t<ID3D11Texture2D>;  ///< D3D11 2D texture.
  using texture1d_t = com_ptr_t<ID3D11Texture1D>;  ///< D3D11 1D texture.
  using resource_t = com_ptr_t<IDXGIResource>;  ///< DXGI resource view of a shared texture.
  using resource1_t = com_ptr_t<IDXGIResource1>;  ///< DXGI 1.1 resource sharing interface.
  using multithread_t = com_ptr_t<ID3D11Multithread>;  ///< D3D11 multithread-protection interface.
  using vs_t = com_ptr_t<ID3D11VertexShader>;  ///< D3D11 vertex shader.
  using ps_t = com_ptr_t<ID3D11PixelShader>;  ///< D3D11 pixel shader.
  using blend_t = com_ptr_t<ID3D11BlendState>;  ///< D3D11 blend state.
  using input_layout_t = com_ptr_t<ID3D11InputLayout>;  ///< D3D11 input layout.
  using render_target_t = com_ptr_t<ID3D11RenderTargetView>;  ///< D3D11 render-target view.
  using shader_res_t = com_ptr_t<ID3D11ShaderResourceView>;  ///< D3D11 shader-resource view.
  using buf_t = com_ptr_t<ID3D11Buffer>;  ///< D3D11 buffer.
  using raster_state_t = com_ptr_t<ID3D11RasterizerState>;  ///< D3D rasterizer state handle type.
  using sampler_state_t = com_ptr_t<ID3D11SamplerState>;  ///< D3D sampler state handle type.
  using blob_t = com_ptr_t<ID3DBlob>;  ///< Compiled shader bytecode blob.
  using depth_stencil_state_t = com_ptr_t<ID3D11DepthStencilState>;  ///< D3D depth-stencil state handle type.
  using depth_stencil_view_t = com_ptr_t<ID3D11DepthStencilView>;  ///< D3D11 depth-stencil view.
  using keyed_mutex_t = com_ptr_t<IDXGIKeyedMutex>;  ///< Keyed mutex on a shared DXGI resource.

  namespace video {
    using device_t = com_ptr_t<ID3D11VideoDevice>;  ///< D3D11 video device interface.
    using ctx_t = com_ptr_t<ID3D11VideoContext>;  ///< D3D11 video context interface.
    using processor_t = com_ptr_t<ID3D11VideoProcessor>;  ///< D3D11 video processor.
    using processor_out_t = com_ptr_t<ID3D11VideoProcessorOutputView>;  ///< Video processor output view.
    using processor_in_t = com_ptr_t<ID3D11VideoProcessorInputView>;  ///< Video processor input view.
    using processor_enum_t = com_ptr_t<ID3D11VideoProcessorEnumerator>;  ///< Video processor capability enumerator.
  }  // namespace video

  /**
   * @brief Transfer handling applied by the shaders that convert FP16 captures.
   */
  enum class fp16_transfer_e {
    linear,  ///< Linear scRGB input; apply the sRGB curve.
    perceptual_quantizer,  ///< Linear scRGB input; encode with the Rec. 2100 PQ curve.
    gamma_encoded,  ///< Input is already sRGB gamma-encoded; apply no transfer curve.
    tone_mapped,  ///< HDR scRGB input; roll off highlights before applying the SDR transfer curve.
  };

  /**
   * @brief Select the transfer handling for FP16 capture conversion.
   *
   * @param format Output surface format of the encoder.
   * @param display_hdr Whether the capture comes from an HDR display.
   * @param stream_hdr Whether the negotiated stream uses the Rec. 2100 PQ transfer.
   * @param gamma_encoded_sdr Whether the `fp16_sdr_gamma_encoded` option is enabled.
   * @return Transfer handling for the FP16 conversion shaders.
   */
  fp16_transfer_e select_fp16_transfer(DXGI_FORMAT format, bool display_hdr, bool stream_hdr, bool gamma_encoded_sdr);

  /**
   * @brief Windows display configuration queries used to read the SDR white level.
   */
  struct sdr_white_display_api_t {
    decltype(&GetDisplayConfigBufferSizes) sizes = GetDisplayConfigBufferSizes;  ///< Size buffers for active paths and modes.
    decltype(&QueryDisplayConfig) query = QueryDisplayConfig;  ///< Read the active display paths and modes.
    decltype(&DisplayConfigGetDeviceInfo) info = DisplayConfigGetDeviceInfo;  ///< Read source names and target white levels.
  };

  /**
   * @brief Read the SDR white level for a capture output from the Windows display configuration.
   * @param device_name GDI device name reported by DXGI for the capture output.
   * @param api Windows display configuration query functions.
   * @return SDR white in scRGB units, with 200 nits as the fallback.
   */
  float query_sdr_white_scrgb(std::wstring_view device_name, const sdr_white_display_api_t &api = {});

  /**
   * @brief Choose the Windows.Graphics.Capture pixel format.
   * @param high_depth_requested Whether the stream requested a 10-bit encode.
   * @param preserve_hdr_source Whether GPU capture needs to preserve HDR for stream-specific conversion.
   * @return FP16 when requested or preserving HDR, otherwise BGRA8.
   */
  DXGI_FORMAT select_wgc_capture_format(bool high_depth_requested, bool preserve_hdr_source);

  class hwdevice_t;

  /**
   * @brief Cursor position and visibility for the current capture frame.
   */
  struct cursor_t {
    std::vector<std::uint8_t> img_data;  ///< Raw pointer-shape bytes from DXGI output duplication.

    DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info;  ///< Shape info.
    int x;  ///< X.
    int y;  ///< Y.
    bool visible;  ///< Whether the cursor is visible.
  };

  /**
   * @brief Copy a mapped desktop texture into a RAM image in desktop orientation.
   *
   * Source and destination row padding are independent. Quarter turns exchange the source dimensions;
   * the destination dimensions must already describe the rotated desktop.
   *
   * @param source Mapped texture containing the unrotated pixels.
   * @param destination Allocated image in desktop coordinates.
   * @param rotation Clockwise rotation from the source surface to the desktop image.
   */
  void copy_mapped_image(const D3D11_MAPPED_SUBRESOURCE &source, ::platf::img_t &destination, DXGI_MODE_ROTATION rotation);

  /**
   * @brief GPU resources used to render a captured cursor shape.
   */
  class gpu_cursor_t {
  public:
    /**
     * @brief Initialize a cursor viewport with no area and the full depth range.
     */
    gpu_cursor_t() = default;

    /**
     * @brief Update the cursor position and display geometry used for rendering.
     *
     * @param new_topleft_x Cursor left edge in desktop coordinates.
     * @param new_topleft_y Cursor top edge in desktop coordinates.
     * @param new_display_width Captured display width in pixels.
     * @param new_display_height Captured display height in pixels.
     * @param new_display_rotation DXGI rotation applied to the captured display.
     * @param new_visible Whether the cursor should be visible in the frame.
     */
    void set_pos(LONG new_topleft_x, LONG new_topleft_y, LONG new_display_width, LONG new_display_height, DXGI_MODE_ROTATION new_display_rotation, bool new_visible) {
      this->topleft_x = new_topleft_x;
      this->topleft_y = new_topleft_y;
      this->display_width = new_display_width;
      this->display_height = new_display_height;
      this->display_rotation = new_display_rotation;
      this->visible = new_visible;
      update_viewport();
    }

    /**
     * @brief Replace the cursor texture and update its render viewport.
     *
     * @param new_texture_width Cursor texture width in pixels.
     * @param new_texture_height Cursor texture height in pixels.
     * @param new_texture D3D11 cursor texture to render.
     */
    void set_texture(LONG new_texture_width, LONG new_texture_height, texture2d_t &&new_texture) {
      this->texture = std::move(new_texture);
      this->texture_width = new_texture_width;
      this->texture_height = new_texture_height;
      update_viewport();
    }

    /**
     * @brief Recalculate the D3D viewport for the cursor texture.
     */
    void update_viewport() {
      switch (display_rotation) {
        case DXGI_MODE_ROTATION_UNSPECIFIED:
        case DXGI_MODE_ROTATION_IDENTITY:
          cursor_view.TopLeftX = topleft_x;
          cursor_view.TopLeftY = topleft_y;
          cursor_view.Width = texture_width;
          cursor_view.Height = texture_height;
          break;

        case DXGI_MODE_ROTATION_ROTATE90:
          cursor_view.TopLeftX = topleft_y;
          cursor_view.TopLeftY = display_width - texture_width - topleft_x;
          cursor_view.Width = texture_height;
          cursor_view.Height = texture_width;
          break;

        case DXGI_MODE_ROTATION_ROTATE180:
          cursor_view.TopLeftX = display_width - texture_width - topleft_x;
          cursor_view.TopLeftY = display_height - texture_height - topleft_y;
          cursor_view.Width = texture_width;
          cursor_view.Height = texture_height;
          break;

        case DXGI_MODE_ROTATION_ROTATE270:
          cursor_view.TopLeftX = display_height - texture_height - topleft_y;
          cursor_view.TopLeftY = topleft_x;
          cursor_view.Width = texture_height;
          cursor_view.Height = texture_width;
          break;
      }
    }

    texture2d_t texture;  ///< D3D11 texture backing the captured frame.
    LONG texture_width {};  ///< Texture width.
    LONG texture_height {};  ///< Texture height.

    LONG topleft_x {};  ///< Topleft x.
    LONG topleft_y {};  ///< Topleft y.

    LONG display_width {};  ///< Display width.
    LONG display_height {};  ///< Display height.
    DXGI_MODE_ROTATION display_rotation {};  ///< Display rotation.

    shader_res_t input_res;  ///< Input res.

    D3D11_VIEWPORT cursor_view {0, 0, 0, 0, 0.0f, 1.0f};  ///< Cursor view with the full depth range.

    bool visible {};  ///< Whether the cursor is visible.
  };

  /**
   * @brief Shared D3D11/DXGI state used by Windows display capture backends.
   */
  class display_base_t: public display_t {
  public:
    /**
     * @brief Initialize D3D11 desktop duplication for the selected output.
     *
     * @param config Configuration values to apply.
     * @param display_name Display name.
     * @return 0 on success; nonzero or negative platform status on failure.
     */
    int init(const ::video::config_t &config, const std::string &display_name);

    capture_e capture(const push_captured_image_cb_t &push_captured_image_cb, const pull_free_image_cb_t &pull_free_image_cb, bool *cursor) override;

    factory1_t factory;  ///< DXGI factory used to enumerate adapters and outputs.
    adapter_t adapter;  ///< DXGI adapter containing the selected output.
    output_t output;  ///< DXGI output duplicated for capture.
    device_t device;  ///< D3D11 device used for desktop duplication capture.
    device_ctx_t device_ctx;  ///< D3D11 device context used for copy and render operations.
    DXGI_RATIONAL display_refresh_rate;  ///< Display refresh rate.
    int display_refresh_rate_rounded;  ///< Display refresh rate rounded.

    DXGI_MODE_ROTATION display_rotation = DXGI_MODE_ROTATION_UNSPECIFIED;  ///< Display rotation.
    int width_before_rotation;  ///< Width before rotation.
    int height_before_rotation;  ///< Height before rotation.

    int client_frame_rate;  ///< Client frame rate.
    DXGI_RATIONAL client_frame_rate_strict;  ///< Client frame rate strict.

    DXGI_FORMAT capture_format;  ///< Capture format.
    D3D_FEATURE_LEVEL feature_level;  ///< Feature level.

    std::unique_ptr<high_precision_timer> timer = create_high_precision_timer();  ///< Timer.

    /**
     * @brief Enumerates supported d3 DKMT SCHEDULINGPRIORITYCLASS options.
     */
    enum _D3DKMT_SCHEDULINGPRIORITYCLASS {
      D3DKMT_SCHEDULINGPRIORITYCLASS_IDLE,  ///< Idle priority class
      D3DKMT_SCHEDULINGPRIORITYCLASS_BELOW_NORMAL,  ///< Below normal priority class
      D3DKMT_SCHEDULINGPRIORITYCLASS_NORMAL,  ///< Normal priority class
      D3DKMT_SCHEDULINGPRIORITYCLASS_ABOVE_NORMAL,  ///< Above normal priority class
      D3DKMT_SCHEDULINGPRIORITYCLASS_HIGH,  ///< High priority class
      D3DKMT_SCHEDULINGPRIORITYCLASS_REALTIME  ///< Realtime priority class
    };

    using D3DKMT_SCHEDULINGPRIORITYCLASS = _D3DKMT_SCHEDULINGPRIORITYCLASS;  ///< Process scheduling priority class passed to D3DKMT.

    /**
     * @brief Kernel-mode D3DKMT adapter handle.
     */
    using D3DKMT_HANDLE = UINT;

    /**
     * @brief Win32 D3DKMT adapter-open request structure.
     */
    struct _D3DKMT_OPENADAPTERFROMLUID {
      LUID AdapterLuid;  ///< Adapter luid.
      D3DKMT_HANDLE hAdapter;  ///< D3DKMT adapter handle used for low-level display queries.
    };

    using D3DKMT_OPENADAPTERFROMLUID = _D3DKMT_OPENADAPTERFROMLUID;  ///< Adapter-open request passed to D3DKMT.

    /**
     * @brief Win32 D3DKMT WDDM 2.7 capability flags.
     */
    struct _D3DKMT_WDDM_2_7_CAPS {
      union {
        struct
        {
          UINT HwSchSupported : 1;  ///< Whether hardware-accelerated GPU scheduling is supported.
          UINT HwSchEnabled : 1;  ///< Whether hardware-accelerated GPU scheduling is enabled.
          UINT HwSchEnabledByDefault : 1;  ///< Whether hardware scheduling is enabled by default.
          UINT IndependentVidPnVSyncControl : 1;  ///< Whether independent VidPn VSync control is supported.
          UINT Reserved : 28;  ///< Reserved capability bits.
        };

        UINT Value;  ///< Packed representation of the WDDM 2.7 capability flags.
      };
    };

    using D3DKMT_WDDM_2_7_CAPS = _D3DKMT_WDDM_2_7_CAPS;  ///< WDDM 2.7 capability flags returned by D3DKMT.

    /**
     * @brief Win32 D3DKMT adapter information query.
     */
    struct _D3DKMT_QUERYADAPTERINFO {
      D3DKMT_HANDLE hAdapter;  ///< D3DKMT adapter handle used for low-level display queries.
      UINT Type;  ///< Type.
      VOID *pPrivateDriverData;  ///< P private driver data.
      UINT PrivateDriverDataSize;  ///< Private driver data size.
    };

    using D3DKMT_QUERYADAPTERINFO = _D3DKMT_QUERYADAPTERINFO;  ///< Adapter-information query passed to D3DKMT.

    const UINT KMTQAITYPE_WDDM_2_7_CAPS = 70;  ///< Protocol or platform constant for kmtqaitype wddm 2 7 caps.

    /**
     * @brief Win32 D3DKMT adapter-close request structure.
     */
    struct _D3DKMT_CLOSEADAPTER {
      D3DKMT_HANDLE hAdapter;  ///< D3DKMT adapter handle used for low-level display queries.
    };

    using D3DKMT_CLOSEADAPTER = _D3DKMT_CLOSEADAPTER;  ///< Adapter-close request passed to D3DKMT.

    /**
     * @brief Function pointer for setting D3DKMT process scheduling priority.
     */
    using PD3DKMTSetProcessSchedulingPriorityClass = NTSTATUS(WINAPI *)(HANDLE, D3DKMT_SCHEDULINGPRIORITYCLASS);
    /**
     * @brief Function pointer for opening a D3DKMT adapter by LUID.
     */
    using PD3DKMTOpenAdapterFromLuid = NTSTATUS(WINAPI *)(D3DKMT_OPENADAPTERFROMLUID *);
    /**
     * @brief Function pointer for querying D3DKMT adapter information.
     */
    using PD3DKMTQueryAdapterInfo = NTSTATUS(WINAPI *)(D3DKMT_QUERYADAPTERINFO *);
    /**
     * @brief Function pointer for closing a D3DKMT adapter handle.
     */
    using PD3DKMTCloseAdapter = NTSTATUS(WINAPI *)(D3DKMT_CLOSEADAPTER *);

    /**
     * @brief Report whether the active display mode is HDR.
     *
     * @return True when the active display mode is HDR.
     */
    bool is_hdr() override;
    /**
     * @brief Read HDR metadata for the active display mode.
     *
     * @param metadata Output structure populated with HDR metadata.
     * @return True when HDR metadata was written to `metadata`.
     */
    bool get_hdr_metadata(SS_HDR_METADATA &metadata) override;

    /**
     * @brief Convert a DXGI format enum to a diagnostic string.
     *
     * @param format Pixel, audio, or protocol format being converted.
     * @return Static string describing the DXGI format.
     */
    const char *dxgi_format_to_string(DXGI_FORMAT format);
    /**
     * @brief Convert a DXGI colorspace enum to a diagnostic string.
     *
     * @param type DXGI colorspace value reported by the output.
     * @return Static string describing the colorspace.
     */
    const char *colorspace_to_string(DXGI_COLOR_SPACE_TYPE type);
    /**
     * @brief Get supported capture formats.
     *
     * @return Capture formats supported by this display backend.
     */
    virtual std::vector<DXGI_FORMAT> get_supported_capture_formats() = 0;

  protected:
    /**
     * @brief Get pixel pitch.
     *
     * @return Bytes per pixel for the active capture format.
     */
    int get_pixel_pitch() const {
      return (capture_format == DXGI_FORMAT_R16G16B16A16_FLOAT) ? 8 : 4;
    }

    /**
     * @brief Capture a display frame into the provided image object.
     *
     * @param pull_free_image_cb Callback that provides an available image buffer.
     * @param img_out Captured image buffer returned to the streaming pipeline.
     * @param timeout Maximum time to wait for the operation.
     * @param cursor_visible Cursor visible.
     * @return Capture status reported to the streaming pipeline.
     */
    virtual capture_e snapshot(const pull_free_image_cb_t &pull_free_image_cb, std::shared_ptr<platf::img_t> &img_out, std::chrono::milliseconds timeout, bool cursor_visible) = 0;
    /**
     * @brief Release resources associated with the last captured snapshot.
     *
     * @return Capture status after releasing the current snapshot.
     */
    virtual capture_e release_snapshot() = 0;
    /**
     * @brief Finish cursor composition into a RAM-backed image.
     *
     * @param img Image or frame object to read from or populate.
     * @param dummy Unused placeholder required by the interface signature.
     * @return Capture status after finalizing the captured image.
     */
    virtual int complete_img(img_t *img, bool dummy) = 0;
  };

  /**
   * Display component for devices that use software encoders.
   */
  class display_ram_t: public display_base_t {
  public:
    /**
     * @brief Allocate an image buffer compatible with this display backend.
     *
     * @return Allocated img object, or null when unavailable.
     */
    std::shared_ptr<img_t> alloc_img() override;
    /**
     * @brief Populate a fallback image when real capture data is unavailable.
     *
     * @param img Image or frame object to read from or populate.
     * @return Capture status reported to the streaming pipeline.
     */
    int dummy_img(img_t *img) override;
    /**
     * @brief Allocate a tightly packed RAM image in desktop orientation.
     *
     * @param img Image or frame object to read from or populate.
     * @param dummy Whether to allow an unknown capture format for a fallback image.
     * @return 0 on success, or -1 if a real frame's capture format is unknown.
     */
    int complete_img(img_t *img, bool dummy) override;
    /**
     * @brief Get supported capture formats.
     *
     * @return Capture formats supported by this display backend.
     */
    std::vector<DXGI_FORMAT> get_supported_capture_formats() override;

    /**
     * @brief Create AVCodec encode device.
     *
     * @param pix_fmt Sunshine pixel format to convert or allocate for.
     * @return Constructed AVCodec encode device object.
     */
    std::unique_ptr<avcodec_encode_device_t> make_avcodec_encode_device(pix_fmt_e pix_fmt) override;

    /**
     * @brief Check the capture surface and queue its copy for CPU readback.
     * @param src Captured surface in the backend's native orientation.
     * @param expected_width Expected source width before software rotation.
     * @param expected_height Expected source height before software rotation.
     * @param first_frame Whether this backend needs a new staging texture.
     * @return Reinit if the format or size changed, an error on allocation failure, or success.
     */
    capture_e stage_frame(ID3D11Texture2D *src, int expected_width, int expected_height, bool first_frame);

    /**
     * @brief Copy a staged desktop frame into a tightly packed image.
     * @param img Image supplied by the capture pool.
     * @param rotation Rotation still needed to present the desktop upright.
     * @return Success after unmapping the texture, or a capture error.
     */
    capture_e read_frame(img_t &img, DXGI_MODE_ROTATION rotation);

    D3D11_MAPPED_SUBRESOURCE img_info;  ///< CPU mapping information for the captured texture.
    texture2d_t texture;  ///< D3D11 texture backing the captured frame.
  };

  /**
   * Display component for devices that use hardware encoders.
   */
  class display_vram_t: public display_base_t, public std::enable_shared_from_this<display_vram_t> {
  public:
    /**
     * @brief Allocate an image buffer compatible with this display backend.
     *
     * @return Allocated img object, or null when unavailable.
     */
    std::shared_ptr<img_t> alloc_img() override;
    /**
     * @brief Populate a fallback image when real capture data is unavailable.
     *
     * @param img_base Image buffer populated with a fallback frame.
     * @return Capture status reported to the streaming pipeline.
     */
    int dummy_img(img_t *img_base) override;
    /**
     * @brief Finalize a VRAM image after capture or dummy-frame generation.
     *
     * @param img_base Image buffer whose D3D resources are finalized.
     * @param dummy Unused placeholder required by the interface signature.
     * @return Capture status after finalizing the captured image.
     */
    int complete_img(img_t *img_base, bool dummy) override;
    /**
     * @brief Get supported capture formats.
     *
     * @return Capture formats supported by this display backend.
     */
    std::vector<DXGI_FORMAT> get_supported_capture_formats() override;

    bool is_codec_supported(std::string_view name, const ::video::config_t &config) override;

    /**
     * @brief Create AVCodec encode device.
     *
     * @param pix_fmt Sunshine pixel format to convert or allocate for.
     * @return Constructed AVCodec encode device object.
     */
    std::unique_ptr<avcodec_encode_device_t> make_avcodec_encode_device(pix_fmt_e pix_fmt) override;

    /**
     * @brief Create NVENC encode device.
     *
     * @param pix_fmt Sunshine pixel format to convert or allocate for.
     * @return Constructed NVENC encode device object.
     */
    std::unique_ptr<nvenc_encode_device_t> make_nvenc_encode_device(pix_fmt_e pix_fmt) override;

    std::optional<float> hdr_sdr_white_scrgb;  ///< SDR white in scRGB units for an HDR capture session.
    std::atomic<uint32_t> next_image_id;  ///< Next image ID.
  };

  /**
   * Display duplicator that uses the DirectX Desktop Duplication API.
   */
  class duplication_t {
  public:
    dup_t dup;  ///< Desktop Duplication capture session.
    bool has_frame {};  ///< Whether a frame is currently held by the duplication object.
    std::chrono::steady_clock::time_point last_protected_content_warning_time {};  ///< Last protected content warning time.

    /**
     * @brief Initialize WGC capture for the selected display.
     *
     * @param display Display object or identifier associated with the operation.
     * @param config Configuration values to apply.
     * @return 0 on success; nonzero or negative platform status on failure.
     */
    int init(display_base_t *display, const ::video::config_t &config);
    /**
     * @brief Acquire the next frame from the Windows capture backend.
     *
     * @param frame_info Frame info.
     * @param timeout Maximum time to wait for the operation.
     * @param res_p Res p.
     * @return Capture status for the frame acquisition attempt.
     */
    capture_e next_frame(DXGI_OUTDUPL_FRAME_INFO &frame_info, std::chrono::milliseconds timeout, resource_t::pointer *res_p);
    /**
     * @brief Reset the object to its initial empty state.
     *
     * @param dup_p Dup p.
     * @return Reset status.
     */
    capture_e reset(dup_t::pointer dup_p = dup_t::pointer());
    /**
     * @brief Release resources associated with frame.
     *
     * @return Capture status after releasing the current frame.
     */
    capture_e release_frame();

    ~duplication_t();
  };

  /**
   * Display backend that uses DDAPI with a software encoder.
   */
  class display_ddup_ram_t: public display_ram_t {
  public:
    /**
     * @brief Initialize shared D3D capture resources for a RAM frame.
     *
     * @param config Configuration values to apply.
     * @param display_name Display name.
     * @return 0 on success; nonzero or negative platform status on failure.
     */
    int init(const ::video::config_t &config, const std::string &display_name);
    /**
     * @brief Capture a display frame into the provided image object.
     *
     * @param pull_free_image_cb Callback that provides an available image buffer.
     * @param img_out Captured image buffer returned to the streaming pipeline.
     * @param timeout Maximum time to wait for the operation.
     * @param cursor_visible Cursor visible.
     * @return Capture status reported to the streaming pipeline.
     */
    capture_e snapshot(const pull_free_image_cb_t &pull_free_image_cb, std::shared_ptr<platf::img_t> &img_out, std::chrono::milliseconds timeout, bool cursor_visible) override;
    /**
     * @brief Release resources associated with the last captured snapshot.
     *
     * @return Capture status after releasing the current snapshot.
     */
    capture_e release_snapshot() override;

    duplication_t dup;  ///< Desktop Duplication session used to acquire frames.
    cursor_t cursor;  ///< Cursor.
  };

  /**
   * Display backend that uses DDAPI with a hardware encoder.
   */
  class display_ddup_vram_t: public display_vram_t {
  public:
    /**
     * @brief Only reuse the current, verified virtual desktop for dummy-frame encoder probes.
     *
     * @return True if the verified Super Screen capture can serve another probe.
     */
    bool can_reuse_for_probe() override;

    /**
     * @brief Initialize D3D cursor rendering resources for RAM capture.
     *
     * @param config Configuration values to apply.
     * @param display_name Display name.
     * @return 0 on success; nonzero or negative platform status on failure.
     */
    int init(const ::video::config_t &config, const std::string &display_name);
    /**
     * @brief Capture a display frame into the provided image object.
     *
     * @param pull_free_image_cb Callback that provides an available image buffer.
     * @param img_out Captured image buffer returned to the streaming pipeline.
     * @param timeout Maximum time to wait for the operation.
     * @param cursor_visible Cursor visible.
     * @return Capture status reported to the streaming pipeline.
     */
    capture_e snapshot(const pull_free_image_cb_t &pull_free_image_cb, std::shared_ptr<platf::img_t> &img_out, std::chrono::milliseconds timeout, bool cursor_visible) override;
    /**
     * @brief Release resources associated with the last captured snapshot.
     *
     * @return Capture status after releasing the current snapshot.
     */
    capture_e release_snapshot() override;

    duplication_t dup;  ///< Desktop Duplication session used to acquire frames.
    sampler_state_t sampler_linear;  ///< Sampler linear.

    blend_t blend_alpha;  ///< Blend alpha.
    blend_t blend_invert;  ///< Blend invert.
    blend_t blend_disable;  ///< Blend disable.

    ps_t cursor_ps;  ///< Cursor ps.
    ps_t cursor_ps_sdr_white;  ///< Alpha cursor shader for an HDR desktop captured for SDR.
    vs_t cursor_vs;  ///< Cursor vs.

    gpu_cursor_t cursor_alpha;  ///< Cursor alpha.
    gpu_cursor_t cursor_xor;  ///< Cursor xor.

    texture2d_t old_surface_delayed_destruction;  ///< Old surface delayed destruction.
    uint64_t desktop_version = 0;  ///< Generation of the clean desktop used for cursor composition.
    uint64_t image_version = 0;  ///< Incremented on every write, including cursor-only changes.
    std::chrono::steady_clock::time_point old_surface_timestamp;  ///< Old surface timestamp.
    std::variant<std::monostate, texture2d_t, std::shared_ptr<platf::img_t>> last_frame_variant;  ///< Last frame variant.
  };

  /**
   * Display duplicator that uses the Windows.Graphics.Capture API.
   */
  class wgc_capture_t {
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice uwp_device {nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureItem item {nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool frame_pool {nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession capture_session {nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame produced_frame {nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame consumed_frame {nullptr};
    SRWLOCK frame_lock = SRWLOCK_INIT;
    CONDITION_VARIABLE frame_present_cv;

    void on_frame_arrived(winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool const &sender, winrt::Windows::Foundation::IInspectable const &);

  public:
    wgc_capture_t();
    ~wgc_capture_t();

    /**
     * @brief Initialize the Windows.Graphics.Capture frame pool and session.
     *
     * @param display Display object or identifier associated with the operation.
     * @param format Capture format used by the frame pool.
     * @return 0 on success; nonzero or negative platform status on failure.
     */
    int init(display_base_t *display, DXGI_FORMAT format);
    /**
     * @brief Acquire the next frame from the Windows capture backend.
     *
     * @param timeout Maximum time to wait for the operation.
     * @param out Output object populated by the operation.
     * @param out_time Steady-clock timestamp associated with the acquired frame.
     * @return Capture status for the frame acquisition attempt.
     */
    capture_e next_frame(std::chrono::milliseconds timeout, ID3D11Texture2D **out, std::chrono::steady_clock::time_point &out_time);
    /**
     * @brief Release resources associated with frame.
     *
     * @return Capture status after releasing the current frame.
     */
    capture_e release_frame();
    /**
     * @brief Enable or disable cursor composition in Windows.Graphics.Capture frames.
     *
     * @param cursor_visible Whether the cursor should be included in captured frames.
     * @return Zero when the cursor visibility state was accepted by the capture session.
     */
    int set_cursor_visible(bool cursor_visible);
  };

  /**
   * Display backend that uses Windows.Graphics.Capture with a software encoder.
   */
  class display_wgc_ram_t: public display_ram_t {
    wgc_capture_t dup;

  public:
    /**
     * @brief Initialize shared D3D capture resources for a GPU frame.
     *
     * @param config Configuration values to apply.
     * @param display_name Display name.
     * @return 0 on success; nonzero or negative platform status on failure.
     */
    int init(const ::video::config_t &config, const std::string &display_name);
    /**
     * @brief Capture a display frame into the provided image object.
     *
     * @param pull_free_image_cb Callback that provides an available image buffer.
     * @param img_out Captured image buffer returned to the streaming pipeline.
     * @param timeout Maximum time to wait for the operation.
     * @param cursor_visible Cursor visible.
     * @return Capture status reported to the streaming pipeline.
     */
    capture_e snapshot(const pull_free_image_cb_t &pull_free_image_cb, std::shared_ptr<platf::img_t> &img_out, std::chrono::milliseconds timeout, bool cursor_visible) override;
    /**
     * @brief Release resources associated with the last captured snapshot.
     *
     * @return Capture status after releasing the current snapshot.
     */
    capture_e release_snapshot() override;
  };

  /**
   * Display backend that uses Windows.Graphics.Capture with a hardware encoder.
   */
  class display_wgc_vram_t: public display_vram_t {
    wgc_capture_t dup;

  public:
    /**
     * @brief Initialize Windows Graphics Capture frame-pool resources.
     *
     * @param config Configuration values to apply.
     * @param display_name Display name.
     * @return 0 on success; nonzero or negative platform status on failure.
     */
    int init(const ::video::config_t &config, const std::string &display_name);
    /**
     * @brief Capture a display frame into the provided image object.
     *
     * @param pull_free_image_cb Callback that provides an available image buffer.
     * @param img_out Captured image buffer returned to the streaming pipeline.
     * @param timeout Maximum time to wait for the operation.
     * @param cursor_visible Cursor visible.
     * @return Capture status reported to the streaming pipeline.
     */
    capture_e snapshot(const pull_free_image_cb_t &pull_free_image_cb, std::shared_ptr<platf::img_t> &img_out, std::chrono::milliseconds timeout, bool cursor_visible) override;
    /**
     * @brief Release resources associated with the last captured snapshot.
     *
     * @return Capture status after releasing the current snapshot.
     */
    capture_e release_snapshot() override;
  };
}  // namespace platf::dxgi
