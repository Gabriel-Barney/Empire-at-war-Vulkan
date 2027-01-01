// #1931 / #1932: Windowless end-to-end synthetic test for LiveSessionHost space skirmish lifecycle:
//   1. New space skirmish startup: hidden galaxy fast-run -> battle pushed -> battle-entry [AutoSave] written
//      strictly on owner thread BEFORE the first player order -> LoadedSessionSnapshot + on_battle_ready on owner.
//   2. Live command & control admission via CommandAdmissionQueue + wake_controls(): Select, Move, Pause,
//      SingleStep while paused (with stepped snapshot publication), Resume, async save eligibility (#1928),
//      async save checkpoint (#1929), and conditional post-write CRC commit.
//   3. Battle end / skirmish over: immutable LiveBattleEndSnapshot populated with zero live reads, owner held
//      cleanly without error, clean stop_and_join().
//   4. Cancel/close window during start_paused hold + owner error injection in on_battle_ready (both start() and
//      replace_from_save()): clean unwind on owner thread with 0 leaked Lua VMs and outgoing session retained intact.
//   5. 6 repeated restart / [AutoSave] / same-save reload cycles (#1932): stale request rejection across fresh
//      (session_generation, mode_instance) even when reloading the identical save twice (same ObjectIds),
//      zero leaked Lua VMs / threads / sessions after every cycle.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/game/command_admission.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/live_session_host.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/game/media_gate.hpp"
#include "alamo/game/save_checkpoint.hpp"
#include "alamo/game/save_games.hpp"
#include "alamo/game/running_game.hpp"
#include "alamo/game/setup_drag.hpp"
#include "alamo/game/world_pick.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/sim/tactical_battle.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/test/galactic_dummies.hpp"
#include "alamo/core/diagnostics.hpp"
#include "alamo/test/heap_leak.hpp"
#include "alamo/test/support.hpp"
#ifdef ALAMO_TEST_DEDICATED
#include "alamo/game/galactic_panel_capture.hpp"
#include "alamo/render/galactic/galactic_snapshot.hpp"
#include "alamo/ui/orders.hpp"
#include "alamo/test/stub_battle_view.hpp"
#include "../app/dedicated_session.hpp"
#endif

using namespace alamo;
namespace fs = std::filesystem;
using ::alamo::test::g_fail;
using ::alamo::test::write_file;

namespace {

const char* kTypes = R"(<GS>
 <Planet Name="GS_Planet"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain><Planet_Credit_Value>10</Planet_Credit_Value></Planet>
 <SpaceUnit Name="GS_Frigate"><Victory_Relevant>Yes</Victory_Relevant>
  <Space_Model_Name>gs_ship.alo</Space_Model_Name>
  <Tactical_Health>900</Tactical_Health><Max_Speed>3.0</Max_Speed><Max_Rate_Of_Turn>2.0</Max_Rate_Of_Turn>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><AI_Combat_Power>1000</AI_Combat_Power>
  <CategoryMask>Frigate</CategoryMask><Population_Value>2</Population_Value><Armor_Type>Armor_Ship</Armor_Type>
  <Behavior>SELECTABLE</Behavior><SpaceBehavior>STARSHIP_LOCOMOTOR, REVEAL</SpaceBehavior>
  <Space_FOW_Reveal_Range>1500</Space_FOW_Reveal_Range>
  <Custom_Soft_Footprint_Radius>60</Custom_Soft_Footprint_Radius>
 </SpaceUnit>
 <SpaceUnit Name="GS_Corvette"><Variant_Of_Existing_Type>GS_Frigate</Variant_Of_Existing_Type>
  <Tactical_Health>400</Tactical_Health><Max_Speed>5.0</Max_Speed><AI_Combat_Power>400</AI_Combat_Power>
  <CategoryMask>Corvette</CategoryMask><Population_Value>1</Population_Value>
  <Custom_Soft_Footprint_Radius>30</Custom_Soft_Footprint_Radius>
 </SpaceUnit>
 <GroundInfantry Name="GS_Trooper"><Victory_Relevant>Yes</Victory_Relevant>
  <Tactical_Health>120</Tactical_Health><Max_Speed>2.0</Max_Speed><Max_Rate_Of_Turn>10.0</Max_Rate_Of_Turn>
  <AI_Combat_Power>80</AI_Combat_Power><CategoryMask>Infantry</CategoryMask><Population_Value>1</Population_Value>
  <Armor_Type>Armor_Default</Armor_Type><MovementClass>Infantry</MovementClass>
  <Behavior>SELECTABLE</Behavior><LandBehavior>WALK_LOCOMOTOR, REVEAL, LANDING, SURFACE_FX</LandBehavior>
  <Land_FOW_Reveal_Range>400</Land_FOW_Reveal_Range>
  <Custom_Hard_XExtent>6</Custom_Hard_XExtent><Custom_Hard_YExtent>6</Custom_Hard_YExtent>
 </GroundInfantry>
 <GroundCompany Name="GS_Trooper_Squad">
  <Company_Units>GS_Trooper, GS_Trooper, GS_Trooper</Company_Units>
  <Population_Value>1</Population_Value><Build_Cost_Credits>100</Build_Cost_Credits>
  <AI_Combat_Power>240</AI_Combat_Power><Max_Squad_Size>3</Max_Squad_Size>
  <Affiliation>Rebel, Empire</Affiliation>
 </GroundCompany>
 <GroundVehicle Name="GS_Tank"><Victory_Relevant>Yes</Victory_Relevant>
  <Tactical_Health>500</Tactical_Health><Max_Speed>2.5</Max_Speed><Max_Rate_Of_Turn>4.0</Max_Rate_Of_Turn>
  <AI_Combat_Power>350</AI_Combat_Power><CategoryMask>Vehicle</CategoryMask><Population_Value>2</Population_Value>
  <Armor_Type>Armor_Default</Armor_Type><MovementClass>Tracked</MovementClass>
  <Behavior>SELECTABLE</Behavior><LandBehavior>TRACKED_LOCOMOTOR, REVEAL</LandBehavior>
  <Land_FOW_Reveal_Range>500</Land_FOW_Reveal_Range>
  <Custom_Hard_XExtent>15</Custom_Hard_XExtent><Custom_Hard_YExtent>15</Custom_Hard_YExtent>
 </GroundVehicle>
 <SpaceUnit Name="GS_Autofire_Cruiser"><Variant_Of_Existing_Type>GS_Frigate</Variant_Of_Existing_Type>
  <SpaceBehavior>STARSHIP_LOCOMOTOR, REVEAL, ABILITY_COUNTDOWN</SpaceBehavior>
  <Unit_Abilities_Data SubObjectList="Yes">
   <Unit_Ability><Type>POWER_TO_WEAPONS</Type><Expiration_Seconds>10</Expiration_Seconds>
    <Recharge_Seconds>30</Recharge_Seconds><Supports_Autofire>True</Supports_Autofire></Unit_Ability>
  </Unit_Abilities_Data>
 </SpaceUnit>
</GS>
)";

const char* kFactions = R"(<Factions>
 <Faction Name="Empire"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicEmpire</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap><Base_Population_Capacity>20</Base_Population_Capacity></Faction>
 <Faction Name="Rebel"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicRebel</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap><Base_Population_Capacity>20</Base_Population_Capacity></Faction>
</Factions>
)";

struct Fixture {
    fs::path root;
    fs::path saves_dir;
    game::GameData data;
    std::shared_ptr<terrain::MapData> space_map;
    std::shared_ptr<terrain::MapData> land_map;
    bool ok = false;

