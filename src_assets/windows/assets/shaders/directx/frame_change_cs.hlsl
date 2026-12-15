// Compare the same RGB inputs seen by the conversion shaders, including cursor composition.
// Count changed 16x16 groups. Even a single changed channel prevents a duplicate decision.
Texture2D<float4> current_image : register(t0);
Texture2D<float4> previous_image : register(t1);
RWBuffer<uint> changed_groups : register(u0);
groupshared uint dirty;

[numthreads(16, 16, 1)]
void main_cs(uint3 pixel : SV_DispatchThreadID, uint index : SV_GroupIndex)
{
    if (index == 0) dirty = 0;
    GroupMemoryBarrierWithGroupSync();

    uint width, height;
    current_image.GetDimensions(width, height);
    if (pixel.x < width && pixel.y < height &&
        any(current_image[pixel.xy].rgb != previous_image[pixel.xy].rgb)) {
        InterlockedOr(dirty, 1);
    }

    GroupMemoryBarrierWithGroupSync();
    if (index == 0 && dirty != 0) {
        InterlockedAdd(changed_groups[0], 1);
        // A matching HDR video surface can restrict its P010 conversion even
        // when the receiver cannot display independent 10-bit drawings.
        uint words;
        changed_groups.GetDimensions(words);
        if (words > 1) {
            uint cell = (pixel.y >> 8) * ((width + 255) >> 8) + (pixel.x >> 8);
            uint mask = (1u << ((pixel.x >> 4) & 15)) | (65536u << ((pixel.y >> 4) & 15));
            InterlockedOr(changed_groups[1 + cell], mask);
        }
    }
}
