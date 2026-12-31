// alamo_sim_unit_facts_tests (#2315): the unit facts movement, combat and abilities copy from each other, all derived by
// TacticalBattle::refresh_unit_facts (the table in tactical_battle_unit_facts.cpp). One battle state goes through it twice:
// as the running battle left it - after a tick, or after a garrison order between two ticks - and after a load, and the two
// are compared fact by fact before the loaded battle ticks. Then both tick once and every fact is compared again.
//
// The load derives the share groups, the pair gates and the hero clash pairs, and reads the speeds, targets and combat
// mirrors from the save. The contact info is neither: the loaded battle has none until its first movement tick, the only
// reader. Each fact must also be set on some unit, so a feed that no longer runs in either battle fails too.
// Not compared: a squad's spread and has-a-target, the attack target of a flying unit without a squadron, and the
// out-of-combat defence.
//
//   land    a squad walks to a garrison vehicle, sits in it and is ordered out, while two heroes duel; then a squad's last
//           member outside dies in the combat tick (the end-of-tick gates), or between two ticks by a script
//   space   a carrier launches a squadron; a fighter squadron attacks a frigate
//
// Two moments write what a later moment of the same or the next tick writes again, so a script callback looks inside the
// tick: the share groups the tick starts with, and a jetpack that swaps back after the combat tick.
#include "battle_test_fixture.hpp"

#include "tactical_battle_test_access.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/test/runner.hpp"