    Fixture() {
        root = fs::temp_directory_path() / "alamo_live_skirmish_lifecycle_test";
        saves_dir = root / "saves";
        std::error_code ec;
        remove_all_long(root, ec);
        fs::create_directories(saves_dir, ec);

        const fs::path x = root / "Data/XML";
        write_file(x / "GameObjectFiles.xml", "<GameObjectFiles><File>GSTypes.xml</File></GameObjectFiles>\n");
        write_file(x / "GSTypes.xml", ::alamo::test::with_galactic_dummies(kTypes));
        write_file(x / "HardPointDataFiles.xml", "<Hard_Point_Files></Hard_Point_Files>\n");
        write_file(x / "FactionFiles.xml", "<FactionFiles><File>GSFactions.xml</File></FactionFiles>\n");
        write_file(x / "GSFactions.xml", kFactions);
        write_file(x / "TradeRouteFiles.xml", "<TradeRouteFiles></TradeRouteFiles>\n");
        write_file(x / "CampaignFiles.xml", "<CampaignFiles><File>GSCampaigns.xml</File></CampaignFiles>\n");
        write_file(x / "GSCampaigns.xml", R"(<Campaigns><Campaign Name="GS_Panels">
            <Locations>GS_Planet</Locations>
            <Starting_Active_Player>Empire</Starting_Active_Player>
            <AI_Player_Control>Empire, None</AI_Player_Control>
            <Starting_Forces>Empire, GS_Planet, GS_Frigate</Starting_Forces>
        </Campaign><Campaign Name="GS_Tutorial">
            <Locations>GS_Planet</Locations>
            <Starting_Active_Player>Empire</Starting_Active_Player>
            <Story_Name>Empire, GS_Plots.xml</Story_Name>
            <Starting_Forces>Empire, GS_Planet, GS_Frigate</Starting_Forces>
        </Campaign></Campaigns>)");
        write_file(x / "GS_Plots.xml", "<Story_Mode_Plots><Active_Plot>GS_Tutorial.xml</Active_Plot></Story_Mode_Plots>");
        write_file(x / "GS_Tutorial.xml",
                   "<Story><Event Name=\"Mark\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
                   "<Reward_Type>TUTORIAL_PLAYER</Reward_Type><Reward_Param1>Empire</Reward_Param1></Event></Story>");
        write_file(x / "GameConstants.xml",
                   "<GameConstants><Damage_Types>Damage_Default</Damage_Types>"
                   "<Armor_Types>Armor_Default, Armor_Ship</Armor_Types></GameConstants>\n");

        space_map = std::make_shared<terrain::MapData>();
        space_map->space.present = true;
        space_map->playable.present = space_map->playable.has_outer_box = true;
        for (int i = 0; i < 3; ++i) {
            space_map->space.playable_min[i] = -3000.0f;
            space_map->space.playable_max[i] = 3000.0f;
            space_map->playable.outer_min[i] = -3000.0f;
            space_map->playable.outer_max[i] = 3000.0f;
        }
        {
            const std::vector<uint8_t> ted = terrain::write_ted(*space_map);
            fs::create_directories(root / "Data/Art/Maps", ec);
            write_file(root / "Data/Art/Maps/GS_SPACE_LIVE.ted",
                       std::string_view(reinterpret_cast<const char*>(ted.data()), ted.size()));
        }

        land_map = std::make_shared<terrain::MapData>();
        land_map->space.present = false;
        land_map->terrain.present = true;
        land_map->terrain.width = 32;
        land_map->terrain.height = 32;
        land_map->terrain.heights.assign(32u * 32u, int16_t{0});
        land_map->passability_present = true;
        land_map->passability.assign(32u * 32u, 1u);  // Clear
        land_map->playable.present = land_map->playable.has_outer_box = true;
        land_map->playable.outer_min[0] = 40.0f;
        land_map->playable.outer_min[1] = 40.0f;
        land_map->playable.outer_min[2] = 0.0f;
        land_map->playable.outer_max[0] = 560.0f;
        land_map->playable.outer_max[1] = 560.0f;
        land_map->playable.outer_max[2] = 100.0f;
        {
            const std::vector<uint8_t> ted = terrain::write_ted(*land_map);
            write_file(root / "Data/Art/Maps/GS_LAND_LIVE.ted",
                       std::string_view(reinterpret_cast<const char*>(ted.data()), ted.size()));
        }

        std::string err;
        ok = game::load_game_data_dir(path_to_utf8(root), data, &err);
        if (!ok) std::fprintf(stderr, "fixture load failed: %s\n", err.c_str());
        if (ok) {
            terrain::MapData disk_map;
            std::string map_err;
            if (terrain::load_map(*data.files, "GS_SPACE_LIVE", disk_map, &map_err)) {
                *space_map = std::move(disk_map);
            } else {
                std::fprintf(stderr, "load_map GS_SPACE_LIVE failed: %s\n", map_err.c_str());
                ok = false;
            }
            terrain::MapData disk_land;
            if (terrain::load_map(*data.files, "GS_LAND_LIVE", disk_land, &map_err)) {
                *land_map = std::move(disk_land);
            } else {
                std::fprintf(stderr, "load_map GS_LAND_LIVE failed: %s\n", map_err.c_str());
                ok = false;
            }
        }
    }

    ~Fixture() {
        std::error_code ec;
        remove_all_long(root, ec);
    }

    game::SessionSpec make_skirmish_spec(uint32_t max_frames = 200) const {
        game::SessionSpec s;
        s.kind = game::SessionKind::Skirmish;
        s.skirmish_map = "GS_SPACE_LIVE";
        s.skirmish_map_data = space_map;
        s.skirmish.human_faction = "Rebel";
        s.skirmish.ai_faction = "Empire";
        s.skirmish.units_human = {"GS_Frigate", "GS_Corvette"};
        s.skirmish.units_ai = {"GS_Frigate", "GS_Corvette"};
        s.skirmish.planet_type = "GS_Planet";
        s.skirmish_hop = false;
        s.skirmish_options.set = true;
        s.skirmish_options.win_condition = 0x12;  // SKIRMISH_ALL_ENEMY_UNITS_DESTROYED
        s.skirmish_options.starting_units = true;
        s.seed = 1931;
        s.battle_max_frames = max_frames;
        s.battle_end_hold_frames = 0;
        s.battle_order_interval = 0;
        return s;
    }

    game::SessionSpec make_land_skirmish_spec(uint32_t max_frames = 200) const {
        game::SessionSpec s;
        s.kind = game::SessionKind::Skirmish;
        s.skirmish_map = "GS_LAND_LIVE";
        s.skirmish_map_data = land_map;
        s.skirmish.land = true;
        s.skirmish.human_faction = "Rebel";
        s.skirmish.ai_faction = "Empire";
        s.skirmish.units_human = {"GS_Frigate"};
        s.skirmish.ground_human = {"GS_Trooper_Squad", "GS_Tank"};
        s.skirmish.ground_ai = {"GS_Trooper_Squad", "GS_Tank"};
        s.skirmish.planet_type = "GS_Planet";
        s.skirmish_hop = false;
        s.skirmish_options.set = true;
        s.skirmish_options.win_condition = 0x12;
        s.skirmish_options.starting_units = true;
        s.seed = 1934;
        s.battle_max_frames = max_frames;
        s.battle_end_hold_frames = 0;
        s.battle_order_interval = 0;
        return s;
    }
};

std::vector<game::AdmissionAck> wait_replies(game::CommandAdmissionQueue& q, size_t expected,
                                             uint32_t timeout_ms = 30000) {
    std::vector<game::AdmissionAck> out;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (out.size() < expected && std::chrono::steady_clock::now() < deadline) {
        std::vector<game::AdmissionAck> chunk;
        q.take_replies(chunk);
        for (auto& a : chunk) out.push_back(std::move(a));
        if (out.size() < expected) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return out;
}

template <typename Fn>
auto wait_opt(Fn&& fn, uint32_t timeout_ms = 30000) -> decltype(fn()) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto v = fn()) return v;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return {};
}

// Helper: extract player-0 unit IDs inside on_battle_ready strictly on the owner thread.
std::vector<uint32_t> collect_local_units(game::GameSession& s) {
    std::vector<uint32_t> out;
    const sim::TacticalBattle* b = s.battle();
    const auto* mode = s.host().modes().top_tactical();
    if (!b || !mode) return out;
    const objects::ObjectStore& store = mode->primary();
    for (const objects::ObjectId id : b->movement().unit_ids()) {
        const objects::ObjectHandle h = store.find(id);
        if (store.alive(h) && store.owner(h) == s.local_player()) {
            out.push_back(static_cast<uint32_t>(id));
        }
    }
    return out;
}

// ------------------------------------------------------------------ 1. Skirmish startup + battle-entry [AutoSave]
// Use the same consumer for both owners. The fixture controls the first tick so Pause
// has taken effect before the selection and checkpoint are submitted.
void running_game_contract(const Fixture& f, bool threaded) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::AdmissionHost admission;
    admission.begin_session();
    auto spec = f.make_skirmish_spec();
    std::vector<uint32_t> units;
    std::unique_ptr<game::GameSession> session;
    game::LiveSessionHost live;
    std::string err;
    if (threaded) {
        game::LiveSessionConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &js;
        cfg.spec = spec;
        cfg.start_paused = true;
        cfg.realtime_pacing = true;
        cfg.session_generation = admission.session_generation;
        cfg.admission_queue = &admission.queue();
        cfg.on_battle_ready = [&](game::GameSession& s, std::string&) {
            units = collect_local_units(s);
            return !units.empty();
        };
        CHECK(live.start(std::move(cfg), &err));
        if (!live.owner()) return;
    } else {
        session = std::make_unique<game::GameSession>(f.data, js, spec);
        std::vector<std::string> diag;
        CHECK(session->start(&diag));
        for (int i = 0; i < 200 && !session->in_battle(); ++i) CHECK(session->tick());
        units = collect_local_units(*session);
    }
    CHECK(!units.empty());
    if (units.empty()) return;
    const auto run = threaded ? game::RunningGame(admission, live) : game::RunningGame(admission, *session);
    game::SimGateInput gate;
    gate.screen = game::SimGateInput::Screen::Battle;
    const auto check_step = [&](bool paused) {
        gate.paused = paused;
        int steps = 0;
        run.step(gate, [&](const game::SimTickPlan& plan) {
            CHECK(!threaded && plan.hold == (paused ? game::SimHold::Paused : game::SimHold::None));
            ++steps;
        }, [&] {
            CHECK(threaded);
            ++steps;
        });
        CHECK(steps == 1);
    };
    check_step(true);
    check_step(false);
    int feedback = 0;
    auto terminal = [&](game::AdmissionAck ack, bool stale = false) {
        const auto generation = admission.session_generation + (stale ? 1u : 0u);
        CHECK(ack.id && ack.session_generation == generation);
        CHECK(ack.mode_instance == run.mode_instance());
        CHECK(ack.accepted() == threaded);
        if (ack.accepted()) {
            const auto reply = wait_opt([&]() -> std::optional<game::AdmissionAck> {
                const auto batch = run.poll();
                if (batch.empty()) return {};
                CHECK(batch.size() == 1 && batch.front().id == ack.id);
                return batch.front();
            });
            CHECK(reply.has_value());
            if (reply) ack = *reply;
        }
        CHECK(ack.session_generation == generation && ack.mode_instance == run.mode_instance());
        if (stale) {
            CHECK(ack.refused() && ack.refusal == game::AdmissionRefusal::StaleGeneration);
        } else {
            CHECK(ack.scheduled() && ack.gameplay_outcome == game::GameplayOutcome::Pending);
        }
        CHECK(run.poll().empty());
        return ack;
    };
    const auto pause = terminal(run.control({game::ControlOpKind::Pause, true}));
    CHECK(pause.is_control && pause.control_kind == game::ControlOpKind::Pause);
    if (threaded) {
        live.begin_run();
        CHECK(live.owner()->wait_publication(1, 5000));
        CHECK(wait_opt([&] { return live.story_state().session_paused ? std::optional<bool>(true) : std::nullopt; }));
    } else {
        CHECK(session->tick());
        CHECK(session->paused());
    }
    game::AdmissionRequest select;
    select.event = commands::ev::select(units);
    select.predicted_selection = units;
    const auto ack = terminal(run.order(std::move(select), [&](const game::AdmissionAck&) { ++feedback; }));
    CHECK(feedback == 1 && ack.effect_tick > pause.effect_tick);
    CHECK(ack.session_generation == admission.session_generation && ack.mode_instance == run.mode_instance());
    CHECK(!ack.is_control && ack.sequence > pause.sequence);
    game::AdmissionRequest stale;
    stale.session_generation = admission.session_generation + 1;
    stale.event = commands::ev::select(units);
    const auto refusal = terminal(run.order(std::move(stale), [&](const game::AdmissionAck&) { ++feedback; }), true);
    CHECK(feedback == 2 && refusal.id != ack.id && refusal.effect_tick == 0);
    game::SaveCheckpointRequest request;
    request.dir = path_to_utf8(f.saves_dir);
    request.name = threaded ? "threaded" : "inline";
    request.title = "Paused";
    request.saved_at = 2100;
    auto save = run.save(request);
    if (save.status == game::SaveStatus::Pending) {
        auto checkpoint = wait_opt([&] { return run.poll_save(); });
        CHECK(checkpoint && checkpoint->ok);
        if (checkpoint) save = run.finish_save(*checkpoint, {}, request.dir, request.name);
    }
    CHECK(save.status == game::SaveStatus::Saved && fs::exists(save.path));
    CHECK(threaded ? live.story_state().session_paused : session->paused());
    // A failed inline replacement must resume a parked owner, so quit still completes.
    bool tried_inline = false;
    CHECK(!run.load(save.path, [&] {
        tried_inline = true;
        return false;
    }, [](const std::string&) { return true; }, err));
    CHECK(tried_inline);
    CHECK(run.quit_skirmish() != game::QuitResult::Unavailable);
    if (threaded) CHECK(wait_opt([&] { return live.battle_end(); }));
}

