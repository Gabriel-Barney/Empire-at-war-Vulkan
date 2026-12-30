// The campaign's missions (alamo/sim/campaign_missions.hpp) on a galaxy and its conflict manager, with no tactical battle: when
// a linked record starts, waits or is refused, the banner's pause, what a corruption mission costs and pays, the story's
// links and landings, and the saved bytes.
#include <optional>
#include <string>
#include <vector>

#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/campaign_missions.hpp"
#include "alamo/sim/story_session.hpp"
#include "alamo/test/galaxy_setup_builder.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
using galactic::ConflictKind;
using galactic::LinkedResolution;
using sim::CampaignMissions;
using Start = CampaignMissions::CorruptionStart;
using Speech = CampaignMissions::CorruptionSpeechNote::Kind;

namespace {

enum TypeId : uint32_t { tPlanetA, tPlanetB, tPlanetC, tFrigate, tInfantry, tTypeCount };
enum Row : PlanetIndex { rA = 0, rB = 1, rC = 2 };
enum PlayerId : int32_t { pEmpire = 0, pUnder = 1, pNeutral = 2 };
constexpr int8_t kPiracy = 1, kMission = 2, kSpaceMission = 3;

galactic::GalacticRules make_rules() {
    galactic::GalacticRules r;
    for (const char* name : {"Empire", "Underworld"}) {
        galactic::FactionRules f;
        f.name = name;
        f.can_control_planets = f.is_playable = true;
        r.factions.push_back(f);
    }
    galactic::FactionRules neutral;
    neutral.name = "Neutral";
    neutral.is_neutral = true;
    r.factions.push_back(neutral);
    r.types.resize(tTypeCount);
    const char* names[] = {"Planet_A", "Planet_B", "Planet_C"};
    for (uint32_t i = 0; i < 3; ++i) {
        r.types[i].name = names[i];
        r.types[i].kind = galactic::UnitKind::Planet;
    }
    const auto unit = [&r](uint32_t id, const char* name, galactic::UnitKind kind) {
        r.types[id].name = name;
        r.types[id].kind = kind;
        r.types[id].ai_combat_power = 100.0f;
        r.types[id].hyperspace = true;
        r.types[id].hyperspace_speed = 1.5f;
    };
    unit(tFrigate, "Frigate", galactic::UnitKind::SpaceUnit);
    unit(tInfantry, "Infantry", galactic::UnitKind::GroundUnit);
    r.special.types.resize(tTypeCount);
    galactic::CorruptionChoiceDef piracy;  // no mission: applied at once
    piracy.type = kPiracy;
    galactic::CorruptionChoiceDef mission;
    mission.type = kMission;
    mission.credit_cost = 500.0f;
    mission.credit_cost_rounded = 500;
    mission.tactical = true;
    mission.tactical_map = "Mission_Land";
    mission.tactical_plots = "Mission_Plots.xml";
    galactic::CorruptionChoiceDef space = mission;
    space.type = kSpaceMission;
    space.tactical_space = true;
    space.tactical_map = "Mission_Space";
    r.special.types[tPlanetB].corruption = {piracy, mission, space};
    return r;
}

galactic::ConflictRules make_conflict_rules() {
    galactic::ConflictRules c;
    c.types.resize(tTypeCount);
    for (const uint32_t p : {tPlanetA, tPlanetB, tPlanetC}) c.types[p].terrain = 0;
    c.factions.resize(3);
    return c;
}

enum class Orbit { Quiet, Contested, ThirdParty };  // frigates in B's orbit: none, the Empire's and the Underworld's, or
                                                    // the Underworld's and the neutral player's with a human (local) Empire

// The Empire (AI) holds A and B; the Underworld (human, so the local player) holds C.
struct World {
    galactic::GalacticRules rules = make_rules();
    galactic::ConflictRules crules = make_conflict_rules();
    objects::GameObjectTypes types;
    objects::IdCounter ids;
    objects::ObjectStore store{objects::ModeKind::Galactic, objects::StoreKind::Primary, types, &ids};
    SimRng rng{0x5150u};
    galactic::GalacticSim sim{rules, store, rng};
    galactic::ConflictManager cm{sim, crules, rng};
    std::vector<std::string> log;
    bool battle_busy = false;
    bool map_loads = true;
    std::vector<galactic::BattleRequest> started;
    CampaignMissions missions{sim, cm, crules, log, [this] { return battle_busy; }};

