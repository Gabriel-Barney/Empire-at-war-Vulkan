// #1909 (10s) / #1923 (10a · Lua ownership lifecycle): Windowless proof of Lua VM ownership from creation
// through permitted AI-lane handoffs, calls, detached GC / finalizers, partial startup failure, failed restore
// (corrupt, truncated-chunk, mismatched-data + 09g fallback-global isolation), mid-tick cancellation, exceptional
// joins, and clean exit on both inline owners and the dedicated SimOwner thread.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "alamo/core/bytes.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/core/save_file.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/save_checkpoint.hpp"
#include "alamo/game/save_games.hpp"
#include "alamo/game/session_swap.hpp"
#include "alamo/game/sim_owner.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/lua/ai_bridge.hpp"
#include "alamo/lua/gc_schedule.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/lua/script_remaining.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/sim/story_session.hpp"
#include "alamo/test/galactic_dummies.hpp"
#include "alamo/test/support.hpp"
#include "alamo/vfs/vfs.hpp"
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
#include "alamo/ai/tactical/tactical_ai.hpp"
#include "alamo/sim/battle_ai.hpp"
#endif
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
    TraceGuard(const TraceGuard&) = delete;
    TraceGuard& operator=(const TraceGuard&) = delete;
};

struct VmTracePolicy {
    std::thread::id owner_tid{};
    bool require_at_least_one = true;
    bool allow_worker_creation = false;    // PlanPrebuild / PlanScriptRuntime parallel load claimed onto owner
    bool allow_ai_lane_transfers = false;  // ai_lane=true (or explicit AI worker handoff) to worker & back
    bool allow_detached_close = false;     // finalize_for_close() on owner followed by close on worker
};

struct VmTraceReport {
    size_t created = 0;
    size_t closed = 0;
    size_t claims = 0;
    size_t calls = 0;
    size_t finalized = 0;
    size_t ai_lane_roundtrips = 0;  // owner -> worker claim -> worker call -> owner reclaim before Finalized/Closed
    size_t detached_closes = 0;     // finalized on owner -> closed on worker
    size_t duplicate_creates = 0;
    size_t double_closes = 0;
    size_t unknown_vm_events = 0;
    size_t access_after_close = 0;
    size_t access_after_finalize = 0;
    size_t double_finalizes = 0;
    size_t foreign_creates = 0;
    size_t foreign_calls = 0;
    size_t foreign_finalizes = 0;
    size_t foreign_closes = 0;
    size_t unexpected_transfers = 0;
    size_t unreturned_before_finalize_or_close = 0;
    size_t leaked_vms = 0;

    bool clean() const {
        return duplicate_creates == 0 && double_closes == 0 && unknown_vm_events == 0 &&
               access_after_close == 0 && access_after_finalize == 0 && double_finalizes == 0 &&
               foreign_creates == 0 && foreign_calls == 0 && foreign_finalizes == 0 &&
               foreign_closes == 0 && unexpected_transfers == 0 &&
               unreturned_before_finalize_or_close == 0 && leaked_vms == 0 && created == closed;
    }
};

VmTraceReport analyze_vm_trace(const std::vector<lua::LuaVmTraceRecord>& recs, const VmTracePolicy& policy) {
    struct VmState {
        bool exists = false;
        bool closed = false;
        bool finalized = false;
        bool owned_by_owner = false;
        bool transferred_to_worker = false;
        bool called_on_worker = false;
        std::thread::id current_owner{};
        std::thread::id created_on{};
    };

    std::unordered_map<uint64_t, VmState> states;
    VmTraceReport rep;

    for (const lua::LuaVmTraceRecord& r : recs) {
        VmState& st = states[r.vm_id];
        switch (r.event) {
            case lua::LuaVmTraceEvent::Created: {
                if (st.exists) ++rep.duplicate_creates;
                st.exists = true;
                st.closed = false;
                st.finalized = false;
                st.current_owner = r.owner;
                st.created_on = r.thread;
                st.owned_by_owner = (r.owner == policy.owner_tid);
                st.transferred_to_worker = false;
                st.called_on_worker = false;
                ++rep.created;
                if (r.thread != r.owner) ++rep.foreign_creates;
                else if (!policy.allow_worker_creation && r.thread != policy.owner_tid) ++rep.foreign_creates;
                break;
            }
            case lua::LuaVmTraceEvent::Claimed: {
                if (!st.exists) {
                    ++rep.unknown_vm_events;
                    break;
                }
                if (st.closed) {
                    ++rep.access_after_close;
                    break;
                }
                if (st.finalized || r.finalized_for_close) ++rep.access_after_finalize;
                ++rep.claims;
                const std::thread::id prev_owner = st.current_owner;
                st.current_owner = r.owner;
                if (r.thread != r.owner) {
                    ++rep.unexpected_transfers;
                    break;
                }
                if (r.owner != policy.owner_tid) {
                    if (!policy.allow_ai_lane_transfers) ++rep.unexpected_transfers;
                    if (st.owned_by_owner || prev_owner == policy.owner_tid) {
                        st.transferred_to_worker = true;
                        st.called_on_worker = false;
                    }
                } else {
                    if (prev_owner != policy.owner_tid) {
                        if (!policy.allow_worker_creation && !policy.allow_ai_lane_transfers)
                            ++rep.unexpected_transfers;
                        if (st.transferred_to_worker && st.called_on_worker) {
                            ++rep.ai_lane_roundtrips;
                            st.transferred_to_worker = false;
                            st.called_on_worker = false;
                        }
                    }
                    st.owned_by_owner = true;
                }
                break;
            }
            case lua::LuaVmTraceEvent::Call: {
                if (!st.exists) {
                    ++rep.unknown_vm_events;
                    break;
                }
                if (st.closed) {
                    ++rep.access_after_close;
                    break;
                }
                if (st.finalized || r.finalized_for_close) ++rep.access_after_finalize;
                ++rep.calls;
                if (r.thread != r.owner || r.thread != st.current_owner) ++rep.foreign_calls;
                if (r.thread != policy.owner_tid && st.transferred_to_worker) st.called_on_worker = true;
                break;
            }
            case lua::LuaVmTraceEvent::Finalized: {
                if (!st.exists) {
                    ++rep.unknown_vm_events;
                    break;
                }
                if (st.closed) {
                    ++rep.access_after_close;
                    break;
                }
                if (st.finalized) ++rep.double_finalizes;
                ++rep.finalized;
                if (r.thread != r.owner || r.thread != st.current_owner) ++rep.foreign_finalizes;
                if (r.thread != policy.owner_tid || st.current_owner != policy.owner_tid)
                    ++rep.unreturned_before_finalize_or_close;
                st.finalized = true;
                break;
            }
            case lua::LuaVmTraceEvent::Closed: {
                if (!st.exists) {
                    ++rep.unknown_vm_events;
                    break;
                }
                if (st.closed) {
                    ++rep.double_closes;
                    break;
                }
                ++rep.closed;
                st.closed = true;
                if (!r.finalized_for_close) {
                    if (r.thread != r.owner || r.thread != st.current_owner) {
                        ++rep.foreign_closes;
                    } else if (st.owned_by_owner && r.thread != policy.owner_tid) {
                        ++rep.unreturned_before_finalize_or_close;
                    } else if (!st.owned_by_owner && !policy.allow_worker_creation) {
                        ++rep.foreign_closes;
                    }
                } else {
                    if (!st.finalized) {
                        ++rep.foreign_closes;
                    } else if (r.thread != policy.owner_tid) {
                        if (!policy.allow_detached_close) ++rep.foreign_closes;
                        else ++rep.detached_closes;
                    }
                }
                break;
            }
        }
    }

    for (const auto& [id, st] : states) {
        (void)id;
        if (st.exists && !st.closed) ++rep.leaked_vms;
    }
    return rep;
}

VmTraceReport verify_vm_trace(const std::vector<lua::LuaVmTraceRecord>& recs, const VmTracePolicy& policy) {
    const VmTraceReport rep = analyze_vm_trace(recs, policy);
    if (!rep.clean() || (policy.require_at_least_one && rep.created < 1)) {
        std::fprintf(stderr,
                     "VM trace violation: created=%zu closed=%zu dup_create=%zu dbl_close=%zu unknown=%zu "
                     "after_close=%zu after_finalize=%zu dbl_finalize=%zu foreign_create=%zu foreign_call=%zu "
                     "foreign_finalize=%zu foreign_close=%zu unexpected_xfer=%zu unreturned=%zu leaked=%zu\n",
                     rep.created, rep.closed, rep.duplicate_creates, rep.double_closes, rep.unknown_vm_events,
                     rep.access_after_close, rep.access_after_finalize, rep.double_finalizes, rep.foreign_creates,
                     rep.foreign_calls, rep.foreign_finalizes, rep.foreign_closes, rep.unexpected_transfers,
                     rep.unreturned_before_finalize_or_close, rep.leaked_vms);
    }
    CHECK(rep.clean());
    if (policy.require_at_least_one) CHECK(rep.created >= 1);
    return rep;
}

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
  <Has_Space_Evaluator>True</Has_Space_Evaluator>
  <Tactical_Health>900</Tactical_Health><Max_Speed>3.0</Max_Speed><Max_Rate_Of_Turn>2.0</Max_Rate_Of_Turn>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><AI_Combat_Power>1000</AI_Combat_Power>
  <CategoryMask>Frigate</CategoryMask><Targeting_Max_Attack_Distance>1400</Targeting_Max_Attack_Distance>
  <Population_Value>2</Population_Value><Armor_Type>Armor_Ship</Armor_Type>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <Behavior>SELECTABLE, UNIT_AI</Behavior><SpaceBehavior>STARSHIP_LOCOMOTOR, REVEAL</SpaceBehavior>
  <Space_FOW_Reveal_Range>800</Space_FOW_Reveal_Range></SpaceUnit>
 <SpaceUnit Name="GS_Corvette"><Victory_Relevant>Yes</Victory_Relevant>
  <Has_Space_Evaluator>True</Has_Space_Evaluator>
  <Tactical_Health>450</Tactical_Health><Max_Speed>4.5</Max_Speed><Max_Rate_Of_Turn>3.0</Max_Rate_Of_Turn>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.8</Hyperspace_Speed><AI_Combat_Power>450</AI_Combat_Power>
  <CategoryMask>Corvette</CategoryMask><Targeting_Max_Attack_Distance>1000</Targeting_Max_Attack_Distance>
  <Population_Value>1</Population_Value><Armor_Type>Armor_Ship</Armor_Type>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <Behavior>SELECTABLE, UNIT_AI</Behavior><SpaceBehavior>STARSHIP_LOCOMOTOR, REVEAL</SpaceBehavior>
  <Space_FOW_Reveal_Range>700</Space_FOW_Reveal_Range></SpaceUnit>
</GS>
)";

const char* kFactions = R"(<Factions>
 <Faction Name="Empire"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicEmpire</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap></Faction>
 <Faction Name="Rebel"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicRebel</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap></Faction>
</Factions>
)";

const char* kSpaceGoals = R"(<Goals>
  <Syn10a_Destroy_Unit>
    <AIGoalApplicationFlags>Enemy_Unit | Enemy_Structure</AIGoalApplicationFlags>
    <GameMode>Space</GameMode>
    <Category>Tactical_Targeted</Category>
    <Reachability>Any</Reachability>
    <Time_Limit>120</Time_Limit>
    <Tracking_Duration>60</Tracking_Duration>
    <Per_Failure_Desire_Adjust>-0.5</Per_Failure_Desire_Adjust>
  </Syn10a_Destroy_Unit>
  <Syn10a_Sweep_Area>
    <AIGoalApplicationFlags>Tactical_Location</AIGoalApplicationFlags>
    <GameMode>Space</GameMode>
    <Category>Tactical_Targeted</Category>
    <Reachability>Any</Reachability>
    <Tracking_Duration>60</Tracking_Duration>
    <Per_Failure_Desire_Adjust>-0.5</Per_Failure_Desire_Adjust>
  </Syn10a_Sweep_Area>
</Goals>
)";

const char* kSpaceGoalFunctions = R"(<FunctionSet>
  <Destroy><Goal>Syn10a_Destroy_Unit</Goal><Function>Syn10a_Destroy_Desire</Function></Destroy>
  <Sweep><Goal>Syn10a_Sweep_Area</Goal><Function>Syn10a_Sweep_Desire</Function></Sweep>
</FunctionSet>
)";

const char* kSpaceTemplates = R"(<AITemplates>
  <Syn10a_Space>
    <Priority>1</Priority>
    <Trigger>One</Trigger>
    <Turn_On>
      <Goals><Category>Tactical_Targeted</Category></Goals>
      <Plans><Goal_Category>Tactical_Targeted</Goal_Category></Plans>
    </Turn_On>
  </Syn10a_Space>
</AITemplates>
)";

const char* kAiPlayerEmpire = R"(<AIPlayerType>
  <Name>BasicEmpire</Name>
  <GoalSetExtensionSize>1</GoalSetExtensionSize>
  <SpaceFreeStoreScript>Syn10aFreeStore</SpaceFreeStoreScript>
  <GoalProposalFunctionSets>Syn10aSpaceSet</GoalProposalFunctionSets>
  <Templates><Space>Syn10a_Space</Space></Templates>
  <Difficulty_Adjustments><Easy>Easy_Default</Easy><Normal>Normal_Default</Normal><Hard>Hard_Default</Hard></Difficulty_Adjustments>
