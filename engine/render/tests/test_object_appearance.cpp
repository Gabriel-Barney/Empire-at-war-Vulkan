// Independent object rules, with overlapping inputs that distinguish their precedence.
#include "alamo/render/object_appearance.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <utility>

using namespace alamo;
using namespace alamo::render;

namespace {
void colors() {
    SnapshotTypeInfo type;
    type.has_stealth_color = true;
    type.stealth_color[0] = 0.5f;
    type.dt_start_color[1] = 0.25f;
    ObjectLighting lighting;
    lighting.bribed_colors = {{1, 1, 0.5f, 1}};
    lighting.weak_darken = 0.5f;
    lighting.hover_scale = 2.0f;
    const std::map<uint64_t, LightPulse> pulses{{7, LightPulse{.type = 1, .c1 = {0.5f, 0.125f, 1}, .duration = 1}}};

    enum : unsigned { Stealth = 1, Cloak = 2, Dynamic = 4, Bribed = 8, Nebula = 16, Pulse = 32, Weakness = 64, Hover = 128 };
    struct Case {
        const char* what;
        unsigned rules;
        int owner;
        materials::float4 expected;
    };
    constexpr unsigned kTints = Stealth | Dynamic | Bribed | Nebula;
    const Case cases[] = {
        {"fade x fog", 0, 0, {1, 1, 1, 0.25f}},
        {"stealth", Stealth, 0, {0.5f, 1, 1, 0.25f}},
        {"a cloak without a colour", Cloak, 0, {1, 1, 1, 0.25f}},
        {"dynamic transform", Dynamic, 0, {1, 0.25f, 1, 0.25f}},
        {"bribed", Bribed, 0, {1, 1, 0.5f, 0.25f}},
        {"bribed by an owner without a colour", Bribed, 1, {1, 1, 1, 0.25f}},
        {"bribed by nobody", Bribed, -1, {1, 1, 1, 0.25f}},
        {"nebula", Nebula, 0, {1, 1, 1, 0.125f}},
        {"the tints multiply", kTints, 0, {0.5f, 0.25f, 0.5f, 0.125f}},
        {"a pulse replaces their RGB", kTints | Pulse, 0, {0.5f, 0.125f, 1, 0.125f}},
        {"the weakness cycle takes its place", kTints | Pulse | Weakness, 0, {0.75f, 0.125f, 0.25f, 0.125f}},
        {"hover brightens the pulse", kTints | Pulse | Hover, 0, {1, 0.25f, 2, 0.125f}},
        {"hover brightens the cycle", kTints | Weakness | Hover, 0, {1.5f, 0.25f, 0.5f, 0.125f}},
    };
    for (const Case& c : cases) {
        const auto on = [&](unsigned rule) { return (c.rules & rule) != 0; };
        SnapshotObject o;
        o.id = 7;
        o.owner = c.owner;
        o.fade = 0.5f;
        o.flags = on(Stealth | Cloak) ? kSnapStealthMeshes : uint8_t{0};
        o.ability_bits[0] = on(Cloak) ? uint64_t{1} << kAbilityForceCloak : 0u;
        o.bribed = on(Bribed);
        o.in_nebula = on(Nebula);
        o.weakness_marked = on(Weakness);
        type.dynamic_transform = on(Dynamic);
        lighting.nebula_color = on(Nebula) ? std::optional(materials::float4{1, 1, 1, 0.5f}) : std::nullopt;
        lighting.pulses = on(Pulse) ? &pulses : nullptr;
        ObjectSprings springs;
        springs.step(o, &type, 10, kFogSpringTime);
        springs.fog.value = 0.5f;
        const ObjectColor color = lighting.evaluate(o, &type, springs, on(Hover));
        const auto& v = color.light_scale;
        const bool ok = v.x == c.expected.x && v.y == c.expected.y && v.z == c.expected.z && v.w == c.expected.w &&
                        color.stealth_tinted == on(Stealth) && color.dynamic_transformed == on(Dynamic) &&
                        color.bribed_tinted == (on(Bribed) && c.owner == 0) && color.nebula_tinted == on(Nebula) &&
                        color.weakness_cycled == on(Weakness);
        if (!ok) std::printf("colour case: %s (%g %g %g %g)\n", c.what, static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z), static_cast<double>(v.w));
        CHECK(ok);
    }
}

