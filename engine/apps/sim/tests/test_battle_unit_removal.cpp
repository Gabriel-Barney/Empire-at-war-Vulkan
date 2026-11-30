// alamo_sim_unit_removal_tests (#819): a characterisation of a unit leaving a battle. Seven sites in TacticalBattle take
// a battle unit out - a death (process_death), the post-retreat (complete_retreat), a silent kill (bt_kill_silently, here
// through Lua Despawn), a pad sale (tactical_sell), a garrison kill without a combat entry (the Killed event of s4_apply),
// a hyperspace jump out (the L1 Killed event, as a death and as a retreat) and a pad's under-construction object replaced
// by the finished one - and each hand-lists the systems it tells. This test pins, per site, which systems are told and in
// which order as the code does it today (the battle's removal trace, a test-only sink: TacticalBattleTestAccess), and
// the unit's flags afterwards. It records the current code, not retail: a difference between the rows is not a verdict.
// The rows (issue #819):
//
//   cause            told, in order
//   death            Hangar, Destroy, Hover, Movement, DamageTracking, Presented, Container
//   retreat          Hangar, Abilities, Movement, DamageTracking, Container          (Destroy only with an end hold)
//   silent kill      Hangar, Abilities, Hover, Movement, Container, Destroy
//   pad sale         Abilities, Container, Destroy
//   garrison kill    Presented, Destroy, Movement, Container
//   hyperspace out   [Presented when a death], Abilities, DamageTracking, Container, Destroy
//   pad replace      Abilities, Container, Destroy (after the finished object is spawned)
//
// Every unit here is outside a TEAM container; the space units and the garrison occupant are movable start forces with
// DAMAGE_TRACKING on, so a site that does not tell damage tracking shows it by the missing step (the pad's objects are
// built in the battle and never tracked: bt_adopt_built enables no DAMAGE_TRACKING). DamageTracking exists only with
// engine/ai's tactical part (ALAMO_SIM_HAVE_AI_TACTICAL). Structures (not movable) are not covered: a death or silent kill
// of one adds ObjectRemoved after Movement.
#include "battle_test_fixture.hpp"

#include <functional>
#include <string_view>

#include "tactical_battle_test_access.hpp"