</AIPlayerType>
)";

const char* kAiPlayerRebel = R"(<AIPlayerType>
  <Name>BasicRebel</Name>
  <GoalSetExtensionSize>1</GoalSetExtensionSize>
  <SpaceFreeStoreScript>Syn10aFreeStore</SpaceFreeStoreScript>
  <GoalProposalFunctionSets>Syn10aSpaceSet</GoalProposalFunctionSets>
  <Templates><Space>Syn10a_Space</Space></Templates>
  <Difficulty_Adjustments><Easy>Easy_Default</Easy><Normal>Normal_Default</Normal><Hard>Hard_Default</Hard></Difficulty_Adjustments>
</AIPlayerType>
)";

const char* kEquations = R"(<Equations>
  <One>1.0</One>
  <Syn10a_Destroy_Desire>2.0 * Script_Syn10aEval.Evaluate</Syn10a_Destroy_Desire>
  <Syn10a_Sweep_Desire>1.0</Syn10a_Sweep_Desire>
</Equations>
)";

const char* kDifficultyAdjustments = R"(<DifficultyAdjustments>
  <Difficulty Name="Easy_Default"><Space_AI_Goal_Cycle_Sleep_Duration>0.1</Space_AI_Goal_Cycle_Sleep_Duration><Space_AI_Contrast_Multiplier>1.0</Space_AI_Contrast_Multiplier></Difficulty>
  <Difficulty Name="Normal_Default"><Space_AI_Goal_Cycle_Sleep_Duration>0.1</Space_AI_Goal_Cycle_Sleep_Duration><Space_AI_Contrast_Multiplier>1.0</Space_AI_Contrast_Multiplier></Difficulty>
  <Difficulty Name="Hard_Default"><Space_AI_Goal_Cycle_Sleep_Duration>0.1</Space_AI_Goal_Cycle_Sleep_Duration><Space_AI_Contrast_Multiplier>1.0</Space_AI_Contrast_Multiplier></Difficulty>
</DifficultyAdjustments>
)";

const char* kSyn10aBase = R"(
function ScriptExit()
  _ScriptExit()
  if GetThreadID() >= 0 then coroutine.yield(false) end
end
function PumpEvents()
  coroutine.yield(true)
  local e = GetEvent()
  while e do
    local p = GetEvent.Params()
    if p then e(unpack(p)) else e() end
    e = GetEvent()
  end
end
function Sleep(t)
  local s = GetCurrentTime()
  while GetCurrentTime() - s < t do PumpEvents() end
end
function BlockOnCommand(b, max)
  PumpEvents()
  if not b then return nil end
  local s = GetCurrentTime()
  repeat
    PumpEvents()
    if max and GetCurrentTime() - s > max then return nil end
  until b.IsFinished() == true
  return b.Result()
end
function TestValid(w)
  if w == nil then return false end
  if w.Is_Valid == nil then return false end
  return w.Is_Valid()
end
function Flush_G()
  local del = {}
  for k, v in pairs(_G) do
    if type(v) == "table" and k ~= "_LOADED" and k ~= "coroutine" and k ~= "string" and k ~= "table" and k ~= "_G" and k ~= "LuaWrapperMetaTable" then
      table.insert(del, k)
    end
  end
  for i, k in pairs(del) do _G[k] = nil end
end
)";

const char* kSyn10aAiCommands = R"(
require("Syn10aBase")
function Base_Definitions()
  AITarget = nil
  Target = nil
  PlayerObject = nil
  Budget = nil
  if TaskForce and type(TaskForce) == "table" then
    for i, d in pairs(TaskForce) do
      if type(d) == "table" and type(d[1]) == "string" then _G[d[1]] = nil end
    end
  end
  PlanDefinitionLoad = nil
  if Definitions then Definitions() end
end
)";

const char* kSyn10aEval = R"(
function Evaluate()
  local scratch = {}
  for i = 1, 16 do scratch[i] = "eval_" .. tostring(i) end
  if Target == nil then return 0.5 end
  return 1.0
end
function Evaluator_Clean_Up()
  Target = nil
end
)";

const char* kSyn10aDestroyPlan = R"(
require("Syn10aAICommands")
ScriptPoolCount = 2
function Definitions()
  Category = "Syn10a_Destroy_Unit"
  TaskForce = { { "MainForce", "Frigate | Corvette = 1,3" } }
end
function MainForce_Thread()
  MainForce.Set_As_Goal_System_Removable(false)
  BlockOnCommand(MainForce.Produce_Force())
  if MainForce.Get_Force_Count() == 0 then ScriptExit() end
  local d = EvaluatePerception("Syn10a_Destroy_Desire", PlayerObject, AITarget)
  local tmp = {}
  for i = 1, 32 do tmp[i] = "plan_destroy_" .. tostring(i) end
  if d and d > 0 and TestValid(Target) then
    BlockOnCommand(MainForce.Attack_Target(Target, "Random"), 2)
  end
  MainForce.Set_Plan_Result(true)
  ScriptExit()
end
function MainForce_No_Units_Remaining()
  ScriptExit()
end
)";

const char* kSyn10aSweepPlan = R"(
require("Syn10aAICommands")
ScriptPoolCount = 1
function Definitions()
  Category = "Syn10a_Sweep_Area"
  TaskForce = { { "SweepForce", "Corvette = 1,2" } }
end
function SweepForce_Thread()
  BlockOnCommand(SweepForce.Produce_Force())
  if SweepForce.Get_Force_Count() == 0 then ScriptExit() end
  local tmp = {}
  for i = 1, 24 do tmp[i] = "plan_sweep_" .. tostring(i) end
  BlockOnCommand(SweepForce.Attack_Move(AITarget), 2)
  SweepForce.Set_Plan_Result(true)
  ScriptExit()
end
)";

const char* kSyn10aFreeStore = R"(
require("Syn10aBase")
function Base_Definitions()
  ServiceRate = 0.1
  UnitServiceRate = 0.1
end
function main()
  while true do
    local t = {}
    for i = 1, 32 do t[i] = "fs_10a_" .. tostring(i) end
    PumpEvents()
  end
end
function On_Unit_Added(u) end
function On_Unit_Service(u) end
)";

struct Fixture {
    fs::path root;
    game::GameData data;
    game::SessionSpec campaign_spec;
    game::StoryTextLookup immutable_text;
    std::shared_ptr<terrain::MapData> space_map;
};

void populate_synthetic_ai_data(game::GameData& data) {
#if defined(ALAMO_GAME_HAVE_GALACTIC_AI) && defined(ALAMO_SIM_HAVE_TACTICAL_AI)
    auto a = std::make_shared<game::AiData>();
    ai::AiDataPaths paths;
    paths.goals = {"Data\\XML\\AI\\Goals\\SpaceGoals10a.xml"};
    paths.goal_functions = {"Data\\XML\\AI\\GoalFunctions\\Syn10aSpaceSet.xml"};
    paths.players = {"Data\\XML\\AI\\Players\\BasicEmpire.xml", "Data\\XML\\AI\\Players\\BasicRebel.xml"};
    paths.templates = {"Data\\XML\\AI\\Templates\\Syn10aTemplates.xml"};
    CHECK(ai::load_ai_definitions(*data.files, paths, a->defs));
    const std::vector<std::string> eq_paths = {"Data\\XML\\AI\\PerceptualEquations\\Syn10aEquations.xml"};
    ai::load_equation_files(*data.files, eq_paths, a->equations);
    a->plan_files = {"Data\\Scripts\\AI\\SpaceMode\\Syn10aDestroy.lua",
                     "Data\\Scripts\\AI\\SpaceMode\\Syn10aSweep.lua"};
    a->difficulties = ai::load_ai_difficulties(*data.files);
    a->type_info = ai::make_galactic_ai_type_info(data.types);
    auto ts = std::make_shared<sim::TacticalAiSetup>();
    ts->defs = &a->defs;
    ts->equations = &a->equations;
    ts->files = data.files.get();
    ts->space_plans = a->plan_files;
    ts->difficulties = ai::tactical::load_tactical_ai_difficulties(*data.files);
    ts->constants.load(data.db.constants());
    a->tactical = std::move(ts);
    data.ai = std::move(a);
#else
    (void)data;
#endif
}

bool build_fixture(Fixture& f) {
    f.root = fs::temp_directory_path() / "alamo_sim_owner_lifecycle_10a";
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
    write_file(x / "DifficultyAdjustments.xml", kDifficultyAdjustments);
    write_file(x / "AI/Goals/SpaceGoals10a.xml", kSpaceGoals);
    write_file(x / "AI/GoalFunctions/Syn10aSpaceSet.xml", kSpaceGoalFunctions);
    write_file(x / "AI/Templates/Syn10aTemplates.xml", kSpaceTemplates);
    write_file(x / "AI/Players/BasicEmpire.xml", kAiPlayerEmpire);
    write_file(x / "AI/Players/BasicRebel.xml", kAiPlayerRebel);
    write_file(x / "AI/PerceptualEquations/Syn10aEquations.xml", kEquations);
    write_file(f.root / "Data/Scripts/Library/Syn10aBase.lua", kSyn10aBase);
    write_file(f.root / "Data/Scripts/Library/Syn10aAICommands.lua", kSyn10aAiCommands);
    write_file(f.root / "Data/Scripts/Evaluators/Syn10aEval.lua", kSyn10aEval);
    write_file(f.root / "Data/Scripts/AI/SpaceMode/Syn10aDestroy.lua", kSyn10aDestroyPlan);
    write_file(f.root / "Data/Scripts/AI/SpaceMode/Syn10aSweep.lua", kSyn10aSweepPlan);
    write_file(f.root / "Data/Scripts/FreeStore/Syn10aFreeStore.lua", kSyn10aFreeStore);
    write_file(x / "Tac_Plots_09g.xml",
               "<Story_Mode_Plots><Lua_Script>Tac_09g</Lua_Script><Active_Plot>Tac_09g.xml</Active_Plot>"
               "<Suspended_Plot /></Story_Mode_Plots>\n");
    write_file(x / "Tac_09g.xml",
               "<Story>\n"
               " <Event Name=\"TacBoot09g\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
               "<Story_Chapter>1</Story_Chapter><Story_Dialog_Popup>False</Story_Dialog_Popup><Story_Tag>TacBoot09g</Story_Tag></Event>\n"
               "</Story>\n");
    write_file(f.root / "Data/Scripts/Story/Tac_09g.lua",
               "function Base_Definitions()\n"
               "  ServiceRate = 0.2\n"
               "  GlobalValue.Set('tac_09g_sentinel', 909)\n"
               "end\n"
               "function main()\n"
               "end\n");
    write_dat(f.root / "Data/Text/MasterTextFile_ENGLISH.DAT",
              {{"TEXT_10S_GREETING", u"\u00DC""berfall Sektor %s"}});

    f.space_map = std::make_shared<terrain::MapData>();
    f.space_map->space.present = true;
    for (int i = 0; i < 3; ++i) {
        f.space_map->space.playable_min[i] = -600.0f;
        f.space_map->space.playable_max[i] = 600.0f;
    }
    f.space_map->playable.present = f.space_map->playable.has_outer_box = true;
    for (int i = 0; i < 3; ++i) {
        f.space_map->playable.outer_min[i] = -600.0f;
        f.space_map->playable.outer_max[i] = 600.0f;
    }
    {
        const std::vector<uint8_t> ted = terrain::write_ted(*f.space_map);
        fs::create_directories(f.root / "Data/Art/Maps", ec);
        write_file(f.root / "Data/Art/Maps/GS_SPACE_10A.ted",
                   std::string_view(reinterpret_cast<const char*>(ted.data()), ted.size()));
    }

    std::string err;
    if (!game::load_game_data_dir(path_to_utf8(f.root), f.data, &err)) {
        std::fprintf(stderr, "load_game_data_dir failed: %s\n", err.c_str());
        return false;
    }
    {
        terrain::MapData disk_map;
        std::string map_err;
        if (!terrain::load_map(*f.data.files, "GS_SPACE_10A", disk_map, &map_err)) {
            std::fprintf(stderr, "load_map GS_SPACE_10A failed: %s\n", map_err.c_str());
            return false;
        }
        *f.space_map = std::move(disk_map);
    }
    populate_synthetic_ai_data(f.data);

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
    f.campaign_spec.galactic_ai = false;
    return true;
}

#if defined(ALAMO_GAME_HAVE_GALACTIC_AI) && defined(ALAMO_SIM_HAVE_TACTICAL_AI)
game::SessionSpec make_space_skirmish_spec(const Fixture& f, uint32_t battle_max_frames = 900) {
    game::SessionSpec s;
    s.kind = game::SessionKind::Skirmish;
    s.skirmish_map = "GS_SPACE_10A";
    s.skirmish_map_data = f.space_map;
    s.skirmish.human_faction = "Rebel";
    s.skirmish.ai_faction = "Empire";
    s.skirmish.units_human = {"GS_Frigate", "GS_Corvette"};
    s.skirmish.units_ai = {"GS_Frigate", "GS_Frigate", "GS_Corvette"};
    s.skirmish.planet_type = "GS_Planet";
    s.skirmish_hop = false;
    s.skirmish_options.set = true;
    s.skirmish_options.win_condition = 0x12;  // SKIRMISH_ALL_ENEMY_UNITS_DESTROYED
    s.skirmish_options.starting_units = true;
    s.seed = 1923;
    s.battle_max_frames = battle_max_frames;
    s.battle_end_hold_frames = 0;
    s.battle_order_interval = 0;  // tactical AI drives player 1; no stand-in
    s.tactical_ai = true;
    s.galactic_ai = false;
    s.story = false;
    s.animation = false;
    s.ask_battle_choice = false;
    return s;
}

