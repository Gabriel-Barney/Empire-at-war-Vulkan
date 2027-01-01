// alamo_sim_battle_story_tests: S10 battle transitions, host side (legacy docs/re/BATTLE_TRANSITIONS.md): story battles (L1/S4 wave 2a), linked battles, story victory rewards, Invade() of scripted fleets, S4 story battles.
// Split out of test_battles.cpp; the fixture (synthetic data, maps, run_campaign) is battle_test_fixture.hpp.

#include <limits>

#include "battle_test_fixture.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/log.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/lua/bindings.hpp"
#include "alamo/lua/script_remaining.hpp"
#include "alamo/ai/tactical/group_order.hpp"
#include "alamo/lua/players.hpp"
#include "alamo/sim/battle_script_hooks.hpp"
#include "alamo/sim/campaign_missions.hpp"
#include "alamo/sim/story_session.hpp"
#include "alamo/ai/perception_equations.hpp"
#include "alamo/sim/battle_ai.hpp"
#include "alamo/sim/battle_sweep.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/test/runner.hpp"

namespace {

void test_raid_after_battle_host_teardown(const Data& d) {
    const fs::path x = d.root / "Data/XML";
    write_file(x / "Story_Plots_Raid.xml", "<Story_Mode_Plots><Active_Plot>Story_Raid.xml</Active_Plot></Story_Mode_Plots>");
    write_file(x / "Story_Raid.xml", R"(<Story>
        <Event Name="Arrival"><Event_Type>STORY_ENTER</Event_Type><Event_Param1>S10_B</Event_Param1></Event>
        <Event Name="Raid"><Event_Type>STORY_ENTER</Event_Type><Event_Param1>S10_B</Event_Param1><Event_Param7>1</Event_Param7></Event>
    </Story>)");
    DirectoryProvider files(path_to_utf8(d.root));
    // The Empire fleet at S10_B has one frigate and one corvette.
    auto rules = d.crules;
    rules.raid_limited_mask = rules.type(type_of(d, "S10_Frigate")).categories;
    rules.raid_free_mask = rules.type(type_of(d, "S10_Corvette")).categories;
    rules.raid_max_limited = 1;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    for (const bool detach : {false, true}) {
        SimHost host(d.types, js, SimConfig{});
        auto* gs = host.start_galactic(d.rules, make_setup(d, false));
        CHECK(gs);
        if (!gs) return;
        CHECK(host.start_story({.files = &files, .plot_sets = {{0, "Story_Plots_Raid.xml"}}}));
        if (!host.story()) return;
        auto battles = std::make_unique<CampaignBattles>(host, rules, *d.catalog, CampaignBattles::MapLoader{});
        CHECK(battles->attach());
        host.tick_once();  // install the story hooks
        if (detach) battles.reset();

        gs->post_event({.kind = galactic::GalacticEventKind::FleetArrived, .player = 0, .planet = 1, .value = galactic::kArriveFinal});
        // Only the story session can run after teardown. Host ticks also capture the battle CRCs.
        host.story()->service(host.frame(), StorySession::t9_seconds(host.galactic_mode()->frame()), true);
        const auto& log = host.story()->log();
        CHECK(std::ranges::any_of(log, [](const auto& e) { return e.event == "Arrival"; }));
        CHECK(std::ranges::any_of(log, [](const auto& e) { return e.event == "Raid"; }) == !detach);
    }
}

// L1/S4 wave 2a story hookup: a galactic plot whose STORY_SPACE_TACTICAL names tactical plots; CampaignBattles
// attaches them at the push (StorySession::begin_battle with the battle's bridge), feeds deaths, ends with
// VICTORY. The tactical script activates POWER_TO_WEAPONS through the battle's AbilitySystem (no command 43 is
// sent here, so every activation counted by the battle comes from Lua). Logs identical for 0 / 4 workers.
struct StoryRun {
    std::string log;
    std::vector<std::string> lua;
    uint32_t activations = 0;
    bool fog_on_seen = false, fog_off_seen = false;  // fog follow-up: the battle's FOW-active flag over the run
    // the Full bindings reading a hook that neither the galactic story's bridge nor the battle's script / AI hook
    // sets wire (taken once the battle runs); hooks_checked = the sets were seen.
    std::vector<std::string> unwired;
    bool hooks_checked = false;
    int32_t tactical_player = -1;  // the running battle's story plots: their player and file
    std::vector<TacticalPlots> tactical_plots;
    // the parent galaxy the story scripts see (Evaluate_In_Galactic_Context): its target planet in the battle (-2: none
    // seen), and whether it is still set once the battle has ended
    int32_t parent_target = -2;
    bool parent_after = false;
};
struct NoTokens final : ai::TokenResolver {
    bool resolve(const ai::EvalContext&, const ai::TokenRef&, double&) const override { return false; }
    bool implements(ai::Root, std::span<const ai::TokenId>, const ai::TokenTable&) const override { return false; }
};
enum class StoryBattleContext { NoResolver, Campaign, DirectMap };
StoryRun run_story_battle(const Data& d, const FileProvider& files, int32_t workers,
                          std::vector<StoryPlotSet> plot_sets = {{0, "Story_Plots_S10.xml"}},
                          StoryBattleContext context = StoryBattleContext::NoResolver) {
    StoryRun out;
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    cfg.story_crc = true;
    cfg.object_scripts = true;  // the object-script hooks of the battle bridge are wired too (no type has a script)
    SimHost host(d.types, js, cfg);
    host.set_object_script_files(&files);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, make_setup(d, false));
    CHECK(gs != nullptr);
    if (!gs) return out;
    StoryStart st;
    st.files = &files;  // a provider created after the story files were written
    st.plot_sets = std::move(plot_sets);
    std::vector<std::string> diag;
    CHECK(host.start_story(st, &diag));
    for (const auto& m : diag) std::printf("  story diag: %s\n", m.c_str());
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 6000;
    const NoTokens tokens;
    if (context != StoryBattleContext::NoResolver) {
        opt.tactical_ai = std::make_shared<TacticalAiSetup>();  // no AI definitions: nobody gives orders, the time limit ends it
        opt.galactic_resolver = [&tokens]() -> const ai::TokenResolver* { return &tokens; };
        opt.battle.max_frames = 300;
    }
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Space_B") return false;
                                m = space_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    if (context == StoryBattleContext::DirectMap) {
        galactic::BattleRequest request;
        request.info.kind = galactic::ConflictKind::Space;
        request.info.planet = 1;
        request.info.defender = 0;
        request.info.attacker = 1;
        request.info.map = request.map = "S10_Space_B";
        request.linked = true;
        request.plots_file = "Story_Plots_S10_Tac.xml";
        CHECK(battles.start_map_battle(std::move(request)));
    } else {
        const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
        CHECK(!uf.empty());
        if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    }
    for (uint64_t t = 0; t < 2500; ++t) {
        host.tick_once();
        if (host.story()) {
            const lua::TacticalGalacticContext* parent = host.story()->player_world()->tactical_galactic();
            if (battles.battle()) {
                out.tactical_player = host.story()->tactical_player();
                out.tactical_plots = {host.story()->tactical_plots().begin(), host.story()->tactical_plots().end()};
                if (parent) out.parent_target = parent->target;
            }
            out.parent_after = parent != nullptr;
        }
        if (battles.battle()) out.activations = battles.battle()->stats().activations;
        if (battles.battle() && !out.hooks_checked && host.story() && host.story()->tactical_model() && battles.battle()->frame() > 30) {
            lua::BridgeHookSets sets = battles.script_hook_sets();
            sets.objects.push_back(host.story()->object_bridge());
            out.unwired = lua::unwired_full_binding_hooks(sets);
            out.hooks_checked = true;
        }
        if (battles.battle())
            if (const tactical::fog::FogOfWar* f = battles.battle()->fog()) {
                out.fog_on_seen = out.fog_on_seen || f->fow_active();
                out.fog_off_seen = out.fog_off_seen || !f->fow_active();
            }
    }
    if (host.story()) {
        out.log = host.story()->log_text("S10 story battle");
        out.lua = host.story()->lua_messages();
    }
    return out;
}

// mcx6 t03 (legacy docs/re/STORY.md §5 "Battle composition", mcx6 Q14): an AUTO-RESOLVED space conflict at S10_B. Its decide
// state records the orbit's Ship_Class lists (ConflictManager::on_space_decide -> StorySession::record_battle_composition)
// before the auto-resolve: the Empire's (local player) frigate + corvette, the Underworld fleet's units. The fixture's types
// have no Ship_Class, so every entry is -1. The Empire plot's WIN/LOSE_BATTLES with FRIENDLY_ONLY_CONTAINS CLASS_FIGHTER
// then never count (a -1 entry is never listed), while the plain SPACE ones do; with the old empty sides an ONLY test
// passed. The lists survive a save / load of the session (version 7).
struct CompositionRun {
    std::string log;
    std::vector<int32_t> local, other;
    size_t empire_units = 0, under_units = 0;
    uint32_t fought = 0;
    bool reloaded = false;
};
CompositionRun run_story_composition(const Data& d, const FileProvider& files, int32_t workers) {
    CompositionRun out;
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    cfg.story_crc = true;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, make_setup(d, false));
    CHECK(gs != nullptr);
    if (!gs) return out;
    StoryStart st;
    st.files = &files;
    st.plot_sets = {{0, "Story_Plots_Comp.xml"}};
    CHECK(host.start_story(st));
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::AutoResolve;
    CampaignBattles battles(host, d.crules, *d.catalog, [](const std::string&, terrain::MapData&) { return false; }, opt);
    CHECK(battles.attach());
    for (const uint32_t f : gs->fleets_at(1, 0)) out.empire_units += gs->fleets()[f].contents.size();
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    CHECK(!uf.empty());
    if (!uf.empty()) {
        out.under_units = gs->fleets()[uf[0]].contents.size();
        CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    }
    for (uint64_t t = 0; t < 1500; ++t) host.tick_once();
    StorySession* s = host.story();
    CHECK(s != nullptr);
    if (!s) return out;
    out.fought = battles.battles_fought();
    out.log = s->log_text("mcx6 t03 composition");
    out.local = s->battle_composition(true);
    out.other = s->battle_composition(false);
    ByteWriter w;
    s->write(w);
    s->record_battle_composition(0);  // S10_A: nothing in orbit, both lists cleared
    const bool cleared = s->battle_composition(true).empty() && s->battle_composition(false).empty();
    ByteReader r(w.bytes());
    out.reloaded = cleared && s->read(r) && s->battle_composition(true) == out.local && s->battle_composition(false) == out.other;
    return out;
}

void test_story_composition(const Data& d) {
    const fs::path x = d.root / "Data/XML";
    write_file(x / "Story_Plots_Comp.xml", "<Story_Mode_Plots><Active_Plot>Story_Comp.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_Comp.xml",
               "<Story>\n"
               " <Event Name=\"Won_Space\"><Event_Type>STORY_WIN_BATTLES</Event_Type><Event_Param1>1</Event_Param1><Event_Param2>SPACE</Event_Param2></Event>\n"
               " <Event Name=\"Lost_Space\"><Event_Type>STORY_LOSE_BATTLES</Event_Type><Event_Param1>1</Event_Param1><Event_Param2>SPACE</Event_Param2></Event>\n"
               " <Event Name=\"Won_Only_Never\"><Event_Type>STORY_WIN_BATTLES</Event_Type><Event_Param1>1</Event_Param1>"
               "<Event_Param3>FRIENDLY_ONLY_CONTAINS CLASS_FIGHTER</Event_Param3></Event>\n"
               " <Event Name=\"Lost_Only_Never\"><Event_Type>STORY_LOSE_BATTLES</Event_Type><Event_Param1>1</Event_Param1>"
               "<Event_Param3>FRIENDLY_ONLY_CONTAINS CLASS_FIGHTER</Event_Param3></Event>\n"
               " <Event Name=\"Lost_Land_Never\"><Event_Type>STORY_LOSE_BATTLES</Event_Type><Event_Param1>1</Event_Param1>"
               "<Event_Param2>Land</Event_Param2></Event>\n"
               "</Story>\n");
    DirectoryProvider files(path_to_utf8(d.root));
    const CompositionRun a = run_story_composition(d, files, 0);
    const CompositionRun b = run_story_composition(d, files, 4);
    auto fired = [&a](const char* ev) { return a.log.find(std::string(" ") + ev + " ") != std::string::npos; };
    std::printf("  composition: local %zu / other %zu entries (Empire %zu, Underworld %zu units), fought %u, reloaded %s, "
                "identical for 0 / 4 workers: %s\n",
                a.local.size(), a.other.size(), a.empire_units, a.under_units, a.fought, a.reloaded ? "yes" : "NO",
                a.log == b.log && a.local == b.local && a.other == b.other ? "yes" : "NO");
    CHECK(a.fought == 0 && a.empire_units > 0 && a.under_units > 0);
    CHECK(a.local == std::vector<int32_t>(a.empire_units, -1) && a.other == std::vector<int32_t>(a.under_units, -1));
    CHECK(fired("Won_Space") != fired("Lost_Space"));  // the auto-resolve's one result for the Empire
    CHECK(!fired("Won_Only_Never") && !fired("Lost_Only_Never") && !fired("Lost_Land_Never"));
    CHECK(a.reloaded && b.reloaded);
    CHECK(a.log == b.log && a.local == b.local && a.other == b.other);
}

// BT §2.9 / REMAINING_GAPS §6.4: a galactic plot's LINK_TACTICAL (STORY_ELAPSED 1 s) starts its battle at the battle
// hook right after the reward (ConflictManager::start_linked: queued at the front, no validation / decide). The story flag
// (GalacticSim::linked_battle_pending; paused() refuses FleetManagement while the local player is in a queued conflict)
// is set by the record and cleared at the start, so no tick ends with it set. Cases: space at S10_B (an Underworld
// frigate already orbits it); land at S10_B with no Underworld unit anywhere near (the record has no units: the validation used to drop it); land sandbox (Param8 1: the
// human defender's surface units start, the AI attacker gets nothing).
struct LinkedRun {
    bool started = false, land = false, flag_after_tick = false;
    uint64_t reward_tick = 0, start_tick = 0;
    size_t forces = 0, def_start = 0, att_start = 0, att_reserve = 0;
    uint32_t fought = 0;
    std::string log, conflicts;
    // the record's P9-P14 as the battle sees them, and the P13 banner (ask = the battle dialog answers Pending).
    CampaignMissions::LinkedPresentation presentation;
    galactic::LinkedResolution resolution = galactic::LinkedResolution::None, resolution_after = galactic::LinkedResolution::None;
    bool skipped_dialog = false;
    uint64_t banner_tick = 0, begin_tick = 0;
    bool paused_in_banner = true, begin_refused_early = false;
    // `post` puts an Underworld (attacker) S10_Trooper (Is_Branched_Map_Discardable by default) on the land map;
    // -1 = not checked, else whether it is in the battle at its first frame; and the request's linked flag.
    int post_kept = -1;
    bool request_linked = false;
};

// `params9`: Reward_Param9.. XML appended after Param8. `ask`: human_choice Pending (the game's battle dialog), so
// a P13 banner waits for ResumeGame, sent 20 ticks after it went up. `post`: see LinkedRun::post_kept.
LinkedRun run_linked(const Data& d, bool space, bool sandbox, const std::string& params9 = {}, bool ask = false, bool post = false) {
    LinkedRun out;
    const fs::path x = d.root / "Data/XML";
    write_file(x / "Story_Plots_Link.xml", "<Story_Mode_Plots><Active_Plot>Story_Link.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_Link.xml",
               std::string("<Story>\n"
                           " <Event Name=\"Link\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>1</Event_Param1>"
                           "<Reward_Type>LINK_TACTICAL</Reward_Type><Reward_Param1>S10_B</Reward_Param1><Reward_Param2>") +
                   (space ? "SPACE" : "LAND") + "</Reward_Param2><Reward_Param3>Underworld</Reward_Param3><Reward_Param4> " +
                   (space ? "S10_Space_B" : "S10_Land_B") + " </Reward_Param4><Reward_Param5>Empire</Reward_Param5>"
                   "<Reward_Param6></Reward_Param6><Reward_Param7></Reward_Param7><Reward_Param8>" + (sandbox ? "1" : "0") +
                   "</Reward_Param8>" + params9 + "</Event>\n</Story>\n");
    DirectoryProvider files(path_to_utf8(d.root));
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup setup = make_setup(d, !space);
    if (space) setup.forces.push_back({1, 1, type_of(d, "S10_Frigate")});  // an Underworld frigate already orbits S10_B
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(setup));
    CHECK(gs != nullptr);
    if (!gs) return out;
    StoryStart st;
    st.files = &files;
    st.plot_sets = {{0, "Story_Plots_Link.xml"}};
    std::vector<std::string> diag;
    CHECK(host.start_story(st, &diag));
    CampaignBattleOptions opt;
    opt.conflict.human_choice = ask ? galactic::BattleChoice::Pending : galactic::BattleChoice::Fight;
    opt.battle.max_frames = 300;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [post](const std::string& name, terrain::MapData& m) {
                                if (name == "S10_Space_B") m = space_map();
                                else if (name == "S10_Land_B") m = land_map();
                                else return false;
                                if (post && name == "S10_Land_B") {
                                    terrain::ObjectPlacement pl;
                                    pl.type_crc = name_crc("S10_Trooper");
                                    pl.owner = 1;  // Underworld (faction index 1)
                                    pl.position[0] = 700.0f;
                                    pl.position[1] = 1800.0f;
                                    m.objects.push_back(pl);
                                }
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    for (uint64_t t = 0; t < 400 && battles.battles_fought() == 0; ++t) {
        const size_t fired = host.story() ? host.story()->linked_tactical().size() : 0;
        host.tick_once();
        // the record waits while its banner is up (the flag stays set then, so it is only tracked outside it)
        out.flag_after_tick = out.flag_after_tick || (gs->linked_battle_pending() && !battles.missions().linked_banner_up() && !battles.missions().linked_record());
        if (host.story() && fired == 0 && !host.story()->linked_tactical().empty()) out.reward_tick = host.frame();
        if (battles.missions().linked_banner_up()) {
            if (out.banner_tick == 0) out.banner_tick = host.frame();
            out.paused_in_banner = out.paused_in_banner && gs->paused();
            if (host.frame() == out.banner_tick + 20 && out.begin_tick == 0) {
                commands::EventData ev(commands::EventType::ResumeGame);
                ev.set("flag", 0);  // Begin
                host.submit(0, ev);
                out.begin_tick = host.frame() + 1;  // executed at the next tick's command phase
            }
        }
        if (battles.battle() && !out.started) {
            out.started = true;
            out.start_tick = host.frame();
            out.presentation = battles.missions().linked_presentation();
            out.resolution = battles.missions().linked_resolution();
            out.land = battles.battle()->ground_height(0.0f, 0.0f) > -1e30f;
            const galactic::BattleRequest& r = battles.conflicts().active_request();
            out.forces = r.forces.size();
            if (r.forces.size() == 2) {
                out.def_start = r.forces[0].start.size();
                out.att_start = r.forces[1].start.size();
                out.att_reserve = r.forces[1].reserve.size();
            }
            out.request_linked = r.linked;
        }
    }
    for (int t = 0; t < 400 && battles.battle(); ++t) {  // run the battle out
        host.tick_once();
        if (post && out.post_kept < 0 && battles.battle() && host.tactical() && battles.battle()->frame() >= 1) {
            const objects::ObjectStore& ts = host.tactical()->primary();
            const objects::TypeIndex pt = d.types.resolve_name("S10_Trooper");
            out.post_kept = 0;
            for (const objects::ObjectHandle h : ts.all_objects())
                if (ts.alive(h) && ts.type(h) == pt && ts.owner(h) == battles.battle()->request().info.attacker) out.post_kept = 1;
        }
    }
    out.fought = battles.battles_fought();
    out.resolution_after = battles.missions().linked_resolution();
    out.skipped_dialog = battles.missions().linked_presentation().last_battle_skipped_dialog;
    for (const std::string& l : battles.log()) out.log += l + "; ";
    for (const auto& e : battles.conflicts().log()) out.conflicts += e.text(*gs) + "; ";
    return out;
}

