// alamo_render output gamma [port] (the original sets the device gamma ramp, legacy docs/re/TERRAIN_WATER_POST.md 4.6: Options > Gamma;
// render/src/gamma.cpp). One full-screen triangle (no vertex buffer): the finished frame -> the swapchain image, each colour
// channel raised to Params.x (= 1 / gamma, > 1 darkens, < 1 brightens), alpha unchanged. The result is dithered by
// Params.y (dither.hlsli): pow() of an 8-bit frame lands between 8-bit levels, and rounding them all one way bands.
// A target of another size (a 4:3 frame on a wide window) gets the frame stretched as a linear blit does, from the four
// nearest texels after the pow(): the hardware filter would mix them before it.
#include "dither.hlsli"

struct GammaPush {
    float4 Texel;   // 1 / frame width, 1 / frame height, frame width / target width, frame height / target height
    float4 Params;  // x exponent (1 / gamma), y dither step (0: none)
};
[[vk::push_constant]] GammaPush PC;

[[vk::combinedImageSampler]][[vk::binding(0, 0)]] Texture2D<float4> SrcTex;
[[vk::combinedImageSampler]][[vk::binding(0, 0)]] SamplerState SrcSmp;  // point, clamped

float4 VSMain(uint id : SV_VertexID) : SV_Position {
    const float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * 2.0 - 1.0, 0.0, 1.0);
}

float4 GammaTexel(float2 uv) {
    const float4 c = SrcTex.SampleLevel(SrcSmp, uv, 0);
    return float4(pow(saturate(c.rgb), PC.Params.x), c.a);
}

float4 PSMain(float4 pos : SV_Position) : SV_Target {
    const float2 texel = PC.Texel.xy, scale = PC.Texel.zw;
    float4 c;
    if (all(scale == 1.0)) {
        c = GammaTexel(pos.xy * texel);
    } else {
        const float2 p = pos.xy * scale - 0.5;
        const float2 f = frac(p), uv = (floor(p) + 0.5) * texel;
        c = lerp(lerp(GammaTexel(uv), GammaTexel(uv + float2(texel.x, 0.0)), f.x),
                 lerp(GammaTexel(uv + float2(0.0, texel.y)), GammaTexel(uv + texel), f.x), f.y);
    }
    return float4(DitherUnorm(c.rgb, pos.xy, PC.Params.y), c.a);
}