struct ScopedAiLane {
    sim::TacticalAiSetup* setup = nullptr;
    bool prev = false;
    ScopedAiLane(game::GameData& data, bool on) {
        if (data.ai && data.ai->tactical) {
            setup = data.ai->tactical.get();
            prev = setup->ai_lane;
            setup->ai_lane = on;
        }
    }
    ~ScopedAiLane() {
        if (setup) setup->ai_lane = prev;
    }
    ScopedAiLane(const ScopedAiLane&) = delete;
    ScopedAiLane& operator=(const ScopedAiLane&) = delete;
};
#endif

// ------------------------------------------------------------------ 10a.0: Trace validator regression self-test
void test_trace_validator_detects_regressions() {
    const std::thread::id owner = std::this_thread::get_id();
    std::thread::id worker{};
    std::thread t([&] { worker = std::this_thread::get_id(); });
    t.join();
    CHECK(worker != std::thread::id{} && worker != owner);

    // 1. Access after close -> caught.
    {
        const std::vector<lua::LuaVmTraceRecord> recs = {
            {1, owner, owner, lua::LuaVmTraceEvent::Created, false},
            {1, owner, owner, lua::LuaVmTraceEvent::Closed, false},
            {1, owner, owner, lua::LuaVmTraceEvent::Call, false},
        };
        const VmTraceReport r = analyze_vm_trace(recs, {owner, true, false, false, false});
        CHECK(!r.clean() && r.access_after_close == 1);
    }

    // 2. Double close -> caught.
    {
        const std::vector<lua::LuaVmTraceRecord> recs = {
            {2, owner, owner, lua::LuaVmTraceEvent::Created, false},
            {2, owner, owner, lua::LuaVmTraceEvent::Closed, false},
            {2, owner, owner, lua::LuaVmTraceEvent::Closed, false},
        };
        const VmTraceReport r = analyze_vm_trace(recs, {owner, true, false, false, false});
        CHECK(!r.clean() && r.double_closes == 1);
    }

    // 3. Leaked VM (created without close) -> caught.
    {
        const std::vector<lua::LuaVmTraceRecord> recs = {
            {3, owner, owner, lua::LuaVmTraceEvent::Created, false},
            {3, owner, owner, lua::LuaVmTraceEvent::Call, false},
        };
        const VmTraceReport r = analyze_vm_trace(recs, {owner, true, false, false, false});
        CHECK(!r.clean() && r.leaked_vms == 1);
    }

    // 4. Access after finalize_for_close -> caught.
    {
        const std::vector<lua::LuaVmTraceRecord> recs = {
            {4, owner, owner, lua::LuaVmTraceEvent::Created, false},
            {4, owner, owner, lua::LuaVmTraceEvent::Finalized, true},
            {4, owner, owner, lua::LuaVmTraceEvent::Call, true},
            {4, worker, owner, lua::LuaVmTraceEvent::Closed, true},
        };
        const VmTraceReport r = analyze_vm_trace(recs, {owner, true, false, false, true});
        CHECK(!r.clean() && r.access_after_finalize == 1);
    }

    // 5. Foreign unfinalized close -> caught.
    {
        const std::vector<lua::LuaVmTraceRecord> recs = {
            {5, owner, owner, lua::LuaVmTraceEvent::Created, false},
            {5, worker, owner, lua::LuaVmTraceEvent::Closed, false},
        };
        const VmTraceReport r = analyze_vm_trace(recs, {owner, true, false, false, true});
        CHECK(!r.clean() && r.foreign_closes == 1);
    }

    // 6. Unreturned AI-lane VM closed on worker without reclaim -> caught.
    {
        const std::vector<lua::LuaVmTraceRecord> recs = {
            {6, owner, owner, lua::LuaVmTraceEvent::Created, false},
            {6, worker, worker, lua::LuaVmTraceEvent::Claimed, false},
            {6, worker, worker, lua::LuaVmTraceEvent::Call, false},
            {6, worker, worker, lua::LuaVmTraceEvent::Closed, false},
        };
        const VmTraceReport r = analyze_vm_trace(recs, {owner, true, false, true, true});
        CHECK(!r.clean() && r.unreturned_before_finalize_or_close == 1);
    }

    // 7. Unreturned AI-lane VM finalized on worker instead of owner -> caught.
    {
        const std::vector<lua::LuaVmTraceRecord> recs = {
            {7, owner, owner, lua::LuaVmTraceEvent::Created, false},
            {7, worker, worker, lua::LuaVmTraceEvent::Claimed, false},
            {7, worker, worker, lua::LuaVmTraceEvent::Finalized, true},
            {7, worker, worker, lua::LuaVmTraceEvent::Closed, true},
        };
        const VmTraceReport r = analyze_vm_trace(recs, {owner, true, false, true, true});
        CHECK(!r.clean() && r.unreturned_before_finalize_or_close == 1);
    }

    // 8. Unexpected transfer when ai_lane transfers are disabled -> caught.
    {
        const std::vector<lua::LuaVmTraceRecord> recs = {
            {8, owner, owner, lua::LuaVmTraceEvent::Created, false},
            {8, worker, worker, lua::LuaVmTraceEvent::Claimed, false},
            {8, owner, owner, lua::LuaVmTraceEvent::Claimed, false},
            {8, owner, owner, lua::LuaVmTraceEvent::Closed, false},
        };
        const VmTraceReport r = analyze_vm_trace(recs, {owner, true, false, false, false});
        CHECK(!r.clean() && r.unexpected_transfers >= 1);
    }

    // 9. Valid AI-lane roundtrip + owner Finalized + worker detached Closed -> passes and records both.
    {
        const std::vector<lua::LuaVmTraceRecord> recs = {
            {9, owner, owner, lua::LuaVmTraceEvent::Created, false},
            {9, worker, worker, lua::LuaVmTraceEvent::Claimed, false},
            {9, worker, worker, lua::LuaVmTraceEvent::Call, false},
            {9, owner, owner, lua::LuaVmTraceEvent::Claimed, false},
            {9, owner, owner, lua::LuaVmTraceEvent::Finalized, true},
            {9, worker, owner, lua::LuaVmTraceEvent::Closed, true},
        };
        const VmTraceReport r = analyze_vm_trace(recs, {owner, true, false, true, true});
        CHECK(r.clean() && r.ai_lane_roundtrips == 1 && r.detached_closes == 1);
    }
}

// ------------------------------------------------------------------ 10s/10a.1: Inline + SimOwner campaign lifecycle
void test_successful_lifecycle_text_and_profiler(const Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();

    // (a) Inline owner: full windowless create -> start -> tick -> destroy lifecycle under VM trace.
    CrcLog inline_crc;
    {
        TraceGuard tg;
        const std::thread::id inline_tid = std::this_thread::get_id();
        {
            jobs::JobSystem js(jobs::JobSystemConfig{0});
            auto s = std::make_unique<game::GameSession>(f.data, js, f.campaign_spec, f.immutable_text);
            s->bind_owner_thread(inline_tid);
            s->set_assert_on_live_read_violation(true);
            CHECK(s->start());
            for (int i = 0; i < 8; ++i) CHECK(s->tick());
            s->host().capture_crc_now();
            inline_crc = s->host().crc_log();
            s.reset();
        }
        CHECK(lua::live_lua_vm_count() == base_vms);
        verify_vm_trace(g_trace.snapshot(), {inline_tid, true, false, false, false});
    }

    // (b) Dedicated SimOwner thread: story text, profiler isolation, monotonic timings, CRC parity, and VM trace.
    {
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

        const auto last = owner.wait_publication(9, 10000);
        CHECK(last && last->timing.sequence >= 8);
        owner.join();

        CHECK(owner.completed() && !owner.failed());
        CHECK(owner.ticks_completed() == 8);
        CHECK(saw_translated_text.load(std::memory_order_acquire));
        CHECK(!profile::enabled());
        CHECK(profile::ticks_recorded() == ticks_before);

        const CrcDivergence d = first_divergence(inline_crc, owner.crc_log());
        CHECK(!d.diverged && owner.crc_log().records.size() == inline_crc.records.size());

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
        verify_vm_trace(g_trace.snapshot(), {owner_tid, true, false, false, false});
    }
}

// ------------------------------------------------------------------ 10a.2: Real tactical space AI with ai_lane OFF & ON
void test_tactical_space_ai_lane_matrix(Fixture& f) {
#if defined(ALAMO_GAME_HAVE_GALACTIC_AI) && defined(ALAMO_SIM_HAVE_TACTICAL_AI)
    CHECK(f.data.ai && f.data.ai->tactical);
    if (!f.data.ai || !f.data.ai->tactical) return;

    const uint64_t base_vms = lua::live_lua_vm_count();
    constexpr uint64_t kTicks = 30;
    const game::SessionSpec space_spec = make_space_skirmish_spec(f, 900);

    for (const bool ai_lane : {false, true}) {
        const ScopedAiLane lane_guard(f.data, ai_lane);

        // 1. Inline reference (0 workers, strictly serial on caller thread).
        CrcLog ref_crc;
        {
            TraceGuard tg;
            const std::thread::id inline_tid = std::this_thread::get_id();
            bool saw_ai = false;
            {
                jobs::JobSystem js(jobs::JobSystemConfig{0});
                auto s = std::make_unique<game::GameSession>(f.data, js, space_spec, f.immutable_text);
                s->bind_owner_thread(inline_tid);
                s->set_assert_on_live_read_violation(true);
                std::vector<std::string> diag;
                CHECK(s->start(&diag));
                for (uint64_t i = 0; i < kTicks; ++i) {
                    CHECK(s->tick());
                    if (s->battles() && s->battles()->tactical_ai()) saw_ai = true;
                }
                s->host().capture_crc_now();
                ref_crc = s->host().crc_log();
                s.reset();
            }
            CHECK(saw_ai);
            CHECK(lua::live_lua_vm_count() == base_vms);
            const VmTraceReport rep = verify_vm_trace(g_trace.snapshot(), {inline_tid, true, false, false, false});
            CHECK(rep.created >= 3);  // FreeStore + space plan pool VMs (+ evaluator VM)
        }

        // 2. Inline multi-worker (2 workers): proves real AI-lane worker handoffs inline as well, and CRC parity.
        {
            TraceGuard tg;
            const std::thread::id inline_tid = std::this_thread::get_id();
            const uint64_t threaded_before = sim::ai_lane_counts().threaded_jobs;
            CrcLog inline_mt_crc;
            {
                jobs::JobSystem js(jobs::JobSystemConfig{2});
                auto s = std::make_unique<game::GameSession>(f.data, js, space_spec, f.immutable_text);
                s->bind_owner_thread(inline_tid);
                s->set_assert_on_live_read_violation(true);
                CHECK(s->start());
                for (uint64_t i = 0; i < kTicks; ++i) CHECK(s->tick());
                s->host().capture_crc_now();
                inline_mt_crc = s->host().crc_log();
                s.reset();
            }
            const CrcDivergence d = first_divergence(ref_crc, inline_mt_crc);
            CHECK(!d.diverged && inline_mt_crc.records.size() == ref_crc.records.size());
            CHECK(lua::live_lua_vm_count() == base_vms);
            const VmTraceReport rep =
                verify_vm_trace(g_trace.snapshot(), {inline_tid, true, true, ai_lane, true});
            if (ai_lane) {
                CHECK(sim::ai_lane_counts().threaded_jobs > threaded_before);
                CHECK(sim::ai_lane_live_reads() == 0);
                CHECK(rep.ai_lane_roundtrips > 0);
            } else {
                CHECK(rep.ai_lane_roundtrips == 0);
            }
        }

        // 3. Dedicated SimOwner thread (2 workers) vs matching inline reference: full per-tick CRC parity + VM trace.
        {
            TraceGuard tg;
            const uint64_t threaded_before = sim::ai_lane_counts().threaded_jobs;
            std::atomic<bool> saw_ai{false};
            jobs::JobSystem sim_js(jobs::JobSystemConfig{2});
            game::SimOwnerConfig cfg;
            cfg.data = &f.data;
            cfg.sim_js = &sim_js;
            cfg.spec = space_spec;
            cfg.story_text = f.immutable_text;
            cfg.max_ticks = kTicks;
            cfg.realtime_pacing = false;

            game::SimOwnerHooks hooks;
            hooks.on_after_tick = [&](const game::GameSession& s, uint64_t, std::string&) {
                if (s.battles() && s.battles()->tactical_ai()) saw_ai.store(true, std::memory_order_release);
                return true;
            };

            game::SimOwner owner;
            std::string err;
            CHECK(owner.start(cfg, hooks, &err));
            const std::thread::id owner_tid = owner.owner_thread_id();
            CHECK(owner_tid != std::thread::id{} && owner_tid != std::this_thread::get_id());
            owner.wait_publication(kTicks + 1, 15000);
            owner.join();
            CHECK(owner.completed() && !owner.failed());
            CHECK(saw_ai.load(std::memory_order_acquire));

            const CrcDivergence d = first_divergence(ref_crc, owner.crc_log());
            CHECK(!d.diverged && owner.crc_log().records.size() == ref_crc.records.size());
            CHECK(lua::live_lua_vm_count() == base_vms);
            const VmTraceReport rep =
                verify_vm_trace(g_trace.snapshot(), {owner_tid, true, true, ai_lane, true});
            if (ai_lane) {
                CHECK(sim::ai_lane_counts().threaded_jobs > threaded_before);
                CHECK(sim::ai_lane_live_reads() == 0);
                CHECK(rep.ai_lane_roundtrips > 0);
            } else {
                CHECK(rep.ai_lane_roundtrips == 0);
            }
        }
    }

    // 4. Battle-end detached close with ai_lane = true: forces CampaignBattles::ai_end() ->
    //    TacticalAiWorld::release_scripts() -> Finalized on owner thread -> detached close on sim_js -> joined on exit.
    {
        const ScopedAiLane lane_guard(f.data, true);
        TraceGuard tg;
        const game::SessionSpec short_battle = make_space_skirmish_spec(f, 20);
        std::atomic<bool> saw_battle_end{false};
        jobs::JobSystem sim_js(jobs::JobSystemConfig{2});
        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &sim_js;
        cfg.spec = short_battle;
        cfg.story_text = f.immutable_text;
        cfg.max_ticks = 30;
        cfg.realtime_pacing = false;

        game::SimOwnerHooks hooks;
        hooks.on_after_tick = [&](const game::GameSession& s, uint64_t, std::string&) {
            if (s.skirmish_over()) saw_battle_end.store(true, std::memory_order_release);
            return true;
        };

        game::SimOwner owner;
        std::string err;
        CHECK(owner.start(cfg, hooks, &err));
        const std::thread::id owner_tid = owner.owner_thread_id();
        owner.wait_publication(31, 15000);
        owner.join();
        CHECK(owner.completed() && !owner.failed());
        CHECK(saw_battle_end.load(std::memory_order_acquire));
        CHECK(lua::live_lua_vm_count() == base_vms);
        const VmTraceReport rep = verify_vm_trace(g_trace.snapshot(), {owner_tid, true, true, true, true});
        CHECK(rep.ai_lane_roundtrips > 0);
        CHECK(rep.finalized > 0);
    }
#else
    (void)f;
#endif
}