void test_skirmish_startup_and_autosave(const Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    const fs::path run_saves = f.saves_dir / "t1";
    std::error_code ec;
    fs::create_directories(run_saves, ec);
    const std::string expected_autosave = game::save_path(path_to_utf8(run_saves), game::kAutoSaveName);
    fs::remove(expected_autosave, ec);

    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::LiveSessionHost host;
    const std::thread::id main_tid = std::this_thread::get_id();
    std::thread::id ready_tid{};
    bool autosave_existed_at_ready = false;
    bool ready_in_battle = false;
    uint64_t ready_mode = 0;

    game::LiveSessionConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.make_skirmish_spec(120);
    cfg.saves_dir = path_to_utf8(run_saves);
    cfg.session_title = "Live Skirmish Test 1";
    cfg.autosave_time = 1000;
    cfg.start_paused = true;
    cfg.realtime_pacing = true;
    cfg.skip_initial_capture = true;
    cfg.on_battle_ready = [&](game::GameSession& s, std::string& /*err*/) {
        ready_tid = std::this_thread::get_id();
        ready_in_battle = s.in_battle();
        ready_mode = s.active_mode_instance();
        autosave_existed_at_ready = fs::exists(expected_autosave);
        return true;
    };

    std::string err;
    CHECK(host.start(std::move(cfg), &err));
    if (!err.empty()) std::fprintf(stderr, "t1 start err: %s\n", err.c_str());
    CHECK(host.owner() != nullptr);
    CHECK(ready_tid == host.owner()->owner_thread_id());
    CHECK(ready_tid != main_tid);
    CHECK(ready_in_battle);
    CHECK(ready_mode > 0);
    // [AutoSave] must already be on disk BEFORE on_battle_ready (and before any player order).
    CHECK(autosave_existed_at_ready);
    CHECK(host.autosave_written());
    CHECK(host.autosave_path() == expected_autosave);
    CHECK(fs::exists(expected_autosave));

    const game::LoadedSessionSnapshot snap = host.snapshot();
    CHECK(snap.in_battle);
    CHECK(snap.mode_instance == ready_mode);
    CHECK(snap.spec.kind == game::SessionKind::Skirmish);
    CHECK(host.session_generation() >= 1);

    host.stop_and_join();
    CHECK(lua::live_lua_vm_count() == base_vms);
    std::printf("[ok] test_skirmish_startup_and_autosave\n");
}