// the S10 PROBE A story sequence (tools/probe_mod/s10_map_owners/s10_story.lua, the shipped
// Story_Campaign_Underworld.lua attack pattern) on the synthetic galaxy: a galactic story script of the human's plot
// assembles the Underworld squads in orbit of S10_C into a fleet, BlockOnCommand(fleet.Move_To(S10_B)) (the Empire's
// planet, an Empire squad on the surface), Sleep(1), fleet.Invade(). The block must last until the fleet is in orbit
// of S10_B (StorySession's order_finished); before a1f t08 it finished at once, Invade() ran in hyperspace and was
// dropped, so the fleet sat in orbit with either human. The squads are spawned at S10_C with Spawn_Unit (the probe's
// SpawnList; registered with the GalacticSim, so Assemble_Fleet flies them). Two runs: Underworld human (the
// probe's fallback: the original invaded at once) and Empire human with an Underworld without galactic AI (the probe's
// preferred variant, AI_Player_Control None: the original's fleet stayed in orbit and never invaded). a1g t05
// (A1_READINGS §31): fleet.Invade() is issued by the LOCAL player with its own ground units only, so with a human
// Empire nothing lands, silently.
struct ProbeInvadeRun {
    std::string conflicts, story;
    std::vector<std::string> lua;
    size_t land_queued = 0;  // most land conflicts queued at once
    uint32_t fought = 0;
    bool fleet_at_target = false;  // an Underworld fleet with ground units in orbit of S10_B at the end
};
ProbeInvadeRun run_probe_invade(const Data& d, const FileProvider& files, bool human_empire) {
    ProbeInvadeRun out;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup setup = make_setup(d, true);
    setup.players[0].human = human_empire;
    setup.players[0].ai = !human_empire;
    setup.players[1].human = !human_empire;
    setup.players[1].ai = false;  // human, or the probe's AI_Player_Control None (no galactic AI)
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(setup));
    CHECK(gs != nullptr);
    if (!gs) return out;
    StoryStart st;
    st.files = &files;
    st.plot_sets = {{human_empire ? 0 : 1, "Story_Plots_Probe.xml"}};
    std::vector<std::string> diag;
    CHECK(host.start_story(st, &diag));
    for (const auto& m : diag) std::printf("  story diag: %s\n", m.c_str());
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 300;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Land_B") return false;
                                m = land_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    for (uint64_t t = 0; t < 900; ++t) {
        host.tick_once();
        out.land_queued = std::max(out.land_queued, battles.conflicts().land_queue().size());
    }
    out.fought = battles.battles_fought();
    for (const uint32_t f : gs->fleets_at(1, 1))
        for (const objects::ObjectHandle m : gs->fleets()[f].contents)
            if (gs->store().alive(m) && gs->rules().types[gs->store().type(m)].kind == galactic::UnitKind::GroundUnit)
                out.fleet_at_target = true;
    if (host.story()) {
        out.lua = host.story()->lua_messages();
        out.story = host.story()->log_text("probe");
    }
    for (const auto& e : battles.conflicts().log()) out.conflicts += e.text(*gs) + "; ";
    return out;
}

void test_probe_invade(const Data& d) {
    const fs::path x = d.root / "Data/XML";
    write_file(x / "Story_Plots_Probe.xml",
               "<Story_Mode_Plots><Lua_Script>Story_Probe</Lua_Script><Active_Plot>Story_Probe.xml</Active_Plot></Story_Mode_Plots>\n");
    std::string plot = "<Story>\n";
    for (const char* s : {"FLEET", "ARRIVED", "NOT_THERE", "INVADED"})
        plot += std::string(" <Event Name=\"P_") + s + "\"><Event_Type>STORY_AI_NOTIFICATION</Event_Type><Event_Param2>" + s +
                "</Event_Param2></Event>\n";
    plot += "</Story>\n";
    write_file(x / "Story_Probe.xml", plot);
    // PGBase's BlockOnCommand / Sleep inlined as polling stages (no PG library in the synthetic data).
    write_file(d.root / "Data/Scripts/Story/Story_Probe.lua",
               "function Base_Definitions() ServiceRate = 0.1 stage = 0 end\n"
               "function main() while true do\n"
               "  if stage == 0 and GetCurrentTime() >= 1 then\n"
               "    uw = Find_Player('Underworld') tgt = FindPlanet('S10_B') src = FindPlanet('S10_C') units = {}\n"
               "    for _, t in ipairs({'S10_Squad', 'S10_Squad'}) do\n"
               "      for _, u in pairs(Spawn_Unit(Find_Object_Type(t), src, uw)) do table.insert(units, u) end end\n"
               "    fleet = Assemble_Fleet(units)\n"
               "    if fleet then Story_Event('FLEET') block = fleet.Move_To(tgt) stage = 1 else stage = 9 end\n"
               "  elseif stage == 1 and block.IsFinished() then\n"
               "    if fleet.Get_Planet_Location() == tgt then Story_Event('ARRIVED') else Story_Event('NOT_THERE') end\n"
               "    t1 = GetCurrentTime() stage = 2\n"
               "  elseif stage == 2 and GetCurrentTime() >= t1 + 1 then\n"
               "    fleet.Invade() Story_Event('INVADED') stage = 3\n"
               "  end\n"
               "  coroutine.yield(true) end end\n");
    DirectoryProvider files(path_to_utf8(d.root));
    for (const bool human_empire : {false, true}) {
        const ProbeInvadeRun r = run_probe_invade(d, files, human_empire);
        auto fired = [&r](const char* ev) { return r.story.find(std::string(" P_") + ev + " ") != std::string::npos; };
        std::printf("  human %s: fleet %d, block ended in orbit %d (elsewhere %d), invade issued %d, land conflicts queued %zu, "
                    "fought %u, fleet in orbit of S10_B at the end %d\n    %s\n",
                    human_empire ? "Empire (Underworld AI None)" : "Underworld", fired("FLEET") ? 1 : 0, fired("ARRIVED") ? 1 : 0,
                    fired("NOT_THERE") ? 1 : 0, fired("INVADED") ? 1 : 0, r.land_queued, r.fought, r.fleet_at_target ? 1 : 0,
                    r.conflicts.c_str());
        for (const std::string& m : r.lua) std::printf("    lua: %s\n", m.c_str());
        CHECK(r.lua.empty());
        CHECK(fired("FLEET") && fired("ARRIVED") && !fired("NOT_THERE") && fired("INVADED"));
        if (human_empire) {
            // The original (probe 2026-10-31, A1_READINGS §31): Invade() issued by the local Empire keeps no Underworld
            // unit, nothing lands, the fleet stays in orbit.
            CHECK(r.land_queued == 0 && r.fought == 0 && r.fleet_at_target);
        } else {
            CHECK(r.land_queued == 1 && r.fought == 1);
            CHECK(r.conflicts.find(" land S10_B Underworld vs Empire") != std::string::npos);
        }
    }
}

// a1h t04 (A1_READINGS §31.6): story reward INVADE_PLANET. A galactic story script brings two Underworld squads into orbit
// of S10_B (Empire) and raises GO; the plot's GO event has the reward INVADE_PLANET S10_B [company]. The reward picks the
// first ground unit of a fleet in orbit friendly to the plot's player (Underworld) that matches the company filter and
// issues ONE Invade event with that unit as the LOCAL player: with a human Underworld one squad lands (a land conflict
// with one unit); with a human Empire (an AI plot) the executor keeps no unit and nothing happens, silently; a filter
// that matches nothing logs the mismatch and issues nothing.
struct InvadeRewardRun {
    size_t land_queued = 0, landing_units = 0;  // most land conflicts queued at once; units of the first one seen
    std::vector<std::string> lua;
    std::string story;
};
InvadeRewardRun run_invade_reward(const Data& d, const FileProvider& files, bool human_empire) {
    InvadeRewardRun out;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup setup = make_setup(d, true);
    setup.players[0].human = human_empire;
    setup.players[0].ai = false;
    setup.players[1].human = !human_empire;
    setup.players[1].ai = false;
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(setup));
    CHECK(gs != nullptr);
    if (!gs) return out;
    StoryStart st;
    st.files = &files;
    st.plot_sets = {{1, "Story_Plots_Reward.xml"}};  // the Underworld's plot
    std::vector<std::string> diag;
    CHECK(host.start_story(st, &diag));
    for (const auto& m : diag) std::printf("  story diag: %s\n", m.c_str());
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 300;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Land_B") return false;
                                m = land_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    for (uint64_t t = 0; t < 900; ++t) {
        host.tick_once();
        const auto& q = battles.conflicts().land_queue();
        out.land_queued = std::max(out.land_queued, q.size());
        if (!q.empty() && out.landing_units == 0) out.landing_units = q[0].units.size();
    }
    if (host.story()) {
        out.lua = host.story()->lua_messages();
        out.story = host.story()->log_text("reward");
    }
    return out;
}

void test_invade_planet_reward(const Data& d) {
    const fs::path x = d.root / "Data/XML";
    write_file(x / "Story_Plots_Reward.xml",
               "<Story_Mode_Plots><Lua_Script>Story_Reward</Lua_Script><Active_Plot>Story_Reward.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(d.root / "Data/Scripts/Story/Story_Reward.lua",
               "function Base_Definitions() ServiceRate = 0.1 stage = 0 end\n"
               "function main() while true do\n"
               "  if stage == 0 and GetCurrentTime() >= 1 then\n"
               "    uw = Find_Player('Underworld') units = {}\n"
               "    for _, t in ipairs({'S10_Squad', 'S10_Squad'}) do\n"
               "      for _, u in pairs(Spawn_Unit(Find_Object_Type(t), FindPlanet('S10_C'), uw)) do table.insert(units, u) end end\n"
               "    fleet = Assemble_Fleet(units) block = fleet.Move_To(FindPlanet('S10_B')) stage = 1\n"
               "  elseif stage == 1 and block.IsFinished() then Story_Event('GO') stage = 2 end\n"
               "  coroutine.yield(true) end end\n");
    struct Case {
        bool human_empire;
        const char* company;
        size_t land_queued, landing_units;
        bool mismatch_logged;
    };
    for (const Case& c : {Case{false, "S10_SQUAD", 1, 1, false}, Case{false, "", 1, 1, false}, Case{true, "S10_SQUAD", 0, 0, false},
                          Case{false, "S10_Squad", 0, 0, true}}) {
        write_file(x / "Story_Reward.xml",
                   std::string("<Story>\n <Event Name=\"P_GO\"><Event_Type>STORY_AI_NOTIFICATION</Event_Type><Event_Param2>GO</Event_Param2>"
                               "<Reward_Type>INVADE_PLANET</Reward_Type><Reward_Param1>S10_B</Reward_Param1>") +
                       (*c.company ? std::string("<Reward_Param2>") + c.company + "</Reward_Param2>" : std::string()) + "</Event>\n</Story>\n");
        DirectoryProvider files(path_to_utf8(d.root));  // after the plot file is written
        const InvadeRewardRun r = run_invade_reward(d, files, c.human_empire);
        bool mismatch = false;
        for (const std::string& m : r.lua) mismatch = mismatch || m.find("INVADE PLANET - S10_SQUAD does not match S10_Squad") != std::string::npos;
        std::printf("  INVADE_PLANET human %s, company '%s': land conflicts %zu with %zu unit(s), mismatch logged %d\n",
                    c.human_empire ? "Empire" : "Underworld", c.company, r.land_queued, r.landing_units, mismatch ? 1 : 0);
        CHECK(r.story.find(" P_GO ") != std::string::npos);
        CHECK(r.land_queued == c.land_queued && r.landing_units == c.landing_units && mismatch == c.mismatch_logged);
        CHECK(r.lua.size() == (c.mismatch_logged ? 2u : 0u));  // both squads mismatch
    }
}

void test_linked_battle(const Data& d) {
    for (int c = 0; c < 3; ++c) {
        const bool space = c == 0, sandbox = c == 2;
        const LinkedRun r = run_linked(d, space, sandbox);
        std::printf("  linked %s%s: reward tick %" PRIu64 ", battle tick %" PRIu64 " (%s), flag after a tick %d, forces %zu (defender start %zu, "
                    "attacker start %zu reserve %zu), fought %u\n    battles: %s\n    conflicts: %s\n",
                    space ? "space" : "land", sandbox ? " sandbox" : "", r.reward_tick, r.start_tick, r.land ? "land" : "space",
                    r.flag_after_tick ? 1 : 0, r.forces, r.def_start, r.att_start, r.att_reserve, r.fought, r.log.c_str(), r.conflicts.c_str());
        CHECK(r.started && r.land == !space);
        // §2.9.3 (Param13 0): started by the reward itself. [port] the reward is recorded in the story service, which runs
        // after the battle hook, so the battle starts at the next hook (the retail load also spans frames).
        CHECK(r.reward_tick != 0 && r.start_tick == r.reward_tick + 1);
        CHECK(!r.flag_after_tick);
        CHECK(r.forces == 2 && r.att_start == 0 && r.att_reserve == 0);
        CHECK(r.def_start == (sandbox ? 1u : 0u));  // not sandbox: no galactic unit; sandbox: the human defender's squad
        CHECK(r.fought == 1 && r.log.find("LINK_TACTICAL S10_B") != std::string::npos && r.log.find(" started") != std::string::npos);
        CHECK(r.conflicts.find(space ? " space S10_B " : " land S10_B ") != std::string::npos);
        // defaults (P9 1, P12 DESTROY_AI, P13 on but answered at once headless); the dialog skip is taken at the end.
        CHECK(r.resolution == galactic::LinkedResolution::DestroyAi && r.resolution_after == galactic::LinkedResolution::None);
        CHECK(r.presentation.arrival == 1 && r.presentation.arrival_cinematic && !r.presentation.hyperspace_hold);
        CHECK(!r.presentation.presentation_a && !r.presentation.presentation_b && r.skipped_dialog && r.banner_tick == 0);
    }
}

// story t07 (BT §2.9.1 / §2.9.3): LINK_TACTICAL Param9-14. (1) P9 2 / P10 1 / P11 1 / P12 RETREAT_PLAYER / P13 0 / P14 0: the
// arrival hold and presentation flags are set at the start, GOM+0x61c = RETREAT_PLAYER during the battle and cleared by its
// end; a bad P12 keyword is logged and falls back to DESTROY_AI. (2) The P13 banner with the battle dialog (Pending): the
// record waits with the galaxy paused until ResumeGame (Begin), then starts at the next hook; before it, no battle.
void test_linked_params(const Data& d) {
    const auto p = [](int n, const char* v) { return "<Reward_Param" + std::to_string(n) + ">" + v + "</Reward_Param" + std::to_string(n) + ">"; };
    const LinkedRun a = run_linked(d, true, false, p(9, "2") + p(10, "1") + p(11, "1") + p(12, "RETREAT_PLAYER") + p(13, "0") + p(14, "0"));
    std::printf("  P9-P14: started tick %" PRIu64 " (reward %" PRIu64 "), arrival %d hold %d A %d letterbox %d B %d, resolution %d -> %d, "
                "dialog skipped %d\n",
                a.start_tick, a.reward_tick, a.presentation.arrival, a.presentation.hyperspace_hold ? 1 : 0, a.presentation.presentation_a ? 1 : 0,
                a.presentation.letterbox ? 1 : 0, a.presentation.presentation_b ? 1 : 0, static_cast<int>(a.resolution),
                static_cast<int>(a.resolution_after), a.skipped_dialog ? 1 : 0);
    CHECK(a.started && a.start_tick == a.reward_tick + 1 && a.fought == 1);
    CHECK(a.presentation.arrival == 2 && a.presentation.arrival_cinematic && a.presentation.hyperspace_hold);
    CHECK(a.presentation.presentation_a && a.presentation.letterbox && a.presentation.presentation_b);
    CHECK(a.resolution == galactic::LinkedResolution::RetreatPlayer && a.resolution_after == galactic::LinkedResolution::None);
    CHECK(a.skipped_dialog);
    const LinkedRun u = run_linked(d, false, false, p(9, "0") + p(12, "RETREAT_EVERYONE"));
    CHECK(u.started && u.resolution == galactic::LinkedResolution::DestroyAi && !u.presentation.arrival_cinematic && !u.presentation.hyperspace_hold);
    CHECK(u.log.find("Unknown resolution RETREAT_EVERYONE") != std::string::npos);
    const LinkedRun b = run_linked(d, true, false, {}, true);  // P13 default on, the dialog answers Pending
    std::printf("  P13 banner: reward tick %" PRIu64 ", banner %" PRIu64 ", Begin %" PRIu64 ", battle %" PRIu64 ", paused %d\n    battles: %s\n",
                b.reward_tick, b.banner_tick, b.begin_tick, b.start_tick, b.paused_in_banner ? 1 : 0, b.log.c_str());
    CHECK(b.banner_tick == b.reward_tick + 1 && b.paused_in_banner && b.begin_tick == b.banner_tick + 21);
    CHECK(b.started && b.start_tick == b.begin_tick && b.fought == 1);  // Begin at the command phase, pushed at that tick's hook
    CHECK(b.log.find("LINK_TACTICAL S10_B space banner") != std::string::npos && !b.flag_after_tick);
}

// story t10 (REMAINING_GAPS §3.1 item 4, [M] global 0x140b155d8; BT §3.1a item 4): a linked battle keeps the attacker's
// Is_Branched_Map_Discardable map objects (Kessel UM01's jailed UMP_TYBER_ZANN): an Underworld S10_Trooper placed on the
// map, which a normal invade drops (as the S4_Post of the map owners test: owner = attacker), is in the linked land battle.
void test_linked_map_objects(const Data& d) {
    const LinkedRun r = run_linked(d, false, false, {}, false, true);
    std::printf("  linked land: attacker's branched-discardable trooper kept %d, request linked %d\n", r.post_kept, r.request_linked ? 1 : 0);
    CHECK(r.started && r.request_linked && r.post_kept == 1);
}