// ------------------------------------------------------------------ 10a.3: Partial init, failed restore, 09g isolation
void test_failed_initialization_and_failed_restore(Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    jobs::JobSystem sim_js(jobs::JobSystemConfig{2});
    const fs::path fail_saves_dir = f.root / "fail_saves";
    std::error_code ec;
    fs::create_directories(fail_saves_dir, ec);

    // Prepare a real campaign save (with Story VMs) for truncated-chunk & mismatched-data restore tests.
    std::string valid_save_path;
    {
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        auto s = std::make_unique<game::GameSession>(f.data, js, f.campaign_spec, f.immutable_text);
        CHECK(s->start());
        for (int i = 0; i < 3; ++i) CHECK(s->tick());
        std::string err;
        CHECK(game::save_game(*s, path_to_utf8(fail_saves_dir), "valid_10a", "s10a", 1, &valid_save_path, &err));
    }
    CHECK(lua::live_lua_vm_count() == base_vms);

    // 1. Failed initialization (missing campaign name - fails before session VMs).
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
        verify_vm_trace(g_trace.snapshot(), {owner.owner_thread_id(), false, false, false, false});
    }

    // 2. Partial initialization failure: on_session_ready fails AFTER story (and AI) VMs are already created.
    {
        TraceGuard tg;
        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &sim_js;
        cfg.spec = f.campaign_spec;
        cfg.spec.galactic_ai = true;
        cfg.story_text = f.immutable_text;

        game::SimOwnerHooks hooks;
        hooks.on_session_ready = [](game::GameSession&, std::string& ready_err) {
            ready_err = "simulated partial initialization failure (10a)";
            return false;
        };

        game::SimOwner owner;
        std::string err;
        CHECK(!owner.start(cfg, hooks, &err));
        CHECK(err.find("simulated partial initialization failure") != std::string::npos);
        CHECK(owner.failed() && !owner.running());
        CHECK(lua::live_lua_vm_count() == base_vms);
        const VmTraceReport rep =
            verify_vm_trace(g_trace.snapshot(), {owner.owner_thread_id(), true, true, false, false});
        CHECK(rep.created >= 1 && rep.created == rep.closed);
    }

    // 3. Initial capture failure on seq 0 after story VMs are created.
    {
        TraceGuard tg;
        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &sim_js;
        cfg.spec = f.campaign_spec;
        cfg.story_text = f.immutable_text;

        game::SimOwnerHooks hooks;
        hooks.capture_fn = [](const game::GameSession&, jobs::JobSystem&, uint64_t,
                              std::shared_ptr<const void>&, size_t&, std::string& cap_err) {
            cap_err = "simulated seq-0 capture failure (10a)";
            return false;
        };

        game::SimOwner owner;
        std::string err;
        CHECK(!owner.start(cfg, hooks, &err));
        CHECK(!err.empty());
        CHECK(owner.failed() && !owner.running());
        CHECK(lua::live_lua_vm_count() == base_vms);
        verify_vm_trace(g_trace.snapshot(), {owner.owner_thread_id(), true, false, false, false});
    }

    // Establish an active live session with a sentinel fallback global to prove 09g isolation across failed restores.
    jobs::JobSystem live_js(jobs::JobSystemConfig{0});
    auto live_session = std::make_unique<game::GameSession>(f.data, live_js, f.campaign_spec, f.immutable_text);
    CHECK(live_session->start());
    {
        lua::AiGlobalValue sentinel;
        sentinel.kind = lua::AiGlobalValue::Number;
        sentinel.number = 777.0;
        live_session->host().fallback_values()->set("sentinel_09g", sentinel);
    }
    const uint64_t vms_with_live = lua::live_lua_vm_count();

    // 4. Failed restore (corrupt / truncated save container).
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
        CHECK(lua::live_lua_vm_count() == vms_with_live);
        verify_vm_trace(g_trace.snapshot(), {owner.owner_thread_id(), false, false, false, false});
    }

    // 5. Failed restore (corrupt/truncated chunk inside a valid SaveFile container: fails AFTER candidate VMs exist).
    {
        SaveFile sf;
        std::string read_err;
        CHECK(game::read_save_file(valid_save_path, sf, &read_err));
        const SaveChunk* story_chunk = sf.find("story");
        CHECK(story_chunk != nullptr);
        if (story_chunk) {
            ByteWriter bad_body;
            bad_body.u32(0xDEAD10Au);
            CHECK(sf.replace("story", story_chunk->version, bad_body));
            const std::string bad_chunk_path = path_to_utf8(fail_saves_dir / "corrupt_story_chunk.alsv");
            std::string write_err;
            CHECK(game::write_save_file(sf, bad_chunk_path, &write_err));

            TraceGuard tg;
            game::SimOwnerConfig cfg;
            cfg.data = &f.data;
            cfg.sim_js = &sim_js;
            cfg.save_path = bad_chunk_path;
            cfg.story_text = f.immutable_text;

            game::SimOwner owner;
            std::string err;
            CHECK(!owner.start(cfg, {}, &err));
            CHECK(!err.empty());
            CHECK(owner.failed() && !owner.running());
            CHECK(lua::live_lua_vm_count() == vms_with_live);
            verify_vm_trace(g_trace.snapshot(), {owner.owner_thread_id(), true, false, false, false});
        }
    }

    // 6. Failed restore (mismatched-data save: candidate GameSession + VMs built, then rejected by data fingerprint).
    {
        const fs::path alt_root = f.root / "mismatched_data_10a";
        remove_all_long(alt_root, ec);
        ec.clear();
        fs::create_directories(alt_root / "Data", ec);
        if (!ec) fs::copy(f.root / "Data", alt_root / "Data", fs::copy_options::recursive, ec);
        CHECK(!ec);
        const fs::path alt_types = alt_root / "Data/XML/GSTypes.xml";
        std::string xml = ::alamo::test::read_file(alt_types);
        const size_t pos = xml.find("<GS>");
        CHECK(pos != std::string::npos);
        if (pos != std::string::npos) {
            xml.insert(pos + 4, "\n <Projectile Name=\"Mismatch_Type_10a\"><Max_Speed>10</Max_Speed></Projectile>");
            write_file(alt_types, xml);
            auto alt_data = std::make_unique<game::GameData>();
            std::string load_err;
            CHECK(game::load_game_data_dir(path_to_utf8(alt_root), *alt_data, &load_err));

            TraceGuard tg;
            game::SimOwnerConfig cfg;
            cfg.data = alt_data.get();
            cfg.sim_js = &sim_js;
            cfg.save_path = valid_save_path;
            cfg.allow_different_data = false;
            cfg.story_text = f.immutable_text;

            game::SimOwner owner;
            std::string err;
            CHECK(!owner.start(cfg, {}, &err));
            CHECK(!err.empty());
            CHECK(owner.failed() && !owner.running());
            CHECK(lua::live_lua_vm_count() == vms_with_live);
            verify_vm_trace(g_trace.snapshot(), {owner.owner_thread_id(), true, false, false, false});
        }
        remove_all_long(alt_root, ec);
    }

#if defined(ALAMO_GAME_HAVE_GALACTIC_AI) && defined(ALAMO_SIM_HAVE_TACTICAL_AI)
    // 7. Failed restore of a mid-battle tactical space save with ai_lane = true (corrupt "battle.ai" chunk).
    if (f.data.ai && f.data.ai->tactical) {
        const ScopedAiLane lane_guard(f.data, true);
        const game::SessionSpec space_spec = make_space_skirmish_spec(f, 900);
        SaveFile battle_save;
        {
            jobs::JobSystem js(jobs::JobSystemConfig{2});
            auto s = std::make_unique<game::GameSession>(f.data, js, space_spec, f.immutable_text);
            CHECK(s->start());
            for (int i = 0; i < 8; ++i) CHECK(s->tick());
            game::SaveMeta meta = s->save_meta("battle_fail_10a", 1);
            std::string serr;
            CHECK(s->save(battle_save, meta, &serr));
        }
        const SaveChunk* ai_chunk = battle_save.find("battle.ai");
        CHECK(ai_chunk != nullptr);
        if (ai_chunk) {
            ByteWriter bad_ai;
            bad_ai.u32(0xBAD010Au);
            CHECK(battle_save.replace("battle.ai", ai_chunk->version, bad_ai));

            TraceGuard tg;
            const std::thread::id owner_tid = std::this_thread::get_id();
            {
                jobs::JobSystem js(jobs::JobSystemConfig{2});
                game::SessionSpec spec;
                std::string serr;
                CHECK(game::GameSession::spec_from_save(battle_save, spec, &serr));
                spec.skirmish_map_data = f.space_map;
                auto cand = std::make_unique<game::GameSession>(f.data, js, spec, f.immutable_text);
                CHECK(!cand->start_from_save(battle_save, &serr));
                CHECK(!serr.empty());
                cand.reset();
            }
            CHECK(lua::live_lua_vm_count() == vms_with_live);
            verify_vm_trace(g_trace.snapshot(), {owner_tid, true, true, true, true});
        }
    }
#endif

    // Verify 09g fallback-global isolation: live_session's fallback value is untouched, and a fresh session starts empty.
    const lua::AiGlobalValue kept = live_session->host().fallback_values()->get("sentinel_09g");
    CHECK(kept.kind == lua::AiGlobalValue::Number && kept.number == 777.0);
    {
        jobs::JobSystem fresh_js(jobs::JobSystemConfig{0});
        auto fresh = std::make_unique<game::GameSession>(f.data, fresh_js, f.campaign_spec, f.immutable_text);
        CHECK(fresh->start());
        CHECK(fresh->host().fallback_values()->get("sentinel_09g").kind == lua::AiGlobalValue::Nil);
        CHECK(fresh->host().fallback_values()->size() == 0);
        fresh.reset();
    }
    live_session.reset();
    CHECK(lua::live_lua_vm_count() == base_vms);
}

// ------------------------------------------------------------------ 10s/10a.4: Restore + zero-worker determinism
void test_restore_and_zero_worker_determinism(Fixture& f) {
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
        owner.wait_publication(11, 10000);
        owner.join();
        CHECK(owner.completed() && !owner.failed());
        const CrcDivergence d = first_divergence(ref_crc, owner.crc_log());
        CHECK(!d.diverged && owner.crc_log().records.size() == ref_crc.records.size());
        CHECK(lua::live_lua_vm_count() == base_vms);
        verify_vm_trace(g_trace.snapshot(), {owner_tid, true, false, false, false});
    }