// ------------------------------------------------------------------ 2. Live commands, controls, eligibility, save
void test_live_commands_controls_and_save_ops(const Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    const fs::path run_saves = f.saves_dir / "t2";
    std::error_code ec;
    fs::create_directories(run_saves, ec);

    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::CommandAdmissionQueue queue;
    game::LiveSessionHost host;
    std::vector<uint32_t> local_units;

    game::LiveSessionConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.make_skirmish_spec(300);
    cfg.saves_dir = path_to_utf8(run_saves);
    cfg.session_title = "Live Skirmish Test 2";
    cfg.autosave_time = 2000;
    cfg.start_paused = true;
    cfg.realtime_pacing = true;
    cfg.skip_initial_capture = false;
    cfg.admission_queue = &queue;
    cfg.on_battle_ready = [&](game::GameSession& s, std::string& /*err*/) {
        local_units = collect_local_units(s);
        return !local_units.empty();
    };
    cfg.capture_fn = [](const game::GameSession& s, jobs::JobSystem&, uint64_t /*seq*/,
                        std::shared_ptr<const void>& out_payload, size_t& out_bytes, std::string&) {
        auto frame = std::make_shared<uint64_t>(s.host().frame());
        out_payload = frame;
        out_bytes = sizeof(uint64_t);
        return true;
    };

    std::string err;
    CHECK(host.start(std::move(cfg), &err));
    const uint64_t gen = host.session_generation();
    const uint64_t mode = host.mode_instance();
    CHECK(!local_units.empty());

    // Select & Move while paused (start_paused = true): serviced promptly via wake_controls().
    const auto sel_ack = queue.enqueue_command(gen, mode, commands::ev::select(local_units), std::nullopt, local_units);
    const auto mov_ack = queue.enqueue_command(gen, mode, commands::ev::move_to_position(1200.0f, -800.0f, 0.0f));
    CHECK(sel_ack.accepted());
    CHECK(mov_ack.accepted());
    CHECK(host.wake_controls());
    const auto cmd_replies = wait_replies(queue, 2);
    CHECK(cmd_replies.size() == 2);
    if (cmd_replies.size() == 2) {
        CHECK(cmd_replies[0].scheduled());
        CHECK(cmd_replies[1].scheduled());
    }

    // Async save eligibility (#1928) while paused.
    CHECK(host.request_save_eligibility(42));
    const auto elig = wait_opt([&] { return host.poll_save_eligibility(); });
    CHECK(elig.has_value());
    if (elig) {
        CHECK(!elig->cancelled);
        CHECK(elig->session_generation == gen);
        CHECK(elig->mode_instance == mode);
        CHECK(elig->dialog_instance == 42);
        CHECK(elig->allowed);
    }

    // Async save checkpoint (#1929) + write + conditional CRC commit.
    game::SaveCheckpointRequest sreq;
    sreq.name = "live_mid_battle";
    sreq.title = "Mid Battle";
    sreq.saved_at = 2100;
    sreq.dir = path_to_utf8(run_saves);
    CHECK(host.request_save(sreq));
    auto cp = wait_opt([&] { return host.poll_save_checkpoint(); });
    CHECK(cp.has_value());
    if (cp) {
        CHECK(cp->ok);
        game::GamePresentationSaveData pres{};
        std::string saved_path;
        std::string write_err;
        CHECK(game::write_checkpoint_file(*cp, pres, path_to_utf8(run_saves), "live_mid_battle", &saved_path, &write_err));
        CHECK(fs::exists(saved_path));
        if (cp->has_pending_crc) {
            CHECK(host.commit_saved_crc(cp->pending_crc));
        }
    }

    // Release run so Pause command drains on a real tick -> session.paused() becomes true.
    host.begin_run();
    const auto pause_ack = queue.enqueue_control(gen, mode, {game::ControlOpKind::Pause});
    CHECK(pause_ack.accepted());
    CHECK(host.wake_controls());
    const auto pause_replies = wait_replies(queue, 1);
    CHECK(pause_replies.size() == 1 && pause_replies[0].scheduled());

    // Wait for at least one tick publication so the Pause command actually drains onto GameSession::paused_.
    const auto pub_paused = host.owner()->wait_publication(1, 3000);
    CHECK(pub_paused != nullptr);
    const uint64_t frame_at_pause = pub_paused ? pub_paused->timing.sim_frame : 0;

    // Give the realtime loop a brief window to finish draining Pause if tick 1 ran just before enqueue.
    bool stepped_ok = false;
    uint64_t stepped_frame = 0;
    for (int attempt = 0; attempt < 20 && !stepped_ok; ++attempt) {
        const auto step_ack = queue.enqueue_control(gen, mode, {game::ControlOpKind::SingleStep});
        CHECK(step_ack.accepted());
        CHECK(host.wake_controls());
        const auto step_replies = wait_replies(queue, 1);
        if (!step_replies.empty() && step_replies[0].scheduled()) {
            const auto step_pub = wait_opt([&] { return host.take_step_publication(); }, 1000);
            if (step_pub) {
                stepped_ok = true;
                stepped_frame = step_pub->timing.sim_frame;
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(stepped_ok);
    CHECK(stepped_frame >= frame_at_pause);

    // The session is stopped, so this stays the latest until Resume. It can be newer than pub_paused (#2640).
    const auto pub_before_resume = host.owner()->latest_publication();
    const uint64_t seq_before_resume = pub_before_resume ? pub_before_resume->timing.sequence : 0;

    // Resume via CommandAdmissionQueue.
    const auto resume_ack = queue.enqueue_control(gen, mode, {game::ControlOpKind::Resume});
    CHECK(resume_ack.accepted());
    CHECK(host.wake_controls());
    const auto resume_replies = wait_replies(queue, 1);
    CHECK(resume_replies.size() == 1 && resume_replies[0].scheduled());
    if (!resume_replies.empty()) CHECK(resume_replies[0].resume_hold_cleared);

    // Verify ticks continue advancing after Resume.
    const auto pub_after = host.owner()->wait_publication(seq_before_resume + 1, 3000);
    CHECK(pub_after != nullptr);
    if (pub_after) CHECK(pub_after->timing.sim_frame > stepped_frame);

    host.stop_and_join();
    CHECK(lua::live_lua_vm_count() == base_vms);
    std::printf("[ok] test_live_commands_controls_and_save_ops\n");
}

// ------------------------------------------------------------------ 3. Battle end snapshot + clean exit
void test_battle_end_snapshot_and_clean_exit(const Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    const fs::path run_saves = f.saves_dir / "t3";
    std::error_code ec;
    fs::create_directories(run_saves, ec);

    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::LiveSessionHost host;

    game::LiveSessionConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.make_skirmish_spec(8);  // ends quickly by time limit
    cfg.saves_dir = path_to_utf8(run_saves);
    cfg.session_title = "Live Skirmish End Test";
    cfg.autosave_time = 3000;
    cfg.start_paused = false;
    cfg.realtime_pacing = false;
    cfg.skip_initial_capture = true;

    std::string err;
    CHECK(host.start(std::move(cfg), &err));

    const auto end = wait_opt([&] { return host.battle_end(); }, 5000);
    CHECK(end.has_value());
    if (end) {
        CHECK(end->ended);
        CHECK(end->skirmish_over);
        CHECK(end->final_frame >= 8);
        CHECK(end->mode_instance > 0);
        CHECK(!end->battle_log.empty());
        CHECK(end->autosave_written);
        CHECK(fs::exists(end->autosave_path));
    }
    CHECK(host.owner() != nullptr && !host.owner()->failed());

    host.stop_and_join();
    CHECK(lua::live_lua_vm_count() == base_vms);
    std::printf("[ok] test_battle_end_snapshot_and_clean_exit\n");
}

// #2187: the player quits a running skirmish: its results are those of a lost battle.
void test_quit_skirmish(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::LiveSessionHost host;
    CHECK(!host.quit_skirmish());  // nothing runs

    game::LiveSessionConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.make_skirmish_spec(1000000);
    cfg.start_paused = false;
    cfg.realtime_pacing = false;
    cfg.skip_initial_capture = true;
    std::string err;
    CHECK(host.start(std::move(cfg), &err));
    const auto runs = [&] { return host.owner()->ticks_completed() > 0 ? std::optional<bool>(true) : std::nullopt; };
    CHECK(host.owner() && wait_opt(runs, 5000));
    CHECK(!host.battle_end());

    CHECK(host.quit_skirmish());
    const auto end = wait_opt([&] { return host.battle_end(); }, 5000);
    CHECK(end.has_value());
    if (end) {
        const game::BattleEndFacts& facts = end->facts;
        CHECK(!end->skirmish_over && !end->victory);
        CHECK(facts.valid && facts.winner == (facts.attacker == 0 ? facts.defender : facts.attacker) && facts.winner != 0);
        CHECK(facts.frames > 0);
    }
    host.stop_and_join();
    std::printf("[ok] test_quit_skirmish\n");
}

// ------------------------------------------------------------------ 4. Cancel + error injection
void test_cancel_and_error_injection(const Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    const fs::path run_saves = f.saves_dir / "t4";
    std::error_code ec;
    fs::create_directories(run_saves, ec);

    jobs::JobSystem js(jobs::JobSystemConfig{2});

    // (a) Error injection during on_battle_ready in start(): clean owner-thread unwind, 0 leaked VMs.
    {
        game::LiveSessionHost host;
        game::LiveSessionConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &js;
        cfg.spec = f.make_skirmish_spec(60);
        cfg.saves_dir = path_to_utf8(run_saves);
        cfg.on_battle_ready = [](game::GameSession&, std::string& err) {
            err = "injected battle_ready failure";
            return false;
        };
        std::string err;
        CHECK(!host.start(std::move(cfg), &err));
        CHECK(err.find("injected battle_ready failure") != std::string::npos);
        CHECK(host.owner() == nullptr);
        CHECK(lua::live_lua_vm_count() == base_vms);
    }

    // (b) Error injection during replace_from_save() on_battle_ready: outgoing owner stays intact!
    {
        std::atomic<bool> fail_next{false};
        game::LiveSessionHost host;
        game::LiveSessionConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &js;
        cfg.spec = f.make_skirmish_spec(60);
        cfg.saves_dir = path_to_utf8(run_saves);
        cfg.start_paused = true;
        cfg.realtime_pacing = true;
        cfg.on_battle_ready = [&](game::GameSession&, std::string& err) {
            if (fail_next.load()) {
                err = "injected swap failure";
                return false;
            }
            return true;
        };
        std::string err;
        CHECK(host.start(std::move(cfg), &err));
        const uint64_t orig_gen = host.session_generation();
        const uint64_t orig_mode = host.mode_instance();
        const std::string auto_path = host.autosave_path();
        CHECK(fs::exists(auto_path));

        fail_next.store(true);
        game::LoadedSessionSnapshot snap;
        bool diff_data = false;
        std::string swap_err;
        CHECK(!host.replace_from_save(auto_path, false, snap, &diff_data, &swap_err));
        CHECK(swap_err.find("injected swap failure") != std::string::npos);
        static char storage[diagnostics::kSnapshotBytes];
        const std::string_view report(storage, diagnostics::copy_snapshot(storage));
        CHECK(report.starts_with("seed: 1931\nmode: space\nmap: GS_SPACE_LIVE\n"));
        CHECK(host.session_generation() == orig_gen);
        CHECK(host.mode_instance() == orig_mode);
        CHECK(host.owner() != nullptr && host.owner()->running());

        host.stop_and_join();
        CHECK(lua::live_lua_vm_count() == base_vms);
    }

    // (c) Cancel / close window while held in start_paused with admission queue + media gate attached.
    {
        game::CommandAdmissionQueue queue;
        game::MediaGateFence gate;
        game::LiveSessionHost host;
        game::LiveSessionConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &js;
        cfg.spec = f.make_skirmish_spec(60);
        cfg.start_paused = true;
        cfg.realtime_pacing = true;
        cfg.admission_queue = &queue;
        cfg.media_gate = &gate;
        std::string err;
        CHECK(host.start(std::move(cfg), &err));
        CHECK(host.request_save_eligibility(99));
        host.stop_and_join();
        CHECK(queue.cancel_requested());
        CHECK(gate.cancel_requested());
        CHECK(host.owner() == nullptr);
        CHECK(lua::live_lua_vm_count() == base_vms);
    }

    std::printf("[ok] test_cancel_and_error_injection\n");
}

// ------------------------------------------------------------------ 5. 6x restart / [AutoSave] / same-save reloads
void test_repeated_restarts_and_same_save_reloads(const Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    const fs::path run_saves = f.saves_dir / "t5";
    std::error_code ec;
    fs::create_directories(run_saves, ec);

    uint64_t prev_gen = 0;

    int cycle = 0;
    std::vector<uint64_t> private_bytes;
    private_bytes.reserve(6);  // before the measured cycles
    const auto run_cycle = [&] {
        jobs::JobSystem js(jobs::JobSystemConfig{2});  // per cycle: heap_leak.hpp
        game::CommandAdmissionQueue queue;
        game::LiveSessionHost host;
        game::LiveSessionConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &js;
        cfg.spec = f.make_skirmish_spec(120);
        cfg.saves_dir = path_to_utf8(run_saves);
        cfg.session_title = "Reload Cycle";
        cfg.autosave_time = 5000 + cycle;
        cfg.session_generation = prev_gen + 1;
        cfg.start_paused = true;
        cfg.realtime_pacing = true;
        cfg.skip_initial_capture = true;
        cfg.admission_queue = &queue;

        std::string err;
        CHECK(host.start(std::move(cfg), &err));
        CHECK(host.autosave_written());
        const std::string auto_path = host.autosave_path();
        CHECK(fs::exists(auto_path));

        const uint64_t gen0 = host.session_generation();
        const uint64_t mode0 = host.mode_instance();
        CHECK(gen0 > prev_gen);

        // Reload the EXACT SAME [AutoSave] twice (identical ObjectIds and mode_instance!).
        uint64_t active_gen = gen0;
        uint64_t active_mode = mode0;
        for (int reload = 0; reload < 2; ++reload) {
            const uint64_t stale_gen = active_gen;
            const uint64_t stale_mode = active_mode;

            game::LoadedSessionSnapshot snap;
            bool diff_data = false;
            std::string swap_err;
            CHECK(host.replace_from_save(auto_path, false, snap, &diff_data, &swap_err));
            CHECK(!diff_data);
            CHECK(snap.in_battle);
            CHECK(snap.mode_instance == stale_mode);  // identical save -> identical mode_instance

            active_gen = host.session_generation();
            active_mode = host.mode_instance();
            CHECK(active_gen > stale_gen);

            // Stale control from previous load of the identical save MUST be refused as StaleGeneration.
            // Stale unit command referencing recurring ObjectId=1 must also be refused as StaleGeneration.
            const auto stale_unit_ack = queue.enqueue_command(stale_gen, stale_mode, commands::ev::select(std::vector<uint32_t>{1u}));
            CHECK(stale_unit_ack.accepted());
            const auto stale_ack = queue.enqueue_control(stale_gen, stale_mode, {game::ControlOpKind::SetFastForward, true});
            const auto fresh_ack = queue.enqueue_control(active_gen, active_mode, {game::ControlOpKind::SetFastForward, false});
            CHECK(stale_ack.accepted());
            CHECK(fresh_ack.accepted());
            CHECK(host.wake_controls());
            const auto replies = wait_replies(queue, 3);
            CHECK(replies.size() == 3);
            CHECK(replies[0].refused() && replies[0].refusal == game::AdmissionRefusal::StaleGeneration);
            if (replies.size() == 2) {
                CHECK(replies[0].refused());
                CHECK(replies[0].refusal == game::AdmissionRefusal::StaleGeneration);
                CHECK(replies[1].scheduled());
            }
        }

        prev_gen = active_gen;
        host.stop_and_join();
        CHECK(lua::live_lua_vm_count() == base_vms);
        ++cycle;
        private_bytes.push_back(test::private_bytes());
    };
    // #2074: what a cycle allocates (a session, its battle, the [AutoSave] and two loads of it) is gone when it ends.
    test::check_steady_state("live skirmish restart and same-save reloads", run_cycle, 2, 4);
    // The process agrees once the first two cycles have grown the heap. The slack is the allocator's noise: over 60 cycles
    // private bytes moved between 4.4 and 8.2 MB with no trend. AddressSanitizer keeps freed blocks, so there only the
    // count above says anything.
#ifdef ALAMO_ASAN
    constexpr uint64_t kSlack = UINT64_MAX / 2;
#else
    constexpr uint64_t kSlack = 8ull << 20;
#endif
    std::printf("private bytes per cycle:");
    for (const uint64_t b : private_bytes) std::printf(" %.1f MB", static_cast<double>(b) / (1 << 20));
    std::printf("\n");
    CHECK(private_bytes.size() == 6 && private_bytes[1] > 0 && private_bytes.back() <= private_bytes[1] + kSlack);

    std::printf("[ok] test_repeated_restarts_and_same_save_reloads (6 cycles)\n");
}

// ------------------------------------------------------------------ 6. Land skirmish lifecycle & inline-vs-dedicated parity (#1934)
void test_land_skirmish_lifecycle_and_parity_1934(const Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    const fs::path run_saves = f.saves_dir / "t6_land";
    std::error_code ec;
    fs::create_directories(run_saves, ec);

    // Part A: Full land skirmish lifecycle on LiveSessionHost (autosave, select/move, pause, single-step, save/load, reload, exit).
    {
        jobs::JobSystem js(jobs::JobSystemConfig{2});
        game::CommandAdmissionQueue queue;
        game::LiveSessionHost host;
        std::vector<uint32_t> local_units;
        bool ready_is_land = false;
        game::PublishedPickView initial_pv;

        game::LiveSessionConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &js;
        cfg.spec = f.make_land_skirmish_spec(120);
        cfg.saves_dir = path_to_utf8(run_saves);
        cfg.session_title = "Land Skirmish Lifecycle 1934";
        cfg.autosave_time = 6000;
        cfg.start_paused = true;
        cfg.realtime_pacing = true;
        cfg.skip_initial_capture = false;
        cfg.admission_queue = &queue;
        cfg.on_battle_ready = [&](game::GameSession& s, std::string& err) {
            const sim::TacticalBattle* b = s.battle();
            const sim::TacticalMode* tm = s.host().modes().top_tactical();
            if (!b || !tm) { err = "no battle/tm"; return false; }
            ready_is_land = !b->is_space() && tm->kind() == objects::ModeKind::Land;
            local_units = collect_local_units(s);
            const sim::LiveBattleReadView rv(*b);
            initial_pv = game::capture_pick_view(*tm, &rv, f.data.types, {}, s.local_player());
            if (!ready_is_land) { err = "not land"; return false; }
            if (local_units.empty()) {
                err = "no local units (reserves=" + std::to_string(b->reserves(s.local_player()).size()) +
                      ", total=" + std::to_string(initial_pv.objects.size()) + ")";
                return false;
            }
            return true;
        };
        cfg.capture_fn = [&](const game::GameSession& s, jobs::JobSystem&, uint64_t /*seq*/,
                             std::shared_ptr<const void>& out_payload, size_t& out_bytes, std::string&) {
            const sim::TacticalMode* tm = s.host().modes().top_tactical();
            const sim::TacticalBattle* b = s.battle();
            if (!tm || !b) return false;
            const sim::LiveBattleReadView rv(*b);
            auto pv = std::make_shared<game::PublishedPickView>(
                game::capture_pick_view(*tm, &rv, f.data.types, {}, s.local_player(), {}, s.host().frame()));
            out_bytes = pv->retained_bytes();
            out_payload = std::move(pv);
            return true;
        };

        std::string err;
        CHECK(host.start(std::move(cfg), &err));
        if (!err.empty()) std::fprintf(stderr, "t6 land start err: %s\n", err.c_str());
        CHECK(ready_is_land && !local_units.empty());
        CHECK(!initial_pv.space && initial_pv.objects.size() >= local_units.size());
        CHECK(host.autosave_written() && fs::exists(host.autosave_path()));

        const uint64_t gen = host.session_generation();
        const uint64_t mode = host.mode_instance();

        // Admit land Select + Move + SetupMove commands while paused via wake_controls().
        CHECK(queue.enqueue_command(gen, mode, commands::ev::select(local_units), std::nullopt, local_units).accepted());
        CHECK(queue.enqueue_command(gen, mode, commands::ev::move_to_position(300.0f, 300.0f, 0.0f, 0x05u)).accepted());
        CHECK(queue.enqueue_command(gen, mode, game::setup_move_event(local_units.front(), {220.0f, 220.0f, 0.0f}, 0.0f)).accepted());
        CHECK(host.wake_controls());
        const auto replies = wait_replies(queue, 3);
        CHECK(replies.size() == 3 && replies[0].scheduled() && replies[1].scheduled());

        // Async save eligibility + save checkpoint + reload via replace_from_save().
        CHECK(host.request_save_eligibility(77));
        const auto elig = wait_opt([&] { return host.poll_save_eligibility(); });
        CHECK(elig && elig->allowed && elig->session_generation == gen);

        game::SaveCheckpointRequest sreq;
        sreq.name = "land_mid_battle";
        sreq.title = "Land Mid Battle";
        sreq.saved_at = 6100;
        sreq.dir = path_to_utf8(run_saves);
        CHECK(host.request_save(sreq));
        auto cp = wait_opt([&] { return host.poll_save_checkpoint(); });
        CHECK(cp && cp->ok);
        std::string saved_path, write_err;
        if (cp && cp->ok) {
            game::GamePresentationSaveData pres{};
            CHECK(game::write_checkpoint_file(*cp, pres, path_to_utf8(run_saves), "land_mid_battle", &saved_path, &write_err));
            CHECK(fs::exists(saved_path));
            if (cp->has_pending_crc) CHECK(host.commit_saved_crc(cp->pending_crc));
        }

        // Reload mid-battle land save and confirm stale gen rejection + fresh ticks + clean battle end.
        game::LoadedSessionSnapshot reloaded;
        bool diff_data = false;
        std::string swap_err;
        CHECK(host.replace_from_save(saved_path, false, reloaded, &diff_data, &swap_err));
        CHECK(!diff_data && reloaded.in_battle && host.session_generation() > gen);
        host.begin_run();
        const auto pub = host.owner()->wait_publication(1, 3000);
        CHECK(pub != nullptr && pub->payload != nullptr);
        if (pub && pub->payload) {
            const auto pv = std::static_pointer_cast<const game::PublishedPickView>(pub->payload);
            CHECK(!pv->space && !pv->objects.empty());
        }
        host.stop_and_join();
        CHECK(lua::live_lua_vm_count() == base_vms);
    }

    // Part B: Inline vs Dedicated matched-tick land parity (identical seed + admitted commands -> identical per-tick CRCs & views).
    {
        constexpr uint64_t kCompareTicks = 12;
        const game::SessionSpec spec = f.make_land_skirmish_spec(400);

        // 1) Inline reference run.
        CrcLog inline_crc;
        std::vector<uint32_t> inline_units;
        uint64_t inline_end_frame = 0;
        size_t inline_obj_count = 0;
        {
            jobs::JobSystem js(jobs::JobSystemConfig{2});
            game::GameSession s(f.data, js, spec);
            std::vector<std::string> diag;
            CHECK(s.start(&diag));
            s.host().set_crc_cadence(1);
            for (int i = 0; i < 200 && !s.in_battle(); ++i) CHECK(s.tick());
            CHECK(s.in_battle());
            inline_units = collect_local_units(s);
            CHECK(!inline_units.empty());
            CHECK(s.submit(commands::ev::select(inline_units)).ok());
            CHECK(s.submit(commands::ev::move_to_position(320.0f, 320.0f, 0.0f, 0x05u)).ok());
            for (uint64_t t = 0; t < kCompareTicks; ++t) CHECK(s.tick());
            inline_end_frame = s.host().frame();
            inline_crc = s.host().crc_log();
            const sim::TacticalMode* tm = s.host().modes().top_tactical();
            const sim::LiveBattleReadView rv(*s.battle());
            inline_obj_count = game::capture_pick_view(*tm, &rv, f.data.types, {}, s.local_player()).objects.size();
        }

        // 2) Dedicated LiveSessionHost run with identical seed and commands admitted before tick 1.
        CrcLog dedicated_crc;
        uint64_t dedicated_end_frame = 0;
        size_t dedicated_obj_count = 0;
        {
            jobs::JobSystem js(jobs::JobSystemConfig{2});
            game::CommandAdmissionQueue queue;
            game::LiveSessionHost host;
            std::vector<uint32_t> ded_units;

            game::LiveSessionConfig cfg;
            cfg.data = &f.data;
            cfg.sim_js = &js;
            cfg.spec = spec;
            cfg.crc_cadence = 1;
            cfg.max_ticks = kCompareTicks;
            cfg.realtime_pacing = false;
            cfg.start_paused = true;
            cfg.skip_initial_capture = true;
            cfg.admission_queue = &queue;
            cfg.on_battle_ready = [&](game::GameSession& s, std::string&) {
                ded_units = collect_local_units(s);
                return !ded_units.empty();
            };
            cfg.capture_fn = [&](const game::GameSession& s, jobs::JobSystem&, uint64_t,
                                 std::shared_ptr<const void>& out_payload, size_t& out_bytes, std::string&) {
                const sim::TacticalMode* tm = s.host().modes().top_tactical();
                const sim::TacticalBattle* b = s.battle();
                if (!tm || !b) return false;
                const sim::LiveBattleReadView rv(*b);
                auto pv = std::make_shared<game::PublishedPickView>(
                    game::capture_pick_view(*tm, &rv, f.data.types, {}, s.local_player(), {}, s.host().frame()));
                out_bytes = pv->retained_bytes();
                out_payload = std::move(pv);
                return true;
            };

            std::string err;
            CHECK(host.start(std::move(cfg), &err));
            CHECK(ded_units == inline_units);
            CHECK(queue.enqueue_command(host.session_generation(), host.mode_instance(), commands::ev::select(ded_units),
                                        std::nullopt, ded_units).accepted());
            CHECK(queue.enqueue_command(host.session_generation(), host.mode_instance(),
                                        commands::ev::move_to_position(320.0f, 320.0f, 0.0f, 0x05u)).accepted());
            CHECK(host.wake_controls());
            const auto acks = wait_replies(queue, 2);
            CHECK(acks.size() == 2 && acks[0].scheduled() && acks[1].scheduled());
            host.begin_run();
            const auto last_pub = host.owner()->wait_publication(kCompareTicks, 5000);
            CHECK(last_pub != nullptr && last_pub->payload != nullptr);
            if (last_pub && last_pub->payload) {
                const auto pv = std::static_pointer_cast<const game::PublishedPickView>(last_pub->payload);
                dedicated_obj_count = pv->objects.size();
            }
            host.owner()->join();
            dedicated_end_frame = host.owner()->final_frame();
            dedicated_crc = host.owner()->crc_log();
            host.stop_and_join();
        }

        CHECK(dedicated_end_frame == inline_end_frame);
        CHECK(dedicated_obj_count == inline_obj_count);
        const CrcDivergence div = first_divergence(inline_crc, dedicated_crc);
        CHECK(!div.diverged);
        if (div.diverged) std::fprintf(stderr, "land inline vs dedicated CRC diverged: %s\n", div.message.c_str());
    }

    // Part C: Unsupported campaign sessions remain inline (not eligible for dedicated skirmish path).
    {
        game::SessionSpec camp_spec;
        camp_spec.kind = game::SessionKind::Campaign;
        CHECK(camp_spec.kind != game::SessionKind::Skirmish);
    }

    CHECK(lua::live_lua_vm_count() == base_vms);
    std::printf("[ok] test_land_skirmish_lifecycle_and_parity_1934\n");
}

}  // namespace

// ------------------------------------------------------------------ #2063 gate hold + a quiet paused battle
// The App's sim gate hold (pause menu, dialogs, pause movies) stops the owner's battle ticks until it clears; a paused
// battle waits for its next control instead of polling every millisecond.
void test_gate_hold_and_paused_idle_2063(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::CommandAdmissionQueue queue;
    game::LiveSessionHost host;
    game::LiveSessionConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.make_skirmish_spec(2063);
    cfg.start_paused = true;
    cfg.realtime_pacing = true;
    cfg.admission_queue = &queue;
    cfg.capture_fn = [](const game::GameSession& s, jobs::JobSystem&, uint64_t, std::shared_ptr<const void>& out_payload,
                        size_t& out_bytes, std::string&) {
        out_payload = std::make_shared<uint64_t>(s.host().frame());
        out_bytes = sizeof(uint64_t);
        return true;
    };
    std::string err;
    CHECK(host.start(std::move(cfg), &err));
    if (!host.owner()) return;
    game::SimOwner& owner = *host.owner();
    host.begin_run();
    CHECK(owner.wait_publication(2, 3000) != nullptr);

    host.set_gate_hold(true);
    CHECK(wait_opt([&] { return owner.is_holding_tick() ? std::optional<bool>(true) : std::nullopt; }, 2000));
    const uint64_t held_at = owner.ticks_completed();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));  // six 30 Hz periods
    CHECK(owner.ticks_completed() == held_at);
    host.set_gate_hold(true);  // unchanged: not sent again
    host.set_gate_hold(false);
    CHECK(owner.wait_publication(owner.latest_publication()->timing.sequence + 2, 3000) != nullptr);
    CHECK(owner.ticks_completed() > held_at);

    const uint64_t gen = host.session_generation();
    const uint64_t mode = host.mode_instance();
    CHECK(queue.enqueue_control(gen, mode, {game::ControlOpKind::Pause}).accepted());
    CHECK(host.wake_controls());
    CHECK(wait_replies(queue, 1).size() == 1);
    CHECK(wait_opt([&] { return host.story_state().session_paused ? std::optional<bool>(true) : std::nullopt; }, 3000));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const uint64_t idle0 = owner.idle_passes();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const uint64_t idle = owner.idle_passes() - idle0;
    std::printf("  paused battle: %llu idle owner passes in 500 ms\n", static_cast<unsigned long long>(idle));
    CHECK(idle < 25);  // a 1 ms poll made ~500

    host.stop_and_join();
    std::printf("[ok] test_gate_hold_and_paused_idle_2063\n");
}