// a linked space battle (LINK_TACTICAL P7 = tactical plots, P9 = 2; no galactic units, so nothing ever
// dies) whose tactical plot holds the victory monitor at its start (ENABLE_VICTORY 0), names an unknown faction at 1 s
// (logged, nothing) and ends with VICTORY Underworld (Param2 1: 1 s, silent) at 12 s, past the 300-frame time limit, which
// does not run while the monitor is held. The tactical script calls Resume_Hyperspace_In after 20 services: the P9 = 2
// reinforcement hold is up at the start (TacticalBattle::arrival_held) and cleared by the script. The neutral player's plot
// names plots for the battle too: they run beside the linked battle's own, which load last.
struct StoryRewardRun {
    bool started = false, held_at_start = false, hold_at_start = false, resumed = false, ended = false;
    int32_t hold = -1;
    uint32_t resume_frame = 0, end_frame = 0, win_frame = 0;
    uint8_t declared_type = 0;
    int32_t declared_player = -2;
    bool silent = false;
    std::string summary, log;
    std::vector<TacticalPlots> plots;
};
StoryRewardRun run_story_rewards(const Data& d) {
    StoryRewardRun out;
    const fs::path x = d.root / "Data/XML";
    write_file(x / "Story_Plots_VLink.xml", "<Story_Mode_Plots><Active_Plot>Story_VLink.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_VLink.xml",
               "<Story>\n"
               " <Event Name=\"Link\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>1</Event_Param1>"
               "<Reward_Type>LINK_TACTICAL</Reward_Type><Reward_Param1>S10_B</Reward_Param1><Reward_Param2>SPACE</Reward_Param2>"
               "<Reward_Param3>Underworld</Reward_Param3><Reward_Param4>S10_Space_B</Reward_Param4><Reward_Param5>Empire</Reward_Param5>"
               "<Reward_Param6></Reward_Param6><Reward_Param7>Story_Plots_VTac.xml</Reward_Param7><Reward_Param8>0</Reward_Param8>"
               "<Reward_Param9>2</Reward_Param9></Event>\n"
               "</Story>\n");
    write_file(x / "Story_Plots_VOther.xml", "<Story_Mode_Plots><Active_Plot>Story_VOther.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_VOther.xml",
               "<Story><Event Name=\"Other\"><Event_Type>STORY_SPACE_TACTICAL</Event_Type>"
               "<Event_Param1>Story_Plots_VOther_Tac.xml</Event_Param1></Event></Story>\n");
    write_file(x / "Story_Plots_VOther_Tac.xml", "<Story_Mode_Plots><Active_Plot>Story_VOther_Tac.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_VOther_Tac.xml",
               "<Story><Event Name=\"Other_Start\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1></Event></Story>\n");
    write_file(x / "Story_Plots_VTac.xml",
               "<Story_Mode_Plots><Lua_Script>Story_VTac</Lua_Script><Active_Plot>Story_VTac.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_VTac.xml",
               "<Story>\n"
               " <Event Name=\"Hold\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
               "<Reward_Type>ENABLE_VICTORY</Reward_Type><Reward_Param1>0</Reward_Param1></Event>\n"
               " <Event Name=\"Bad\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>1</Event_Param1>"
               "<Reward_Type>VICTORY</Reward_Type><Reward_Param1>Nobody</Reward_Param1></Event>\n"
               " <Event Name=\"Win\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>12</Event_Param1>"
               "<Reward_Type>VICTORY</Reward_Type><Reward_Param1>Underworld</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
               "</Story>\n");
    write_file(d.root / "Data/Scripts/Story/Story_VTac.lua",
               "function Base_Definitions() ServiceRate = 0.1 n = 0 end\n"
               "function main() while true do n = n + 1 if n == 20 then Resume_Hyperspace_In() end coroutine.yield(true) end end\n");
    DirectoryProvider files(path_to_utf8(d.root));
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, make_setup(d, false));
    CHECK(gs != nullptr);
    if (!gs) return out;
    StoryStart st;
    st.files = &files;
    st.plot_sets = {{0, "Story_Plots_VLink.xml"}, {2, "Story_Plots_VOther.xml"}};
    std::vector<std::string> diag;
    CHECK(host.start_story(st, &diag));
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 300;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Space_B") return false;
                                m = space_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    uint32_t last_frame = 0;
    for (uint64_t t = 0; t < 1500; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        if (!b) {
            if (!out.started) continue;
            out.ended = true;
            out.end_frame = last_frame + 1;
            out.summary = battles.log().empty() ? std::string() : battles.log().back();
            break;
        }
        last_frame = b->frame();
        if (!out.started) {
            out.started = true;
            out.held_at_start = b->arrival_held();
            out.hold_at_start = battles.missions().linked_presentation().hyperspace_hold;
            const auto plots = host.story()->tactical_plots();
            out.plots.assign(plots.begin(), plots.end());
        }
        if (out.hold < 0 && b->victory_hold() > 0) out.hold = b->victory_hold();
        if (!out.resumed && !battles.missions().linked_presentation().hyperspace_hold) {
            out.resumed = true;
            out.resume_frame = b->frame();
            CHECK(!b->arrival_held());
        }
        if (out.win_frame == 0 && b->victory_declared()) {
            out.win_frame = b->frame();
            out.declared_type = b->victory_declared_type();
            out.declared_player = b->victory_declared_player();
            out.silent = b->victory_declared_silent();
        }
    }
    for (const std::string& l : battles.log()) out.log += l + "; ";
    if (host.story())
        for (const std::string& m : host.story()->lua_messages()) out.log += "lua: " + m + "; ";
    return out;
}

// the P9 = 2 hold in a normal space battle (the arrival source installed by hand): three extra Underworld
// corvettes stay in the pool (unit cap 6); the stand-in deploy waits even for an empty side. #1176: while held, a
// Reinforce order is accepted (fog off and two Underworld ships destroyed for room, as test_space_drop_validity) and its
// ship waits hidden in hyperspace-in state 4 (the timer frozen at 0, D behind its spot); released, it arrives on its spot,
// shown, about 150 frames later, and a second order goes through the usual rules.
void test_arrival_hold() {
    // the ships fly SIMPLE_SPACE_LOCOMOTOR, the locomotor whose vf82 runs the hyperspace arrival (the fixture's are
    // STARSHIP_LOCOMOTOR, which has none)
    const auto types_patch = [](std::string t) {
        const std::string from = "<SpaceBehavior>STARSHIP_LOCOMOTOR</SpaceBehavior>";
        for (size_t p = t.find(from); p != std::string::npos; p = t.find(from, p))
            t.replace(p, from.size(), "<SpaceBehavior>SIMPLE_SPACE_LOCOMOTOR</SpaceBehavior>");
        return t;
    };
    const char* const prefix = g_temp_prefix;
    g_temp_prefix = "alamo_sim_battle_story_tests_hold";  // the edited data in its own folder
    const auto dp = make_data({}, {.types = types_patch});
    g_temp_prefix = prefix;
    const Data& d = *dp;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup setup = make_setup(d, false);
    for (int i = 0; i < 3; ++i) setup.forces.push_back({1, 2, type_of(d, "S10_Corvette")});
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(setup));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 900;  // the held ship arrives about 150 frames after the release at 500
    opt.battle.fog = false;       // the space drop's fog test passes anywhere
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Space_B") return false;
                                m = space_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    using R = commands::RejectReason;
    bool held = true, checked = false, killed = false;
    uint32_t deployed_held = 0, frames_held = 0, frames_waiting = 0, frozen_bad = 0, released_frames = 0, accepted_frame = 0;
    objects::ObjectId waiting = objects::kNoObjectId;  // the held order's ship
    Vec3 waiting_spot{};
    float start_off = 0.0f, end_off = -1.0f;
    R in_hold = R::InvalidUnit, after = R::NotAllowed;
    size_t pool = 0, pool_after = 0;
    R decided = R::None;
    bool declared = false;
    for (uint64_t t = 0; t < 3000 && !(checked && end_off >= 0.0f); ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) continue;
        objects::ObjectStore& st = tm->primary();
        if (b->frame() == 1) {
            b->set_arrival_hold([&held] { return held; });
            deployed_held = b->stats().reinforcements;
            pool = b->reserves(1).size();
        }
        if (b->frame() >= 1 && held && !killed) {  // room under the unit cap
            auto& cs = const_cast<tactical::combat::CombatSystem&>(b->combat());
            int n = 0;
            for (const objects::ObjectHandle h : st.owned_by(1))
                if (n < 2 && st.alive(h) && cs.has_unit(st.id(h)) && cs.alive(st.id(h)) && b->script_damage(*tm, st.id(h), 1.0e9f, false))
                    ++n;
            killed = n > 0;
        } else if (held && waiting == objects::kNoObjectId && b->frame() >= 2 && b->frame() < 400) {
            // the first point of a grid over the map that the space drop test takes (a refused order changes nothing)
            const auto r = b->reserves(1);
            in_hold = R::InvalidPosition;
            const tactical::Aabb bb = tm->bounds();
            for (float y = bb.min.y + 200.0f; y < bb.max.y && in_hold == R::InvalidPosition && !r.empty(); y += 250.0f)
                for (float x = bb.min.x + 200.0f; x < bb.max.x && in_hold == R::InvalidPosition; x += 250.0f)
                    in_hold = b->order_reinforce(*tm, 1, r[0].galactic_id, x, y, host.random().synced());
            for (const TacticalBattle::ArrivalRec& a : b->arrivals())
                if (a.container == 0xFFFFFFFFu && a.reinforce >= 0) {
                    waiting = a.id;
                    waiting_spot = a.target;
                    accepted_frame = b->frame();
                    const Vec3 p = st.position(st.find(a.id));
                    start_off = std::sqrt((p.x - a.target.x) * (p.x - a.target.x) + (p.y - a.target.y) * (p.y - a.target.y));
                }
        }
        if (b->frame() >= 1 && held) {
            ++frames_held;
            CHECK(b->stats().reinforcements == deployed_held + (waiting != objects::kNoObjectId ? 1u : 0u));
            if (waiting != objects::kNoObjectId) {
                ++frames_waiting;
                bool frozen = false;
                for (const TacticalBattle::ArrivalRec& a : b->arrivals())
                    if (a.container == 0xFFFFFFFFu && a.id == waiting) frozen = a.timer == 0 && b->arrival_hidden(a.id);
                if (!frozen) ++frozen_bad;
            }
        }
        if (!held && waiting != objects::kNoObjectId && end_off < 0.0f) {
            ++released_frames;
            bool pending = false;
            for (const TacticalBattle::ArrivalRec& a : b->arrivals()) pending = pending || (a.container == 0xFFFFFFFFu && a.id == waiting);
            const objects::ObjectHandle h = st.find(waiting);
            if (!pending && st.alive(h)) {
                const Vec3 p = st.position(h);
                end_off = std::sqrt((p.x - waiting_spot.x) * (p.x - waiting_spot.x) + (p.y - waiting_spot.y) * (p.y - waiting_spot.y));
                CHECK(!b->arrival_hidden(waiting));
            }
        }
        if (held && (b->frame() == 500 || b->finished())) {
            held = false;
            const auto r = b->reserves(1);
            if (!r.empty()) after = b->order_reinforce(*tm, 1, r[0].galactic_id, 0.0f, 0.0f, host.random().synced());
            // #1172 (0x403cb0 [H]): once the victory monitor has declared (+0x20), ReinforceEvent Execute does nothing,
            // so a Reinforce during the victory countdown is refused. The 7 s VICTORY countdown outlasts the held ship's
            // 150-frame arrival.
            declared = b->reward_victory(1, false);
            const auto r2 = b->reserves(1);
            pool_after = r2.size();
            if (!r2.empty()) decided = b->order_reinforce(*tm, 1, r2[0].galactic_id, 0.0f, 0.0f, host.random().synced());
            checked = true;
        }
    }
    std::printf("  arrival hold: pool %zu, Reinforce held %d (frame %u) / released %d, %u frames held; ship %u waited %u"
                " frames %.2f from its spot (%u not frozen / hidden), arrived %u frames after the release, %.3f from its spot\n",
                pool, static_cast<int>(in_hold), accepted_frame, static_cast<int>(after), frames_held, static_cast<unsigned>(waiting),
                frames_waiting, static_cast<double>(start_off), frozen_bad, released_frames, static_cast<double>(end_off));
    CHECK(pool > 0 && in_hold == R::None && after != R::NotAllowed);
    CHECK(waiting != objects::kNoObjectId && frozen_bad == 0 && frames_waiting >= 100 && frames_held >= 400);
    CHECK(std::fabs(start_off - TacticalBattle::hyperspace_in_distance()) < 0.5f);
    CHECK(end_off >= 0.0f && end_off < 0.01f && released_frames >= 148 && released_frames <= 152);
    std::printf("  arrival hold, then a declared victory: declared %d, pool %zu, Reinforce decided %d\n", declared ? 1 : 0,
                pool_after, static_cast<int>(decided));
    CHECK(declared && pool_after > 0 && decided == R::NotAllowed);
}

// #1841: a script's Make_Ally / Make_Enemy during the battle reaches the running battle (one relation table in retail,
// player +0x370, read live by every test). Thrawn's Revenge's Fleet Builder makes every pair of factions allied for its
// setup and hostile again at the start of the battle.
CrcLog run_relation_change(const Data& d, int32_t workers) {
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, make_setup(d, false));
    CHECK(gs != nullptr);
    if (!gs) return {};
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 6000;
    CampaignBattles battles(host, d.crules, *d.catalog, [](const std::string& name, terrain::MapData& m) {
        if (name != "S10_Space_B") return false;
        m = space_map();
        return true;
    }, opt);
    CHECK(battles.attach(nullptr));
    for (const auto f : gs->fleets_at(2, 1)) CHECK(gs->move_fleet(1, f, 1) == commands::RejectReason::None);
    for (int i = 0; i < 2500 && (!battles.battle() || !battles.battle()->frame()); ++i) host.tick_once();
    TacticalBattle* b = battles.battle();
    TacticalMode* tm = host.tactical();
    CHECK(b && tm);
    if (!b || !tm) return {};
    lua::LuaPlayerWorld world;
    world.attach_galactic(gs);
    lua::LuaVm vm(lua::LuaHost{});
    lua::attach_player_world(vm, &world);
    const auto script = [&vm](const char* code) {
        std::string err;
        CHECK(vm.run(code, "test", &err));
        if (!err.empty()) std::printf("  lua: %s\n", err.c_str());
    };
    script("emp = Find_Player('Empire') und = Find_Player('Underworld')");
    const tactical::combat::CombatSystem& combat = b->combat();
    // Shots and hits over `ticks`, and whether any ship still aims at the other side at the end.
    struct Fire {
        uint64_t shots = 0, hits = 0;
        bool aiming = false;
    };
    bool over = false;  // the battle ended under the test
    const auto fight = [&](int ticks, bool until_hit = false) {
        if (over) return Fire{};
        const uint64_t shots = combat.stats().shots, hits = combat.stats().hits;
        for (int i = 0; i < ticks; ++i) {
            host.tick_once();
            if (battles.battle() != b) {
                over = true;
                return Fire{};
            }
            if (until_hit && combat.stats().hits > hits) break;
        }
        Fire f{combat.stats().shots - shots, combat.stats().hits - hits, false};
        for (const auto& u : b->units())
            f.aiming = f.aiming || (combat.has_unit(u.id) && combat.current_target(u.id) != tactical::combat::kNoObject);
        return f;
    };

    script("emp.Make_Ally(und) und.Make_Ally(emp)");
    const Fire setup = fight(900);
    // The battle as saved during the peace, read back below: the pair is not in the campaign's lists.
    ByteWriter peace;
    b->write_part(TacticalBattle::SavePart::Combat, peace);
    script("emp.Make_Enemy(und) und.Make_Enemy(emp)");
    const Fire war = fight(1500, true);
    script("emp.Make_Ally(und) und.Make_Ally(emp)");
    fight(120);  // the shots in flight land or expire
    const Fire truce = fight(300);
    CHECK(!over);
    if (over) return {};
    script("und.Make_Enemy(emp)");  // 0x288800 writes the caller's own row only
    CHECK(!combat.is_enemy(0, 1) && combat.is_enemy(1, 0));
    std::printf("  relation change, %d workers: shots / hits allied %llu / %llu, hostile %llu / %llu, allied again %llu / %llu, frame %u\n",
                workers, static_cast<unsigned long long>(setup.shots), static_cast<unsigned long long>(setup.hits),
                static_cast<unsigned long long>(war.shots), static_cast<unsigned long long>(war.hits),
                static_cast<unsigned long long>(truce.shots), static_cast<unsigned long long>(truce.hits), b->frame());
    CHECK(setup.shots == 0 && setup.hits == 0 && !setup.aiming);
    CHECK(war.shots > 0 && war.hits > 0 && war.aiming);
    CHECK(truce.shots == 0 && truce.hits == 0 && !truce.aiming);
    ByteReader r(peace.bytes());
    CHECK(b->read_part(TacticalBattle::SavePart::Combat, r));
    CHECK(!combat.is_enemy(0, 1) && !combat.is_enemy(1, 0));
    CHECK(TacticalBattleTestAccess::relation(*b, 0, 1) == 0 && TacticalBattleTestAccess::relation(*b, 1, 0) == 0);
    return host.crc_log();
}

void test_relation_change(const Data& d) {
    const auto a = run_relation_change(d, 0);
    CHECK(!first_divergence(a, run_relation_change(d, 4)).diverged);
}

