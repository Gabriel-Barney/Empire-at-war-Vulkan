#pragma once

#include "alamo/render/jam_fx.hpp"
#include "alamo/render/sim_beams.hpp"
#include "alamo/render/sim_view.hpp"

#include "alamo/render/blob_shadows.hpp"

#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string_view>

namespace alamo::data {
struct GameConstants;
}

namespace alamo::render {

// A type's model drawn without an object: tinted, in `owner`'s team colour.
struct ModelPreview {
    objects::TypeIndex type = objects::kNone;
    int32_t owner = -1;
    Vec3 position{}, facing{1.0f, 0.0f, 0.0f};
    materials::float4 light_scale{1, 1, 1, 1};
};

// No device access. The caller resolves models before assembly and uploads the results afterward.
class BattleFrameComposer {
public:
    using FactionText = std::function<std::string_view(uint32_t, std::string_view)>;
    void configure(SimInstanceBuilder& builder, const data::GameConstants& constants,
                   std::span<const uint32_t> owner_factions, const FactionText& field);

    // Sample before model requests, then assemble after residency has been resolved.
    InterpolatedFrame frame;
    void sample(const SnapshotBuffer::Pair& pair, float alpha);
    BlobShadowBuilder shadows;
    std::vector<terrain::ShadowBlob> shadow_blobs;
    std::span<const SimWorldEffect> effects(std::span<const SimWorldEffect> decorations);

    // `previews`: models without an object, a drag's drop preview (#1824).
    struct Inputs {
        bool space;
        int32_t shadow_detail;
        uint32_t hover;
        double now;
        const std::map<uint64_t, LightPulse>& pulses;
        std::span<const Mat3x4> flags;
        std::span<const ModelPreview> previews = {};
    };
    std::span<const Laser> instances(const Inputs& inputs, SimInstanceBuilder& builder, SimModelSource& models,
                   const SnapshotTypeTable& types, const BlobBoneFn& bone,
                   std::vector<Instance>& main, std::vector<Instance>& background, SimInstanceStats& stats);

    static std::vector<BeamInstance> beams(const InterpolatedFrame& frame, const BeamStyleTable& styles,
                                           const BeamBoneFn& bones, std::span<const BeamInstance> script);

    // Preview and ring spans borrow the caller's overlay frame. Ground selections join the shadow pass.
    struct BlobPasses {
        bool ground;
        bool jammers;
        std::span<const JamBlob> preview;
        std::span<const JamBlob> rings;
        std::vector<JamBlob> heal;
    };
    static BlobPasses blobs(bool space, const InterpolatedFrame* frame, int32_t local, const std::optional<JamBlob>& preview,
                            std::span<const JamBlob> rings, std::span<const uint32_t> selected);

private:
    std::vector<SimWorldEffect> world_fx_;
    float hover_scale_ = 1.5f;
    float weak_color_[3] = {1.0f, -1.0f, -1.0f}, weak_speed_ = 5.0f, weak_darken_ = 0.5f;
    std::string waypoint_flag_model_;
};

}  // namespace alamo::render