namespace {

namespace mv = alamo::tactical::movement;
namespace tc = alamo::tactical::combat;
using TA = TacticalBattleTestAccess;

// two heroes for a duel, a jet trooper, and troopers that burn to death
std::string land_types(std::string t) {
    const std::string trooper = "<GroundInfantry Name=\"S10_Trooper\">";
    t.insert(t.find(trooper) + trooper.size(), "<Is_Combustible>Yes</Is_Combustible><Burning_Damage_Per_Second>200000</Burning_Damage_Per_Second>");
    t.insert(t.find("</S10>"),
             " <GroundInfantry Name=\"UF_HeroA\"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type><Create_Team>No</Create_Team>"
             "<Is_Named_Hero>Yes</Is_Named_Hero></GroundInfantry>\n"
             " <GroundInfantry Name=\"UF_HeroB\"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type><Create_Team>No</Create_Team>"
             "<Is_Named_Hero>Yes</Is_Named_Hero></GroundInfantry>\n"
             " <GroundInfantry Name=\"UF_Jet\"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type><Create_Team>No</Create_Team>"
             "<Uses_Multiple_Locomotors>Yes</Uses_Multiple_Locomotors><Primary_Locomotor_Name>WALK_LOCOMOTOR</Primary_Locomotor_Name>"
             "<Secondary_Locomotor_Name>JETPACK_LOCOMOTOR</Secondary_Locomotor_Name><Alternate_Max_Speed>2.5</Alternate_Max_Speed>"
             "<Hover_Offset>30</Hover_Offset></GroundInfantry>\n"
             " <GroundCompany Name=\"UF_Jet_Co\"><Company_Units>UF_Jet</Company_Units><Population_Value>1</Population_Value></GroundCompany>\n"
             " <GroundCompany Name=\"UF_HeroA_Co\"><Company_Units>UF_HeroA</Company_Units><Population_Value>1</Population_Value></GroundCompany>\n"
             " <GroundCompany Name=\"UF_HeroB_Co\"><Company_Units>UF_HeroB</Company_Units><Population_Value>1</Population_Value></GroundCompany>\n");
    return t;
}

// the shipped Team container's locomotor: a launched squadron is adopted, so it joins the movement system at once
std::string space_types(std::string t) {
    const std::string team = "<Team Name=\"Team\">";
    t.insert(t.find(team) + team.size(), "<SpaceBehavior>TEAM_LOCOMOTOR</SpaceBehavior>");
    return t;
}

// a duel without damage: it runs until the test is done
std::shared_ptr<const tc::HeroClashData> duel() {
    auto data = std::make_shared<tc::HeroClashData>();
    tc::HeroClashEntry e;
    e.name = "UF_Duel";
    e.clash_type = tc::kClashMelee;
    e.clash_range = 5000.0f;
    e.combat_distance = 17.65f;
    e.damage_percentage = 0.0f;
    e.first_type = "UF_HeroA";
    e.second_type = "UF_HeroB";
    data->entries.push_back(e);
    return data;
}

enum Fact : size_t { kShareGroup, kPairGate, kClashPair, kContact, kSpeed, kAttackTarget, kMirror, kFactCount };
constexpr const char* kFactNames[kFactCount] = {"share group", "pair gate", "hero clash pair", "contact info", "speed", "attack target",
                                                "combat mirror"};

// Every unit's copy of each fact, one line per unit in id order; `set`: how many units have one that is not the default.
struct Facts {
    std::array<std::vector<std::string>, kFactCount> lines;
    std::array<uint32_t, kFactCount> set{};
    void add(Fact f, bool is_set, std::string line) {
        lines[f].push_back(std::move(line));
        set[f] += is_set ? 1u : 0u;
    }
};

template <class... T>
std::string join(const T&... v) {
    std::string out;
    const auto one = [&out](const auto& x) {
        if constexpr (std::is_same_v<std::decay_t<decltype(x)>, float>) out += std::to_string(std::bit_cast<uint32_t>(x)) + " ";  // bit-exact
        else out += std::to_string(x) + " ";
    };
    (one(v), ...);
    return out;
}

Facts read_facts(TacticalBattle& b, const TacticalMode& tm) {
    Facts out;
    const objects::ObjectStore& st = tm.primary();
    mv::MovementSystem& m = TA::movement(b);
    const tc::CombatSystem& c = b.combat();
    std::vector<objects::ObjectId> ids;
    for (const objects::ObjectHandle h : st.all_objects())
        if (st.alive(h)) ids.push_back(st.id(h));
    std::sort(ids.begin(), ids.end());
    for (const objects::ObjectId id : ids) {
        if (mv::ObjectId host = -1; m.has_unit(id)) {
            bool hidden = false;
            CHECK(m.pair_gate(id, host, hidden));
            out.add(kPairGate, host != -1 || hidden, join(id, host, hidden));
            mv::MovementSystem::CollisionInfo ci;
            CHECK(m.collision_info(id, ci));
            out.add(kContact, ci.attack_range > 0.0f,
                    join(id, ci.target, ci.target_pos.x, ci.target_pos.y, ci.attack_range, ci.target_radius, ci.short_range, ci.hero_clash));
            out.add(kSpeed, m.speed_factor(id) != 1.0f, join(id, m.speed_factor(id), m.speed_override(id), m.view(id).team_speed));
        }
        if (const mv::FighterSquad* s = m.fighter_squad(id)) {
            const mv::FighterTarget& t = s->target;
            out.add(kAttackTarget, t.set(), join(id, t.id, t.hard_point, t.pos.x, t.pos.y, t.pos.z, t.radius, t.hidden));
        }
        if (c.has_unit(id)) {
            out.add(kShareGroup, c.share_group(id) != tc::kNoObject, join(id, c.share_group(id)));
            const tactical::Vec3 p = c.position(id), f = c.facing(id);
            out.add(kMirror, (c.flags(id) & tc::kUnitHostMirrorFlags) != 0, join(id, c.flags(id), p.x, p.y, p.z, f.x, f.y, f.z));
        }
    }
    for (const auto& [x, y] : c.hero_clashes()) out.add(kClashPair, true, join(x, y));
    return out;
}

// One campaign session whose battle is at S10_B. `launch`: the attack is launched (a session that loads a save does not).
struct Session {
    jobs::JobSystem js{jobs::JobSystemConfig{0}};
    std::unique_ptr<SimHost> host;
    galactic::GalacticSim* gs = nullptr;
    std::unique_ptr<CampaignBattles> battles;
    bool invaded;

