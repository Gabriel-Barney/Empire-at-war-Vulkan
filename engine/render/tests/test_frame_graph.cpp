// The planned frame, checked as a value for every combination of the frame's options: a small model of what each image holds
// follows the passes in order, so a read of undefined contents, a store nobody needs and a missing resolve all show.
#include "frame_graph.hpp"
#include "alamo/test/support.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>
#include <vector>

using namespace alamo::render;
using namespace alamo::render::graph;

namespace {

constexpr size_t kImages = static_cast<size_t>(Image::PrevScene) + 1;
struct Contents {
    std::array<bool, kImages> color{}, depth{};  // defined
    std::array<ImageState, kImages> depth_state{};
    ImageState output = ImageState::Undefined;
};
size_t index(Image i) { return static_cast<size_t>(i); }

// The images after the frame; `ok` false when a pass reads contents that no pass left behind.
Contents follow(const FramePlan& plan, bool& ok, Contents c = {}) {
    ok = true;
    const auto read = [&](const std::array<bool, kImages>& defined, Image i) { ok = ok && (i == Image::None || defined[index(i)]); };
    for (const Pass& p : plan.all()) {
        read(c.color, p.copy.from);
        for (const Image i : p.sampled) read(c.color, i);
        read(c.depth, p.sampled_depth);
        if (p.color.load == LoadOp::Load) read(c.color, p.color.image);
        if (p.depth.load == LoadOp::Load) read(c.depth, p.depth.image);
        if (p.sampled_depth != Image::None)
            c.depth_state[index(p.sampled_depth)] = p.depth_after != ImageState::Undefined ? p.depth_after : ImageState::DepthRead;
        for (const Image i : {p.depth.image, p.depth.resolve}) c.depth_state[index(i)] = ImageState::DepthAttachment;
        c.color[index(p.color.image)] = p.color.store;
        c.depth[index(p.depth.image)] = p.depth.store;
        for (const Image i : {p.color.resolve, p.copy.to, p.storage}) c.color[index(i)] = true;
        c.depth[index(p.depth.resolve)] = true;
        if (p.color.image == Image::Output) c.output = p.color_after;
        if (p.copy.to == Image::Output) c.output = p.copy.to_after;
        if (p.copy.from == Image::Output) c.output = p.copy.from_after;
    }
    return c;
}

std::vector<Step> steps(const FramePlan& plan) {
    std::vector<Step> out;
    for (const Pass& p : plan.all()) out.push_back(p.step);
    return out;
}

bool resolves(const FramePlan& plan, Attachment Pass::* attachment, Image to) {
    return 1 == std::count_if(plan.all().begin(), plan.all().end(), [&](const Pass& p) { return (p.*attachment).resolve == to; });
}

// One frame's plan. The return value is false at the first broken rule, named in `why`.
bool sound(const FrameInputs& in, const char*& why) {
    FramePlan f = plan(in);
    const auto rule = [&](bool holds, const char* what) {
        if (!holds) why = what;
        return holds;
    };
    bool ok = false;
    const Contents end = follow(f, ok);
    if (!rule(ok, "a pass reads undefined contents")) return false;
    if (!rule(end.color[index(Image::Output)] && end.output == in.output_after, "the caller's image is not finished")) return false;
    if (!rule(end.color[index(Image::Scene)], "the finished scene is lost (scene_blit needs it)")) return false;
    // The next frame's first barrier on a depth image waits for attachment use only (#1482). `ao_last`: nothing attaches the
    // depth after the ambient occlusion sampled it.
    const bool ao_last = in.ssao && !in.msaa && !in.water && in.transparent_passes == 0 && !in.heat && !in.temporal;
    if (!rule(end.depth_state[index(Image::SceneMs)] != ImageState::DepthRead &&
                  (end.depth_state[index(Image::Scene)] == ImageState::DepthRead) == ao_last,
              "a depth image ends the frame in another state"))
        return false;
    for (Pass& p : std::span(f.passes.data(), f.count))
        for (Attachment* const a : {&p.color, &p.depth}) {
            if (a->image == Image::None || a->image == Image::Output || !a->store) continue;
            a->store = false;
            follow(f, ok);
            a->store = true;
            if (!rule(!ok, "a pass stores what nothing reads")) return false;
        }

    const Image scene = in.msaa ? Image::SceneMs : Image::Scene;
    size_t clears = 0;
    for (const Pass& p : f.all()) {
        if (!rule(p.depth.image == Image::None || (p.depth.image == scene && p.color.image == scene), "a scene pass on another target"))
            return false;
        clears += p.color.load == LoadOp::Clear && p.step != Step::Heat ? 1u : 0u;
    }
    if (!rule(clears == 1, "the scene colour is not cleared once")) return false;
    const bool soft = in.darken != Darken::None && in.soft_shadows;
    if (!rule(resolves(f, &Pass::color, Image::Scene) == in.msaa && resolves(f, &Pass::color, Image::Distortion) == (in.msaa && in.heat) &&
                  resolves(f, &Pass::color, Image::SceneTexture) == (in.msaa && soft),
              "colour resolves"))
        return false;
    size_t depth_resolves = 0;
    for (const Pass& p : f.all()) depth_resolves += p.depth.resolve != Image::None ? 1u : 0u;
    if (!rule(depth_resolves == (in.msaa ? size_t{in.ssao} + size_t{in.temporal} : 0u), "depth resolves")) return false;
    const bool upscaled = in.temporal && in.upscaler != Upscaler::None, smaa = in.smaa && in.upscaler == Upscaler::None;
    return rule((f.find(Step::Ssao) != nullptr) == in.ssao && (f.find(Step::Heat) != nullptr) == in.heat &&
                    (f.find(Step::HeatComposite) != nullptr) == in.heat && f.all(Step::BloomBlur).size() == (in.bloom ? 4u : 0u) &&
                    (f.find(Step::Taa) != nullptr) == (in.temporal && !upscaled) &&
                    (f.find(Step::Fsr) != nullptr) == (upscaled && in.upscaler == Upscaler::Fsr) &&
                    (f.find(Step::Xess) != nullptr) == (upscaled && in.upscaler == Upscaler::Xess) &&
                    (f.find(Step::Smaa) != nullptr) == smaa && (f.find(Step::Blit) == nullptr) == (smaa && in.native && in.output_view),
                "a pass is missing or not asked for");
}

void every_combination() {
    size_t frames = 0, broken = 0;
    const auto bit = [](unsigned v, unsigned n) { return (v >> n & 1u) != 0; };
    for (unsigned flags = 0; flags < 1u << 11; ++flags)
        for (unsigned world = 0; world < 3; ++world)  // none, land, land with water
            for (unsigned shadow = 0; shadow < 4; ++shadow)
                for (unsigned transparent = 0; transparent < 3; ++transparent)
                    for (unsigned end = 0; end < 4; ++end) {
                        FrameInputs in;
                        in.msaa = bit(flags, 0);
                        in.timed = bit(flags, 1);
                        in.background = bit(flags, 2);
                        in.midground = in.midforeground = bit(flags, 3);
                        in.soft_shadows = bit(flags, 4);
                        in.ssao = bit(flags, 5);
                        in.heat = bit(flags, 6);
                        in.bloom = bit(flags, 7);
                        in.smaa = bit(flags, 8);
                        in.native = bit(flags, 9);
                        in.output_view = bit(flags, 10);
                        in.world_views = in.terrain = world > 0;
                        in.water = world == 2;
                        in.shadow_volumes = shadow > 0;  // then without a darken effect, with one merged, with one of its own
                        in.darken = shadow == 2 ? Darken::Merged : shadow == 3 ? Darken::Own : Darken::None;
                        in.transparent_passes = transparent;
                        in.temporal = end > 0;
                        in.upscaler = end == 2 ? Upscaler::Fsr : end == 3 ? Upscaler::Xess : Upscaler::None;
                        in.output_after = bit(flags, 1) ? ImageState::TransferSrc : ImageState::Present;
                        const char* why = "";
                        ++frames;
                        if (sound(in, why) || ++broken > 5) continue;
                        std::printf("flags %x world %u shadow %u transparent %u end %u: %s\n", flags, world, shadow, transparent, end, why);
                    }
    std::printf("%zu planned frames, %zu broken\n", frames, broken);
    CHECK(broken == 0);
}

void order() {
    FrameInputs in;
    CHECK((steps(plan(in)) == std::vector{Step::Opaque, Step::Blit}));
    in = {.timed = true, .world_views = true, .background = true, .midground = true, .midforeground = true, .terrain = true, .water = true,
          .shadow_volumes = true, .darken = Darken::Own, .soft_shadows = true, .ssao = true, .transparent_passes = 2, .heat = true,
          .bloom = true, .temporal = true, .smaa = true};
    const FramePlan full = plan(in);
    CHECK((steps(full) == std::vector{Step::WorldViews, Step::Background, Step::Midground, Step::Midforeground, Step::Terrain, Step::Opaque,
                                      Step::Shadows, Step::Darken, Step::ShadowCopy, Step::ShadowBlur, Step::Ssao, Step::Water, Step::Transparent,
                                      Step::LastTransparent, Step::SceneCopy, Step::Heat, Step::DistortionCopy, Step::HeatComposite,
                                      Step::BloomBright, Step::BloomBlur, Step::BloomBlur, Step::BloomBlur, Step::BloomBlur, Step::BloomCombine,
                                      Step::Taa, Step::Smaa}));
    // Each background scene's depth is cleared by the next.
    for (const Step step : {Step::Background, Step::Midground, Step::Midforeground}) CHECK(!full.find(step)->depth.store);
    CHECK(full.find(Step::Terrain)->depth.store);

    in.msaa = true;  // the two copies of the multisampled colour become resolves of the passes before them
    const FramePlan ms = plan(in);
    CHECK(!ms.find(Step::ShadowCopy) && !ms.find(Step::DistortionCopy) && ms.find(Step::SceneCopy));
    CHECK(ms.find(Step::Darken)->color.resolve == Image::SceneTexture);
    CHECK(ms.find(Step::Shadows)->depth.resolve == Image::Scene);  // the darken only tests depth
    const Pass& last = *ms.find(Step::LastTransparent);
    CHECK(last.color.resolve == Image::Scene && last.depth.resolve == Image::Scene && !last.color.store && last.depth.store);
    CHECK(!ms.find(Step::Heat)->color.store && !ms.find(Step::Heat)->depth.store);

    in = {.msaa = true};  // nothing after the opaque pass: a pass for the resolve alone
    CHECK((steps(plan(in)) == std::vector{Step::Opaque, Step::Resolve, Step::Blit}));
}

void output() {
    FrameInputs in{.native = false, .output_after = ImageState::TransferSrc};
    const Copy stretched = plan(in).find(Step::Blit)->copy;
    CHECK(stretched.from == Image::Scene && stretched.filter == VK_FILTER_LINEAR && stretched.to_after == ImageState::TransferSrc);
    in.smaa = true;  // the stretch still has to follow
    const FramePlan smaa = plan(in);
    CHECK(smaa.find(Step::Smaa)->color.image == Image::SceneTexture && smaa.find(Step::Blit)->copy.from == Image::SceneTexture);
    in.temporal = true;
    in.upscaler = Upscaler::Fsr;
    const Copy upscaled = plan(in).find(Step::Blit)->copy;
    CHECK(upscaled.from == Image::Upscaled && upscaled.from_after == ImageState::General && upscaled.filter == VK_FILTER_NEAREST);
    CHECK(scene_blit(in).from == Image::Scene && scene_blit(in).filter == VK_FILTER_LINEAR);  // the upscale failed
}

void fade() {
    for (const bool blend : {false, true})
        for (const bool capture : {false, true}) {
            const FramePlan f = plan_fade(blend, capture, ImageState::Present);
            Contents before;
            before.color[index(Image::Output)] = before.color[index(Image::PrevScene)] = true;
            bool ok = false;
            const Contents end = follow(f, ok, before);
            CHECK(ok && end.color[index(Image::Output)] && end.color[index(Image::PrevScene)]);
            CHECK(end.output == (blend || capture ? ImageState::Present : ImageState::Undefined));
            CHECK((f.find(Step::FadeBlend) != nullptr) == blend && (f.find(Step::FadeCapture) != nullptr) == capture);
        }
    CHECK((steps(plan_fade(true, true, ImageState::Present)) == std::vector{Step::FadeBlend, Step::FadeCapture}));  // the blended frame is captured
}

void resizes() {
    constexpr VkExtent2D none{}, small{320, 180}, tall{320, 200}, big{640, 360};
    const auto is = [](Resize r, bool recreate, bool wait_idle) { return r.recreate == recreate && r.wait_idle == wait_idle; };
    CHECK(is(resize({none}, big), true, false));  // nothing a frame in flight could use
    CHECK(is(resize({big}, big), false, false));
    CHECK(is(resize({small}, big), true, true));
    CHECK(is(resize({small}, tall), true, true));
    CHECK(is(resize({big}, big, true), true, true));
    CHECK(is(resize({none}, big, true), true, false));
    CHECK(is(resize({none}, none), true, false));
    CHECK(is(resize({none, none, big}, big), true, true));  // a group is replaced together, the one in use with it
    CHECK(is(resize({big, big, big}, big), false, false));
}

}  // namespace

int main() {
    every_combination();
    order();
    output();
    fade();
    resizes();
    std::printf("%s (%d failures)\n", alamo::test::g_fail ? "FAILED" : "PASSED", alamo::test::g_fail);
    return alamo::test::g_fail ? 1 : 0;
}