#if defined(ALAMO_GAME_HAVE_GALACTIC_AI) && defined(ALAMO_SIM_HAVE_TACTICAL_AI)
    // Successful mid-battle tactical space save & restore with ai_lane = true on a dedicated owner thread.
    if (f.data.ai && f.data.ai->tactical) {
        const ScopedAiLane lane_guard(f.data, true);
        const game::SessionSpec space_spec = make_space_skirmish_spec(f, 900);
        SaveFile mid_save;
        CrcLog uninterrupted_tail;
        {
            jobs::JobSystem js(jobs::JobSystemConfig{2});
            auto s = std::make_unique<game::GameSession>(f.data, js, space_spec, f.immutable_text);
            CHECK(s->start());
            for (int i = 0; i < 10; ++i) CHECK(s->tick());
            game::SaveMeta meta = s->save_meta("space_mid_10a", 1);
            std::string serr;
            CHECK(s->save(mid_save, meta, &serr));
            for (int i = 0; i < 12; ++i) CHECK(s->tick());
            s->host().capture_crc_now();
            uninterrupted_tail = s->host().crc_log();
        }
        TraceGuard tg;
        CrcLog restored_crc;
        std::thread::id worker_owner_tid{};
        std::thread restore_owner([&] {
            worker_owner_tid = std::this_thread::get_id();
            jobs::JobSystem js(jobs::JobSystemConfig{2});
            game::SessionSpec spec;
            std::string serr;
            CHECK(game::GameSession::spec_from_save(mid_save, spec, &serr));
            spec.skirmish_map_data = f.space_map;
            auto s = std::make_unique<game::GameSession>(f.data, js, spec, f.immutable_text);
            s->bind_owner_thread(worker_owner_tid);
            s->set_assert_on_live_read_violation(true);
            CHECK(s->start_from_save(mid_save, &serr));
            for (int i = 0; i < 12; ++i) CHECK(s->tick());
            s->host().capture_crc_now();
            restored_crc = s->host().crc_log();
            s.reset();
        });
        restore_owner.join();
        CHECK(!restored_crc.records.empty());
        // Restored session's records must match the uninterrupted run from the first restored tick onward.
        if (!restored_crc.records.empty()) {
            const uint64_t first_tick = restored_crc.records.front().tick;
            CrcLog ref_slice;
            ref_slice.systems = uninterrupted_tail.systems;
            ref_slice.parity_parts = uninterrupted_tail.parity_parts;
            for (const CrcRecord& rec : uninterrupted_tail.records)
                if (rec.tick >= first_tick) ref_slice.records.push_back(rec);
            const CrcDivergence d = first_divergence(ref_slice, restored_crc);
            if (d.diverged || restored_crc.records.size() != ref_slice.records.size()) {
                std::fprintf(stderr, "space restore CRC mismatch: ref=%zu restored=%zu msg=%s\n",
                             ref_slice.records.size(), restored_crc.records.size(), d.message.c_str());
            }
            CHECK(!d.diverged && restored_crc.records.size() == ref_slice.records.size());
        }
        CHECK(lua::live_lua_vm_count() == base_vms);
        const VmTraceReport rep =
            verify_vm_trace(g_trace.snapshot(), {worker_owner_tid, true, true, true, true});
        CHECK(rep.ai_lane_roundtrips > 0);
    }
#endif
}

// ------------------------------------------------------------------ 10a.5: Mid-tick cancellation, AI lane + detached GC, exceptional joins
void test_cancel_ai_handoff_and_detached_gc(Fixture& f) {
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
        verify_vm_trace(g_trace.snapshot(), {owner_tid, true, false, false, false});
    }

#if defined(ALAMO_GAME_HAVE_GALACTIC_AI) && defined(ALAMO_SIM_HAVE_TACTICAL_AI)
    // (b) Mid-tick cancellation of a live tactical space skirmish (ai_lane = true) while AI scripts & LaneThread are active.
    if (f.data.ai && f.data.ai->tactical) {
        const ScopedAiLane lane_guard(f.data, true);
        TraceGuard tg;
        game::SimOwner owner;
        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &sim_js;
        cfg.spec = make_space_skirmish_spec(f, 900);
        cfg.story_text = f.immutable_text;
        cfg.max_ticks = 200;
        cfg.realtime_pacing = false;

        std::atomic<bool> stop_triggered{false};
        game::SimOwnerHooks hooks;
        hooks.on_after_tick = [&](const game::GameSession&, uint64_t tick, std::string&) {
            // Tick 12 has just launched an asynchronous AI lane job on LaneThread; request stop immediately.
            if (tick == 12) {
                stop_triggered.store(true, std::memory_order_release);
                owner.request_stop();
            }
            return true;
        };

        std::string err;
        CHECK(owner.start(cfg, hooks, &err));
        const std::thread::id owner_tid = owner.owner_thread_id();
        owner.wait_publication(12, 15000);
        owner.join();
        CHECK(stop_triggered.load(std::memory_order_acquire));
        CHECK(!owner.failed());
        CHECK(owner.ticks_completed() >= 12 && owner.ticks_completed() < 200);
        CHECK(lua::live_lua_vm_count() == base_vms);
        const VmTraceReport rep = verify_vm_trace(g_trace.snapshot(), {owner_tid, true, true, true, true});
        CHECK(rep.ai_lane_roundtrips > 0);
    }

    // (c) Simulated mid-tick failure (on_after_tick and capture_fn) on live tactical space skirmishes
    //     for BOTH ai_lane = false AND ai_lane = true while AI lane jobs are in flight.
    if (f.data.ai && f.data.ai->tactical) {
        for (const bool ai_lane : {false, true}) {
            const ScopedAiLane lane_guard(f.data, ai_lane);
            for (const bool fail_in_capture : {false, true}) {
                TraceGuard tg;
                game::SimOwnerConfig cfg;
                cfg.data = &f.data;
                cfg.sim_js = &sim_js;
                cfg.spec = make_space_skirmish_spec(f, 900);
                cfg.story_text = f.immutable_text;
                cfg.max_ticks = 100;
                cfg.realtime_pacing = false;

                game::SimOwnerHooks hooks;
                if (!fail_in_capture) {
                    hooks.on_after_tick = [](const game::GameSession&, uint64_t tick, std::string& hook_err) {
                        if (tick == 10) {
                            hook_err = "simulated mid-tick failure with AI active";
                            return false;
                        }
                        return true;
                    };
                } else {
                    hooks.capture_fn = [](const game::GameSession&, jobs::JobSystem&, uint64_t seq,
                                          std::shared_ptr<const void>&, size_t&, std::string& cap_err) {
                        if (seq == 10) {
                            cap_err = "simulated capture failure with AI active";
                            return false;
                        }
                        return true;
                    };
                }

                game::SimOwner owner;
                std::string err;
                CHECK(owner.start(cfg, hooks, &err));
                const std::thread::id owner_tid = owner.owner_thread_id();
                owner.wait_publication(10, 15000);
                owner.join();
                CHECK(owner.failed() && !owner.completed());
                CHECK(lua::live_lua_vm_count() == base_vms);
                const VmTraceReport rep =
                    verify_vm_trace(g_trace.snapshot(), {owner_tid, true, true, ai_lane, true});
                if (ai_lane) CHECK(rep.ai_lane_roundtrips > 0);
                else CHECK(rep.ai_lane_roundtrips == 0);
            }
        }
    }
#endif

    // (d) Exceptional AI worker join + detached scheduled GC + detached close joined before SimOwner exits:
    //     proves transferred VMs are reclaimed on exceptional join BEFORE finalizers and close, zero foreign closes, zero leaks.
    {
        TraceGuard tg;
        std::atomic<bool> ai_ran{false};
        std::atomic<bool> exceptional_join_caught{false};
        std::atomic<bool> detached_gc_ran{false};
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
            lua::LuaHost vm_host;

            // 1. Normal AI-style VM handoff to a dedicated AI lane thread + return to owner before close.
            auto ai_vm = std::make_unique<lua::LuaVm>(vm_host);
            if (!ai_vm->run("function ai_step(x) return x + 41 end", "ai_10a.lua", &ready_err)) return false;
            std::thread ai_lane([&] {
                ai_vm->claim_ownership();
                if (ai_vm->run("if ai_step(1) ~= 42 then error('bad') end", "ai_call.lua"))
                    ai_ran.store(true, std::memory_order_release);
            });
            ai_lane.join();
            ai_vm->claim_ownership();
            ai_vm.reset();

            // 2. Exceptional join: worker claims VM, runs Lua, throws exception; owner joins, catches,
            //    reclaims VM BEFORE finalize_for_close() and detached close.
            auto ex_vm = std::make_unique<lua::LuaVm>(vm_host);
            if (!ex_vm->run("v = 123", "ex_10a.lua", &ready_err)) return false;
            std::exception_ptr worker_err;
            std::thread lane_worker([&] {
                try {
                    ex_vm->claim_ownership();
                    (void)ex_vm->run("v = v + 1", "ex_call.lua");
                    throw std::runtime_error("simulated AI lane worker failure");
                } catch (...) {
                    worker_err = std::current_exception();
                }
            });
            lane_worker.join();
            try {
                if (worker_err) std::rethrow_exception(worker_err);
            } catch (const std::runtime_error&) {
                exceptional_join_caught.store(true, std::memory_order_release);
                ex_vm->claim_ownership();  // reclaim transferred VM back to owner BEFORE finalize_for_close / close
            }
            ex_vm->finalize_for_close();
            jobs::JobCounter ex_close;
            sim_js.spawn(ex_close, [vm = ex_vm.release()] { delete vm; });
            sim_js.wait(ex_close);

            // 3. Detached scheduled GC (collect_scheduled on sim_js workers + run_finalizers on owner) followed by
            //    destroy_detached on sim_js workers, joined before session exit.
            std::vector<std::unique_ptr<lua::LuaVm>> gc_vms;
            for (int k = 0; k < 4; ++k) {
                auto vm = std::make_unique<lua::LuaVm>(vm_host);
                if (!vm->run("t = {}; for i = 1, 256 do t[i] = 'gc_' .. i end; t = nil", "gc_10a.lua", &ready_err))
                    return false;
                gc_vms.push_back(std::move(vm));
            }
            std::vector<lua::LuaVm*> gc_ptrs;
            gc_ptrs.reserve(gc_vms.size());
            for (const auto& vm : gc_vms) gc_ptrs.push_back(vm.get());
            const lua::GcPolicy force_gc{1, 0, 100};
            const uint32_t collected = lua::collect_scheduled(gc_ptrs, 1, jobs::make_parallel_for(sim_js), force_gc);
            if (collected == gc_ptrs.size()) detached_gc_ran.store(true, std::memory_order_release);
            lua::destroy_detached(gc_vms, jobs::make_parallel_for(sim_js));
            detached_closed.store(gc_vms.empty(), std::memory_order_release);
            return true;
        };

        game::SimOwner owner;
        std::string err;
        CHECK(owner.start(cfg, hooks, &err));
        const std::thread::id owner_tid = owner.owner_thread_id();
        owner.wait_publication(3, 10000);
        owner.join();
        CHECK(owner.completed() && !owner.failed());
        CHECK(ai_ran.load(std::memory_order_acquire));
        CHECK(exceptional_join_caught.load(std::memory_order_acquire));
        CHECK(detached_gc_ran.load(std::memory_order_acquire));
        CHECK(detached_closed.load(std::memory_order_acquire));
        CHECK(lua::live_lua_vm_count() == base_vms);
        const VmTraceReport rep = verify_vm_trace(g_trace.snapshot(), {owner_tid, true, false, true, true});
        CHECK(rep.ai_lane_roundtrips >= 2);
        CHECK(rep.finalized >= 5);
    }
}

// ------------------------------------------------------------------ Milestone D PR 2 helpers (#1928, #1929, #1930)
bool run_owner_op_sync(game::SimOwner& owner, std::function<void(game::GameSession&)> fn, uint32_t timeout_ms = 5000) {
    struct SyncState {
        std::mutex mu;
        std::condition_variable cv;
        bool done = false;
        bool ok = false;
    };
    auto st = std::make_shared<SyncState>();
    const bool queued = owner.enqueue_session_op(
        [st, fn = std::move(fn)](game::GameSession& session) mutable {
            fn(session);
            {
                std::lock_guard<std::mutex> lk(st->mu);
                st->ok = true;
                st->done = true;
            }
            st->cv.notify_all();
        },
        [st]() {
            {
                std::lock_guard<std::mutex> lk(st->mu);
                st->ok = false;
                st->done = true;
            }
            st->cv.notify_all();
        });
    if (!queued) return false;
    std::unique_lock<std::mutex> lk(st->mu);
    st->cv.wait_for(lk, std::chrono::milliseconds(timeout_ms), [&] { return st->done; });
    return st->done && st->ok;
}

std::optional<game::SaveEligibilityResult> wait_eligibility(game::SessionSaveCoordinator& coord,
                                                            uint32_t timeout_ms = 5000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto r = coord.poll_eligibility()) return r;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return coord.poll_eligibility();
}

std::optional<game::SaveCheckpointResult> wait_checkpoint(game::SessionSaveCoordinator& coord,
                                                          uint32_t timeout_ms = 5000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto r = coord.poll_save_checkpoint()) return r;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return coord.poll_save_checkpoint();
}

size_t count_crc_records_at_tick(const CrcLog& log, uint64_t tick) {
    size_t n = 0;
    for (const CrcRecord& r : log.records) {
        if (r.tick == tick) ++n;
    }
    return n;
}

