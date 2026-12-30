// [port] Screen-space ambient occlusion (render/src/ssao.cpp). The original game has no AO; this is a port
// option, off by default (RecordOptions::ambient_occlusion). Depth only (no normals buffer: the materials are
// the translated original shaders): view-space positions and face normals are rebuilt from the scene depth.
//   PSAo    : half-res ground truth AO (GTAO, Jimenez et al. 2016, "Practical Realtime Strategies for Accurate Indirect
//             Occlusion") from the full-res scene depth: the cosine-weighted visibility between the horizons of kSlices
//             slices through the view direction. Out: (visibility, view distance; 0 = sky).
//   PSBlur  : separable blur that follows the surface (edges stay sharp).
//   PSApply : depth-aware bilinear upsample to full res; 1 - Strength x (1 - visibility), written to the scene
//             colour with a ZERO / SRC_COLOR blend (RGB only).
// Adapted from Intel's XeGTAO (Copyright (C) 2016-2021, Intel Corporation; MIT, render/third_party/xegtao/LICENSE.txt):
// the sample distribution, the falloff and the noise. Here it runs in fragment passes at half resolution without depth
// mips, and the visibility is divided by that of an open plane over the same slices.
// Pixel coordinates come from SV_Position: row 0 = top of the screen = NDC y +1 (the scene's Y-flipped viewport).

struct AoPush {
    float4 Proj0;   // p00, p11, p02, p12 of the projection (column-vector rows)
    float4 Proj1;   // p03, p13, p22, p23
    float4 Proj2;   // p32, p33, depth of empty pixels (the clear value), unused
    float4 Params;  // Radius (world units), Strength, max radius (depth-texture pixels), unused
    float4 Size;    // depth texture width, height; AO target width, height
    float2 Blur;    // blur direction x, y (AO texels)
};
[[vk::push_constant]] AoPush PC;

[[vk::combinedImageSampler]][[vk::binding(0, 0)]] Texture2D<float> DepthTex;
[[vk::combinedImageSampler]][[vk::binding(0, 0)]] SamplerState DepthSmp;
[[vk::combinedImageSampler]][[vk::binding(1, 0)]] Texture2D<float4> AoTex;
[[vk::combinedImageSampler]][[vk::binding(1, 0)]] SamplerState AoSmp;

static const float kPi = 3.14159265359;
static const uint kSlices = 2;
static const uint kSteps = 4;              // per side of a slice
static const float kPower = 1.5;           // makes up for the occluders that few samples miss (reference: 16 slices x 12 steps)
static const float kFalloffRange = 0.615;  // the last share of the radius, over which an occluder fades out
static const float kMinPixels = 1.3;       // nearest sample: past the centre's own depth pixel
static const int kBlurRadius = 6;
static const float kBlurSharpness = 100.0;  // blur: weight 0 at 1/100 of the view distance off the surface
static const float kApplySharpness = 12.0;  // upsample: how fast an AO texel at another view distance loses weight

struct VSOut {
    float4 pos : SV_Position;
};

// One triangle covering the target.
VSOut VSFull(uint id : SV_VertexID) {
    VSOut o;
    const float2 p = float2((id << 1) & 2, id & 2);
    o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);
    return o;
}

// View-space position of screen uv (0,0 top-left) at depth d: z from the projection's z / w rows (normal or
// reversed depth, perspective or orthographic), x / y from its x / y rows (sub-pixel offsets in p02 / p12 kept).
float3 ViewPos(float2 uv, float d) {
    const float z = (PC.Proj1.w - d * PC.Proj2.y) / (d * PC.Proj2.x - PC.Proj1.z);
    const float w = PC.Proj2.x * z + PC.Proj2.y;
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const float x = (ndc.x * w - PC.Proj0.z * z - PC.Proj1.x) / PC.Proj0.x;
    const float y = (ndc.y * w - PC.Proj0.w * z - PC.Proj1.y) / PC.Proj0.y;
    return float3(x, y, z);
}

float DepthAt(float2 uv) { return DepthTex.SampleLevel(DepthSmp, uv, 0.0); }
bool IsEmpty(float d) { return d == PC.Proj2.z; }