// Every sub-object is a clip-hidden (bone 1) or always visible (bone 2) mesh or proxy one of the rules names.
void masks() {
    enum : uint8_t { Base, Stealth, Shield, Cannon, Pe, Pi, Flame, Count };
    using Hidden = std::array<uint8_t, Count>;
    auto asset = std::make_shared<assets::ModelAsset>();
    asset->skeleton.names = {"ROOT", "MuzzleA_00", "HULL"};
    const auto mesh = [&](const char* name, uint32_t bone) {
        assets::MeshInfo m;
        m.name = name;
        m.attach_bone = bone;
        asset->meshes.push_back(m);
    };
    const auto proxy = [&](const char* name, uint32_t bone) {
        assets::Proxy p;
        p.name = name;
        p.bone = bone;
        asset->proxies.push_back(p);
    };
    mesh("X_BASEMESH", 1);
    mesh("X_STEALTH", 1);
    mesh("Shield", 1);
    mesh("CANNON", 2);
    proxy("pe_engine", 1);
    proxy("pi_ion", 2);
    proxy("pgw_flame", 2);
    GpuModel model;
    model.asset = asset;
    model.max_alt = 2;
    model.mesh_hidden = {0, 1, 0, 0};
    HardpointVisibility vis;
    vis.init(std::make_shared<HardpointLayout>(fallback_hardpoint_layout(*asset, model.mesh_hidden, 0)));

    SnapshotTypeInfo type;
    type.shield_sub_mesh = "cannon";
    type.shield_normal_color[0] = 0.25f;
    type.shield_upgraded_color[0] = 0.75f;
    const uint8_t clip[] = {1, 0, 1};
    const uint8_t other_skeleton[] = {0, 0};
    const SnapshotMuzzle own;
    SnapshotMuzzle turret;
    turret.hardpoint = 0;
    const std::string sub_objects[] = {"X_STEALTH", "SHIELD"};
    constexpr uint8_t kPe = 1, kPi = 4, kPgw = 8;  // particle_emitter_groups bits
    constexpr uint8_t kOn = kShieldLookBase | kShieldLookBaseOn;

    struct Case {
        const char* what;
        MaskInputs in;
        Hidden hidden;
        uint8_t flags = 0, shield = 0, engine = 0;
        std::optional<float> shield_red = {};
    };
    const Case cases[] = {
        {"the hardpoint mask alone", {}, {0, 1, 0, 0, 0, 0, 0}},
        {"the clip hides by bone", {.bones = clip}, {1, 1, 1, 0, 1, 0, 0}},
        {"another skeleton's clip is ignored", {.bones = other_skeleton}, {0, 1, 0, 0, 0, 0, 0}},
        {"a muzzle flash shows what the clip hid", {.bones = clip, .muzzles = {&own, 1}}, {0, 0, 0, 0, 0, 0, 0}},
        {"a hardpoint's flash is not the unit's", {.bones = clip, .muzzles = {&turret, 1}}, {1, 1, 1, 0, 1, 0, 0}},
        {"stealth hides the base mesh a flash shows", {.muzzles = {&own, 1}}, {1, 0, 0, 0, 0, 0, 0}, kSnapStealthMeshes},
        {"stealth shows its mesh over the clip", {.bones = clip}, {1, 0, 1, 0, 1, 0, 0}, kSnapStealthMeshes},
        {"Hide_Sub_Object hides what stealth shows", {.hidden_meshes = sub_objects}, {1, 1, 1, 0, 0, 0, 0}, kSnapStealthMeshes},
        {"Show_Emitter shows over the clip", {.bones = clip, .emitters = {.show = kPe}}, {1, 1, 1, 0, 0, 0, 0}},
        {"its hide wins over its show", {.emitters = {.show = kPi, .hide = kPi | kPgw}}, {0, 1, 0, 0, 0, 1, 1}},
        {"the glow rule owns pe on its units",
         {.emitters = {.hide = kPe | kPgw}}, {0, 1, 0, 0, 0, 1, 1}, 0, 0, kEngineGlowUnit},
        {"the spent flame thrower hides over Show_Emitter",
         {.emitters = {.show = kPgw}, .hidden_proxy = "PGW_FLAME"}, {0, 1, 0, 0, 0, 0, 1}},
        {"a base shield shows its dome over Hide_Sub_Object",
         {.hidden_meshes = sub_objects}, {0, 1, 0, 0, 0, 0, 0}, 0, kOn, 0, 0.25f},
        {"the dome goes with the shield", {}, {0, 1, 1, 0, 0, 0, 0}, 0, kShieldLookBase, 0, 0.25f},
        {"an upgraded base shield", {}, {0, 1, 0, 0, 0, 0, 0}, 0, kOn | kShieldLookUpgraded, 0, 0.75f},
        {"a downed shield hides its sub-mesh", {}, {0, 1, 0, 1, 0, 0, 0}, 0, kShieldLookDown},
        {"an ion stun shows pi over Show_Emitter",
         {.emitters = {.hide = kPi}}, {0, 1, 0, 0, 0, 0, 0}, 0, 0, kEngineGlowUnit | kEngineGlowIonStun},
        {"the glow never unhides pe", {.bones = clip}, {1, 1, 1, 0, 1, 1, 0}, 0, 0, kEngineGlowUnit},
    };
    ObjectMask mask;  // one object throughout: no case may leave anything behind
    for (const Case& c : cases) {
        SnapshotObject o;
        o.flags = c.flags;
        o.shield_look = c.shield;
        o.engine_flags = c.engine;
        const MaskResult result = mask.apply(o, &type, model, vis, c.in);
        const bool ok = std::ranges::equal(result.hidden, c.hidden) && result.shield_color.has_value() == c.shield_red.has_value() &&
                        (!c.shield_red || result.shield_color->x == *c.shield_red) &&
                        result.stealthed == ((c.flags & kSnapStealthMeshes) != 0);
        if (!ok) std::printf("mask case: %s\n", c.what);
        CHECK(ok);
    }

    SnapshotObject o;
    for (const auto& [wanted, applied] : {std::pair<int8_t, int>{1, 1}, {3, 1}, {2, 2}, {0, 0}}) {
        o.alt = wanted;
        mask.apply(o, &type, model, vis, {});
        CHECK(mask.alt == applied);
    }

    // The attached model of hardpoint 0: its own mask, opened by that hardpoint's flash only.
    std::vector<uint8_t> storage;
    uint32_t shown = 0;
    CHECK(attachment_mask(model, 0, {&own, 1}, storage, shown).empty() && shown == 0);
    CHECK(attachment_mask(model, 1, {&turret, 1}, storage, shown).empty() && shown == 0);
    CHECK(std::ranges::equal(attachment_mask(model, 0, {&turret, 1}, storage, shown), std::array<uint8_t, 4>{0, 0, 0, 0}) && shown == 1);
}