// #2550, #2611, #2612: a tactical object script orders its unit in a running battle, with and without an AI host. No game order
// hook is installed, as in the headless runners.
CrcLog run_object_script_orders(int32_t workers, bool with_ai) {
    WorldPatches patches;
    patches.types = [](std::string xml) {
        const std::string tag = "<SpaceUnit Name=\"S10_Frigate\">";
        xml.insert(xml.find(tag) + tag.size(), "<Lua_Script>Orders</Lua_Script>");
        return xml;
    };
    patches.data_extra = [](const std::filesystem::path& root) {
        write_file(root / "Data/Scripts/GameObject/Orders.lua", R"(
function Base_Definitions() ServiceRate = 0 end
function main()
    if Get_Game_Mode() ~= "Space" or Object.Get_Owner() ~= Find_Player("Empire") then return end
    if Object.Get_Type() ~= Find_Object_Type("S10_Frigate") then return end  -- the corvette is a variant of it
    for i=1,60 do coroutine.yield(true) end
    local block = Object.Attack_Move(Create_Position(0, 0, 0))
    if block.IsFinished() then return end
    GlobalValue.Set("OrderPhase", "moving")
    for i=1,20 do coroutine.yield(true) end
    Object.Stop()
    if not block.IsFinished() then return end
    GlobalValue.Set("OrderPhase", "stopped")

    -- then the orders the test names, one at a time
    local friend, foe
    for _, unit in pairs(Find_All_Objects_Of_Type("S10_Corvette")) do
        if unit.Get_Owner() == Object.Get_Owner() then friend = unit end
    end
    for _, unit in pairs(Find_All_Objects_Of_Type("S10_Frigate")) do
        if unit.Get_Owner() ~= Object.Get_Owner() then foe = unit end
    end
    local issue = {
        move_to_object = function() return Object.Move_To(friend) end,
        move_to_position = function() return Object.Move_To(friend.Get_Position()) end,
        guard_target = function() return Object.Guard_Target(friend) end,
        squad_move = function()
            local squad = Spawn_Unit(Find_Object_Type("S10_TIE_Squadron"), Object, Object.Get_Owner())[1]
            return squad.Move_To(friend.Get_Position())
        end,
        attack_move_object = function() return Object.Attack_Move(friend) end,
        turn_to_face = function() return Object.Turn_To_Face(friend) end,
        attack_target = function() return Object.Attack_Target(foe) end,
        stop = function() Object.Stop() end,
    }
    block = nil
    while true do
        local name = GlobalValue.Get("Order")
        if name and name ~= "" then
            block = issue[name]()
            GlobalValue.Set("Order", "")
        end
        GlobalValue.Set("OrderBlock", (block and not block.IsFinished()) and "waiting" or "finished")
        coroutine.yield(true)
    end
end
)");
    };
    const char* const prefix = g_temp_prefix;
    g_temp_prefix = "alamo_sim_battle_story_tests_orders";
    const auto dp = make_data({.fighters = true}, patches);
    g_temp_prefix = prefix;
    const Data& d = *dp;
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimConfig cfg;
    cfg.players = 4;
    cfg.object_scripts = true;
    SimHost host(d.types, js, cfg);
    host.set_object_script_files(d.files.get());
    auto* gs = host.start_galactic(d.rules, make_setup(d, false));
    CHECK(gs);
    if (!gs) return {};
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.order_interval = 0;  // the test gives every order
    opt.battle.skip_human_units = true;
    ai::AiDefinitions defs;
    defs.add_players("<AIPlayerType><Name>None</Name></AIPlayerType>", "None.xml");
    const ai::EquationSet equations;
    if (with_ai) {  // an AI host for the enemy side, without plans
        auto setup = std::make_shared<TacticalAiSetup>();
        setup->defs = &defs;
        setup->equations = &equations;
        setup->files = d.files.get();
        setup->ai_type = [](int32_t p, const galactic::GalacticSim&) { return std::string(p == 1 ? "None" : ""); };
        opt.tactical_ai = setup;
    }
    CampaignBattles battles(host, d.crules, *d.catalog, [](const std::string&, terrain::MapData& m) {
        m = space_map();
        return true;
    }, opt);
    CHECK(battles.attach(nullptr));
    for (const auto f : gs->fleets_at(2, 1)) CHECK(gs->move_fleet(1, f, 1) == commands::RejectReason::None);
    const auto phase = [&] { return host.global_values()->get("OrderPhase").text; };
    using R = commands::RejectReason;
    using Source = commands::CommandSource;
    using Order = lua::LuaOrder;
    const auto order = [](Order kind, objects::ObjectId id, objects::ObjectId target = objects::kNoObjectId,
                          float x = 0.0f, uint32_t arg = 0) {
        const uint32_t wire[] = {static_cast<uint32_t>(id)};
        return *ai::tactical::tf_group_order_event(lua::kLuaOrderSubtype + static_cast<uint32_t>(kind), wire,
                                                   target, x, 0.0f, 0.0f, arg);
    };
    CHECK(host.execute_direct(0, Source::Script, order(Order::Stop, 1)) == R::Unhandled);
    for (int i = 0; i < 2500 && (!battles.battle() || battles.battle()->frame() < 90) && phase().empty(); ++i)
        host.tick_once();
    auto* b = battles.battle();
    CHECK(b && host.tactical() && (battles.tactical_ai() != nullptr) == with_ai);
    CHECK(phase() == "moving");
    if (!b || !host.tactical() || phase() != "moving") return {};
    const auto& st = host.tactical()->primary();
    objects::ObjectId ship = objects::kNoObjectId, base = objects::kNoObjectId;
    objects::ObjectId escort = objects::kNoObjectId, foe = objects::kNoObjectId, other_foe = objects::kNoObjectId;
    for (const auto& u : b->units()) {
        if (!u.alive) continue;
        b->script_invulnerable(u.id, true);  // the orders are under test, not the fight
        if (st.owner(u.h) != 0) {
            (u.type == type_of(d, "S10_Frigate") ? foe : other_foe) = u.id;
            continue;
        }
        if (u.type == type_of(d, "S10_Frigate")) ship = u.id;
        if (u.type == type_of(d, "S10_Corvette")) escort = u.id;
        if (!u.movable) base = u.id;
    }
    CHECK(base != objects::kNoObjectId);
    CHECK(b->movement().has_unit(ship));
    if (!b->movement().has_unit(ship)) return {};
    CHECK(b->movement().view(ship).has_goal);
    const auto stop = order(Order::Stop, ship);
    for (const Source source : {Source::Player, Source::Network, Source::AI})
        CHECK(host.execute_direct(0, source, stop) == R::Unhandled);
    CHECK(host.execute_direct(1, Source::Script, stop) == R::InvalidUnit);
    const auto issue = [&](const commands::EventData& ev) { return host.execute_direct(0, Source::Script, ev); };
    CHECK(issue(order(Order::HyperspaceAway, ship)) == R::Unhandled);
    CHECK(issue(order(Order::Stop, ship, base)) == R::Malformed);
    CHECK(issue(order(Order::Stop, objects::kNoObjectId)) == R::InvalidUnit);
    CHECK(issue(order(Order::Stop, base)) == R::InvalidUnit);
    CHECK(issue(order(Order::AttackMove, base)) == R::InvalidUnit);
    CHECK(issue(order(Order::AttackMove, ship, 0x7FFFFFFF)) == R::InvalidTarget);
    CHECK(issue(order(Order::AttackMove, ship, objects::kNoObjectId, std::numeric_limits<float>::infinity())) == R::InvalidPosition);
    CHECK(issue(order(Order::AttackMove, ship, objects::kNoObjectId, 0.0f, 1)) == R::Malformed);
    for (const Order kind : {Order::MoveTo, Order::Guard}) {
        CHECK(host.execute_direct(1, Source::Script, order(kind, ship)) == R::InvalidUnit);
        CHECK(issue(order(kind, base)) == R::InvalidUnit);
        CHECK(issue(order(kind, ship, 0x7FFFFFFF)) == R::InvalidTarget);
        CHECK(issue(order(kind, ship, objects::kNoObjectId, std::numeric_limits<float>::quiet_NaN())) == R::InvalidPosition);
    }
    CHECK(issue(order(Order::Guard, ship, objects::kNoObjectId, 0.0f, 1)) == R::Malformed);
    const uint32_t no_threshold = std::bit_cast<uint32_t>(std::numeric_limits<float>::infinity());  // Move_To's threat limit
    CHECK(issue(order(Order::MoveTo, ship, objects::kNoObjectId, 0.0f, no_threshold)) == R::Malformed);
    auto bad = stop;
    bad.set_bytes("data", {});
    CHECK(issue(bad) == R::Malformed);
    const std::vector<uint8_t> group(lua::kLuaOrderPayloadBytes + 4);
    bad.set_bytes("data", group);
    CHECK(issue(bad) == R::Malformed);
    CHECK(b->movement().view(ship).has_goal);
    const auto before = st.position(st.find(ship));
    for (int i = 0; i < 15; ++i) host.tick_once();
    const auto after = st.position(st.find(ship));
    CHECK(before.x != after.x || before.y != after.y);
    CHECK(b->movement().view(ship).has_goal);
    for (int i = 0; i < 10 && phase() != "stopped"; ++i) host.tick_once();
    CHECK(phase() == "stopped");
    CHECK(!b->movement().view(ship).has_goal);

    // #2611: Move_To(object), Turn_To_Face and Attack_Target reach the battle's movement and combat, not the mode's stub.
    namespace ev = commands::ev;
    auto& tm = *host.tactical();
    const auto at = [&](objects::ObjectId id) { return st.position(st.find(id)); };
    const auto run = [&](int ticks) {
        for (int i = 0; i < ticks; ++i) host.tick_once();
    };
    const auto ask = [&](const char* name) {  // the script gives the order; its block's state on that tick
        lua::AiGlobalValue value;
        value.kind = lua::AiGlobalValue::String;
        value.text = name;
        host.global_values()->set("Order", value);
        for (int i = 0; i < 5 && !host.global_values()->get("Order").text.empty(); ++i) host.tick_once();
        CHECK(host.global_values()->get("Order").text.empty());
        return host.global_values()->get("OrderBlock").text;
    };
    const auto off = [&](objects::ObjectId id, Vec3 to) {  // the distance from the unit's goal to a point
        const auto goal = b->movement().view(id).goal;
        return std::hypot(goal.x - to.x, goal.y - to.y);
    };
    const auto bearing_error = [&] {  // degrees between the ship's heading and its escort
        const Vec3 from = at(ship), to = at(escort);
        const float want = std::atan2(to.y - from.y, to.x - from.x) * 57.29578f;
        return std::fabs(std::remainder(b->movement().view(ship).yaw - want, 360.0f));
    };
    // The escort goes to a point the ship is not facing.
    const Vec3 home = at(ship);
    const Vec3 post{home.x > 0 ? home.x - 2500.0f : home.x + 2500.0f, home.y, 0.0f};
    CHECK(issue(order(Order::AttackMove, escort, objects::kNoObjectId, post.x)) == R::None);
    run(700);

    CHECK(ask("move_to_object") == "waiting");
    CHECK(b->movement().view(ship).has_goal && off(ship, at(escort)) < 300.0f);
    CHECK(!tm.order(ship));
    CHECK(ask("stop") == "finished");

    // #2612: Move_To(position) goes to the point, Guard_Target to the unit it guards; each block waits for the move.
    CHECK(ask("move_to_position") == "waiting");
    CHECK(b->movement().view(ship).has_goal && off(ship, at(escort)) < 300.0f);
    CHECK(ask("stop") == "finished");
    CHECK(issue(order(Order::MoveTo, ship, objects::kNoObjectId, home.x, std::bit_cast<uint32_t>(50.0f))) == R::None);
    CHECK(b->movement().view(ship).has_goal);
    (void)ask("stop");
    const Vec3 guard_from = at(ship);
    CHECK(ask("guard_target") == "waiting");
    CHECK(b->movement().view(ship).has_goal);
    run(60);
    CHECK(std::hypot(at(ship).x - at(escort).x, at(ship).y - at(escort).y) <
          std::hypot(guard_from.x - at(escort).x, guard_from.y - at(escort).y));
    // The player takes the ship back: the guard's follow must not fetch it again.
    const objects::ObjectId taken[] = {ship};
    CHECK(b->order_move(tm, 0, taken, home.x, home.y, host.random().synced()) == R::None);
    run(90);
    CHECK(b->movement().view(ship).has_goal && off(ship, home) < 100.0f);
    (void)ask("stop");

    // The attack-move's follow must not outlive the turn: with an AI host it would fly after the moved escort.
    (void)ask("attack_move_object");
    const Vec3 turned_at = at(ship);
    CHECK(ask("turn_to_face") == "waiting");
    CHECK(issue(order(Order::AttackMove, escort, objects::kNoObjectId, -post.x)) == R::None);
    run(400);
    CHECK(std::hypot(at(ship).x - turned_at.x, at(ship).y - turned_at.y) < 200.0f);
    CHECK(ask("turn_to_face") == "waiting" || bearing_error() < 5.0f);
    run(400);
    CHECK(bearing_error() < 5.0f);

    (void)ask("attack_target");
    CHECK(b->combat().ordered_target(ship) == foe);
    CHECK(b->movement().view(ship).has_goal);  // out of range: it closes in
    CHECK(!tm.order(ship));
    (void)ask("stop");

    // A squadron's TEAM object orders its members.
    using Access = TacticalBattleTestAccess;
    CHECK(ask("squad_move") == "waiting");  // until every member has arrived
    std::vector<objects::ObjectId> fighters;
    for (const auto& u : b->units())
        if (u.type == type_of(d, "S10_TIE")) fighters.push_back(u.id);
    CHECK(fighters.size() == 3);
    if (fighters.empty()) return {};
    const objects::ObjectId squad = Access::container_of(*b, fighters.front());
    const auto wire = [](objects::ObjectId id) { return static_cast<uint32_t>(id); };
    for (const auto id : fighters) CHECK(b->movement().view(id).has_goal);
    CHECK(issue(order(Order::Stop, squad)) == R::None);
    for (const auto id : fighters) CHECK(!b->movement().view(id).has_goal);
    host.tick_once();
    host.tick_once();
    CHECK(host.global_values()->get("OrderBlock").text == "finished");
    CHECK(issue(ev::move_to_object(wire(escort), {wire(squad)})) == R::None);
    for (const auto id : fighters) CHECK(b->movement().view(id).has_goal);
    CHECK(issue(ev::attack(wire(foe), {wire(squad)})) == R::None);
    for (const auto id : fighters) CHECK(b->combat().ordered_target(id) == foe);

    // Each refusal has its own reason and leaves the ship alone.
    const auto face = [&](objects::ObjectId id, float angle) {
        commands::EventData e(commands::EventType::Facing);
        e.set_f("angle", angle).set_ids("units", {wire(id)});
        return e;
    };
    const auto move_to = [&](objects::ObjectId target, objects::ObjectId id) { return ev::move_to_object(wire(target), {wire(id)}); };
    const auto attack = [&](objects::ObjectId target, objects::ObjectId id) { return ev::attack(wire(target), {wire(id)}); };
    CHECK(issue(attack(escort, ship)) == R::InvalidTarget);
    for (const auto& e : {face(base, 90.0f), move_to(escort, base)}) CHECK(issue(e) == R::InvalidUnit);  // it cannot move
    for (const auto& e : {face(ship, 90.0f), move_to(escort, ship), attack(escort, ship)})  // another player's unit
        CHECK(host.execute_direct(1, Source::Script, e) == R::InvalidUnit);
    // Other senders keep the host's own path.
    CHECK(host.execute_direct(0, Source::Player, face(ship, 90.0f)) == R::Unhandled);
    CHECK(host.execute_direct(0, Source::AI, attack(foe, ship)) == R::None);
    CHECK(tm.order(ship) && b->combat().ordered_target(ship) == objects::kNoObjectId);
    tm.clear_order(ship);
    Access::kill(*b, tm, other_foe);
    Access::kill(*b, tm, escort);
    CHECK(issue(attack(other_foe, ship)) == R::InvalidTarget);
    CHECK(issue(move_to(escort, ship)) == R::InvalidTarget);
    for (const auto& e : {face(escort, 90.0f), move_to(ship, escort), attack(foe, escort)}) CHECK(issue(e) == R::InvalidUnit);
    CHECK(!b->movement().view(ship).has_goal);
    for (const auto& [text, count] : host.object_scripts()->error_counts()) std::printf("  script error x%d: %s\n", int(count), text.c_str());
    CHECK(host.object_scripts()->error_counts().empty());
    return host.crc_log();
}

void test_object_script_orders() {
    for (const bool with_ai : {false, true}) {
        const auto serial = run_object_script_orders(0, with_ai);
        CHECK(!first_divergence(serial, run_object_script_orders(4, with_ai)).diverged);
    }
}

// #1778: the TR object script cancels the original flight, reads its destination synchronously,
// changes layer and starts a cinematic flight even on a defender which had no arrival.
void test_scripted_arrival(int32_t workers) {
    WorldPatches patches;
    patches.types = [](std::string xml) {
        const std::string from = "<SpaceBehavior>STARSHIP_LOCOMOTOR</SpaceBehavior>";
        xml.replace(xml.find(from), from.size(), "<SpaceBehavior>SIMPLE_SPACE_LOCOMOTOR</SpaceBehavior><Lua_Script>Entry</Lua_Script>"
                                                 "<Space_FOW_Reveal_Range>1500</Space_FOW_Reveal_Range>");
        const std::string behavior = "<Behavior>SELECTABLE, ABILITY_COUNTDOWN</Behavior>";
        xml.replace(xml.find(behavior), behavior.size(), "<Behavior>SELECTABLE, ABILITY_COUNTDOWN, REVEAL</Behavior>");
        return xml;
    };
    patches.data_extra = [](const std::filesystem::path& root) {
        write_file(root / "Data/Scripts/GameObject/Entry.lua", R"(
function Base_Definitions() ServiceRate = 0 end
function main()
    if Get_Game_Mode() ~= "Space" then return end
    Object.Cancel_Hyperspace()
    local x,y,z = Object.Get_Position().Get_XYZ()
    Object.Hide(true)
    Object.Teleport(Create_Position(x,y,z-120))
    Object.Cinematic_Hyperspace_In(1)
end
)");
    };
    const char* const prefix = g_temp_prefix;
    g_temp_prefix = "alamo_sim_battle_story_tests_entry";
    const auto dp = make_data({}, patches);
    g_temp_prefix = prefix;
    const Data& d = *dp;
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    cfg.object_scripts = true;
    SimHost host(d.types, js, cfg);
    host.set_object_script_files(d.files.get());
    auto* gs = host.start_galactic(d.rules, make_setup(d, false));
    CHECK(gs);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.fog = true;
    CampaignBattles battles(host, d.crules, *d.catalog, [](const std::string& name, terrain::MapData& m) {
        if (name != "S10_Space_B") return false;
        m = space_map();
        return true;
    }, opt);
    CHECK(battles.attach(nullptr));
    for (const auto f : gs->fleets_at(2, 1)) CHECK(gs->move_fleet(1, f, 1) == commands::RejectReason::None);
    for (int i = 0; i < 2500 && (!battles.battle() || !battles.battle()->frame()); ++i) host.tick_once();
    auto* b = battles.battle();
    auto* tm = host.tactical();
    CHECK(b && tm);
    if (!b || !tm) return;
    b->set_arrival_hold([] { return true; });
    auto& st = tm->primary();
    const auto frigate = type_of(d, "S10_Frigate");
    bool defender = false, attacker = false;
    for (const auto& r : b->arrivals()) {
        const auto h = st.find(r.id);
        if (st.type(h) != frigate) continue;
        CHECK(r.timer == 25 && r.target.z == -120.0f);
        defender |= st.owner(h) == 0;
        attacker |= st.owner(h) == 1;
    }
    CHECK(defender && attacker);
    // Wait for the opening frigates to reveal the drop area.
    for (int i = 0; i < 126; ++i) host.tick_once();
    objects::ObjectId reserve = objects::kNoObjectId;
    CHECK(b->add_built_reserve(0, frigate, reserve));
    using R = commands::RejectReason;
    const auto bb = tm->bounds();
    R result = R::InvalidPosition;
    for (float y = bb.min.y + 200; y < bb.max.y && result == R::InvalidPosition; y += 250)
        for (float x = bb.min.x + 200; x < bb.max.x && result == R::InvalidPosition; x += 250)
            result = b->order_reinforce(*tm, 0, reserve, x, y, host.random().synced());
    CHECK(result == R::None);
    if (result != R::None || b->arrivals().empty()) return;
    const auto dropped = b->arrivals().back();
    const auto h = st.find(dropped.id);
    CHECK(dropped.reinforce >= 0 && dropped.hide35);
    const auto completions = [&] {
        int count = 0;
        for (const auto& rec : b->records().landings_unloaded())
            if (rec.galactic_id == reserve && rec.units.size() == 1 && rec.units[0] == dropped.id) ++count;
        return count;
    };
    CHECK(completions() == 0);
    const auto remaining = [&] {
        const Vec3 p = st.position(h);
        return std::hypot(p.x - dropped.target.x, p.y - dropped.target.y);
    };
    CHECK(std::fabs(remaining() - 10803.76f) < 0.05f);
    if (workers == 0) {
        // Save between cancellation and delivery. Reload the pre-cancel state first to empty the pending list.
        ByteWriter before, after;
        b->write_part(TacticalBattle::SavePart::State, before);
        CHECK(b->cancel_hyperspace(*tm, dropped.id));
        CHECK(remaining() < 0.01f && completions() == 0);
        b->write_part(TacticalBattle::SavePart::State, after);
        for (auto* w : {&before, &after}) {
            ByteReader reader(w->bytes());
            CHECK(b->read_part(TacticalBattle::SavePart::State, reader));
            b->finalize_load();
        }
    }
    for (int step = 1; step <= 126; ++step) {
        host.tick_once();
        CHECK(completions() == (step == 1 ? 1 : 0));
        if (step == 1) {
            CHECK(std::fabs(remaining() - 10053.76f) < 0.05f);
            CHECK(!(b->combat().flags(dropped.id) & tactical::combat::kUnitInvulnerable));
            CHECK(std::any_of(b->arrivals().begin(), b->arrivals().end(), [&](const auto& r) {
                return r.id == dropped.id && r.composes && r.cinematic && r.timer == 25;
            }));
        }
        if (step == 6) {
            ByteWriter w;
            b->write_part(TacticalBattle::SavePart::State, w);
            ByteReader reader(w.bytes());
            CHECK(b->read_part(TacticalBattle::SavePart::State, reader));
            b->finalize_load();
        }
        if (step == 1 || step == 5 || step == 6 || step == 126) {
            CHECK(b->arrival_hidden(dropped.id) == (step < 6));
            CHECK(!b->arrival_reveal_suspended(dropped.id));
            CHECK(st.position(h).z == dropped.target.z - 120.0f);
        }
        if (step == 20 || step == 21 || step == 126) {
            int sounds = 0;
            for (const auto& e : b->records().hyperspace_sfx()) sounds += e.id == dropped.id;
            CHECK(sounds == (step >= 21 ? 1 : 0));
        }
    }
    CHECK(completions() == 0 && !b->movement_locked(dropped.id));
    CHECK(remaining() < 0.01f && b->arrivals().empty());
    for (const int delay : {26, 27, 30}) {
        const auto before = st.position(h);
        CHECK(b->cinematic_hyperspace_in(*tm, dropped.id, delay));
        CHECK(!b->arrival_reveal_suspended(dropped.id));
        for (int i = 1; i < delay; ++i) host.tick_once();
        CHECK(b->movement_locked(dropped.id));
        CHECK(b->arrival_reveal_suspended(dropped.id));
        CHECK(std::fabs(remaining() - 10803.76f) < 0.05f);
        host.tick_once();
        CHECK(std::fabs(remaining() - 10053.76f) < 0.05f);
        if (delay == 30) {
            for (int timer = 26; timer < 120; ++timer) host.tick_once();
            CHECK(b->arrival_reveal_suspended(dropped.id));
            host.tick_once();
            CHECK(!b->arrival_reveal_suspended(dropped.id));
        }
        CHECK(b->cancel_hyperspace(*tm, dropped.id));
        CHECK(!b->movement_locked(dropped.id) && !b->arrival_reveal_suspended(dropped.id));
        const auto restored = st.position(h);
        CHECK(before.x == restored.x && before.y == restored.y && before.z == restored.z && completions() == 0);
    }
    CHECK(b->hyperspace_out(dropped.id, 1, true));
    CHECK(!b->cancel_hyperspace(*tm, dropped.id));
    CHECK(b->hyperspace().departing(dropped.id));
    CHECK(!b->cinematic_hyperspace_in(*tm, dropped.id, 1));
}

