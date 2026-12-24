// Shared by taa.hlsl and taa_velocity.hlsl.

static const float kHalfMax = 65504.0;  // largest half float (the RG16F / RGBA16F motion targets)

// View distance of a 0..1 NDC depth (CPU twin: taa_linear_depth in taa.cpp). `dp` = TaaPush::DepthCur / DepthPrev.
float LinearDepth(float4 dp, float ndc) {
    return dp.z > 0.5 ? dp.y / (ndc + dp.x) : (dp.y - ndc) / dp.x;
}