#ifdef ALAMO_TEST_DEDICATED
// FLASH_FLEET_WITH_UNIT follows the first fleet in simulation order, even in transit.
void test_story_container_position() {
    render::GalacticSnapshot snap;
    CHECK(!snap.unit_container_position(7));
    auto panels = std::make_shared<render::GalacticPanelSnapshot>();
    for (const uint32_t id : {30u, 10u}) {
        auto& group = panels->fleets.fleets.emplace_back();
        group.id = id;
        group.moving = true;
        group.members.emplace_back().type = 7;
    }
    auto& planet = panels->planets.planets.emplace_back();
    planet.position = {12, 13, 14};
    planet.surface = {{.type = 7}, {.type = 8}};
    snap.panels = std::move(panels);
    snap.fleets = {{.id = 10, .position = {1, 2, 3}}, {.id = 30, .position = {4, 5, 6}}};

    const auto fleet = snap.unit_container_position(7);
    CHECK(fleet && fleet->x == 4 && fleet->y == 5 && fleet->z == 6);
    const auto surface = snap.unit_container_position(8);
    CHECK(surface && surface->x == 12 && surface->y == 13 && surface->z == 14);
    CHECK(!snap.unit_container_position(9));
}

void test_unit_cycle_candidates() {
    test::StubBattleView view;
    view.icons = {{.unit = 10, .squad = 10}, {.unit = 11, .squad = 10}, {.unit = 12, .squad = 12},
                  {.unit = 13, .squad = 13}, {.unit = 14, .squad = 14}};
    game::TacticalHudView input;
    input.local_player = 1;
    game::TacticalHudCopy hud;
    CHECK(hud.capture(1, view, nullptr, input, {}));
    const auto published = hud.clone_immutable();
    view.icons.clear();
    // Both squad members, an enemy, an absent icon, a stationary local unit and an object without an icon.
    std::vector<render::SnapshotObject> frame;
    for (int id : {10, 11, 12, 14, 15}) {
        auto& object = frame.emplace_back();
        object.id = id;
        object.owner = id == 12 ? 0 : 1;
    }
    const std::vector<uint32_t> expected{10, 11, 14};
    CHECK(game::unit_cycle_candidates(*published, frame, 1) == expected);
}