void test_story_victory_rewards(const Data& d) {
    const StoryRewardRun r = run_story_rewards(d);
    std::printf("  story rewards: held %d / %d at start, monitor hold %d, resumed at %u, declared 0x%x for %d (silent %d) at %u, "
                "end %u\n    %s\n    %s\n",
                r.held_at_start ? 1 : 0, r.hold_at_start ? 1 : 0, r.hold, r.resume_frame, static_cast<unsigned>(r.declared_type),
                r.declared_player, r.silent ? 1 : 0, r.win_frame, r.end_frame, r.summary.c_str(), r.log.c_str());
    CHECK(r.started && r.held_at_start && r.hold_at_start && r.hold == 1);
    CHECK(r.resumed && r.resume_frame > 30 && r.resume_frame < 120);
    CHECK(r.declared_type == galactic::kVictoryStory && r.declared_player == 1 && r.silent);
    CHECK(r.win_frame > 300 && r.ended && r.end_frame == r.win_frame + 30);
    CHECK(r.summary.find("winner Underworld, victory 16, retreated Empire") != std::string::npos);
    CHECK(r.log.find("Unable to find faction Nobody to force victory") != std::string::npos);
    CHECK(r.plots == std::vector<TacticalPlots>({{2, "Story_Plots_VOther_Tac.xml"}, {0, "Story_Plots_VTac.xml"}}));
    test_arrival_hold();
    test_object_script_orders();
    test_scripted_arrival(0);
    test_scripted_arrival(4);
}

// the galactic plot set's ENABLE_VICTORY / VICTORY act on the galactic monitor (GalacticSim::victory_hold,
// galactic::check_victory): two holds at 0 s, one release and a Param1-less no-op at 1 s, an unknown faction at 2 s
// (logged), VICTORY Underworld at 3 s: the hold is released and the campaign ends for the Underworld 210 frames later. The
// human Empire's Credits_Accrued 0 would win at its next credit change without the hold (tested in add_credits);
// under the hold the test is deferred, and VICTORY releases every level without replaying it. A prereq-less ELAPSED 0
// fires at its second T9 (tick 2, StoryModel::tick_timer, legacy docs/re/A2I_T01_FRAME_ORDER.md §6).
void test_galactic_story_victory(const Data& d) {
    const fs::path x = d.root / "Data/XML";
    write_file(x / "Story_Plots_GVic.xml", "<Story_Mode_Plots><Active_Plot>Story_GVic.xml</Active_Plot></Story_Mode_Plots>\n");
    const auto ev = [](const char* name, const char* sec, const char* reward, const char* p1) {
        std::string s = std::string(" <Event Name=\"") + name + "\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>" + sec +
                        "</Event_Param1><Reward_Type>" + reward + "</Reward_Type>";
        if (p1) s += std::string("<Reward_Param1>") + p1 + "</Reward_Param1>";
        return s + "</Event>\n";
    };
    write_file(x / "Story_GVic.xml", "<Story>\n" + ev("H1", "0", "ENABLE_VICTORY", "0") + ev("H2", "0", "ENABLE_VICTORY", "0") +
                                         ev("R1", "1", "ENABLE_VICTORY", "1") + ev("N1", "1", "ENABLE_VICTORY", nullptr) +
                                         ev("Bad", "2", "VICTORY", "Nobody") + ev("Win", "3", "VICTORY", "Underworld") + "</Story>\n");
    DirectoryProvider files(path_to_utf8(d.root));
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, make_setup(d, false));
    CHECK(gs != nullptr);
    if (!gs) return;
    galactic::VictoryRules rules;
    rules.human.conditions = {galactic::VictoryCondition::CreditsAccrued};
    gs->set_victory_rules(rules);
    CHECK(!galactic::check_victory(*gs).finished());  // nothing is polled; no credit change yet
    StoryStart st;
    st.files = &files;
    st.plot_sets = {{0, "Story_Plots_GVic.xml"}};
    CHECK(host.start_story(st, nullptr));
    int32_t max_hold = 0, hold_after_release = -1;
    int32_t victory_frame = -1, end_frame = -1;
    bool won_early = false, deferred = false;
    for (uint64_t t = 0; t < 600 && end_frame < 0; ++t) {
        host.tick_once();
        max_hold = std::max(max_hold, gs->victory_hold());
        if (max_hold == 2 && hold_after_release < 0 && gs->victory_hold() == 1) hold_after_release = 1;
        if (max_hold == 0) {
            CHECK(t < 2);  // the 0 s holds are up by tick 2
            continue;
        }
        if (!deferred) {  // a credit change under the hold: Credits_Accrued is queued, nothing is declared
            gs->add_credits(0, 0.0f, false);
            deferred = gs->victory_deferred().size() == 1 && gs->victory_claims().empty();
            CHECK(deferred);
        }
        const galactic::VictoryResult v = galactic::check_victory(*gs);
        if (victory_frame < 0 && !gs->victory_claims().empty()) victory_frame = gs->victory_claims()[0].frame;
        if (v.finished()) {
            if (v.winner != 1 || v.how != galactic::VictoryCondition::StoryTriggered) won_early = true;
            end_frame = gs->frame();
        }
    }
    std::string lua;
    if (host.story())
        for (const std::string& m : host.story()->lua_messages()) lua += m + "; ";
    std::printf("  galactic story victory: max hold %d, after release %d, claim at %d, campaign end at %d (hold %d)\n    %s\n", max_hold,
                hold_after_release, victory_frame, end_frame, gs->victory_hold(), lua.c_str());
    CHECK(max_hold == 2 && hold_after_release == 1 && !won_early && gs->victory_hold() == 0);
    CHECK(victory_frame > 0 && end_frame == victory_frame + 210 && gs->victory_claims().size() == 1 &&
          gs->victory_claims()[0].type == galactic::GalacticSim::kVictoryStoryClaim && gs->victory_claims()[0].player == 1);
    CHECK(galactic::victory_outcome(*gs, 0) == -1 && galactic::victory_outcome(*gs, 1) == 1);
    CHECK(gs->victory_deferred().size() == 1);  // VICTORY released the holds without the replay
    CHECK(lua.find("Unable to find faction Nobody to force victory") != std::string::npos);
}

// a1j t05 (A1_READINGS §31.7, BT §1.4 step 2): 0x2be640 skips the space/land state machines while the story block holds
// (a linked battle record waits and the local player is in a queued conflict); the paused query 0x4b2360 freezes the
// galactic frame. The record is raised by hand here (no story), the Underworld fleet flies C -> B against the human
// Empire: its conflict stays queued, nothing is voted, fought or auto-resolved and the frame stands still until the flag
// is cleared; then the conflict runs as usual.
void test_story_block_host(const Data& d) {
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, make_setup(d, false));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 300;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Space_B") return false;
                                m = space_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    CHECK(!uf.empty());
    if (uf.empty()) return;
    CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    uint64_t t = 0;
    // [port] the host releases a flag that has no conflict to wait for at its battle hook, so it is raised again before
    // every tick until the fleet's conflict holds it.
    for (; t < 2000 && !gs->story_block(); ++t) {
        if (!gs->linked_battle_pending()) gs->queue_linked_battle();
        host.tick_once();
    }
    CHECK(gs->story_block() && battles.conflicts().space_queue().size() == 1);
    const int32_t frozen = gs->frame();
    for (int i = 0; i < 200; ++i) host.tick_once();
    CHECK(gs->frame() == frozen && gs->paused());
    CHECK(battles.conflicts().state() == galactic::ConflictState::Idle && battles.conflicts().space_queue().size() == 1);
    CHECK(!battles.battle() && battles.battles_fought() == 0 && battles.conflicts().log().empty());
    gs->clear_linked_battle();
    bool started = false;
    for (int i = 0; i < 600 && !started; ++i) {
        host.tick_once();
        started = battles.battle() != nullptr;
    }
    CHECK(started && gs->frame() > frozen);
    std::printf("  story block: queued at tick %" PRIu64 ", frame %d frozen for 200 ticks, battle started after the flag cleared\n",
                t, frozen);
}

// #815: one wiring of the battle script hooks. Wired with no battle (no hook runs; only the slots are set), each VM gets
// exactly its column of battle_script_hook_table(), and the table keeps today's sets: 56 hooks for story and AI VMs alike,
// 14 more for the story VMs, 7 more with object scripts (including opportunity_fire_changed and order_finished,
// which the AI VMs also get). The fog library adds 3 rows: 2 for both, 1 story-only.
// The table records why each story or object-script hook missing from AI VMs is absent.
void test_battle_script_hook_table() {
    const std::span<const BattleScriptHookRow> table = battle_script_hook_table();
    const auto qualified = [](const lua::BridgeHookInfo& h) { return std::string(h.bridge) + "." + h.name; };
    for (size_t i = 0; i < table.size(); ++i) {  // every row a real hook, once
        bool known = table[i].name.starts_with("FogScriptHooks.");
        for (const lua::BridgeHookInfo& h : lua::bridge_hook_table()) known = known || qualified(h) == table[i].name;
        CHECK(known);
        for (size_t j = 0; j < i; ++j) CHECK(table[j].name != table[i].name);
    }
    for (const BattleVm vm : {BattleVm::Story, BattleVm::ObjectScripts, BattleVm::Ai}) {
        lua::ObjectBridge b;
        lua::ScriptHooks k;
        BattleScriptHookSource src;
        src.battle = [] { return static_cast<TacticalBattle*>(nullptr); };
        src.mode = [] { return static_cast<TacticalMode*>(nullptr); };
        src.id_of = [](objects::ObjectHandle) { return objects::kNoObjectId; };
        src.move_to = [](objects::ObjectHandle, Vec3) { return false; };
        src.resume_hyperspace_in = [] {};
        src.battle_planet_corruption = [] { return -1; };
        src.prevent_ai_usage = [](objects::ObjectHandle, bool) { return lua::PreventAiResult::NoAiPlayer; };
        src.evaluate_player = [](std::string_view, int32_t, double&) { return false; };
        src.evaluate_object = [](std::string_view, int32_t, objects::ObjectHandle, double&) { return false; };
        src.fog_set_globals = [](bool, bool) {};
        BattleScriptHookSlots slots{b, k};
        lua::FogScriptHooks f;
        slots.fog = &f;
        wire_battle_script_hooks(vm, std::move(src), slots);
        lua::BridgeHookSets sets;
        sets.objects = {&b};
        sets.hooks = {&k};
        size_t wired = 0;
        for (const BattleScriptHookRow& row : table) {
            const bool want = battle_script_hook_wire(vm, row.name) != HookWire::none;
            bool got = false;
            if (!row.name.starts_with("FogScriptHooks.")) {
                got = lua::bridge_hook_wired(sets, row.name);
            } else {
                got = row.name == "FogScriptHooks.object" ? static_cast<bool>(f.object)
                      : row.name == "FogScriptHooks.object_hidden" ? static_cast<bool>(f.object_hidden)
                      : row.name == "FogScriptHooks.set_globals" ? static_cast<bool>(f.set_globals) : true;
            }
            if (got != want) std::printf("  %.*s: wired %d, table %d\n", static_cast<int>(row.name.size()), row.name.data(), got, want);
            CHECK(got == want);
            wired += want ? 1 : 0;
        }
        for (const lua::BridgeHookInfo& h : lua::bridge_hook_table()) {  // nothing outside the table
            const std::string q = qualified(h);
            if (!lua::bridge_hook_wired(sets, q)) continue;
            bool listed = false;
            for (const BattleScriptHookRow& row : table) listed = listed || row.name == q;
            if (!listed) std::printf("  %s: wired, not in the table\n", q.c_str());
            CHECK(listed);
        }
        const size_t want_count = vm == BattleVm::Story ? 74 : vm == BattleVm::ObjectScripts ? 81 : 64;
        std::printf("  %s VMs: %zu hooks\n", vm == BattleVm::Story ? "story" : vm == BattleVm::ObjectScripts ? "object-script" : "AI", wired);
        CHECK(wired == want_count);
    }
    // #816 (#808's classification): the parity gaps wired for the AI VMs (ship_name already was, outside the table) ...
    const std::string_view wired_for_ai[] = {"ObjectBridge.ship_name", "ObjectBridge.container_of", "ObjectBridge.contents_of",
                                             "ScriptWeaponHooks.station_readiness", "ScriptWeaponHooks.station_fire",
                                             "ScriptGalacticHooks.battle_planet_corruption"};
    for (const std::string_view h : wired_for_ai) CHECK(battle_script_hook_wire(BattleVm::Ai, h) != HookWire::none);
    CHECK(battle_script_hook_wire(BattleVm::Ai, "ScriptGalacticHooks.battle_planet_corruption") == HookWire::host);
    // ... and the rest left unwired with #808's reason
    const std::string_view no_ai_caller[] = {"ObjectBridge.invulnerable_changed", "ScriptCombatHooks.can_garrison_fire",
                                             "ObjectBridge.anim_frame", "ObjectBridge.has_model", "ObjectBridge.prevent_ai_usage",
                                             "ObjectBridge.spawn_facing", "ScriptMovementHooks.resume_hyperspace_in",
                                             "ScriptMovementHooks.cancel_hyperspace", "ScriptMovementHooks.cinematic_hyperspace_in",
                                             "ScriptMovementHooks.cinematic_arrival",
                                             "ScriptMovementHooks.request_retreat",  // #1880
                                             "ObjectBridge.spawn_from_pool",  // #1175
                                             "ObjectBridge.reinforce", "ObjectBridge.reinforcement_done"};  // #1174
    for (const std::string_view h : no_ai_caller) {
        CHECK(battle_script_hook_wire(BattleVm::Ai, h) == HookWire::none);
        CHECK(battle_script_hook_wire(BattleVm::ObjectScripts, h) != HookWire::none);
        for (const BattleScriptHookRow& row : table)
            if (row.name == h) CHECK(row.ai_unwired_reason == kNoShippedAiCaller);
    }
    // every hook the story or object-script VMs get and the AI VMs do not carries a reason; a wired one none
    size_t story_not_ai = 0;
    for (const BattleScriptHookRow& row : table) {
        const bool gap = battle_script_hook_wire(BattleVm::ObjectScripts, row.name) != HookWire::none &&
                         battle_script_hook_wire(BattleVm::Ai, row.name) == HookWire::none;
        story_not_ai += gap ? 1 : 0;
        if (gap != !row.ai_unwired_reason.empty()) std::printf("  %.*s: reason %s\n", static_cast<int>(row.name.size()), row.name.data(), gap ? "missing" : "on a wired row");
        CHECK(gap == !row.ai_unwired_reason.empty());
    }
    CHECK(story_not_ai == 17);  // the fourteen above, fog globals and the two direct AI perception hooks
    CHECK(battle_script_hook_wire(BattleVm::Ai, "ScriptMovementHooks.move_to") == HookWire::host);
    CHECK(battle_script_hook_wire(BattleVm::Story, "ScriptMovementHooks.move_to") == HookWire::battle);
    CHECK(battle_script_hook_wire(BattleVm::Story, "ObjectBridge.no_such_hook") == HookWire::none);
}

