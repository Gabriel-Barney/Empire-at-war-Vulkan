// #1909 (10s · lifecycle): Verify Lua VM ownership (creation, calls, finalization, close), failed startup,
// failed restore, AI + detached GC teardown, immutable story text without a live UI fixture, shared profiler
// isolation, and zero-worker determinism on the dedicated SimOwner thread.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "alamo/core/hash.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/save_games.hpp"
#include "alamo/game/sim_owner.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/sim/story_session.hpp"
#include "alamo/test/galactic_dummies.hpp"
#include "alamo/test/support.hpp"
#include "alamo/vfs/vfs.hpp"
#ifdef ALAMO_GAME_HAVE_UI
#include "alamo/ui/hud_components.hpp"
#endif

using namespace alamo;
namespace fs = std::filesystem;
using ::alamo::test::g_fail;
using ::alamo::test::write_file;

namespace {

// Global lifecycle trace collector guarded by a mutex (single test binary, sequential subtests).
struct TraceCollector {
    std::mutex mu;
    std::vector<lua::LuaVmTraceRecord> records;
    void clear() {
        std::lock_guard<std::mutex> lk(mu);
        records.clear();
    }
    std::vector<lua::LuaVmTraceRecord> snapshot() {
        std::lock_guard<std::mutex> lk(mu);
        return records;
    }
};

TraceCollector g_trace;

void trace_hook(const lua::LuaVmTraceRecord& r) noexcept {
    try {
        std::lock_guard<std::mutex> lk(g_trace.mu);
        g_trace.records.push_back(r);
    } catch (...) {
    }
}

struct TraceGuard {
    lua::LuaVmTraceHook prev = nullptr;
    TraceGuard() {
        g_trace.clear();
        prev = lua::set_lua_vm_trace_hook(&trace_hook);
    }
    ~TraceGuard() { lua::set_lua_vm_trace_hook(prev); }
};

void put_u32_le(std::string& s, uint32_t v) {
    for (int i = 0; i < 4; ++i) s.push_back(static_cast<char>((v >> (8 * i)) & 0xFFu));
}

void write_dat(const fs::path& p, const std::vector<std::pair<std::string, std::u16string>>& entries) {
    std::string out;
    put_u32_le(out, static_cast<uint32_t>(entries.size()));
    for (const auto& [k, v] : entries) {
        put_u32_le(out, alamo::name_crc(k));
        put_u32_le(out, static_cast<uint32_t>(v.size()));
        put_u32_le(out, static_cast<uint32_t>(k.size()));
    }
    for (const auto& [k, v] : entries) {
        (void)k;
        for (char16_t ch : v) {
            out.push_back(static_cast<char>(ch & 0xFFu));
            out.push_back(static_cast<char>((ch >> 8) & 0xFFu));
        }
    }
    for (const auto& [k, v] : entries) {
        (void)v;
        out.append(k);
    }
    write_file(p, out);
}

const char* kTypes = R"(<GS>
 <Planet Name="GS_Planet"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain><Planet_Credit_Value>10</Planet_Credit_Value></Planet>
 <SpaceUnit Name="GS_Frigate"><Victory_Relevant>Yes</Victory_Relevant>
  <Tactical_Health>900</Tactical_Health><Max_Speed>3.0</Max_Speed><Max_Rate_Of_Turn>2.0</Max_Rate_Of_Turn>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><AI_Combat_Power>1000</AI_Combat_Power>
  <CategoryMask>Frigate</CategoryMask><Population_Value>2</Population_Value><Armor_Type>Armor_Ship</Armor_Type>
  <Behavior>SELECTABLE</Behavior><SpaceBehavior>STARSHIP_LOCOMOTOR, REVEAL</SpaceBehavior>
  <Space_FOW_Reveal_Range>800</Space_FOW_Reveal_Range></SpaceUnit>
</GS>
)";

const char* kFactions = R"(<Factions>
 <Faction Name="Empire"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicEmpire</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap></Faction>
 <Faction Name="Rebel"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicRebel</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap></Faction>
</Factions>
)";

struct Fixture {
    fs::path root;
    game::GameData data;
    game::SessionSpec campaign_spec;
    game::StoryTextLookup immutable_text;
    std::shared_ptr<terrain::MapData> space_map;
};

