// The fixed HLSL text at the end of every translated pixel shader: alpha test, D3D9 fixed-function fog (SM1-2) and the
// [port] dither. It reads the push block translate.cpp declares (XlatPush PC); interpreter.cpp run_ps() mirrors it.
#pragma once

namespace alamo::shaderxlat {

// [port] engine/materials/shaders/dither.hlsli, by the push flags' bits per channel.
inline constexpr const char* kDither = R"(uint xl_dither_hash(uint v) {
    uint s = v * 747796405u + 2891336453u;
    uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
    return (w >> 22u) ^ w;
}
float4 xl_dither(float4 c, float4 vpos) {
    uint bits = (PC.Flags >> 4) & 15u;
    if (bits != 0u) {
        uint2 p = uint2(vpos.xy);
        float u = float(xl_dither_hash(p.x ^ xl_dither_hash(p.y)) >> 8u) * (1.0 / 16777216.0);
        c.xyz += (u - 0.5) * (0.9 / float((1u << bits) - 1u));
    }
    return c;
}
)";

inline constexpr const char* kEpilogue = R"(float4 xl_epilogue(float4 c, float fog, float4 vpos) {
    if (PC.AlphaFunc < 7u) {
        uint a = (uint)floor(saturate(c.w) * 255.0 + 0.5);
        uint r = PC.AlphaRef;
        bool pass = false;
        if (PC.AlphaFunc == 1u) pass = a < r;
        else if (PC.AlphaFunc == 2u) pass = a == r;
        else if (PC.AlphaFunc == 3u) pass = a <= r;
        else if (PC.AlphaFunc == 4u) pass = a > r;
        else if (PC.AlphaFunc == 5u) pass = a != r;
        else if (PC.AlphaFunc == 6u) pass = a >= r;
        if (!pass) discard;
    }
    if ((PC.Flags & 1u) != 0u) {
        uint mode = (PC.Flags >> 1) & 3u;
        float f = saturate(fog);
        if (mode != 0u) {
            float d = vpos.z;
            if (mode == 1u) f = exp(-(d * PC.FogParams.z));
            else if (mode == 2u) f = exp(-((d * PC.FogParams.z) * (d * PC.FogParams.z)));
            else f = (PC.FogParams.y - d) / (PC.FogParams.y - PC.FogParams.x);
            f = saturate(f);
        }
        c.xyz = PC.FogColor.xyz + f * (c.xyz - PC.FogColor.xyz);
    }
    return xl_dither(c, vpos);
}
)";

inline constexpr const char* kEpilogue3 = R"(float4 xl_epilogue(float4 c, float4 vpos) {
    if (PC.AlphaFunc < 7u) {
        uint a = (uint)floor(saturate(c.w) * 255.0 + 0.5);
        uint r = PC.AlphaRef;
        bool pass = false;
        if (PC.AlphaFunc == 1u) pass = a < r;
        else if (PC.AlphaFunc == 2u) pass = a == r;
        else if (PC.AlphaFunc == 3u) pass = a <= r;
        else if (PC.AlphaFunc == 4u) pass = a > r;
        else if (PC.AlphaFunc == 5u) pass = a != r;
        else if (PC.AlphaFunc == 6u) pass = a >= r;
        if (!pass) discard;
    }
    return xl_dither(c, vpos);
}
)";

}  // namespace alamo::shaderxlat
