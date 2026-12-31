// alamo_game_tactical_targeting_tests (#1511, data-free): the tactical targeting module (tactical_targeting.hpp) driven by
// clicks on a hand-built battle read view (alamo/test/stub_battle_view.hpp).
//   * the land strike picks (bombing run, bombardment): begin, refuse, confirm (command 28 / 54 and the Incoming cue),
//     cancel (right click, Esc, the toggle), the silent end once the strike stops being available, the strike blob.
// Expected commands and cues are the host's before the module (app_input.cpp, HUD_GAPS §9.4 - §9.6, #717).
#include <cmath>
#include <cstdio>
#include <vector>

#include "alamo/galactic/economy.hpp"
#include "alamo/game/battle_input.hpp"
#include "alamo/game/game_input.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/sim/reinforcement.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/ui/camera.hpp"
#include "alamo/test/memory_files.hpp"
#include "alamo/test/stub_battle_view.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using ::alamo::test::g_fail;
namespace game = alamo::game;
namespace commands = alamo::commands;
namespace tactical = alamo::tactical;
using alamo::test::StubBattleView;
using game::PickClick;
using game::TargetingCue;
using game::WorldPick;

namespace {

constexpr int32_t kMe = 1;
constexpr alamo::objects::TypeIndex kBomber = 41, kBombardShip = 57;

// A land battle where both strikes are ready; a point is valid for either with x >= 0.
struct Battle {
    StubBattleView view;
    alamo::galactic::FactionRules faction;
    game::TacticalTargeting t;