// Position of a pixel along a 64 x 64 Hilbert curve, which spreads the noise below evenly at every scale.
uint HilbertIndex(uint2 p) {
    uint index = 0;
    [unroll] for (uint level = 32; level > 0; level /= 2) {
        const uint2 region = uint2((p.x & level) != 0 ? 1 : 0, (p.y & level) != 0 ? 1 : 0);
        index += level * level * ((3 * region.x) ^ region.y);
        if (region.y == 0) {
            if (region.x == 1) p = 63 - p;
            p = p.yx;
        }
    }
    return index;
}

// (slice rotation, step offset) of a pixel: the R2 sequence along the curve.
float2 Noise(uint2 pix) {
    const uint index = HilbertIndex(pix % 64);
    return frac(0.5 + float(index) * float2(0.75487766624669276, 0.56984029099805327));
}

// Cosine-weighted visibility of one slice between its two horizons, given as cosines from the view direction (+ side, - side).
// The normal projected into the slice is nv x view direction + nt x slice direction (ssao.hpp gtao_slice).
float SliceVisibility(float nv, float nt, float2 horizon) {
    const float2 c = clamp(horizon, -1.0, 1.0);
    const float2 s = sqrt(1.0 - c * c);
    const float2 a = acos(c) - s * c;
    return 0.5 * (nv * dot(s, s) + nt * (a.x - a.y));
}

float4 PSAo(VSOut i) : SV_Target0 {
    const float2 texel = 1.0 / PC.Size.xy;
    // The depth pixel under this AO pixel, from its index: a product of uv rounds to the pixel before it at some sizes.
    const float2 cpix = min(floor(i.pos.xy) * 2.0 + 1.0, PC.Size.xy - 1.0) + 0.5;
    const float2 cuv = cpix * texel;
    const float d = DepthAt(cuv);
    if (IsEmpty(d)) return float4(1.0, 0.0, 0.0, 0.0);
    float3 P = ViewPos(cuv, d);
    const float dist = -P.z;
    // Face normal from the nearer neighbour on each axis (no smearing across silhouettes).
    const float3 pr = ViewPos(cuv + float2(texel.x, 0.0), DepthAt(cuv + float2(texel.x, 0.0)));
    const float3 pl = ViewPos(cuv - float2(texel.x, 0.0), DepthAt(cuv - float2(texel.x, 0.0)));
    const float3 pd = ViewPos(cuv + float2(0.0, texel.y), DepthAt(cuv + float2(0.0, texel.y)));
    const float3 pu = ViewPos(cuv - float2(0.0, texel.y), DepthAt(cuv - float2(0.0, texel.y)));
    const bool2 last = cuv + texel > 1.0;  // the last column / row: no depth to its right / below
    const float3 dx = !last.x && abs(pr.z - P.z) < abs(P.z - pl.z) ? pr - P : P - pl;
    const float3 dy = !last.y && abs(pd.z - P.z) < abs(P.z - pu.z) ? pd - P : P - pu;
    float3 N = normalize(cross(dy, dx));
    if (dot(N, P) > 0.0) N = -N;  // towards the camera
    // Towards the camera by a fraction of a pixel's width: samples snap to depth pixels a little beside their slice, and on a
    // slanted plane those would stand above the slice's tangent and darken it.
    P *= 0.9995;
    const float3 V = normalize(-P);
    float R = PC.Params.x;
    float2 rpx = R * 0.5 * float2(PC.Proj0.x, PC.Proj0.y) / dist * PC.Size.xy;  // the radius in depth pixels
    if (rpx.y < kMinPixels) return float4(1.0, dist, 0.0, 0.0);
    if (rpx.y > PC.Params.z) {  // a close-up keeps a bounded cost and look
        const float s = PC.Params.z / rpx.y;
        rpx *= s;
        R *= s;
    }
    const float fall_mul = -1.0 / (kFalloffRange * R);
    const float fall_add = 1.0 / kFalloffRange;
    const float2 noise = Noise(uint2(i.pos.xy));
    float seen = 0.0, open = 0.0;
    [unroll] for (uint slice = 0; slice < kSlices; ++slice) {
        const float phi = (float(slice) + noise.x) * (kPi / float(kSlices));
        const float3 dir = float3(cos(phi), sin(phi), 0.0);
        const float3 T = normalize(dir - dot(dir, V) * V);
        const float nv = max(dot(N, V), 1e-4), nt = dot(N, T);
        // Horizon cosines on both sides, from the tangent plane up.
        const float low1 = nt / sqrt(nv * nv + nt * nt);
        const float2 low = float2(-low1, low1);
        float2 horizon = low;
        [unroll] for (uint k = 0; k < kSteps; ++k) {
            const float jitter = frac(noise.y + float(slice * kSteps + k) * 0.61803398875);
            const float t = (float(k) + jitter) / float(kSteps);
            const float2 offset = float2(dir.x, -dir.y) * (t * t * rpx + kMinPixels);
            [unroll] for (uint side = 0; side < 2; ++side) {
                const float2 suv = (floor(cpix + (side == 0 ? offset : -offset)) + 0.5) * texel;
                if (any(suv != saturate(suv))) continue;  // nothing is known past the screen: open
                const float3 v = ViewPos(suv, DepthAt(suv)) - P;
                const float l = max(length(v), 1e-5);
                const float weight = saturate(l * fall_mul + fall_add);
                horizon[side] = max(horizon[side], lerp(low[side], dot(v, V) / l, weight));
            }
        }
        seen += SliceVisibility(nv, nt, horizon);
        open += nv + nt * atan2(nt, nv);
    }
    return float4(pow(saturate(seen / open), kPower), dist, 0.0, 0.0);
}