namespace {

using TA = TacticalBattleTestAccess;
using S = TA::RemovalStep;

std::string removal_types(std::string t) {
    const size_t end = t.find("</S10>");
    if (end == std::string::npos) return t;
    t.insert(end,
             // a space unit that can hyperspace out (vf +0x2a8: SIMPLE_SPACE_LOCOMOTOR)
             " <SpaceUnit Name=\"UR_Jumper\"><Variant_Of_Existing_Type>S10_Corvette</Variant_Of_Existing_Type>"
             "<Tactical_Health>100000</Tactical_Health><Behavior>SELECTABLE, DAMAGE_TRACKING, DUMMY_STARSHIP</Behavior>"
             "<SpaceBehavior>SIMPLE_SPACE_LOCOMOTOR</SpaceBehavior></SpaceUnit>\n"
             // a garrison occupant and a garrison structure
             " <GroundInfantry Name=\"UR_Trooper\"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type>"
             "<Behavior>SELECTABLE, WEAPON, DAMAGE_TRACKING</Behavior>"
             "<Tactical_Health>100000</Tactical_Health>"
             "<LandBehavior>WALK_LOCOMOTOR, GARRISON_UNIT</LandBehavior><Garrison_Category>Infantry</Garrison_Category></GroundInfantry>\n"
             " <GroundCompany Name=\"UR_Trooper_Co\"><Company_Units>UR_Trooper</Company_Units><Population_Value>1</Population_Value>"
             "</GroundCompany>\n"
             " <SpecialStructure Name=\"UR_Bunker\"><Tactical_Health>500</Tactical_Health><CategoryMask>Structure</CategoryMask>"
             "<Behavior>SELECTABLE</Behavior><LandBehavior>GARRISON_STRUCTURE</LandBehavior><Garrison_Category>Infantry</Garrison_Category>"
             "<Num_Garrison_Slots>4</Num_Garrison_Slots></SpecialStructure>\n"
             // a build pad, its under-construction object and the finished object
             " <SpecialStructure Name=\"UR_Pad\"><Behavior>TACTICAL_BUILD_OBJECTS</Behavior><Capture_Point_Radius>100</Capture_Point_Radius>"
             "<Tactical_Buildable_Objects_Campaign>Empire, UR_UC, Underworld, UR_UC</Tactical_Buildable_Objects_Campaign></SpecialStructure>\n"
             " <SpecialStructure Name=\"UR_UC\"><Tactical_Health>100</Tactical_Health><Tactical_Build_Time_Seconds>2</Tactical_Build_Time_Seconds>"
             "<Behavior>DAMAGE_TRACKING</Behavior><Tactical_Buildable_Constructed>UR_Turret</Tactical_Buildable_Constructed></SpecialStructure>\n"
             " <SpecialStructure Name=\"UR_Turret\"><Tactical_Health>500</Tactical_Health><Behavior>DAMAGE_TRACKING</Behavior></SpecialStructure>\n");
    return t;
}

const char* step_name(S s) {
    switch (s) {
        case S::Hangar: return "Hangar";
        case S::Abilities: return "Abilities";
        case S::Hover: return "Hover";
        case S::Movement: return "Movement";
        case S::ObjectRemoved: return "ObjectRemoved";
        case S::DamageTracking: return "DamageTracking";
        case S::Presented: return "Presented";
        case S::Destroy: return "Destroy";
        case S::Container: return "Container";
    }
    return "?";
}

std::vector<S> steps_of(const std::vector<TA::RemovalNote>& trace, objects::ObjectId id) {
    std::vector<S> out;
    for (const TA::RemovalNote& n : trace)
        if (n.id == id) out.push_back(n.step);
    return out;
}

std::string line(const std::vector<S>& s) {
    std::string out;
    for (const S x : s) out += std::string(out.empty() ? "" : ", ") + step_name(x);
    return out.empty() ? "(none)" : out;
}

#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
constexpr bool kTracking = true;
#else
constexpr bool kTracking = false;
#endif

// `steps` with S::DamageTracking dropped when the build has no damage tracking
std::vector<S> rows(std::initializer_list<S> steps) {
    std::vector<S> out;
    for (const S s : steps)
        if (s != S::DamageTracking || kTracking) out.push_back(s);
    return out;
}

// One cause: the unit, the expected steps and flags.
struct Cause {
    const char* name;
    objects::ObjectId id = objects::kNoObjectId;
    std::vector<S> expect;
    bool alive = false, retreated = false;
};

void check_cause(TacticalBattle& b, const std::vector<TA::RemovalNote>& trace, const Cause& c) {
    const std::vector<S> got = steps_of(trace, c.id);
    bool alive = true, retreated = false, movable = false, tracked = false;
    const bool unit = TA::unit_flags(b, c.id, alive, retreated, movable, tracked);
    std::printf("  %-26s %s (alive %d, retreated %d)\n", c.name, line(got).c_str(), alive ? 1 : 0, retreated ? 1 : 0);
    CHECK(c.id != objects::kNoObjectId && unit);
    CHECK(got == c.expect);
    if (got != c.expect) std::printf("    expected %s\n", line(c.expect).c_str());
    CHECK(alive == c.alive && retreated == c.retreated);
}

// A campaign battle at S10_B (the fixture's 3-planet galaxy): space or land. `map_edit` adds map objects, `per_tick` runs
// after every host tick once the battle exists and returns false to stop.
void battle(const Data& d, bool land, uint32_t max_frames, const std::function<void(galactic::GalacticSetup&)>& forces,
            const std::function<void(terrain::MapData&)>& map_edit, const std::function<bool(TacticalBattle&, TacticalMode&)>& per_tick) {
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup setup = make_setup(d, land);
    if (forces) forces(setup);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(setup));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = max_frames;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [land, &map_edit](const std::string& name, terrain::MapData& m) {
                                if (name != (land ? "S10_Land_B" : "S10_Space_B")) return false;
                                m = land ? land_map() : space_map();
                                if (map_edit) map_edit(m);
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    if (land) {
        std::vector<objects::ObjectHandle> up;
        for (objects::ObjectHandle h : gs->planets()[2].surface)
            if (gs->store().owner(h) == 1) up.push_back(h);
        CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
    }
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    CHECK(!uf.empty());
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    bool invaded = !land, seen = false;
    for (uint64_t t = 0; t < 6000; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (seen) break;
            continue;
        }
        seen = true;
        if (!per_tick(*b, *tm)) {
            TA::set_removal_trace(*b, nullptr);
            break;
        }
    }
    CHECK(seen);
}

objects::ObjectId spawn(TacticalBattle& b, TacticalMode& tm, objects::TypeIndex type, int32_t owner, float x, float y) {
    objects::SpawnParams p;
    p.type = type;
    p.owner = owner;
    p.position = Vec3{x, y, 0.0f};
    p.facing = Vec3{1.0f, 0.0f, 0.0f};
    const objects::ObjectHandle h = b.script_spawn(tm, p);
    return h ? tm.primary().id(h) : objects::kNoObjectId;
}