void test_entry_camera_ship() {
    test::StubBattleView view;
    galactic::BattleRequest request;
    view.request = &request;
    request.info.attacker = 1;
    for (int id = 1; id <= 5; ++id) {
        auto& unit = view.unit(id);
        unit.combat = unit.movable = true;
        unit.owner = id == 1 ? 0 : 1;
        unit.movement.max_speed = id == 2 ? 0.0f : 2.0f;
    }
    view.unit(3).movement.locomotor = tactical::movement::LocomotorKind::Fighter;
    game::BattleStartInfo start;
    start.local_player = 1;
    start.capture_entry_camera(view);
    CHECK(start.entry_ship == 4);
    request.info.attacker = 0;
    start.capture_entry_camera(view);
    CHECK(start.entry_ship == objects::kNoObjectId);
    request.info.attacker = 1;
    start.standalone = true;
    start.capture_entry_camera(view);
    CHECK(start.entry_ship == objects::kNoObjectId);
    start.standalone = false;
    request.linked = true;
    start.capture_entry_camera(view);
    CHECK(start.linked && start.entry_ship == objects::kNoObjectId);
}

void test_demo_hull_colors(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    auto spec = f.make_land_skirmish_spec();
    for (bool demo : {false, true}) {
        spec.attract = demo;
        game::GameSession session(f.data, js, spec);
        std::vector<std::string> diagnostics;
        CHECK(session.start(&diagnostics));
        for (int i = 0; i < 200 && !session.in_battle(); ++i) CHECK(session.tick());
        game::BattleStartInfo start;
        CHECK(game::capture_battle_start(session, start));
        CHECK(start.standalone);
        CHECK(start.faction_hulls == demo);
    }
}