bool build_fixture(Fixture& f) {
    f.root = fs::temp_directory_path() / "alamo_sim_owner_lifecycle_10s";
    std::error_code ec;
    remove_all_long(f.root, ec);
    const fs::path x = f.root / "Data/XML";
    write_file(x / "GameObjectFiles.xml", "<GameObjectFiles><File>GSTypes.xml</File></GameObjectFiles>\n");
    write_file(x / "GSTypes.xml", ::alamo::test::with_galactic_dummies(kTypes));
    write_file(x / "HardPointDataFiles.xml", "<Hard_Point_Files></Hard_Point_Files>\n");
    write_file(x / "FactionFiles.xml", "<FactionFiles><File>GSFactions.xml</File></FactionFiles>\n");
    write_file(x / "GSFactions.xml", kFactions);
    write_file(x / "TradeRouteFiles.xml", "<TradeRouteFiles></TradeRouteFiles>\n");
    write_file(x / "CampaignFiles.xml", "<CampaignFiles><File>GSCampaigns.xml</File></CampaignFiles>\n");
    write_file(x / "GSCampaigns.xml",
               "<Campaigns><Campaign Name=\"GC_10S\"><Locations>GS_Planet</Locations>"
               "<Is_Listed>Yes</Is_Listed><Starting_Active_Player>Empire</Starting_Active_Player>"
               "<Starting_Credits>Empire, 1000</Starting_Credits><Starting_Tech_Level>Empire, 1</Starting_Tech_Level>"
               "<Story_Name>Empire, Story_Plots_10s.xml</Story_Name>"
               "<Starting_Forces>Empire, GS_Planet, GS_Frigate</Starting_Forces>"
               "</Campaign></Campaigns>\n");
    write_file(x / "Story_Plots_10s.xml",
               "<Story_Mode_Plots><Lua_Script>Story_10s</Lua_Script><Active_Plot>Story_10s.xml</Active_Plot>"
               "<Suspended_Plot /></Story_Mode_Plots>\n");
    write_file(x / "Story_10s.xml",
               "<Story>\n"
               " <Event Name=\"Boot10s\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
               "<Story_Chapter>1</Story_Chapter><Story_Dialog_Popup>False</Story_Dialog_Popup><Story_Tag>Boot10s</Story_Tag></Event>\n"
               "</Story>\n");
    write_file(f.root / "Data/Scripts/Story/Story_10s.lua",
               "function Base_Definitions()\n"
               "  ServiceRate = 0.1\n"
               "  local ev = Get_Story_Plot('Story_10s.xml').Get_Event('Boot10s')\n"
               "  ev.Set_Dialog('Dialog_10s')\n"
               "  ev.Clear_Dialog_Text()\n"
               "  ev.Add_Dialog_Text('TEXT_10S_GREETING', 42)\n"
               "  ev.Add_Dialog_Text('TEXT_10S_MISSING')\n"
               "end\n"
               "function main()\n"
               "  local t = {}\n"
               "  for i = 1, 64 do t[i] = 'gc_pressure_' .. tostring(i) end\n"
               "end\n");
    write_file(x / "GameConstants.xml",
               "<GameConstants><Damage_Types>Damage_Default</Damage_Types>"
               "<Armor_Types>Armor_Default, Armor_Ship</Armor_Types></GameConstants>\n");
    write_dat(f.root / "Data/Text/MasterTextFile_ENGLISH.DAT",
              {{"TEXT_10S_GREETING", u"\u00DC""berfall Sektor %s"}});

    std::string err;
    if (!game::load_game_data_dir(path_to_utf8(f.root), f.data, &err)) {
        std::fprintf(stderr, "load_game_data_dir failed: %s\n", err.c_str());
        return false;
    }

#ifdef ALAMO_GAME_HAVE_UI
    {
        // Build TextDatabase, snapshot to immutable StoryTextLookup, then DESTROY TextDatabase immediately.
        vfs::VfsConfig vcfg;
        vcfg.foc_root = path_to_utf8(f.root);
        vcfg.eaw_root = "";
        auto v = vfs::Vfs::create(vcfg);
        ui::TextDatabase db;
        CHECK(v && ui::load_master_text(*v, "ENGLISH", db));
        f.immutable_text = ui::make_text_lookup(db.snapshot());
    }
#else
    f.immutable_text = [](std::string_view key, std::string& out) {
        if (key == "TEXT_10S_GREETING") {
            out = "\xC3\x9C""berfall Sektor %d";
            return true;
        }
        return false;
    };
#endif

    f.campaign_spec.kind = game::SessionKind::Campaign;
    f.campaign_spec.campaign = "GC_10S";
    f.campaign_spec.seed = 101;

    f.space_map = std::make_shared<terrain::MapData>();
    f.space_map->space.present = true;
    for (int i = 0; i < 3; ++i) {
        f.space_map->space.playable_min[i] = -2000.0f;
        f.space_map->space.playable_max[i] = 2000.0f;
    }
    f.space_map->playable.present = f.space_map->playable.has_outer_box = true;
    for (int i = 0; i < 3; ++i) {
        f.space_map->playable.outer_min[i] = -2000.0f;
        f.space_map->playable.outer_max[i] = 2000.0f;
    }
    return true;
}

