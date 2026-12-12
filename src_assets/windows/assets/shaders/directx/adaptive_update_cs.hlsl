// One record per 16x16 group, regardless of how many groups changed. The first
// 256 tile indices are also listed to avoid scanning the grid on sparse edits.
// Only mixed regions use the bounded RGBA arena. Coordinates are inclusive.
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

[numthreads(16, 16, 1)]
void main_cs(uint3 pixel : SV_DispatchThreadID, uint index : SV_GroupIndex, uint3 group : SV_GroupID)
{
    if (index == 0) {
        dirty = bounds = changed = largest = 0;
        smallest = 0xffffffff;
        destination = 0;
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

        if (any(rgb != video_image[pixel.xy].rgb)) {
            uint3 color = uint3(round(saturate(rgb) * 255.0));
            rgba = color.r | (color.g << 8) | (color.b << 16) | 0xff000000;
            InterlockedOr(bounds, (1u << x) | (65536u << y));
            InterlockedAdd(changed, 1);
            InterlockedMin(smallest, rgba);
            InterlockedMax(largest, rgba);
        }
    }
    GroupMemoryBarrierWithGroupSync();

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
        if (pixel.x == 0 && pixel.y == 0) {
            uint3 origin = uint3(round(saturate(current_image[uint2(0, 0)].rgb) * 255.0));
            results[4] = origin.r | (origin.g << 8) | (origin.b << 16) | 0xff000000;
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
            if (smallest != largest || changed != area) {
                uint offset;
                InterlockedAdd(results[2], area, offset);
                info = offset + 1;
                if (offset + area <= 16384)
                    destination = 261 + 2 * grid + offset;
            }
            results[261 + 2 * tile] = left | (top << 4) | ((span - 1) << 8) | ((lines - 1) << 12);
            results[262 + 2 * tile] = info;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (destination != 0 && x - left < span && y - top < lines)
        results[destination + (y - top) * span + x - left] = rgba;
}