// Separable blur along Blur that follows the surface: a texel counts by how close its distance is to the centre's,
// continued along the local slope. The slope is the flatter of the two sides, so it does not cross an edge.
float4 PSBlur(VSOut i) : SV_Target0 {
    const float2 inv = 1.0 / PC.Size.zw;
    const float2 uv = i.pos.xy * inv;
    const float2 c = AoTex.SampleLevel(AoSmp, uv, 0.0).xy;
    if (c.y <= 0.0) return float4(1.0, 0.0, 0.0, 0.0);
    float2 t[2][kBlurRadius];  // the texels ahead and behind
    [unroll] for (int k = 0; k < kBlurRadius; ++k) {
        const float2 step = PC.Blur * inv * float(k + 1);
        t[0][k] = AoTex.SampleLevel(AoSmp, uv + step, 0.0).xy;
        t[1][k] = AoTex.SampleLevel(AoSmp, uv - step, 0.0).xy;
    }
    const float ahead = t[0][0].y - c.y, behind = c.y - t[1][0].y;
    const float slope = abs(ahead) < abs(behind) ? ahead : behind;
    const float sharp = kBlurSharpness / c.y;
    float s = c.x, wsum = 1.0;
    [unroll] for (int n = 0; n < kBlurRadius; ++n) {
        const float x = float(n + 1), r = x / float(kBlurRadius + 1);
        const float2 z = float2(t[0][n].y, t[1][n].y);
        const float2 off = abs(z - (c.y + slope * float2(x, -x))) * sharp;
        const float2 w = select(z > 0.0, (1.0 - r * r) * saturate(1.0 - off), 0.0);
        s += t[0][n].x * w.x + t[1][n].x * w.y;
        wsum += w.x + w.y;
    }
    return float4(s / wsum, c.y, 0.0, 0.0);
}

float4 PSApply(VSOut i) : SV_Target0 {
    const float2 uv = i.pos.xy / PC.Size.xy;
    const float d = DepthAt(uv);
    if (IsEmpty(d)) return float4(1.0, 1.0, 1.0, 1.0);
    const float dist = -ViewPos(uv, d).z;
    // The four AO texels around this pixel: bilinear weights x view-distance similarity.
    const float2 hp = uv * PC.Size.zw - 0.5;
    const float2 base = floor(hp);
    const float2 f = hp - base;
    const float2 inv = 1.0 / PC.Size.zw;
    float s = 0.0, wsum = 0.0;
    [unroll] for (int k = 0; k < 4; ++k) {
        const float2 o = float2(k & 1, k >> 1);
        const float2 t = AoTex.SampleLevel(AoSmp, (base + o + 0.5) * inv, 0.0).xy;
        const float bw = (o.x > 0.0 ? f.x : 1.0 - f.x) * (o.y > 0.0 ? f.y : 1.0 - f.y);
        const float w = t.y > 0.0 ? (bw + 1e-3) / (1e-3 + abs(t.y - dist) * kApplySharpness / dist) : 0.0;
        s += t.x * w;
        wsum += w;
    }
    const float vis = wsum > 0.0 ? s / wsum : 1.0;
    const float m = 1.0 - PC.Params.y * (1.0 - vis);
    return float4(m, m, m, 1.0);
}