void verify_vm_trace(const std::vector<lua::LuaVmTraceRecord>& recs, std::thread::id owner_tid, bool require_at_least_one) {
    std::unordered_map<uint64_t, bool> open_vms;
    size_t created = 0, closed = 0, foreign_calls = 0, foreign_closes = 0;
    for (const auto& r : recs) {
        switch (r.event) {
            case lua::LuaVmTraceEvent::Created:
                open_vms[r.vm_id] = true;
                ++created;
                CHECK(r.thread == owner_tid);
                break;
            case lua::LuaVmTraceEvent::Claimed:
                break;
            case lua::LuaVmTraceEvent::Call:
                if (r.thread != r.owner) ++foreign_calls;
                break;
            case lua::LuaVmTraceEvent::Finalized:
                CHECK(r.thread == r.owner);
                break;
            case lua::LuaVmTraceEvent::Closed:
                ++closed;
                if (r.thread != r.owner && !r.finalized_for_close) ++foreign_closes;
                open_vms.erase(r.vm_id);
                break;
        }
    }
    CHECK(foreign_calls == 0);
    CHECK(foreign_closes == 0);
    CHECK(open_vms.empty());
    CHECK(created == closed);
    if (require_at_least_one) CHECK(created >= 1);
}

void test_successful_lifecycle_text_and_profiler(const Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    TraceGuard tg;

    // Enable shared tick profiler before start to verify SimOwner disables it and keeps it off.
    profile::start(64);
    CHECK(profile::enabled());
    const uint64_t ticks_before = profile::ticks_recorded();

    jobs::JobSystem sim_js(jobs::JobSystemConfig{2});
    game::SimOwnerConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &sim_js;
    cfg.spec = f.campaign_spec;
    cfg.story_text = f.immutable_text;
    cfg.max_ticks = 8;
    cfg.realtime_pacing = false;

    std::atomic<bool> saw_translated_text{false};
    game::SimOwnerHooks hooks;
    hooks.on_after_tick = [&](const game::GameSession& s, uint64_t tick, std::string&) {
        if (tick == 2) {
            if (const sim::StorySession* story = s.host().story()) {
                if (const lua::StoryHolocron* h = story->holocron()) {
                    for (const lua::StoryHolocronEntry& e : h->entries()) {
                        if (e.tag == "Boot10s") {
                            const auto lines = h->lines(e);
                            if (lines.size() == 2 &&
                                lines[0] == "\xC3\x9C""berfall Sektor 42" &&
                                lines[1] == "TEXT_10S_MISSING")
                                saw_translated_text.store(true, std::memory_order_release);
                        }
                    }
                }
            }
        }
        return true;
    };
    hooks.capture_fn = [](const game::GameSession& s, jobs::JobSystem&, uint64_t seq,
                          std::shared_ptr<const void>& out_payload, size_t& out_bytes, std::string&) {
        auto frame_copy = std::make_shared<uint64_t>(s.host().frame());
        out_payload = frame_copy;
        out_bytes = sizeof(uint64_t);
        (void)seq;
        return true;
    };

    game::SimOwner owner;
    std::string err;
    CHECK(owner.start(cfg, hooks, &err));
    CHECK(!profile::enabled());
    const std::thread::id owner_tid = owner.owner_thread_id();
    CHECK(owner_tid != std::thread::id{} && owner_tid != std::this_thread::get_id());

    const auto last = owner.wait_publication(8, 10000);
    CHECK(last && last->timing.sequence >= 8);
    owner.join();

    CHECK(owner.completed() && !owner.failed());
    CHECK(owner.ticks_completed() == 8);
    CHECK(saw_translated_text.load(std::memory_order_acquire));
    CHECK(!profile::enabled());
    CHECK(profile::ticks_recorded() == ticks_before);

    // Independent per-thread monotonic timestamps correlate with tick and frame IDs.
    const auto timings = owner.tick_timings();
    CHECK(timings.size() == 8);
    for (size_t i = 0; i < timings.size(); ++i) {
        CHECK(timings[i].tick == i + 1);
        CHECK(timings[i].start_ns > 0 && timings[i].start_ns <= timings[i].logic_end_ns);
        CHECK(timings[i].logic_end_ns <= timings[i].capture_end_ns);
        CHECK(timings[i].capture_end_ns <= timings[i].publish_end_ns);
        CHECK(timings[i].copy_bytes == sizeof(uint64_t));
        if (i > 0) CHECK(timings[i].sim_frame > timings[i - 1].sim_frame);
    }

    CHECK(lua::live_lua_vm_count() == base_vms);
    verify_vm_trace(g_trace.snapshot(), owner_tid, true);
}