void test_story_battle(const Data& d) {
    const fs::path x = d.root / "Data/XML";
    write_file(x / "Story_Plots_S10.xml", "<Story_Mode_Plots><Active_Plot>Story_S10.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_S10.xml",
               "<Story>\n"
               " <Event Name=\"Go_Space\"><Event_Type>STORY_SPACE_TACTICAL</Event_Type><Event_Param1>Story_Plots_S10_Tac.xml</Event_Param1></Event>\n"
               " <Event Name=\"Won_Space\"><Event_Type>STORY_WIN_BATTLES</Event_Type><Event_Param1>1</Event_Param1><Event_Param2>SPACE</Event_Param2></Event>\n"
               " <Event Name=\"Lost_Space\"><Event_Type>STORY_LOSE_BATTLES</Event_Type><Event_Param1>1</Event_Param1><Event_Param2>SPACE</Event_Param2></Event>\n"
               "</Story>\n");
    write_file(x / "Story_Plots_S10_Tac.xml",
               "<Story_Mode_Plots><Lua_Script>Story_S10_Tac</Lua_Script><Active_Plot>Story_S10_Tac.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_S10_Tac.xml",
               "<Story>\n"
               // L1/S4 wave 2b (legacy docs/re/SCRIPT_GAPS.md §4.2 / §4.5): VICTORY names one faction (empty never fires);
               // TACTICAL_DESTROY needs the dead type in Param1.
               " <Event Name=\"Victory_E\"><Event_Type>STORY_VICTORY</Event_Type><Event_Param1>Empire</Event_Param1></Event>\n"
               " <Event Name=\"Victory_U\"><Event_Type>STORY_VICTORY</Event_Type><Event_Param1>Underworld</Event_Param1></Event>\n"
               " <Event Name=\"Victory_Never\"><Event_Type>STORY_VICTORY</Event_Type></Event>\n"
               " <Event Name=\"First_Kill\"><Event_Type>STORY_TACTICAL_DESTROY</Event_Type>"
               "<Event_Param1>S10_Frigate, S10_Corvette, S10_Star_Base_1</Event_Param1></Event>\n"
               " <Event Name=\"Script_Saw\"><Event_Type>STORY_AI_NOTIFICATION</Event_Type><Event_Param2>TAC_SCRIPT</Event_Param2></Event>\n"
               // fog follow-up (legacy docs/re/FOG_OF_WAR.md §6): the map centre is fogged for the Empire (no REVEAL units in this
               // data) until the script's FogOfWar.Reveal; that fires Fog_Point, whose ENABLE_FOW 0 reward switches
               // the battle's fog off. Units without TEAM / HIDE_WHEN_FOGGED are never hidden: Fog_Object fires at once.
               " <Event Name=\"Script_Fog\"><Event_Type>STORY_AI_NOTIFICATION</Event_Type><Event_Param2>FOG_CELLS</Event_Param2></Event>\n"
               " <Event Name=\"Fog_Point\"><Event_Type>STORY_FOG_POSITION_REVEAL</Event_Type><Event_Param1>0, 0, 0</Event_Param1>"
               "<Reward_Type>ENABLE_FOW</Reward_Type><Reward_Param1>0</Reward_Param1></Event>\n"
               " <Event Name=\"Fog_Object\"><Event_Type>STORY_FOG_OBJECT_REVEAL</Event_Type><Event_Param1>S10_Corvette</Event_Param1></Event>\n"
               "</Story>\n");
    write_file(d.root / "Data/Scripts/Story/Story_S10_Tac.lua",
               // q6: main's first resume is at load (legacy docs/re/STORY.md §8 item 9), so the reveal waits a few services: the
               // battle's fog must be seen on before ENABLE_FOW 0 switches it off.
               "function Base_Definitions() ServiceRate = 0.1 done = false revealed = false waits = 0 end\n"
               "function main() while true do\n"
               "  if not done then local f = Find_First_Object('S10_Frigate')\n"
               "    if f then local h = f.Get_Hull() if h > 0 and h <= 1 then Story_Event('TAC_SCRIPT') end\n"
               "      f.Activate_Ability('POWER_TO_WEAPONS', true) done = true end\n"
               "  elseif waits < 3 then waits = waits + 1\n"
               "  elseif not revealed then local f = Find_First_Object('S10_Frigate') local p = Find_Player('Empire')\n"
               "    if f and p then cells = FogOfWar.Reveal(p, f, 20000) revealed = true\n"
               "      if cells then Story_Event('FOG_CELLS') end end end\n"
               "  coroutine.yield(true) end end\n");
    DirectoryProvider files(path_to_utf8(d.root));
    const StoryRun a = run_story_battle(d, files, 0);
    const StoryRun b = run_story_battle(d, files, 4);
    for (const auto& m : a.lua) std::printf("  lua: %s\n", m.c_str());
    auto fired = [&a](const char* ev) { return a.log.find(std::string(" ") + ev + " ") != std::string::npos; };
    std::printf("  story battle: %zu log bytes, Lua activations %u, identical for 0 / 4 workers: %s\n", a.log.size(), a.activations,
                a.log == b.log ? "yes" : "NO");
    CHECK(a.lua.empty() && a.activations > 0);
    // no Full binding reads a hook the real story / object-script / AI bridges leave unset.
    for (const std::string& u : a.unwired) std::printf("  unwired: %s\n", u.c_str());
    CHECK(a.hooks_checked && a.unwired.empty());
    // L1/S4 wave 2b feeds: movement transitions (UNIT_ARRIVED / FULL_STOP) and reserve deployments (REINFORCE).
    auto count = [&a](const char* k) {
        size_t n = 0;
        for (size_t p = a.log.find(k); p != std::string::npos; p = a.log.find(k, p + 1)) ++n;
        return n;
    };
    std::printf("  wave 2b feeds: TacUnitArrived %zu, TacFullStop %zu, TacReinforced %zu, TacBaseDestroyed %zu\n", count("TacUnitArrived"),
                count("TacFullStop"), count("TacReinforced"), count("TacBaseDestroyed"));
    CHECK(count("TacUnitArrived") + count("TacFullStop") > 0);
    CHECK(fired("Go_Space") && (fired("Victory_E") != fired("Victory_U")) && !fired("Victory_Never") && fired("First_Kill") &&
          fired("Script_Saw") && (fired("Won_Space") || fired("Lost_Space")));
    CHECK(a.log.find("BattleStarted") != std::string::npos && a.log.find("BattleEnded") != std::string::npos &&
          a.log.find("TacDestroyed") != std::string::npos);
    CHECK(!a.log.empty() && a.log == b.log);
    const StoryRun parent = run_story_battle(d, files, 0, {{0, "Story_Plots_S10.xml"}}, StoryBattleContext::Campaign);
    CHECK(parent.log.find("BattleEnded") != std::string::npos);
    CHECK(parent.parent_target == 1 && !parent.parent_after);  // S10_B; gone with the battle
    // #2662: the story sweep's direct map has no parent conflict, even with a planet hint and a resolver.
    const StoryRun direct = run_story_battle(d, files, 0, {{0, "Story_Plots_S10.xml"}}, StoryBattleContext::DirectMap);
    CHECK(!direct.tactical_plots.empty());
    CHECK(direct.parent_target == -1 && !direct.parent_after);
    // Every player's galactic plots get the battle's start (0x32e5f0, 0x455710 [H]): the neutral player's name plots too, for
    // that player.
    CHECK(a.tactical_player == 0 && a.tactical_plots == std::vector<TacticalPlots>({{0, "Story_Plots_S10_Tac.xml"}}));
    const StoryRun bystander = run_story_battle(d, files, 0, {{2, "Story_Plots_S10.xml"}});
    CHECK(bystander.tactical_player == 0 && bystander.tactical_plots == std::vector<TacticalPlots>({{2, "Story_Plots_S10_Tac.xml"}}));
    CHECK(bystander.log.find(" Go_Space ") != std::string::npos && bystander.log.find(" Script_Saw ") != std::string::npos);
    write_file(x / "Story_Plots_S10_Other.xml", "<Story_Mode_Plots><Active_Plot>Story_S10_Other.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_S10_Other.xml",
               "<Story><Event Name=\"Other_Space\"><Event_Type>STORY_SPACE_TACTICAL</Event_Type>"
               "<Event_Param1>Story_Plots_S10_Missing.xml</Event_Param1></Event></Story>\n");
    const DirectoryProvider both(path_to_utf8(d.root));
    const StoryRun first = run_story_battle(d, both, 0, {{2, "Story_Plots_S10_Other.xml"}, {0, "Story_Plots_S10.xml"}});
    CHECK(first.log.find(" Other_Space ") != std::string::npos);
    CHECK(first.tactical_player == 0 && first.tactical_plots == std::vector<TacticalPlots>({{0, "Story_Plots_S10_Tac.xml"}}));
    // fog follow-up: FogOfWar.Reveal from the tactical script -> STORY_FOG_POSITION_REVEAL -> ENABLE_FOW 0.
    std::printf("  fog: Script_Fog %d, Fog_Point %d, Fog_Object %d, FOW active seen %d / off seen %d\n", fired("Script_Fog") ? 1 : 0,
                fired("Fog_Point") ? 1 : 0, fired("Fog_Object") ? 1 : 0, a.fog_on_seen ? 1 : 0, a.fog_off_seen ? 1 : 0);
    CHECK(fired("Script_Fog") && fired("Fog_Point") && fired("Fog_Object"));
    CHECK(a.fog_on_seen && a.fog_off_seen);
}

// #2671: a human with a campaign AI and no orders. The tactical story shares the galaxy's player world.
void test_story_perception() {
    const char* prefix = g_temp_prefix;
    g_temp_prefix = "alamo_story_perception";
    const auto data = make_data({}, {.types = [](std::string xml) {
        // Player force sums the threat grid's UNIT_AI list.
        xml.insert(xml.find("STARSHIP_LOCOMOTOR"), "UNIT_AI, ");
        return xml;
    }});
    g_temp_prefix = prefix;
    const Data& d = *data;
    const auto x = d.root / "Data/XML";
    write_file(x / "Galaxy.xml", "<Story_Mode_Plots><Lua_Script>Story_Galaxy</Lua_Script><Active_Plot>Launch.xml</Active_Plot></Story_Mode_Plots>");
    write_file(x / "Launch.xml", R"(<Story>
        <Event Name="Launch"><Event_Type>STORY_SPACE_TACTICAL</Event_Type><Event_Param1>Battle.xml</Event_Param1></Event>
        <Event Name="Restored"><Event_Type>STORY_AI_NOTIFICATION</Event_Type><Event_Param2>RESTORED</Event_Param2></Event>
    </Story>)");
    write_file(x / "Battle.xml", "<Story_Mode_Plots><Lua_Script>Story_Battle</Lua_Script><Active_Plot>Force.xml</Active_Plot></Story_Mode_Plots>");
    write_file(x / "Force.xml", R"(<Story>
        <Event Name="Alive"><Event_Type>STORY_AI_NOTIFICATION</Event_Type><Event_Param2>ALIVE</Event_Param2></Event>
        <Event Name="Defeated"><Event_Type>STORY_AI_NOTIFICATION</Event_Type><Event_Param2>DEFEATED</Event_Param2></Event>
    </Story>)");
    write_file(d.root / "Data/Scripts/Story/Story_Galaxy.lua", R"(
function Base_Definitions() ServiceRate = 0.1 end
function main()
    while true do
        if EvaluatePerception("Galaxy", Find_Player("Empire")) == 2 then Story_Event("RESTORED") end
        coroutine.yield(true)
    end
end
)");
    write_file(d.root / "Data/Scripts/Story/Story_Battle.lua", R"(
function Base_Definitions() ServiceRate = 0.1 end
function main()
    local p = Find_Player("Empire")
    while true do
        if Evaluate_In_Galactic_Context("Galaxy", p) == 1 and
           EvaluatePerception("Constant", Find_Player("Underworld")) == 7 and
           EvaluatePerception("Unbound", p) == nil and EvaluatePerception("Constant", Find_Player("Neutral")) == nil then
            local defeat = EvaluatePerception("Survival_Defeat", p)
            if defeat == 0 then Story_Event("ALIVE") end
            if defeat == 1 then Story_Event("DEFEATED") end
        end
        coroutine.yield(true)
    end
end
)");
    DirectoryProvider files(path_to_utf8(d.root));
    ai::AiDefinitions defs;
    defs.add_players("<AIPlayerType><Name>None</Name></AIPlayerType>", "None.xml");
    ai::EquationSet equations;
    equations.add("Survival_Defeat", "Variable_Self.Force == 0.0");
    equations.add("Unbound", "Variable_Target.Health");
    equations.add("Constant", "7.0");
    equations.add("Galaxy", "Variable_Self.Planets");
    equations.link();
    struct Galaxy final : ai::TokenResolver {
        bool ended = false;
        bool resolve(const ai::EvalContext& ctx, const ai::TokenRef&, double& value) const override {
            value = ctx.target < 0 && ended ? 2 : ctx.target;
            return true;
        }
        bool implements(ai::Root, std::span<const ai::TokenId>, const ai::TokenTable&) const override { return true; }
    } tokens;
    auto setup = std::make_shared<TacticalAiSetup>();
    setup->defs = &defs;
    setup->equations = &equations;
    setup->files = &files;
    setup->ai_type = [](int32_t p, const galactic::GalacticSim&) { return std::string(p == 1 ? "None" : ""); };
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.tactical_ai = setup;
    opt.galactic_resolver = [&tokens]() -> const ai::TokenResolver* { return &tokens; };
    opt.has_galactic_ai = [](int32_t p) { return p == 0 || p == 1; };
    SaveFile save;
    auto run = [&](int workers, bool reload) -> CrcLog {
        tokens.ended = false;
        jobs::JobSystem js(jobs::JobSystemConfig{workers});
        SimConfig cfg;
        cfg.players = 4;
        cfg.story_crc = true;
        SimHost host(d.types, js, cfg);
        auto* gs = host.start_galactic(d.rules, make_setup(d, false));
        CHECK(gs);
        if (!gs) return {};
        CHECK(host.start_story({.files = &files, .plot_sets = {{0, "Galaxy.xml"}}}));
        host.story()->player_world()->set_perception({&equations, &tokens}, {});
        CampaignBattles battles(host, d.crules, *d.catalog, [](const std::string&, terrain::MapData& m) {
            m = space_map();
            return true;
        }, opt);
        CHECK(battles.attach());
        std::string why;
        if (reload) {
            CHECK(host.load(save, &why));
        } else {
            for (auto fleet : gs->fleets_at(2, 1)) CHECK(gs->move_fleet(1, fleet, 1) == commands::RejectReason::None);
        }
        while (host.frame() < 550) {
            host.tick_once();
            if (!battles.battle()) continue;
            const auto frame = battles.battle()->frame();
            if (frame == 60 && workers == 0) CHECK(host.save(save, &why));
            if (frame == 120) {
                const auto* parent = host.story()->player_world()->tactical_galactic();
                CHECK(parent && parent->target == 1);
                CHECK(sweep_prepare_battle(host, battles, 0, 1, 0));
            }
            if (frame == 220) {
                CHECK(sweep_end_battle(host, battles, 1));
                tokens.ended = true;
            }
        }
        const auto log = host.story()->log_text("perception");
        for (const auto& msg : host.story()->lua_messages()) std::printf("perception: %s\n", msg.c_str());
        CHECK(log.find(" Restored ") != std::string::npos);
        CHECK(host.story()->lua_messages().empty());
        CHECK(log.find(" Alive ") < log.find(" Defeated ") && log.find(" Defeated ") != std::string::npos);
        CHECK(!host.story()->player_world()->tactical_galactic());
        return host.crc_log();
    };
    for (bool lane : {false, true}) {
        setup->ai_lane = lane;
        const CrcLog serial = run(0, false);
        CHECK(!serial.records.empty());
        CHECK(!first_divergence(serial, run(4, false)).diverged);
        const auto resumed = run(4, true);
        CHECK(!resumed.records.empty() && resumed.records.size() < serial.records.size() &&
              std::equal(resumed.records.rbegin(), resumed.records.rend(), serial.records.rbegin()));
    }
}

// --- S4 (owner: S4 agent): the remaining S4 event sources in story land battles (s4_types data; docs/re/
// legacy docs/re/L1_S4_REMAINING.md §3.5, §4). The human Empire defends S10_B (its galactic plot's STORY_LAND_TACTICAL loads
// Story_Plots_S4_Tac.xml, so the Empire is the tactical plot player = the "local player"); commands go through SimHost's
// order hook (a stand-in for apps/game's router):
//   battle-load screen: STORY_LOAD_TACTICAL_MAP (galactic, planet S10_B, land) -> SET_TACTICAL_MAP S4_Land_Alt replaces
//                    the battle's map (the loader records the name it was asked for)
//   battle frame 5   Select the Empire troopers + MoveToPosition onto the capture post -> STORY_COMMAND_UNIT
//   battle frame 40  Select one trooper + Escort another                              -> STORY_GUARD_UNIT
//   battle frame 20  Garrison (52) of the last trooper (placed nearest the bunker; the first one, at the back
//                    of the column, now turns in place before its move - the corner pass's corridor test - and reached
//                    the bunker too late for the post's capture window; frame 20, not 60 - stopped beside
//                    the post facing away, the trooper turns on the move (CloseEnoughAngleForMoveStart 180, MOVEMENT
//                    §3.5.2 A / C.7) in a loop, and from frame 60 it took the bunker 10 frames before the Underworld came
//                    within 300 of the post, too late for its 30-frame capture) into the neutral bunker (also a capture
//                    point) -> approach, 30-frame
//                    entering, STORY_GARRISON_UNIT; rule (b) makes the bunker the Empire's -> STORY_CAPTURE_STRUCTURE
//   60 frames inside: Garrison (52) with garrison = 0x3FFFFF (leave)
//   battle frame 80  battles.change_owner on the Underworld hero: STORY_CAPTURE_HERO still never fires (§4.3)
//   the troopers on the post capture it (1 s, countdown 0)                -> STORY_CAPTURE_STRUCTURE (Param2 Empire)
// The corruption runs make the Underworld human (a mission needs a non-AI corrupter) and start its Kidnapping corruption
// at S10_B (CampaignMissions::start_corruption with its orbit ground units, or the hero alone): a land battle with
// Story_Plots_S4_Mission.xml -> STORY_CORRUPTION_TACTICAL_COMPLETE / _FAILED by the winner; the Piracy option of S10_A
// (no mission) then applies at once. In the plain run the AI Underworld's Piracy at S10_A applies directly too.
struct S4Run {
    std::string log;
    std::vector<std::string> lua, battles, maps;
    CrcLog crc;
    bool garrison_flag = false, left = false, readded = false, bunker_taken = false, post_taken = false;
    bool fire_query = false, can_query = false, hero_changed = false, contained = false;
    // a1f t07 (attack_sensor runs): the neutral sensor is a combat unit and a capture point, untouched by the target scan;
    // the attack order on it is refused (relation 2), so it stays alive and a capture point.
    bool sensor_combat = false, sensor_point = false, sensor_untouched = false, sensor_killed = false, sensor_point_removed = false;
    int attack_order = -1;
    float sensor_health = -1.0f;  // last health fraction seen
    uint32_t garrisoned_frames = 0;
    int mission = -1, piracy = -1;
    int32_t winner = -2;
    std::vector<CampaignMissions::CorruptionSpeechNote> speech;  // #62 t05: the corruption speech feed at the end
    size_t mission_units = 99;          // galactic units in the mission battle's request (start + reserve)
    uint64_t mission_tick = 0, battle_tick = 0;
    int32_t corruption_b = -2, corruption_a = -2;
    float credits_before = -1.0f, credits_after = -1.0f;
    // #51 t04: the "battles" chunk written and read back while a battle is pending across a tick (a galactic save taken
    // between the SET_TACTICAL_MAP override and the battle start), and the started battle's story_map flag.
    bool pending_saved = false, pending_reloaded = false, story_map = false;
    bool pending_old_refused = false;  // #961: the chunk stamped with versions 1-5 is refused, the warnings name it
};

terrain::MapData s4_map(bool sensor = false) {
    terrain::MapData m = land_map();
    auto place = [&m](const char* type, float x, float y, uint32_t owner) {
        terrain::ObjectPlacement p;
        p.type_crc = name_crc(type);
        p.owner = owner;
        p.position[0] = x;
        p.position[1] = y;
        m.objects.push_back(p);
    };
    // REMAINING_GAPS §3.3: placements keep their map owner (player id): the post and the bunker belong to the neutral
    // player (2) of this galaxy.
    // Everything faces +x: the defenders' row runs along y, and so does the bunker's door side.
    place("Defending Forces Position", 900.0f, 660.0f, 0);  // the defenders' anchor (marker, no type needed)
    place("S4_Post", 900.0f, 660.0f, 2);                    // on the defender anchor
    place("S4_Bunker", 900.0f, 700.0f, 2);                  // among the defenders' first row
    if (sensor) place("S4_Sensor", 940.0f, 660.0f, 2);      // next to the defenders, neutral
    return m;
}