    Battle() {
        StubBattleView::Player& me = view.player(kMe);
        me.bombing_run_available = true;
        me.bombardment_shown = true;
        me.bomber_type = kBomber;
        me.bombard_ship_type = kBombardShip;
        me.bombing_run_target_ok = [](alamo::Vec3 p) { return p.x >= 0.0f; };
        me.bombardment_target_ok = [](alamo::Vec3 p) { return p.x >= 0.0f; };
        faction.xml_fields = {{"Bombing_Run_Shadow_Blob_Material_Name", "bomb_blob"}, {"Bombing_Run_Blob_Size", "80"},
                              {"Bombardment_Shadow_Blob_Material_Name", "bombard_blob"}, {"Bombardment_Blob_Size", "30"}};
    }
    game::TargetingContext ctx() const {
        game::TargetingContext c;
        c.view = &view;
        c.player = kMe;
        c.faction = &faction;
        return c;
    }
};

// The cursor straight above (x, y) over a terrain 5 high.
game::TargetingInput at(float x, float y, PickClick click = PickClick::None) {
    game::TargetingInput in;
    in.ray = {{x, y, 1000.0f}, {0.0f, 0.0f, -2000.0f}, 1.0f};
    in.click = click;
    in.ground_height = [](float, float) { return 5.0f; };
    return in;
}

TargetingCue type_cue(alamo::objects::TypeIndex type, std::string_view tag) { return {TargetingCue::Kind::TypeSfx, type, tag}; }
TargetingCue faction_cue(std::string_view tag) { return {TargetingCue::Kind::FactionSfx, alamo::objects::kNone, tag}; }
const TargetingCue kNegative{TargetingCue::Kind::Negative, alamo::objects::kNone, {}};

bool near(float a, float b) { return std::fabs(a - b) < 0.5f; }  // the command's fields are quantized

bool cues_are(const game::TargetingResult& r, std::vector<TargetingCue> want) { return r.cues == want; }

// The example of #1511: start a bombing run, click an invalid point (refused, the pick stays), click a valid one (the
// BombingRun command and its cue).
void bombing_run_confirm_refuse() {
    ::alamo::test::section("bombing run: refuse then confirm");
    Battle b;
    game::TargetingResult r = b.t.toggle_strike(WorldPick::BombingRun, b.ctx());
    CHECK(b.t.picks().is(WorldPick::BombingRun));
    CHECK(cues_are(r, {type_cue(kBomber, "SFXEvent_Bomb_Run_Select_Target")}));
    CHECK(r.commands.empty());

    // hovering: the blob under the cursor, green on a valid point, red on an invalid one
    r = b.t.update_strike(b.ctx(), at(10.0f, 20.0f));
    CHECK(r.cues.empty() && r.commands.empty() && !r.click_used);
    CHECK(b.t.strike_blob().has_value());
    if (b.t.strike_blob()) {
        const game::TargetBlob& blob = *b.t.strike_blob();
        CHECK(blob.material == "bomb_blob" && blob.half_size == 40.0f);  // Bombing_Run_Blob_Size is the full side
        CHECK(blob.center.x == 10.0f && blob.center.y == 20.0f && blob.center.z == 5.0f);
        CHECK(blob.color[0] == 0.0f && blob.color[1] == 1.0f && blob.color[3] == 1.0f);
    }
    r = b.t.update_strike(b.ctx(), at(-10.0f, 20.0f, PickClick::Confirm));
    CHECK(b.t.picks().is(WorldPick::BombingRun));  // refused: the pick stays on
    CHECK(r.click_used && r.commands.empty());
    CHECK(cues_are(r, {kNegative}));
    CHECK(b.t.strike_blob() && b.t.strike_blob()->color[0] == 1.0f && b.t.strike_blob()->color[1] == 0.0f);

    r = b.t.update_strike(b.ctx(), at(30.0f, 40.0f, PickClick::Confirm));
    CHECK(!b.t.picks().any());
    CHECK(r.click_used);
    CHECK(r.commands.size() == 1);
    if (r.commands.size() == 1) {
        CHECK(r.commands[0].type() == commands::EventType::BombingRun);
        CHECK(near(r.commands[0].f("x"), 30.0f) && near(r.commands[0].f("y"), 40.0f) && near(r.commands[0].f("z"), 5.0f));
    }
    CHECK(cues_are(r, {type_cue(kBomber, "SFXEvent_Bomb_Run_Incoming")}));
    CHECK(!b.t.strike_blob());

    // ended: a further click is no pick's
    r = b.t.update_strike(b.ctx(), at(30.0f, 40.0f, PickClick::Confirm));
    CHECK(r.commands.empty() && r.cues.empty() && !r.click_used);
}

void bombardment_confirm() {
    ::alamo::test::section("bombardment: confirm");
    Battle b;
    game::TargetingResult r = b.t.toggle_strike(WorldPick::Bombardment, b.ctx());
    CHECK(b.t.picks().is(WorldPick::Bombardment));
    CHECK(cues_are(r, {type_cue(kBombardShip, "SFXEvent_Bomb_Run_Select_Target")}));  // retail's +0x1360 read
    r = b.t.update_strike(b.ctx(), at(1.0f, 2.0f));
    CHECK(b.t.strike_blob() && b.t.strike_blob()->material == "bombard_blob" && b.t.strike_blob()->half_size == 30.0f);
    r = b.t.update_strike(b.ctx(), at(1.0f, 2.0f, PickClick::Confirm));
    CHECK(!b.t.picks().any() && r.click_used);
    CHECK(r.commands.size() == 1 && r.commands[0].type() == commands::EventType::PlanetaryBombard);
    CHECK(cues_are(r, {type_cue(kBombardShip, "SFXEvent_Bombard_Incoming")}));

    // no striking type known: the command still goes, with no cue
    b.view.player(kMe).bombard_ship_type = alamo::objects::kNone;
    r = b.t.toggle_strike(WorldPick::Bombardment, b.ctx());
    CHECK(r.cues.empty() && b.t.picks().is(WorldPick::Bombardment));
    r = b.t.update_strike(b.ctx(), at(1.0f, 2.0f, PickClick::Confirm));
    CHECK(r.commands.size() == 1 && r.cues.empty());
}

void cancel() {
    ::alamo::test::section("strike cancel");
    for (const WorldPick p : {WorldPick::BombingRun, WorldPick::Bombardment}) {
        const std::string_view cancelled =
            p == WorldPick::Bombardment ? "SFXEvent_Bombard_Cancelled" : "SFXEvent_Bombing_Run_Cancelled";
        Battle b;
        // the release after a right double press does nothing
        b.t.toggle_strike(p, b.ctx());
        game::TargetingResult r = b.t.update_strike(b.ctx(), at(1.0f, 1.0f, game::pick_click(false, true, true)));
        CHECK(b.t.picks().is(p) && r.cues.empty() && !r.click_used);
        // a right click
        r = b.t.update_strike(b.ctx(), at(1.0f, 1.0f, PickClick::Cancel));
        CHECK(!b.t.picks().any() && r.commands.empty() && !r.click_used);
        CHECK(cues_are(r, {faction_cue(cancelled)}));
        CHECK(!b.t.strike_blob());
        // Esc
        b.t.toggle_strike(p, b.ctx());
        b.t.update_strike(b.ctx(), at(1.0f, 1.0f));
        WorldPick ended = WorldPick::None;
        r = b.t.escape(&ended);
        CHECK(ended == p && !b.t.picks().any() && !b.t.strike_blob());
        CHECK(cues_are(r, {faction_cue(cancelled)}));
        // the toggle
        b.t.toggle_strike(p, b.ctx());
        r = b.t.toggle_strike(p, b.ctx());
        CHECK(!b.t.picks().any() && cues_are(r, {faction_cue(cancelled)}));
        // Esc with no pick: nothing
        r = b.t.escape(&ended);
        CHECK(ended == WorldPick::None && r.cues.empty());
    }
    // starting the other strike ends the running one silently
    Battle b;
    b.t.toggle_strike(WorldPick::BombingRun, b.ctx());
    const game::TargetingResult r = b.t.toggle_strike(WorldPick::Bombardment, b.ctx());
    CHECK(b.t.picks().is(WorldPick::Bombardment));
    CHECK(cues_are(r, {type_cue(kBombardShip, "SFXEvent_Bomb_Run_Select_Target")}));
}

// The strike stops being available: the pick ends with no cue and no command, even on a click frame.
void silent_end() {
    ::alamo::test::section("strike silent end");
    {
        Battle b;  // the bombing run is used up
        b.t.toggle_strike(WorldPick::BombingRun, b.ctx());
        b.view.player(kMe).bombing_run_available = false;
        const game::TargetingResult r = b.t.update_strike(b.ctx(), at(5.0f, 5.0f, PickClick::Confirm));
        CHECK(!b.t.picks().any() && r.cues.empty() && r.commands.empty() && !r.click_used && !b.t.strike_blob());
    }
    {
        Battle b;  // the story locks the controls
        b.t.toggle_strike(WorldPick::BombingRun, b.ctx());
        game::TargetingContext c = b.ctx();
        c.controls_locked = true;
        const game::TargetingResult r = b.t.update_strike(c, at(5.0f, 5.0f));
        CHECK(!b.t.picks().any() && r.cues.empty());
    }
    {
        Battle b;  // the bombardment switch is gone; a controls lock alone does not end it
        b.t.toggle_strike(WorldPick::Bombardment, b.ctx());
        game::TargetingContext c = b.ctx();
        c.controls_locked = true;
        b.t.update_strike(c, at(5.0f, 5.0f));
        CHECK(b.t.picks().is(WorldPick::Bombardment));
        b.view.player(kMe).bombardment_shown = false;
        const game::TargetingResult r = b.t.update_strike(b.ctx(), at(5.0f, 5.0f, PickClick::Confirm));
        CHECK(!b.t.picks().any() && r.cues.empty() && r.commands.empty());
    }
    for (const WorldPick p : {WorldPick::BombingRun, WorldPick::Bombardment}) {
        Battle b;  // space, or no battle
        b.t.toggle_strike(p, b.ctx());
        game::TargetingContext c = b.ctx();
        c.space = true;
        CHECK(b.t.update_strike(c, at(5.0f, 5.0f)).cues.empty() && !b.t.picks().any());
        b.t.toggle_strike(p, b.ctx());
        c = b.ctx();
        c.view = nullptr;
        CHECK(b.t.update_strike(c, at(5.0f, 5.0f)).cues.empty() && !b.t.picks().any());
        // and with no battle, the toggle starts nothing
        CHECK(b.t.toggle_strike(p, c).cues.empty() && !b.t.picks().any());
    }
}

// No ground under the cursor (a ray that misses the terrain), a blocked world and a faction with no blob material.
void edges() {
    ::alamo::test::section("strike edges");
    Battle b;
    b.t.toggle_strike(WorldPick::BombingRun, b.ctx());
    game::TargetingInput sky = at(5.0f, 5.0f, PickClick::Confirm);
    sky.ray.dir = {0.0f, 0.0f, 2000.0f};  // looking up
    game::TargetingResult r = b.t.update_strike(b.ctx(), sky);
    CHECK(b.t.picks().is(WorldPick::BombingRun) && r.click_used && r.cues.empty() && !b.t.strike_blob());  // silent refuse
    game::TargetingInput blocked = at(5.0f, 5.0f, PickClick::Confirm);
    blocked.world_blocked = true;
    r = b.t.update_strike(b.ctx(), blocked);
    CHECK(b.t.picks().is(WorldPick::BombingRun) && !r.click_used && r.commands.empty() && !b.t.strike_blob());
    b.faction.xml_fields.clear();
    r = b.t.update_strike(b.ctx(), at(5.0f, 5.0f));
    CHECK(b.t.picks().is(WorldPick::BombingRun) && !b.t.strike_blob());  // targeting stays on without a blob
    b.t.reset();
    CHECK(!b.t.picks().any());
}

void ability_preview() {
    Battle b;
    auto& record = b.view.unit(5).records[5];
    record.effective_radius = 25;
    record.area_effect_decal_distance = 4;
    b.faction.xml_fields = {{"Land_Ability_Targeting_Range_Overlay_Material_Name", "range"},
                            {"Land_Area_Effect_Range_Overlay_Material_Name", "area"}};
    game::TargetingQueries q;
    q.position = [](alamo::objects::ObjectId id) -> std::optional<alamo::Vec3> {
        if (id == 5) return alamo::Vec3{10, 20, 3};
        return std::nullopt;
    };
    b.t.begin_ability(alamo::ui::HudAction(alamo::ui::hud_act::BeginAbilityTargeting{.ability_type = 5, .users = {5}}));
    b.t.update_world(b.ctx(), at(13, 15), q);
    const auto& rings = b.t.rings();
    CHECK(rings.size() == 2);
    if (rings.size() == 2) {
        CHECK(rings[0].material == "range" && near(rings[0].center.x, 10) && near(rings[0].half_size, 25));
        CHECK(rings[1].material == "area" && near(rings[1].center.x, 13) && near(rings[1].center.z, 5) && near(rings[1].half_size, 4));
    }
    b.t.pause();
    CHECK(!b.t.picks().any() && b.t.rings().empty());
}

// #1824 (0x33d50, 0x345c0 [H]): the dragged reserve's own models follow the cursor, tinted by whether it may land there.
void drop_models() {
    alamo::test::MemoryFiles files;
    files.add_object_types(R"(<Drop>
      <SpaceUnit Name="Fighter"><Layer_Z_Adjust>20</Layer_Z_Adjust></SpaceUnit>
      <SpaceUnit Name="Cruiser"><Layer_Z_Adjust>-150</Layer_Z_Adjust></SpaceUnit>
      <GroundInfantry Name="Trooper"/>
      <Squadron Name="Wing"><Squadron_Units>Fighter, Fighter, Fighter</Squadron_Units>
        <Squadron_Offsets>0, 0, 5</Squadron_Offsets><Squadron_Offsets>10, 4, 0</Squadron_Offsets></Squadron>
      <GroundCompany Name="Company"><Company_Units>Trooper, Trooper</Company_Units></GroundCompany>
      <SpaceUnit Name="Transport"><Layer_Z_Adjust>30</Layer_Z_Adjust></SpaceUnit>
      <GroundInfantry Name="Ace"><Unique_Space_Unit>Fighter</Unique_Space_Unit></GroundInfantry>
      <GroundCompany Name="Riders"><Company_Units>Trooper, Trooper</Company_Units><Company_Transport_Unit>Transport</Company_Transport_Unit></GroundCompany>
      <HeroCompany Name="Ace_Team"><Company_Units>Trooper, Ace</Company_Units><Company_Transport_Unit>Transport</Company_Transport_Unit></HeroCompany>
    </Drop>)");
    alamo::objects::ObjectTypeDatabase raw;
    alamo::objects::GameObjectTypes types;
    CHECK(raw.load(files) && types.build(raw));
    const auto type = [&](const char* name) { return types.resolve_name(name); };

    Battle b;
    b.view.space = true;
    b.view.player(kMe).drop_yaw = 90.0f;
    b.view.player(kMe).reserves = {{1, type("Wing")}, {2, type("Cruiser")}, {3, type("Riders")}, {4, type("Ace_Team")}};
    auto ctx = b.ctx();
    ctx.space = true;
    ctx.types = &types;
    game::TargetingQueries q;
    q.drop_ok = [](alamo::objects::ObjectId, float x, float) { return x > 0; };
    q.good = {0, 128, 0, 128};
    q.bad = {128, 0, 0, 128};
    const auto drag = [&](uint32_t unit, float x) {
        b.t.begin_drop(ctx, unit);
        auto in = at(x, 7);
        in.ground_height = {};
        b.t.update_world(ctx, in, q);
        return b.t.drop_units();
    };
    auto units = drag(1, 100);
    CHECK(units.size() == 3 && !b.t.drop_blob());  // a space drag has no ground blob
    if (units.size() == 3) {
        for (const game::DropUnit& u : units) CHECK(u.type == type("Fighter") && u.owner == kMe && u.yaw_deg == 90.0f);
        CHECK(near(units[0].position.x, 100) && near(units[0].position.y, 7) && near(units[0].position.z, 25));
        CHECK(near(units[1].position.x, 96) && near(units[1].position.y, 17) && near(units[1].position.z, 20));  // turned by 90
        CHECK(near(units[2].position.x, 100) && near(units[2].position.z, 20));  // no offset of its own
        CHECK(units[0].light[0] == 0.0f && std::fabs(units[0].light[1] - 1.5f * 128.0f / 255.0f) < 1e-4f && units[0].light[2] == 0.0f);
    }
    units = drag(1, -100);  // refused there: red
    CHECK(units.size() == 3 && units[0].light[0] > 0.7f && units[0].light[1] == 0.0f);
    units = drag(2, 50);
    CHECK(units.size() == 1 && units[0].type == type("Cruiser") && near(units[0].position.z, -150));
    units = drag(3, 50);  // #2147: a company shows its transport
    CHECK(units.size() == 1 && units[0].type == type("Transport") && near(units[0].position.z, 30));
    units = drag(4, 50);  // and one whose member has a ship of its own, that ship
    CHECK(units.size() == 1 && units[0].type == type("Fighter") && near(units[0].position.z, 20));
    b.t.escape();
    CHECK(b.t.drop_units().empty());
    drag(1, 100);
    auto release = at(100, 7);
    release.released_reserve = 1;
    CHECK(b.t.update_world(ctx, release, q).dropped);
    b.t.update_world(ctx, at(100, 7), q);
    CHECK(b.t.drop_units().empty());

    // the same from a published tick, where an enemy's prevention radius refuses the point
    game::PublishedPickView pv;
    pv.space = true;
    pv.land_targeting.player_drop_yaw = 90.0f;
    game::PublishedReserveInfo reserve;
    reserve.galactic_id = 1;
    reserve.type = type("Wing");
    pv.land_targeting.reserves = {reserve};
    alamo::sim::LandDropRadiusObject guard;
    guard.x = 400.0f;
    guard.y = 7.0f;
    guard.prevention = 50.0f;
    guard.powered = true;  // without base power: only a land drop ignores it
    pv.land_targeting.drop_radii = {guard};
    ctx.view = nullptr;
    ctx.published = &pv;
    q.drop_ok = {};
    units = drag(1, 100);
    CHECK(units.size() == 3 && b.t.drop_valid() && near(units[1].position.x, 96) && units[0].light[1] > 0.7f);
    units = drag(1, 390);
    CHECK(units.size() == 3 && !b.t.drop_valid() && units[0].light[0] > 0.7f);

    // land: every member at its landing slot, on the ground, in the plain colour, over the company's blob
    Battle land;
    land.faction.xml_fields.push_back({"Reinforcements_Shadow_Blob_Material_Name", "drop"});
    land.view.player(kMe).reserves = {{1, type("Company")}};
    auto& shape = land.view.drop_shape;
    shape.members = {type("Trooper"), type("Trooper")};
    shape.hx = shape.hy = {4.0f, 4.0f};
    auto lctx = land.ctx();
    lctx.types = &types;
    q.drop_ok = [](alamo::objects::ObjectId, float, float) { return true; };
    q.drop_half_size = [](uint32_t, float, float) { return 30.0f; };
    land.t.begin_drop(lctx, 1);
    land.t.update_world(lctx, at(60, 10), q);
    const auto slots = alamo::sim::land_drop_layout(shape, 60, 10, 0).slots;
    const auto& men = land.t.drop_units();
    CHECK(land.t.drop_blob() && men.size() == 2 && slots.size() == 2);
    for (size_t i = 0; i < men.size() && i < slots.size(); ++i)
        CHECK(men[i].type == type("Trooper") && near(men[i].position.x, slots[i].x) && near(men[i].position.y, slots[i].y) &&
              men[i].position.z == 5.0f && std::fabs(men[i].light[1] - 128.0f / 255.0f) < 1e-4f);
}

void drop_beacon_and_aim() {
    Battle b;
    auto ctx = b.ctx();
    game::TargetingQueries q;
    q.drop_ok = [](alamo::objects::ObjectId id, float x, float) { return id == 13 && x > 0; };
    q.drop_half_size = [](uint32_t, float, float) { return 30.0f; };
    b.view.player(kMe).reserves.push_back({13, 7});
    b.faction.xml_fields.push_back({"Reinforcements_Shadow_Blob_Material_Name", "drop"});
    auto& t = b.t;
    auto update = [&](float x, PickClick click) { return t.update_world(ctx, at(x, 2, click), q); };
    t.begin_drop(ctx, 13);
    auto r = update(-1, PickClick::None);
    CHECK(!r.drop_refused && !r.click_used && r.commands.empty());
    CHECK(t.drop_blob() && t.drop_blob()->material == "drop" && near(t.drop_blob()->half_size, 30));
    // #1774: a later world click cannot stand in for releasing the held portrait.
    r = update(1, PickClick::Confirm);
    CHECK(!t.picks().any() && !t.drop_blob() && !r.dropped && r.commands.empty());
    CHECK(update(1, PickClick::Confirm).commands.empty());
    t.begin_drop(ctx, 13);
    auto release = at(1, 2);
    release.released_reserve = 14;
    r = t.update_world(ctx, release, q);
    CHECK(!t.picks().any() && r.commands.empty());
    t.begin_drop(ctx, 13);
    release.released_reserve = 13;
    r = t.update_world(ctx, release, q);
    CHECK(!t.picks().any() && !t.drop_blob() && r.dropped && r.commands.size() == 1);
    if (!r.commands.empty()) {
        CHECK(r.commands.front().u("unit") == 13);
        CHECK(r.commands.front().type() == commands::EventType::Reinforce && near(r.commands.front().f("z"), 5));
        CHECK(cues_are(r, {faction_cue("Reinforcements_Enroute_SFXEvent")}));
    }
    {   // #2165: a platform 800 up over a pit (as Nkllon's): the drop is tested and ordered under the cursor, not in the pit behind it
        t.begin_drop(ctx, 13);
        auto slant = release;
        slant.ray = {{100.0f, -500.0f, 1300.0f}, {0.0f, 2000.0f, -2000.0f}, 1.0f};  // meets the platform at (100, 0)
        slant.ground_height = [](float, float y) { return std::fabs(y) < 400.0f ? 800.0f : -200.0f; };
        r = t.update_world(ctx, slant, q);
        CHECK(r.dropped && r.commands.size() == 1);
        if (!r.commands.empty()) CHECK(near(r.commands.front().f("y"), 0) && near(r.commands.front().f("z"), 800));
    }
    t.begin_drop(ctx, 13);
    r = update(1, PickClick::Cancel);
    CHECK(r.click_used && !t.picks().any() && cues_are(r, {faction_cue("Reinforcements_Cancelled_SFXEvent")}));
    CHECK(r.commands.empty() && !r.dropped && !t.drop_blob() && t.drop_units().empty());  // no order, no preview left
    {   // the drag let go over a panel: the app sends the release with a cancel
        t.begin_drop(ctx, 13);
        update(1, PickClick::None);
        CHECK(t.drop_valid() && t.drop_blob());
        auto panel = release;
        panel.click = PickClick::Cancel;
        r = t.update_world(ctx, panel, q);
        CHECK(r.commands.empty() && !r.dropped && !t.picks().any() && !t.drop_blob() && t.drop_units().empty());
    }
    t.begin_drop(ctx, 13);
    for (int i = 0; i < 2; ++i) {
        update(1, PickClick::None);
        CHECK(t.drop_valid());
        r = t.update_world(ctx, release, q);
        CHECK(!t.picks().any() && r.click_used && r.placement_click && r.dropped && r.commands.size() == 1);
        if (!r.commands.empty()) CHECK(r.commands.front().u("unit") == 13);
        CHECK(t.update_world(ctx, release, q).commands.empty());
        t.begin_drop(ctx, 13);
    }
    auto refused = at(-1, 2);
    refused.released_reserve = 13;
    r = t.update_world(ctx, refused, q);
    CHECK(!t.drop_valid() && r.drop_refused && !t.picks().any() && r.commands.empty());
    t.begin_drop(ctx, 13);
    // Focus loss cancels the pick before the window's synthetic release is routed.
    update(1, PickClick::None);
    CHECK(t.drop_valid() && t.drop_blob());
    t.escape();
    CHECK(!t.picks().any() && !t.drop_blob());
    CHECK(t.update_world(ctx, release, q).commands.empty());
    t.begin_drop(ctx, 13);
    release.world_blocked = true;
    r = t.update_world(ctx, release, q);
    CHECK(!t.picks().any() && r.commands.empty());
    t.begin_drop(ctx, 13);
    b.view.reinforce_refusals[13] = commands::RejectReason::QueueFull;
    r = update(1, PickClick::Confirm);
    CHECK(!t.picks().any() && !r.click_used && r.commands.empty() && r.cues.empty());

    t.toggle_beacon(ctx, 4.999, 5.0f);
    CHECK(!t.picks().any());
    t.toggle_beacon(ctx, 5.0, 5.0f);
    auto sky = at(1, 1, PickClick::Confirm);
    sky.ray.dir.z = 0;
    r = t.update_world(ctx, sky, q);
    CHECK(!r.beacon && r.click_used && !t.picks().any());
    t.toggle_beacon(ctx, 5.0, 5.0f);
    r = update(1, PickClick::Cancel);
    CHECK(!r.beacon && r.click_used && !t.picks().any());
    t.toggle_beacon(ctx, 5.0, 5.0f);
    r = update(7, PickClick::Confirm);
    CHECK(r.beacon && near(r.beacon->x, 7) && near(r.beacon->y, 2) && !t.picks().any());

    ctx.space = true;
    b.view.player(kMe).special_weapons_allowed = true;
    q.aim = [] { return game::SpaceAim{12, 1.0f, 2, false}; };
    q.pick_target = [] { return 17u; };
    q.can_target = [](auto, auto) { return false; };
    t.toggle_aim(ctx, q.aim(), false);
    r = update(1, PickClick::Confirm);
    CHECK(r.click_used && r.commands.empty() && r.cues.empty() && t.picks().is(WorldPick::SpecialWeapon));
    q.can_target = [](auto source, auto target) { return source == 12 && target == 17; };
    r = update(1, PickClick::Confirm);
    CHECK(!t.picks().any() && r.commands.size() == 1 && r.commands.front().type() == commands::EventType::SpecialWeaponFire);
    if (!r.commands.empty()) {
        CHECK(r.commands.front().u("weapon") == 12 && r.commands.front().u("target") == 17);
        CHECK(r.commands.front().u("player") == kMe && r.commands.front().u("at_position") == 0);
    }
    t.toggle_aim(ctx, q.aim(), false);
    r = update(1, PickClick::Cancel);
    CHECK(!r.click_used && r.commands.empty() && !t.picks().any());

    // A station taking over the button cancels the hotkey aim before its weapon can be used.
    t.toggle_aim(ctx, q.aim(), true);
    CHECK(t.picks().is(WorldPick::SpecialWeapon));
    q.aim = [] { return game::SpaceAim{13, 1.0f, 2, true}; };
    r = update(1, PickClick::Confirm);
    CHECK(!t.picks().any() && r.commands.empty());
    t.toggle_aim(ctx, q.aim(), false);
    CHECK(t.picks().is(WorldPick::SpecialWeapon));
    q.aim = [] { return game::SpaceAim{13, 0.9f, 2, true}; };
    r = update(1, PickClick::Confirm);
    CHECK(!t.picks().any() && r.commands.empty());
}

}  // namespace