    Session(const Data& d, bool land, bool launch) : invaded(!land || !launch) {
        SimConfig cfg;
        cfg.seed = 2026;
        cfg.players = 4;
        host = std::make_unique<SimHost>(d.types, js, cfg);
        galactic::GalacticSetup setup = make_setup(d, land);
        if (land) {
            setup.forces.push_back({0, 1, type_of(d, "S10_Walker_Co")});
            setup.forces.push_back({0, 1, type_of(d, "UF_HeroA_Co")});
            setup.forces.push_back({0, 1, type_of(d, "UF_Jet_Co")});
            setup.forces.insert(setup.forces.begin(), {1, 2, type_of(d, "UF_HeroB_Co")});
        } else {
            setup.forces.push_back({0, 1, type_of(d, "S10_TIE_Squadron")});
            setup.forces.push_back({0, 1, type_of(d, "S10_Carrier")});
        }
        gs = host->start_galactic(d.rules, setup);
        CampaignBattleOptions opt;
        opt.conflict.human_choice = galactic::BattleChoice::Fight;
        opt.battle.max_frames = 6000;
        opt.battle.skip_human_units = true;  // player 0's units are left to the test's orders
        if (land) opt.hero_clash = duel();
        battles = std::make_unique<CampaignBattles>(*host, d.crules, *d.catalog,
                                                    [land](const std::string& name, terrain::MapData& m) {
                                                        if (name != (land ? "S10_Land_B" : "S10_Space_B")) return false;
                                                        m = land ? land_map() : space_map();
                                                        return true;
                                                    },
                                                    opt);
        CHECK(gs != nullptr && battles->attach(nullptr));
        if (!gs || !launch) return;
        if (land) {
            std::vector<objects::ObjectHandle> up;
            for (const objects::ObjectHandle h : gs->planets()[2].surface)
                if (gs->store().owner(h) == 1) up.push_back(h);
            CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
        }
        const std::vector<uint32_t> fleets = gs->fleets_at(2, 1);
        CHECK(!fleets.empty() && gs->move_fleet(1, fleets[0], 1) == commands::RejectReason::None);
    }

    TacticalBattle& battle() const { return *battles->battle(); }
    TacticalMode& mode() const { return *host->tactical(); }
    const objects::ObjectStore& store() const { return mode().primary(); }
    SimRng& rng() const { return host->random().synced(); }

