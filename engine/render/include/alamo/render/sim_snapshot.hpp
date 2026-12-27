// alamo_render - R1 sim -> render snapshot (Phase 4 roadmap step R1, "modern-engine" rule: render
// preparation consumes a COMPLETED snapshot and never touches the sim).
//
// SimSnapshot: an immutable copy of what the renderer needs from one finished sim tick, taken at the end
// of the tick (after SimHost::tick_once returned) from the top tactical mode's PRIMARY store:
//   per object (ascending object id): type, owner + team colour (legacy docs/re/SPACE_AND_OPEN.md B.3: player slot -> the
//   9-colour MP palette, neutral owners -> No_Colorization_Color), position, facing, health, LOD_Bias,
//   fade, flags (dying / In_Background / drawable) and its hardpoint destroyed bits.
// Building reads the store through its const interface only: no ObjectStore / mode / RNG / command /
// spatial state is written and nothing registered with the CrcRegistry is touched, so the per-tick CRC
// is the same with snapshots on or off (alamo_render_sim_tests, alamo_render --sim-headless-check).
// It fans out over a ParallelFor (per-index outputs, then an ordered compaction + id sort), so the
// result is bit-identical for every worker count.
//
// Fade: 1 for live objects; 0 for objects destroyed this tick but not yet flushed (kSnapDying) - the
// smooth mode fades them out over one tick, the original mode hides them.
// Hardpoints: battle hardpoints are CombatSystem records, not objects; their destroyed bits come from
// apply_hardpoint_source (r1b t02 removed the provisional attach-child rule). The render side keeps destroyed
// bits sticky (the game never repairs hardpoint visuals, legacy docs/re/SPACE_AND_OPEN.md B.10).
//
// Interpolation (legacy docs/re/MAIN_LOOP.md: the original renders once per loop iteration with NO
// interpolation): InterpMode::Original (default, parity) draws the latest snapshot as is;
// InterpMode::Smooth blends the previous and the latest snapshot by the frame's tick alpha (position
// lerp, facing nlerp, roll / pitch shorter-way angle lerp, health / fade lerp; objects new this tick appear at their current state, objects
// gone this tick are dropped).
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/assets/math.hpp"
#include "alamo/core/instance_id.hpp"
#include "alamo/core/parallel.hpp"
#include "alamo/materials/constants.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/render/beams.hpp"
#include "alamo/render/fog_view.hpp"
#include "alamo/render/wind_disturbance.hpp"

namespace alamo::objects {
class GameObjectTypes;
}
namespace alamo::sim {
class SimHost;
class BattleReadView;
}