namespace {
void battle_clicks() {
    namespace ui = alamo::ui;
    Battle b;
    game::BattleInput router;
    game::GameInput input;
    auto& mouse = input.world;
    ui::Bindings bindings;
    ui::OrderContext orders;
    orders.local_player = kMe;
    ui::OrderTranslator translator;
    translator.set_selection({7});
    game::BattleInputQueries q;
    q.target.pick_target = [] { return 7u; };
    tactical::TreeSet trees(2);
    trees.add(12, {{-10, -10, -10}, {10, 10, 10}}, 1, {0});
    ui::TacticalCameraController camera;
    orders.view = ui::make_view(camera.params(800.0f / 600.0f), 800, 600);
    orders.trees = &trees;
    const auto context = b.ctx();
    auto click = [&](bool blocked = false, bool queue = false) {
        ui::InputFrame f;
        f.keys_down.set(ui::vk::kShift, queue);
        f.mouse_x = 400;
        f.mouse_y = 300;
        f.time = mouse.frame().time + 1.0;
        f.buttons_down = f.buttons_pressed = ui::button_bit(ui::Button::Right);
        input.route(f, {});
        input.update_world(blocked);
        f.time += 0.05;
        f.buttons_down = f.buttons_pressed = 0;
        f.buttons_released = ui::button_bit(ui::Button::Right);
        input.route(f, {});
        input.update_world(blocked);
        auto pointer = at(1, 2, PickClick::Cancel);
        pointer.world_blocked = blocked;
        return router.route({mouse, input.target, bindings, orders, context, pointer}, q, b.t, translator);
    };
    b.t.toggle_beacon(context, 5.0, 5.0f);
    auto result = click();
    CHECK(result.pick.click_used && result.commands.empty() && !result.reticle);
    result = click();
    CHECK(result.commands.size() == 1 && result.commands[0].type() == commands::EventType::Attack &&
          result.commands[0].u("target") == 12 && !result.reticle);
    result = click(false, true);
    CHECK(result.commands.size() == 1 && result.commands[0].type() == commands::EventType::Attack &&
          result.commands[0].u("target") == 12 && result.commands[0].queued());
    q.reticle = [] { return game::ReticleHit{25, 3, 4, true}; };
    result = click();
    CHECK(result.commands.size() == 1 && result.commands[0].type() == commands::EventType::Attack &&
          result.commands[0].u("ref2") == 5 && result.voice == std::vector<uint8_t>{1});
    q.reticle = [] { return game::ReticleHit{25, 3, 4, false, true}; };
    result = click();
    CHECK(result.repair && result.commands.size() == 1 && result.commands[0].type() == commands::EventType::RepairHardpoint);
    q.reticle = {};
    q.sell = [](uint32_t) { return true; };
    q.palette = [](uint32_t) { return true; };
    result = click();
    CHECK(result.sell == 7 && !result.palette && result.commands.empty());
    q.sell = {};
    result = click();
    CHECK(result.sell == 0 && result.palette == 7 && result.commands.empty());
    result = click(true);
    CHECK(!result.sell && !result.palette && result.commands.empty());
    b.t.begin_ability(ui::HudAction(ui::hud_act::BeginAbilityTargeting{.ability_type = 5, .users = {7}}));
    result = click();
    CHECK(!result.palette && result.commands.empty());

    q.setup = true;
    q.grab = [](uint32_t unit) { return game::SetupDrag{unit, 0, 0, 10, 11}; };
    q.alive = [](uint32_t) { return true; };
    q.clear = [](uint32_t, float x, float) { return x > 10; };
    auto drag = [&](int step) {
        ui::InputFrame f;
        f.time = mouse.frame().time + 0.1;
        const auto left = ui::button_bit(ui::Button::Left);
        if (step == 0) f.buttons_pressed = left;
        if (step < 2) f.buttons_down = left;
        else f.buttons_released = left;
        mouse.update(f);
        return router.route({mouse, mouse, bindings, orders, context, at(static_cast<float>(step), 2)}, q, b.t, translator);
    };
    b.t.reset();
    CHECK(drag(0).commands.empty() && router.dragged() == 7 && !router.valid());
    CHECK(drag(1).commands.empty() && router.valid());
    result = drag(2);
    CHECK(!router.dragged() && result.commands.size() == 1 &&
          result.commands[0].type() == commands::EventType::SetupPhaseMove && result.voice.size() == 1);

    ui::TacticalHud hud;
    ui::RoutedInput routed;
    ui::HotkeyTable keys;
    std::vector<ui::HudAction> actions;
    std::vector<ui::HotkeyEvent> hotkeys{{ui::hk::kGuard}, {ui::hk::kDroidAdvisor}};
    std::vector<int> sequence;
    game::BattleHudFrame tail{mouse, routed, keys, hotkeys, 1.0,
        [&] { sequence.push_back(1); }, [] { return false; }, {},
        [&](uint16_t slot) { CHECK(slot == ui::hk::kDroidAdvisor && translator.move_toggle_armed(ui::MoveToggle::GuardMove)); sequence.push_back(2); },
        [&] { sequence.push_back(3); }};
    const auto range = router.finish(tail, translator, hud, result.commands, actions);
    CHECK((sequence == std::vector<int>{1, 2, 3}) && range.commands_begin == 1 && !range.sold);
}

// #1916 (07): pure fleet formation preview from copied PublishedPickView + displayed poses, tagged async preview
// query channel (coalesces ONLY superseded queries of the same kind, discards outdated replies from prior mode or
// generation), and commit-time validation (disappeared target, hidden/removed target, reused storage slot, drag-move,
// fleet locks, reinforcement & build placement).
void displayed_preview_and_commit_validation_1916() {
    ::alamo::test::section("displayed preview, async query channel & commit validation (#1916)");

    // 1. Pure formation preview from copied PublishedPickView + displayed interpolated poses (locked vs unlocked).
    game::PublishedPickView pv;
    pv.tick = 40;
    pv.generation = 3;
    pv.mode_instance = 9;
    pv.local_player = 0;
    pv.space = true;
    pv.fleet_groups_enabled = true;

    game::PublishedPickObject u1;
    u1.id = 10;
    u1.owner = 0;
    u1.alive = u1.active = u1.selectable = true;
    u1.position = {0.0f, 0.0f, 0.0f};
    u1.fleet_group_id = 1;
    u1.fleet_group_locked = true;
    u1.formation_offset_x = 0.0f;
    u1.formation_offset_y = 50.0f;

    game::PublishedPickObject u2 = u1;
    u2.id = 20;
    u2.position = {0.0f, -100.0f, 0.0f};
    u2.formation_offset_x = 0.0f;
    u2.formation_offset_y = -50.0f;
    pv.objects = {u1, u2};

    const std::vector<game::DisplayedPose> poses = {
        {10, {10.0f, 50.0f, 0.0f}, 0.0f, true},
        {20, {10.0f, -50.0f, 0.0f}, 0.0f, true},
    };
    const std::vector<uint32_t> sel = {10, 20};
    // Facing +90 deg (pi/2): locked formation offsets (0, +50) -> (-50, 0) and (0, -50) -> (+50, 0) around destination (500, 500).
    constexpr float kHalfPi = 1.57079632679f;
    const auto locked_slots = game::compute_formation_preview(pv, poses, sel, {500.0f, 500.0f, 0.0f}, kHalfPi);
    CHECK(locked_slots.size() == 2);
    if (locked_slots.size() == 2) {
        CHECK(locked_slots[0].unit_id == 10 && locked_slots[0].locked);
        CHECK(near(locked_slots[0].position.x, 450.0f) && near(locked_slots[0].position.y, 500.0f));
        CHECK(locked_slots[1].unit_id == 20 && locked_slots[1].locked);
        CHECK(near(locked_slots[1].position.x, 550.0f) && near(locked_slots[1].position.y, 500.0f));
    }

    // Unlocked units keep their displayed relative offset (0, +-50) around destination without rotating rigidly.
    pv.objects[0].fleet_group_locked = false;
    pv.objects[1].fleet_group_locked = false;
    const auto unlocked_slots = game::compute_formation_preview(pv, poses, sel, {500.0f, 500.0f, 0.0f}, kHalfPi);
    CHECK(unlocked_slots.size() == 2 && !unlocked_slots[0].locked && !unlocked_slots[1].locked);
    if (unlocked_slots.size() == 2) {
        CHECK(near(unlocked_slots[0].position.x, 500.0f) && near(unlocked_slots[0].position.y, 550.0f));
        CHECK(near(unlocked_slots[1].position.x, 500.0f) && near(unlocked_slots[1].position.y, 450.0f));
    }

    // 2. Tagged async PreviewQueryChannel: coalesces ONLY superseded queries of the same kind, discards outdated replies.
    game::PreviewQueryChannel ch;
    const uint64_t q_drag1 = ch.submit({0, 3, 9, game::PreviewKind::DragMove, 10, std::nullopt, {10.0f, 0.0f, 0.0f}, std::nullopt, sel});
    const uint64_t q_drop = ch.submit({0, 3, 9, game::PreviewKind::ReinforcementDrop, 13, std::nullopt, {20.0f, 0.0f, 0.0f}, std::nullopt, {}});
    const uint64_t q_build = ch.submit({0, 3, 9, game::PreviewKind::BuildPlacement, 44, std::nullopt, {30.0f, 0.0f, 0.0f}, std::nullopt, {}});
    const uint64_t q_drag2 = ch.submit({0, 3, 9, game::PreviewKind::DragMove, 10, std::nullopt, {99.0f, 0.0f, 0.0f}, std::nullopt, sel});
    CHECK(q_drag2 > q_drag1 && ch.stats().coalesced == 1);

    const auto pending = ch.take_pending();
    // DragMove coalesced to q_drag2; ReinforcementDrop and BuildPlacement were NOT coalesced!
    CHECK(pending.size() == 3);
    CHECK(pending[0].kind == game::PreviewKind::DragMove && pending[0].tag == q_drag2 && near(pending[0].point.x, 99.0f));
    CHECK(pending[1].kind == game::PreviewKind::ReinforcementDrop && pending[1].tag == q_drop);
    CHECK(pending[2].kind == game::PreviewKind::BuildPlacement && pending[2].tag == q_build);

    // Delayed reply from a PRIOR mode (mode_instance 8) or PRIOR generation (gen 2) is discarded!
    ch.post_reply({q_drag2, /*gen=*/3, /*mode=*/8, game::PreviewKind::DragMove, true, false, {99.0f, 0.0f, 0.0f}, {}});
    ch.post_reply({q_drag2, /*gen=*/2, /*mode=*/9, game::PreviewKind::DragMove, true, false, {99.0f, 0.0f, 0.0f}, {}});
    CHECK(!ch.poll_latest(game::PreviewKind::DragMove, /*active_generation=*/3, /*active_mode_instance=*/9).has_value());
    CHECK(ch.stats().replies_discarded == 2 && ch.stats().replies_accepted == 0);

    // Fresh reply accepted; then an older-tag delayed reply arriving afterward is discarded!
    ch.post_reply({q_drag2, 3, 9, game::PreviewKind::DragMove, true, false, {99.0f, 0.0f, 0.0f}, locked_slots});
    const auto got = ch.poll_latest(game::PreviewKind::DragMove, 3, 9);
    CHECK(got.has_value() && got->tag == q_drag2 && got->valid && got->formation_slots.size() == 2);
    ch.post_reply({q_drag1, 3, 9, game::PreviewKind::DragMove, true, false, {10.0f, 0.0f, 0.0f}, {}});
    CHECK(!ch.poll_latest(game::PreviewKind::DragMove, 3, 9).has_value());
    CHECK(ch.stats().replies_accepted == 1 && ch.stats().replies_discarded == 3);

    // 3. Commit-time validation against current authoritative rules: disappeared target, hidden target, reused slot, placement.
    alamo::objects::GameObjectTypes empty_types;
    alamo::objects::ObjectStore store(alamo::objects::ModeKind::Space, alamo::objects::StoreKind::Primary, empty_types);
    alamo::objects::SpawnParams sp;
    sp.type = 0;
    sp.owner = 2;  // enemy relative to local player 0
    const alamo::objects::ObjectHandle h_target = store.create(sp);
    const alamo::objects::ObjectId tid = store.id(h_target);
    const game::StableObjectRef ref_target = game::StableObjectRef::from_handle(tid, h_target, 0);

    StubBattleView view;
    view.fog_on = true;
    view.enemies.push_back({0, 2});
    view.unit(tid).fog_hidden = false;

    // Valid target & valid placement -> Ok.
    CHECK(game::validate_commit_against_view(store, &view, 0, 3, 9, 3, 9, ref_target, {}, [] { return true; }).ok());
    // Invalid build/reinforcement placement -> PlacementInvalid.
    CHECK(game::validate_commit_against_view(store, &view, 0, 3, 9, 3, 9, std::nullopt, {}, [] { return false; }).reason ==
          game::CommitCheckReason::PlacementInvalid);
    // Prior mode / generation -> StaleMode / StaleGeneration.
    CHECK(game::validate_commit_against_view(store, &view, 0, 3, 9, 3, 8, ref_target).reason ==
          game::CommitCheckReason::StaleMode);
    CHECK(game::validate_commit_against_view(store, &view, 0, 3, 9, 2, 9, ref_target).reason ==
          game::CommitCheckReason::StaleGeneration);
    // Target becomes fog-hidden, stealthed, or script-hidden between preview and commit -> TargetHidden.
    view.unit(tid).fog_hidden = true;
    CHECK(game::validate_commit_against_view(store, &view, 0, 3, 9, 3, 9, ref_target).reason ==
          game::CommitCheckReason::TargetHidden);
    view.unit(tid).fog_hidden = false;
    view.unit(tid).active.insert(alamo::tactical::abilities::kStealth);
    CHECK(game::validate_commit_against_view(store, &view, 0, 3, 9, 3, 9, ref_target).reason ==
          game::CommitCheckReason::TargetHidden);
    view.unit(tid).active.clear();
    CHECK(game::validate_commit_against_view(store, &view, 0, 3, 9, 3, 9, ref_target,
                                             [tid](alamo::objects::ObjectId id) { return id == tid; })
              .reason == game::CommitCheckReason::TargetHidden);
    // Target disappears between preview and commit -> TargetMissing.
    store.destroy(h_target);
    store.flush();
    CHECK(game::validate_commit_against_view(store, &view, 0, 3, 9, 3, 9, ref_target).reason ==
          game::CommitCheckReason::TargetMissing);
    // Reused storage slot (same slot, new generation!) -> TargetSlotReused.
    const alamo::objects::ObjectHandle h_reused = store.create(sp);
    CHECK(h_reused.slot() == h_target.slot() && h_reused.generation() != h_target.generation());
    view.unit(store.id(h_reused)).fog_hidden = false;
    const game::StableObjectRef forged{store.id(h_reused), h_target.slot(), h_target.generation(), 0};
    CHECK(game::validate_commit_against_view(store, &view, 0, 3, 9, 3, 9, forged).reason ==
          game::CommitCheckReason::TargetSlotReused);
}

// #1934: Snapshot-backed (ctx.view == nullptr) land strike, reinforcement drop, ability ring,
// setup-phase drag, and published OrderTranslator input isolation tests.
void land_snapshot_targeting_and_setup_drag_1934() {
    ::alamo::test::section("land snapshot targeting and setup drag #1934");
    auto pv = std::make_shared<game::PublishedPickView>();
    pv->space = false;
    pv->local_player = kMe;
    pv->fog_setup_phase = true;
    pv->hostile_players = {2};
    pv->land_targeting.bombing_run_available = true;
    pv->land_targeting.bombing_run_bomber_type = kBomber;
    pv->land_targeting.bombardment_shown = true;
    pv->land_targeting.bombardment_ship_type = kBombardShip;
    pv->land_targeting.player_drop_yaw = 0.0f;
    pv->land_targeting.has_playable_box = true;
    pv->land_targeting.playable_min_x = -500.0f;
    pv->land_targeting.playable_min_y = -500.0f;
    pv->land_targeting.playable_max_x = 500.0f;
    pv->land_targeting.playable_max_y = 500.0f;
    pv->land_targeting.base_shields.push_back({{-100.0f, 0.0f, 5.0f}, 60.0f});
    pv->land_targeting.bombing_preventions.push_back({{-200.0f, 0.0f, 5.0f}, 80.0f});
    pv->land_targeting.ability_radii.push_back({10u, 5u, 30.0f, 6.0f});
    pv->land_targeting.drop_blockers.push_back({99u, alamo::sim::DropBox{200.0f, 0.0f, 30.0f, 30.0f, 0.0f}});

    game::PublishedReserveInfo res_ok;
    res_ok.galactic_id = 701;
    res_ok.type = 12;
    res_ok.block_reason = commands::RejectReason::None;
    res_ok.shape.members = {12};
    res_ok.shape.hx = {10.0f};
    res_ok.shape.hy = {10.0f};
    res_ok.member_movement_masks = {0x1u};
    pv->land_targeting.reserves.push_back(res_ok);

    game::PublishedReserveInfo res_full = res_ok;
    res_full.galactic_id = 702;
    res_full.block_reason = commands::RejectReason::QueueFull;
    pv->land_targeting.reserves.push_back(res_full);

    game::PublishedPickObject u10;
    u10.id = 10;
    u10.owner = kMe;
    u10.position = {0.0f, 0.0f, 5.0f};
    u10.half_extents = {10.0f, 10.0f, 10.0f};
    u10.alive = u10.active = u10.selectable = u10.has_movement = u10.has_abilities = true;
    u10.drop_half_x = u10.drop_half_y = 10.0f;
    u10.squad_container = 900;
    pv->objects.push_back(u10);

    game::PublishedPickObject u11 = u10;
    u11.id = 11;
    u11.position = {25.0f, 0.0f, 5.0f};
    pv->objects.push_back(u11);

    alamo::galactic::FactionRules faction;
    faction.xml_fields = {
        {"Bombing_Run_Shadow_Blob_Material_Name", "bomb_blob"},
        {"Bombing_Run_Blob_Size", "80"},
        {"Bombardment_Shadow_Blob_Material_Name", "bombard_blob"},
        {"Bombardment_Blob_Size", "30"},
        {"Reinforcements_Shadow_Blob_Material_Name", "drop_blob"},
        {"Land_Ability_Targeting_Range_Overlay_Material_Name", "range_mat"},
        {"Land_Area_Effect_Range_Overlay_Material_Name", "area_mat"},
    };

    // Synthetic published fog grid (4x4 over [-500..500, -500..500]): left half fogged (0), right half revealed (255).
    struct FakeFog {
        bool valid = true;
        uint32_t width = 4, height = 4;
        float x0 = -500.0f, y0 = -500.0f, x1 = 500.0f, y1 = 500.0f;
        float cell_w = 250.0f, cell_h = 250.0f;
        std::vector<uint8_t> state;
    } fake_fog;
    fake_fog.state.resize(16, 0);
    for (uint32_t r = 0; r < 4; ++r)
        for (uint32_t c = 2; c < 4; ++c) fake_fog.state[r * 4 + c] = 2u;
    CHECK(!game::setup_drag_valid(&fake_fog, -100.0f, 0.0f));
    CHECK(game::setup_drag_valid(&fake_fog, 100.0f, 0.0f));

    game::PreviewQueryChannel pchan;
    game::TargetingContext ctx;
    ctx.view = nullptr;  // strictly snapshot-backed!
    ctx.published = pv.get();
    ctx.player = kMe;
    ctx.space = false;
    ctx.faction = &faction;
    ctx.fog_visible = [&fake_fog](float x, float y) { return game::setup_drag_valid(&fake_fog, x, y); };
    ctx.passable_at = [](float x, float, uint32_t) { return x < 400.0f; };
    ctx.preview_channel = &pchan;
    ctx.session_generation = 7;
    ctx.mode_instance = 11;

    // 1. Bombing run with ctx.view == nullptr.
    game::TacticalTargeting tt;
    auto r = tt.toggle_strike(WorldPick::BombingRun, ctx);
    CHECK(tt.picks().is(WorldPick::BombingRun));
    CHECK(cues_are(r, {type_cue(kBomber, "SFXEvent_Bomb_Run_Select_Target")}));
    r = tt.update_strike(ctx, at(-100.0f, 0.0f, PickClick::Confirm));  // fogged + base shield -> refused
    CHECK(tt.picks().is(WorldPick::BombingRun) && r.commands.empty() && cues_are(r, {kNegative}));
    r = tt.update_strike(ctx, at(100.0f, 0.0f, PickClick::Confirm));  // valid -> confirmed
    CHECK(!tt.picks().any() && r.commands.size() == 1 && r.commands[0].type() == commands::EventType::BombingRun);

    // 2. Orbital bombardment with ctx.view == nullptr.
    r = tt.toggle_strike(WorldPick::Bombardment, ctx);
    CHECK(tt.picks().is(WorldPick::Bombardment));
    r = tt.update_strike(ctx, at(100.0f, 0.0f, PickClick::Confirm));
    CHECK(!tt.picks().any() && r.commands.size() == 1 && r.commands[0].type() == commands::EventType::PlanetaryBombard);

    // 3. Land reinforcement drop with ctx.view == nullptr (QueueFull refusal + valid/invalid drop + PreviewQueryChannel).
    r = tt.begin_drop(ctx, 702);
    CHECK(!tt.picks().any() && cues_are(r, {faction_cue("SFXEvent_Tactical_Unit_Cap_Reached")}));
    r = tt.begin_drop(ctx, 701);
    CHECK(tt.picks().is(WorldPick::Reinforcement));
    game::TargetingQueries q;
    q.good = {0, 255, 0, 255};
    q.bad = {255, 0, 0, 255};
    // Hover over blocker at (200, 0) -> invalid drop, red blob, preview query submitted.
    (void)tt.update_world(ctx, at(200.0f, 0.0f), q);
    CHECK(!tt.drop_valid() && tt.drop_blob().has_value() && tt.drop_blob()->color[0] == 1.0f);
    CHECK(pchan.stats().submitted >= 1);
    // Release on clear revealed passable point (100, 0) -> Reinforce command!
    game::TargetingInput rel = at(100.0f, 0.0f);
    rel.released_reserve = 701;
    r = tt.update_world(ctx, rel, q);
    CHECK(r.dropped && r.commands.size() == 1 && r.commands[0].type() == commands::EventType::Reinforce);

    // 4. Ability rings with ctx.view == nullptr.
    tt.begin_ability(alamo::ui::HudAction(alamo::ui::hud_act::BeginAbilityTargeting{.ability_type = 5, .users = {10u}}));
    (void)tt.update_world(ctx, at(50.0f, 0.0f), q);
    CHECK(!tt.rings().empty());
    tt.reset();

    // 5. populate_published_battle_input + OrderTranslator (ctx.trees == nullptr) -> squad select!
    alamo::ui::CameraParams cp;
    cp.eye = {0.0f, -200.0f, 300.0f};
    cp.target = {0.0f, 0.0f, 5.0f};
    cp.zfar = 4000.0f;
    alamo::ui::OrderContext octx;
    octx.mode = alamo::ui::UiMode::Land;
    octx.local_player = kMe;
    octx.view = alamo::ui::make_view(cp, 800, 600);
    octx.trees = nullptr;  // zero live TreeSet!
    octx.ground_height = [](float, float) { return 5.0f; };
    auto poses = std::make_shared<std::vector<game::DisplayedPose>>(
        std::vector<game::DisplayedPose>{{10u, {0.0f, 0.0f, 5.0f}, 0.0f, true}, {11u, {25.0f, 0.0f, 5.0f}, 0.0f, true}});
    float sx = 0.0f, sy = 0.0f;
    CHECK(alamo::ui::project(octx.view, {0.0f, 0.0f, 5.0f}, sx, sy));
    game::BattleInputQueries reads;
    const tactical::Ray ray = alamo::ui::pixel_ray(octx.view, static_cast<int32_t>(sx), static_cast<int32_t>(sy));
    game::populate_published_battle_input(pv, poses, ray, false, kMe, ctx.fog_visible, ctx.passable_at, octx, reads);
    CHECK(reads.setup && reads.grab(10).has_value() && reads.clear(10, 100.0f, 0.0f) && !reads.clear(10, -100.0f, 0.0f));
    CHECK(!reads.clear(10, 200.0f, 0.0f));  // blocked by drop blocker 99
    CHECK(reads.target.pick_target() == 10u);
    CHECK(reads.palette(10u));
}
}  // namespace

ALAMO_TEST_MAIN("alamo_game_tactical_targeting_tests") {
    battle_clicks();
    displayed_preview_and_commit_validation_1916();  // #1916 (07)
    land_snapshot_targeting_and_setup_drag_1934();   // #1934
    ability_preview();
    drop_models();
    drop_beacon_and_aim();
    bombing_run_confirm_refuse();
    bombardment_confirm();
    cancel();
    silent_end();
    edges();
    return ::alamo::test::report("alamo_game_tactical_targeting_tests");
}
