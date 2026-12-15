/**
 * @file shaders.inc
 * @brief Windows shader outputs, source stems, and compilation modes shared with the build tool.
 */
SHADER(convert_yuv420_packed_uv_type0_ps, convert_yuv420_packed_uv_type0_ps, pixel)  ///< Type 0 interleaved chroma conversion.
SHADER(convert_yuv420_packed_uv_type0_ps_linear, convert_yuv420_packed_uv_type0_ps_linear, pixel)  ///< Type 0 interleaved chroma conversion from linear RGB.
SHADER(convert_yuv420_packed_uv_type0_ps_perceptual_quantizer, convert_yuv420_packed_uv_type0_ps_perceptual_quantizer, pixel)  ///< Type 0 interleaved chroma conversion to PQ.
SHADER(convert_yuv420_packed_uv_type0_ps_tone_mapped, convert_yuv420_packed_uv_type0_ps_linear, tone_mapped)  ///< Type 0 interleaved chroma conversion with SDR tone mapping.
SHADER(convert_yuv420_packed_uv_type0_vs, convert_yuv420_packed_uv_type0_vs, vertex)  ///< Type 0 interleaved chroma vertex coordinates.
SHADER(convert_yuv420_packed_uv_type0s_ps, convert_yuv420_packed_uv_type0s_ps, pixel)  ///< Type 0s interleaved chroma conversion.
SHADER(convert_yuv420_packed_uv_type0s_ps_linear, convert_yuv420_packed_uv_type0s_ps_linear, pixel)  ///< Type 0s interleaved chroma conversion from linear RGB.
SHADER(convert_yuv420_packed_uv_type0s_ps_perceptual_quantizer, convert_yuv420_packed_uv_type0s_ps_perceptual_quantizer, pixel)  ///< Type 0s interleaved chroma conversion to PQ.
SHADER(convert_yuv420_packed_uv_type0s_ps_tone_mapped, convert_yuv420_packed_uv_type0s_ps_linear, tone_mapped)  ///< Type 0s interleaved chroma conversion with SDR tone mapping.
SHADER(convert_yuv420_packed_uv_type0s_vs, convert_yuv420_packed_uv_type0s_vs, vertex)  ///< Type 0s interleaved chroma vertex coordinates.
SHADER(convert_yuv420_planar_y_ps, convert_yuv420_planar_y_ps, pixel)  ///< 4:2:0 luma conversion.
SHADER(convert_yuv420_planar_y_ps_linear, convert_yuv420_planar_y_ps_linear, pixel)  ///< 4:2:0 luma conversion from linear RGB.
SHADER(convert_yuv420_planar_y_ps_perceptual_quantizer, convert_yuv420_planar_y_ps_perceptual_quantizer, pixel)  ///< 4:2:0 luma conversion to PQ.
SHADER(convert_yuv420_planar_y_ps_tone_mapped, convert_yuv420_planar_y_ps_linear, tone_mapped)  ///< 4:2:0 luma conversion with SDR tone mapping.
SHADER(convert_yuv420_planar_y_vs, convert_yuv420_planar_y_vs, vertex)  ///< 4:2:0 luma vertex coordinates.
SHADER(convert_yuv444_packed_ayuv_ps, convert_yuv444_packed_ayuv_ps, pixel)  ///< Packed AYUV conversion.
SHADER(convert_yuv444_packed_ayuv_ps_linear, convert_yuv444_packed_ayuv_ps_linear, pixel)  ///< Packed AYUV conversion from linear RGB.
SHADER(convert_yuv444_packed_ayuv_ps_tone_mapped, convert_yuv444_packed_ayuv_ps_linear, tone_mapped)  ///< Packed AYUV conversion with SDR tone mapping.
SHADER(convert_yuv444_packed_vs, convert_yuv444_packed_vs, vertex)  ///< Packed 4:4:4 vertex coordinates.
SHADER(convert_yuv444_planar_ps, convert_yuv444_planar_ps, pixel)  ///< Planar 4:4:4 conversion.
SHADER(convert_yuv444_planar_ps_linear, convert_yuv444_planar_ps_linear, pixel)  ///< Planar 4:4:4 conversion from linear RGB.
SHADER(convert_yuv444_planar_ps_perceptual_quantizer, convert_yuv444_planar_ps_perceptual_quantizer, pixel)  ///< Planar 4:4:4 conversion to PQ.
SHADER(convert_yuv444_planar_ps_tone_mapped, convert_yuv444_planar_ps_linear, tone_mapped)  ///< Planar 4:4:4 conversion with SDR tone mapping.
SHADER(convert_yuv444_packed_y410_ps, convert_yuv444_packed_y410_ps, pixel)  ///< Packed Y410 conversion.
SHADER(convert_yuv444_packed_y410_ps_linear, convert_yuv444_packed_y410_ps_linear, pixel)  ///< Packed Y410 conversion from linear RGB.
SHADER(convert_yuv444_packed_y410_ps_perceptual_quantizer, convert_yuv444_packed_y410_ps_perceptual_quantizer, pixel)  ///< Packed Y410 conversion to PQ.
SHADER(convert_yuv444_packed_y410_ps_tone_mapped, convert_yuv444_packed_y410_ps_linear, tone_mapped)  ///< Packed Y410 conversion with SDR tone mapping.
SHADER(convert_yuv444_planar_vs, convert_yuv444_planar_vs, vertex)  ///< Planar 4:4:4 vertex coordinates.
SHADER(cursor_ps, cursor_ps, pixel)  ///< Cursor composition.
SHADER(cursor_ps_normalize_white, cursor_ps_normalize_white, pixel)  ///< Cursor composition with white-level normalization.
SHADER(cursor_vs, cursor_vs, vertex)  ///< Cursor vertex coordinates.
SHADER(frame_change_cs, frame_change_cs, compute)  ///< Desktop change classification.
SHADER(local_update_cs, local_update_cs, compute)  ///< Legacy drawing extraction.
SHADER(adaptive_update_cs, adaptive_update_cs, compute)  ///< Adaptive drawing and damage detection.
SHADER(pattern_update_cs, pattern_update_cs, compute)  ///< Repeated bitmap verification.
SHADER(hdr_update_cs, hdr_update_cs, compute)  ///< Exact RGB10 PQ drawing extraction.