namespace alamo::render {

class GameTypeResolver;
class BeamStyleTable;  // sim_beams.hpp

inline constexpr uint8_t kNeutralTeam = 0xFF;  // SnapshotObject::team_index of neutral owners

// The faction index whose neutral flag and No_Colorization_Color an owner (player id) takes: owner_factions[owner], or the
// owner itself past the list (empty: a campaign's one player per faction); -1 for no owner (< 0).
int64_t snapshot_owner_faction(int32_t owner, std::span<const uint32_t> owner_factions);

struct SnapshotTypeWind {  // SnapshotTypeInfo::wind
    bool on = false;
    float radius = 0.0f, strength = 0.0f, alpha = 0.0f;
};

// Render-relevant data of one GameObjectType, resolved once per session.
struct SnapshotTypeInfo {
    uint32_t name_crc = 0;           // alamo::name_crc of the type name (map placements / GameTypeResolver key)
    std::string name;
    std::string model;               // .ALO name for the mode (Space_ / Land_ / Galactic_Model_Name); "" = not drawn
    float scale = 1.0f;              // Scale_Factor
    float lod_bias = 4.0f;           // LOD_Bias (kDefaultLodBias when absent)
    float max_health = 0.0f;         // Tactical_Health (health_fraction denominator)
    bool in_background = false;      // In_Background (space: drawn in the background scene)
    bool has_no_colorization = false;
    materials::float4 no_colorization{1, 1, 1, 1};
    std::vector<uint32_t> hardpoint_crcs;  // name_crc of each <HardPoints> entry, HardPoints order
    // Particle gates for the render side (R4 asks; xml_field_tables: type +0x3d bool, +0x1818 float).
    bool allow_particle_model_culling = false;  // Allow_Particle_Model_Culling: the model's particles may be culled locally (fog of war)
    float no_particle_below_detail = 0.0f;      // No_Particle_Below_Detail_Level: no particles while Particle Detail < this
    // Land damage states (Land_Damage_Thresholds / Land_Damage_Alternates, TERRAIN_WATER_POST 1.6: health picks a model
    // alternate = the _ALT index of meshes / proxies). Same length (shorter list wins); empty = no damage states.
    std::vector<float> damage_thresholds;
    std::vector<int8_t> damage_alternates;
    // R5 decorations (SurfaceFX.xml names, matched case-insensitively): SurfaceFX_Name list (dynamic tracks /
    // footprints / terrain modifiers) and Explosion_Scorch_Mark (PARTICLE types: scorch decal when the object appears).
    std::vector<std::string> surface_fx;
    std::string scorch_mark;
    // R5 fogged-model manager (FOG_OF_WAR §5.4, AI_TACTICAL §1): Last_State_Visible_Under_FOW (+0x88: a fogged object
    // stays drawn as a last-seen ghost) and Initial_State_Visible_Under_FOW (+0x89: a ghost from creation).
    bool ghost_last_state = false, ghost_initial_state = false;
    // R5 SurfaceFX particles: Max_Speed (Particle_Min_Energy is compared with speed / Max_Speed [port]); 0 = unknown.
    float max_speed = 0.0f;
    // Projectile types (xml_field_tables: Projectile_Custom_Render +0x23c int, Projectile_Width +0x464, Projectile_Length
    // +0x468, Projectile_Texture_Slot +0x46c, Projectile_Laser_Color +0x454): Projectile_Custom_Render 1 (beam) / 2 (kite)
    // are procedural lasers (lasers.hpp, legacy docs/re/PROJECTILE_NEBULA_DRAW.md 1) - their model is never loaded (`model` stays "").
    int32_t projectile_custom_render = 0;
    float projectile_width = 0.0f, projectile_length = 0.0f;
    uint8_t projectile_slot[2] = {0, 0};                  // (column, row)
    uint8_t projectile_color[4] = {255, 255, 255, 255};  // R, G, B, A
    // R5 stealth (ABILITY_VISUALS §1.1): the type's Stealth_Ability / Force_Cloak_Ability fields (nested under <Abilities>),
    // colours 0..255 in the XML -> 0..1 here (R, G, B, A); the transition time T in seconds (Stealth_Transition_Time /
    // Force_Cloak_Transition_In_Secs). has_* = the tag was found (the colour stays white, T 0 = instant, otherwise).
    bool has_stealth_color = false, has_cloak_color = false;
    float stealth_color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    float cloak_color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    float stealth_time = 0.0f, cloak_time = 0.0f;
    // vis1 t02 blob shadows (OBJECT_TYPES type +0x17bc..+0x17f0, legacy docs/re/WEATHER_VISUALS.md §4): Blob_Shadow_Material_Name
    // ("" = no blob), Blob_Shadow_Scale (width, height in world units; default 1, 1), Blob_Shadow_Intensity (default 1),
    // Blob_Shadow_Below_Detail_Level (leading integer, default 0) and Blob_Shadow_Bone_Name ("" = the object position).
    std::string blob_material;
    float blob_size[2] = {1.0f, 1.0f};
    float blob_intensity = 1.0f;
    int32_t blob_below_detail = 0;
    std::string blob_bone;
    // #728 TurretBehavior attach (0x631ea0 / 0x632120, legacy docs/re/MCX4_T15_RE_ANSWERS.md "GameObjectType.Barrel_Bone_Name"
    // [H]): Turret_Bone_Name (+0x540, yawed) and Barrel_Bone_Name (+0x560, pitched) on the type's model; "" = none.
    std::string turret_bone, barrel_bone;
    // #728 HOLSTER_WEAPON (HeroUnit +0x2298 / +0x22b8 / +0x22c4, legacy docs/re/CU8F_T01_T02_T07_RE.md §2.3 [H]): the
    // bone moved between Holster_Holstered_Bone_Translation and Holster_Drawn_Bone_Translation; "" = none.
    std::string holster_bone;
    float holster_drawn_at[3] = {0, 0, 0}, holster_holstered_at[3] = {0, 0, 0};
    // mcx4 t15 (MCX4_T15_RE_ANSWERS "GameObjectType.Exclude_From_Distance_Fade", render set-up 0x3a4820 [M]): the type is
    // not faded out with camera distance (props, skydomes): no Object_Fade_End cull for its instances.
    bool no_distance_fade = false;
    // #1237 User_Bound_Min / User_Bound_Max: the model's bound box override (0x12db90 [H]), set when the min is not
    // (0, 0, 0) (the type's default; the max is taken as given).
    bool has_user_bounds = false;
    float user_bound_min[3] = {0, 0, 0}, user_bound_max[3] = {0, 0, 0};
    // #733 Shield_Normal_Color (+0x21d4) / Shield_Upgraded_Color (+0x21e4): the MeshShield Color of a BASE_SHIELD
    // generator (0x56b2d0 [H]); the type constructor's defaults are (0, 0, 1, 1) and (1, 0, 1, 1).
    float shield_normal_color[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    float shield_upgraded_color[4] = {1.0f, 0.0f, 1.0f, 1.0f};
    // #733 Shield_Sub_Mesh (+0x23c0): the sub-mesh a shielded unit hides while its shield is down (0x549810 [H]); "" = none.
    std::string shield_sub_mesh;
    // #733 Tread_Scroll_Rate (+0x1b6c, constructor default 0.167) of a type with the TREAD_SCROLL behaviour (0x629760 [H]);
    // 0 for every other type.
    float tread_scroll_rate = 0.0f;
    // #733 Occlusion_Silhouette_Enabled (type +0xd9): with GameConstants.Occlusion_Silhouettes_Enabled on, the object's
    // model gets the two OcclusionRenderPass entries (0x3a9630 -> 0x3939f0 [H]): its parts hidden behind other geometry
    // draw in the owner's colour (Instance::silhouette).
    bool occlusion_silhouette = false;
    // #733 DYNAMIC_TRANSFORM (init 0x638050, service 0x638100 [H]): after Dynamic_Transform_Delay_Seconds the colour springs
    // from _Start_Color to _End_Color (smooth time Dynamic_Transform_Seconds) and the scale from _Start_Scale to
    // _End_Scale (smooth time 1 s). Type constructor defaults: delay 0, scales 0, seconds 0, colours (1, 1, 1, 1).
    bool dynamic_transform = false;  // the type has the behaviour
    float dt_delay = 0.0f, dt_start_scale = 0.0f, dt_end_scale = 0.0f, dt_seconds = 0.0f;
    float dt_start_color[4] = {1.0f, 1.0f, 1.0f, 1.0f}, dt_end_color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    // #733 WIND_DISTURBANCE (0x6247e0 [H], wind_disturbance.hpp): the type has the behaviour in the table's mode, and its
    // Wind_Disturbance_Radius (+0x448), _Strength (+0x44c) and _Sphere_Alpha (+0x450) (0 when unset).
    SnapshotTypeWind wind;
    // SELECTABLE in the Behavior list or the list of the table's mode: only such an object is brightened under the
    // cursor (SimInstanceBuilder::set_hover).
    bool selectable = false;
};

// Current _ALT index for a health fraction (SnapshotObject::alt), TACTICAL_GAPS §6.3 (0x3ac290) [H]: walk EVERY
// Land_Damage_Thresholds entry in list order, each with fraction <= t_k sets alt := Land_Damage_Alternates[k] (the last
// match wins, default 0). No mode test: space types with thresholds use it too. The model applies it only while
// alt <= its highest ALT index (SimInstanceBuilder::applied_alt). Data quirk kept: thresholds "1" / alternates "3" shows
// alt 3 at full health.
int8_t damage_alt_index(const SnapshotTypeInfo& t, float health_fraction);

// Text of a tag on a type: the merged typed view when the tag is a GameObjectType field, else the raw store along the
// variant chain (own value first). Shared with the galactic snapshot (R2).
std::string type_text(const objects::GameObjectTypes& types, objects::TypeIndex t, std::string_view tag);
// #733 Land_Terrain_Model_Mapping (the type's land model resolver 0x375380 [H], docs/re/LAND_TERRAIN_MODEL.md): the list
// is (environment, model) pairs; the model of the first pair whose environment is `environment` (case-insensitive), or
// "" when none matches (the caller keeps Land_Model_Name).
std::string land_terrain_model(std::span<const std::string> mapping, std::string_view environment);

class SnapshotTypeTable {
public:
    // One entry per TypeIndex of `types`. With a GameTypeResolver (the same one MapScene uses) the model, scale,
    // LOD_Bias, In_Background, No_Colorization_Color, hardpoint list, MP palette and neutral factions come from it,
    // so sim objects look exactly like the map's placements; without it they come from the typed object view
    // (variants merged by GameObjectTypes), the default MP palette and "owner < 0 = neutral".
    // `land_environment` (land only): the map's environment name (Temperate, Arctic, ...) for Land_Terrain_Model_Mapping.
    void build(const objects::GameObjectTypes& types, objects::ModeKind mode, const GameTypeResolver* resolver = nullptr,
               std::string_view land_environment = {});
    // MapScene draws the load-time sky with the map's angles. Omit those models from the store snapshot.
    void omit_skydomes(std::span<const std::string> names);
    size_t size() const { return info_.size(); }
    uint64_t instance() const { return id_.value(); }  // new with every build(): for caches of find()
    const SnapshotTypeInfo& operator[](objects::TypeIndex t) const { return info_[t]; }
    bool valid(objects::TypeIndex t) const { return t < info_.size(); }
    objects::ModeKind mode() const { return mode_; }
    bool space() const { return mode_ == objects::ModeKind::Space; }
    // The owner's colour (0x396190 [H]): radar blips, unit icons, the occlusion silhouette. Non-neutral owner -> its display
    // colour, else palette[owner % 9]; neutral -> the type's No_Colorization_Color when set, else the owner faction's.
    materials::float4 owner_color(int32_t owner, objects::TypeIndex type) const;
    // The colour of an object's hull (0x3935b0 [H]) and its palette index (kNeutralTeam for a neutral owner). The owner's
    // colour in a skirmish; with set_faction_hulls every owner's hulls take the neutral rule above, except a capture point's
    // (0x5013b0 colours those by owner).
    materials::float4 hull_color(int32_t owner, objects::TypeIndex type, uint8_t& index) const;
    // A campaign battle (#2189): retail turns its object manager's owner colouring (+0x63c, 0x2a74f0) on only for a battle of
    // type 3: skirmish, multiplayer, and a campaign battle that starts under the story reward SKIRMISH_RULES (0x28fda0).
    void set_faction_hulls(bool on) { faction_hulls_ = on; }
    // the palette index (0..8) a non-neutral owner uses instead of owner % 9: owner k takes colours[k]; owners past
    // the list keep owner % 9. Presentation only (the sim never reads a colour). Empty = every owner % 9.
    void set_owner_colours(std::vector<uint8_t> colours) { owner_colours_ = std::move(colours); }
    // #468 (0x396190 -> 0x33e340 [H], docs/re/GAMEPLAY_OPTIONS_AND_MOUSE.md t10): a colour, per player id, that replaces a
    // non-neutral owner's palette entry in owner_color (outside the MP-colour mode). nullopt / owners past the list keep
    // the palette.
    void set_owner_display_colors(std::vector<std::optional<materials::float4>> colors) { display_colors_ = std::move(colors); }
    const std::vector<std::optional<materials::float4>>& owner_display_colors() const { return display_colors_; }
    // The faction (FactionFiles index, the order of the neutral flags) of each player id. A skirmish's players are the slots
    // and then the Create_Player_In_Multiplayer_Games factions, so player k is not faction k: without this the neutral
    // check read faction k's flag, and Thrawn's Revenge's Neutral-owned palace took palette colour 2 (green). Empty = the
    // player id is the faction index (a campaign's one player per faction). Owners past the list are their own index.
    void set_owner_factions(std::vector<uint32_t> factions) { owner_factions_ = std::move(factions); }
    // Tests / tools: replace the model of every type (e.g. a debug box for model-less synthetic types).
    void set_model(objects::TypeIndex t, std::string model) { info_[t].model = std::move(model); }
    // Tests / tools: replace a type's R5 decoration fields.
    void set_decorations(objects::TypeIndex t, std::vector<std::string> surface_fx, std::string scorch_mark) {
        info_[t].surface_fx = std::move(surface_fx);
        info_[t].scorch_mark = std::move(scorch_mark);
    }
    void set_ghosts(objects::TypeIndex t, bool last_state, bool initial_state) {
        info_[t].ghost_last_state = last_state;
        info_[t].ghost_initial_state = initial_state;
    }
    void set_max_speed(objects::TypeIndex t, float v) { info_[t].max_speed = v; }
    // vis1 t02 (tests / hosts): the type's blob shadow fields.
    void set_blob_shadow(objects::TypeIndex t, std::string material, float width, float height, int32_t below_detail,
                         std::string bone = {}, float intensity = 1.0f) {
        SnapshotTypeInfo& i = info_[t];
        i.blob_material = std::move(material);
        i.blob_size[0] = width;
        i.blob_size[1] = height;
        i.blob_below_detail = below_detail;
        i.blob_bone = std::move(bone);
        i.blob_intensity = intensity;
    }
    void set_projectile_render(objects::TypeIndex t, int32_t custom_render, float width, float length, uint8_t slot_col = 0,
                               uint8_t slot_row = 0) {
        info_[t].projectile_custom_render = custom_render;
        info_[t].projectile_width = width;
        info_[t].projectile_length = length;
        info_[t].projectile_slot[0] = slot_col;
        info_[t].projectile_slot[1] = slot_row;
        if (custom_render == 1 || custom_render == 2) info_[t].model.clear();
    }
    void set_projectile_color(objects::TypeIndex t, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        info_[t].projectile_color[0] = r;
        info_[t].projectile_color[1] = g;
        info_[t].projectile_color[2] = b;
        info_[t].projectile_color[3] = a;
    }
    // Tests / tools: a type's R5 stealth look (colour R, G, B, A in 0..1, transition time in seconds), Stealth_Ability or
    // Force_Cloak_Ability.
    // Tests / tools: a type's #1237 user bound box (has_user_bounds = min not (0, 0, 0), as the table build).
    void set_user_bounds(objects::TypeIndex t, const float (&mn)[3], const float (&mx)[3]) {
        for (int k = 0; k < 3; ++k) {
            info_[t].user_bound_min[k] = mn[k];
            info_[t].user_bound_max[k] = mx[k];
        }
        info_[t].has_user_bounds = mn[0] != 0.0f || mn[1] != 0.0f || mn[2] != 0.0f;
    }
    void set_stealth(objects::TypeIndex t, const float color[4], float seconds, bool force_cloak = false) {
        float* c = force_cloak ? info_[t].cloak_color : info_[t].stealth_color;
        for (int k = 0; k < 4; ++k) c[k] = color[k];
        (force_cloak ? info_[t].has_cloak_color : info_[t].has_stealth_color) = true;
        (force_cloak ? info_[t].cloak_time : info_[t].stealth_time) = seconds;
    }
    // Tests / tools: a type's #733 shield look (Shield_Normal_Color, Shield_Upgraded_Color, Shield_Sub_Mesh).
    void set_shield_look(objects::TypeIndex t, const float (&normal)[4], const float (&upgraded)[4], std::string sub_mesh) {
        for (int k = 0; k < 4; ++k) {
            info_[t].shield_normal_color[k] = normal[k];
            info_[t].shield_upgraded_color[k] = upgraded[k];
        }
        info_[t].shield_sub_mesh = std::move(sub_mesh);
    }
    void set_tread_scroll_rate(objects::TypeIndex t, float rate) { info_[t].tread_scroll_rate = rate; }  // tests / tools
    // Tests / tools: a type's #733 Occlusion_Silhouette_Enabled.
    void set_occlusion_silhouette(objects::TypeIndex t, bool on) { info_[t].occlusion_silhouette = on; }
    // Tests / tools: a type's #733 DYNAMIC_TRANSFORM (sets dynamic_transform).
    void set_dynamic_transform(objects::TypeIndex t, float delay, float start_scale, float end_scale, float seconds,
                               const float (&start_color)[4], const float (&end_color)[4]) {
        SnapshotTypeInfo& i = info_[t];
        i.dynamic_transform = true;
        i.dt_delay = delay;
        i.dt_start_scale = start_scale;
        i.dt_end_scale = end_scale;
        i.dt_seconds = seconds;
        for (int k = 0; k < 4; ++k) {
            i.dt_start_color[k] = start_color[k];
            i.dt_end_color[k] = end_color[k];
        }
    }
    void set_selectable(objects::TypeIndex t, bool on) { info_[t].selectable = on; }  // tests / tools
    // Tests / tools: a type's #733 wind disturbance (behaviour present, radius, strength, sphere alpha).
    void set_wind_disturbance(objects::TypeIndex t, bool on, float radius, float strength, float alpha) {
        info_[t].wind = {on, radius, strength, alpha};
    }
    const std::array<materials::float4, 9>& palette() const { return palette_; }
    // Type by name (case-insensitive), objects::kNone when unknown.
    objects::TypeIndex find(std::string_view name) const;

private:
    bool neutral_owner(int32_t owner) const;
    uint8_t palette_index(int32_t owner) const;  // a non-neutral owner's MP palette entry
    materials::float4 no_colorization(int32_t owner, objects::TypeIndex type) const;  // the type's, else the owner faction's