// a live battle unit: movable or not, with damage tracking or not (DAMAGE_TRACKING is enabled only for the battle's start
// forces: the deploy in tactical_battle.cpp, not bt_adopt_built - a script spawn or a pad build is never tracked)
void check_unit(TacticalBattle& b, objects::ObjectId id, bool want_movable, bool want_tracked) {
    bool alive = false, retreated = false, movable = false, tracked = false;
    const bool unit = TA::unit_flags(b, id, alive, retreated, movable, tracked);
    const bool ok = unit && alive && !retreated && movable == want_movable && tracked == (want_tracked && kTracking);
    if (!ok)
        std::printf("    unit %u: unit %d alive %d retreated %d movable %d tracked %d\n", static_cast<unsigned>(id), unit ? 1 : 0,
                    alive ? 1 : 0, retreated ? 1 : 0, movable ? 1 : 0, tracked ? 1 : 0);
    CHECK(ok);
}

// `owner`'s live objects of `type`, ascending id
std::vector<objects::ObjectId> units_of(const TacticalMode& tm, objects::TypeIndex type, int32_t owner) {
    std::vector<objects::ObjectId> out;
    const objects::ObjectStore& st = tm.primary();
    for (const objects::ObjectHandle h : st.all_objects())
        if (st.alive(h) && st.type(h) == type && st.owner(h) == owner) out.push_back(st.id(h));
    std::sort(out.begin(), out.end());
    return out;
}

// Space: a death, a silent kill, a hyperspace jump out as a death and as a retreat, then the post-retreat of player 1.
void test_space(const Data& d) {
    const auto jumper = static_cast<objects::TypeIndex>(type_of(d, "UR_Jumper"));
    CHECK(jumper != objects::kNone);
    std::vector<TA::RemovalNote> trace;
    Cause death{"death", {}, rows({S::Hangar, S::Destroy, S::Hover, S::Movement, S::DamageTracking, S::Presented, S::Container}), false, false};
    Cause silent{"silent kill (Despawn)", {}, rows({S::Hangar, S::Abilities, S::Hover, S::Movement, S::Container, S::Destroy}), false, false};
    Cause hs_death{"hyperspace out (death)", {}, rows({S::Presented, S::Abilities, S::DamageTracking, S::Container, S::Destroy}), false, false};
    Cause hs_retreat{"hyperspace out (retreat)", {}, rows({S::Abilities, S::DamageTracking, S::Container, S::Destroy}), true, true};
    Cause retreat{"retreat", {}, rows({S::Hangar, S::Abilities, S::Movement, S::DamageTracking, S::Container}), true, true};
    bool started = false, retreated = false;
    const auto forces = [&d](galactic::GalacticSetup& s) {  // the jumpers are start forces (damage tracking on)
        const uint32_t j = type_of(d, "UR_Jumper");
        s.forces.clear();  // only the jumpers: every one deploys at the start (the population cap)
        for (int i = 0; i < 3; ++i) s.forces.push_back({0, 1, j});
        s.forces.push_back({1, 2, j});
        s.forces.push_back({1, 2, j});
    };
    battle(d, false, 900, forces, {}, [&](TacticalBattle& b, TacticalMode& tm) {
        if (b.frame() < 2) return true;
        if (!started) {
            started = true;
            TA::set_removal_trace(b, &trace);
            const std::vector<objects::ObjectId> mine = units_of(tm, jumper, 0), theirs = units_of(tm, jumper, 1);
            if (mine.size() != 3 || theirs.size() != 2) std::printf("    jumpers: %zu mine, %zu theirs\n", mine.size(), theirs.size());
            CHECK(mine.size() == 3 && theirs.size() == 2);
            if (mine.size() != 3 || theirs.size() != 2) return false;
            death.id = mine[0];
            silent.id = mine[1];
            hs_death.id = mine[2];
            hs_retreat.id = theirs[1];
            retreat.id = theirs[0];
            for (const objects::ObjectId id : {death.id, silent.id, hs_death.id, hs_retreat.id, retreat.id}) check_unit(b, id, true, true);
            TA::kill(b, tm, death.id);
            CHECK(b.script_despawn(tm, tm.primary().find(silent.id)));
            CHECK(b.hyperspace_out(hs_death.id, 0, true));
            CHECK(b.hyperspace_out(hs_retreat.id, 0, false));
            return true;
        }
        // once both jumps are done (Killed events), player 1's side leaves
        if (steps_of(trace, hs_death.id).empty() || steps_of(trace, hs_retreat.id).empty()) return b.frame() < 600;
        TA::complete_retreat(b, tm, 1);
        retreated = true;
        for (const Cause* c : {&death, &silent, &hs_death, &hs_retreat, &retreat}) check_cause(b, trace, *c);
        return false;
    });
    CHECK(started && retreated);
}

