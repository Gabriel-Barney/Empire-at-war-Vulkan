#include "frame_graph.hpp"

#include <algorithm>
#include <cassert>

namespace alamo::render::graph {
namespace {

// The caller's image and the captured scene outlive the frame; every other image is needed until its last read.
bool read_later(const FramePlan& f, size_t pass, Image image, bool depth) {
    if (image == Image::Output || image == Image::PrevScene) return true;
    for (const Pass& p : f.all().subspan(pass + 1)) {
        const Attachment& a = depth ? p.depth : p.color;
        const bool reads = depth ? p.sampled_depth == image
                                 : p.sampled[0] == image || p.sampled[1] == image || p.copy.from == image;
        if (reads || (a.image == image && a.load != LoadOp::Clear)) return true;
        if (a.image == image || (!depth && p.copy.to == image)) return false;  // replaced
    }
    return false;
}

void plan_stores(FramePlan& f) {
    for (size_t i = 0; i < f.count; ++i) {
        Pass& p = f.passes[i];
        p.color.store = read_later(f, i, p.color.image, false);
        p.depth.store = read_later(f, i, p.depth.image, true);
    }
}

// The last pass that wrote the multisampled image resolves it, instead of a pass of its own.
void resolve(FramePlan& f, Attachment Pass::* attachment, Image to) {
    for (size_t i = f.count; i-- > 0;) {
        Attachment& a = f.passes[i].*attachment;
        if (a.image != Image::SceneMs || !a.writes) continue;
        a.resolve = to;
        return;
    }
}

}  // namespace

Pass& FramePlan::add(Step step) {
    assert(count < passes.size());
    Pass& p = passes[count++];
    p.step = step;
    return p;
}

std::span<const Pass> FramePlan::all(Step step) const {
    const std::span<const Pass> list = all();
    const auto is_step = [step](const Pass& p) { return p.step == step; };
    const auto first = std::find_if(list.begin(), list.end(), is_step);
    return {first, std::find_if_not(first, list.end(), is_step)};
}

const Pass* FramePlan::find(Step step) const {
    const std::span<const Pass> found = all(step);
    return found.empty() ? nullptr : found.data();
}

Copy scene_blit(const FrameInputs& in) {
    return {Image::Scene, Image::Output, ImageState::ColorAttachment, in.output_after, in.native ? VK_FILTER_NEAREST : VK_FILTER_LINEAR};
}

FramePlan plan(const FrameInputs& in) {
    FramePlan f;
    const Image scene = in.msaa ? Image::SceneMs : Image::Scene;
    bool cleared = false;  // the first scene pass clears the colour, the others load it
    const auto draw = [&](Step step, LoadOp depth_load = LoadOp::Load) -> Pass& {
        Pass& p = f.add(step);
        p.color = {scene, cleared ? LoadOp::Load : LoadOp::Clear};
        p.depth = {scene, depth_load};
        cleared = true;
        return p;
    };
    const auto copy = [&](Step step, Image from, Image to) { f.add(step).copy = {from, to}; };

    // The background, midground and midforeground scenes and the main one each start with a depth clear.
    if (in.world_views) f.add(Step::WorldViews);
    if (in.background) draw(Step::Background, LoadOp::Clear);
    if (in.midground) draw(Step::Midground, LoadOp::Clear);
    if (in.midforeground) draw(Step::Midforeground, LoadOp::Clear);
    if (in.terrain) draw(Step::Terrain, LoadOp::Clear);
    draw(Step::Opaque, in.terrain ? LoadOp::Load : LoadOp::Clear);
    if (in.shadow_volumes && in.timed) draw(Step::Shadows);
    if (in.darken == Darken::Own) draw(Step::Darken).depth.writes = false;
    if (in.darken != Darken::None && in.soft_shadows) {
        if (in.msaa)
            resolve(f, &Pass::color, Image::SceneTexture);
        else
            copy(Step::ShadowCopy, Image::Scene, Image::SceneTexture);
        Pass& blur = draw(Step::ShadowBlur);
        blur.depth.writes = false;
        blur.sampled[0] = Image::SceneTexture;
    }
    if (in.ssao) {
        if (in.msaa) resolve(f, &Pass::depth, Image::Scene);
        Pass& ao = f.add(Step::Ssao);
        ao.color = {scene};
        ao.sampled_depth = Image::Scene;
        // The next frame's first barrier on the scene depth expects an attachment (#1482). Without MSAA it is left to the
        // next pass that attaches the depth; a frame without one ends in DepthRead.
        if (in.msaa) ao.depth_after = ImageState::DepthAttachment;
    }
    if (in.water) draw(Step::Water);
    if (in.transparent_passes > 1) draw(Step::Transparent);
    if (in.transparent_passes > 0) draw(Step::LastTransparent);
    if (in.msaa) {
        if (!in.water && in.transparent_passes == 0) draw(Step::Resolve);
        resolve(f, &Pass::color, Image::Scene);
        if (in.temporal) resolve(f, &Pass::depth, Image::Scene);
    }

    if (in.heat || in.bloom) copy(Step::SceneCopy, Image::Scene, Image::SceneTexture);
    if (in.heat) {
        draw(Step::Heat).color.load = LoadOp::Clear;
        if (in.msaa)
            resolve(f, &Pass::color, Image::Distortion);
        else
            copy(Step::DistortionCopy, Image::Scene, Image::Distortion);
        Pass& composite = f.add(Step::HeatComposite);
        composite.sampled = {Image::SceneTexture, Image::Distortion};
        composite.color = {Image::Scene, LoadOp::DontCare};
    }
    if (in.bloom) {
        Image last = Image::SceneTexture;
        const auto bloom = [&](Step step, Image to, LoadOp load) {
            Pass& p = f.add(step);
            p.sampled[0] = last;
            p.color = {to, load};
            last = to;
        };
        bloom(Step::BloomBright, Image::BloomA, LoadOp::DontCare);
        for (const Image to : {Image::BloomB, Image::BloomA, Image::BloomB, Image::BloomA}) bloom(Step::BloomBlur, to, LoadOp::DontCare);
        bloom(Step::BloomCombine, Image::Scene, LoadOp::Load);
    }
    const bool upscaled = in.temporal && in.upscaler != Upscaler::None;
    if (in.temporal) {
        Pass& p = f.add(!upscaled ? Step::Taa : in.upscaler == Upscaler::Fsr ? Step::Fsr : Step::Xess);
        p.sampled[0] = p.sampled_depth = Image::Scene;
        p.depth_after = ImageState::DepthAttachment;  // for the next frame, as above
        if (upscaled)
            p.storage = Image::Upscaled;
        else
            p.color = {Image::Scene, LoadOp::DontCare};
    }
    Copy blit = scene_blit(in);
    if (upscaled) blit = {Image::Upscaled, Image::Output, ImageState::General, in.output_after};
    if (in.smaa && in.upscaler == Upscaler::None) {
        const bool direct = in.native && in.output_view;  // else SceneTexture, still to be stretched
        Pass& p = f.add(Step::Smaa);
        p.sampled[0] = Image::Scene;
        p.color = {direct ? Image::Output : Image::SceneTexture, LoadOp::DontCare};
        if (direct) p.color_after = in.output_after;
        blit.from = direct ? Image::None : Image::SceneTexture;
    }
    if (blit.from != Image::None) f.add(Step::Blit).copy = blit;
    plan_stores(f);
    return f;
}

FramePlan plan_fade(bool blend, bool capture, ImageState after) {
    FramePlan f;
    if (blend) {
        Pass& p = f.add(Step::FadeBlend);
        p.sampled[0] = Image::PrevScene;
        p.color = {Image::Output};
        p.color_after = capture ? ImageState::ColorAttachment : after;
    }
    if (capture) f.add(Step::FadeCapture).copy = {Image::Output, Image::PrevScene, after};
    plan_stores(f);
    return f;
}

}  // namespace alamo::render::graph