    explicit World(Orbit orbit = Orbit::Quiet) {
        galactic::GalacticSetup s;
        alamo::test::GalaxySetupBuilder galaxy(s, "Missions");
        galaxy.planet("A", {0, 0, 0});
        galaxy.planet("B", {60, 0, 0});
        galaxy.planet("C", {120, 0, 0});
        galaxy.route("A_B", rA, rB);
        galaxy.route("B_C", rB, rC);
        s.planet_type = {tPlanetA, tPlanetB, tPlanetC};
        s.players.resize(3);
        for (uint32_t i = 0; i < 3; ++i) s.players[i].faction = i;
        const int32_t local = orbit == Orbit::ThirdParty ? pEmpire : pUnder;
        s.players[pEmpire].ai = local != pEmpire;
        s.players[pEmpire].human = local == pEmpire;
        s.players[pUnder].human = true;
        s.players[pEmpire].credits = s.players[pUnder].credits = 1000.0f;
        galaxy.forces(pEmpire, rA, {tInfantry});
        galaxy.forces(pEmpire, rB, {tInfantry, tInfantry});
        galaxy.forces(pUnder, rC, {tInfantry, tInfantry, tFrigate});
        if (orbit != Orbit::Quiet)
            for (const int32_t p : {orbit == Orbit::ThirdParty ? pNeutral : pEmpire, pUnder}) galaxy.forces(p, rB, {tFrigate});
        std::vector<std::string> diag;
        CHECK(sim.start(s, &diag));
        CHECK(sim.local_player() == local && sim.planets()[rB].owner == pEmpire && sim.planets()[rC].owner == pUnder);
        cm.attach();
        cm.start_battle = [this](const galactic::BattleRequest& r) {  // the host: the flag clears whether the battle is fought or not
            sim.clear_linked_battle();
            if (!map_loads) return false;
            started.push_back(r);
            battle_busy = true;
            return true;
        };
    }
    std::vector<objects::ObjectHandle> surface(PlanetIndex planet, int32_t player) const {
        std::vector<objects::ObjectHandle> out;
        for (const objects::ObjectHandle h : sim.planets()[planet].surface)
            if (store.owner(h) == player) out.push_back(h);
        return out;
    }
    void service() { missions.service(std::nullopt); }
    void service(const std::vector<sim::StoryLinkedTactical>& links, const std::vector<sim::StoryTrigger>& triggers = {},
                 uint32_t triggers_dropped = 0) {
        missions.service(CampaignMissions::StoryFeed{links, triggers, triggers_dropped});
    }
    CampaignMissions::BattleEnd end(int32_t winner, bool story_applies = false) {
        const CampaignMissions::BattleEnd e = missions.battle_ended({.winner = winner, .story_applies = story_applies});
        galactic::BattleResult r;
        r.winner = winner;
        if (e.corruption) cm.finish_corruption_mission(r);
        else cm.finish_battle(r, e.resolution);
        battle_busy = false;
        return e;
    }
};

CampaignMissions::LinkedRecord land_record() {
    CampaignMissions::LinkedRecord r;
    r.planet = rB;
    r.attacker = pUnder;
    r.map = "Linked_Land";
    r.defender = "Empire";
    return r;
}

sim::StoryLinkedTactical link(std::vector<std::string> params) {
    sim::StoryLinkedTactical l;
    l.params = std::move(params);
    return l;
}

uint64_t digest(const CampaignMissions& m) {
    StateHasher h;
    m.hash(h);
    return h.digest();
}

void test_direct_corruption() {
    World w;
    CHECK(w.missions.start_corruption(rB, pUnder, kPiracy) == Start::Applied);
    CHECK(w.started.empty() && !w.missions.linked_record() && w.sim.credits(pUnder) == 1000.0f);
    CHECK(w.sim.corruption_transition_active(rB) && w.sim.corruptions_completed(pUnder, kPiracy) == 1);
    CHECK(w.missions.corruption_speech().size() == 1 && w.missions.corruption_speech()[0].kind == Speech::Success);

    World ai;  // an AI corrupter never takes the mission
    ai.rules.special.types[tPlanetC].corruption = ai.rules.special.types[tPlanetB].corruption;
    CHECK(ai.missions.start_corruption(rC, pEmpire, kMission) == Start::Applied);
    CHECK(ai.started.empty() && ai.sim.credits(pEmpire) == 500.0f && ai.sim.corruptions_completed(pEmpire, kMission) == 1);
}

void test_corruption_refusals() {
    World w;
    CHECK(w.missions.start_corruption(7, pUnder, kPiracy) == Start::Refused);   // no such planet
    CHECK(w.missions.start_corruption(rB, 9, kPiracy) == Start::Refused);       // no such player
    CHECK(w.missions.start_corruption(rB, pEmpire, kPiracy) == Start::Refused);  // its own planet
    CHECK(w.missions.start_corruption(rB, pUnder, 5) == Start::Refused);        // no such option
    w.sim.add_credits(pUnder, -600.0f, false);
    CHECK(w.missions.start_corruption(rB, pUnder, kMission) == Start::Refused && w.sim.credits(pUnder) == 400.0f);
    w.sim.add_credits(pUnder, 600.0f, false);
    w.battle_busy = true;
    CHECK(w.missions.queue_linked(land_record()));
    CHECK(w.missions.start_corruption(rB, pUnder, kMission) == Start::Refused && w.sim.credits(pUnder) == 1000.0f);  // a record waits
    CHECK(w.log.empty() && w.started.empty() && w.missions.corruption_speech().empty());

    World lost;  // the map does not load: refunded, and nothing stays behind
    lost.map_loads = false;
    CHECK(lost.missions.start_corruption(rB, pUnder, kMission) == Start::Refused && lost.sim.credits(pUnder) == 1000.0f);
    CHECK(!lost.missions.linked_record() && !lost.sim.linked_battle_pending() && lost.cm.land_queue().empty());
    CHECK((lost.log == std::vector<std::string>{"corruption: mission land refused", "corruption: type 2 mission on Mission_Land refused"}));
}

// A won mission without a story corrupts the planet; with one the story session has done it. A lost one does nothing.
void test_corruption_mission() {
    struct Case {
        int8_t type;
        int32_t winner;
        bool story;
    };
    for (const Case c : {Case{kMission, pUnder, false}, Case{kMission, pUnder, true}, Case{kSpaceMission, pEmpire, false}}) {
        World w;
        CHECK(w.missions.start_corruption(rB, pUnder, c.type) == Start::MissionQueued);
        CHECK(w.started.size() == 1 && w.sim.credits(pUnder) == 500.0f && !w.missions.linked_record());
        if (w.started.empty()) continue;
        const galactic::BattleRequest& r = w.started[0];
        CHECK(r.linked && !r.sandbox && r.info.planet == rB && r.info.attacker == pUnder && r.info.defender == pEmpire);
        CHECK(r.info.kind == (c.type == kMission ? ConflictKind::Land : ConflictKind::Space));
        CHECK(r.map == (c.type == kMission ? "Mission_Land" : "Mission_Space"));
        for (const galactic::BattleForces& f : r.forces) CHECK(f.start.empty() && f.reserve.empty());
        CHECK(!w.missions.running_corruption());
        w.missions.battle_started(r.info);
        const CampaignMissions::CorruptionMission* m = w.missions.running_corruption();
        CHECK(m && m->player == pUnder && m->type == c.type && m->plots == "Mission_Plots.xml");
        const CampaignMissions::BattleEnd e = w.end(c.winner, c.story);
        const bool won = c.winner == pUnder;
        CHECK(e.corruption && e.resolution == LinkedResolution::None && !w.missions.running_corruption());
        CHECK(w.sim.corruptions_completed(pUnder, c.type) == (won ? 1 : 0));
        CHECK(w.sim.corruption_transition_active(rB) == (won && !c.story));
        const auto speech = w.missions.corruption_speech();
        CHECK(speech.size() == 2 && speech[0].kind == Speech::Commencing && speech[1].kind == (won ? Speech::Success : Speech::Failure));
        CHECK(w.log.back() == (won ? "corruption: mission won" : "corruption: mission lost"));
    }
}

// The next battle is another one's: the mission is not running, and it is forgotten once its conflict has left the queues.
void test_dropped_mission() {
    World w;
    CHECK(w.missions.start_corruption(rB, pUnder, kMission) == Start::MissionQueued);
    galactic::ConflictInfo other;
    other.kind = ConflictKind::Space;
    other.planet = rB;
    other.attacker = pUnder;
    w.missions.battle_started(other);
    CHECK(!w.missions.running_corruption());
    w.service();  // busy: nothing is forgotten
    CHECK(w.log.back() == "corruption: type 2 mission on Mission_Land queued");
    w.battle_busy = false;
    w.service();  // its conflict is still in the queue
    CHECK(w.log.back() == "corruption: type 2 mission on Mission_Land queued");
    w.cm.finish_corruption_mission({});
    w.service();
    CHECK(w.log.back() == "corruption: mission for type 2 dropped (no battle)");
    const size_t lines = w.log.size();
    w.service();
    CHECK(w.log.size() == lines);
}

void test_corruption_command() {
    World w;
    const auto id = [&w](objects::ObjectHandle h) { return static_cast<uint32_t>(w.store.id(h)); };
    const objects::ObjectHandle defiler = w.surface(rC, pUnder)[0];
    const uint32_t planet = id(w.sim.planets()[rB].object);
    const auto run = [&w](const commands::EventData& ev) { return w.missions.corruption_command(pUnder, ev); };
    CHECK(run(commands::EventData(commands::EventType::ResumeGame)) == commands::RejectReason::Unhandled);
    CHECK(run(sim::corruption_command(id(w.surface(rB, pEmpire)[0]), planet, kPiracy)) == commands::RejectReason::InvalidUnit);
    CHECK(run(sim::corruption_command(id(defiler), 0x7FFFFFF0u, kPiracy)) == commands::RejectReason::InvalidTarget);
    CHECK(run(sim::corruption_command(id(defiler), planet, 5)) == commands::RejectReason::NotAllowed);
    CHECK(w.missions.last_corruption_start() == Start::Refused && w.store.alive(defiler));
    CHECK(run(sim::corruption_command(id(defiler), planet, kMission)) == commands::RejectReason::None);
    CHECK(w.missions.last_corruption_start() == Start::MissionQueued && !w.store.alive(defiler));  // it departs
}

void test_banner() {
    World w;
    int asked = 0;
    w.cm.decide = [&asked](const galactic::ConflictInfo& c) {
        ++asked;
        CHECK(c.planet == rB && c.attacker == pUnder && c.defender == pEmpire && c.map == "Linked_Land");
        return galactic::BattleChoice::Pending;
    };
    CHECK(!w.missions.linked_begin());
    CHECK(w.missions.queue_linked(land_record()) && !w.missions.queue_linked(land_record()));
    CHECK(w.sim.linked_battle_pending());
    for (int i = 0; i < 3; ++i) w.service();
    CHECK(asked == 1 && w.missions.linked_banner_up() && w.sim.pause_count() == 1 && w.started.empty());
    CHECK(w.missions.linked_begin() && !w.missions.linked_begin());
    CHECK(w.sim.pause_count() == 0 && w.missions.linked_record() && w.started.empty());
    w.service();
    CHECK(asked == 1 && w.started.size() == 1 && !w.missions.linked_record());
    CHECK((w.log == std::vector<std::string>{"linked battle land banner", "linked battle land started"}));

    World host;  // a host with its own pause counter gets both levels
    std::vector<bool> levels;
    host.cm.pause = [&levels](bool raise) { levels.push_back(raise); };
    host.cm.decide = [](const galactic::ConflictInfo&) { return galactic::BattleChoice::Pending; };
    CHECK(host.missions.queue_linked(land_record()));
    host.service();
    CHECK(host.missions.linked_begin() && levels == std::vector<bool>({true, false}) && host.sim.pause_count() == 0);
}

void test_linked_record() {
    World w;
    const auto refused = [&w](auto change) {
        CampaignMissions::LinkedRecord r = land_record();
        change(r);
        return !w.missions.queue_linked(r) && !w.missions.linked_record() && !w.sim.linked_battle_pending();
    };
    CHECK(refused([](auto& r) { r.planet = 7; }) && refused([](auto& r) { r.attacker = -1; }) && refused([](auto& r) { r.map.clear(); }));
    CHECK(refused([](auto& r) { r.defender.clear(); }) && refused([](auto& r) { r.kind = static_cast<ConflictKind>(0); }));

    // The last human invasion's units go into the land battle; an AI's never do.
    const std::vector<objects::ObjectHandle> mine = w.surface(rC, pUnder);
    w.missions.invaded(pUnder, mine);
    w.missions.invaded(pEmpire, w.surface(rB, pEmpire));
    CampaignMissions::LinkedRecord r = land_record();
    r.arrival = 2;
    r.presentation_a = true;
    r.resolution = LinkedResolution::RetreatAi;
    w.battle_busy = true;
    CHECK(w.missions.queue_linked(r));
    w.service();
    CHECK(w.missions.linked_record() && w.started.empty());  // a battle runs: it waits
    w.battle_busy = false;
    w.service();
    CHECK(w.started.size() == 1 && w.started[0].info.units == mine);
    const CampaignMissions::LinkedPresentation& p = w.missions.linked_presentation();
    CHECK(p.arrival == 2 && p.arrival_cinematic && p.hyperspace_hold && p.presentation_a && p.letterbox && !p.presentation_b);
    CHECK(w.missions.linked_resolution() == LinkedResolution::RetreatAi && !p.last_battle_skipped_dialog);
    w.missions.resume_hyperspace_in();
    CHECK(!p.hyperspace_hold);

    // A battle without a conflict takes the resolution but leaves the dialog skip to the linked battle's end.
    CampaignMissions direct = w.missions;
    direct.battle_ended({.winner = pUnder, .direct = true});
    CHECK(direct.linked_resolution() == LinkedResolution::None && direct.linked_presentation().skip_battle_dialog);
    const CampaignMissions::BattleEnd e = w.end(pUnder);
    CHECK(!e.corruption && e.resolution == LinkedResolution::RetreatAi && w.missions.linked_resolution() == LinkedResolution::None);
    CHECK(p.last_battle_skipped_dialog && !p.skip_battle_dialog);
    w.missions.battle_ended({.winner = pUnder});
    CHECK(!p.last_battle_skipped_dialog);
}

// The normal conflict of the local player blocks the galaxy while a record waits; a mission's own conflict never does.
void test_story_block() {
    World w(Orbit::Contested);
    w.crules.queue_tactical_battles = true;
    w.cm.decide = [](const galactic::ConflictInfo&) { return galactic::BattleChoice::Pending; };
    CHECK(w.cm.initiate_space_conflict(rB, pUnder));
    CHECK(w.missions.in_queued_conflict(pUnder) && w.missions.in_queued_conflict(pEmpire) && !w.missions.holds_conflicts());
    for (int i = 0; i < 5 && !w.cm.vote_open(); ++i) w.cm.on_service_tail();
    CHECK(w.cm.vote_open());
    CHECK(w.missions.queue_linked(land_record()) && w.missions.holds_conflicts());
    w.service();
    CHECK(w.missions.linked_record() && !w.missions.linked_banner_up() && w.started.empty());  // the open vote goes first

    World m;
    CHECK(m.missions.start_corruption(rB, pUnder, kMission) == Start::MissionQueued && m.cm.land_queue().size() == 1);
    CHECK(m.cm.in_queued_conflict(pUnder) && !m.missions.in_queued_conflict(pUnder) && !m.missions.in_queued_conflict(pEmpire));
    CHECK(m.sim.queue_linked_battle() && m.sim.story_block() && !m.missions.holds_conflicts());
}

// Another conflict is decided: a record waits for it, but under the story block (the local player is in it) it gives way to the
// record and is decided again after the record's battle.
void test_active_conflict() {
    for (const Orbit orbit : {Orbit::ThirdParty, Orbit::Contested}) {
        const bool blocked = orbit == Orbit::Contested;
        World w(orbit);
        int asked = 0;
        w.cm.decide = [&asked](const galactic::ConflictInfo&) {
            ++asked;
            return galactic::BattleChoice::Pending;
        };
        CHECK(w.cm.initiate_space_conflict(rB, pUnder, blocked ? pEmpire : pNeutral));
        w.cm.on_service_tail();
        CHECK(asked == 1 && w.cm.vote_open() && w.sim.pause_count() == 1);
        CampaignMissions::LinkedRecord r = land_record();
        r.banner = false;
        CHECK(w.missions.queue_linked(r) && w.sim.story_block() == blocked);
        w.service();
        CHECK(w.missions.linked_record() && w.started.empty() && w.cm.vote_open());  // an open vote never gives way

        w.cm.choose(galactic::BattleChoice::Fight);
        CHECK(!w.cm.vote_open() && w.cm.state() == galactic::ConflictState::Vote);
        w.service();
        CHECK((w.missions.linked_record() == nullptr) == blocked);
        if (!blocked) {
            CHECK(w.started.empty() && w.sim.pause_count() == 1);
            w.cm.on_service_tail();
            CHECK(asked == 1 && w.started.size() == 1 && !w.started[0].linked);  // the conflict goes on; the record still waits
            CHECK(w.missions.linked_record());
            continue;
        }
        CHECK(w.started.size() == 1 && w.started[0].linked && w.started[0].map == "Linked_Land" && w.sim.pause_count() == 0);
        CHECK(w.cm.space_queue().size() == 1);
        w.end(pEmpire);
        w.cm.on_service_tail();
        CHECK(asked == 2 && w.cm.vote_open());
    }
}

// The flag of a record whose battle never came is released, but not while a conflict is queued.
void test_flag_release() {
    World w;
    CHECK(w.cm.land_invade(rB, w.surface(rC, pUnder), pUnder));
    CHECK(w.sim.queue_linked_battle());
    w.service();
    CHECK(w.sim.linked_battle_pending());
    World idle;
    CHECK(idle.sim.queue_linked_battle());
    idle.service();
    CHECK(!idle.sim.linked_battle_pending());
}

void test_story_links() {
    World w;
    std::vector<sim::StoryLinkedTactical> links = {
        link({"B", "GROUND", "Underworld", "", "Empire"}),        // a missing parameter: silently nothing
        link({"B", "EITHER", "Underworld", "Map_1", "Empire"}),
        link({"Nowhere", "SPACE", "Underworld", "Map_1", "Empire"}),
        link({"planet_b", "space", "Underworld", " Map_1 ", "Empire", "frigate", "Plots.xml", "1", "0", "", "YES", "SOMETHING"}),
        link({"B", "LAND", "Underworld", "Map_2", "Empire", "", "", "", "", "", "", "RETREAT_PLAYER", "0", "0"}),
    };
    w.service(links);
    CHECK((w.log == std::vector<std::string>{"story: LINK_TACTICAL B not started (planet / mode / attacker invalid)",
                                             "story: LINK_TACTICAL Nowhere not started (planet / mode / attacker invalid)",
                                             "story: LINK_TACTICAL planet_b: Unknown resolution SOMETHING",
                                             "story: LINK_TACTICAL planet_b space sandbox started"}));
    CHECK(w.started.size() == 1 && w.started[0].map == "Map_1" && w.started[0].sandbox && w.started[0].info.kind == ConflictKind::Space);
    CHECK(w.missions.linked_presentation().arrival == 0 && w.missions.linked_presentation().presentation_b);
    CHECK(w.missions.linked_resolution() == LinkedResolution::DestroyAi);
    w.service(links);  // the last link waits for the battle to end
    CHECK(w.started.size() == 1 && !w.missions.linked_record());
    w.missions.battle_started(w.started[0].info);
    CHECK(!w.end(pEmpire).corruption);

    // The story's landings give the next land battle its units: the last `value` of the human's surface units.
    std::vector<sim::StoryTrigger> triggers(3);
    for (sim::StoryTrigger& t : triggers) {
        t.event.kind = galactic::GalacticEventKind::UnitsLanded;
        t.event.planet = rC;
        t.event.player = pUnder;
        t.event.value = 1;
    }
    triggers[1].event.kind = galactic::GalacticEventKind::FleetArrived;
    triggers[1].event.value = 2;
    triggers[2].event.player = pEmpire;
    triggers[2].event.planet = rB;
    w.service(links, triggers);
    CHECK(w.started.size() == 2 && w.started[1].map == "Map_2" && w.started[1].info.kind == ConflictKind::Land);
    CHECK(w.started[1].info.units == std::vector<objects::ObjectHandle>{w.surface(rC, pUnder).back()});
    CHECK(w.missions.linked_resolution() == LinkedResolution::RetreatPlayer);
}

// The three parts of the "battles" chunk, byte by byte. test_battles_story.cpp pins where they sit in it.
void test_saved_bytes() {
    World w;
    CHECK(w.missions.start_corruption(rB, pUnder, kMission) == Start::MissionQueued);
    w.missions.battle_started(w.started[0].info);
    const std::vector<objects::ObjectHandle> units = w.surface(rC, pUnder);
    w.missions.invaded(pUnder, units);
    CampaignMissions::LinkedRecord r = land_record();
    r.kind = ConflictKind::Space;
    r.forced_type = tFrigate;
    r.plots = "P.xml";
    r.sandbox = r.presentation_b = true;
    r.arrival = 2;
    r.resolution = LinkedResolution::RetreatPlayer;
    r.flagship_split = false;
    r.corruption_type = 4;
    CHECK(w.missions.queue_linked(r));
    std::vector<sim::StoryTrigger> triggers(3);
    w.service({}, triggers);
    CHECK(w.missions.linked_record());

    ByteWriter last, corruption, linked;
    last.u8(0);
    corruption.u32(0);
    corruption.u32(rB).i32(pUnder).u8(kMission).u8(1).str("Mission_Plots.xml").boolean(true).u64(0);
    linked.boolean(true).boolean(false).str("").u8(0).u32(static_cast<uint32_t>(units.size()));
    for (const objects::ObjectHandle h : units) linked.u64(h.value);
    linked.u64(3).u8(2).u32(rB).i32(pUnder).str("Linked_Land").str("Empire").u32(tFrigate).str("P.xml").boolean(true).i32(2);
    linked.boolean(false).boolean(true).u8(1).boolean(true).boolean(false).boolean(false).u8(4);
    linked.i32(1).boolean(true).boolean(false).boolean(false).boolean(false).boolean(false).boolean(true).boolean(false);

    ByteWriter a, b, c;
    w.missions.write_last_corruption(a);
    w.missions.write_corruption(b);
    w.missions.write_linked(c);
    CHECK(a.bytes() == last.bytes() && b.bytes() == corruption.bytes() && c.bytes() == linked.bytes());

    World loaded;
    ByteReader ra(a.bytes()), rb(b.bytes()), rc(c.bytes());
    loaded.missions.read_last_corruption(ra);
    loaded.missions.read_corruption(rb);
    loaded.missions.read_linked(rc);
    CHECK(ra.ok() && ra.done() && rb.ok() && rb.done() && rc.ok() && rc.done());
    ByteWriter again;
    loaded.missions.write_last_corruption(again);
    loaded.missions.write_corruption(again);
    loaded.missions.write_linked(again);
    std::vector<uint8_t> all = a.bytes();
    all.insert(all.end(), b.bytes().begin(), b.bytes().end());
    all.insert(all.end(), c.bytes().begin(), c.bytes().end());
    CHECK(again.bytes() == all && digest(loaded.missions) == digest(w.missions));

    std::vector<uint8_t> bad = b.bytes();
    bad[4 + 4 + 4 + 1] = 0;  // the running mission's kind
    const std::vector<uint8_t> unknown_start{3};
    ByteReader rbad(bad), rlast(unknown_start);
    loaded.missions.read_corruption(rbad);
    loaded.missions.read_last_corruption(rlast);
    CHECK(!rbad.ok() && !rlast.ok());
}

// The per-tick CRC: nothing at the defaults, then the linked state; missions, units and the dialog flags stay out.
void test_crc() {
    World w;
    const uint64_t none = StateHasher().digest();
    CHECK(digest(w.missions) == none);
    w.missions.invaded(pUnder, w.surface(rC, pUnder));
    CHECK(digest(w.missions) == none);
    CHECK(w.missions.queue_linked(land_record()));
    StateHasher h;
    h.u32(0x4C4B5444u);
    h.boolean(true);
    h.boolean(false);
    h.u8(0);
    h.i32(0);
    for (int i = 0; i < 5; ++i) h.boolean(false);
    h.u8(1);
    h.u32(rB);
    h.i32(pUnder);
    h.str("Linked_Land");
    h.str("Empire");
    h.u32(galactic::kNoIndex);
    h.str("");
    h.i32(1);
    h.u8(3);
    for (const bool f : {false, false, false, true, true, false}) h.boolean(f);
    h.i32(-1);
    CHECK(digest(w.missions) == h.digest());
}

// #2269: after >4096 triggers cause eviction in StorySession, CampaignMissions::take_landings still observes a
// subsequent human UnitsLanded trigger using triggers_dropped() and updates last_invade_.
void test_landings_after_trigger_eviction() {
    World w;
    w.sim.set_emit_events(true);
    GameRandom story_rng(0x5150u, 0x5151u);
    sim::StorySession story(w.sim, w.store, w.types, story_rng);
    story.service(0, 0.0);
    // Fill StorySession::triggers_ to its 4096-entry window and let CampaignMissions advance triggers_seen_ to 4096.
    const uint32_t pad = 4096u - story.trigger_total();
    for (uint32_t i = 0; i < pad; ++i) story.host_event(sim::StoryHostEvent::TacticalEnded, i);
    story.service(1, 0.0);
    CHECK(story.triggers().size() == 4096u && story.triggers_dropped() == 0u);
    w.service(story.linked_tactical(), story.triggers(), story.triggers_dropped());

    // Push past 4096 so StorySession evicts the oldest half (triggers_dropped() == 2048, triggers().size() < 4096).
    for (uint32_t i = 0; i < 10u; ++i) story.host_event(sim::StoryHostEvent::TacticalEnded, 4096u + i);
    story.service(2, 0.0);
    CHECK(story.triggers_dropped() == 2048u && story.triggers().size() == 2058u && story.trigger_total() == 4106u);
    w.service(story.linked_tactical(), story.triggers(), story.triggers_dropped());

    // Lift and re-land a human ground unit at rC so GalacticSim emits a real UnitsLanded into StorySession.
    const objects::ObjectHandle landed = w.surface(rC, pUnder).front();
    CHECK(w.sim.lift_into_new_fleet(pUnder, rC, std::span<const objects::ObjectHandle>(&landed, 1)) != galactic::kNoFleet);
    CHECK(w.sim.invade(pUnder, rC, std::span<const objects::ObjectHandle>(&landed, 1)) == commands::RejectReason::None);
    story.service(3, 0.0);
    CHECK(story.triggers_dropped() == 2048u && story.triggers().back().event.kind == galactic::GalacticEventKind::UnitsLanded);

    // Queue a linked land battle (no banner) and service missions: take_landings must read triggers[4106 - 2048].
    CampaignMissions::LinkedRecord r = land_record();
    r.banner = false;
    CHECK(w.missions.queue_linked(r));
    w.service(story.linked_tactical(), story.triggers(), story.triggers_dropped());
    CHECK(w.started.size() == 1 && w.started[0].info.kind == ConflictKind::Land);
    CHECK(w.started[0].info.units == std::vector<objects::ObjectHandle>{landed});
}

}  // namespace

ALAMO_TEST_MAIN("alamo_sim_campaign_missions_tests") {
    test_direct_corruption();
    test_corruption_refusals();
    test_corruption_mission();
    test_dropped_mission();
    test_corruption_command();
    test_banner();
    test_linked_record();
    test_story_block();
    test_active_conflict();
    test_flag_release();
    test_story_links();
    test_landings_after_trigger_eviction();
    test_saved_bytes();
    test_crc();
    return ::alamo::test::report("alamo_sim_campaign_missions_tests");
}