    objects::ModeKind mode_ = objects::ModeKind::Space;
    std::vector<SnapshotTypeInfo> info_;
    InstanceId id_;
    std::vector<std::pair<std::string, objects::TypeIndex>> by_name_;  // upper-case name, sorted (lookup only)
    std::array<materials::float4, 9> palette_{};
    std::vector<uint8_t> owner_colours_;  // set_owner_colours
    std::vector<std::optional<materials::float4>> display_colors_;  // set_owner_display_colors
    std::vector<uint32_t> owner_factions_;             // set_owner_factions
    bool faction_hulls_ = false;                       // set_faction_hulls
    std::vector<uint8_t> capture_point_;               // per type: it has the CAPTURE_POINT behaviour
    std::vector<uint8_t> neutral_;                     // per faction (FactionFiles order)
    std::vector<materials::float4> no_colorization_;   // per faction: its No_Colorization_Color
};

enum SnapshotFlag : uint8_t {
    kSnapDying = 0x01,       // destroyed this tick, flushed at the next store update (fade 0)
    kSnapBackground = 0x02,  // In_Background type on a space map (background scene)
    kSnapDrawable = 0x04,    // the type has a model
    // R5: hidden from the LOCAL player (FOG_OF_WAR §5.4 HideWhenFogged: FOW_Object_Hidden(local, obj, 0), or an enemy
    // that Is_Stealthed). Presentation only: set between ticks by apply_battle_fog / apply_fog_hidden; the instance
    // builder fades such objects out (and back in), their particles stop drawing.
    kSnapFogHidden = 0x08,
    // R3: a detached corpse (the sim removed the store object at death; anim::Corpse keeps type / owner / transform and
    // its AnimWorld row of the same id). Added by add_snapshot_corpses; fade = the corpse alpha.
    kSnapCorpse = 0x10,
    // R3: inside a garrison / transport (not drawn, no particles; the sim keeps the object). Set by apply_contained.
    kSnapContained = 0x20,
    // R5 stealth (ABILITIES_HARDPOINTS §3.7, TACTICAL_GAPS §2.3 Force_Cloak): while applied, meshes named BASEMESH are
    // hidden and STEALTH meshes shown. Set by apply_battle_state (AbilitySystem::is_stealthed or an active STEALTH (48) /
    // FORCE_CLOAK (54) unit ability [port: the applied flag SAP +0x2a4 itself is not exposed]).
    kSnapStealthMeshes = 0x40,
    // a store death clone (objects::kFlagDeathClone, dying / removing): drawn while it plays its death, but
    // not a HUD unit and never hovered or picked.
    kSnapDeathClone = 0x80,
};

struct SnapshotObject {
    objects::ObjectId id = objects::kNoObjectId;
    objects::TypeIndex type = objects::kNone;
    int32_t owner = -1;
    Vec3 position{};
    Vec3 facing{1, 0, 0};
    float health = 0.0f;
    float health_fraction = 1.0f;  // what a health bar shows: health / Tactical_Health (1 when the type has none), or
                                   // a combat unit's ObjectLook::bar_health
    float lod_bias = 4.0f;
    float fade = 1.0f;             // LIGHT_SCALE.w
    materials::float4 team_color{1, 1, 1, 1};  // the hull's (SnapshotTypeTable::hull_color)
    uint8_t team_index = kNeutralTeam;
    uint8_t flags = 0;
    int8_t alt = 0;                // current model _ALT index (damage state, land and space - see damage_alt_index)
    float shield_fraction = -1.0f; // R5: shield points / max (CombatSystem::shield_fraction); -1 = no shields / unknown
    uint32_t hardpoint_first = 0;  // into SimSnapshot::hardpoint_destroyed (count = the type's hardpoints)
    uint32_t hardpoint_count = 0;
    // Attitude on top of the facing frame (radians; object_transform): roll right-handed about the forward axis (positive
    // = right wing down), pitch right-handed about the left axis (positive = nose down), pitch applied first. Live
    // objects: the movement attitude of fighters / flyers (apply_snapshot_attitude, apply_battle_state; the facing stays
    // the level heading); R3 spin-away corpses: the spin roll. 0 otherwise.
    float roll = 0.0f;
    float pitch = 0.0f;
    // #728: a TURRET unit's turret elevation / yaw (degrees, relative to the body; MovementSystem UnitView), drawn on the
    // type's turret / barrel bones. 0 for everything else. Not in digest().
    float turret_pitch = 0.0f, turret_yaw = 0.0f;
    // #728: how far a HOLSTER_WEAPON hero's holster bone is drawn (BattleReadView::holster_draw): 1 drawn, 0
    // holstered, -1 no holster. Not in digest().
    float holster = -1.0f;
    // #335: a map placement's tilt (radians, sim::MapPlacementPose; apply_battle_placements): the model is drawn
    // F Ry(tilt_y) Rx(tilt_x), F the facing frame above (roll / pitch included). 0 for everything else. Not in digest().
    float tilt_x = 0.0f;
    float tilt_y = 0.0f;
    // R5: active unit-ability types (bit t of ability_bits[t / 64], AbilitySystem::is_active; apply_battle_state) and the
    // stealth mesh state (kSnapStealthMeshes). Snapshot-to-snapshot changes are this tick's ability events.
    uint64_t ability_bits[2] = {0, 0};
    bool ability_active(uint32_t t) const { return t < 128 && ((ability_bits[t / 64] >> (t % 64)) & 1u) != 0; }
    // R5 stealth fade time override (ABILITY_VISUALS §1.1/§6): seconds of the stealth spring's smooth time while the
    // fade target changes; 0 = the type's Stealth_Transition_Time / Force_Cloak_Transition_In_Secs. apply_battle_state
    // sets kStealthBreakFade (0.3 s, the firing / stun break) when the ability is still active but no longer applied.
    // Presentation only, not in digest().
    float stealth_time = 0.0f;
    // q6 t19 (OBJECT_SCRIPTS §10.3, Lua Hide(true): the model hide switch 0x264c80 + obj +0x3a2 bit 0): set between ticks by
    // apply_script_hidden. The model and its particles are not drawn, no last-seen ghost is made (FoggedModelManager
    // 0x4eb020), no surface FX / foot plants play (surface type 0x11); the host also drops its radar blip, mutes its sounds
    // and skips it in the mouse pick. Presentation only, not in digest().
    bool script_hidden = false;
    // #732 obj +0x3cc: converted by a Tactical_Bribe (AbilitySystem::bribed; apply_battle_state). The colour callback
    // 0x3a0c20 then multiplies the model colour by the owner faction's Bribed_Color (SimInstanceBuilder::set_bribed_colors).
    // Presentation only, not in digest().
    bool bribed = false;
    // The squad (team container) the object belongs to, kNoObjectId: none (apply_battle_state). Not in digest().
    objects::ObjectId squad = objects::kNoObjectId;
    // #1343 marked by a Find_Weakness ability (AbilitySystem::weakness_marks; apply_battle_state): 0x392ba0(pick, 4)
    // runs the colour cycle with GameConstants.GUI_Cycle_Color on it (SimInstanceBuilder::set_weakness_cycle).
    // Presentation only, not in digest().
    bool weakness_marked = false;
    // #734 0x437b60 [H]: a space combat unit inside a nebula field (Is_Nebula + SPACE_OBSTACLE circle, space_fields;
    // apply_battle_state). The colour callback 0x3a0c20 fades it towards Nebula_Effect_Color
    // (SimInstanceBuilder::set_nebula_color). Presentation only, not in digest().
    bool in_nebula = false;
    // #733 the shield look (kShieldLook* bits; apply_battle_state): a BASE_SHIELD generator's pack (Set_State 0x56b540)
    // and a shielded unit's shield state (Set_Shield 0x549810). Presentation only, not in digest().
    uint8_t shield_look = 0;
    // bkx1 t05 (BKX1_RENDER_RE §1): the engine glow inputs of a space unit with a non-fighter locomotor
    // (apply_battle_state): kEngineGlow* bits (hardpoints.hpp), the timed engine disable's frames left (0 = none or
    // permanent) and speed / effective max speed. Presentation only, not in digest().
    uint8_t engine_flags = 0;
    uint32_t engine_timer_frames = 0;
    float engine_speed_ratio = 0.0f;
};
// #733 SnapshotObject::shield_look bits.
inline constexpr uint8_t kShieldLookBase = 0x01;      // a BASE_SHIELD generator whose pack was evaluated (state 1 or 2)
inline constexpr uint8_t kShieldLookBaseOn = 0x02;    // ... and its shield is on (state 1)
inline constexpr uint8_t kShieldLookUpgraded = 0x04;  // ... and the pack's upgraded byte is set
inline constexpr uint8_t kShieldLookDown = 0x08;      // a shielded unit at 0 points or locked out (0x549810 state 2)
inline constexpr uint8_t kAbilityStealth = 48, kAbilityForceCloak = 54;
inline constexpr float kStealthBreakFade = 0.3f;  // spring smooth time of a stealth break (firing / stun / bribe / earthquake)

// R5 ability events of one tick, derived from two consecutive snapshots (snapshot_ability_events): the sim's own
// AbilitySystem events are cleared inside the tick, so the render side sees the state changes.
enum class SnapshotAbilityKind : uint8_t { Activated = 0, Deactivated = 1, StealthOn = 2, StealthOff = 3 };
struct SnapshotAbilityEvent {
    objects::ObjectId id = objects::kNoObjectId;
    uint8_t type = 0;  // unit-ability type (stealth events: 0)
    SnapshotAbilityKind kind = SnapshotAbilityKind::Activated;
};

// A render attachment the sim reports for an object (Int-B: TacticalBattle::attached_effects(), Damaged_Smoke_Asset_Name
// when the hull crossed 75 % / 50 %): the particle system `asset` stays on the object while it exists. Copied into the
// snapshot as plain data (render never holds sim objects).
struct SnapshotEffect {
    objects::ObjectId id = objects::kNoObjectId;
    std::string asset;     // particle ALO name
    uint8_t percent = 75;  // threshold that attached it (75 / 50): one attachment per (object, percent);
                           // R4 ability effects: kEffectAbilityBase + unit-ability type; R5 Lua: kEffectLua
    uint32_t frame = 0;    // battle frame of the report
    // R5 Lua GameObjectWrapper.Attach_Particle_Effect(type [, bone]) (lua::ParticleEffectRequest): seq + 1 of the request
    // (0 = not a Lua effect; one system per request, keyed by it) and the bone the system follows ("" = the root).
    uint32_t lua_seq = 0;
    std::string bone{};  // may list candidates, comma separated (the first the model has)
    // an ability one-shot (ability_fx.hpp): its occurrence number (0 = none; one system per occurrence).
    uint32_t fx_seq = 0;
};
// R4: SnapshotEffect::percent of an active unit ability's Particle_Effect (128 + ability type 0..75).
inline constexpr uint8_t kEffectAbilityBase = 128;
// R5: SnapshotEffect::percent of a Lua Attach_Particle_Effect request (with lua_seq != 0).
inline constexpr uint8_t kEffectLua = 255;
// R5: SnapshotEffect::percent of a sensor jammer's Owner_Particle_Effect (ABILITY_VISUALS §3; one system per jammer object).
inline constexpr uint8_t kEffectJamming = 240;

// R5: one hardpoint destruction reported by the sim this tick (CombatSystem::hardpoint_events), in event order. The
// instance builder applies them in this order before the destroyed bits (B.10: the destruction order decides
// overlapping show / hide subtrees); bits alone fall back to HardPoints order.
struct SnapshotHardpointEvent {
    objects::ObjectId id = objects::kNoObjectId;
    uint32_t index = 0;  // HardPoints list index
};

// R3 muzzle flash (legacy docs/re/ANIM_PARTICLES.md A.7 attack row: muzzle sub-objects per fire bone are shown and re-hidden after 4
// ticks [M]): the sim's muzzle state of one object this tick. The builder shows every mesh / proxy whose own bone is
// `bone` (case-insensitive; e.g. MuzzleA_00 -> MuzzleA_00_Flash, ALO-hidden by default) on the object's model, or on
// its Model_To_Attach of hardpoint `hardpoint` (>= 0) when the fire bone lives there.
// sim::SimAnimation::Muzzle gives a skeleton bone index of the object's model (bone_index) or -1 = "the object's own
// weapon": with neither a name nor an index the builder shows every bone whose name starts with "Muzzle" (MuzzleA_00 ...).
struct SnapshotMuzzle {
    objects::ObjectId id = objects::kNoObjectId;
    std::string bone;
    int32_t hardpoint = -1;
    int32_t bone_index = -1;
};

// R5 foot plant (ANIM / AnimationSFXMaps SURFACE rows: the sim's per-tick foot-plant events). `trigger` = the SurfaceFX
// trigger name when the event carries one (AT_AT_FOOTPRINT, ATAA_FOOTPRINT_LEFT ...), else the decoration code picks
// one from the type's SurfaceFX_Name list; foot 0 = left, 1 = right.
struct SnapshotFootPlant {
    objects::ObjectId id = objects::kNoObjectId;
    uint8_t foot = 0;
    Vec3 position{};
    std::string trigger;
};

// R5 particle effect at a world point (footprint puffs) or attached to an object (SurfaceFX water wakes); keyed so the
// particle attachments keep one system per key while it is listed.
struct SimWorldEffect {
    uint64_t key = 0;
    std::string asset;            // particle ALO name
    objects::ObjectId owner = objects::kNoObjectId;  // != none: follows the object (its transform at sync time)
    Vec3 position{};
    Vec3 facing{1, 0, 0};
    // R4 scalar setter caller (STRATEGIC_GAPS §6.2, SurfaceFX 0x5ee570: index 0 = intensity, smoothing 0.1 s); < 0 = none.
    float intensity = -1.0f;
    // #76 t08: an effect without an owner placed with retail Euler angles instead of `facing`: (roll, pitch, yaw) in
    // degrees, drawn with terrain::placement_transform (R = Rz(yaw) Ry(pitch) Rx(roll), the map placements' rule).
    bool use_rotation = false;
    float rotation_deg[3] = {0.0f, 0.0f, 0.0f};
    // #76 t08 [port]: != none (and no owner): `position` is an offset from this object's position, drawn from the
    // object's interpolated position, so the effect does not lead the drawn unit by up to a tick. The orientation stays.
    objects::ObjectId anchor = objects::kNoObjectId;
};

// A live projectile of the battle's CombatSystem (flat table, not store objects): CombatSystem::projectile(i) copied as
// plain data by apply_battle_projectiles. `type` = the GameObjectType of its ProjectileDesc (by name; kNone = unknown).
struct SnapshotProjectile {
    uint32_t serial = 0;          // CombatSystem projectile serial (stable for the projectile's life; interpolation key)
    uint32_t desc = 0;            // ProjectileDesc index
    objects::TypeIndex type = objects::kNone;
    int32_t owner = -1;
    objects::ObjectId shooter = objects::kNoObjectId;
    Vec3 position{};
    Vec3 direction{1, 0, 0};      // normalised flight direction
    float speed = 0.0f;           // units per sim tick (position advances by direction x speed)
};

// R5 sensor jamming (ABILITY_VISUALS §3, presentation only; filled by apply_battle_jamming, jam_fx.hpp draws it).
// One record per object with an applied Sensor_Jamming_Ability that has NO Owner_Particle_Effect (that one is a
// SnapshotEffect of percent kEffectJamming instead): the radius blob of side 2 x radius centred on the jammer.
struct SnapshotJammer {
    objects::ObjectId id = objects::kNoObjectId;  // the jammer object (its position comes from the frame's object)
    int32_t owner = -1;
    float radius = 0.0f;           // the radius the sim jams with (unit ability 63 Effective_Radius / Passive_Missile_Shield_Radius)
    bool allied = false;           // the jammer's owner is the local player or not its enemy (when the snapshot was filled)
    bool show_to_enemies = false;  // Show_Blob_To_Enemies
    std::string blob_material;     // Blob_Material_Name (ShadowBlobMaterials.xml; "" = Sensor_Jamming_Blob [M])
    float blob_color[4] = {1.0f, 1.0f, 1.0f, 1.0f};  // Blob_Color 0..1
};
struct SnapshotJamming {
    std::vector<SnapshotJammer> jammers;       // ascending jammer id
    std::vector<objects::ObjectId> jammed;     // objects with Is_Jammed (CombatSystem::is_jammed), ascending id
    bool is_jammed(objects::ObjectId id) const { return std::binary_search(jammed.begin(), jammed.end(), id); }
    // Radar filter 0x35b4d0 (ABILITY_VISUALS 1.4): objects hostile to the local player that are Is_Stealthed (not detected),
    // ascending id. Their radar blip is dropped like a jammed one.
    std::vector<objects::ObjectId> stealthed;
    bool is_stealthed(objects::ObjectId id) const { return std::binary_search(stealthed.begin(), stealthed.end(), id); }
    // vis1 t08 (ABILITY_PARTICLES §8): the owners of an applied Force_Healing with a Heal_Range_Blob_Material, ascending id:
    // radius = Heal_Range, blob_material / blob_color = the special's (allied / show_to_enemies unused). Drawn only under
    // a selected owner of the local player (render::heal_range_blobs).
    std::vector<SnapshotJammer> heal_blobs;
};

// ---- R5 ability beams (ABILITY_VISUALS §2, §4, §6 finding 1; presentation only; filled by apply_battle_beams /
// apply_battle_state, resolved to world endpoints by sim_beams.hpp, drawn by Renderer::set_beams): one record per active
// tractor beam (30), energy weapon (31), super laser (55, firing), laser-defense zap (56, this tick's) and leech shields
// (58). The ability's beam fields are already resolved to texture / width / colour / frames over the GC fallbacks (4.2).
struct SnapshotBeam {
    uint8_t kind = 0;                                       // kBeamTractor / kBeamEnergyWeapon / kBeamSuperLaser / kBeamLaserZap / kBeamLeech
    objects::ObjectId owner = objects::kNoObjectId;         // the beam's source object (start bone)
    objects::ObjectId target = objects::kNoObjectId;        // far end object (centre + Ranged_Target_Z_Adjust, or its hardpoint bone)
    bool fixed_end = false;                                 // zap / continuation: `end` is the far end, `target` is not used
    Vec3 end{};
    int32_t hardpoint = -1;                                 // energy weapon: the targeted hardpoint (HardPoints index), -1 = the centre
    float end_z_adjust = 0.0f;                              // the target type's Ranged_Target_Z_Adjust (added to the centre)
    uint32_t frame = 0;                                     // battle frame of the record (zap identity)
    BeamStyle style;
    // #1294 cable (kBeamCable): the special's state and service counter (AppliedSpecialView) and the user's effective max
    // speed (apply_battle_beams; 0 unknown).
    uint8_t phase = 0;
    int32_t counter = 0;
    float speed = 0.0f;
};

struct SimSnapshot {
    uint64_t tick = 0;       // SimHost global frame of the finished tick
    uint64_t mode_frame = 0;  // the tactical mode's frame
    objects::ModeKind mode = objects::ModeKind::Space;
    std::vector<SnapshotObject> objects;       // ascending id
    std::vector<uint8_t> hardpoint_destroyed;  // 1 = destroyed, ranges per object
    // #728: (pitch, yaw) in degrees per hardpoint_destroyed entry, 2 floats each (CombatSystem::hardpoint_turret_pose);
    // empty when no hardpoint is turned.
    std::vector<float> hardpoint_turret;
    std::vector<SnapshotEffect> effects;       // attached effects of objects in `objects`: ascending id, report order per id
    std::vector<SnapshotHardpointEvent> hardpoint_events;  // R5: this tick's destructions, event order
    std::shared_ptr<const FogFrameInput> fog;  // R5: the local player's FOW grid (null = no fog of war)
    std::vector<SnapshotMuzzle> muzzles;       // R3: muzzles showing this tick (ascending id)
    std::vector<SnapshotFootPlant> foot_plants;  // R5: this tick's foot plants (event order)
    std::vector<SnapshotAbilityEvent> ability_events;  // R5: changes against the previous snapshot (ascending id, type)
    std::vector<SnapshotProjectile> projectiles;  // live projectiles (ascending serial; apply_battle_projectiles)
    std::vector<SnapshotBeam> beams;              // R5: ability beams (ascending owner id, then kind; apply_battle_beams;
                                                  // vis1 t08 drain bolts appended after them)
    SnapshotJamming jamming;                      // R5: sensor jamming (apply_battle_jamming)
    // world-placed sim effects (Base_Shield_Penetration_Particle at the dome contact; apply_battle_ability_fx),
    // synced with the decoration effects (keys (id << 8) | 2).
    std::vector<SimWorldEffect> world_effects;
    uint32_t store_objects = 0;                // objects in the store (incl. not drawable / dying)
    const SnapshotObject* find(objects::ObjectId id) const;  // binary search, null if absent
    // Ordered digest of every field (thread-determinism tests).
    uint64_t digest() const;
};

struct SnapshotOptions {
    bool drawable_only = true;  // skip objects whose type has no model
    uint32_t grain = 128;       // ParallelFor grain
};

// Builds `out` from a store (const access only). `table` must have been built for the store's types.
void build_snapshot(const objects::ObjectStore& store, uint64_t tick, uint64_t mode_frame, const SnapshotTypeTable& table,
                    SimSnapshot& out, const ParallelFor& pf = serial_for, const SnapshotOptions& options = {});
// The top tactical mode of a host (false and `out` emptied when there is none).
bool capture_snapshot(const sim::SimHost& host, const SnapshotTypeTable& table, SimSnapshot& out,
                      const ParallelFor& pf = serial_for, const SnapshotOptions& options = {});

// #733 the frame's wind disturbance records (wind_disturbance.hpp, 0x6247e0 [H]): one per object of `curr` whose type
// has WIND_DISTURBANCE and that moved since `prev` (matched by id), in ascending id. The move is the distance per tick
// (prev -> curr over curr.tick - prev.tick ticks, retail: per logic frame); the yaw is the facing's heading. No `prev`,
// or an object absent from it: no record.
std::vector<WindDisturbance> wind_disturbances(const SimSnapshot* prev, const SimSnapshot& curr, const SnapshotTypeTable& table);

// Int-B consumers (after build / capture, before publish). Effects: entries with an empty asset or whose object is not
// in `snap.objects` are dropped; the rest are stored by ascending id (stable: report order kept per id).
void set_snapshot_effects(SimSnapshot& snap, std::span<const SnapshotEffect> effects);
// The same rule, appended to the effects already set (kept ascending by id, stable).
void append_snapshot_effects(SimSnapshot& snap, std::span<const SnapshotEffect> effects);
// R5 Lua Attach_Particle_Effect: lua::ParticleEffectRequest-like records (fields frame, seq, object, type, type_name,
// bone) made on or after `since_frame` (the battle's first global frame: earlier requests name other modes' object ids)
// -> SnapshotEffects (percent kEffectLua, lua_seq = seq + 1, bone). Asset = the type's model in `table` (by index when
// it names the same type, else by name), else the type name itself (an ALO name). Header template: render does not
// link engine/lua.
template <class RequestRange>
std::vector<SnapshotEffect> snapshot_lua_effects(const RequestRange& requests, const SnapshotTypeTable& table, uint64_t since_frame) {
    std::vector<SnapshotEffect> out;
    for (const auto& r : requests) {
        if (static_cast<uint64_t>(r.frame) < since_frame) continue;
        SnapshotEffect e;
        e.id = static_cast<objects::ObjectId>(r.object);
        e.percent = kEffectLua;
        e.frame = static_cast<uint32_t>(r.frame);
        e.lua_seq = static_cast<uint32_t>(r.seq) + 1u;
        e.bone = r.bone;
        objects::TypeIndex t = table.find(r.type_name);
        if (t == objects::kNone && r.type >= 0 && table.valid(static_cast<objects::TypeIndex>(r.type))) t = static_cast<objects::TypeIndex>(r.type);
        e.asset = t != objects::kNone && table.valid(t) && !table[t].model.empty() ? table[t].model : std::string(r.type_name);
        if (!e.asset.empty()) out.push_back(std::move(e));
    }
    return out;
}
// Destroyed hardpoints from a source that knows them per (object, HardPoints index) - the battle's CombatSystem, whose
// hardpoints are flat sub-records: written into snap.hardpoint_destroyed for
// every object with `count(id)` == its type's hardpoint count (other counts: a different list, left alone).
void apply_hardpoint_source(SimSnapshot& snap, const std::function<uint32_t(objects::ObjectId)>& count,
                            const std::function<bool(objects::ObjectId, uint32_t)>& destroyed);
// the movement attitude of live objects (FIGHTER_FLYING §1.1: fighter roll / pitch, flyer bank / pitch, bike
// lean) from a source that knows it per object id (TacticalBattle::unit_attitude: radians, SnapshotObject::roll / pitch
// conventions). Every object that is not a corpse (kSnapCorpse) and for which `source` returns true gets roll / pitch
// (non-finite values -> 0); the others keep theirs. Null source: no-op.
void apply_snapshot_attitude(SimSnapshot& snap, const std::function<bool(objects::ObjectId, float& roll, float& pitch)>& source);
// R5: this tick's hardpoint destructions (event order); entries whose object is not in `snap.objects` or whose index is
// out of its type's hardpoint range are dropped. Also ORs them into snap.hardpoint_destroyed.
void set_snapshot_hardpoint_events(SimSnapshot& snap, std::span<const SnapshotHardpointEvent> events);
// R5: marks objects hidden from the local player (kSnapFogHidden) with a host predicate (null clears every mark).
void apply_fog_hidden(SimSnapshot& snap, const std::function<bool(const SnapshotObject&)>& hidden);
// R3: marks garrisoned / transported objects (kSnapContained) with a host predicate (null clears every mark).
void apply_contained(SimSnapshot& snap, const std::function<bool(const SnapshotObject&)>& contained);
// marks Lua-hidden objects (SnapshotObject::script_hidden) with a host predicate (null clears every mark).
void apply_script_hidden(SimSnapshot& snap, const std::function<bool(const SnapshotObject&)>& hidden);
// R3: this tick's muzzle state (entries of objects not in the snapshot or with an empty bone dropped; sorted by id,
// input order kept per id).
void set_snapshot_muzzles(SimSnapshot& snap, std::span<const SnapshotMuzzle> muzzles);
// R5: this tick's foot plants (entries of objects not in the snapshot dropped; event order kept).
void set_snapshot_foot_plants(SimSnapshot& snap, std::span<const SnapshotFootPlant> plants);
// R5: snap.ability_events = the ability state changes of `snap` against `prev` (the previously published snapshot of
// the same mode; null = none): per object in both (same type) every unit-ability bit that turned on (Activated) / off
// (Deactivated) in type order, then StealthOn / StealthOff; objects new in `snap` report their active bits as
// Activated. Ascending id.
void set_snapshot_ability_events(SimSnapshot& snap, const SimSnapshot* prev);
// sim::SimAnimation::muzzles(mode) records (fields id, hardpoint, bone, until) still showing at `frame` (frame < until) ->
// SnapshotMuzzles (bone index, -1 = the object's own Muzzle* bones). Header template: render does not link the sim here;
// every field is read directly (#812), so a renamed SimAnimation::Muzzle field fails to compile at the game's call.
template <class MuzzleRange>
std::vector<SnapshotMuzzle> snapshot_muzzles(const MuzzleRange& muzzles, uint64_t frame) {
    std::vector<SnapshotMuzzle> out;
    for (const auto& m : muzzles) {
        if (!(frame < m.until)) continue;
        SnapshotMuzzle s;
        s.id = static_cast<objects::ObjectId>(m.id);
        s.bone_index = static_cast<int32_t>(m.bone);
        // Int-final: a fire bone the sim resolved in the object's skeleton stays a bone-index muzzle on the object; an
        // unresolved one of hardpoint k is placed on k's attached model (Model_To_Attach: its Muzzle* bones, sim_view.cpp).
        if (m.bone < 0 && m.hardpoint >= 0) s.hardpoint = static_cast<int32_t>(m.hardpoint);
        out.push_back(s);
    }
    return out;
}
// sim::SimAnimation::events(mode) records (fields id, def -> kind / name / bone, position) -> SnapshotFootPlants: the
// SURFACE events (def->kind == 1), trigger = the SurfaceFX name, foot = 1 when the bone name ends in "R" (B_Foot_R), else 0.
template <class EventRange>
std::vector<SnapshotFootPlant> snapshot_foot_plants(const EventRange& events) {
    std::vector<SnapshotFootPlant> out;
    for (const auto& e : events) {
        if (!e.def || static_cast<int>(e.def->kind) != 1) continue;
        SnapshotFootPlant f;
        f.id = static_cast<objects::ObjectId>(e.id);
        const std::string& b = e.def->bone;
        f.foot = !b.empty() && (b.back() == 'R' || b.back() == 'r') ? uint8_t{1} : uint8_t{0};
        f.position = {e.position.x, e.position.y, e.position.z};
        f.trigger = e.def->name;
        out.push_back(std::move(f));
    }
    return out;
}
#ifdef ALAMO_SIM_HAVE_BATTLES
// The battle readers below take the battle read view (alamo/sim/battle_read_view.hpp) and are the parts of
// render::fill_snapshot (snapshot_fill.hpp), which runs them in their order; hosts call fill_snapshot. A view without a
// combat / ability system (a hand-built one) skips what needs it.
// Both of the above from a running battle (snapshot captured from the battle's tactical mode): attached_effects(),
// CombatSystem::hardpoint_count / hardpoint_destroyed and (R5) this tick's CombatSystem::hardpoint_events, and
// the movement attitude of every mover (TacticalBattle::unit_attitude through apply_snapshot_attitude). With `table`
// (R4) also the Particle_Effect of every active unit ability (AbilitySystem::is_active + record): the name is resolved as
// a GameObjectType (its model, e.g. a Particles.xml type) and used as an ALO name otherwise; one effect per (object,
// ability type), SnapshotEffect::percent = kEffectAbilityBase + type. Const reads between ticks only. `pf` runs the
// per-object combat / ability pass (each object writes only its own record; the result does not depend on it).
void apply_battle_state(const sim::BattleReadView& battle, SimSnapshot& snap, const SnapshotTypeTable* table = nullptr,
                        const BeamStyleTable* beam_styles = nullptr, const ParallelFor& pf = serial_for);
// R5 ability beams (ABILITY_VISUALS §2 / §4 / §6.1): snap.beams from the battle - one record per applied Tractor_Beam (30),
// Energy_Weapon (31; target hardpoint = the ordered one, else the best, CombatSystem::choose_target_hardpoint), Super_Laser
// (55, once its active phase runs) and Leech_Shields (58) special; a Laser_Defense (56) zap only while the sim's
// AbilityEvent::Zap is still pending (the host's tick clears it: use apply_battle_zaps). The beam fields come from `styles`
// (the ability XML over the GameConstants fallbacks; null = the GC-only defaults). Const reads only. apply_battle_state calls it.
void apply_battle_beams(const sim::BattleReadView& battle, SimSnapshot& snap, const BeamStyleTable* styles = nullptr);
// #335 (sim::MapPlacementPose): every map-placed object's tilt (SnapshotObject::tilt_x / tilt_y; corpses keep 0). The
// mini 0x2B _ALT index is not drawn: SnapshotObject::alt stays the health ALT (docs/re/MAP_PLACEMENT_ROTATION_AND_ALT.md).
// apply_battle_state calls it.
void apply_battle_placements(const sim::BattleReadView& battle, SimSnapshot& snap);
// R5 laser-defense zaps (kind 56, fixed end) of this tick from `prev` (the previously captured snapshot, null = none) and
// snap.projectiles: call AFTER apply_battle_projectiles. See apply_beam_zaps (sim_beams.hpp).
void apply_battle_zaps(const sim::BattleReadView& battle, SimSnapshot& snap, const SimSnapshot* prev, const BeamStyleTable* styles = nullptr);
// The battle's live projectiles (CombatSystem::projectile(i), alive ones) into snap.projectiles, ascending serial. The
// type of each ProjectileDesc is the table's type of the same name (ProjectileDesc::name = the GameObjectType name the
// battle catalog built it from), resolved once per call; unknown names keep kNone (not drawn). Const reads only.
void apply_battle_projectiles(const sim::BattleReadView& battle, SimSnapshot& snap, const SnapshotTypeTable& table);
// R5 sensor jamming (ABILITY_VISUALS §3): snap.jamming from the battle (AbilitySystem::jamming_special, CombatSystem::is_jammed;
// const reads between ticks, call after apply_battle_state / apply_battle_fog). `local_player` decides SnapshotJammer::allied
// (CombatSystem::is_enemy). A jammer with an Owner_Particle_Effect adds a SnapshotEffect (percent kEffectJamming, bone = the
// first Owner_Particle_Bone_Name, asset resolved through `table` like the R4 ability effects) and no SnapshotJammer.
void apply_battle_jamming(const sim::BattleReadView& battle, int32_t local_player, SimSnapshot& snap, const SnapshotTypeTable* table = nullptr);
#endif
void sort_snapshot_projectiles(SimSnapshot& snap);  // ascending serial (stable)
// The same from any projectile view list (tests / other hosts): records with fields serial, desc, owner, shooter, pos,
// dir, speed, alive; `desc_types[desc]` gives the type (out of range -> kNone).
template <class ViewRange>
void set_snapshot_projectiles(SimSnapshot& snap, const ViewRange& views, std::span<const objects::TypeIndex> desc_types) {
    snap.projectiles.clear();
    for (const auto& v : views) {
        if (!v.alive) continue;
        SnapshotProjectile p;
        p.serial = v.serial;
        p.desc = v.desc;
        p.type = v.desc < desc_types.size() ? desc_types[v.desc] : objects::kNone;
        p.owner = v.owner;
        p.shooter = static_cast<objects::ObjectId>(v.shooter);
        p.position = {v.pos.x, v.pos.y, v.pos.z};
        p.direction = {v.dir.x, v.dir.y, v.dir.z};
        p.speed = v.speed;
        snap.projectiles.push_back(p);
    }
    sort_snapshot_projectiles(snap);
}
#ifdef ALAMO_SIM_HAVE_BATTLES
// R5: the battle's fog of war for `local_player` (FogOfWar::render_view copied into snap.fog; null when the battle has
// no fog or the player no grid) and kSnapFogHidden on every object TacticalBattle::fog_object_hidden(local, id, false)
// reports hidden, or that is an enemy (not FogOfWar::allied) of the local player and AbilitySystem::is_stealthed (FOG_OF_WAR
// §5.4). The local player must be marked human in the fog (FogOfWar::set_human) - non-human players are never fogged
// (§5.1 AI gate). Const reads between ticks only; nothing in the sim changes.
void apply_battle_fog(const sim::BattleReadView& battle, int32_t local_player, SimSnapshot& snap);
// R5: the space reinforcement overlay of `local_player` (TacticalBattle::fog_reinforce_overlay, TACTICAL_GAPS §5.5) into
// snap.fog->reinforce (the fog input is copied once). No-op without a fog input or when the battle samples nothing. Call
// it after apply_battle_fog, only while the overlay is shown (host: placing a space reinforcement).
void apply_battle_fog_reinforce(const sim::BattleReadView& battle, int32_t local_player, SimSnapshot& snap);
#endif
// R3 detached corpses (sim::SimAnimation::corpses(mode), anim::Corpse with detached = true): plain render records.
struct SnapshotCorpse {
    objects::ObjectId id = objects::kNoObjectId;
    objects::TypeIndex type = objects::kNone;
    int32_t owner = -1;
    Vec3 position{};
    Vec3 facing{1, 0, 0};
    float alpha = 1.0f;  // anim::Corpse::alpha(frame): 1 until the fade, then down to 0
    float roll = 0.0f;   // radians about the facing axis (snapshot_corpses: 0, anim::CorpseInfo has none)
};
// #357: a spin-away death clone is a store object the sim moves (TacticalBattle::service_spin_wrecks, its roll / pitch
// through unit_attitude); a detached corpse is drawn where its record says, with no render-side motion.
// Appends each corpse as a SnapshotObject (kSnapCorpse, fade = alpha, health 0, alt = the type's damage alternate at
// health 0, team colour of the owner, no hardpoints) and re-sorts by id. Skipped: alpha <= 0, an unknown / model-less
// type (with SnapshotOptions::drawable_only semantics), or an id already in the snapshot (a corpse whose store object
// still exists is drawn through it). The instance builder then draws it with the pose source's pose of the same id
// (the AnimWorld row the sim keeps for the corpse: AnimPoseCache covers it) and the fade as LIGHT_SCALE.w.
void add_snapshot_corpses(SimSnapshot& snap, const SnapshotTypeTable& table, std::span<const SnapshotCorpse> corpses);
// Converts anim::Corpse-like records (fields id, detached, info.object_type / owner / position[3] / facing[3],
// alpha(frame)) into SnapshotCorpses: detached ones only. Header template so render does not link engine/anim here; every
// field is read directly (#812), so a renamed anim::Corpse field fails to compile at the game's call. roll stays 0:
// anim::CorpseInfo carries none (#357: a spin-away wreck is a store object with its attitude, not a detached corpse).
template <class CorpseRange>
std::vector<SnapshotCorpse> snapshot_corpses(const CorpseRange& corpses, uint64_t frame) {
    std::vector<SnapshotCorpse> out;
    for (const auto& c : corpses) {
        if (!c.detached) continue;
        SnapshotCorpse s;
        s.id = static_cast<objects::ObjectId>(c.id);
        s.type = static_cast<objects::TypeIndex>(c.info.object_type);
        s.owner = c.info.owner;
        s.position = {c.info.position[0], c.info.position[1], c.info.position[2]};
        s.facing = {c.info.facing[0], c.info.facing[1], c.info.facing[2]};
        s.alpha = c.alpha(frame);
        out.push_back(s);
    }
    return out;
}

// Plain copy of a fog view into a FogFrameInput (any source with the FogRenderView field names).
template <class View>
std::shared_ptr<const FogFrameInput> fog_frame_input(const View& v) {
    if (!v.valid || v.width <= 0 || v.height <= 0) return nullptr;
    auto f = std::make_shared<FogFrameInput>();
    f->valid = true;
    f->player = v.player;
    f->width = static_cast<uint32_t>(v.width);
    f->height = static_cast<uint32_t>(v.height);
    f->x0 = v.box.x0;
    f->y0 = v.box.y0;
    f->x1 = v.box.x1;
    f->y1 = v.box.y1;
    f->cell_w = v.cell_w;
    f->cell_h = v.cell_h;
    f->state.assign(v.state.begin(), v.state.end());
    f->fade.assign(v.fade.begin(), v.fade.end());
    f->frame = v.frame;
    f->last_decay = v.last_decay;
    f->regrow_step = v.regrow_step;
    f->fow_active = v.fow_active;
    f->render_option = v.render_option;
    f->setup_phase = v.setup_phase;
    f->reveal_all = v.reveal_all;
    return f;
}

// Double buffer of immutable snapshots (previous + current). publish() is the producer's ordered commit
// (end of a tick); latest() hands the consumer both pointers; snapshots are never modified after publish.
class SnapshotBuffer {
public:
    struct Pair {
        std::shared_ptr<const SimSnapshot> prev, curr;
    };
    void publish(std::shared_ptr<const SimSnapshot> s);
    Pair latest() const;
    void clear();
    uint64_t published() const;

private:
    mutable std::mutex mutex_;
    Pair pair_;
    uint64_t published_ = 0;
};

enum class InterpMode : uint8_t { Original = 0, Smooth = 1 };
const char* interp_mode_name(InterpMode m);

struct InterpolatedFrame {
    uint64_t tick = 0;  // current snapshot's tick
    float alpha = 1.0f;
    InterpMode mode = InterpMode::Original;
    objects::ModeKind sim_mode = objects::ModeKind::Space;
    std::vector<SnapshotObject> objects;       // ascending id
    std::vector<uint8_t> hardpoint_destroyed;  // the current snapshot's
    std::vector<float> hardpoint_turret;       // the current snapshot's (#728) [port: not blended between ticks]
    std::vector<SnapshotEffect> effects;       // the current snapshot's
    std::vector<SnapshotHardpointEvent> hardpoint_events;  // the current snapshot's (R5)
    std::shared_ptr<const FogFrameInput> fog;  // the current snapshot's (R5; shared, immutable)
    std::vector<SnapshotMuzzle> muzzles;       // the current snapshot's (R3)
    std::vector<SnapshotFootPlant> foot_plants;  // the current snapshot's (R5)
    std::vector<SnapshotAbilityEvent> ability_events;  // the current snapshot's (R5)
    // Projectiles of the current snapshot (ascending serial). Smooth: a projectile also in prev is placed at
    // lerp(prev, curr, alpha); one new this tick appears at its current position (like objects).
    // Original: the current positions.
    std::vector<SnapshotProjectile> projectiles;
    std::vector<SnapshotBeam> beams;  // the current snapshot's (R5 ability beams)
    SnapshotJamming jamming;  // the current snapshot's (R5)
    std::vector<SimWorldEffect> world_effects;  // the current snapshot's
};

// Frame view between prev (may be null) and curr at `alpha` in [0, 1] (clamped; non-finite -> 1).
void interpolate(const SimSnapshot* prev, const SimSnapshot& curr, float alpha, InterpMode mode, InterpolatedFrame& out);

// Tick alpha of a frame at wall time now_ms when the last tick ran at last_tick_ms with ticks every
// period_ms (32-bit wrapping milliseconds like the pacing): (now - last) / period clamped to [0, 1].
float tick_alpha(uint32_t now_ms, uint32_t last_tick_ms, uint32_t period_ms);

// Interpolation primitives (tests).
float interp_lerp(float a, float b, float t);  // a + (b - a) * t
Vec3 interp_lerp(const Vec3& a, const Vec3& b, float t);
Vec3 interp_facing(const Vec3& a, const Vec3& b, float t);  // normalised lerp; degenerate -> b
// Angle lerp (radians) along the shorter way: a + wrap(b - a) x t with wrap into (-pi, pi] (exactly b - a when it is
// already in range, so small steps equal interp_lerp). Roll / pitch of SnapshotObject. Smooth mode: an object whose
// facing turns by more than 90 degrees in one tick while it carries a pitch (a fighter's pitch fold: yaw + 180, roll +
// 180) takes the current facing / roll / pitch unblended.
float interp_angle(float a, float b, float t);

// Alamo models are authored nose along model -Y, left along +X, up +Z (ALO hardpoint / muzzle / engine bones of the
// ships, vehicles, fighters and projectiles; legacy docs/formats/SPEC.md 2.2). kIdentityFacing is the facing whose
// object_transform has the identity rotation (a model as authored).
inline constexpr Vec3 kIdentityFacing{0.0f, -1.0f, 0.0f};
// Model -> world of a sim object: the model's nose (-Y) along the facing (normalised; zero -> kIdentityFacing), its
// up (+Z) = world up made orthogonal to the facing (facing straight up -> +Y as the reference), its +X = up x facing
// (the object's left), uniform `scale`, translation = position. For the facing (sin yaw, -cos yaw, 0) this equals
// terrain::placement_transform with rotation (0, 0, yaw) - a map placement's yaw rotates the model as authored.
assets::Mat3x4 object_transform(const Vec3& position, const Vec3& facing, float scale);
// R3: the same with a roll of `roll` radians about the facing axis applied first (spin-away corpses). roll = 0 gives
// exactly object_transform.
assets::Mat3x4 object_transform(const Vec3& position, const Vec3& facing, float scale, float roll);
// the same with a pitch of `pitch` radians about the object's left axis (positive = nose down: forward' = f cos
// - u sin, up' = u cos + f sin) and then the roll about the pitched forward axis. With the level facing (cos Y, sin Y, 0)
// the nose points along FIGHTER_FLYING §1.1 forward (cos Y cos P, sin Y cos P, -sin P). pitch = 0 gives exactly the
// roll-only overload.
assets::Mat3x4 object_transform(const Vec3& position, const Vec3& facing, float scale, float roll, float pitch);
// Model -> world of a snapshot object: position, facing, roll, pitch and the map placement tilt with `scale` (the type's
// Scale_Factor). For facing (sin z, -cos z, 0), tilt (x, y) and no roll / pitch this equals terrain::placement_transform
// with rotation (x, y, z) in degrees.
assets::Mat3x4 object_transform(const SnapshotObject& o, float scale);

}  // namespace alamo::render
