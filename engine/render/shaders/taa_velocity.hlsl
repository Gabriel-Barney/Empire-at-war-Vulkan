// alamo_render TAA object motion [port] (render/src/taa.cpp, taa.hlsl).
// Re-draws the opaque items of instances that moved since the last TAA frame into an RGBA16F target, depth-tested
// (less-or-equal, no write) against the finished scene depth so only the visible surface of a mover is written:
//   rg = how far that surface point was from this pixel in the previous frame's image (pixels, +y down), b = its view
//   distance there, a = 1.
// Half floats hold these to 1/2048 of their value: a move of 100 pixels to 1/32 pixel, the distance far inside the
// resolve's 3 % disocclusion threshold. An absolute uv would be off by a pixel at 4K, an NDC depth (all near 1) useless.
// The resolve reads it at the nearest-depth pixel of each 3x3 neighbourhood in place of the camera-only reprojection.
//
// Uses the scene build's hot set 0 (FrameCB, DrawData, bones: common.hlsli twin) for the item's world matrix or the
// rigid-skin bone, so every item of the build - translated or not - is covered. The mover's own motion arrives as
// Prev = previous view-projection x (previous world x inverse current world) of the instance, so the mover is moved back
// rigidly (its skeleton animation is not: that stays with the clip).
// SKINNED: vertex layout with the palette index in NORMAL.w (RSkin*); otherwise the static layout (no NORMAL read).

#include "taa_common.hlsli"

[[vk::binding(0, 0)]] cbuffer FrameCB {
    float4 View[4];
    float4 Proj[4];
    float4 ViewProjEye[4];
    float4 ViewInv[4];
    float4 EyePos;
};

struct DrawData {
    float4 World[3];
    float4 LightScale;
    uint MaterialIndex;
    uint BoneBase;
    uint Flags;
    uint Pad;
};
struct BoneMatrix {
    float4 R0;
    float4 R1;
    float4 R2;
};
[[vk::binding(1, 0)]] StructuredBuffer<DrawData> Draws;
[[vk::binding(3, 0)]] StructuredBuffer<BoneMatrix> Bones;

struct VelPush {
    float4 Prev[4];   // world -> previous clip (previous view-projection x the instance's motion), register rows
    uint DrawIndex;   // the item's DrawData / bone slot
    float PixelX;     // clip offset of the translated draws (Renderer::translated_pixel_offset), 0 for the others
    float PixelY;
    uint Pad;
    float4 Size;      // target width, height, unused
    float4 DepthPrev; // the previous frame's camera (taa.hlsl TaaPush::DepthPrev)
};
[[vk::push_constant]] VelPush PC;

// Depth nudge towards the camera (NDC): the scene's own shaders round differently from this one. The most, about 5.3e-6, is a
// translated skinned effect, which goes through world space, far from the origin of a map with a near clip of 1 (#2117).
static const float kDepthBias = 6e-6;

struct VSIn {
    [[vk::location(0)]] float3 Pos : POSITION;
#ifdef SKINNED
    [[vk::location(1)]] float4 Normal : NORMAL;
#endif
};
struct VSOut {
    float4 Pos : SV_Position;
    float4 Prev : TEXCOORD0;
};

VSOut VSMain(VSIn i) {
    const DrawData d = Draws[PC.DrawIndex];
    const float4 p1 = float4(i.Pos, 1.0);
    float4 r0, r1, r2;
#ifdef SKINNED
    const BoneMatrix b = Bones[d.BoneBase + (uint)max(i.Normal.w, 0.0)];
    r0 = b.R0; r1 = b.R1; r2 = b.R2;
#else
    r0 = d.World[0]; r1 = d.World[1]; r2 = d.World[2];
#endif
    const float4 w = float4(dot(r0, p1), dot(r1, p1), dot(r2, p1), 1.0);
    VSOut o;
    const float4 e = float4(w.xyz - EyePos.xyz, 1.0);  // as WorldToClip() in common.hlsli
    o.Pos = float4(dot(ViewProjEye[0], e), dot(ViewProjEye[1], e), dot(ViewProjEye[2], e), dot(ViewProjEye[3], e));
    o.Pos.xy += float2(PC.PixelX, PC.PixelY) * o.Pos.w;
    o.Pos.z -= kDepthBias * o.Pos.w;
    o.Prev = float4(dot(PC.Prev[0], w), dot(PC.Prev[1], w), dot(PC.Prev[2], w), dot(PC.Prev[3], w));
    o.Prev.xy += float2(PC.PixelX, PC.PixelY) * o.Prev.w;
    return o;
}

float4 PSMain(VSOut i) : SV_Target0 {
    if (i.Prev.w <= 1e-6) return float4(0.0, 0.0, 0.0, 0.0);  // behind the previous camera: no vector
    const float3 n = i.Prev.xyz / i.Prev.w;
    const float2 prev = float2(n.x * 0.5 + 0.5, 0.5 - n.y * 0.5) * PC.Size.xy;
    return float4(clamp(prev - i.Pos.xy, -kHalfMax, kHalfMax), min(LinearDepth(PC.DepthPrev, n.z), kHalfMax), 1.0);
}