// The "battles" chunk of a corruption mission waiting for its push: the mission's fields sit on both sides of the tactical AI
// log and the battle in flight. Everything but the request in the middle is spelled out here.
bool pending_mission_chunk_order(std::span<const uint8_t> chunk, const CampaignBattles& battles, uint64_t triggers_seen) {
    ByteWriter head;
    head.u32(6).u32(battles.battles_fought()).boolean(true).boolean(true).boolean(false).boolean(false);  // fog, auto-resolve, direct
    head.u8(static_cast<uint8_t>(CampaignMissions::CorruptionStart::Refused));  // no corruption command was given
    head.u32(static_cast<uint32_t>(battles.log().size()));
    for (const std::string& l : battles.log()) head.str(l);
    const auto mission = [&head](uint32_t planet, int32_t player, int8_t type, const char* plots) {
        head.u32(planet).i32(player).u8(static_cast<uint8_t>(type)).u8(static_cast<uint8_t>(galactic::ConflictKind::Land)).str(plots);
    };
    head.u32(1);
    mission(1, 1, 2, "Story_Plots_S4_Mission.xml");
    mission(kInvalidPlanet, -1, -1, "");  // no mission battle runs yet
    head.boolean(true).u64(0);            // LINK_TACTICAL entries consumed
    head.u32(0).u8(1);                    // no tactical AI log; the battle in flight is pending

    ByteWriter tail;
    tail.boolean(false).boolean(false).str("corruption: mission").u8(0);  // no record, no banner, its log prefix, no resolution
    tail.u32(0).u64(triggers_seen);                                       // the last-invade vector went into the battle
    tail.u8(1).u32(kInvalidPlanet).i32(-1).str("").str("").u32(galactic::kNoIndex).str("");  // the cleared record
    tail.boolean(false).i32(1).boolean(false).boolean(false);
    tail.u8(static_cast<uint8_t>(galactic::LinkedResolution::DestroyAi)).boolean(true).boolean(true).boolean(false).u8(0xFF);
    tail.i32(1).boolean(true).boolean(false).boolean(false).boolean(false).boolean(false);  // P9 = 1, no hold, no overlays
    tail.boolean(true).boolean(false);  // the next battle end skips its dialog; none has yet
    const auto& h = head.bytes();
    const auto& t = tail.bytes();
    return chunk.size() > h.size() + t.size() && std::equal(h.begin(), h.end(), chunk.begin()) &&
           std::equal(t.begin(), t.end(), chunk.end() - static_cast<std::ptrdiff_t>(t.size()));
}

// corruption: 0 none, 1 mission, 2 hero alone, 3 mission with no Underworld unit near S10_B; attack_sensor: the map gets a neutral S4_Sensor and the Empire
// troopers only attack it (frame 60), no other scripted orders.
S4Run run_s4_battle(const Data& d, const FileProvider& files, int32_t workers, int corruption, bool attack_sensor = false) {
    using R = commands::RejectReason;
    using T = commands::EventType;
    S4Run out;
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    cfg.story_crc = true;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup setup = make_setup(d, true);
    setup.forces.push_back({1, 2, type_of(d, "S4_Hero")});  // an Underworld named hero rides along
    if (corruption) {  // a corruption mission needs a non-AI corrupting player (§4.5)
        setup.players[1].human = true;
        setup.players[1].ai = false;
    }
    galactic::GalacticSim* gs = host.start_galactic(d.rules, setup);
    CHECK(gs != nullptr);
    if (!gs) return out;
    StoryStart st;
    st.files = &files;
    st.plot_sets = {{0, "Story_Plots_S4.xml"}};
    std::vector<std::string> diag;
    CHECK(host.start_story(st, &diag));
    for (const auto& m : diag) std::printf("  story diag: %s\n", m.c_str());
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    // a corruption mission brings no galactic unit and the victory monitor tests only when a
    // victory-relevant object leaves a player, so the synthetic mission (no plot VICTORY) ends at the time limit, where
    // the defender holds [port]; kept short so the galaxy is back before the piracy step at tick 2700.
    opt.battle.max_frames = corruption ? 1200 : 6000;
    opt.battle.skip_human_units = corruption == 0;  // the corruption runs let the stand-in fight for both sides
    opt.battle.land_capture_countdown = 0.0f;
    std::vector<std::string>* maps = &out.maps;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [maps, attack_sensor](const std::string& name, terrain::MapData& m) {
                                maps->push_back(name);
                                if (name != "S10_Land_B" && name != "S4_Land_Alt") return false;
                                m = s4_map(attack_sensor);
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    // apps/game battle_orders.cpp stand-in: MoveToPosition / Escort of the issuer's selection into the battle.
    host.set_order_hook([&battles](SimHost& h, uint8_t p, const commands::EventData& ev, const std::vector<objects::ObjectId>& sel) {
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = h.tactical();
        if (!b || !tm) return R::Unhandled;
        SimRng& rng = h.random().synced();
        if (ev.type() == T::MoveToPosition) return b->order_move(*tm, p, sel, ev.f("x"), ev.f("y"), rng);
        if (ev.type() == T::Escort) return b->order_move_to_object(*tm, p, sel, static_cast<objects::ObjectId>(ev.u("target")), rng);
        return R::Unhandled;
    });
    std::vector<objects::ObjectHandle> up;
    for (objects::ObjectHandle h : gs->planets()[2].surface)
        if (gs->store().owner(h) == 1) up.push_back(h);
    CHECK(gs->launch_units(1, 2, up) == R::None);
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    CHECK(!uf.empty());
    // GRC 1.1: a human's hop needs the target's raw revealed byte - set by the galactic pre-step of the first frame
    // (auto-reveal spread from the held planets).
    if (gs->players()[1].human) {  // the hop gate reads the local player's (0) bytes; S10_B is held by player 0
        for (int i = 0; i < 4 && !gs->planet_revealed_raw(1); ++i) host.tick_once();
        CHECK(gs->planet_revealed_raw(1));
    }
    if (!uf.empty() && corruption != 3) CHECK(gs->move_fleet(1, uf[0], 1) == R::None);
    bool invaded = false;
    std::vector<objects::ObjectId> troopers;
    objects::ObjectId bunker = objects::kNoObjectId, post = objects::kNoObjectId, sensor = objects::kNoObjectId;
    const objects::TypeIndex trooper_t = d.types.resolve_name("S10_Trooper");
    for (uint64_t t = 0; t < 3000; ++t) {
        const uint64_t triggers_seen = host.story()->triggers().size();  // the battle hook runs before the tick's story service
        host.tick_once();
        // GRC 4.3: early enough for the 5 s gain (150 galactic frames) to complete and raise CORRUPTION_CHANGED.
        if (t >= 2700 && host.modes().depth() == 1 && out.piracy < 0) {
            out.corruption_b = gs->planets()[1].corruption;
            // S10_A's Piracy option has no mission: applied directly (AI or human corrupter) as a 5 s timed gain (GRC 4.3).
            out.piracy = static_cast<int>(battles.missions().start_corruption(0, 1, 1));
            out.corruption_a = gs->corruption_transition_active(0) ? gs->effective_corruption_type(0) : int8_t{-2};
        }
        if (corruption == 3 && !invaded && host.modes().depth() == 1) {  // the linked start needs no unit in orbit
            CHECK(gs->fleets_at(1, 1).empty());
            out.credits_before = gs->credits(1);
            out.mission = static_cast<int>(battles.missions().start_corruption(1, 1, 2));
            out.credits_after = gs->credits(1);
            out.mission_tick = host.frame();
            invaded = true;
        }
        // Only a battle accepted inside the hook (the linked corruption mission) is still pending between ticks: a
        // conflict accepted in the mode update is pushed by the same tick's hook.
        if (!out.pending_saved && battles.battle_pending()) {
            ByteWriter w;
            battles.write_state(w);
            CHECK(pending_mission_chunk_order(w.bytes(), battles, triggers_seen));
            {  // #961: only version 6 is read (1-5 were read before): each older stamp is refused before anything changes
                std::vector<std::string> warnings;
                alamo::log::set_sink([&warnings](alamo::log::Level level, std::string_view channel, std::string_view message) {
                    if (level == alamo::log::Level::Warn && channel == "save") warnings.emplace_back(message);
                });
                out.pending_old_refused = w.bytes().size() > 4 && w.bytes()[0] == 6;
                for (uint8_t v = 1; v < 6; ++v) {
                    std::vector<uint8_t> older = w.bytes();
                    older[0] = v;
                    ByteReader ro(older);
                    out.pending_old_refused = out.pending_old_refused && !battles.read_state(ro);
                }
                alamo::log::set_sink(nullptr);
                out.pending_old_refused = out.pending_old_refused && warnings.size() == 5;
                for (size_t k = 0; k < warnings.size(); ++k)
                    out.pending_old_refused = out.pending_old_refused && warnings[k].find("battles") != std::string::npos &&
                                              warnings[k].find("save version " + std::to_string(k + 1) + ";") != std::string::npos &&
                                              warnings[k].find("reads only version 6") != std::string::npos;
            }
            ByteReader r(w.bytes());
            out.pending_reloaded = battles.read_state(r);  // the pending battle's map is loaded again (maps[1])
            out.pending_saved = true;
        }
        if (!out.battle_tick && battles.battle()) {
            out.battle_tick = host.frame();
            out.story_map = battles.battle()->request().story_map;
            out.mission_units = 0;
            for (const galactic::BattleForces& bf : battles.conflicts().active_request().forces) out.mission_units += bf.start.size() + bf.reserve.size();
        }
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) {
                if (corruption) {
                    std::vector<objects::ObjectHandle> ground;
                    for (objects::ObjectHandle h : gs->fleets()[f[0]].contents)
                        if (gs->store().alive(h) && gs->rules().types[gs->store().type(h)].kind == galactic::UnitKind::GroundUnit)
                            ground.push_back(h);
                    if (corruption == 2) {  // only the hero goes in: the defenders should win
                        std::vector<objects::ObjectHandle> hero;
                        for (objects::ObjectHandle h : ground)
                            if (gs->store().type(h) == d.types.resolve_name("S4_Hero")) hero.push_back(h);
                        ground = hero;
                    }
                    CHECK(battles.missions().start_corruption(1, 1, 5) == CampaignMissions::CorruptionStart::Refused);  // no Bribery option
                    CHECK(battles.missions().start_corruption(1, 0, 2) == CampaignMissions::CorruptionStart::Refused);  // own planet
                    out.credits_before = gs->credits(1);
                    out.mission = static_cast<int>(battles.missions().start_corruption(1, 1, 2, ground));
                    out.credits_after = gs->credits(1);
                } else {
                    CHECK(gs->invade(1, 1, {}) == R::None);
                }
                invaded = true;
            }
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (b && tm) {
            const objects::ObjectStore& s = tm->primary();
            if (troopers.empty()) {
                for (objects::ObjectHandle h : s.owned_by(0))
                    if (s.alive(h) && s.type(h) == trooper_t && b->movement().has_unit(s.id(h))) troopers.push_back(s.id(h));
                for (objects::ObjectHandle h : s.all_objects()) {
                    if (s.type(h) == d.types.resolve_name("S4_Bunker")) bunker = s.id(h);
                    if (s.type(h) == d.types.resolve_name("S4_Post")) post = s.id(h);
                    if (s.type(h) == d.types.resolve_name("S4_Sensor")) sensor = s.id(h);
                }
            }
            const uint32_t f = b->frame();
            if (attack_sensor) {  // a1f t07
                if (troopers.empty() || sensor == objects::kNoObjectId) continue;
                const tactical::combat::CombatSystem& c = b->combat();
                if (f == 2) {
                    out.sensor_combat = c.has_unit(sensor) && c.alive(sensor) && c.max_health(sensor) > 0.0f;
                    out.sensor_point = b->captures() && b->captures()->is_point(sensor);
                }
                if (f == 60) {  // the troopers stood next to it for 60 frames: the target scan never picked it
                    out.sensor_untouched = out.sensor_combat && c.health(sensor) == c.max_health(sensor);
                    out.attack_order = static_cast<int>(b->order_attack(*tm, 0, troopers, sensor, host.random().synced()));
                }
                if (out.sensor_combat && c.alive(sensor)) out.sensor_health = c.health(sensor) / c.max_health(sensor);
                if (out.sensor_combat && !out.sensor_killed && !c.alive(sensor)) out.sensor_killed = true;
                if (out.sensor_killed && b->captures() && !b->captures()->is_point(sensor)) out.sensor_point_removed = true;
                continue;
            }
            if (std::getenv("S4_DEBUG") && (f % 50) == 1 && !troopers.empty()) {
                for (const objects::ObjectId id : troopers) {
                    const objects::ObjectHandle h = s.find(id);
                    if (!s.alive(h)) continue;
                    const Vec3 p = s.position(h);
                    std::printf("   f%u trooper %d at %.0f,%.0f goal %d holder %d pending %d\n", f, id, static_cast<double>(p.x),
                                static_cast<double>(p.y), b->movement().has_unit(id) ? b->movement().view(id).has_goal : -1,
                                b->garrison_holder_of(id), b->garrison().pending_holder(id));
                }
                if (bunker != objects::kNoObjectId && post != objects::kNoObjectId)
                    std::printf("   f%u bunker owner %d; post owner %d progress %.2f\n", f, s.owner(s.find(bunker)), s.owner(s.find(post)),
                                b->captures() ? static_cast<double>(b->captures()->progress(post)) : 0.0);
            }
            auto ids = [](std::initializer_list<objects::ObjectId> l) {
                std::vector<uint32_t> w;
                for (const objects::ObjectId id : l) w.push_back(static_cast<uint32_t>(id));
                return w;
            };
            if (!corruption && troopers.size() >= 4) {
                if (f == 5) {
                    std::vector<uint32_t> all;
                    for (const objects::ObjectId id : troopers) all.push_back(static_cast<uint32_t>(id));
                    commands::EventData sel(T::Select);
                    sel.set_ids("ids", all);
                    host.submit(0, sel);
                    commands::EventData mv(T::MoveToPosition);
                    mv.set_f("x", 900.0f).set_f("y", 660.0f).set_f("z", 0.0f);
                    host.submit(0, mv);
                } else if (f == 40) {
                    commands::EventData sel(T::Select);
                    sel.set_ids("ids", ids({troopers[1]}));
                    host.submit(0, sel);
                    commands::EventData es(T::Escort);
                    es.set("target", static_cast<uint32_t>(troopers[2]));
                    host.submit(0, es);
                } else if (f == 20) {
                    out.can_query = b->can_garrison(troopers.back(), bunker) && !b->can_garrison(troopers.back(), post) &&
                                    b->can_garrison_fire(bunker) && b->contained_by(troopers.back()) == objects::kNoObjectId;
                    commands::EventData g(T::Garrison);
                    g.set("unit", static_cast<uint32_t>(troopers.back())).set("garrison", static_cast<uint32_t>(bunker));
                    host.submit(0, g);
                }
                // battle host: the hero is no longer the attacker's lead unit (TACTICAL_GAPS §4.2 land split: the lead is the
                // first non-hero, the hero waits in the reserve) - capture it once it is on the map (frame >= 80).
                if (f >= 80 && !out.hero_changed)
                    for (objects::ObjectHandle h : s.owned_by(1))
                        if (s.alive(h) && s.type(h) == d.types.resolve_name("S4_Hero") && !out.hero_changed) out.hero_changed = battles.change_owner(h, 0);
                if (b->garrison_holder_of(troopers.back()) == bunker && bunker != objects::kNoObjectId) {
                    ++out.garrisoned_frames;
                    out.garrison_flag = (b->combat().flags(troopers.back()) & tactical::combat::kUnitGarrisoned) != 0 &&
                                        !b->movement().has_unit(troopers.back());
                    out.fire_query = b->can_garrison_fire(troopers.back()) && b->garrisoned_units(bunker).size() == 1;
                    out.contained = b->contained_by(troopers.back()) == bunker;
                    out.bunker_taken = out.bunker_taken || s.owner(s.find(bunker)) == 0;
                    if (out.garrisoned_frames == 60) {
                        commands::EventData g(T::Garrison);
                        g.set("unit", static_cast<uint32_t>(troopers.back())).set("garrison", commands::kNoObject);
                        host.submit(0, g);
                    }
                } else if (out.garrisoned_frames >= 60 && !out.left) {
                    out.left = true;
                    out.readded = b->movement().has_unit(troopers.back()) &&
                                  (b->combat().flags(troopers.back()) & tactical::combat::kUnitGarrisoned) == 0 &&
                                  b->contained_by(troopers.back()) == objects::kNoObjectId;
                }
                if (post != objects::kNoObjectId) out.post_taken = out.post_taken || s.owner(s.find(post)) == 0;
            }
        }
    }
    if (corruption)
        for (const galactic::ConflictLogEntry& e : battles.conflicts().log())
            if (e.how == 2) out.winner = e.winner;
    if (host.story()) {
        out.log = host.story()->log_text("S4 story battle");
        out.lua = host.story()->lua_messages();
    }
    out.battles = battles.log();
    out.speech.assign(battles.missions().corruption_speech().begin(), battles.missions().corruption_speech().end());
    out.crc = host.crc_log();
    return out;
}

// #62 t05: the corruption speech feed of an S4 run, as "kind planet player type" lines (C commencing, S success, F failure).
std::vector<std::string> speech_lines(const S4Run& r) {
    std::vector<std::string> out;
    for (const CampaignMissions::CorruptionSpeechNote& n : r.speech) {
        const char k = n.kind == CampaignMissions::CorruptionSpeechNote::Kind::Commencing ? 'C'
                       : n.kind == CampaignMissions::CorruptionSpeechNote::Kind::Success  ? 'S'
                                                                                          : 'F';
        out.push_back(std::string(1, k) + " " + std::to_string(n.planet) + " " + std::to_string(n.player) + " " + std::to_string(n.type));
    }
    return out;
}