void test_failed_initialization_and_failed_restore(const Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    jobs::JobSystem sim_js(jobs::JobSystemConfig{2});

    // 1. Failed initialization (missing campaign name).
    {
        TraceGuard tg;
        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &sim_js;
        cfg.spec.kind = game::SessionKind::Campaign;
        cfg.spec.campaign = "NO_SUCH_CAMPAIGN_10S";
        cfg.story_text = f.immutable_text;

        game::SimOwner owner;
        std::string err;
        CHECK(!owner.start(cfg, {}, &err));
        CHECK(!err.empty());
        CHECK(owner.failed() && !owner.running());
        CHECK(lua::live_lua_vm_count() == base_vms);
        verify_vm_trace(g_trace.snapshot(), owner.owner_thread_id(), false);
    }

    // 2. Failed restore (corrupt / truncated save file).
    {
        TraceGuard tg;
        const fs::path bad_save = f.root / "corrupt_10s.alsv";
        write_file(bad_save, "ALSV_CORRUPT_TRUNCATED");
        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &sim_js;
        cfg.save_path = path_to_utf8(bad_save);
        cfg.story_text = f.immutable_text;

        game::SimOwner owner;
        std::string err;
        CHECK(!owner.start(cfg, {}, &err));
        CHECK(!err.empty());
        CHECK(owner.failed() && !owner.running());
        CHECK(lua::live_lua_vm_count() == base_vms);
        verify_vm_trace(g_trace.snapshot(), owner.owner_thread_id(), false);
    }
}

void test_restore_and_zero_worker_determinism(const Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    const fs::path saves_dir = f.root / "saves";
    std::error_code ec;
    fs::create_directories(saves_dir, ec);
    std::string save_path;

    // Create a clean save on a short inline session.
    {
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        auto s = std::make_unique<game::GameSession>(f.data, js, f.campaign_spec, f.immutable_text);
        CHECK(s->start());
        for (int i = 0; i < 3; ++i) CHECK(s->tick());
        std::string err;
        CHECK(game::save_game(*s, path_to_utf8(saves_dir), "restore_10s", "s10", 1, &save_path, &err));
    }

    // Inline zero-worker reference restore for 10 ticks.
    CrcLog ref_crc;
    {
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        std::string err;
        auto s = game::load_game(f.data, js, save_path, &err, nullptr, nullptr, nullptr, false, nullptr,
                                 f.immutable_text);
        CHECK(s != nullptr);
        if (!s) return;
        for (int i = 0; i < 10; ++i) CHECK(s->tick());
        ref_crc = s->host().crc_log();
    }

    // Dedicated SimOwner restore at 0 workers AND 2 workers: identical CRC log + clean VM ownership.
    for (int32_t workers : {0, 2}) {
        TraceGuard tg;
        jobs::JobSystem sim_js(jobs::JobSystemConfig{workers});
        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &sim_js;
        cfg.save_path = save_path;
        cfg.story_text = f.immutable_text;
        cfg.max_ticks = 10;
        cfg.realtime_pacing = false;

        game::SimOwner owner;
        std::string err;
        CHECK(owner.start(cfg, {}, &err));
        const std::thread::id owner_tid = owner.owner_thread_id();
        owner.wait_publication(10, 10000);
        owner.join();
        CHECK(owner.completed() && !owner.failed());
        const CrcDivergence d = first_divergence(ref_crc, owner.crc_log());
        CHECK(!d.diverged && owner.crc_log().records.size() == ref_crc.records.size());
        CHECK(lua::live_lua_vm_count() == base_vms);
        verify_vm_trace(g_trace.snapshot(), owner_tid, true);
    }
}