void pose() {
    auto asset = std::make_shared<assets::ModelAsset>();
    auto& sk = asset->skeleton;
    sk.names = {"ROOT", "TURRET"};
    sk.parents = {-1, 0};
    sk.visible = {1, 1};
    sk.billboard_mode = {0, 0};
    sk.bind_local.resize(2);
    sk.finalize();
    GpuModel model;
    model.asset = asset;
    SnapshotTypeInfo type;
    type.holster_bone = "TURRET";
    type.holster_holstered_at[0] = 2.0f;
    type.turret_bone = "TURRET";
    SnapshotObject o;
    o.holster = 0;
    o.turret_yaw = 90;
    PoseStorage storage;
    const auto posed = storage.apply(o, &type, model, {});
    CHECK(posed.holster && posed.turret && posed.bones.size() == 2);
    // The bone rotates about the offset pivot.
    if (posed.bones.size() == 2) {
        CHECK(std::fabs(posed.bones[1].m[0][3] - 2.0f) < 1e-6f && std::fabs(posed.bones[1].m[1][3]) < 1e-6f);
        CHECK(posed.bones[1].m[1][0] > 0.99f);
    }
}

void springs() {
    ObjectSprings springs;
    SnapshotObject o;
    SnapshotTypeInfo type;
    type.stealth_time = kFogSpringTime;
    springs.step(o, &type, 9, kFogSpringTime);
    o.flags = kSnapStealthMeshes | kSnapFogHidden;
    springs.step(o, &type, 9, kFogSpringTime);
    CHECK(springs.fog.value == 1 && springs.stealth.value() == 0);
    springs.step(o, &type, 11, kFogSpringTime);
    CHECK(springs.fog.value < 1 && springs.fog.value > 0);
    CHECK(springs.stealth.value() > 0 && springs.stealth.value() < 1);
    type.ghost_last_state = true;
    springs.step(o, &type, 12, kFogSpringTime);
    CHECK(springs.fog.value == 0);
}
}  // namespace

ALAMO_TEST_MAIN("alamo_render_appearance_tests") {
    colors();
    masks();
    pose();
    springs();
    return test::g_fail ? 1 : 0;
}
