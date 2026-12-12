// Count changes since the previous capture for the idle policy. Independently
// compact every difference from the last *video* frame, including cursor erasure.
Texture2D<float4> current_image : register(t0);
Texture2D<float4> previous_image : register(t1);
Texture2D<float4> video_image : register(t2);
RWBuffer<uint> results : register(u0);
groupshared uint dirty;
groupshared uint changed;
groupshared uint slot;

[numthreads(16, 16, 1)]
void main_cs(uint3 pixel : SV_DispatchThreadID, uint index : SV_GroupIndex)
{
    if (index == 0) {
        dirty = 0;
        changed = 0;
        slot = 96;
    }
    GroupMemoryBarrierWithGroupSync();

    uint width, height;
    current_image.GetDimensions(width, height);
    uint rgba = 0;
    if (pixel.x < width && pixel.y < height) {
        float3 rgb = current_image[pixel.xy].rgb;
        if (any(rgb != previous_image[pixel.xy].rgb))
            InterlockedOr(dirty, 1);
        if (any(rgb != video_image[pixel.xy].rgb)) {
            InterlockedOr(changed, 1);
            uint3 color = uint3(round(saturate(rgb) * 255.0));
            rgba = color.r | (color.g << 8) | (color.b << 16) | 0xff000000;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (index == 0) {
        if (dirty != 0)
            InterlockedAdd(results[0], 1);
        if (changed != 0) {
            InterlockedAdd(results[1], 1, slot);
            if (slot < 96)
                results[2 + slot * 257] = (pixel.y << 16) | pixel.x;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (slot < 96)
        results[3 + slot * 257 + index] = rgba;
}