    // one tick; false: no battle runs
    bool tick() {
        host->tick_once();
        if (!invaded && host->modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        return battles->battle() && host->tactical();
    }
    bool run_until(uint32_t max_ticks, const std::function<bool()>& done) {
        for (uint32_t i = 0; i < max_ticks; ++i)
            if (tick() && done()) return true;
        return false;
    }
    // `owner`'s live objects of `type`, ascending id
    std::vector<objects::ObjectId> units_of(uint32_t type, int32_t owner) const {
        std::vector<objects::ObjectId> out;
        for (const objects::ObjectHandle h : store().all_objects())
            if (store().alive(h) && store().owner(h) == owner && store().type(h) == static_cast<objects::TypeIndex>(type))
                out.push_back(store().id(h));
        std::sort(out.begin(), out.end());
        return out;
    }
};

void compare(const char* when, const char* step, const Facts& want, const Facts& got, size_t f) {
    CHECK(want.lines[f] == got.lines[f]);
    if (want.lines[f] == got.lines[f]) return;
    std::printf("    %s, %s: %s differs (%zu / %zu units, %u / %u set)\n", when, step, kFactNames[f], want.lines[f].size(), got.lines[f].size(),
                want.set[f], got.set[f]);
    for (size_t i = 0, shown = 0; i < std::min(want.lines[f].size(), got.lines[f].size()) && shown < 4; ++i)
        if (want.lines[f][i] != got.lines[f][i] && ++shown) std::printf("      running %s\n      loaded  %s\n", want.lines[f][i].c_str(), got.lines[f][i].c_str());
}

// Saves `a` as it stands, loads the save into a fresh session and compares the facts, then again after one tick of both.
// `expect`: the facts this state must have on some unit.
void check_load(const Data& d, bool land, Session& a, const char* when, std::initializer_list<Fact> expect) {
    SaveFile save;
    std::string why;
    LoadReport rep;
    Session f(d, land, false);
    const bool ok = a.host->save(save, &why) && f.host->load(save, &why, &rep) && f.battles->battle() && f.host->tactical();
    CHECK(ok);
    if (!ok) {
        std::printf("    %s: %s %s\n", when, why.c_str(), rep.text().c_str());
        return;
    }
    const Facts running = read_facts(a.battle(), a.mode()), loaded = read_facts(f.battle(), f.mode());
    std::printf("  %-28s", when);
    for (size_t k = 0; k < kFactCount; ++k) std::printf(" %s %u;", kFactNames[k], running.set[k]);
    std::printf("\n");
    for (const Fact e : expect) {
        CHECK(running.set[e] > 0);
        if (running.set[e] == 0) std::printf("    %s: no unit has a %s\n", when, kFactNames[e]);
    }
    for (size_t k = 0; k < kFactCount; ++k)
        if (k != kContact) compare(when, "after the load", running, loaded, k);
    CHECK(loaded.set[kContact] == 0);  // not saved, not derived: the next movement tick is its first reader
    CHECK(a.tick() && f.tick());
    const Facts running_next = read_facts(a.battle(), a.mode()), loaded_next = read_facts(f.battle(), f.mode());
    for (size_t k = 0; k < kFactCount; ++k) compare(when, "one tick later", running_next, loaded_next, k);
}

// A land battle with player 0's squad and garrison vehicle on the map and the duel running.
struct LandScene {
    Session s;
    objects::ObjectId walker = objects::kNoObjectId, team = objects::kNoObjectId;
    std::vector<objects::ObjectId> squad;

