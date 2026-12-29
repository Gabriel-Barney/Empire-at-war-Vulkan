// alamo_render - a frame as a plain value (internal): the passes it records, in order, and for each the images it draws
// into, samples and copies. plan() decides all of that from the frame's options; RendererCore::render()
// (renderer_graph.cpp) records the result.
// Barriers follow from the plan: rhi::RenderTarget tracks the state an image is in, and a pass takes it to the state of its
// use here. Whether an effect can be drawn yet (its pipeline may still be compiling) is only known while recording.
// The passes behind Ssao, Taa, Fsr, Xess and Smaa own their intermediate images; the plan covers the frame's images only.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>

#include "alamo/render/upscale.hpp"
#include "alamo/rhi/rendertarget.hpp"

namespace alamo::render::graph {

using rhi::ImageState;
using rhi::LoadOp;

enum class Image : uint8_t {
    None,
    Scene,         // single-sample colour + depth: the post chain works on it and the frame is copied out of it
    SceneMs,       // multisampled colour + depth of the scene passes ([port] MSAA)
    SceneTexture,  // copy of the scene colour that shadows, heat and bloom sample
    Distortion,
    BloomA,
    BloomB,
    Upscaled,   // FSR / XeSS output, at the output's size
    Output,     // the caller's image
    PrevScene,  // the frame captured by FrameEffectAlpha
};

enum class Step : uint8_t {
    WorldViews,  // sky cube and water reflection / refraction, into the world's own targets
    Background,
    Midground,
    Midforeground,
    Terrain,
    Opaque,
    Shadows,  // the shadow volumes of a timed frame; otherwise Opaque draws them
    Darken,
    ShadowCopy,
    ShadowBlur,
    Ssao,
    Water,
    Transparent,      // every transparent pass but the last
    LastTransparent,
    Resolve,  // draws nothing: a multisampled scene without a later pass to resolve it
    SceneCopy,
    Heat,
    DistortionCopy,
    HeatComposite,
    BloomBright,
    BloomBlur,  // four of them
    BloomCombine,
    Taa,
    Fsr,
    Xess,
    Smaa,
    Blit,
    FadeBlend,
    FadeCapture,
};

struct Attachment {
    Image image = Image::None;
    // DontCare: the pass replaces every pixel. A mod's effect may not, so the recorder loads instead for one that does not.
    LoadOp load = LoadOp::Load;
    bool writes = true;  // false: a depth test only
    bool store = true;   // a later pass reads it
    Image resolve = Image::None;
};

struct Copy {
    Image from = Image::None, to = Image::None;
    ImageState from_after = ImageState::ColorAttachment, to_after = ImageState::ShaderRead;
    VkFilter filter = VK_FILTER_NEAREST;
};

struct Pass {
    Step step{};
    Attachment color, depth;
    std::array<Image, 2> sampled{};      // colour, read before `color` is written
    Image sampled_depth = Image::None;
    Image storage = Image::None;         // written by a compute shader
    Copy copy;
    ImageState color_after = ImageState::ColorAttachment;
    ImageState depth_after = ImageState::Undefined;  // of `sampled_depth` once read; Undefined: left in DepthRead
};

struct FramePlan {
    std::array<Pass, 32> passes{};
    size_t count = 0;

    Pass& add(Step step);
    std::span<const Pass> all() const { return {passes.data(), count}; }
    std::span<const Pass> all(Step step) const;  // the passes of a repeated step
    const Pass* find(Step step) const;           // null: not in this frame
};

enum class Darken : uint8_t { None, Merged, Own };  // Merged: drawn at the end of the pass that drew the shadow volumes

struct FrameInputs {
    bool msaa = false;
    bool timed = false;  // GPU timer: the shadow volumes are a pass of their own
    bool world_views = false, background = false, midground = false, midforeground = false, terrain = false, water = false;
    bool shadow_volumes = false;
    Darken darken = Darken::None;
    bool soft_shadows = false;
    bool ssao = false;
    size_t transparent_passes = 0;
    bool heat = false, bloom = false;
    bool temporal = false;  // TAA, or `upscaler`
    Upscaler upscaler = Upscaler::None;
    bool smaa = false;  // without an upscaler only
    bool native = true;  // the scene has the output's size
    bool output_view = true;  // the caller's image can be drawn into
    ImageState output_after = ImageState::Present;
};
FramePlan plan(const FrameInputs& in);
// Replaces the Blit of a frame whose SMAA or upscaler could not be recorded.
Copy scene_blit(const FrameInputs& in);

// FrameEffectAlpha, over a finished frame that is left in `after`: the captured scene is drawn first, then the result captured.
FramePlan plan_fade(bool blend, bool capture, ImageState after);

// Whether a pass has to create the images it keeps between frames, given the size of each now ({0, 0}: none). The old ones may
// still be in use by frames in flight, so the GPU must be idle before they go.
struct Resize {
    bool recreate = false, wait_idle = false;
};
constexpr Resize resize(std::initializer_list<VkExtent2D> images, VkExtent2D wanted, bool format_changed = false) {
    bool allocated = false, recreate = format_changed;
    for (const VkExtent2D& e : images) {
        const bool exists = e.width != 0;
        allocated = allocated || exists;
        recreate = recreate || !exists || e.width != wanted.width || e.height != wanted.height;
    }
    return {recreate, recreate && allocated};
}

}  // namespace alamo::render::graph
