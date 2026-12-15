// One record per 16x16 group, regardless of how many groups changed. The first
// 256 tile indices are also listed to avoid scanning the grid on sparse edits.
// Only mixed regions use the bounded RGBA arena. Coordinates are inclusive.
#ifdef HDR_UPDATES
#include "include/common.hlsl"
#endif

// Use the same primary conversion, 80-nit scRGB scale and PQ curve as the video.
uint opaque_pixel(float3 rgb)
{
#ifdef HDR_UPDATES
    uint3 c = uint3(round(scRGBTo2100PQ(rgb) * 1023.0));
    return c.r | (c.g << 10) | (c.b << 20) | 0xc0000000u;
#else
    uint3 c = uint3(round(saturate(rgb) * 255.0));
    return c.r | (c.g << 8) | (c.b << 16) | 0xff000000;
#endif
}

// The overlay carries output samples. Keep FP16 conversion damage separate so
// that a video fallback always sees the exact current scRGB surface.
uint changed_pixel(float3 rgb, float3 base)
{
    if (!any(rgb != base))
        return 0;
    uint value = opaque_pixel(rgb);
#ifdef HDR_UPDATES
    if (value == opaque_pixel(base))
        return 0;
#endif
    return value;
}

Texture2D<float4> current_image : register(t0);
Texture2D<float4> previous_image : register(t1);
Texture2D<float4> video_image : register(t2);
RWBuffer<uint> results : register(u0);

groupshared uint dirty;
groupshared uint bounds;
groupshared uint changed;
groupshared uint smallest;
groupshared uint largest;
groupshared uint destination;
groupshared uint left;
groupshared uint top;
groupshared uint span;
groupshared uint lines;
#ifdef PATTERN_UPDATES
groupshared uint samples[256];
groupshared uint different;

// Compare the drawing, including its transparent holes, not just the visible colors.
uint overlay_pixel(uint2 p)
{
    return changed_pixel(current_image[p].rgb, video_image[p].rgb);
}
#endif

[numthreads(16, 16, 1)]
void main_cs(uint3 pixel : SV_DispatchThreadID, uint index : SV_GroupIndex, uint3 group : SV_GroupID)
{
    if (index == 0) {
        dirty = bounds = changed = largest = 0;
        smallest = 0xffffffff;
        destination = 0;
#ifdef PATTERN_UPDATES
        different = 0;
#endif
    }
    GroupMemoryBarrierWithGroupSync();

    uint width, height;
    current_image.GetDimensions(width, height);
    uint columns = (width + 15) >> 4;
    uint grid = columns * ((height + 15) >> 4);
    uint x = index & 15, y = index >> 4;
    uint rgba = 0;
    if (pixel.x < width && pixel.y < height) {
        float3 rgb = current_image[pixel.xy].rgb;
        uint flags = any(rgb != previous_image[pixel.xy].rgb) ? 1 : 0;
        if (any(rgb != current_image[uint2(0, 0)].rgb))
            flags |= 2;
        if (flags != 0)
            InterlockedOr(dirty, flags);

        rgba = changed_pixel(rgb, video_image[pixel.xy].rgb);
        if (rgba != 0) {
            InterlockedOr(bounds, (1u << x) | (65536u << y));
            InterlockedAdd(changed, 1);
            InterlockedMin(smallest, rgba);
            InterlockedMax(largest, rgba);
        }
    }
#ifdef PATTERN_UPDATES
    samples[index] = rgba;
#endif
    GroupMemoryBarrierWithGroupSync();

#ifdef PATTERN_UPDATES
    // A copy is valid only if all 256 positions match. The first tile of
    // each run supplies its literal samples, so no GPU group depends on another.
    if (changed != 0 && (smallest != largest || changed < 256)) {
        uint mismatch = 0;
        uint first_x = firstbitlow(bounds & 65535);
        uint first_y = firstbitlow(bounds >> 16);
        if (x >= first_x && x <= firstbithigh(bounds & 65535) && rgba != samples[16 * y + first_x])
            mismatch |= 1;
        if (y >= first_y && y <= firstbithigh(bounds >> 16) && rgba != samples[16 * first_y + x])
            mismatch |= 2;
        if (group.x == 0 || rgba != overlay_pixel(pixel.xy - uint2(16, 0)))
            mismatch |= 4;
        if (group.y == 0 || rgba != overlay_pixel(pixel.xy - uint2(0, 16)))
            mismatch |= 8;
        if (mismatch != 0)
            InterlockedOr(different, mismatch);
    }
    GroupMemoryBarrierWithGroupSync();
#endif

    if (index == 0) {
        if ((dirty & 1) != 0) {
            InterlockedAdd(results[0], 1);
            // Track changed columns and rows within each 256x256 area. Include
            // restoration to the video base, even when the new layer is empty.
            uint cell = (group.y >> 4) * ((width + 255) >> 8) + (group.x >> 4);
            uint mask = (1u << (group.x & 15)) | (65536u << (group.y & 15));
            InterlockedOr(results[261 + 2 * grid + 16384 + cell], mask);
        }
        if ((dirty & 2) != 0)
            InterlockedOr(results[3], 1);
#ifdef PATTERN_UPDATES
        // Bit zero identifies non-uniform screens. The other bits count opaque pixels.
        // Even the largest D3D11 texture fits in 31 bits.
        if (changed != 0)
            InterlockedAdd(results[3], changed << 1);
#endif
        if (pixel.x == 0 && pixel.y == 0) {
            results[4] = opaque_pixel(current_image[uint2(0, 0)].rgb);
        }
        if (changed != 0) {
            uint tile = group.y * columns + group.x;
            uint slot;
            InterlockedAdd(results[1], 1, slot);
            if (slot < 256)
                results[5 + slot] = tile;
            left = firstbitlow(bounds & 65535);
            top = firstbitlow(bounds >> 16);
            span = firstbithigh(bounds & 65535) + 1 - left;
            lines = firstbithigh(bounds >> 16) + 1 - top;
            uint area = span * lines;
            uint info = smallest;
            uint flags = 0;
            uint edges = left | (top << 4) | ((span - 1) << 8) | ((lines - 1) << 12);
#ifdef PATTERN_UPDATES
            if (smallest != largest || changed != area) {
                flags = 15 & ~different;
                if ((flags & 1) != 0)
                    span = 1;
                if ((flags & 2) != 0)
                    lines = 1;
            } else if (changed < 256) {
                // Separated dots and lines can have a solid crop and transparent margins.
                flags = 12 & ~different;
            }
#endif
            if (smallest != largest || changed != area) {
                if ((flags & 12) != 0) {
                    info = 1; // The host resolves the earlier tile's offset in scan order.
                } else {
                    uint offset;
                    InterlockedAdd(results[2], span * lines, offset);
                    info = offset + 1;
                    if (offset + span * lines <= 16384)
                        destination = 261 + 2 * grid + offset;
                }
            }
            results[261 + 2 * tile] = edges | (flags << 16);
            results[262 + 2 * tile] = info;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (destination != 0 && x - left < span && y - top < lines)
        results[destination + (y - top) * span + x - left] = rgba;
}