void test_cancel_ai_handoff_and_detached_gc(const Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    jobs::JobSystem sim_js(jobs::JobSystemConfig{2});

    // (a) Cancellation of a story-bearing SimOwner mid-hold under VM trace: zero foreign calls/closes, zero leaked VMs.
    {
        TraceGuard tg;
        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &sim_js;
        cfg.spec = f.campaign_spec;
        cfg.story_text = f.immutable_text;
        cfg.max_ticks = 20;
        cfg.realtime_pacing = false;
        cfg.hold_tick = 1;
        cfg.hold_ms = 500;

        game::SimOwner owner;
        std::string err;
        CHECK(owner.start(cfg, {}, &err));
        const std::thread::id owner_tid = owner.owner_thread_id();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!owner.is_holding_tick() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(owner.is_holding_tick());
        owner.request_stop();
        owner.join();
        CHECK(!owner.failed());
        CHECK(lua::live_lua_vm_count() == base_vms);
        verify_vm_trace(g_trace.snapshot(), owner_tid, true);
    }

    // (b) AI VM handoff to a sim_js worker + return to owner thread, plus detached-GC VM finalized on owner and closed
    // on a sim_js worker joined before SimOwner destroys its session: zero foreign calls/closes, zero leaked VMs.
    {
        TraceGuard tg;
        std::atomic<bool> ai_ran{false};
        std::atomic<bool> detached_closed{false};
        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &sim_js;
        cfg.spec = f.campaign_spec;
        cfg.story_text = f.immutable_text;
        cfg.max_ticks = 2;
        cfg.realtime_pacing = false;

        game::SimOwnerHooks hooks;
        hooks.on_session_ready = [&](game::GameSession&, std::string& ready_err) -> bool {
            // AI-style VM created on owner, handed off to worker via claim_ownership, returned to owner before close.
            lua::LuaHost vm_host;
            auto ai_vm = std::make_unique<lua::LuaVm>(vm_host);
            if (!ai_vm->run("function ai_step(x) return x + 41 end", "ai_10s.lua", &ready_err)) return false;
            jobs::JobCounter ai_done;
            sim_js.spawn(ai_done, [&] {
                ai_vm->claim_ownership();
                if (ai_vm->run("if ai_step(1) ~= 42 then error('bad') end", "ai_call.lua"))
                    ai_ran.store(true, std::memory_order_release);
            });
            sim_js.wait(ai_done);
            ai_vm->claim_ownership();
            ai_vm.reset();

            // Detached-GC VM: finalized on owner thread, closed on sim_js worker and joined before owner exits.
            auto gc_vm = std::make_unique<lua::LuaVm>(vm_host);
            if (!gc_vm->run("t = {}; for i = 1, 64 do t[i] = 'gc_' .. i end", "gc_10s.lua", &ready_err))
                return false;
            gc_vm->finalize_for_close();
            jobs::JobCounter gc_done;
            sim_js.spawn(gc_done, [vm = gc_vm.release(), &detached_closed] {
                delete vm;
                detached_closed.store(true, std::memory_order_release);
            });
            sim_js.wait(gc_done);
            return true;
        };

        game::SimOwner owner;
        std::string err;
        CHECK(owner.start(cfg, hooks, &err));
        const std::thread::id owner_tid = owner.owner_thread_id();
        owner.wait_publication(2, 10000);
        owner.join();
        CHECK(owner.completed() && !owner.failed());
        CHECK(ai_ran.load(std::memory_order_acquire));
        CHECK(detached_closed.load(std::memory_order_acquire));
        CHECK(lua::live_lua_vm_count() == base_vms);
        verify_vm_trace(g_trace.snapshot(), owner_tid, true);
    }
}

}  // namespace

int main() {
    Fixture f;
    CHECK(build_fixture(f));
    if (!g_fail) {
        test_successful_lifecycle_text_and_profiler(f);
        test_failed_initialization_and_failed_restore(f);
        test_restore_and_zero_worker_determinism(f);
        test_cancel_ai_handoff_and_detached_gc(f);
    }
    std::error_code ec;
    remove_all_long(f.root, ec);
    if (g_fail) {
        std::printf("alamo_game_sim_owner_lifecycle_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_game_sim_owner_lifecycle_tests: all passed\n");
    return 0;
}