void verify_multi_owner_vm_trace(const std::vector<lua::LuaVmTraceRecord>& recs,
                                 const std::vector<std::thread::id>& allowed_owners, bool allow_worker_creation,
                                 bool allow_ai_lane_transfers, bool allow_detached_close) {
    std::unordered_map<uint64_t, std::thread::id> creator_by_vm;
    for (const lua::LuaVmTraceRecord& r : recs) {
        if (r.event == lua::LuaVmTraceEvent::Created && creator_by_vm.find(r.vm_id) == creator_by_vm.end()) {
            creator_by_vm.emplace(r.vm_id, r.thread);
        }
    }
    std::unordered_map<std::thread::id, std::vector<lua::LuaVmTraceRecord>> by_owner;
    for (const std::thread::id tid : allowed_owners) by_owner[tid];
    for (const lua::LuaVmTraceRecord& r : recs) {
        const auto it = creator_by_vm.find(r.vm_id);
        CHECK(it != creator_by_vm.end());
        if (it == creator_by_vm.end()) continue;
        const auto bucket = by_owner.find(it->second);
        CHECK(bucket != by_owner.end());
        if (bucket != by_owner.end()) bucket->second.push_back(r);
    }
    for (const std::thread::id tid : allowed_owners) {
        verify_vm_trace(by_owner[tid],
                        {tid, true, allow_worker_creation, allow_ai_lane_transfers, allow_detached_close});
    }
}

// ------------------------------------------------------------------ 14a (#1928): Async save eligibility probes
void test_async_save_eligibility_cancel_and_reopen_1928(Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    const fs::path elig_dir = f.root / "elig_1928";
    std::error_code ec;
    remove_all_long(elig_dir, ec);
    ec.clear();
    fs::create_directories(elig_dir, ec);
    CHECK(!ec);

    TraceGuard tg;
    jobs::JobSystem sim_js(jobs::JobSystemConfig{2});
    game::SimOwnerConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &sim_js;
    cfg.spec = f.campaign_spec;
    cfg.story_text = f.immutable_text;
    cfg.crc_cadence = 1000;
    cfg.max_ticks = 0;
    cfg.realtime_pacing = true;
    cfg.start_paused = true;

    std::atomic<uint64_t> mode_inst{0};
    game::SimOwnerHooks hooks;
    hooks.on_session_ready = [&](game::GameSession& session, std::string&) {
        mode_inst.store(session.active_mode_instance(), std::memory_order_release);
        return true;
    };

    game::SimOwner owner;
    std::string err;
    CHECK(owner.start(cfg, hooks, &err));
    const std::thread::id owner_tid = owner.owner_thread_id();
    const uint64_t mode = mode_inst.load(std::memory_order_acquire);
    CHECK(mode != 0);

    size_t crc_before = 0;
    CHECK(run_owner_op_sync(owner, [&](game::GameSession& s) { crc_before = s.host().crc_log().records.size(); }));

    game::SessionSaveCoordinator coord;

    // 1. Probe while start_paused (paused before tick 1).
    CHECK(coord.begin_eligibility_probe(owner, 1, mode, 1));
    const auto r_paused = wait_eligibility(coord);
    CHECK(r_paused.has_value());
    if (r_paused) {
        CHECK(r_paused->allowed && !r_paused->cancelled && r_paused->blocker_reason.empty());
        CHECK(r_paused->session_generation == 1 && r_paused->mode_instance == mode && r_paused->dialog_instance == 1);
        CHECK(r_paused->sim_frame == 0);
    }
    CHECK(!coord.eligibility_pending());
    size_t crc_after_paused_probe = 0;
    CHECK(run_owner_op_sync(owner, [&](game::GameSession& s) { crc_after_paused_probe = s.host().crc_log().records.size(); }));
    CHECK(crc_after_paused_probe == crc_before);

    // 2. Probe while actively ticking at realtime cadence.
    owner.begin_run();
    owner.wait_publication(3, 5000);
    CHECK(coord.begin_eligibility_probe(owner, 1, mode, 2));
    const auto r_ticking = wait_eligibility(coord);
    CHECK(r_ticking.has_value());
    if (r_ticking) {
        CHECK(r_ticking->allowed && !r_ticking->cancelled && r_ticking->blocker_reason.empty());
        CHECK(r_ticking->dialog_instance == 2 && r_ticking->sim_frame >= 1);
    }
    CHECK(!coord.eligibility_pending());

    // 3. While tick-held: verify duplicate coalescing AND close/reopen dialog_instance 1 -> 2 on the same tick.
    owner.set_tick_hold(true);
    uint64_t held_frame = 0;
    size_t crc_before_held = 0;
    CHECK(run_owner_op_sync(owner, [&](game::GameSession& s) {
        held_frame = s.host().frame();
        crc_before_held = s.host().crc_log().records.size();
    }));

    {
        struct Barrier {
            std::mutex mu;
            std::condition_variable cv;
            bool entered = false;
            bool release = false;
        };
        auto barrier = std::make_shared<Barrier>();
        CHECK(owner.enqueue_session_op(
            [barrier, &owner](game::GameSession&) {
                std::unique_lock<std::mutex> lk(barrier->mu);
                barrier->entered = true;
                barrier->cv.notify_all();
                barrier->cv.wait(lk, [&] { return barrier->release || owner.stop_requested(); });
            },
            [barrier]() {
                std::lock_guard<std::mutex> lk(barrier->mu);
                barrier->release = true;
                barrier->cv.notify_all();
            }));
        {
            std::unique_lock<std::mutex> lk(barrier->mu);
            barrier->cv.wait_for(lk, std::chrono::seconds(5), [&] { return barrier->entered; });
            CHECK(barrier->entered);
        }

        // Duplicate probe for identical (gen, mode, dialog_instance=1) must coalesce without allocating a new req_id.
        const uint64_t seq_before = coord.next_request_id();
        CHECK(coord.begin_eligibility_probe(owner, 1, mode, 1));
        CHECK(coord.eligibility_pending() && coord.active_dialog_instance() == 1);
        CHECK(coord.begin_eligibility_probe(owner, 1, mode, 1));
        const uint64_t seq_after_dup = coord.next_request_id();
        CHECK(seq_after_dup == seq_before + 2);  // +1 for first probe, +0 for duplicate, +1 for seq_after_dup

        // Close dialog 1 and immediately reopen dialog 2 on the exact same tick.
        coord.cancel_eligibility_probe(1);
        CHECK(!coord.eligibility_pending() && coord.active_dialog_instance() == 0);
        CHECK(coord.begin_eligibility_probe(owner, 1, mode, 2));
        CHECK(coord.eligibility_pending() && coord.active_dialog_instance() == 2);
        // Late cancel targeting dialog 1 must not disturb active dialog 2.
        coord.cancel_eligibility_probe(1);
        CHECK(coord.eligibility_pending() && coord.active_dialog_instance() == 2);

        {
            std::lock_guard<std::mutex> lk(barrier->mu);
            barrier->release = true;
        }
        barrier->cv.notify_all();

        const auto r_reopen = wait_eligibility(coord);
        CHECK(r_reopen.has_value());
        if (r_reopen) {
            CHECK(r_reopen->allowed && !r_reopen->cancelled);
            CHECK(r_reopen->dialog_instance == 2);
            CHECK(r_reopen->sim_frame == held_frame);
        }
        // Drain any remaining queued ops via sync fence and ensure dialog 1's late reply was dropped.
        CHECK(run_owner_op_sync(owner, [](game::GameSession&) {}));
        CHECK(!coord.poll_eligibility().has_value());
        CHECK(!coord.eligibility_pending());
    }

    // 3b. Verify stale commit_saved_crc from a retired session is rejected even after cancel_all().
    {
        CrcRecord dummy;
        dummy.tick = held_frame + 100;
        dummy.systems.push_back(0x123456789ABCDEF0ULL);
        coord.cancel_all();
        CHECK(!coord.commit_saved_crc(owner, 1, dummy));
        size_t crc_after_stale = 0;
        CHECK(run_owner_op_sync(owner, [&](game::GameSession& s) { crc_after_stale = s.host().crc_log().records.size(); }));
        CHECK(crc_after_stale == crc_before_held);
    }

        // 4. Verify 0 CRC records were added by all eligibility probes.
    size_t crc_after = 0;
    CHECK(run_owner_op_sync(owner, [&](game::GameSession& s) { crc_after = s.host().crc_log().records.size(); }));
    CHECK(crc_after == crc_before_held);

    // 5. Cancellation on request_stop() must publish cancelled result immediately and never hang.
    {
        struct StopBarrier {
            std::mutex mu;
            std::condition_variable cv;
            bool entered = false;
            bool release = false;
        };
        auto sb = std::make_shared<StopBarrier>();
        CHECK(owner.enqueue_session_op(
            [sb, &owner](game::GameSession&) {
                std::unique_lock<std::mutex> lk(sb->mu);
                sb->entered = true;
                sb->cv.notify_all();
                sb->cv.wait(lk, [&] { return sb->release || owner.stop_requested(); });
            },
            [sb]() {
                std::lock_guard<std::mutex> lk(sb->mu);
                sb->release = true;
                sb->cv.notify_all();
            }));
        {
            std::unique_lock<std::mutex> lk(sb->mu);
            sb->cv.wait_for(lk, std::chrono::seconds(5), [&] { return sb->entered; });
            CHECK(sb->entered);
        }

        CHECK(coord.begin_eligibility_probe(owner, 1, mode, 99));
        CHECK(coord.eligibility_pending());
        owner.request_stop();
        {
            std::lock_guard<std::mutex> lk(sb->mu);
            sb->release = true;
        }
        sb->cv.notify_all();

        const auto r_cancelled = wait_eligibility(coord, 2000);
        CHECK(r_cancelled.has_value());
        if (r_cancelled) {
            CHECK(r_cancelled->cancelled && !r_cancelled->allowed && r_cancelled->dialog_instance == 99);
        }
        CHECK(!coord.eligibility_pending());
    }

    owner.join();
    CHECK(!owner.failed());
    CHECK(fs::is_empty(elig_dir));
    CHECK(lua::live_lua_vm_count() == base_vms);
    verify_vm_trace(g_trace.snapshot(), {owner_tid, true, false, false, false});
}