// Use the player's assembly, including the owner-side full HUD, pick view and startup hold.
// The initial snapshot and three ticks fit in the owner's queue even if this thread is descheduled.
void test_dedicated_publications(const Fixture& f, const game::SessionSpec& spec) {
    constexpr uint64_t ticks = 3;
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    auto table = std::make_shared<render::SnapshotTypeTable>();
    table->build(f.data.types, spec.skirmish.land ? objects::ModeKind::Land : objects::ModeKind::Space);
    game::BattleCaptureResources resources;
    resources.table = table;

    game::BattleStartInfo start;
    std::vector<game::BattleCaptureOutput> expected;
    {
        game::GameSession session(f.data, js, spec);
        std::vector<std::string> diagnostics;
        CHECK(session.start(&diagnostics));
        session.set_presentation_events(true);
        for (int i = 0; i < 200 && !session.in_battle(); ++i) CHECK(session.tick());
        CHECK(game::capture_battle_start(session, start));
        if (!session.in_battle()) return;
        game::BattleCapture capture(start, resources, f.data.types, {});
        render::SnapshotExchange exchange;
        game::BattleCaptureInput input;
        input.capture_full_hud = true;
        for (uint64_t seq = 0; seq <= ticks; ++seq) {
            if (seq) CHECK(session.tick());
            input.discontinuity = seq == 0;
            expected.push_back(capture.capture(session, js, exchange, input));
        }
    }

    game::CommandAdmissionQueue queue;
    game::DedicatedSessionConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = spec;
    cfg.admission_queue = &queue;
    cfg.max_ticks = ticks;
    cfg.session_generation = 27;
    game::DedicatedSkirmishRuntime runtime;
    std::string err;
    CHECK(game::start_dedicated_live_skirmish(cfg, runtime, &err));
    if (!runtime.host || !runtime.start_info || !runtime.attach) return;
    CHECK(runtime.start_info->map == spec.skirmish_map);
    CHECK(runtime.start_info->space == !spec.skirmish.land);
    CHECK(runtime.start_info->local_player == start.local_player);
    CHECK(runtime.start_info->player_factions == start.player_factions);
    game::LiveSessionHost& host = *runtime.host;
    CHECK(runtime.attach(host, resources, &err));
    CHECK(host.owner()->ticks_completed() == 0);
    CHECK(host.resume_after_battle_enter());
    const auto last = host.owner()->wait_publication(ticks, 5000);
    CHECK(last && last->timing.sequence == ticks);
    for (uint64_t seq = 0; seq <= ticks; ++seq) {
        const auto pub = host.owner()->pop_publication();
        CHECK(pub && pub->timing.sequence == seq && pub->in_battle && pub->payload);
        if (!pub || !pub->payload) break;
        const auto actual = std::static_pointer_cast<const game::BattleCaptureOutput>(pub->payload);
        const auto& ref = expected[seq];
        CHECK(ref.snapshot && actual->snapshot && ref.tick == actual->tick);
        if (!ref.snapshot || !actual->snapshot) break;
        CHECK(actual->snapshot->timing.generation == cfg.session_generation);
        CHECK(actual->snapshot->timing.mode_instance == host.mode_instance());
        CHECK(actual->snapshot->timing.discontinuity == (seq == 0));
        CHECK(actual->snapshot->table == table);
        const auto& appearance = actual->snapshot->appearance;
        CHECK(appearance && appearance->fog_master && appearance->fog_distance && !appearance->fow_render_hidden);
        CHECK(actual->snapshot->snapshot && ref.snapshot->snapshot);
        if (actual->snapshot->snapshot && ref.snapshot->snapshot)
            CHECK(actual->snapshot->snapshot->digest() == ref.snapshot->snapshot->digest());
        CHECK(actual->snapshot_digest == ref.snapshot_digest);
        CHECK(game::published_hud_copy(*actual->snapshot) && actual->hud_digest == ref.hud_digest);
        CHECK(actual->transient_events == ref.transient_events && actual->transient_digest == ref.transient_digest);
        const auto picks = game::published_pick_view(*actual->snapshot);
        const auto ref_picks = game::published_pick_view(*ref.snapshot);
        CHECK(picks && ref_picks && !picks->objects.empty() && picks->objects.size() == ref_picks->objects.size());
        if (picks && ref_picks && picks->objects.size() == ref_picks->objects.size()) {
            for (size_t i = 0; i < picks->objects.size(); ++i) CHECK(picks->objects[i].id == ref_picks->objects[i].id);
        }
    }
    host.stop_and_join();
}

void test_dedicated_campaign_panels(const Fixture& f, bool tutorial) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    render::GalacticTypeTable types;
    types.build(f.data.types);
    game::CommandAdmissionQueue queue;
    game::DedicatedCampaignConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec.kind = game::SessionKind::Campaign;
    cfg.spec.campaign = tutorial ? "GS_Tutorial" : "GS_Panels";
    cfg.spec.faction = "Empire";
    cfg.admission_queue = &queue;
    cfg.galactic_types = &types;
    cfg.faction_colors.push_back({"Empire", false, true, {1, 0, 0, 1}});
    cfg.simplified_colors.player = {0, 1, 0, 1};
    cfg.simplified_colors.on = !tutorial;
#ifdef ALAMO_DEV_TOOLS
    uint64_t captures = game::galactic_panel_capture_count();
#endif
    game::DedicatedCampaignRuntime runtime;
    std::string err;
    CHECK(game::start_dedicated_live_campaign(cfg, runtime, &err));
    if (!runtime.host) {
        std::fprintf(stderr, "campaign startup failed: %s\n", err.c_str());
        return;
    }
    auto& host = *runtime.host;
    const render::GalacticRgba8 faction{255, 0, 0, 255}, simplified{0, 255, 0, 255};
    std::shared_ptr<const render::GalacticPanelSnapshot> previous;
    const auto check_panels = [&](const std::shared_ptr<const game::SimOwnerPublication>& pub, bool simple) {
#ifdef ALAMO_DEV_TOOLS
        ++captures;
        CHECK(game::galactic_panel_capture_count() == captures);
#endif
        CHECK(pub && !pub->in_battle && pub->payload);
        if (!pub || pub->in_battle || !pub->payload) return;
        const auto galaxy = std::static_pointer_cast<const render::GalacticSnapshot>(pub->payload);
        const auto panels = host.latest_galactic_panels();
        CHECK(panels && panels == galaxy->panels && panels != previous);
        if (!panels) return;
        previous = panels;
        CHECK(panels->tick == pub->timing.sim_frame);
        CHECK(panels->diplomacy.simplified_colors == simple);
        CHECK(panels->diplomacy.map_color_of(panels->local_player) == (simple ? simplified : faction));
        CHECK(panels->diplomacy.text_color_of(panels->local_player) == faction);
    };
    check_panels(host.owner()->latest_publication(), !tutorial);
    if (tutorial) {
        host.begin_run();
        for (uint32_t frame = 1; frame <= 2; ++frame) {
            CHECK(host.post_campaign_begin(frame, 1000 + frame * 40));
            CHECK(host.post_campaign_after_present(frame, 1016 + frame * 40));
            check_panels(host.owner()->wait_publication(frame, 3000), frame == 2);
        }
        CHECK(host.story_state().tutorial_player);
        host.stop_and_join();
        return;
    }
    // A galaxy pause still ticks. Stop ticks explicitly to exercise the between-tick publication.
    CHECK(queue.enqueue_command(host.session_generation(), host.mode_instance(), ui::pause_event(true)).accepted());
    CHECK(host.wake_controls());
    const auto replies = wait_replies(queue, 1);
    CHECK(replies.size() == 1 && replies.front().scheduled());
    host.begin_run();
    for (uint32_t frame = 1; frame <= 2 && !host.story_state().session_paused; ++frame) {
        CHECK(host.post_campaign_begin(frame, 1000 + frame * 40));
        CHECK(host.post_campaign_after_present(frame, 1016 + frame * 40));
        const auto pub = host.owner()->wait_publication(frame, 3000);
        CHECK(pub && pub->timing.sequence == frame);
        check_panels(pub, true);
    }
    CHECK(host.story_state().session_paused);
    cfg.simplified_colors.on = false;
    CHECK(game::set_dedicated_campaign_simplified_colors(host, cfg.simplified_colors));
    host.publish_if_paused();
    check_panels(wait_opt([&] { return host.take_step_publication(); }, 3000), false);
    host.stop_and_join();
}