void test_s4_battle(const Data& d) {
    const fs::path x = d.root / "Data/XML";
    write_file(x / "Story_Plots_S4.xml", "<Story_Mode_Plots><Active_Plot>Story_S4.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_S4.xml",
               "<Story>\n"
               " <Event Name=\"Go_Land\"><Event_Type>STORY_LAND_TACTICAL</Event_Type><Event_Param1>Story_Plots_S4_Tac.xml</Event_Param1></Event>\n"
               // legacy docs/re/L1_S4_REMAINING.md §4.4: Param1 planets, Param3 GROUND / SPACE; the reward fills the land map slot.
               " <Event Name=\"Map_Hook\"><Event_Type>STORY_LOAD_TACTICAL_MAP</Event_Type><Event_Param1>S10_B</Event_Param1>"
               "<Event_Param3>GROUND</Event_Param3><Reward_Type>SET_TACTICAL_MAP</Reward_Type><Reward_Param1>S4_Land_Alt</Reward_Param1>"
               "<Reward_Param2>GROUND</Reward_Param2></Event>\n"
               " <Event Name=\"Map_Space_Never\"><Event_Type>STORY_LOAD_TACTICAL_MAP</Event_Type><Event_Param1>S10_B</Event_Param1>"
               "<Event_Param3>SPACE</Event_Param3></Event>\n"
               // Param2 entry 0: the first S4_Hero object of the galactic store must be at the battle planet (it rides in the
               // invading fleet); no S10_Corvette exists in the land setup.
               " <Event Name=\"Map_Hero\"><Event_Type>STORY_LOAD_TACTICAL_MAP</Event_Type><Event_Param1>S10_B</Event_Param1>"
               "<Event_Param2>S4_Hero</Event_Param2></Event>\n"
               " <Event Name=\"Map_Hero_Never\"><Event_Type>STORY_LOAD_TACTICAL_MAP</Event_Type><Event_Param1>S10_B</Event_Param1>"
               "<Event_Param2>S10_Corvette</Event_Param2></Event>\n"
               // legacy docs/re/SCRIPT_GAPS.md §4.7: Param1 planets, Param2 the corruption keyword (default any).
               " <Event Name=\"Corrupt_Done\"><Event_Type>STORY_CORRUPTION_TACTICAL_COMPLETE</Event_Type><Event_Param1>S10_B</Event_Param1>"
               "<Event_Param2>KIDNAPPING</Event_Param2></Event>\n"
               " <Event Name=\"Corrupt_Failed\"><Event_Type>STORY_CORRUPTION_TACTICAL_FAILED</Event_Type><Event_Param1>S10_B</Event_Param1></Event>\n"
               " <Event Name=\"Corrupt_Wrong_Type\"><Event_Type>STORY_CORRUPTION_TACTICAL_COMPLETE</Event_Type><Event_Param1>S10_B</Event_Param1>"
               "<Event_Param2>BRIBERY</Event_Param2></Event>\n"
               " <Event Name=\"Pirated\"><Event_Type>STORY_CORRUPTION_CHANGED</Event_Type><Event_Param1>S10_A</Event_Param1>"
               "<Event_Param2>PIRACY</Event_Param2></Event>\n"
               "</Story>\n");
    write_file(x / "Story_Plots_S4_Tac.xml", "<Story_Mode_Plots><Active_Plot>Story_S4_Tac.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_S4_Tac.xml",
               "<Story>\n"
               " <Event Name=\"Commanded\"><Event_Type>STORY_COMMAND_UNIT</Event_Type><Event_Param1>S10_Trooper</Event_Param1></Event>\n"
               " <Event Name=\"Commanded_Near_Post\"><Event_Type>STORY_COMMAND_UNIT</Event_Type><Event_Param1>S10_Trooper</Event_Param1>"
               "<Event_Param2>S4_Post</Event_Param2><Event_Param3>300</Event_Param3></Event>\n"
               " <Event Name=\"Commanded_Far_Never\"><Event_Type>STORY_COMMAND_UNIT</Event_Type><Event_Param1>S10_Trooper</Event_Param1>"
               "<Event_Param2>S4_Bunker</Event_Param2><Event_Param3>10</Event_Param3></Event>\n"
               " <Event Name=\"Commanded_Frigate_Never\"><Event_Type>STORY_COMMAND_UNIT</Event_Type><Event_Param1>S10_Frigate</Event_Param1></Event>\n"
               " <Event Name=\"Guarded\"><Event_Type>STORY_GUARD_UNIT</Event_Type><Event_Param1>S10_Trooper</Event_Param1>"
               "<Event_Param2>S10_Trooper</Event_Param2></Event>\n"
               " <Event Name=\"Guard_Bunker_Never\"><Event_Type>STORY_GUARD_UNIT</Event_Type><Event_Param1>S10_Trooper</Event_Param1>"
               "<Event_Param2>S4_Bunker</Event_Param2></Event>\n"
               " <Event Name=\"Garrisoned\"><Event_Type>STORY_GARRISON_UNIT</Event_Type><Event_Param1>S10_Trooper</Event_Param1></Event>\n"
               " <Event Name=\"Garrison_Enemy_Never\"><Event_Type>STORY_GARRISON_UNIT</Event_Type><Event_Param1>S10_Trooper</Event_Param1>"
               "<Event_Param3>FILTER_ENEMY_ONLY</Event_Param3></Event>\n"
               // §4.2: Param1 structure types AND Param2 the new owner's faction; an empty Param2 never fires.
               " <Event Name=\"Post_Captured\"><Event_Type>STORY_CAPTURE_STRUCTURE</Event_Type><Event_Param1>S4_Post</Event_Param1>"
               "<Event_Param2>Empire</Event_Param2></Event>\n"
               " <Event Name=\"Bunker_Captured\"><Event_Type>STORY_CAPTURE_STRUCTURE</Event_Type><Event_Param1>S4_Bunker</Event_Param1>"
               "<Event_Param2>Empire</Event_Param2></Event>\n"
               " <Event Name=\"Capture_No_Faction_Never\"><Event_Type>STORY_CAPTURE_STRUCTURE</Event_Type><Event_Param1>S4_Post</Event_Param1></Event>\n"
               " <Event Name=\"Capture_Wrong_Faction_Never\"><Event_Type>STORY_CAPTURE_STRUCTURE</Event_Type><Event_Param1>S4_Post</Event_Param1>"
               "<Event_Param2>Underworld</Event_Param2></Event>\n"
               // §4.3: no dispatcher in 1.121.
               " <Event Name=\"Hero_Captured_Never\"><Event_Type>STORY_CAPTURE_HERO</Event_Type><Event_Param1>S4_Hero</Event_Param1>"
               "<Event_Param3>FILTER_NONE</Event_Param3></Event>\n"
               "</Story>\n");
    write_file(x / "Story_Plots_S4_Mission.xml", "<Story_Mode_Plots><Active_Plot>Story_S4_Mission.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_S4_Mission.xml",
               "<Story>\n"
               " <Event Name=\"Mission_Won_U\"><Event_Type>STORY_VICTORY</Event_Type><Event_Param1>Underworld</Event_Param1></Event>\n"
               " <Event Name=\"Mission_Won_E\"><Event_Type>STORY_VICTORY</Event_Type><Event_Param1>Empire</Event_Param1></Event>\n"
               "</Story>\n");
    DirectoryProvider files(path_to_utf8(d.root));
    const S4Run a = run_s4_battle(d, files, 0, 0);
    for (const auto& m : a.lua) std::printf("  lua: %s\n", m.c_str());
    for (const auto& m : a.battles) std::printf("  %s\n", m.c_str());
    auto fired_in = [](const std::string& log, const char* ev) { return log.find(std::string(" ") + ev + " ") != std::string::npos; };
    auto fired = [&a, &fired_in](const char* ev) { return fired_in(a.log, ev); };
    auto count = [&a](const char* k) {
        size_t n = 0;
        for (size_t p = a.log.find(k); p != std::string::npos; p = a.log.find(k, p + 1)) ++n;
        return n;
    };
    std::printf("  S4 feeds: TacUnitCommanded %zu, TacUnitGuarding %zu, TacGarrisoned %zu, TacStructureCaptured %zu, LoadTacticalMap %zu; maps",
                count("TacUnitCommanded"), count("TacUnitGuarding"), count("TacGarrisoned"), count("TacStructureCaptured"),
                count("LoadTacticalMap"));
    for (const std::string& m : a.maps) std::printf(" %s", m.c_str());
    std::printf("\n  garrison: inside %u frames, flag %d, fire %d, queries %d, contained %d, left %d, re-added %d, bunker taken %d, post taken %d\n",
                a.garrisoned_frames, a.garrison_flag ? 1 : 0, a.fire_query ? 1 : 0, a.can_query ? 1 : 0, a.contained ? 1 : 0,
                a.left ? 1 : 0, a.readded ? 1 : 0, a.bunker_taken ? 1 : 0, a.post_taken ? 1 : 0);
    CHECK(a.lua.empty());
    CHECK(fired("Go_Land") && fired("Map_Hook") && fired("Map_Hero") && !fired("Map_Space_Never") && !fired("Map_Hero_Never"));
    CHECK(a.maps.size() == 1 && a.maps[0] == "S4_Land_Alt");  // SET_TACTICAL_MAP replaced S10_Land_B
    CHECK(!a.pending_saved && a.story_map);  // pushed in the tick that accepted it: no pending window
    CHECK(fired("Commanded") && fired("Commanded_Near_Post") && !fired("Commanded_Far_Never") && !fired("Commanded_Frigate_Never"));
    CHECK(fired("Guarded") && !fired("Guard_Bunker_Never"));
    CHECK(fired("Garrisoned") && !fired("Garrison_Enemy_Never"));
    CHECK(fired("Post_Captured") && fired("Bunker_Captured") && !fired("Capture_No_Faction_Never") && !fired("Capture_Wrong_Faction_Never"));
    CHECK(a.hero_changed && !fired("Hero_Captured_Never"));
    CHECK(a.garrisoned_frames >= 60 && a.garrison_flag && a.fire_query && a.can_query && a.contained && a.left && a.readded &&
          a.bunker_taken && a.post_taken);
    // The AI Underworld's corruption applies directly (no mission option at S10_A anyway).
    CHECK(a.piracy == static_cast<int>(CampaignMissions::CorruptionStart::Applied) && a.corruption_a == 1 && fired("Pirated"));
    CHECK(speech_lines(a) == std::vector<std::string>{"S 0 1 1"});  // #62 t05: a direct corruption speaks its success
    // Determinism: the story log and the per-tick CRCs (story system included) for 0 / 1 / 4 / 15 workers.
    for (const int32_t w : {1, 4, 15}) {
        const S4Run b = run_s4_battle(d, files, w, 0);
        CHECK(b.log == a.log && !first_divergence(a.crc, b.crc).diverged);
    }
    // a map-placed neutral SELECTABLE capture structure (Secondary_Abandoned_Sensor stand-in) is a battle combat
    // unit as well as a capture point; the target scan skips the Is_Neutral player's objects (TACTICAL_COMBAT §2.2), so
    // the Empire troopers next to it leave it alone. S7 t30 (TACTICAL_COMBAT §2.10): the Neutral player is relation 2, so
    // the human attack order is refused too (the attack cursor needs relation 1): the sensor is never damaged and stays a
    // capture point (taken by presence, not by attack).
    {
        const S4Run s = run_s4_battle(d, files, 0, 0, true);
        std::printf("  neutral sensor: combat %d, capture point %d, untouched %d, attack order %d, health %.2f, killed %d, point removed %d\n",
                    s.sensor_combat ? 1 : 0, s.sensor_point ? 1 : 0, s.sensor_untouched ? 1 : 0, s.attack_order,
                    static_cast<double>(s.sensor_health), s.sensor_killed ? 1 : 0, s.sensor_point_removed ? 1 : 0);
        for (const auto& m : s.battles) std::printf("  %s\n", m.c_str());
        CHECK(s.sensor_combat && s.sensor_point && s.sensor_untouched);
        CHECK(s.attack_order == static_cast<int>(commands::RejectReason::InvalidTarget) && !s.sensor_killed && s.sensor_health == 1.0f &&
              !s.sensor_point_removed);
        const S4Run s4 = run_s4_battle(d, files, 4, 0, true);
        CHECK(!first_divergence(s.crc, s4.crc).diverged);
    }
    // Corruption mission (human Underworld).
    const S4Run c = run_s4_battle(d, files, 0, 1);
    for (const auto& m : c.battles) std::printf("  %s\n", m.c_str());
    std::printf("  corruption: mission %d (credits %.0f -> %.0f), winner %d, B corruption %d, A piracy %d; Corrupt_Done %d, Corrupt_Failed %d\n",
                c.mission, static_cast<double>(c.credits_before), static_cast<double>(c.credits_after), c.winner, c.corruption_b, c.piracy,
                fired_in(c.log, "Corrupt_Done") ? 1 : 0, fired_in(c.log, "Corrupt_Failed") ? 1 : 0);
    CHECK(c.mission == static_cast<int>(CampaignMissions::CorruptionStart::MissionQueued) && c.credits_after == c.credits_before - 500.0f);
    CHECK(c.winner == 0 || c.winner == 1);
    CHECK(fired_in(c.log, c.winner == 1 ? "Mission_Won_U" : "Mission_Won_E"));
    CHECK(fired_in(c.log, "Corrupt_Done") == (c.winner == 1) && fired_in(c.log, "Corrupt_Failed") == (c.winner != 1));
    CHECK(!fired_in(c.log, "Corrupt_Wrong_Type"));
    if (c.winner == 1) CHECK(c.corruption_b == 2);
    CHECK(c.log.find("CorruptionMission") != std::string::npos);
    CHECK(c.piracy == static_cast<int>(CampaignMissions::CorruptionStart::Applied) && fired_in(c.log, "Pirated"));
    CHECK(c.mission_units == 0);  // not sandbox, the map and the mission plots supply every unit
    // #62 t05: the mission battle's push (Commencing), its end by the winner, then S10_A's direct Piracy (Success).
    CHECK((speech_lines(c) == std::vector<std::string>{"C 1 1 2", c.winner == 1 ? "S 1 1 2" : "F 1 1 2", "S 0 1 1"}));
    // no Underworld unit anywhere near S10_B - the mission starts at once through the linked record (BT §2.9.3,
    // L1_S4_REMAINING §4.5), its battle is pushed at the next hook and the mission's story events follow its winner.
    const S4Run n = run_s4_battle(d, files, 0, 3);
    for (const auto& m : n.battles) std::printf("  %s\n", m.c_str());
    std::printf("  corruption, no units in orbit: mission %d (tick %" PRIu64 ", battle tick %" PRIu64 ", galactic units %zu), winner %d\n",
                n.mission, n.mission_tick, n.battle_tick, n.mission_units, n.winner);
    CHECK(n.mission == static_cast<int>(CampaignMissions::CorruptionStart::MissionQueued) && n.credits_after == n.credits_before - 500.0f);
    CHECK(n.battle_tick == n.mission_tick + 1 && n.mission_units == 0 && (n.winner == 0 || n.winner == 1));
    CHECK(n.log.find("CorruptionMission") != std::string::npos);
    CHECK(fired_in(n.log, "Corrupt_Done") == (n.winner == 1) && fired_in(n.log, "Corrupt_Failed") == (n.winner != 1));
    bool started_line = false;
    for (const std::string& m : n.battles) started_line = started_line || m == "corruption: mission land started";
    CHECK(started_line);
    // #51 t04: the linked mission waits one tick pending with the SET_TACTICAL_MAP override; the "battles" chunk written and
    // read back then loads the map again and keeps the story_map flag, so the battle-load screen is still the Mission pair.
    CHECK(n.pending_saved && n.pending_reloaded && n.pending_old_refused && n.story_map);
    CHECK(n.maps.size() == 2 && n.maps[0] == "S4_Land_Alt" && n.maps[1] == "S4_Land_Alt");
    const S4Run c4 = run_s4_battle(d, files, 4, 1);
    CHECK(c4.log == c.log && !first_divergence(c.crc, c4.crc).diverged);
    // The mission with the hero alone: the defenders win -> _FAILED, no corruption.
    const S4Run f = run_s4_battle(d, files, 0, 2);
    std::printf("  corruption, hero alone: mission %d, winner %d, B corruption %d; Corrupt_Done %d, Corrupt_Failed %d\n", f.mission,
                f.winner, f.corruption_b, fired_in(f.log, "Corrupt_Done") ? 1 : 0, fired_in(f.log, "Corrupt_Failed") ? 1 : 0);
    // the mission starts through the linked record (not sandbox): no galactic unit enters, so the units the
    // test picks no longer matter; the story events follow the winner.
    CHECK(f.mission == static_cast<int>(CampaignMissions::CorruptionStart::MissionQueued) && (f.winner == 0 || f.winner == 1));
    CHECK(fired_in(f.log, "Corrupt_Failed") == (f.winner != 1) && fired_in(f.log, "Corrupt_Done") == (f.winner == 1) &&
          (f.winner == 1 ? f.corruption_b == 2 : f.corruption_b == -1));
    CHECK(speech_lines(f).size() >= 2 && speech_lines(f)[0] == "C 1 1 2" && speech_lines(f)[1] == (f.winner == 1 ? "S 1 1 2" : "F 1 1 2"));
    // Int-final: the human corruption command (SpecialAbility kind 6) through the command stream -> start_corruption.
    {
        uint32_t dd = 0, pp = 0;
        int8_t tt = -1;
        CHECK(read_corruption_command(corruption_command(0x12345u, 0x2468u, 6), dd, pp, tt) && dd == 0x12345u && pp == 0x2468u && tt == 6);
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        SimHost host(d.types, js, SimConfig{});
        galactic::GalacticSetup setup = make_setup(d, true);
        setup.forces.push_back({1, 2, type_of(d, "S4_Hero")});
        galactic::GalacticSim* gs = host.start_galactic(d.rules, setup);
        CHECK(gs != nullptr);
        if (gs) {
            CampaignBattleOptions opt;
            CampaignBattles battles(host, d.crules, *d.catalog, [](const std::string&, terrain::MapData&) { return false; }, opt);
            CHECK(battles.attach());
            objects::ObjectHandle hero{};
            for (objects::ObjectHandle h : gs->planets()[2].surface)
                if (gs->store().alive(h) && gs->store().type(h) == d.types.resolve_name("S4_Hero")) hero = h;
            CHECK(gs->store().alive(hero));
            const auto hid = static_cast<uint32_t>(gs->store().id(hero));
            const auto planet_a = static_cast<uint32_t>(gs->store().id(gs->planets()[0].object));
            const uint64_t rejected0 = host.commands_rejected();
            host.submit(0, corruption_command(hid, planet_a, 1));  // not the defiler's owner: refused
            host.tick_once();
            host.tick_once();
            CHECK(host.commands_rejected() == rejected0 + 1 && gs->planets()[0].corruption == galactic::kCorruptionNone);
            host.submit(1, corruption_command(hid, planet_a, 1));  // Piracy at S10_A (no mission): direct timed gain
            host.tick_once();
            host.tick_once();
            std::printf("  corruption command: S10_A corruption %d, result %d\n", gs->planets()[0].corruption,
                        static_cast<int>(battles.missions().last_corruption_start()));
            CHECK(gs->effective_corruption_type(0) == 1 && gs->corruption_transition_active(0) &&
                  battles.missions().last_corruption_start() == CampaignMissions::CorruptionStart::Applied);
            for (int t = 0; t < 2000 && gs->corruption_transition_active(0); ++t) host.tick_once();  // GRC 4.3: 5 s gain
            CHECK(gs->planets()[0].corruption == 1 && !gs->corruption_transition_active(0));
        }
    }
}
// --- end S4 ---

}  // namespace


ALAMO_TEST_MAIN_ARGS("alamo_sim_battle_story_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_temp_prefix = "alamo_sim_battle_story_tests";
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "--regen") g_regen = true;
    auto d = make_data();
    test_raid_after_battle_host_teardown(*d);
    std::printf("story block freezes the conflict state machines and the galactic frame (a1j t05)\n");
    test_story_block_host(*d);
    std::printf("battle script hooks: one wiring, the table's sets per VM (#815)\n");
    test_battle_script_hook_table();
    std::printf("story battle (L1/S4 wave 2a)\n");
    test_story_battle(*d);
    test_story_perception();
    std::printf("mcx6 t03: WIN/LOSE_BATTLES composition recorded at an auto-resolved space conflict\n");
    test_story_composition(*d);
    std::printf("linked battle flag (REMAINING_GAPS 6.4)\n");
    test_linked_battle(*d);
    test_linked_params(*d);  // story t07
    test_linked_map_objects(*d);  // story t10
    std::printf("#1841: Make_Ally / Make_Enemy during a battle\n");
    test_relation_change(*d);
    std::printf("story t09 / t11 / t12: victory rewards (tactical, galactic) and the P9 hyperspace hold\n");
    test_story_victory_rewards(*d);
    test_galactic_story_victory(*d);
    std::printf("story Invade() of a scripted fleet (a1f t08, S10 PROBE A)\n");
    test_probe_invade(*d);
    test_invade_planet_reward(*d);
    std::printf("S4 story battles: orders, garrisons, capture, map load, corruption missions\n");
    {
        auto ds4 = make_data({.s4 = true});  // S4
        test_s4_battle(*ds4);
    }
    if (g_fail) {
        std::printf("%d check(s) FAILED\n", g_fail);
        return 1;
    }
    std::printf("alamo_sim_battle_story_tests: all passed\n");
    return 0;
}
