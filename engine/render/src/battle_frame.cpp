#include "alamo/render/battle_frame.hpp"

#include "alamo/data/game_database.hpp"
#include "alamo/data/values.hpp"
#include "alamo/render/ability_fx.hpp"

namespace alamo::render {

void BattleFrameComposer::configure(SimInstanceBuilder& builder, const data::GameConstants& constants,
                                    std::span<const uint32_t> owner_factions, const FactionText& field) {
    *this = BattleFrameComposer{};
    // ledger: consumes GameConstants.Mouse_Over_Highlight_Scale
    hover_scale_ = constants.get_float("Mouse_Over_Highlight_Scale", hover_scale_);
    // #1343 Find_Weakness mark (0x6fb360). ledger: consumes GameConstants.GUI_Cycle_Color
    if (const auto v = constants.get("GUI_Cycle_Color"))
        if (const auto c = data::parse_vec3(*v)) {
            weak_color_[0] = c->x;
            weak_color_[1] = c->y;
            weak_color_[2] = c->z;
        }
    weak_speed_ = constants.get_float("GUI_Cycle_Speed", weak_speed_);
    weak_darken_ = constants.get_float("GUI_Darken_Level", weak_darken_);
    // #1247 (0x3e240 [H]). ledger: consumes GameConstants.WaypointFlagModelName
    if (const auto v = constants.get("WaypointFlagModelName")) waypoint_flag_model_ = *v;

    // #732 Faction.Bribed_Color (0x3a0c20): RGB defaults to white, missing alpha is opaque.
    std::vector<materials::float4> bribed(owner_factions.size(), {1, 1, 1, 1});
    for (size_t i = 0; i < bribed.size(); ++i) {
        float c[4] = {255, 255, 255, 255};
        if (data::parse_floats(field(owner_factions[i], "Bribed_Color"), c, 4) >= 3)
            bribed[i] = {c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f, c[3] / 255.0f};
    }
    builder.set_bribed_colors(std::move(bribed));
    // #734 0x3a0c20 space branch. ledger: consumes GameConstants.Nebula_Effect_Color
    float c[4] = {255, 255, 255, 64};
    if (constants.element) (void)data::parse_floats(constants.element.child_text("Nebula_Effect_Color"), c, 4);
    builder.set_nebula_color({c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f, c[3] / 255.0f});
}

void BattleFrameComposer::sample(const SnapshotBuffer::Pair& pair, float alpha) {
    interpolate(pair.prev.get(), pair.curr, alpha, InterpMode::Smooth, frame);
}

std::span<const SimWorldEffect> BattleFrameComposer::effects(std::span<const SimWorldEffect> decorations) {
    const auto& effects = frame.events().world_effects;
    if (effects.empty()) return decorations;
    world_fx_.assign(decorations.begin(), decorations.end());
    world_fx_.insert(world_fx_.end(), effects.begin(), effects.end());
    return world_fx_;
}

std::span<const Laser> BattleFrameComposer::instances(const Inputs& in, SimInstanceBuilder& builder, SimModelSource& models,
                                    const SnapshotTypeTable& types, const BlobBoneFn& bone, std::vector<Instance>& main, std::vector<Instance>& background,
                                    SimInstanceStats& stats) {
    builder.set_blob_shadow_detail(in.space ? -1 : in.shadow_detail);
    builder.set_hover(in.hover ? static_cast<objects::ObjectId>(in.hover) : objects::kNoObjectId, hover_scale_);
    builder.set_light_pulses(in.pulses.empty() ? nullptr : &in.pulses, in.now);
    builder.set_weakness_cycle(weak_color_, static_cast<float>(in.now * static_cast<double>(weak_speed_)), weak_darken_);
    builder.build(frame, models, main, background, &stats);
    // vis1 t02 (WEATHER_VISUALS §4): land object shadows use the type's Blob_Shadow_* fields.
    if (!in.space) shadows.build(frame, types, in.shadow_detail, bone, shadow_blobs);
    uint64_t preview = 0;
    for (const ModelPreview& p : in.previews) {
        ++preview;
        const GpuModel* model = types.valid(p.type) ? models.type_model(p.type) : nullptr;
        if (!model) continue;  // still loading, or the type has no model in this mode
        uint8_t palette = 0;
        Instance instance;
        instance.model = model;
        instance.motion_id = motion_key(3, preview);
        instance.transform = object_transform(p.position, p.facing, types[p.type].scale);
        instance.light_scale = p.light_scale;
        instance.team_color_override = true;
        instance.team_color = types.hull_color(p.owner, p.type, palette);
        main.push_back(instance);
    }
    if (in.flags.empty() || waypoint_flag_model_.empty()) return builder.lasers();
    if (const GpuModel* flag = models.named_model(waypoint_flag_model_))
        for (const Mat3x4& transform : in.flags) {
            Instance instance;
            instance.model = flag;
            instance.transform = transform;
            main.push_back(instance);
        }
    return builder.lasers();
}

std::vector<BeamInstance> BattleFrameComposer::beams(const InterpolatedFrame& frame, const BeamStyleTable& styles,
                                                    const BeamBoneFn& bones, std::span<const BeamInstance> script) {
    auto result = beams_from_frame(frame, &styles, bones);
    result.insert(result.end(), script.begin(), script.end());
    return result;
}

BattleFrameComposer::BlobPasses BattleFrameComposer::blobs(bool space, const InterpolatedFrame* frame, int32_t local,
                                                            const std::optional<JamBlob>& preview, std::span<const JamBlob> rings,
                                                            std::span<const uint32_t> selected) {
    BlobPasses passes{};
    passes.ground = !space;
    if (passes.ground) {
        if (preview) passes.preview = std::span<const JamBlob>(&*preview, 1);
        passes.rings = rings;
    }
    if (frame) {
        passes.jammers = !frame->current().jamming.jammers.empty();
        if (!frame->current().jamming.heal_blobs.empty() && !selected.empty()) passes.heal = heal_range_blobs(*frame, selected, local);
    }
    return passes;
}

}  // namespace alamo::render