// ------------------------------------------------------------------ 14b (#1929): Consistent save checkpoints & continuation
void test_consistent_save_checkpoint_and_continuation_1929(Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    const fs::path cp_dir = f.root / "cp_1929";
    const fs::path not_a_dir = f.root / "not_a_dir_1929";
    std::error_code ec;
    remove_all_long(cp_dir, ec);
    ec.clear();
    fs::create_directories(cp_dir, ec);
    CHECK(!ec);
    write_file(not_a_dir, "blocker_file_for_failed_write_test");

    constexpr uint32_t kCrcCadence = 5;
    constexpr uint64_t kSaveTick = 7;
    constexpr uint64_t kTotalTicks = 20;
    constexpr uint64_t kRestoredTicks = kTotalTicks - kSaveTick;

    auto run_case = [&](bool ai_lane, const game::SessionSpec& spec, const char* tag) {
        const bool expect_ai_lane =
#if defined(ALAMO_GAME_HAVE_GALACTIC_AI) && defined(ALAMO_SIM_HAVE_TACTICAL_AI)
            (f.data.ai && f.data.ai->tactical && spec.tactical_ai && ai_lane);
#else
            false;
#endif
        const bool allow_worker_create =
#if defined(ALAMO_GAME_HAVE_GALACTIC_AI) && defined(ALAMO_SIM_HAVE_TACTICAL_AI)
            (f.data.ai && f.data.ai->tactical && spec.tactical_ai);
#else
            false;
#endif
        (void)ai_lane;

        // 1. Uninterrupted reference run (ticks 0..kTotalTicks, crc_cadence=5).
        CrcLog uninterrupted_crc;
        {
            jobs::JobSystem sim_js(jobs::JobSystemConfig{2});
            game::SimOwnerConfig cfg;
            cfg.data = &f.data;
            cfg.sim_js = &sim_js;
            cfg.spec = spec;
            cfg.story_text = f.immutable_text;
            cfg.crc_cadence = kCrcCadence;
            cfg.max_ticks = kTotalTicks;
            cfg.realtime_pacing = false;

            game::SimOwner ref_owner;
            std::string err;
            CHECK(ref_owner.start(cfg, {}, &err));
            ref_owner.wait_publication(kTotalTicks + 1, 15000);
            ref_owner.join();
            CHECK(ref_owner.completed() && !ref_owner.failed());
            uninterrupted_crc = ref_owner.crc_log();
            CHECK(count_crc_records_at_tick(uninterrupted_crc, kSaveTick) == 0);
        }

        // 2. Checkpoint run: hold at tick kSaveTick, test failed write, valid write + commit, repeated save dedupe, continue.
        game::GamePresentationSaveData pres;
        pres.presentation = {0x11, 0x22, 0x33, 0x44};
        pres.has_presentation = true;
        pres.build_tab_space = true;
        pres.overlay = {0xAA, 0xBB};
        pres.has_overlay = true;

        std::string saved_path;
        CrcLog continuation_crc;
        {
            TraceGuard tg;
            jobs::JobSystem sim_js(jobs::JobSystemConfig{2});
            game::SimOwnerConfig cfg;
            cfg.data = &f.data;
            cfg.sim_js = &sim_js;
            cfg.spec = spec;
            cfg.story_text = f.immutable_text;
            cfg.crc_cadence = kCrcCadence;
            cfg.max_ticks = kTotalTicks;
            cfg.realtime_pacing = false;

            game::SimOwner owner;
            std::atomic<uint64_t> mode_inst{0};
            game::SimOwnerHooks hooks;
            hooks.on_session_ready = [&](game::GameSession& s, std::string&) {
                mode_inst.store(s.active_mode_instance(), std::memory_order_release);
                return true;
            };
            hooks.on_after_tick = [&](const game::GameSession&, uint64_t tick, std::string&) {
                if (tick == kSaveTick) owner.set_tick_hold(true);
                return true;
            };

            std::string err;
            CHECK(owner.start(cfg, hooks, &err));
            const std::thread::id owner_tid = owner.owner_thread_id();
            owner.wait_publication(kSaveTick, 15000);

            // Before checkpoint: tick kSaveTick has 0 CRC records.
            size_t count_at_save_tick = 999;
            CHECK(run_owner_op_sync(owner, [&](game::GameSession& s) {
                CHECK(s.host().frame() == kSaveTick);
                count_at_save_tick = count_crc_records_at_tick(s.host().crc_log(), kSaveTick);
            }));
            CHECK(count_at_save_tick == 0);

            game::SessionSaveCoordinator coord;
            game::SaveCheckpointRequest req;
            req.session_generation = 1;
            req.mode_instance = mode_inst.load(std::memory_order_acquire);
            req.name = std::string("cp_") + tag;
            req.title = std::string("Checkpoint ") + tag;
            req.saved_at = 1929;
            req.dir = path_to_utf8(cp_dir);
            CHECK(coord.request_save_checkpoint(owner, req));
            auto cp1 = wait_checkpoint(coord);
            CHECK(cp1.has_value());
            CHECK(!coord.checkpoint_pending());

            if (cp1) {
                CHECK(cp1->ok && !cp1->refused && !cp1->cancelled);
                CHECK(cp1->save_tick == kSaveTick);
                CHECK(cp1->has_pending_crc && cp1->pending_crc.tick == kSaveTick);

                // Capturing checkpoint alone must NOT mutate CrcLog.
                CHECK(run_owner_op_sync(owner, [&](game::GameSession& s) {
                    count_at_save_tick = count_crc_records_at_tick(s.host().crc_log(), kSaveTick);
                }));
                CHECK(count_at_save_tick == 0);

                // Failed write (bad destination path): must fail and commit 0 CRC records.
                game::SaveCheckpointResult bad_cp = *cp1;
                std::string bad_err;
                CHECK(!game::write_checkpoint_file(bad_cp, pres, path_to_utf8(not_a_dir), "fail_1929", nullptr, &bad_err));
                CHECK(!bad_err.empty());
                CHECK(run_owner_op_sync(owner, [&](game::GameSession& s) {
                    count_at_save_tick = count_crc_records_at_tick(s.host().crc_log(), kSaveTick);
                }));
                CHECK(count_at_save_tick == 0);

                // Successful write with updated paused presentation payload, then commit pending_crc.
                std::string write_err;
                CHECK(game::write_checkpoint_file(*cp1, pres, path_to_utf8(cp_dir), req.name, &saved_path, &write_err));
                CHECK(!saved_path.empty());
                CHECK(coord.commit_saved_crc(owner, 1, cp1->pending_crc));
                CHECK(run_owner_op_sync(owner, [&](game::GameSession& s) {
                    count_at_save_tick = count_crc_records_at_tick(s.host().crc_log(), kSaveTick);
                }));
                CHECK(count_at_save_tick == 1);

                // Repeated save on the SAME tick kSaveTick must NOT add a duplicate CRC record.
                game::SaveCheckpointRequest req2 = req;
                req2.name = std::string("cp_") + tag + "_repeat";
                CHECK(coord.request_save_checkpoint(owner, req2));
                auto cp2 = wait_checkpoint(coord);
                CHECK(cp2.has_value() && cp2->ok && cp2->has_pending_crc && cp2->save_tick == kSaveTick);
                if (cp2 && cp2->ok) {
                    std::string dup_path, dup_err;
                    CHECK(game::write_checkpoint_file(*cp2, pres, path_to_utf8(cp_dir), req2.name, &dup_path, &dup_err));
                    CHECK(coord.commit_saved_crc(owner, 1, cp2->pending_crc));
                }
                CHECK(run_owner_op_sync(owner, [&](game::GameSession& s) {
                    count_at_save_tick = count_crc_records_at_tick(s.host().crc_log(), kSaveTick);
                }));
                CHECK(count_at_save_tick == 1);
            }

            // Release tick hold and run to kTotalTicks.
            owner.set_tick_hold(false);
            owner.wait_publication(kTotalTicks + 1, 15000);
            owner.join();
            CHECK(owner.completed() && !owner.failed());
            continuation_crc = owner.crc_log();
            CHECK(count_crc_records_at_tick(continuation_crc, kSaveTick) == 1);

            // Continuation CRCs (excluding the checkpoint tick itself) must match uninterrupted run bit-for-bit.
            CrcLog cont_cadence_only;
            cont_cadence_only.systems = continuation_crc.systems;
            cont_cadence_only.parity_parts = continuation_crc.parity_parts;
            for (const CrcRecord& r : continuation_crc.records) {
                if (r.tick != kSaveTick) cont_cadence_only.records.push_back(r);
            }
            const CrcDivergence d_cont = first_divergence(uninterrupted_crc, cont_cadence_only);
            CHECK(!d_cont.diverged && cont_cadence_only.records.size() == uninterrupted_crc.records.size());

            CHECK(lua::live_lua_vm_count() == base_vms);
            const VmTraceReport rep =
                verify_vm_trace(g_trace.snapshot(), {owner_tid, true, allow_worker_create, expect_ai_lane, true});
            if (expect_ai_lane) CHECK(rep.ai_lane_roundtrips > 0);
        }

        // 3. Restore from the written checkpoint on a fresh dedicated SimOwner and verify parity from tick kSaveTick.
        if (!saved_path.empty()) {
            TraceGuard tg;
            jobs::JobSystem sim_js(jobs::JobSystemConfig{2});
            game::SimOwnerConfig cfg;
            cfg.data = &f.data;
            cfg.sim_js = &sim_js;
            cfg.save_path = saved_path;
            cfg.story_text = f.immutable_text;
            cfg.crc_cadence = kCrcCadence;
            cfg.max_ticks = kRestoredTicks;
            cfg.realtime_pacing = false;

            game::LoadedSessionSnapshot snap;
            game::SimOwnerHooks hooks;
            hooks.on_session_ready = [&](game::GameSession& s, std::string&) {
                snap = game::extract_loaded_session_snapshot(s);
                return true;
            };

            game::SimOwner restored;
            std::string err;
            CHECK(restored.start(cfg, hooks, &err));
            const std::thread::id restored_tid = restored.owner_thread_id();
            restored.wait_publication(kRestoredTicks + 1, 15000);
            restored.join();
            CHECK(restored.completed() && !restored.failed());

            // Verify patched v5 presentation payload round-tripped cleanly through LoadedSessionSnapshot.
            CHECK(snap.loaded && snap.frame == kSaveTick);
            CHECK(snap.loaded_presentation.has_value() && *snap.loaded_presentation == pres.presentation);
            CHECK(snap.loaded_build_tab_space == true);
            CHECK(snap.loaded_overlay.has_value() && *snap.loaded_overlay == pres.overlay);

            // Restored CRCs from tick kSaveTick..kTotalTicks must match continuation CRCs bit-for-bit.
            CrcLog cont_from_save;
            cont_from_save.systems = continuation_crc.systems;
            cont_from_save.parity_parts = continuation_crc.parity_parts;
            for (const CrcRecord& r : continuation_crc.records) {
                if (r.tick >= kSaveTick) cont_from_save.records.push_back(r);
            }
            const CrcDivergence d_res = first_divergence(cont_from_save, restored.crc_log());
            CHECK(!d_res.diverged && restored.crc_log().records.size() == cont_from_save.records.size());

            CHECK(lua::live_lua_vm_count() == base_vms);
            const VmTraceReport rep =
                verify_vm_trace(g_trace.snapshot(), {restored_tid, true, allow_worker_create, expect_ai_lane, true});
            if (expect_ai_lane) CHECK(rep.ai_lane_roundtrips > 0);
        }
    };

#if defined(ALAMO_GAME_HAVE_GALACTIC_AI) && defined(ALAMO_SIM_HAVE_TACTICAL_AI)
    if (f.data.ai && f.data.ai->tactical) {
        const game::SessionSpec space_spec = make_space_skirmish_spec(f, 900);
        for (bool ai_lane : {false, true}) {
            const ScopedAiLane lane_guard(f.data, ai_lane);
            run_case(ai_lane, space_spec, ai_lane ? "space_lane_on" : "space_lane_off");
        }
    } else
#endif
    {
        run_case(false, f.campaign_spec, "campaign");
    }
}