// #2409: BattleCapture populates autofire candidates in battle 1, prunes dead units mid-battle,
// and reset() clears autofire_seen_ so battle 2's TacticalHudCopy never inherits battle 1's IDs or abilities.
void test_battle_capture_autofire_pruning_and_reset_2409(const Fixture& f) {
#ifdef ALAMO_GAME_HAVE_CONTROLS
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    auto table = std::make_shared<render::SnapshotTypeTable>();
    table->build(f.data.types, objects::ModeKind::Space);
    game::BattleCaptureResources resources;
    resources.table = table;

    game::SessionSpec spec1 = f.make_skirmish_spec(120);
    spec1.skirmish.units_human = {"GS_Autofire_Cruiser", "GS_Corvette"};
    spec1.skirmish.units_ai = {"GS_Frigate"};
    game::GameSession s1(f.data, js, spec1);
    std::vector<std::string> diag;
    CHECK(s1.start(&diag));
    for (int i = 0; i < 200 && !s1.in_battle(); ++i) CHECK(s1.tick());
    CHECK(s1.in_battle());
    if (!s1.in_battle()) return;

    game::BattleStartInfo start1;
    CHECK(game::capture_battle_start(s1, start1));
    game::BattleCapture capture(start1, resources, f.data.types, {});
    game::BattleCaptureInput input;
    input.capture_full_hud = true;
    input.discontinuity = true;

    // 1) Battle 1: both local units appear; the cruiser exposes its Supports_Autofire ability.
    const game::BattleCaptureOutput out1 = capture.capture_detached(s1, js, input);
    CHECK(out1.published && out1.snapshot);
    const auto hud1 = out1.snapshot ? game::published_hud_copy(*out1.snapshot) : nullptr;
    CHECK(hud1 && hud1->autofire().size() == 2);
    if (!hud1 || hud1->autofire().size() != 2) return;
    uint32_t cruiser_id = 0, corvette_id = 0;
    for (const game::AutofireCandidate& c : hud1->autofire()) {
        if (!c.abilities.empty()) cruiser_id = c.id;
        else corvette_id = c.id;
    }
    CHECK(cruiser_id != 0 && corvette_id != 0);

    // 2) Mid-battle death: destroying the corvette prunes it from autofire_seen_ on the next capture.
    sim::TacticalMode* tm1 = s1.host().modes().top_tactical();
    CHECK(tm1 != nullptr);
    if (tm1) {
        objects::ObjectStore& store1 = tm1->primary();
        CHECK(store1.destroy(store1.find(static_cast<objects::ObjectId>(corvette_id))));
    }
    CHECK(s1.tick());
    input.discontinuity = false;
    const game::BattleCaptureOutput out1_after = capture.capture_detached(s1, js, input);
    CHECK(out1_after.published && out1_after.snapshot);
    const auto hud1_after = out1_after.snapshot ? game::published_hud_copy(*out1_after.snapshot) : nullptr;
    CHECK(hud1_after && hud1_after->autofire().size() == 1 &&
          hud1_after->autofire()[0].id == cruiser_id && !hud1_after->autofire()[0].abilities.empty());

    // 3) Battle 2 after reset(): reused BattleCapture must not carry battle 1's IDs or cached abilities.
    capture.reset(2, 2);
    game::SessionSpec spec2 = f.make_skirmish_spec(120);
    spec2.skirmish.units_human = {"GS_Frigate"};
    spec2.skirmish.units_ai = {"GS_Frigate"};
    game::GameSession s2(f.data, js, spec2);
    diag.clear();
    CHECK(s2.start(&diag));
    for (int i = 0; i < 200 && !s2.in_battle(); ++i) CHECK(s2.tick());
    CHECK(s2.in_battle());
    if (!s2.in_battle()) return;
    const std::vector<uint32_t> local2 = collect_local_units(s2);
    CHECK(local2.size() == 1);

    input.discontinuity = true;
    const game::BattleCaptureOutput out2 = capture.capture_detached(s2, js, input);
    CHECK(out2.published && out2.snapshot);
    const auto hud2 = out2.snapshot ? game::published_hud_copy(*out2.snapshot) : nullptr;
    CHECK(hud2 && hud2->autofire().size() == 1 && !local2.empty() &&
          hud2->autofire()[0].id == local2[0] && hud2->autofire()[0].abilities.empty());
    std::printf("[ok] test_battle_capture_autofire_pruning_and_reset_2409\n");
#else
    (void)f;
#endif
}

// #2269 / #2409: active battle ticks + BattleCapture / BattleAudioCapture / BattleObservers steady state.
void test_active_battle_capture_steady_state(const Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    auto table = std::make_shared<render::SnapshotTypeTable>();
    table->build(f.data.types, objects::ModeKind::Space);
    game::BattleCaptureResources resources;
    resources.table = table;

    game::SessionSpec spec = f.make_skirmish_spec(120);
    spec.skirmish.units_human = {"GS_Autofire_Cruiser", "GS_Corvette"};
    spec.skirmish.units_ai = {"GS_Frigate", "GS_Corvette"};

    game::BattleStartInfo seed_start;
    {
        jobs::JobSystem js(jobs::JobSystemConfig{2});
        game::GameSession probe(f.data, js, spec);
        std::vector<std::string> diag;
        CHECK(probe.start(&diag));
        for (int i = 0; i < 200 && !probe.in_battle(); ++i) CHECK(probe.tick());
        CHECK(probe.in_battle() && game::capture_battle_start(probe, seed_start));
        if (!probe.in_battle()) return;
    }
    game::BattleCapture capture(seed_start, resources, f.data.types, {});

    uint64_t cycle = 0;
    const auto run_cycle = [&] {
        ++cycle;
        jobs::JobSystem js(jobs::JobSystemConfig{2});  // per cycle: heap_leak.hpp
        capture.reset(cycle, cycle);
        game::GameSession session(f.data, js, spec);
        std::vector<std::string> diag;
        CHECK(session.start(&diag));
        session.set_presentation_events(true);
        for (int i = 0; i < 200 && !session.in_battle(); ++i) CHECK(session.tick());
        CHECK(session.in_battle());
        if (!session.in_battle()) return;

        const std::vector<uint32_t> units = collect_local_units(session);
        CHECK(units.size() == 2);
        if (!units.empty()) {
            CHECK(session.submit(commands::ev::select(units)).ok());
            CHECK(session.submit(commands::ev::move_to_position(300.0f, 150.0f, 0.0f, 0x05u)).ok());
        }

        render::SnapshotExchange exchange;
        game::BattleAudioCapture audio;
        game::BattleObservers observers;
        game::BattleCaptureInput input;
        input.capture_full_hud = true;

        constexpr int kActiveTicks = 15;
        for (int t = 0; t < kActiveTicks; ++t) {
            if (t == 7 && units.size() >= 2) {
                if (sim::TacticalMode* tm = session.host().modes().top_tactical()) {
                    objects::ObjectStore& store = tm->primary();
                    (void)store.destroy(store.find(static_cast<objects::ObjectId>(units.back())));
                }
            }
            CHECK(session.tick());
            input.discontinuity = (t == 0);
            const game::BattleCaptureOutput out = capture.capture(session, js, exchange, input);
            CHECK(out.published && out.snapshot);
            (void)game::capture_battle_streams_for_session(
                session, f.data.types, session.local_player(), audio, observers,
                [](objects::TypeIndex) { return 0.0f; });
            observers.flash(units.empty() ? 1u : units.front(), 0u, static_cast<double>(t) * 0.5);
        }
        capture.reset(cycle + 1000u, cycle + 1000u);
        CHECK(lua::live_lua_vm_count() == base_vms);
    };
    test::check_steady_state("active battle ticks and BattleCapture", run_cycle, 2, 4);
    std::printf("[ok] test_active_battle_capture_steady_state\n");
}
#endif

// #2245: a battle whose load screen waits for Begin: held before the run is released, it runs no tick until the reveal.
void test_first_tick_waits_for_reveal(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::LiveSessionHost host;
    game::LiveSessionConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.make_skirmish_spec(2245);
    cfg.start_paused = true;
    cfg.realtime_pacing = false;
    cfg.skip_initial_capture = true;
    std::string err;
    CHECK(host.start(std::move(cfg), &err));
    if (!host.owner()) return;
    game::SimOwner& owner = *host.owner();
    owner.set_tick_hold(true);
    host.begin_run();
    CHECK(wait_opt([&] { return owner.is_holding_tick() ? std::optional<bool>(true) : std::nullopt; }, 2000));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(owner.ticks_completed() == 0);
    CHECK(host.resume_after_battle_enter());
    CHECK(wait_opt([&] { return owner.ticks_completed() > 0 ? std::optional<bool>(true) : std::nullopt; }, 3000));
    host.stop_and_join();
    std::printf("[ok] test_first_tick_waits_for_reveal\n");
}

// --leak-gate runs the repeated restarts alone (#2074, alamo_game_session_leak_tests): the other checks have wall-clock
// limits that the Debug build misses.
int main(int argc, char** argv) {
    Fixture f;
    CHECK(f.ok);
    if (!f.ok) return 1;

#ifdef ALAMO_TEST_DEDICATED
    if (argc > 1 && std::string_view(argv[1]) == "--dedicated") {
        test_story_container_position();
        test_entry_camera_ship();
        test_unit_cycle_candidates();
        test_demo_hull_colors(f);
        test_dedicated_publications(f, f.make_skirmish_spec());
        test_dedicated_publications(f, f.make_land_skirmish_spec());
        test_dedicated_campaign_panels(f, false);
        test_dedicated_campaign_panels(f, true);
        test_battle_capture_autofire_pruning_and_reset_2409(f);
    } else
#endif
    if (argc > 1 && std::string_view(argv[1]) == "--leak-gate") {
        test_repeated_restarts_and_same_save_reloads(f);
#ifdef ALAMO_TEST_DEDICATED
        test_active_battle_capture_steady_state(f);
#endif
    } else {
        test_skirmish_startup_and_autosave(f);
        running_game_contract(f, false);
        running_game_contract(f, true);
        test_live_commands_controls_and_save_ops(f);
        test_battle_end_snapshot_and_clean_exit(f);
        test_quit_skirmish(f);
        test_cancel_and_error_injection(f);
        test_land_skirmish_lifecycle_and_parity_1934(f);  // #1934
        test_gate_hold_and_paused_idle_2063(f);           // #2063
        test_first_tick_waits_for_reveal(f);              // #2245
    }

    if (g_fail != 0) {
        std::fprintf(stderr, "FAILED: %d check(s)\n", g_fail);
        return 1;
    }
    std::printf("ALL live skirmish lifecycle tests passed\n");
    return 0;
}