    explicit LandScene(const Data& d) : s(d, true, true) {
        const bool landed = s.run_until(12000, [&] { return !s.battle().combat().hero_clashes().empty(); });
        CHECK(landed);
        if (!landed) return;
        const std::vector<objects::ObjectId> walkers = s.units_of(type_of(d, "S10_Walker"), 0);
        squad = s.units_of(type_of(d, "S10_Trooper"), 0);
        CHECK(walkers.size() == 1 && squad.size() >= 2);
        if (walkers.size() != 1 || squad.size() < 2) {
            squad.clear();
            return;
        }
        walker = walkers[0];
        team = static_cast<objects::ObjectId>(s.battle().combat().team(squad[0]));
        CHECK(s.battle().movement().is_land_team_container(team));
    }
    ptrdiff_t inside() const {
        return std::count_if(squad.begin(), squad.end(), [&](objects::ObjectId id) { return s.battle().garrison_holder_of(id) == walker; });
    }
    // all but one member go inside; returns the one outside
    objects::ObjectId board_all_but_last() {
        const objects::ObjectId last = squad.back();
        for (const objects::ObjectId id : squad)
            if (id != last) CHECK(TA::board(s.battle(), s.mode(), walker, id));
        CHECK(inside() == std::ssize(squad) - 1 && !squad_hidden());
        return last;
    }
    bool squad_hidden() const {
        mv::ObjectId host = -1;
        bool hidden = false;
        return s.battle().movement().pair_gate(team, host, hidden) && hidden;
    }
};

void test_land_garrison(const Data& d) {
    LandScene l(d);
    if (l.squad.empty()) return;
    Session& a = l.s;
    // a list 5 modifier on the walker: a speed factor other than 1
    tc::ModifierSet* mods = TA::combat(a.battle()).unit_modifiers(l.walker);
    CHECK(mods != nullptr);
    if (mods) mods->set_by_source(tc::ModList::MaxSpeed, 0, 0.5f, tc::kPermanent, name_crc("UF_Speed"), 0);

    CHECK(a.battle().order_garrison(a.mode(), 0, l.squad, l.walker, a.rng()) == commands::RejectReason::None);
    for (int i = 0; i < 3; ++i) CHECK(a.tick());
    CHECK(l.inside() == 0);
    check_load(d, true, a, "land, walking to the host", {kPairGate, kClashPair, kContact, kSpeed, kMirror});

    CHECK(a.run_until(2000, [&] { return l.inside() == std::ssize(l.squad); }) && l.squad_hidden());
    check_load(d, true, a, "land, inside", {kPairGate, kClashPair, kSpeed});

    // out by an order between two ticks: the gates follow the garrison events at once (none is left)
    CHECK(a.battle().order_leave_garrison(a.mode(), 0, l.squad) == commands::RejectReason::None && l.inside() == 0 && !l.squad_hidden());
    check_load(d, true, a, "land, ordered out", {kClashPair, kSpeed});
}

// All but one member of the squad are inside; the last one dies in the combat tick, after the movement tick's gates.
void test_land_last_outside(const Data& d) {
    LandScene l(d);
    if (l.squad.empty()) return;
    Session& a = l.s;
    const objects::ObjectId last = l.board_all_but_last();
    tc::DamageRequest fire;  // it burns to death within 30 combat ticks
    fire.victim = last;
    fire.amount = 1.0f;
    fire.kind = tc::kKindFire;
    TA::combat(a.battle()).take_damage(fire, a.battle().frame());
    CHECK(a.run_until(40, [&] { return !a.battle().combat().alive(last); }) && l.squad_hidden());
    check_load(d, true, a, "land, the last outside died", {kPairGate, kClashPair});
}

// The same, but a script kills or despawns the last one between two ticks: the squad is hidden at once.
void test_land_script_removal(const Data& d, bool despawn) {
    LandScene l(d);
    if (l.squad.empty()) return;
    Session& a = l.s;
    const objects::ObjectId last = l.board_all_but_last();
    if (despawn) CHECK(a.battle().script_despawn(a.mode(), a.store().find(last)));
    else CHECK(a.battle().script_damage(a.mode(), last, 1.0e9f, false));
    CHECK(!a.battle().combat().alive(last) && l.squad_hidden());
    check_load(d, true, a, despawn ? "land, the last one despawned" : "land, the last one killed", {kPairGate, kClashPair});
}

// FactMoment::TickEndSwaps: a jetpack trooper with a queued move swaps back to its walk after the combat tick (a script's
// movement lock callback does it, called when the queues advance). The weapons and signal 0x29 follow in the same tick.
void test_land_late_swap(const Data& d) {
    LandScene l(d);
    if (l.squad.empty()) return;
    Session& a = l.s;
    const std::vector<objects::ObjectId> jets = a.units_of(type_of(d, "UF_Jet"), 0);
    CHECK(jets.size() == 1);
    if (jets.size() != 1) return;
    const objects::ObjectId jet = jets[0];
    mv::MovementSystem& m = TA::movement(a.battle());
    tc::CombatSystem& c = TA::combat(a.battle());
    const Vec3 at = a.store().position(a.store().find(jet));
    const auto move = [&](float dx, bool queued) {
        CHECK(a.battle().order_move(a.mode(), 0, {&jet, 1}, at.x + dx, at.y, a.rng(), mv::kNoFacing, false, queued, 0, true) ==
              commands::RejectReason::None);
    };
    move(200.0f, false);
    move(300.0f, true);
    CHECK(a.run_until(60, [&] { return m.view(jet).airborne; }) && (c.flags(jet) & tc::kUnitWeaponsSuspended) != 0);
    // the combat tick's mirror sets the flag again, so the callback knows it is past it
    c.set_flag(jet, tc::kUnitWeaponsSuspended, false);
    bool swapped = false;
    const int key = 0;
    a.battle().set_script_movement_lock(&key, [&](objects::ObjectId id) {
        if (id == jet && !swapped && (c.flags(jet) & tc::kUnitWeaponsSuspended) != 0) swapped = m.use_secondary_locomotor(jet, false);
        return false;
    });
    CHECK(a.tick());
    a.battle().set_script_movement_lock(&key, {});
    const auto finished = a.battle().records().ability_finished_events();
    CHECK(swapped && !m.view(jet).secondary_locomotor);
    CHECK((c.flags(jet) & tc::kUnitWeaponsSuspended) == 0 && std::count(finished.begin(), finished.end(), jet) == 1);
}

// FactMoment::TickStart: the share groups are there before the movement tick, whatever the last tick left. The script
// control callback is asked first with the speeds.
void check_tick_start_groups(Session& a, std::span<const objects::ObjectId> fighters) {
    tc::CombatSystem& c = TA::combat(a.battle());
    const tc::ObjectId squad = c.share_group(fighters[0]);
    CHECK(squad != tc::kNoObject);
    for (const objects::ObjectId id : fighters) c.set_share_group(id, tc::kNoObject);
    std::vector<tc::ObjectId> first;
    const int key = 0;
    a.battle().set_script_unit_control(&key, [&](objects::ObjectId) {
        if (first.empty())
            for (const objects::ObjectId id : fighters) first.push_back(c.share_group(id));
        return TacticalBattle::ScriptUnitControl{};
    });
    CHECK(a.tick());
    a.battle().set_script_unit_control(&key, {});
    CHECK(first == std::vector<tc::ObjectId>(fighters.size(), squad));
}

void test_space(const Data& d) {
    Session a(d, false, true);
    std::vector<objects::ObjectId> fighters;
    const auto count = [&] {
        fighters = a.units_of(type_of(d, "S10_TIE"), 0);
        return fighters.size();
    };
    CHECK(a.run_until(6000, [&] { return count() == 6; }));  // the tick the carrier launches its squadron
    if (fighters.size() != 6) return;
    for (const objects::ObjectId id : fighters) CHECK(a.battle().combat().share_group(id) != tc::kNoObject);
    check_load(d, false, a, "space, a launch", {kShareGroup});

    const std::vector<objects::ObjectId> ships = a.units_of(type_of(d, "S10_Frigate"), 1);
    fighters.resize(3);  // the squadron that came with the fleet
    CHECK(!ships.empty());
    if (ships.empty()) return;
    check_tick_start_groups(a, fighters);
    CHECK(a.battle().order_attack(a.mode(), 0, fighters, ships[0], a.rng()) == commands::RejectReason::None);
    for (int i = 0; i < 5; ++i) CHECK(a.tick());
    check_load(d, false, a, "space, a squadron attacks", {kShareGroup, kAttackTarget, kMirror});
}

}  // namespace

ALAMO_TEST_MAIN("alamo_sim_unit_facts_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_temp_prefix = "alamo_sim_unit_facts_tests_land";
    const std::unique_ptr<Data> land = make_data({.squad_garrison = true}, {.types = land_types});
    test_land_garrison(*land);
    test_land_last_outside(*land);
    test_land_script_removal(*land, false);
    test_land_script_removal(*land, true);
    test_land_late_swap(*land);
    g_temp_prefix = "alamo_sim_unit_facts_tests_space";
    test_space(*make_data({.fighters = true}, {.types = space_types}));
    if (g_fail) {
        std::printf("alamo_sim_unit_facts_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_sim_unit_facts_tests: OK\n");
    return 0;
}