// ------------------------------------------------------------------ 14c (#1930): Replacement restore beside parked owner + 09g
void test_replacement_restore_beside_parked_session_1930(Fixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    const fs::path swap_dir = f.root / "swap_1930";
    std::error_code ec;
    remove_all_long(swap_dir, ec);
    ec.clear();
    fs::create_directories(swap_dir, ec);
    CHECK(!ec);

    // 0. Direct 09g tactical plot VM fallback_values proof: StorySession::attach_tactical / load_tactical must wire
    //    host.fallback_values from StorySession::Families without touching process_global_values().
    {
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        auto gs = std::make_unique<game::GameSession>(f.data, js, f.campaign_spec, f.immutable_text);
        CHECK(gs->start());
        auto* gal = const_cast<galactic::GalacticSim*>(gs->galaxy());
        CHECK(gal != nullptr);
        if (gal) {
            GameRandom rng(1930u, 1930u);
            lua::GlobalValueStore session_fallback;
            sim::StorySession tac_story(*gal, const_cast<objects::ObjectStore&>(gal->store()), f.data.types, rng);
            sim::StoryStart st;
            st.files = f.data.files.get();
            st.global_values = nullptr;  // force GlobalValue.Set through host.fallback_values
            st.fallback_values = &session_fallback;
            CHECK(tac_story.start(st));

            objects::ObjectStore tac_store(objects::ModeKind::Space, objects::StoreKind::Primary, f.data.types);
            sim::StoryBattleStart sbs;
            sbs.store = &tac_store;
            sbs.local_player = 0;
            sbs.plots_file = "Tac_Plots_09g.xml";
            std::vector<std::string> diag;
            CHECK(tac_story.begin_battle(sbs, 1, &diag));

            const lua::AiGlobalValue got = session_fallback.get("tac_09g_sentinel");
            CHECK(got.kind == lua::AiGlobalValue::Number && got.number == 909.0);

            // Process-wide fallback must NOT have received tac_09g_sentinel.
            lua::LuaHost probe_host;
            probe_host.fallback_values = nullptr;
            lua::LuaVm probe_vm(probe_host);
            std::string lua_err;
            CHECK(probe_vm.run("if GlobalValue.Get('tac_09g_sentinel') ~= nil then error('leaked_09g') end",
                               "probe_09g.lua", &lua_err));
            tac_story.end_battle(-1, 2);
        }
        gs.reset();
        CHECK(lua::live_lua_vm_count() == base_vms);
    }

    // Prepare valid save (at tick 3), corrupt-chunk save, and mismatched-data GameData.
    std::string valid_save_path;
    {
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        auto s = std::make_unique<game::GameSession>(f.data, js, f.campaign_spec, f.immutable_text);
        CHECK(s->start());
        for (int i = 0; i < 3; ++i) CHECK(s->tick());
        std::string err;
        CHECK(game::save_game(*s, path_to_utf8(swap_dir), "valid_1930", "s1930", 1, &valid_save_path, &err));
    }

    std::string corrupt_chunk_path;
    {
        SaveFile sf;
        std::string rerr;
        CHECK(game::read_save_file(valid_save_path, sf, &rerr));
        const SaveChunk* sc = sf.find("story");
        CHECK(sc != nullptr);
        if (sc) {
            ByteWriter bad;
            bad.u32(0xDEAD1930u);
            CHECK(sf.replace("story", sc->version, bad));
            corrupt_chunk_path = path_to_utf8(swap_dir / "corrupt_story_1930.alsv");
            std::string werr;
            CHECK(game::write_save_file(sf, corrupt_chunk_path, &werr));
        }
    }

    auto alt_data = std::make_unique<game::GameData>();
    {
        const fs::path alt_root = f.root / "mismatched_data_1930";
        remove_all_long(alt_root, ec);
        ec.clear();
        fs::create_directories(alt_root / "Data", ec);
        if (!ec) fs::copy(f.root / "Data", alt_root / "Data", fs::copy_options::recursive, ec);
        CHECK(!ec);
        const fs::path alt_types = alt_root / "Data/XML/GSTypes.xml";
        std::string xml = ::alamo::test::read_file(alt_types);
        const size_t pos = xml.find("<GS>");
        CHECK(pos != std::string::npos);
        if (pos != std::string::npos) {
            xml.insert(pos + 4, "\n <Projectile Name=\"Mismatch_Type_1930\"><Max_Speed>12</Max_Speed></Projectile>");
            write_file(alt_types, xml);
            std::string lerr;
            CHECK(game::load_game_data_dir(path_to_utf8(alt_root), *alt_data, &lerr));
        }
    }

    constexpr uint64_t kControlTicks = 12;
    auto seed_sentinel = [](game::GameSession& s, std::string&) {
        lua::AiGlobalValue sentinel;
        sentinel.kind = lua::AiGlobalValue::Number;
        sentinel.number = 777.0;
        s.host().fallback_values()->set("sentinel_09g", sentinel);
        return true;
    };

    // Untouched control run for bit-identical CRC comparison.
    CrcLog control_crc;
    {
        jobs::JobSystem sim_js(jobs::JobSystemConfig{2});
        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &sim_js;
        cfg.spec = f.campaign_spec;
        cfg.story_text = f.immutable_text;
        cfg.crc_cadence = 1;
        cfg.max_ticks = kControlTicks;
        cfg.realtime_pacing = false;

        game::SimOwnerHooks hooks;
        hooks.on_session_ready = seed_sentinel;
        game::SimOwner ctrl;
        std::string err;
        CHECK(ctrl.start(cfg, hooks, &err));
        ctrl.wait_publication(kControlTicks + 1, 10000);
        ctrl.join();
        CHECK(ctrl.completed() && !ctrl.failed());
        control_crc = ctrl.crc_log();
    }

    // 1. Active session with 09g sentinel survives 3 failed replacement loads (missing, corrupt chunk, mismatched data)
    //    and continues to bit-identical CRC parity with untouched control.
    {
        jobs::JobSystem sim_js(jobs::JobSystemConfig{2});
        auto active = std::make_unique<game::SimOwner>();
        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &sim_js;
        cfg.spec = f.campaign_spec;
        cfg.story_text = f.immutable_text;
        cfg.crc_cadence = 1;
        cfg.max_ticks = kControlTicks;
        cfg.realtime_pacing = false;

        game::SimOwner* active_raw = active.get();
        game::SimOwnerHooks hooks;
        hooks.on_session_ready = seed_sentinel;
        hooks.on_after_tick = [active_raw](const game::GameSession&, uint64_t tick, std::string&) {
            if (tick == 3 || tick == 6 || tick == 9) active_raw->set_tick_hold(true);
            return true;
        };

        std::string err;
        CHECK(active->start(cfg, hooks, &err));
        const std::thread::id active_tid = active->owner_thread_id();
        const uint64_t vms_with_active = lua::live_lua_vm_count();
        CHECK(vms_with_active > base_vms);

        auto verify_sentinel_intact = [&]() {
            lua::AiGlobalValue got;
            size_t store_size = 0;
            CHECK(run_owner_op_sync(*active, [&](game::GameSession& s) {
                got = s.host().fallback_values()->get("sentinel_09g");
                store_size = s.host().fallback_values()->size();
            }));
            CHECK(got.kind == lua::AiGlobalValue::Number && got.number == 777.0);
            CHECK(store_size == 1);
        };

        // (a) Missing / unreadable save file at tick 3.
        active->wait_publication(3, 10000);
        {
            TraceGuard tg;
            game::SimOwnerConfig cand_cfg;
            cand_cfg.data = &f.data;
            cand_cfg.sim_js = &sim_js;
            cand_cfg.save_path = path_to_utf8(swap_dir / "does_not_exist_1930.alsv");
            cand_cfg.story_text = f.immutable_text;
            game::LoadedSessionSnapshot snap;
            bool diff = false;
            std::string cerr;
            CHECK(!game::restore_replacement_session(active, cand_cfg, {}, snap, &diff, &cerr));
            CHECK(!diff && !cerr.empty());
            const auto unpark_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (active && active->is_parked() && std::chrono::steady_clock::now() < unpark_deadline) {
                std::this_thread::yield();
            }
            CHECK(active && active->running() && !active->is_parked());
            CHECK(g_trace.snapshot().empty());
            CHECK(lua::live_lua_vm_count() == vms_with_active);
            verify_sentinel_intact();
        }
        active->set_tick_hold(false);

        // (b) Corrupt / truncated story chunk at tick 6 (candidate VMs built then closed on candidate owner).
        active->wait_publication(6, 10000);
        {
            TraceGuard tg;
            game::SimOwnerConfig cand_cfg;
            cand_cfg.data = &f.data;
            cand_cfg.sim_js = &sim_js;
            cand_cfg.save_path = corrupt_chunk_path;
            cand_cfg.story_text = f.immutable_text;
            game::LoadedSessionSnapshot snap;
            bool diff = false;
            std::string cerr;
            CHECK(!game::restore_replacement_session(active, cand_cfg, {}, snap, &diff, &cerr));
            CHECK(!diff && !cerr.empty());
            const auto unpark_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (active && active->is_parked() && std::chrono::steady_clock::now() < unpark_deadline) {
                std::this_thread::yield();
            }
            CHECK(active && active->running() && !active->is_parked());
            const auto recs = g_trace.snapshot();
            CHECK(!recs.empty());
            if (!recs.empty()) {
                const std::thread::id cand_tid = recs.front().thread;
                CHECK(cand_tid != active_tid && cand_tid != std::this_thread::get_id());
                verify_vm_trace(recs, {cand_tid, true, false, false, false});
            }
            CHECK(lua::live_lua_vm_count() == vms_with_active);
            verify_sentinel_intact();
        }
        active->set_tick_hold(false);

        // (c) Mismatched data fingerprint at tick 9: different_data == true must be surfaced!
        active->wait_publication(9, 10000);
        {
            TraceGuard tg;
            game::SimOwnerConfig cand_cfg;
            cand_cfg.data = alt_data.get();
            cand_cfg.sim_js = &sim_js;
            cand_cfg.save_path = valid_save_path;
            cand_cfg.allow_different_data = false;
            cand_cfg.story_text = f.immutable_text;
            game::LoadedSessionSnapshot snap;
            bool diff = false;
            std::string cerr;
            CHECK(!game::restore_replacement_session(active, cand_cfg, {}, snap, &diff, &cerr));
            CHECK(diff && !cerr.empty());
            const auto unpark_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (active && active->is_parked() && std::chrono::steady_clock::now() < unpark_deadline) {
                std::this_thread::yield();
            }
            CHECK(active && active->running() && !active->is_parked());
            const auto recs = g_trace.snapshot();
            CHECK(!recs.empty());
            if (!recs.empty()) {
                const std::thread::id cand_tid = recs.front().thread;
                CHECK(cand_tid != active_tid && cand_tid != std::this_thread::get_id());
                verify_vm_trace(recs, {cand_tid, true, false, false, false});
            }
            CHECK(lua::live_lua_vm_count() == vms_with_active);
            verify_sentinel_intact();
        }
        active->set_tick_hold(false);

        active->wait_publication(kControlTicks + 1, 10000);
        active->join();
        CHECK(active->completed() && !active->failed());
        const CrcDivergence d = first_divergence(control_crc, active->crc_log());
        CHECK(!d.diverged && active->crc_log().records.size() == control_crc.records.size());
        active.reset();
        CHECK(lua::live_lua_vm_count() == base_vms);
    }

    // 2. Successful replacement loads (including loading the SAME save twice) with strict outgoing join before tick 1.
    constexpr uint64_t kReplaceTicks = 8;
    CrcLog ref_restored_crc;
    {
        jobs::JobSystem sim_js(jobs::JobSystemConfig{2});
        game::SimOwnerConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &sim_js;
        cfg.save_path = valid_save_path;
        cfg.story_text = f.immutable_text;
        cfg.crc_cadence = 1;
        cfg.max_ticks = kReplaceTicks;
        cfg.realtime_pacing = false;

        game::SimOwner ref;
        std::string err;
        CHECK(ref.start(cfg, {}, &err));
        ref.wait_publication(kReplaceTicks + 1, 10000);
        ref.join();
        CHECK(ref.completed() && !ref.failed());
        ref_restored_crc = ref.crc_log();
    }

    {
        TraceGuard tg;
        jobs::JobSystem sim_js(jobs::JobSystemConfig{2});
        auto active = std::make_unique<game::SimOwner>();
        game::SimOwnerConfig init_cfg;
        init_cfg.data = &f.data;
        init_cfg.sim_js = &sim_js;
        init_cfg.spec = f.campaign_spec;
        init_cfg.story_text = f.immutable_text;
        init_cfg.crc_cadence = 1;
        init_cfg.max_ticks = 0;
        init_cfg.realtime_pacing = false;

        game::SimOwner* init_raw = active.get();
        game::SimOwnerHooks init_hooks;
        init_hooks.on_session_ready = seed_sentinel;
        init_hooks.on_after_tick = [init_raw](const game::GameSession&, uint64_t tick, std::string&) {
            if (tick == 4) init_raw->set_tick_hold(true);
            return true;
        };

        std::string err;
        CHECK(active->start(init_cfg, init_hooks, &err));
        const std::thread::id outgoing_tid = active->owner_thread_id();
        const uint64_t vms_single_session = lua::live_lua_vm_count();
        active->wait_publication(4, 10000);

        // First replacement load of valid_save_path (start_paused=true so we prove outgoing joined BEFORE tick 1).
        game::SimOwnerConfig cand1_cfg;
        cand1_cfg.data = &f.data;
        cand1_cfg.sim_js = &sim_js;
        cand1_cfg.save_path = valid_save_path;
        cand1_cfg.story_text = f.immutable_text;
        cand1_cfg.crc_cadence = 1;
        cand1_cfg.max_ticks = 0;
        cand1_cfg.realtime_pacing = false;
        cand1_cfg.start_paused = true;

        std::atomic<game::SimOwner*> cand1_ptr{nullptr};
        game::SimOwnerHooks cand1_hooks;
        cand1_hooks.on_after_tick = [&cand1_ptr](const game::GameSession&, uint64_t tick, std::string&) {
            if (tick == 4) {
                if (auto* p = cand1_ptr.load(std::memory_order_acquire)) p->set_tick_hold(true);
            }
            return true;
        };

        game::LoadedSessionSnapshot snap1;
        bool diff1 = false;
        std::string err1;
        CHECK(game::restore_replacement_session(active, cand1_cfg, cand1_hooks, snap1, &diff1, &err1));
        CHECK(!diff1 && err1.empty());
        CHECK(snap1.loaded && snap1.frame == 3 && snap1.story_running);
        const std::thread::id cand1_tid = active->owner_thread_id();
        CHECK(cand1_tid != outgoing_tid && cand1_tid != std::this_thread::get_id());
        // Outgoing session is ALREADY joined & its VMs closed while replacement #1 is still at tick 0!
        CHECK(active->ticks_completed() == 0);
        CHECK(lua::live_lua_vm_count() == vms_single_session);

        // Replacement session must have a clean 09g fallback store (no sentinel_09g from outgoing).
        bool cand1_clean_fallback = false;
        CHECK(run_owner_op_sync(*active, [&](game::GameSession& s) {
            cand1_clean_fallback = s.host().fallback_values()->get("sentinel_09g").kind == lua::AiGlobalValue::Nil &&
                                   s.host().fallback_values()->size() == 0;
        }));
        CHECK(cand1_clean_fallback);

        cand1_ptr.store(active.get(), std::memory_order_release);
        active->begin_run();
        active->wait_publication(4, 10000);

        // Second replacement load of the EXACT SAME SAVE while replacement #1 is alive!
        game::SimOwnerConfig cand2_cfg;
        cand2_cfg.data = &f.data;
        cand2_cfg.sim_js = &sim_js;
        cand2_cfg.save_path = valid_save_path;
        cand2_cfg.story_text = f.immutable_text;
        cand2_cfg.crc_cadence = 1;
        cand2_cfg.max_ticks = kReplaceTicks;
        cand2_cfg.realtime_pacing = false;
        cand2_cfg.start_paused = true;

        game::LoadedSessionSnapshot snap2;
        bool diff2 = false;
        std::string err2;
        CHECK(game::restore_replacement_session(active, cand2_cfg, {}, snap2, &diff2, &err2));
        CHECK(!diff2 && err2.empty());
        CHECK(snap2.loaded && snap2.frame == 3 && snap2.story_running);
        const std::thread::id cand2_tid = active->owner_thread_id();
        CHECK(cand2_tid != cand1_tid && cand2_tid != outgoing_tid && cand2_tid != std::this_thread::get_id());
        // Replacement #1 is ALREADY joined & closed while replacement #2 is still at tick 0!
        CHECK(active->ticks_completed() == 0);
        CHECK(lua::live_lua_vm_count() == vms_single_session);

        active->begin_run();
        active->wait_publication(kReplaceTicks + 1, 10000);
        active->join();
        CHECK(active->completed() && !active->failed());
        const CrcDivergence d2 = first_divergence(ref_restored_crc, active->crc_log());
        CHECK(!d2.diverged && active->crc_log().records.size() == ref_restored_crc.records.size());
        active.reset();

        CHECK(lua::live_lua_vm_count() == base_vms);
        verify_multi_owner_vm_trace(g_trace.snapshot(), {outgoing_tid, cand1_tid, cand2_tid}, false, false, false);
    }
}

}  // namespace

int main() {
    test_trace_validator_detects_regressions();
    Fixture f;
    CHECK(build_fixture(f));
    if (!g_fail) {
        test_successful_lifecycle_text_and_profiler(f);
        test_tactical_space_ai_lane_matrix(f);
        test_failed_initialization_and_failed_restore(f);
        test_restore_and_zero_worker_determinism(f);
        test_cancel_ai_handoff_and_detached_gc(f);
        test_async_save_eligibility_cancel_and_reopen_1928(f);
        test_consistent_save_checkpoint_and_continuation_1929(f);
        test_replacement_restore_beside_parked_session_1930(f);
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