// Land: a garrison kill of an occupant with no combat entry, then a pad build whose under-construction object is replaced
// by the finished turret, which is sold.
void test_land(const Data& d) {
    const auto trooper = static_cast<objects::TypeIndex>(type_of(d, "UR_Trooper"));
    const auto bunker_t = static_cast<objects::TypeIndex>(type_of(d, "UR_Bunker"));
    const auto pad_t = static_cast<objects::TypeIndex>(type_of(d, "UR_Pad"));
    const auto uc_t = static_cast<objects::TypeIndex>(type_of(d, "UR_UC"));
    const auto turret_t = static_cast<objects::TypeIndex>(type_of(d, "UR_Turret"));
    CHECK(trooper != objects::kNone && bunker_t != objects::kNone && pad_t != objects::kNone && uc_t != objects::kNone &&
          turret_t != objects::kNone);
    const uint32_t empire = d.rules.find_faction("Empire");
    std::vector<TA::RemovalNote> trace;
    Cause garrison{"garrison kill", {}, rows({S::Presented, S::Destroy, S::Movement, S::Container}), false, false};
    Cause replace{"pad replace (UC)", {}, rows({S::Abilities, S::Container, S::Destroy}), false, false};
    Cause sale{"pad sale", {}, rows({S::Abilities, S::Container, S::Destroy}), false, false};
    objects::ObjectId pad = objects::kNoObjectId;
    bool sold = false;
    battle(
        d, true, 900, [&d](galactic::GalacticSetup& s) { s.forces.push_back({0, 1, type_of(d, "UR_Trooper_Co")}); },
        [empire](terrain::MapData& m) {
            terrain::ObjectPlacement p;
            p.type_crc = name_crc("UR_Pad");
            p.owner = empire;  // the faction index -> player 0
            p.position[0] = 2000.0f;
            p.position[1] = 2000.0f;
            m.objects.push_back(p);
        },
        [&](TacticalBattle& b, TacticalMode& tm) {
            const objects::ObjectStore& st = tm.primary();
            if (b.frame() < 2) return true;
            if (pad == objects::kNoObjectId) {
                for (const objects::ObjectHandle h : st.all_objects())
                    if (st.active(h) && st.type(h) == pad_t) pad = st.id(h);
                CHECK(pad != objects::kNoObjectId);
                if (pad == objects::kNoObjectId) return false;
                TA::set_removal_trace(b, &trace);
                const objects::ObjectId holder = spawn(b, tm, bunker_t, 0, 2200.0f, 400.0f);
                const std::vector<objects::ObjectId> troopers = units_of(tm, trooper, 0);
                CHECK(troopers.size() == 1);
                if (troopers.empty()) return false;
                garrison.id = troopers[0];
                check_unit(b, holder, false, false);
                check_unit(b, garrison.id, true, true);
                CHECK(TA::garrison_kill(b, tm, holder, garrison.id));
                CHECK(b.pad_build(tm, pad, uc_t, false) == 1);
                replace.id = b.pad_contents(pad);
                CHECK(replace.id != objects::kNoObjectId && st.type(st.find(replace.id)) == uc_t);
                check_unit(b, replace.id, false, false);
                return true;
            }
            const objects::ObjectId c = b.pad_contents(pad);
            const objects::ObjectHandle ch = st.find(c);
            if (c == objects::kNoObjectId || !st.alive(ch) || st.type(ch) != turret_t) return b.frame() < 600;
            sale.id = c;
            check_unit(b, sale.id, false, false);
            sold = b.tactical_sell(tm, 0, sale.id) == commands::RejectReason::None;
            for (const Cause* x : {&garrison, &replace, &sale}) check_cause(b, trace, *x);
            return false;
        });
    CHECK(sold);
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_temp_prefix = "alamo_sim_unit_removal_tests";
    g_types_patch = removal_types;
    const auto d = make_data();
    std::printf("#819: a unit leaves a space battle\n");
    test_space(*d);
    std::printf("#819: a unit leaves a land battle\n");
    test_land(*d);
    g_types_patch = nullptr;
    if (g_fail) {
        std::printf("alamo_sim_unit_removal_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_sim_unit_removal_tests: OK\n");
    return 0;
}
