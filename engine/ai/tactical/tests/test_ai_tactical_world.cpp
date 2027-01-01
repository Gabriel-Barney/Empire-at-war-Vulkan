// alamo_ai_tactical_world_tests: A1 stage 2 - the tactical AI mode on the A2 framework (tactical_ai.hpp) against
// a scripted mock battle host (no game data):
//   * synthetic AI data (space goals, a template, two AI player types, three SpaceMode plans, a free-store
//     script) and a 2-player space skirmish whose units move / fight in the mock host;
//   * checks: opponent pick, target slots (units + CELL grid), free-store admission + service, FindTarget /
//     FindDeadlyEnemy / Get_Most_Defended_Position / EvaluatePerception(AITarget) from Lua, Produce_Force on the
//     tactical PotentialPlan (A2 tactical: test_potential_plan + the skirmish), Attack_Target "Random"
//     and Guard_Target(task force) draws, Build_All refusal, Withdraw_Units, legal orders only (0 rejected), the
//     Easy 15 s goal sleep, two identical runs and the golden (decision log + per-150-frame CRC; written by MSVC
//     with --write-golden).
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <map>
#include <tuple>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "alamo/ai/ai_context.hpp"
#include "alamo/ai/ai_lua_runtime.hpp"
#include "alamo/ai/perception_equations.hpp"
#include "alamo/ai/tactical/group_order.hpp"  // #143
#include "alamo/ai/tactical/tactical_ai.hpp"
#include "alamo/ai/tactical/tactical_perception.hpp"
#include "alamo/ai/tactical/tactical_pp.hpp"
#include "alamo/core/bytes.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/core/log.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/galactic/auto_resolve.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "../src/free_store_unit.hpp"
#include "alamo/objects/behaviors.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/test/battle_units.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/test/thread_parallel_for.hpp"

using namespace alamo;
using namespace alamo::ai;
using namespace alamo::ai::tactical;

using ::alamo::test::g_fail;
static bool g_write_golden = false;
static std::string g_golden_out;  // --golden-out DIR writes the golden into DIR

namespace {

class MemoryFiles final : public FileProvider {
public:
    void add(const std::string& path, const std::string& text) { files_[normalize_path(path)] = text; }
    bool read(std::string_view path, std::vector<uint8_t>& out) const override {
        const auto it = files_.find(normalize_path(path));
        out.clear();
        if (it == files_.end()) return false;
        out.assign(it->second.begin(), it->second.end());
        return true;
    }
    bool exists(std::string_view path) const override { return files_.count(normalize_path(path)) != 0; }
    std::string origin(std::string_view path) const override { return exists(path) ? "memory" : ""; }
    std::vector<std::string> list(std::string_view folder) const {
        std::vector<std::string> out;
        const std::string f = normalize_path(folder);
        for (const auto& [k, v] : files_)
            if (k.size() > f.size() && k.compare(0, f.size(), f) == 0 && k.find('\\', f.size()) == std::string::npos) out.push_back(k);
        return out;
    }

private:
    std::map<std::string, std::string> files_;
};

const char* kGoals = R"(<Goals>
  <Syn_Destroy_Unit><AIGoalApplicationFlags>Enemy_Unit | Enemy_Structure</AIGoalApplicationFlags><GameMode>Space</GameMode>
    <Category>Tactical_Targeted</Category><Reachability>Any</Reachability><Time_Limit>120</Time_Limit><Tracking_Duration>60</Tracking_Duration><Per_Failure_Desire_Adjust>-0.5</Per_Failure_Desire_Adjust></Syn_Destroy_Unit>
  <Syn_Sweep_Area><AIGoalApplicationFlags>Tactical_Location</AIGoalApplicationFlags><GameMode>Space</GameMode>
    <Category>Tactical_Targeted</Category><Reachability>Any</Reachability><Tracking_Duration>60</Tracking_Duration><Per_Failure_Desire_Adjust>-0.5</Per_Failure_Desire_Adjust></Syn_Sweep_Area>
  <Syn_Escort><AIGoalApplicationFlags>Global</AIGoalApplicationFlags><GameMode>Space</GameMode><Category>Defensive</Category></Syn_Escort>
  <Syn_Build><AIGoalApplicationFlags>Friendly_Build_Pad</AIGoalApplicationFlags><GameMode>Space</GameMode><Category>Tactical_Untargeted</Category><Tracking_Duration>300</Tracking_Duration><Per_Failure_Desire_Adjust>-2.0</Per_Failure_Desire_Adjust></Syn_Build>
  <Syn_Retreat><AIGoalApplicationFlags>Global</AIGoalApplicationFlags><GameMode>Space</GameMode><Category>Defensive</Category></Syn_Retreat>
  <Syn_Land_Only><AIGoalApplicationFlags>Enemy_Unit</AIGoalApplicationFlags><GameMode>Land</GameMode><Category>Tactical_Targeted</Category></Syn_Land_Only>
</Goals>)";
const char* kSet = R"(<FunctionSet>
  <A><Goal>Syn_Destroy_Unit</Goal><Function>Syn_Destroy_Desire</Function></A>
  <B><Goal>Syn_Sweep_Area</Goal><Function>Syn_Sweep_Desire</Function></B>
  <C><Goal>Syn_Escort</Goal><Function>One</Function></C>
  <D><Goal>Syn_Build</Goal><Function>One</Function></D>
  <E><Goal>Syn_Retreat</Goal><Function>Syn_Want_Retreat</Function></E>
  <F><Goal>Syn_Land_Only</Goal><Function>One</Function></F>
</FunctionSet>)";
const char* kTemplates = R"(<AITemplates>
  <Syn_Space><Priority>1</Priority><Trigger>One</Trigger>
    <Turn_On><Goals><Category>Tactical_Targeted</Category><Category>Defensive</Category><Category>Tactical_Untargeted</Category></Goals>
      <Plans><Goal_Category>Tactical_Targeted</Goal_Category><Goal_Category>Defensive</Goal_Category>
             <Goal_Category>Tactical_Untargeted</Goal_Category></Plans></Turn_On>
  </Syn_Space>
</AITemplates>)";
// GoalSetExtensionSize 1 keeps these scenarios at one new goal per category and commit (they were written
// with the goal system's config default 1; the tactical AI now takes the tag from the AIPlayerType, default 2).
const char* kPlayer = R"(<AIPlayerType><Name>%s</Name>
  <GoalSetExtensionSize>1</GoalSetExtensionSize>
  <SpaceFreeStoreScript>SynTacticalFreeStore</SpaceFreeStoreScript>
  <GoalProposalFunctionSets>SynSpaceSet</GoalProposalFunctionSets>
  <Templates><Space>Syn_Space</Space></Templates>
  <Difficulty_Adjustments><Easy>Easy_Default</Easy><Normal>Normal_Default</Normal><Hard>Hard_Default</Hard></Difficulty_Adjustments>
</AIPlayerType>)";

const char* kSynBase = R"(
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
const char* kSynAICommands = R"(
require("SynBase")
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
function QuickReinforce(tf, target)
  local st = tf.Reinforce(target)
  if st then BlockOnCommand(st, 5) end
end
)";
// Destroy a unit: free-store units + pool reinforcements, the goal equation re-checked with the AI target, then
// Attack_Target(Target, "Random") (space: one Get_Int(0, 13) draw).
// A satisfied contrast row no longer scores (AI_GALACTIC_TOKENS 9.8a). kPlanGroupAttack and kPlanAmbush set
// MinContrastScale = 0.5 so a three-unit team can meet the untyped total early. Tests requiring specific types
// (SPRINT and hero survival) name their frigate and corvette teams explicitly.
const char* kPlanDestroy = R"(
require("SynAICommands")
ScriptPoolCount = 2
function Definitions()
  Category = "Syn_Destroy_Unit"
  TaskForce = { { "MainForce", "Frigate | Corvette = 1,3" } }
end
function MainForce_Thread()
  MainForce.Set_As_Goal_System_Removable(false)
  BlockOnCommand(MainForce.Produce_Force())
  local home = FindTarget(MainForce, "One", "Friendly_Structure", 1.0)
  if home then QuickReinforce(MainForce, home) end
  if MainForce.Get_Force_Count() == 0 then
    ScriptExit()
  end
  local d = EvaluatePerception("Syn_Destroy_Desire", PlayerObject, AITarget)
  if d and d > 0 and TestValid(Target) then
    BlockOnCommand(MainForce.Attack_Target(Target, "Random"), 40)
  end
  MainForce.Set_Plan_Result(true)
  ScriptExit()
end
function MainForce_No_Units_Remaining()
  ScriptExit()
end
)";
// A LandMode plan for a land-only goal: loaded in space too (one library, AI_GALACTIC §1.9.1), never picked there.
const char* kPlanLandOnly = R"(
require("SynAICommands")
function Definitions()
  Category = "Syn_Land_Only"
  TaskForce = { { "MainForce", "Frigate | Corvette = 1,3" } }
end
function MainForce_Thread()
  ScriptExit()
end
)";
// Sweep a CELL: attack-move there with the force's threat, then FindDeadlyEnemy and attack it.
const char* kPlanSweep = R"(
require("SynAICommands")
ScriptPoolCount = 2
function Definitions()
  Category = "Syn_Sweep_Area"
  TaskForce = { { "SweepForce", "Corvette = 1,2" } }
end
function SweepForce_Thread()
  BlockOnCommand(SweepForce.Produce_Force())
  local home = FindTarget(SweepForce, "One", "Friendly_Structure", 1.0)
  if home then QuickReinforce(SweepForce, home) end
  if SweepForce.Get_Force_Count() == 0 then ScriptExit() end
  local threat = SweepForce.Get_Self_Threat_Max()
  BlockOnCommand(SweepForce.Attack_Move(AITarget, threat), 30)
  local deadly = FindDeadlyEnemy(SweepForce)
  if TestValid(deadly) then
    BlockOnCommand(SweepForce.Attack_Target(deadly), 20)
  end
  local unit = FindTarget(SweepForce, "Syn_Destroy_Desire", "Enemy_Unit", 0.5)
  if TestValid(unit) then
    BlockOnCommand(SweepForce.Attack_Target(unit), 20)
  end
  SweepForce.Set_Plan_Result(true)
  ScriptExit()
end
)";
// Escort: Lead moves to the most defended position; Escort guards the Lead task force (one Get_Int(0, n-1)).
const char* kPlanEscort = R"(
require("SynAICommands")
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Escort"
  TaskForce = { { "Lead", "Frigate = 1,1" }, { "Escort", "Corvette = 1,2" } }
end
function Lead_Thread()
  Lead.Set_As_Goal_System_Removable(false)
  BlockOnCommand(Lead.Produce_Force())
  local pos = Get_Most_Defended_Position(Lead, PlayerObject)
  if pos then BlockOnCommand(Lead.Move_To(pos), 20) end
  Sleep(20)
  Lead.Set_Plan_Result(true)
  ScriptExit()
end
function Escort_Thread()
  BlockOnCommand(Escort.Produce_Force())
  Sleep(1)
  if Escort.Get_Force_Count() > 0 and Lead.Get_Force_Count() > 0 then
    Escort.Guard_Target(Lead)
  end
  Sleep(30)
end
)";
// Build: a UC_ team reserves a pad; Build_All is refused by the host (pad occupied / enemies too close).
const char* kPlanBuild = R"(
require("SynAICommands")
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Build"
  AllowFreeStoreUnits = false
  TaskForce = { { "Builder", "UC_Syn_Turret = 1" } }
end
function Builder_Thread()
  BlockOnCommand(Builder.Produce_Force())
  local st = Builder.Build_All()
  if st then BlockOnCommand(st, 5) end
  Builder.Set_Plan_Result(false)
  ScriptExit()
end
)";
// AI_GALACTIC_3 §1.11 (variant 2): a skirmish build plan of a non-UC type - Produce_Force issues Production {type,
// builder} to the host's builders in order until one starts; the completion signal releases the task force.
const char* kPlanProduce = R"(
require("SynAICommands")
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Build"
  AllowFreeStoreUnits = false
  TaskForce = { { "Builder", "Syn_Corvette = 1" } }
end
function Builder_Thread()
  BlockOnCommand(Builder.Produce_Force())
  Builder.Set_Plan_Result(Builder.Get_Force_Count() > 0)
  ScriptExit()
end
)";
// Retreat: Withdraw_Units, then Purge_Goals and Block_Goal_Proposal (RetreatPlan shape, Â§9).
const char* kPlanRetreat = R"(
require("SynAICommands")
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Retreat"
  TaskForce = { { "RetreatForce", "TaskForceRequired", "Frigate | Corvette = 0,10" } }
end
function RetreatForce_Thread()
  RetreatForce.Set_As_Goal_System_Removable(false)
  if not RetreatForce.Withdraw_Units() then ScriptExit() end
  Purge_Goals(PlayerObject)
  RetreatForce.Block_Goal_Proposal()
  RetreatForce.Collect_All_Free_Units()
  while true do Sleep(10) end
end
)";
// STRATEGIC_GAPS §5.3: a TF subscribed to laser opportunity fire gets Hardpoint_Opportunity_Target_Acquired(tf, unit,
// target); torpedo acquisitions are not subscribed.
// refixf t06 (variant 4): a task force of two or more units attack-moves onto the target object (ONE group order with
// every movable unit, tactical_ai.hpp HOST CONTRACT), then attacks it at a hard-point type named in the short form.
const char* kPlanGroupAttack = R"(
require("SynAICommands")
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Destroy_Unit"
  MinContrastScale = 0.5  -- ref5 t05: fixture tolerance 2/3 (see kPlanDestroy)
  TaskForce = { { "MainForce", "Frigate | Corvette = 2,3" } }
end
function MainForce_Thread()
  BlockOnCommand(MainForce.Produce_Force())
  local home = FindTarget(MainForce, "One", "Friendly_Structure", 1.0)
  if home then QuickReinforce(MainForce, home) end
  if MainForce.Get_Force_Count() < 2 or not TestValid(Target) then
    ScriptExit()
  end
  BlockOnCommand(MainForce.Attack_Move(Target), 5)
  if TestValid(Target) then
    BlockOnCommand(MainForce.Attack_Target(Target, "Shield_Generator"), 5)
  end
  MainForce.Set_Plan_Result(true)
  ScriptExit()
end
function MainForce_No_Units_Remaining()
  ScriptExit()
end
)";
const char* kPlanOpportunity = R"(
require("SynAICommands")
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Sweep_Area"
  TaskForce = { { "SweepForce", "Corvette = 1,2" } }
end
function SweepForce_Thread()
  SweepForce.Add_Opportunity_Fire_Event_Subscription("HARD_POINT_WEAPON_LASER")
  BlockOnCommand(SweepForce.Produce_Force())
  while (OppHits or 0) < 2 or (DmgHits or 0) < 1 do Sleep(1) end
  SweepForce.Set_Plan_Result(true)
  ScriptExit()
end
function SweepForce_Hardpoint_Opportunity_Target_Acquired(tf, unit, target)
  if TestValid(unit) and TestValid(target) then OppHits = (OppHits or 0) + 1 end
end
-- skai t15: plan event 14 Unit_Damaged(tf, unit, attacker, deliberate)
function SweepForce_Unit_Damaged(tf, unit, attacker, deliberate)
  if TestValid(unit) and TestValid(attacker) and deliberate == true then DmgHits = (DmgHits or 0) + 1 end
end
)";
// Variants 5-7 (the S7 plans): no escort plan. Since a1g t01 (free-store reservations at accept) the escort's Lead /
// Escort reserve the Empire's starting frigate and corvettes, so the S7 MainForce would only be accepted ~1400 frames in,
// with a reinforcement still pending; this plan's category has no goal, so it never runs.
const char* kPlanEscortOff = R"(
require("SynAICommands")
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_No_Such_Goal"
  TaskForce = { { "Lead", "Frigate = 1,1" } }
end
function Lead_Thread()
  ScriptExit()
end
)";
// AI_GALACTIC_3 §4.3 tactical HIJACK_UNIT: a MagicPlan's Produce_Force spawns through the host into the reinforcement
// pool; the TF then drops it with Reinforce.
const char* kPlanMagic = R"(
require("SynAICommands")
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Destroy_Unit"
  MagicPlan = true
  MagicPlanStealing = false
  TaskForce = { { "MagicForce", "Corvette = 1" } }
end
function MagicForce_Thread()
  BlockOnCommand(MagicForce.Produce_Force())
  local home = FindTarget(MagicForce, "One", "Friendly_Structure", 1.0)
  if home then QuickReinforce(MagicForce, home) end
  MagicForce.Set_Plan_Result(true)
  ScriptExit()
end
)";
// S7 t20 (AI_TACTICAL §7.3.2): every unit of the task force dies; the plan overrides No_Units_Remaining (no ScriptExit,
// like MoveToLocationRush's escort) and goes on with the empty task force: Project_By_Unit_Range from (0, 0, 0), Move_To
// to it (an immediately finished block), then Move_To() and Move_To(nil) (script errors, nil, no unwind). Report() is
// error() in run() (the line lands in lua_errors) and a no-op in the save / load session.
const char* kPlanEmptyTf = R"(
require("SynAICommands")
function Report(m) error(m) end
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Destroy_Unit"
  TaskForce = { { "MainForce", "Frigate | Corvette = 1,3" } }
end
function MainForce_Thread()
  MainForce.Set_As_Goal_System_Removable(false)
  if Reported then  -- the script pool keeps the VM (and its globals): one report per run
    while true do Sleep(10) end
  end
  Lost = nil
  BlockOnCommand(MainForce.Produce_Force())
  local home = FindTarget(MainForce, "One", "Friendly_Structure", 1.0)
  if home then QuickReinforce(MainForce, home) end
  MainForce.Activate_Ability("SPRINT", true)  -- the test's marker (decision "activate ability")
  while not Lost do PumpEvents() end
  Reported = true
  local p = nil
  if TestValid(Target) then p = Project_By_Unit_Range(Target, MainForce) end
  local b = MainForce.Move_To(p)
  local fin = b and b.IsFinished()
  local n1 = MainForce.Move_To()
  local n2 = MainForce.Move_To(nil)
  local d1, d2 = nil, nil  -- S7 t27: Get_Distance of the empty task force measures from (0, 0, 0), as the target's
  if TestValid(Target) then d1 = MainForce.Get_Distance(Target) d2 = Target.Get_Distance(Create_Position(0, 0, 0)) end
  local dist = d1 ~= nil and d2 ~= nil and d1 - d2 < 0.01 and d2 - d1 < 0.01 and d1 > 0
  Report(string.format("EMPTYTF player=%d count=%d p=%s b=%s fin=%s n1=%s n2=%s lost=%d dist=%s", PlayerObject.Get_ID(), MainForce.Get_Force_Count(),
    tostring(p ~= nil), tostring(b ~= nil), tostring(fin), tostring(n1), tostring(n2), Lost, tostring(dist)))
  while true do Sleep(10) end
end
function MainForce_No_Units_Remaining(tf)
  Lost = (Lost or 0) + 1
end
)";
// a1k t01 (A1_READINGS §39, variant 9): an AreaSweep-shaped plan collects the free corvettes (Collect_All_Free_Units with a
// category: never a frigate) and sets the task force's priority set; a DestroyUnit-shaped plan (one frigate) sets another
// set, attacks the target and ends, so its goal is dropped and re-proposed. Both sets last only while the unit is a member.
const char* kPlanCollect = R"(
require("SynAICommands")
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Sweep_Area"
  TaskForce = { { "SweepForce", "Corvette = 1,1" } }
end
function SweepForce_Thread()
  BlockOnCommand(SweepForce.Produce_Force())
  SweepForce.Collect_All_Free_Units("Corvette")
  for i, u in pairs(SweepForce.Get_Unit_Table()) do
    if u.Get_Type().Get_Name() ~= "SYN_CORVETTE" then error("COLLECT took " .. u.Get_Type().Get_Name()) end
  end
  SweepForce.Set_Targeting_Priorities("Syn_Sweep_Set")
  Sleep(15)
  SweepForce.Set_Plan_Result(true)
  ScriptExit()
end
)";
const char* kPlanReplan = R"(
require("SynAICommands")
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Destroy_Unit"
  TaskForce = { { "MainForce", "Frigate = 1,1" } }
end
function MainForce_Thread()
  BlockOnCommand(MainForce.Produce_Force())
  MainForce.Set_Targeting_Priorities("Syn_Destroy_Set")
  if TestValid(Target) then BlockOnCommand(MainForce.Attack_Target(Target), 10) end
  MainForce.Set_Plan_Result(true)
  ScriptExit()
end
)";
// S7 t21 (AI_TACTICAL §7.3.1): Prepare_Ambush argument errors (nothing returned, the plan stops: q6 t11), a "front" ambush whose every point is too dangerous
// (tolerance -1: finished at once with result false), then a "BACK" ambush (case-insensitive) with a large tolerance: the
// group flies to 1000 behind the target (facing +x), re-plans after 150 frames while flying, and finishes when every
// mover's movement finished (Unit_Move_Finished each) or on the target's / members' deaths.
const char* kPlanAmbush = R"(
require("SynAICommands")
function Report(m) error(m) end
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Destroy_Unit"
  MinContrastScale = 0.5  -- ref5 t05: fixture tolerance 2/3 (see kPlanDestroy)
  TaskForce = { { "MainForce", "Frigate | Corvette = 1,3" } }
end
function MainForce_Thread()
  MainForce.Set_As_Goal_System_Removable(false)
  if Reported then  -- the script pool keeps the VM (and its globals): one report per run
    while true do Sleep(10) end
  end
  Moved = 0
  BlockOnCommand(MainForce.Produce_Force())
  if not TestValid(Target) then ScriptExit() end
  local nb = MainForce.Prepare_Ambush(Target, "front", 1000, -1)
  local nopoint = nb ~= nil and nb.IsFinished() and nb.Result() == false
  local b = MainForce.Prepare_Ambush(Target, "BACK", 1000, 1.0e9)
  local imm = b ~= nil and b.IsFinished()
  BlockOnCommand(b, 90)
  Reported = true
  -- q6 t11: a binding error stops the plan at the end of this pass (no unwinding), so the errors come last, just
  -- before the report (which raises in the same pass)
  local e1 = MainForce.Prepare_Ambush(Target, "back", 1000)
  local e2 = MainForce.Prepare_Ambush(Target, "sideways", 1000, 500)
  local e3 = MainForce.Prepare_Ambush(Target, "back", -5, 500)
  local e4 = MainForce.Prepare_Ambush(MainForce, "back", 1000, 500)
  Report(string.format("AMBUSH player=%d errors=%s nopoint=%s imm=%s fin=%s res=%s moved=%d", PlayerObject.Get_ID(),
    tostring(e1 == nil and e2 == nil and e3 == nil and e4 == nil), tostring(nopoint), tostring(imm),
    tostring(b ~= nil and b.IsFinished()), tostring(b ~= nil and b.Result()), Moved or 0))
  while true do Sleep(10) end
end
function MainForce_Unit_Move_Finished(tf, unit)
  Moved = (Moved or 0) + 1
end
)";
// S7 t15 A1 (MOVEMENT §3.1.1 step 6): the task-force Activate_Ability - each unit's GameObjectWrapper.Activate_Ability
// (the corvettes have SPRINT, the frigates not: their activation fails and Unit_Ability_Finished is queued at once); the
// AbilityBlockStatus stays pending until every corvette raised "unit ability finished" (the host's signal list) or died.
const char* kPlanAbility = R"(
require("SynAICommands")
function Report(m) error(m) end
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Destroy_Unit"
  TaskForce = { { "MainForce", "Frigate = 1,1", "Corvette = 1,2" } }
end
function MainForce_Thread()
  MainForce.Set_As_Goal_System_Removable(false)
  if Reported then  -- the script pool keeps the VM (and its globals): one report per run
    while true do Sleep(10) end
  end
  BlockOnCommand(MainForce.Produce_Force())
  local home = FindTarget(MainForce, "One", "Friendly_Structure", 1.0)
  if home then QuickReinforce(MainForce, home) end
  if MainForce.Get_Force_Count() < 2 then ScriptExit() end
  Finished = 0
  local st = MainForce.Activate_Ability("SPRINT", true)
  local imm = st ~= nil and st.IsFinished()
  local queued = Finished
  BlockOnCommand(st)
  Reported = true
  Report(string.format("ABILITY player=%d count=%d imm=%s queued=%d fin=%s events=%d", PlayerObject.Get_ID(),
    MainForce.Get_Force_Count(), tostring(imm),
    queued, tostring(st ~= nil and st.IsFinished()), Finished))
  while true do Sleep(10) end
end
function MainForce_Unit_Ability_Finished(tf, unit)
  if TestValid(unit) then Finished = (Finished or 0) + 1 end  -- other plan instances get the event too
end
)";
// a1j t01 (A1_READINGS §36, variant 8, land with g_landing): the task force asks for more than the free store holds, so
// Produce_Force leaves pool entries pending; one Reinforce, then the block is polled until it finishes (the units come
// with the landing's signal 0x19, kLandingDelay frames after the order).
const char* kPlanLanding = R"(
require("SynAICommands")
function Report(m) error(m) end
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Land_Only"
  TaskForce = { { "MainForce", "Frigate | Corvette = 5,6" } }
end
function MainForce_Thread()
  if Reported then
    while true do Sleep(10) end
  end
  BlockOnCommand(MainForce.Produce_Force())
  local before = MainForce.Get_Force_Count()
  local st = MainForce.Reinforce(AITarget)
  if not st then ScriptExit() end
  local start = GetCurrentTime()
  local polls = 0
  while not st.IsFinished() do
    polls = polls + 1
    PumpEvents()
  end
  Reported = true
  Report(string.format("LANDING player=%d polls=%d waited=%.2f before=%d after=%d result=%s", PlayerObject.Get_ID(), polls,
    GetCurrentTime() - start, before, MainForce.Get_Force_Count(), tostring(st.Result())))
  MainForce.Attack_Move(AITarget)
  while true do Sleep(10) end
end
)";
// q6 t19 (A1_READINGS §33.2.2, variant 10, land): a land Attack_Move block on an object returns nil in every case - here
// the target dies while the units approach (signal 0x10: the block ends at once).
const char* kPlanAttackResult = R"(
require("SynAICommands")
function Report(m) error(m) end
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Destroy_Unit"
  TaskForce = { { "MainForce", "Frigate | Corvette = 2,3" } }
end
function MainForce_Thread()
  if Reported then
    while true do Sleep(10) end
  end
  BlockOnCommand(MainForce.Produce_Force())
  if not TestValid(Target) then ScriptExit() end
  local res = BlockOnCommand(MainForce.Attack_Move(Target), 60)
  Reported = true
  Report(string.format("AMRESULT player=%d res=%s valid=%s", PlayerObject.Get_ID(), tostring(res), tostring(TestValid(Target))))
end
)";
const char* kPlanDiversion = R"(
require("SynAICommands")
function Definitions()
  Category = "Syn_Destroy_Unit"
  TaskForce = { { "MainForce", "Frigate | Corvette = 1,3" } }
end
function MainForce_Thread()
  MainForce.Set_As_Goal_System_Removable(false)
  BlockOnCommand(MainForce.Produce_Force())
  if PlayerObject.Get_ID() ~= DivertingPlayer then ScriptExit() return end
  ship = MainForce.Get_Unit_Table()[1]
  if Normal then
    MainForce.Move_To(AITarget)
    while true do Sleep(1) end
  end
  assert(ship.Divert(AITarget.Get_Game_Object()))
  assert(ship.Is_On_Diversion())
  while true do Sleep(1) end
end
function Default_Unit_Diversion_Finished(tf, unit, ...)
  assert(tf == MainForce and unit == ship and arg.n == 0 and not unit.Is_On_Diversion())
  assert(not Named and not reported)
  reported = true
  unit.Prevent_All_Fire(true)
end
function MainForce_Special_Weapon_Online(tf, unit)
  assert((reported == true) == Land)
  unit.Prevent_Opportunity_Fire(true)
end
if Named then
  function MainForce_Unit_Diversion_Finished(tf, unit, ...)
    assert(tf == MainForce and unit == ship and arg.n == 0 and not unit.Is_On_Diversion())
    unit.Prevent_All_Fire(true)
    ScriptExit()
  end
end
)";

// The original target is an enemy station. Only MainForce has an order, against a different unit.
const char* kPlanTargetEvents = R"(
require("SynAICommands")
function Definitions()
  Category = "Syn_Destroy_Unit"
  TaskForce = { { "MainForce", "Frigate | Corvette = 1,3" }, { "GuardForce", "TaskForceRequired" } }
end
function MainForce_Thread()
  MainForce.Set_As_Goal_System_Removable(false)
  BlockOnCommand(MainForce.Produce_Force())
  if Guarding then
    local home = FindTarget(MainForce, "One", "Friendly_Structure", 1.0)
    if not home or PlayerObject.Get_ID() == 1 then ScriptExit() return end
    Movement = MainForce.Guard_Target(home)
  else
    local unit = FindTarget(MainForce, "One", "Enemy_Unit", 1.0)
    assert(unit and unit ~= Target)
    Movement = MainForce.Attack_Move(unit)
  end
  local result = BlockOnCommand(Movement)
  error("move result " .. tostring(result))
end
function GuardForce_Thread()
  while true do Sleep(10) end
end
function MainForce_Original_Target_Destroyed(tf, ...)
  assert(tf == MainForce and arg.n == 0)
  error("original main")
end
function Default_Original_Target_Destroyed(tf, ...)
  assert(tf == GuardForce and arg.n == 0)
  ScriptExit()
  error("original guard")
end
function MainForce_Original_Target_Owner_Changed(tf, before, after)
  assert(tf == MainForce and before ~= after)
  error("owner changed")
end
function MainForce_Current_Target_Destroyed(tf, ...)
  assert(tf == MainForce and arg.n == 0 and TestValid(Target))
  assert(Movement.IsFinished())
  if Guarding then assert(Movement.Result() == nil) else assert(Movement.Result() == true) end
  error("current main")
end
function Default_Current_Target_Destroyed(tf, ...)
  assert(tf == GuardForce and arg.n == 0 and TestValid(Target))
  ScriptExit()
  error("current guard")
end
)";
// aitac t07 (L1_S4_REMAINING §2.3.1, variant 12): the task force explores its target's area.
const char* kPlanExplore = R"(
require("SynAICommands")
function Report(m) error(m) end
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Destroy_Unit"
  TaskForce = { { "MainForce", "Frigate | Corvette = 2,3" } }
end
function MainForce_Thread()
  if Reported then
    while true do Sleep(10) end
  end
  BlockOnCommand(MainForce.Produce_Force())
  if not TestValid(Target) then ScriptExit() end
  local res = BlockOnCommand(MainForce.Explore_Area(Target), 10)
  Reported = true
  Report(string.format("EXRESULT player=%d res=%s", PlayerObject.Get_ID(), tostring(res)))
end
)";
// #1403 (variant 14): EvaluateTypeList on the goal's enemy unit target, through the tactical perception
// (Target.Location.EnemyUnitsBitfield per entry).
const char* kPlanTypeList = R"(
require("SynAICommands")
function Report(m) error(m) end
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Destroy_Unit"
  TaskForce = { { "MainForce", "Frigate | Corvette = 1,3" } }
end
function MainForce_Thread()
  if Reported then
    while true do Sleep(10) end
  end
  if not TestValid(Target) then ScriptExit() end
  local wl = WeightedTypeList.Create()
  wl.Parse({"Syn_Frigate", "Syn_Corvette", "Infantry"}, {1, 1, 1})
  local r = EvaluateTypeList(PlayerObject, AITarget, wl)
  Reported = true
  if not r then Report("ETLRESULT nil") end
  Report(string.format("ETLRESULT type=%s frigate=%s corvette=%s infantry=%s", Target.Get_Type().Get_Name(),
    tostring(r[1]), tostring(r[2]), tostring(r[3])))
end
)";
// ref5 t07 (variant 13, space): the in-frame trap of a frame snapshot. The task force wants four corvettes: the free store
// gives two, Produce_Force leaves two pool entries pending; the population cap leaves room for ONE more corvette. The plan
// polls its space Reinforce block twice in the same Lua run (two polls in one AI frame, AI_TACTICAL §7.4: one unit per
// poll). The first poll drops a corvette (the mock spawns it at once, used + 1); the second must see the new population and
// place nothing. A facts object captured once per frame would still see the old population and drop the second one.
const char* kPlanSameFrame = R"(
require("SynAICommands")
function Report(m) error(m) end
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Destroy_Unit"
  MinContrastScale = 0.5
  TaskForce = { { "MainForce", "Corvette = 4,4" } }
end
function MainForce_Thread()
  MainForce.Set_As_Goal_System_Removable(false)
  if Reported then
    while true do Sleep(10) end
  end
  BlockOnCommand(MainForce.Produce_Force())
  local home = FindTarget(MainForce, "One", "Friendly_Structure", 1.0)
  if not home then ScriptExit() end
  local before = MainForce.Get_Force_Count()
  local st = MainForce.Reinforce(home)
  if not st then ScriptExit() end
  local t0 = GetCurrentTime()
  local a = st.IsFinished()
  local one = MainForce.Get_Force_Count()
  local b = st.IsFinished()
  Reported = true
  Report(string.format("SAMEFRAME player=%d before=%d one=%d two=%d same=%s fin=%s", PlayerObject.Get_ID(), before, one,
    MainForce.Get_Force_Count(), tostring(GetCurrentTime() == t0), tostring(a or b)))
  while true do Sleep(10) end
end
)";
// mcx6 t06 (legacy docs/re/LUA_API.md "Task force: Enable_Attack_Positioning", variant 11, land): the land task force sets the UnitAI
// attack-positioning flag on its members, then attack-moves on the target; Release_Reinforcements on the accepted plan.
const char* kPlanAttackPos = R"(
require("SynAICommands")
function Report(m) error(m) end
ScriptPoolCount = 1
function Definitions()
  Category = "Syn_Destroy_Unit"
  TaskForce = { { "MainForce", "Frigate | Corvette = 2,3" } }
end
function MainForce_Thread()
  if Reported then
    while true do Sleep(10) end
  end
  MainForce.Release_Reinforcements()
  BlockOnCommand(MainForce.Produce_Force())
  if not TestValid(Target) then ScriptExit() end
  local on = MainForce.Enable_Attack_Positioning(true)
  local res = BlockOnCommand(MainForce.Attack_Move(Target), 90)
  Reported = true
  Report(string.format("ATTACKPOS player=%d on=%s", PlayerObject.Get_ID(), tostring(on)))
end
)";
const char* kFreeStore = R"(
require("SynBase")
function Base_Definitions()
  ServiceRate = 5
  UnitServiceRate = 2
  Added = 0
  Serviced = 0
end
function main()
  while true do
    FreeStoreService()
    PumpEvents()
  end
end
function FreeStoreService()
  enemy_location = FindTarget.Reachable_Target(PlayerObject, "Current_Enemy_Location", "Tactical_Location", "Any_Threat", 0.5)
  enemy_unit = FindTarget.Reachable_Target(PlayerObject, "Syn_Destroy_Desire", "Enemy_Unit", "Any", 0.5)
end
function On_Unit_Added(object)
  Added = Added + 1
end
function On_Unit_Service(object)
  if not TestValid(object) then return end
  Serviced = Serviced + 1
  if object.Has_Active_Orders() then return end
  if enemy_unit then
    local o = enemy_unit.Get_Game_Object()
    if TestValid(o) then object.Attack_Move(o) end
  end
end
)";

// ---------------------------------------------------------------- mock battle host

enum SynType : int32_t { tFrigate = 0, tCorvette = 1, tStation = 2, tPad = 3, tTurret = 4, tTypes };

struct MockUnit {
    int32_t id = -1;
    objects::ObjectHandle h;
    int32_t owner = -1;
    int32_t type = 0;
    Vec3f pos, goal;
    bool has_goal = false;
    int32_t ordered = -1;  // ordered attack target
    int32_t target = -1;   // current target
    float hp = 0.0f, max_hp = 1.0f;
    int32_t reprojection_stamp = 0;  // UnitAI data pack +0x20, drawn at creation (A1_READINGS §14)
    int32_t attack_position_stamp = 0;  // +0x34, the second draw of the same pack
    int32_t goal_object = -1;           // the formation attack target (Attack, AttackMove on an object)
};

// run the same plans as a land battle (Land store and mode; the SpaceMode plans copied to LandMode; the objects
// have the land evaluator) and, variant 6, a Move_To(Target, 5000) before the ambushes (test_prepare_ambush_land).
bool g_station_outside_grid = false;  // the stations carry PerceptionObject::no_owner_list
bool g_land = false;
bool g_explore_fog = false;  // the mock fogs every point (test_explore_area)
// land landings in the mock (g_land runs): 0 off (Reinforce spawns at once), 1 a Reinforce unloads its unit
// kLandingDelay frames later with a signal 0x19 record, 2 the landing dies before its unit is out (a record without units).
int g_landing = 0;
// q6 (AI_GALACTIC_TOKENS 9.3): Syn_Space carries a <Budget> block (Defensive 3, Tactical_Targeted = Game.Age, Map_Control =
// the Defensive BudgetAllocation, Tactical_Untargeted -2) and a Tactical_Budget_Allowance-only Hero entry.
bool g_budget = false;
constexpr uint32_t kLandingDelay = 60;
float g_pop_cap = 6.0f;  // MockHost::population_cap
// ref5 t07 (test_facts_same_frame): the population cap leaves room for one corvette per AI frame (the population at the
// frame's start + 1); the mock's facts are captured once per AI frame and read from that capture during the update.
bool g_room_for_one = false;
bool g_frame_snapshot = false;
// b0147 (test_pad_escrow): the mock's pad check passes and its TacticalBuild starts the build (the Empire pad), so Build_All
// reaches the TF Build match; off: every pad check refuses (the golden runs).
bool g_pad_ok = false;

class MockHost final : public TacticalAiHost {
public:
    MockHost(objects::ObjectStore& s, GameRandom& rng) : store_(s), rng_(&rng) {
        const char* names[] = {"Syn_Frigate", "Syn_Corvette", "Syn_Station", "Syn_Pad", "UC_Syn_Turret"};
        const float power[] = {1000.0f, 400.0f, 2000.0f, 0.0f, 0.0f};
        const char* cats[] = {"Frigate", "Corvette", "Structure", "Structure", "Structure"};
        types_.resize(tTypes);
        for (int i = 0; i < tTypes; ++i) {
            types_[static_cast<size_t>(i)].name = names[i];
            types_[static_cast<size_t>(i)].combat_power = power[i];
            types_[static_cast<size_t>(i)].category = category(cats[i]);
            types_[static_cast<size_t>(i)].under_construction = i == tTurret;  // A2 tactical: a pad structure
            types_[static_cast<size_t>(i)].tactical_cost = i == tTurret ? 150.0f : 0.0f;
        }
        // Build_Time_Seconds (+0x890) as powers of two, so a goal's nominal time (64 a + 8 b + c) is exact.
        types_[tFrigate].build_time_seconds = 64;
        types_[tCorvette].build_time_seconds = 8;
        types_[tTurret].build_time_seconds = 1;
        contrast_ = make_contrast();
        wire_facts();
    }
    // the mock's answers as BattleFacts rules (read live; a test may capture them and read the snapshot)
    void wire_facts() {
        using Key2 = std::pair<int32_t, int32_t>;
        facts_.pool.set_rule([this](const int32_t& p) { return pool_[p]; });
        facts_.reinforce_ok.set_rule([](const int32_t&) { return true; });
        facts_.pop_cap.set_rule([this](const int32_t& p) { return g_room_for_one ? frame_used_[p & 1] + 1.0f : g_pop_cap; });
        facts_.pop_used.set_rule([this](const int32_t& p) { return population_used(p); });
        facts_.damage_live = &dt_;
        facts_.contrast_table = &contrast_;
        facts_.pad_check.live = [](int32_t, int32_t, int32_t) { return g_pad_ok ? PadCheck::Ok : PadCheck::Blocked; };
        facts_.pads.live = [this](int32_t p) { return build_pads(p); };
        facts_.can_build.set_rule([this](const Key2& k) { return can_build_now(k.first, k.second); });
        facts_.builders.set_rule([this](const Key2& k) { return tactical_builders(k.first, k.second); });
        // refixf t06 (AI_TACTICAL §7.4): with ring_test the space drop test refuses every point with |x| > 3200 (the strips
        // behind both stations), so a reinforcement at a station needs the ring search; entry facing 0 -> first direction -x.
        facts_.drop_frame.set_rule([this](const int32_t&) -> std::optional<SpaceDropFrame> {
            if (!ring_test) return std::nullopt;
            SpaceDropFrame f;
            f.has_box = true;
            f.min_x = f.min_y = -4000.0f;
            f.max_x = f.max_y = 4000.0f;
            return f;
        });
        facts_.space_drop.live = [this](int32_t, int32_t, Vec3f p, float, float sweep) {
            ++drop_tests;
            if (ring_test && sweep != 200.0f) return false;  // the GameConstants default reaches the host
            return !ring_test || (p.x >= -3200.0f && p.x <= 3200.0f);
        };
        // movement-locked ids. The Reinforce's landing has not unloaded yet.
        facts_.locked.set_rule([this](const int32_t& id) { return std::find(locked.begin(), locked.end(), id) != locked.end(); });
        facts_.in_flight.set_rule([this](const Key2& k) {
            return std::any_of(landings_.begin(), landings_.end(), [&](const MockLanding& l) { return l.player == k.first && l.key == k.second; });
        });
        facts_.base_alive.live = [this](int32_t) { return base_alive; };  // skm1 t03
    }
    objects::ObjectHandle team_member(objects::ObjectHandle team) {
        return store_.create({.type = store_.type(team), .owner = store_.owner(team), .container = team});
    }

    BattleFacts& facts() override { return facts_; }
    BattleFacts facts_;
    float frame_used_[2] = {0.0f, 0.0f};  // g_room_for_one: the population at the start of the AI frame
    void begin_ai_frame() {
        frame_used_[0] = population_used(0);
        frame_used_[1] = population_used(1);
    }
    // g_frame_snapshot: the table families captured for both players now, read from the capture until set_snapshot(false)
    // (the queries keep their live answers: the mock's are fixed rules).
    void capture_facts() {
        const std::vector<int32_t> players = {0, 1};
        facts_.pool.capture(players);
        facts_.reinforce_ok.capture(players);
        facts_.pop_cap.capture(players);
        facts_.pop_used.capture(players);
        facts_.drop_frame.capture(players);
        facts_.space_drop.snapshot = facts_.space_drop.live;
        facts_.base_alive.snapshot = facts_.base_alive.live;
        facts_.pads.snapshot = facts_.pads.live;
        facts_.pad_check.snapshot = facts_.pad_check.live;
        facts_.captured();
        facts_.set_snapshot(true);
    }
    static uint64_t category(const char* n) {
        // GameObjectCategoryType bits as the default perception table resolves them.
        TacticalPerception p;
        return p.config().category_mask(n);
    }
    static galactic::ContrastTable make_contrast() {
        galactic::ContrastTable t;
        galactic::ContrastRow r;
        r.enemy = "Corvette";
        r.enemy_mask = category("Corvette");
        r.friendly.push_back({"Frigate", category("Frigate"), 1.5f});
        t.rows.push_back(r);
        return t;
    }
    int32_t spawn(int32_t owner, int32_t type, float x, float y) {
        objects::SpawnParams sp;
        sp.type = static_cast<objects::TypeIndex>(type);
        sp.owner = owner;
        sp.position = {x, y, 0.0f};
        const objects::ObjectHandle h = store_.create(sp);
        if (type <= tCorvette) store_.add_behavior(h, objects::beh::Locomotor);
        MockUnit u;
        u.id = store_.id(h);
        u.h = h;
        u.owner = owner;
        u.type = type;
        u.pos = {x, y, 0.0f};
        u.max_hp = u.hp = type == tFrigate ? 900.0f : type == tCorvette ? 400.0f : type == tStation ? 4000.0f : 1.0e9f;
        // the UnitAI data pack's two synced draws at creation, like the battle host (battle_ai.cpp).
        if (type != tPad) {
            const UnitAiStamps s = draw_unit_ai_stamps(rng_->synced(), build_frame_);
            u.reprojection_stamp = s.reprojection_check;
            u.attack_position_stamp = s.second;  // mcx6 t06
        }
        units_.push_back(u);
        if (type != tPad) dt_.enable(u.id, u.max_hp, 0.0f);
        return u.id;
    }
    void set_station_contrast(float power) {
        types_[tStation].combat_power = power;
        contrast_.rows.front().enemy = "Structure";
        contrast_.rows.front().enemy_mask = category("Structure");
    }

    int32_t spawn_skirmish() {
        const int32_t station = spawn(0, tStation, -3500.0f, 0.0f);
        test::deploy_units(*this, 0, {{tFrigate, -3000.0f, -200.0f}, {tCorvette, -3000.0f, 200.0f}, {tCorvette, -2900.0f, 0.0f}});
        test::deploy_units(*this, 1, {{tStation, 3500.0f, 0.0f}, {tFrigate, 3000.0f, 0.0f},
                                      {tFrigate, 3000.0f, 300.0f}, {tCorvette, 2900.0f, -300.0f}});
        pad_ = spawn(0, tPad, 0.0f, 2500.0f);  // Empire pad (Friendly_Build_Pad of Syn_Build)
        return station;
    }

    void add_skirmish_pools() {
        add_pool(0, 1001, tCorvette, 1.0f);
        add_pool(0, 1002, tFrigate, 2.0f);
        add_pool(0, 1003, tCorvette, 1.0f);
        add_pool(0, 1004, tCorvette, 1.0f);  // A2 tactical: enough pool units for the escort plan too
        add_pool(0, 1005, tFrigate, 2.0f);
        add_pool(1, 2001, tCorvette, 1.0f);
        add_pool(1, 2002, tFrigate, 2.0f);
    }

    void add_pool(int32_t player, int32_t key, int32_t type, float pop) { pool_[player].push_back({key, type, pop, 1}); }
    void enable_production(int32_t builder) {  // variant 2: player 0 buys corvettes at `builder`
        produce_ = true;
        builder_ = builder;
        types_[tCorvette].tactical_cost = 100.0f;
    }
    bool can_build_now(int32_t player, int32_t type) const { return produce_ && player == 0 && type == tCorvette; }
    std::vector<int32_t> tactical_builders(int32_t player, int32_t type) const {
        if (!can_build_now(player, type)) return {};
        return {pad_, builder_};  // the pad does not build corvettes: the host refuses it, the station accepts
    }
    MockUnit* unit(int32_t id) {
        for (MockUnit& u : units_)
            if (u.id == id) return &u;
        return nullptr;
    }
    static float range_of(int32_t t) { return t == tFrigate ? 1000.0f : t == tCorvette ? 600.0f : t == tStation ? 1200.0f : 0.0f; }
    static float speed_of(int32_t t) { return t == tFrigate ? 15.0f : t == tCorvette ? 25.0f : 0.0f; }

    // One battle frame: movement, targeting (ordered, else nearest enemy in range, ties lowest id), damage, deaths.
    void tick(uint32_t frame) {
        build_frame_ = frame;
        for (size_t i = 0; i < builds_.size();) {
            if (builds_[i] > frame) {
                ++i;
                continue;
            }
            builds_.erase(builds_.begin() + static_cast<std::ptrdiff_t>(i));
            produced_.push_back({0, tCorvette});
            ++built;
        }
        for (size_t i = 0; i < landings_.size();) {  // the landings that finish their unload this frame
            const MockLanding l = landings_[i];
            if (l.due > frame) {
                ++i;
                continue;
            }
            landings_.erase(landings_.begin() + static_cast<std::ptrdiff_t>(i));
            ReinforcementsUnloaded rec;
            rec.player = l.player;
            rec.key = l.key;
            if (g_landing == 1) rec.units.push_back(spawn(l.player, l.type, l.x, l.y));
            unloaded_.push_back(std::move(rec));
        }
        for (MockUnit& u : units_) {
            if (!u.has_goal) continue;
            const float dx = u.goal.x - u.pos.x, dy = u.goal.y - u.pos.y;
            const float d = std::sqrt(dx * dx + dy * dy), s = speed_of(u.type);
            if (d <= s) {
                u.pos = u.goal;
                u.has_goal = false;
            } else {
                u.pos.x += dx / d * s;
                u.pos.y += dy / d * s;
            }
            store_.set_position(u.h, {u.pos.x, u.pos.y, 0.0f});
        }
        for (MockUnit& u : units_) {
            u.target = -1;
            if (u.type == tPad || range_of(u.type) <= 0.0f) continue;
            const MockUnit* o = u.ordered >= 0 ? unit(u.ordered) : nullptr;
            if (o && dist(u, *o) <= range_of(u.type)) {
                u.target = o->id;
                continue;
            }
            if (u.ordered >= 0 && !o) u.ordered = -1;
            float best = 0.0f;
            for (const MockUnit& e : units_) {
                if (e.owner == u.owner || e.owner < 0 || e.type == tPad) continue;
                const float d = dist(u, e);
                if (d <= range_of(u.type) && (u.target < 0 || d < best)) {
                    u.target = e.id;
                    best = d;
                }
            }
        }
        for (const MockUnit& u : units_)
            if (u.target >= 0)
                if (MockUnit* t = unit(u.target)) {
                    const float dmg = types_[static_cast<size_t>(u.type)].combat_power / 200.0f;
                    t->hp -= dmg;
                    dt_.record(t->id, u.id, dmg);
                }
        for (size_t i = 0; i < units_.size();) {
            if (units_[i].hp > 0.0f) {
                ++i;
                continue;
            }
            ++deaths_[units_[i].owner];
            dt_.disable(units_[i].id);
            store_.destroy(units_[i].h);
            units_.erase(units_.begin() + static_cast<std::ptrdiff_t>(i));
        }
        if (frame % 30 == 0) dt_.service_all(0.05f);
        store_.flush();
    }
    static float dist(const MockUnit& a, const MockUnit& b) {
        const float dx = a.pos.x - b.pos.x, dy = a.pos.y - b.pos.y;
        return std::sqrt(dx * dx + dy * dy);
    }

    // ---- TacticalAiHost ----
    void fill(PerceptionWorld& w, std::vector<TacticalAiObject>& f) override {
        if (g_explore_fog && !w.point_fogged) w.point_fogged = [](int32_t, float, float) { return true; };  // aitac t07
        if (w.types.empty()) {
            w.mode = g_land ? TacticalMode::Land : TacticalMode::Space;
            w.map = {-4000.0f, -4000.0f, 4000.0f, 4000.0f};
            w.types = types_;
            w.players.resize(2);
            w.players[0].id = 0;
            w.players[0].faction = "Empire";
            w.players[1].id = 1;
            w.players[1].faction = "Rebel";
            w.players[1].attacker = true;
            w.relation = {0, 1, 1, 0};
        }
        // A2 tactical: TacticalBuild affordability; b0147: the mock's accounts (1000 each at the start), which the AI's
        // escrow charges and refunds move (add_credits).
        w.players[0].credits = account[0];
        w.players[1].credits = account[1];
        w.objects.clear();
        f.clear();
        for (const MockUnit& u : units_) {
            PerceptionObject o;
            o.id = u.id;
            o.owner = u.owner;
            o.type = u.type;
            o.has_unit_ai = u.type != tPad;
            o.no_owner_list = g_station_outside_grid && u.type == tStation;  // skai t22
            o.mobile = u.type <= tCorvette;
            o.speed = u.has_goal ? speed_of(u.type) * 30.0f : 0.0f;
            o.position = u.pos;
            o.transform[3] = u.pos.x;
            o.transform[7] = u.pos.y;
            o.radius = 40.0f;
            o.health = u.hp / u.max_hp;
            o.combat_power = types_[static_cast<size_t>(u.type)].combat_power;
            o.max_attack_range = range_of(u.type);
            o.has_damage_tracking = u.type != tPad;
            o.is_build_pad = u.type == tPad;
            w.objects.push_back(o);
            TacticalAiObject a;
            a.handle = u.h;
            a.target.id = u.id;
            a.target.rep_has_space_evaluator = a.target.own_has_space_evaluator = true;
            a.target.rep_has_land_evaluator = g_land;  // S7 t33
            a.applies.has_locomotor = o.mobile;
            a.applies.has_build_objects = u.type == tPad;
            if (g_landing > 0 && u.type == tStation) a.applies.reinforcement_enabling_radius = 400.0f;  // land drop points
            a.free_store.has_locomotor = o.mobile;
            a.free_store.is_starship_combatant = o.mobile;
            a.moving = u.has_goal;
            a.attack_target = u.target;
            a.damage_tracking = u.type != tPad;
            a.reprojection_stamp = u.reprojection_stamp;
            a.attack_position_stamp = u.attack_position_stamp;  // mcx6 t06
            if (const MockUnit* g = u.goal_object >= 0 ? unit(u.goal_object) : nullptr) {
                a.formation_target = g->id;
                a.formation_target_point = g->pos;
                a.formation_target_extent = 40.0f;
            }
            f.push_back(a);
        }
        w.players[0].pop_used = static_cast<int32_t>(population_used(0));
        w.players[1].pop_used = static_cast<int32_t>(population_used(1));
    }
    commands::RejectReason execute(uint8_t player, const commands::EventData& ev) override {
        if (record_commands) commands_this_tick.push_back(ev);
        using R = commands::RejectReason;
        using T = commands::EventType;
        auto own = [&](uint32_t id) -> MockUnit* {
            MockUnit* u = unit(static_cast<int32_t>(id));
            return (u && u->owner == player) ? u : nullptr;
        };
        std::string line = "p" + std::to_string(player) + " " + std::string(ev.def().name);
        R r = R::None;
        switch (ev.type()) {
            case T::MoveToPositionFacing: {
                uint32_t n = 0;
                for (const uint32_t id : ev.ids("units"))
                    if (MockUnit* u = own(id); u && speed_of(u->type) > 0.0f) {
                        u->goal = {ev.f("x"), ev.f("y"), 0.0f};
                        u->has_goal = true;
                        u->ordered = -1;
                        u->goal_object = -1;  // a position block
                        ++n;
                    }
                r = n ? R::None : R::InvalidUnit;
                break;
            }
            case T::Attack: {
                MockUnit* t = unit(static_cast<int32_t>(ev.u("target")));
                if (!t || t->owner == player) {
                    r = R::InvalidTarget;
                    break;
                }
                uint32_t n = 0;
                for (const uint32_t id : ev.ids("attackers"))
                    if (MockUnit* u = own(id)) {
                        u->ordered = t->id;
                        u->goal_object = t->id;  // mcx6 t06
                        u->goal = t->pos;
                        u->has_goal = speed_of(u->type) > 0.0f;
                        ++n;
                    }
                line += " ref2 " + std::to_string(ev.u("ref2"));
                r = n ? R::None : R::InvalidUnit;
                break;
            }
            case T::PortExtension: {
                const auto b = ev.bytes_view("data");
                if (b.size() < 24) {
                    r = R::Malformed;
                    break;
                }
                auto u32 = [&b](size_t o) {
                    return static_cast<uint32_t>(b[o]) | (static_cast<uint32_t>(b[o + 1]) << 8) | (static_cast<uint32_t>(b[o + 2]) << 16) |
                           (static_cast<uint32_t>(b[o + 3]) << 24);
                };
                // a task-force group order lists its further units after the 24-byte block (tactical_ai.hpp).
                std::vector<MockUnit*> movers;
                for (size_t o = 0; o + 4 <= b.size(); o = o == 0 ? 24 : o + 4)
                    if (MockUnit* u = own(u32(o)); u && speed_of(u->type) > 0.0f) movers.push_back(u);
                if (movers.empty()) {
                    r = R::InvalidUnit;
                    break;
                }
                const uint32_t tid = u32(4);
                const MockUnit* t = tid != 0x3FFFFFu ? unit(static_cast<int32_t>(tid)) : nullptr;
                for (MockUnit* u : movers) {
                    u->goal = t ? t->pos : Vec3f{std::bit_cast<float>(u32(8)), std::bit_cast<float>(u32(12)), 0.0f};
                    u->has_goal = true;
                    u->goal_object = t && ev.u("subtype") - 0x4C00u == 2u ? t->id : -1;  // attack-move
                }
                line += " sub " + std::to_string(ev.u("subtype") - 0x4C00u) + " units " + std::to_string(movers.size());
                break;
            }
            case T::Reinforce: {
                auto& pool = pool_[player];
                const auto it = std::find_if(pool.begin(), pool.end(), [&](const TacticalReinforcement& e) {
                    return static_cast<uint32_t>(e.key) == ev.u("unit");
                });
                if (it == pool.end()) {
                    r = R::InvalidUnit;
                    break;
                }
                line += " key " + std::to_string(it->key);
                if (ring_test) line += " at " + std::to_string(static_cast<int>(ev.f("x"))) + "," + std::to_string(static_cast<int>(ev.f("y")));
                if (g_landing > 0) landings_.push_back({player, it->key, it->type, ev.f("x"), ev.f("y"), build_frame_ + kLandingDelay});
                else spawn(player, it->type, ev.f("x"), ev.f("y"));
                pool.erase(it);
                break;
            }
            case T::Retreat: retreat_[player] = true; break;
            case T::TacticalBuild:  // b0147 (g_pad_ok): the build starts; the mock never fills the pad
                line += " type " + std::to_string(ev.u("type_index")) + " on " + std::to_string(ev.u("pad"));
                r = g_pad_ok ? R::None : R::NotAllowed;
                break;
            case T::Production: {
                const int32_t at = static_cast<int32_t>(ev.u("location"));
                line += " type " + std::to_string(ev.u("type_index")) + " at " + std::to_string(at);
                if (!produce_ || at != builder_ || ev.u("type_index") != static_cast<uint32_t>(tCorvette) || !own(static_cast<uint32_t>(at))) {
                    r = R::NotAllowed;
                    break;
                }
                builds_.push_back(build_frame_ + 30);
                // An unrelated corvette appears before the build completes. It must not complete the order.
                if (const MockUnit* b = unit(builder_)) spawn(0, tCorvette, b->pos.x + 100.0f, b->pos.y);
                break;
            }
            default: r = R::Unhandled; break;
        }
        executed.push_back(line + (r == R::None ? "" : " REJECTED"));
        return r;
    }
    float population_used(int32_t player) const {
        float n = 0.0f;
        for (const MockUnit& u : units_)
            if (u.owner == player) n += u.type == tFrigate ? 2.0f : u.type == tCorvette ? 1.0f : 0.0f;
        return n;
    }
    void frame_events(uint32_t kinds, FrameEvents& out) override {
        if (kinds & FrameEvents::kOpportunity) out.opportunity = opportunity_targets();
        if (kinds & FrameEvents::kAttackStates) out.attack_states.clear();
        if (kinds & FrameEvents::kWeaponsOnline) out.weapons_online = weapons_online;
        if (kinds & FrameEvents::kDamaged) out.damaged = unit_damaged_signals();
        if (kinds & FrameEvents::kAbilityFinished) out.ability_finished = ability_finished();
        if (kinds & FrameEvents::kUnloaded) out.unloaded = reinforcements_unloaded();
        if (kinds & FrameEvents::kProduced) {
            out.produced.clear();
            out.produced.swap(produced_);
        }
    }
    int pad_asks = 0;
    bool reask = false;  // every answer comes with a new version: the AI holds none
    bool release_moves_pad = false, pad_closed = false;  // a released unit closes or opens the pad, a write without an order
    std::vector<TacticalPad> build_pads(int32_t player) {
        ++pad_asks;
        if (reask) facts_.wrote();
        if (player != 0) return {};  // the Empire's pad
        TacticalPad p;
        p.id = pad_;
        if (const MockUnit* u = unit(pad_)) p.position = u->pos;
        if (!pad_closed) p.accepts = {tTurret};
        return {p};
    }
    // STRATEGIC_GAPS §5.3 variant: every 30 frames each Empire corvette reports a laser (5) and a torpedo (7)
    // acquisition of the nearest Rebel unit.
    std::vector<OpportunityTargetEvent> opportunity_targets() {
        std::vector<OpportunityTargetEvent> out;
        if (!emit_opportunity || ++opp_frame % 30 != 0) return out;
        for (const MockUnit& u : units_) {
            if (u.owner != 0 || u.type != tCorvette) continue;
            const MockUnit* best = nullptr;
            for (const MockUnit& e : units_)
                if (e.owner == 1 && e.type != tPad && (!best || dist(u, e) < dist(u, *best))) best = &e;
            if (!best) continue;
            out.push_back({u.id, best->id, 5});
            out.push_back({u.id, best->id, 7});
        }
        return out;
    }
    // skai t15 variant: every 30 frames each Empire corvette reports two deliberate hits from the nearest Rebel unit (the
    // second one is dropped while the first is still queued for its task force).
    std::vector<UnitDamagedSignal> unit_damaged_signals() {
        std::vector<UnitDamagedSignal> out;
        if (!emit_opportunity || ++dmg_frame % 30 != 0) return out;
        for (const MockUnit& u : units_) {
            if (u.owner != 0 || u.type != tCorvette) continue;
            const MockUnit* best = nullptr;
            for (const MockUnit& e : units_)
                if (e.owner == 1 && e.type != tPad && (!best || dist(u, e) < dist(u, *best))) best = &e;
            if (!best) continue;
            out.push_back({u.id, best->id, true});
            out.push_back({u.id, best->id, true});
        }
        return out;
    }
    // AI_GALACTIC_3 §4.3 tactical HIJACK: the "parent galactic mode" spawns into the pool (keys from 5001).
    TacticalReinforcement hijack_unit(int32_t player, int32_t type, bool steal) override {
        hijacks.push_back("p" + std::to_string(player) + " type " + std::to_string(type) + (steal ? " steal" : ""));
        if (!allow_hijack) return {};
        const int32_t key = 5001 + static_cast<int32_t>(hijacks.size());
        add_pool(player, key, type, 1.0f);
        return pool_[player].back();
    }
    // A1_READINGS §28.8: Active_By_Default re-apply requests (script lock's order done / task-force release), in call order.
    void unit_released(int32_t player, int32_t object_id, UnitRelease path) override {
        released.emplace_back(player, object_id, static_cast<int32_t>(path));
        calls.emplace_back(build_frame_, object_id, 1 + static_cast<int32_t>(path));
        if (release_moves_pad) {
            pad_closed = !pad_closed;
            facts_.wrote();
        }
    }
    // a1k t01 (A1_READINGS §39.2): task-force leaves (0x5ff610), in call order with unit_released in `calls`.
    void unit_left_task_force(int32_t object_id) override { calls.emplace_back(build_frame_, object_id, 0); }
    // b0147: the escrow's credit moves, in call order (frame, player, amount); the account clamps at 0 like Add_Credits.
    void add_credits(int32_t player, float amount) override {
        credit_log.emplace_back(build_frame_, player, amount);
        if (player >= 0 && player < 2) account[player] = std::max(0.0f, account[player] + amount);
    }
    float account[2] = {1000.0f, 1000.0f};
    std::vector<std::tuple<uint32_t, int32_t, float>> credit_log;
    // S7 t15 A1: signal 0x29 ids queued by the test for the next AI frame.
    std::vector<int32_t> ability_finished() {
        std::vector<int32_t> out = std::move(ability_signals);
        ability_signals.clear();
        return out;
    }
    // the signal 0x19 records of this frame's tick.
    std::vector<ReinforcementsUnloaded> reinforcements_unloaded() {
        std::vector<ReinforcementsUnloaded> out = std::move(unloaded_);
        unloaded_.clear();
        return out;
    }
    struct MockLanding {
        int32_t player = -1, key = -1, type = -1;
        float x = 0.0f, y = 0.0f;
        uint32_t due = 0;
    };
    std::vector<MockLanding> landings_;
    std::vector<ReinforcementsUnloaded> unloaded_;
    std::vector<int32_t> ability_signals, locked;
    void kill_mobile(int32_t owner) {  // every mobile unit of `owner` dies at the next tick
        for (MockUnit& u : units_)
            if (u.owner == owner && u.type <= tCorvette) u.hp = 0.0f;
    }
    void capture(MockUnit& u, int32_t owner) {
        CHECK(store_.set_owner(u.h, owner));
        u.owner = owner;
    }
    void kill_id(int32_t id) {  // one unit dies at the next tick
        for (MockUnit& u : units_)
            if (u.id == id) u.hp = 0.0f;
    }
    void kill_type(int32_t owner, int32_t type) {  // every unit of `owner` and `type` dies at the next tick
        for (MockUnit& u : units_)
            if (u.owner == owner && u.type == type) u.hp = 0.0f;
    }
    // N1 save / load test support: the host's own battle state as a save restores it (units keep their handles: the
    // ObjectStore comes back with identical handle values); the damage-tracking store goes through its save format.
    bool copy_state_from(const MockHost& o) {
        ByteWriter w;
        o.dt_.write(w);
        ByteReader r(w.bytes());
        if (!dt_.read(r) || !r.done()) return false;
        units_ = o.units_;
        executed = o.executed;
        deaths_ = o.deaths_;
        retreat_[0] = o.retreat_[0];
        retreat_[1] = o.retreat_[1];
        pad_ = o.pad_;
        emit_opportunity = o.emit_opportunity;
        allow_hijack = o.allow_hijack;
        ring_test = o.ring_test;
        drop_tests = o.drop_tests;
        ability_signals = o.ability_signals;
        locked = o.locked;
        built = o.built;
        opp_frame = o.opp_frame;
        dmg_frame = o.dmg_frame;
        hijacks = o.hijacks;
        released = o.released;
        calls = o.calls;
        types_ = o.types_;
        pool_ = o.pool_;
        produce_ = o.produce_;
        builder_ = o.builder_;
        build_frame_ = o.build_frame_;
        builds_ = o.builds_;
        produced_ = o.produced_;
        landings_ = o.landings_;
        unloaded_ = o.unloaded_;
        account[0] = o.account[0];  // b0147
        account[1] = o.account[1];
        credit_log = o.credit_log;
        return true;
    }
    const DamageTrackingStore& damage_store() const { return dt_; }
    bool emit_opportunity = false, allow_hijack = false;
    bool ring_test = false;   // refixf t06
    bool base_alive = true;   // space_reinforce_base_alive
    uint32_t drop_tests = 0;
    uint32_t built = 0;
    uint32_t opp_frame = 0;
    uint32_t dmg_frame = 0;  // skai t15
    std::vector<std::string> hijacks;
    std::vector<std::tuple<int32_t, int32_t, int32_t>> released;  // (player, object id, UnitRelease)
    std::vector<std::tuple<uint32_t, int32_t, int32_t>> calls;     // (frame, object id, 0 left task force | 1 + UnitRelease)

    void hash(StateHasher& h) const {
        h.u32(static_cast<uint32_t>(units_.size()));
        for (const MockUnit& u : units_) {
            h.i32(u.id);
            h.f32(u.pos.x);
            h.f32(u.pos.y);
            h.f32(u.hp);
            h.i32(u.target);
        }
        h.f32(account[0]);  // b0147: the accounts the escrow moves
        h.f32(account[1]);
        if (g_landing > 0) {  // a1j t01 (not in the golden runs)
            h.u32(static_cast<uint32_t>(landings_.size()));
            for (const MockLanding& l : landings_) {
                h.i32(l.key);
                h.u32(l.due);
            }
        }
    }

    std::vector<std::string> executed;
    bool record_commands = false;
    std::vector<commands::EventData> commands_this_tick;
    std::map<int32_t, int32_t> deaths_;
    bool retreat_[2] = {false, false};
    int32_t pad_ = -1;
    std::vector<MockUnit> units_;
    std::vector<int32_t> weapons_online;

private:
    objects::ObjectStore& store_;
    GameRandom* rng_;
    std::vector<PerceptionType> types_;
    std::map<int32_t, std::vector<TacticalReinforcement>> pool_;
    DamageTrackingStore dt_;
    bool produce_ = false;
    int32_t builder_ = -1;
    uint32_t build_frame_ = 0;
    std::vector<uint32_t> builds_;
    std::vector<ProductionCompleted> produced_;
    galactic::ContrastTable contrast_;
};

// Script_ evaluators (variant 3, AI_GALACTIC_2 §4.4): SynProbe returns 1 only when its arguments are the reference's
// Parameter_Script_String values then the Parameter_Script_Number, PlayerObject and Target (an AI target whose game
// object is at distance 0) are set, and Evaluator_Clean_Up ran after every earlier call (globals persist); SynNil
// returns nil (fails); SynMissing has no file.
const char* kEvalProbe = R"(
Calls = 0
Cleaned = 0
function Evaluate(a, b, n)
  Calls = Calls + 1
  if a ~= "INBASE" or b ~= "FRIENDLY" or n ~= 3 then return -100 end
  if PlayerObject == nil or Target == nil then return -200 end
  local o = Target.Get_Game_Object()
  if o == nil then return -300 end
  if Target.Get_Distance(o) > 1 then return -400 end
  if Cleaned + 1 ~= Calls then return -500 end
  return 1
end
function Evaluator_Clean_Up()
  Cleaned = Cleaned + 1
  Target = nil
  PlayerObject = nil
end
)";
const char* kEvalNil = R"(
function Evaluate() return nil end
function Evaluator_Clean_Up() Target = nil PlayerObject = nil end
)";

void syn_data(MemoryFiles& files, AiDefinitions& defs, EquationSet& eqs, bool scripts = false) {
    files.add("Data\\Scripts\\Library\\SynBase.lua", kSynBase);
    files.add("Data\\Scripts\\Library\\SynAICommands.lua", kSynAICommands);
    files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", kPlanDestroy);
    files.add("Data\\Scripts\\AI\\SpaceMode\\SynSweep.lua", kPlanSweep);
    files.add("Data\\Scripts\\AI\\SpaceMode\\SynEscort.lua", kPlanEscort);
    files.add("Data\\Scripts\\AI\\SpaceMode\\SynBuild.lua", kPlanBuild);
    files.add("Data\\Scripts\\AI\\SpaceMode\\SynRetreat.lua", kPlanRetreat);
    files.add("Data\\Scripts\\AI\\LandMode\\SynLandOnly.lua", kPlanLandOnly);
    files.add("Data\\Scripts\\FreeStore\\SynTacticalFreeStore.lua", kFreeStore);
    // S7 t33 (g_land): the same goals / templates / player types for land mode.
    const auto mode_text = [](std::string t) {
        if (!g_land) return t;
        for (const auto& [from, to] : {std::pair<std::string, std::string>{"<GameMode>Space</GameMode>", "<GameMode>Land</GameMode>"},
                                       {"SpaceFreeStoreScript", "LandFreeStoreScript"},
                                       {"<Space>Syn_Space</Space>", "<Land>Syn_Space</Land>"}})
            for (size_t at = t.find(from); at != std::string::npos; at = t.find(from, at + to.size())) t.replace(at, from.size(), to);
        return t;
    };
    defs.add_goals(mode_text(kGoals), "goals.xml");
    defs.link();
    defs.add_function_set("SynSpaceSet", kSet, "SynSpaceSet.xml");
    if (g_budget) {
        std::string t = kTemplates;
        const std::string at = "<Priority>1</Priority><Trigger>One</Trigger>";
        t.insert(t.find(at) + at.size(),
                 "<Budget><Defensive>Syn_Budget_Def</Defensive><Tactical_Targeted>Syn_Budget_Age</Tactical_Targeted>"
                 "<Map_Control>Syn_Budget_Probe</Map_Control><Tactical_Untargeted>Syn_Budget_Neg</Tactical_Untargeted></Budget>"
                 "<Tactical_Budget_Allowance><Hero>1.0</Hero></Tactical_Budget_Allowance>");
        defs.add_templates(t, "t.xml");
    } else {
        defs.add_templates(kTemplates, "t.xml");
    }
    char buf[1024];
    const std::string player = mode_text(kPlayer);
    for (const char* n : {"SynEmpire", "SynRebel"}) {
        std::snprintf(buf, sizeof buf, player.c_str(), n);
        defs.add_players(buf, "p.xml");
    }
    eqs.add("One", "1.0");
    eqs.add("Zero", "0.0");
    if (scripts) {
        files.add("Data\\Scripts\\Evaluators\\SynProbe.lua", kEvalProbe);
        files.add("Data\\Scripts\\Evaluators\\SynNil.lua", kEvalNil);
        eqs.add("Syn_Destroy_Desire",
                "(2 - Variable_Target.Health) * Script_SynProbe.Evaluate{Parameter_Script_Number = 3, "
                "Parameter_Script_String = \"INBASE\", Parameter_Script_String = \"FRIENDLY\"}");
        eqs.add("Syn_Sweep_Desire", "(Variable_Target.EnemyForceUnnormalized > 0) * 0.5 + 0 * Script_SynMissing.Evaluate");
        eqs.add("Syn_Want_Retreat", "(Game.Age > 75) * 3 + 0 * Script_SynNil.Evaluate");
    } else {
        eqs.add("Syn_Destroy_Desire", "2 - Variable_Target.Health");
        eqs.add("Syn_Sweep_Desire", "(Variable_Target.EnemyForceUnnormalized > 0) * 0.5");
        eqs.add("Syn_Want_Retreat", "(Game.Age > 75) * 3");
    }
    eqs.add("Current_Enemy_Location", "Variable_Target.EnemyForceUnnormalized");
    if (g_budget) {
        eqs.add("Syn_Budget_Def", "3.0");
        eqs.add("Syn_Budget_Age", "Game.Age");
        eqs.add("Syn_Budget_Probe", "Variable_Self.BudgetAllocation {Parameter_Category = AIGoalCategoryType[Defensive]}");
        eqs.add("Syn_Budget_Neg", "-2.0");
    }
    eqs.link();
}

struct RunResult {
    std::vector<uint64_t> crc;
    std::vector<std::string> decisions, executed, errors;
    uint64_t orders = 0, rejected = 0;
    size_t targets0 = 0, fs0 = 0;
    int32_t opponent0 = -1, opponent1 = -1;
    int32_t countdown_easy = -1;
    bool retreat1 = false;
    std::map<int32_t, int32_t> deaths;
    std::string summary;
    std::vector<std::string> pp_stats;  // A2 tactical
    std::vector<std::tuple<int32_t, int32_t, int32_t>> released;  // host unit_released calls (player, id, path)
    std::vector<std::tuple<uint32_t, int32_t, int32_t>> calls;    // MockHost::calls
    std::map<std::string, uint32_t> stats;              // world.stats() at the end
    size_t released_at_start = 0;                       // ... after frame 1
    uint32_t built = 0;                                 // variant 2: units the host built
    int32_t lock_probe = -1;                            // the station a script lock was put on at frame 1 (-1: none)
    bool lock_kept = false;                             // ... still locked when frame 2 starts
    int32_t lock_released_frame = -1;                   // ... frame of its OrderLockDone call (-1: none)
    std::vector<std::tuple<uint32_t, int32_t, float>> credit_log;  // b0147: MockHost::credit_log after end_battle()
    float account0 = 0.0f;                                         // ... and player 0's account then
};

// variant 0: the golden skirmish; 1: only the opportunity-fire and MagicPlan plans, the host emits acquisitions and
// accepts HIJACK spawns (STRATEGIC_GAPS §5.3, AI_GALACTIC_3 §4.3); 2: production; 3: Script_ evaluators (kEvalProbe);
// 4: refixf t06 group orders (kPlanGroupAttack); 5: S7 t20 empty task force (kPlanEmptyTf); 6: S7 t21 Prepare_Ambush
// (kPlanAmbush); 7: S7 t15 A1 task-force Activate_Ability (kPlanAbility, typed store: the corvettes have SPRINT); 8: a1j t01
// landings (kPlanLanding); 9: a1k t01 re-plan / Collect_All_Free_Units / priority-set lifetime (kPlanCollect, kPlanReplan).
// `hook` runs after each AI frame (the host's next tick sees what it changed).
using RunHook = std::function<void(int32_t frame, MockHost& host, TacticalAiWorld& world)>;
// when set, run() uses these DifficultyAdjustments instead of its Easy_Default / Normal_Default pair.
const std::vector<TacticalAiDifficulty>* g_difficulties = nullptr;
// The SynType object types for the store (variant 7: Syn_Corvette lists SPRINT in Unit_Abilities_Data).
bool g_hero_frigate = false;  // Syn_Frigate is Is_Named_Hero (test_no_units_remaining_heroes)
bool g_ai_lane = false;  // TacticalAiConfig::ai_lane of the SaveSession worlds (test_ai_lane_save)
bool g_original_timing = false;  // TacticalAiConfig::stagger / pp_streams off (the original's planning timing)
bool g_plan_retest = false;  // TacticalAiConfig::plan_retest (test_plan_retest)
bool g_log_decisions = true;  // TacticalAiConfig::log_decisions (test_logging_off)
bool g_no_starbase = false;  // MockHost::base_alive false (test_space_reinforce_needs_starbase)
bool g_hero_team = false;  // variant 5 requires the frigate and both corvettes
bool syn_object_types(MemoryFiles& tf, objects::ObjectTypeDatabase& raw, objects::GameObjectTypes& types, bool abilities) {
    const char* names[] = {"Syn_Frigate", "Syn_Corvette", "Syn_Station", "Syn_Pad", "UC_Syn_Turret"};
    std::string xml = "<SpaceUnits>";
    for (int32_t t = 0; t < tTypes; ++t) {
        xml += std::string("<SpaceUnit Name=\"") + names[t] + "\">";
        if (abilities && t == tCorvette)
            xml += "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>SPRINT</Type></Unit_Ability></Unit_Abilities_Data>";
        if (g_hero_frigate && t == tFrigate) xml += "<Is_Named_Hero>Yes</Is_Named_Hero>";
        xml += "</SpaceUnit>";
    }
    tf.add("Data\\XML\\GameObjectFiles.xml", "<L><File>SynTypes.xml</File></L>");
    tf.add("Data\\XML\\SynTypes.xml", xml + "</SpaceUnits>");
    return raw.load(tf) && types.build(raw) && types.size() == static_cast<size_t>(tTypes);
}
RunResult run(int32_t frames, int32_t difficulty0, int variant = 0, std::vector<std::string>* hijacks = nullptr,
              bool lock_probe = false, const RunHook& hook = {}) {
    RunResult out;
    MemoryFiles files;
    AiDefinitions defs;
    EquationSet eqs;
    syn_data(files, defs, eqs, variant == 3);
    // Group movement and EvaluateTypeList need a mobile target. A station now qualifies on its own power.
    for (auto& goal : defs.goals) {
        if (goal.name != "Syn_Destroy_Unit") continue;
        if (variant == 4 || variant == 14) goal.application = app::EnemyUnit;
        if (variant >= 15 && variant <= 20) goal.application = app::EnemyStructure;
    }
    if (variant == 2) files.add("Data\\Scripts\\AI\\SpaceMode\\SynBuild.lua", kPlanProduce);
    if (variant == 4) files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", kPlanGroupAttack);
    if (variant == 5) {
        std::string plan = kPlanEmptyTf;
        if (g_hero_team) {
            const std::string team = "Frigate | Corvette = 1,3";
            plan.replace(plan.find(team), team.size(), "Frigate = 1,1\", \"Corvette = 2,2");
        }
        files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", plan);
    }
    if (variant == 6) {
        std::string plan = kPlanAmbush;
        if (g_land) {
            const std::string at = "if not TestValid(Target) then ScriptExit() end\n";
            plan.insert(plan.find(at) + at.size(), "  MainForce.Move_To(Target, 5000)\n");
        }
        files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", plan);
    }
    if (variant == 7) files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", kPlanAbility);
    if (variant == 10) files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", kPlanAttackResult);  // q6 t19
    if (variant == 11) files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", kPlanAttackPos);     // mcx6 t06
    if (variant == 12) files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", kPlanExplore);       // aitac t07
    if (variant == 13) files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", kPlanSameFrame);     // ref5 t07
    if (variant == 14) files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", kPlanTypeList);      // #1403
    if (variant == 16) files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", kPlanTargetEvents);
    if (variant >= 18 && variant <= 20) {
        std::string script = g_land ? "DivertingPlayer=1 Land=true\n" : "DivertingPlayer=0 Land=false\n";
        if (variant == 18) script += "Named=true\n";
        if (variant == 20) script += "Normal=true\n";
        files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", script + kPlanDiversion);
    }
    if (variant == 17) files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", std::string("Guarding = true\n") + kPlanTargetEvents);
    if (variant == 8) files.add("Data\\Scripts\\AI\\LandMode\\SynLandOnly.lua", kPlanLanding);  // replaces kPlanLandOnly
    if (variant == 9) {  // a1k t01
        files.add("Data\\Scripts\\AI\\SpaceMode\\SynSweep.lua", kPlanCollect);
        files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", kPlanReplan);
    }
    if (variant >= 5) files.add("Data\\Scripts\\AI\\SpaceMode\\SynEscort.lua", kPlanEscortOff);
    if (variant == 1) {
        files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", kPlanMagic);
        files.add("Data\\Scripts\\AI\\SpaceMode\\SynSweep.lua", kPlanOpportunity);
    }
    objects::GameObjectTypes types;
    MemoryFiles type_files;
    objects::ObjectTypeDatabase raw_types;
    if (variant >= 5) CHECK(syn_object_types(type_files, raw_types, types, variant == 7));  // the object bindings read types
    objects::IdCounter ids;
    objects::ObjectStore store(g_land ? objects::ModeKind::Land : objects::ModeKind::Space, objects::StoreKind::Primary, types, &ids);
    GameRandom rng(2027u, 5u);
    MockHost host(store, rng);
    host.emit_opportunity = host.allow_hijack = variant == 1;
    host.ring_test = variant == 4;  // refixf t06
    host.base_alive = !g_no_starbase;  // skm1 t03
    // Player 0 (Empire) at -x, player 1 (Rebel) at +x; a pad; pools.
    const int32_t station0 = host.spawn_skirmish();
    if (variant == 2) host.enable_production(station0);
    // No reinforcement pool in the land run (the task forces take the free-store units).
    if (!g_land || g_landing > 0) host.add_skirmish_pools();
    TacticalAiConfig cfg;
    cfg.mode = g_land ? TacticalMode::Land : TacticalMode::Space;
    cfg.players = {{0, "SynEmpire", difficulty0}, {1, "SynRebel", 1}};
    cfg.difficulties = {{"Easy_Default", 15.0f, 15.0f, 0.67f, 0.75f}, {"Normal_Default", 0.0f, 0.0f, 1.0f, 1.0f}};
    if (g_difficulties) cfg.difficulties = *g_difficulties;  // A2g t06
    lua::LuaPlayerSetup a, b;
    a.faction = "Empire";
    a.ai = true;
    b.faction = "Rebel";
    b.ai = true;
    cfg.lua_players = {a, b};
    cfg.attacker = 1;
    cfg.defender = 0;
    cfg.map = {-4000.0f, -4000.0f, 4000.0f, 4000.0f};
    cfg.plan_retest = g_plan_retest;  // skai t15
    cfg.log_decisions = g_log_decisions;  // REF1 t04
    if (g_original_timing) {  // the OPT2 t01 / t10 timing knobs off (test_replan_and_priority_lifetime)
        cfg.stagger = false;
        cfg.pp_streams = false;
    }
    const auto lister = [&files](std::string_view glob) {
        const std::string g(glob);
        return files.list(g.substr(0, g.find('*')));
    };
    cfg.plan_files = tactical_plan_files(TacticalMode::Space, lister);
    // AI_GALACTIC §1.9.1 [H]: one plan library for every mode, so a land AI also loads SpaceMode plans (the shipped
    // RetreatPlan serves Land_Retreat, A1_READINGS §34.2), and the LandMode plan is loaded in space after the SpaceMode ones.
    const std::vector<std::string> land_files = tactical_plan_files(TacticalMode::Land, lister);
    CHECK(land_files == cfg.plan_files);
    CHECK(std::find(land_files.begin(), land_files.end(), normalize_path("Data\\Scripts\\AI\\SpaceMode\\SynRetreat.lua")) != land_files.end());
    TacticalAiWorld world(store, &types, &files, rng, defs, eqs, host, cfg);
    std::vector<std::string> diag;
    CHECK(world.load_plans(&diag));
    // variants 5-7: kPlanEscortOff (no goal of its category) is not loaded; the LandMode plan comes last
    const size_t plan_count = variant >= 5 ? 5u : 6u;
    CHECK(world.plans().plans.size() == plan_count);
    CHECK(world.plans().find("SynLandOnly") == static_cast<uint32_t>(plan_count - 1));
    if (hijacks) hijacks->clear();
    CHECK(world.start(&diag));
    for (const std::string& d : diag) std::printf("  diag: %s\n", d.c_str());
    for (int32_t f = 1; f <= frames; ++f) {
        host.tick(static_cast<uint32_t>(f));
        if (f == 2 && out.lock_probe >= 0)
            out.lock_kept = world.object_bridge().state(static_cast<objects::ObjectId>(station0)).orders_locked;
        if (g_room_for_one) host.begin_ai_frame();  // ref5 t07
        if (g_frame_snapshot) host.capture_facts();
        world.update(f, static_cast<uint32_t>(f));
        host.facts_.set_snapshot(false);
        if (hook) hook(f, host, world);
        if (f == 1) {
            out.opponent0 = world.opponent(0);
            out.opponent1 = world.opponent(1);
            out.targets0 = world.live_targets(0);
            out.fs0 = world.free_store_size(0);
            out.released_at_start = host.released.size();
            if (lock_probe) {  // Lock_Current_Orders on the (idle) station, as a script would
                world.object_bridge().state(static_cast<objects::ObjectId>(station0)).orders_locked = true;
                out.lock_probe = station0;
            }
        } else if (out.lock_probe >= 0 && out.lock_released_frame < 0) {
            for (const auto& [pl, id, path] : host.released)
                if (id == station0 && path == static_cast<int32_t>(TacticalAiHost::UnitRelease::OrderLockDone)) {
                    CHECK(pl == 0);
                    CHECK(!world.object_bridge().state(static_cast<objects::ObjectId>(station0)).orders_locked);
                    out.lock_released_frame = f;
                }
        }
        if (difficulty0 == 0 && out.countdown_easy < 0 && world.context(0) && world.context(0)->goals.commits() > 0)
            out.countdown_easy = world.context(0)->goals.countdown();
        StateHasher h;
        world.hash(h);
        host.hash(h);
        rng.synced().hash(h);
        out.crc.push_back(h.digest());
    }
    for (const TacticalAiDecision& d : world.decision_log())
        out.decisions.push_back(std::to_string(d.frame) + " p" + std::to_string(d.player) + " " + d.text);
    out.executed = host.executed;
    out.errors = world.lua_errors();
    out.orders = world.orders_issued();
    out.rejected = world.orders_rejected();
    out.retreat1 = host.retreat_[1] || host.retreat_[0];
    out.deaths = host.deaths_;
    char buf[256];
    std::snprintf(buf, sizeof buf, "frames %d orders %llu rejected %llu deaths E=%d R=%d units left %zu plans %zu", frames,
                  static_cast<unsigned long long>(out.orders), static_cast<unsigned long long>(out.rejected), out.deaths[0],
                  out.deaths[1], host.units_.size(), world.running_plans());
    out.summary = buf;
    out.stats = world.stats();
    for (const auto& [k, v] : world.stats())  // A2 tactical: PotentialPlan outcomes (diagnostics)
        if (k.find("potential plan") != std::string::npos || k.find("accepted") != std::string::npos) out.pp_stats.push_back(k + " x" + std::to_string(v));
    world.end_battle();
    out.credit_log = host.credit_log;
    out.account0 = host.account[0];
    if (hijacks) *hijacks = host.hijacks;
    out.built = host.built;
    out.released = host.released;
    out.calls = host.calls;
    return out;
}

// #1778: only the station is a target. Nearby frigates affect area strength, but
// the main force must be sized against the station in both planning modes.
void test_unit_target_contrast() {
    const auto force = [](float x, float power) {
        const RunResult r = run(60, 1, 15, nullptr, false, [=](int32_t f, MockHost& host, TacticalAiWorld&) {
            if (f != 1) return;
            host.set_station_contrast(power);
            host.kill_type(1, tFrigate);
            host.kill_type(1, tCorvette);
            for (int i = 0; i < 6; ++i) host.spawn(1, tFrigate, x, 100.0f * static_cast<float>(i));
        });
        CHECK(r.errors.empty());
        for (const std::string& d : r.decisions)
            if (const auto at = d.find("p0 tf MainForce produce:"); at != std::string::npos) return d.substr(at);
        return std::string{};
    };
    for (bool original : {false, true}) {
        g_original_timing = original;
        const auto near_force = force(3300.0f, 2000.0f);
        CHECK(!near_force.empty());
        CHECK(near_force == force(0.0f, 2000.0f));
        CHECK(force(3300.0f, 20000.0f).empty());
        g_original_timing = false;
    }
}

void test_opportunity_and_hijack() {
    std::vector<std::string> hj;
    const RunResult r = run(30 * 60, 1, 1, &hj);
    auto count = [&r](const std::string& needle) {
        size_t n = 0;
        for (const std::string& d : r.decisions) n += d.find(needle) != std::string::npos ? 1u : 0u;
        return n;
    };
    const size_t opp = count("event Hardpoint_Opportunity_Target_Acquired");
    const size_t hijacked = count("hijack Syn_Corvette -> pool");
    std::printf("opportunity / hijack: %zu opportunity events, %zu hijacks (%zu host calls), %zu Lua errors\n", opp, hijacked,
                hj.size(), r.errors.size());
    for (size_t i = 0; i < r.errors.size() && i < 5; ++i) std::printf("  lua error: %s\n", r.errors[i].c_str());
    CHECK(r.errors.empty());
    CHECK(opp > 0);       // laser acquisitions of TF members raise plan event 17 (torpedo ones are not subscribed)
    // skai t15 (SKAI_T15_UNIT_DAMAGED): a TF member's damage queues plan event 14, at most one waiting per task force
    size_t raised = 0;
    for (const auto& [k, v] : r.stats)
        if (k.rfind("event Unit_Damaged", 0) == 0) raised += v;
    const size_t swept = count("SYNSWEEP ended success");
    std::printf("unit damaged: %zu raised, %zu sweep plans ended after a handled one\n", raised, swept);
    CHECK(raised > 0);
    CHECK(swept > 0);  // the sweep plan waits for a handled Unit_Damaged before it ends with success
    CHECK(hijacked > 0);  // the MagicPlan's Corvette came through the host's HIJACK hook
    bool reinforced = false;
    for (const std::string& e : r.executed) reinforced = reinforced || (e.find("p0 Reinforce key 50") != std::string::npos);
    CHECK(reinforced);    // ... and was dropped by TF.Reinforce from the pool
    const RunResult again = run(30 * 60, 1, 1);
    CHECK(again.crc == r.crc && again.decisions == r.decisions);
    // A1_READINGS §28.8 (corrects TACTICAL_GAPS §1.2): free-store admission does not re-apply Active_By_Default (none
    // on frame 1 although both stores filled); task forces releasing units do; no script lock in this run, so no
    // OrderLockDone.
    size_t tf = 0;
    for (const auto& [pl, id, path] : r.released) tf += path == static_cast<int32_t>(TacticalAiHost::UnitRelease::TaskForce) ? 1u : 0u;
    std::printf("active-by-default requests: %zu at start (free store %zu), %zu total, %zu task-force\n", r.released_at_start,
                r.fs0, r.released.size(), tf);
    CHECK(r.fs0 > 0 && r.released_at_start == 0);
    CHECK(tf > 0 && tf == r.released.size());
    CHECK(again.released == r.released);
    // A script lock (Lock_Current_Orders) on an idle unit is released when the AI sees it idle (port stand-in for
    // signal 10/11): orders_locked cleared, then one OrderLockDone call for it.
    const RunResult lk = run(60, 1, 1, nullptr, true);
    std::printf("order lock probe: station %d, released at frame %d\n", lk.lock_probe, lk.lock_released_frame);
    CHECK(lk.lock_probe >= 0 && lk.lock_kept);
    CHECK(lk.lock_released_frame == 2);
}

std::string golden_text(const RunResult& r) {
    std::ostringstream o;
    o << "# A1 stage 2 synthetic space skirmish (mock battle host): per-frame CRC (every 150th + last), decisions, orders\n";
    for (size_t i = 0; i < r.crc.size(); ++i)
        if ((i + 1) % 150 == 0 || i + 1 == r.crc.size()) {
            char b[64];
            std::snprintf(b, sizeof b, "frame %zu %016llx\n", i + 1, static_cast<unsigned long long>(r.crc[i]));
            o << b;
        }
    o << r.summary << "\n";
    for (const std::string& d : r.decisions) o << d << "\n";
    for (const std::string& d : r.executed) o << "exec " << d << "\n";
    return o.str();
}

// ---------------------------------------------------------------- A2 tactical: the tactical PotentialPlan

struct PpFixture {
    std::vector<PerceptionType> types;
    std::function<uint64_t(std::string_view)> mask;
    PlanDefinition def;
    SimRng rng{77u};
    PpFixture() {
        TacticalPerception p;
        mask = p.config().category_mask;
        const char* names[] = {"Syn_Frigate", "Syn_Corvette", "Syn_Station", "Syn_Pad", "UC_Syn_Turret"};
        const char* cats[] = {"Frigate", "Corvette", "Structure", "Structure", "Structure"};
        const float power[] = {1000.0f, 400.0f, 2000.0f, 0.0f, 0.0f};
        for (int i = 0; i < 5; ++i) {
            PerceptionType t;
            t.name = names[i];
            t.category = mask(cats[i]);
            t.combat_power = power[i];
            t.population = i == 0 ? 2.0f : 1.0f;
            t.tech_level = i == 0 ? 2 : 1;
            types.push_back(t);
        }
    }
    void plan(std::vector<std::vector<std::string>> tfs) {
        def = PlanDefinition{};
        def.name = "PP_TEST";
        for (const auto& s : tfs) {
            TaskForceDef d;
            CHECK(parse_task_force(s, d));
            def.task_forces.push_back(d);
        }
        renormalise_percents(def);
    }
    TacticalPpInput input(TacticalMode mode) {
        TacticalPpInput in;
        in.mode = mode;
        in.def = &def;
        in.player = 0;
        in.faction = "Empire";
        in.types = &types;
        in.category_mask = mask;
        in.rng = &rng;
        return in;
    }
};

// a mod's GameObjectCategoryType.xml (Thrawn's Revenge renumbers the categories and adds AirGunship, AirSpeeder,
// InfantryHero, ...) reaches the tactical AI's name -> mask lookups. Before, the AI resolved names through the built-in
// vanilla table while the types' CategoryMask bits came from the mod's enum, so TR's land team specs ("Infantry |
// Vehicle | AirGunship | AirSpeeder = 1, 10") matched no type and nearly every land plan failed the Plan marshaller.
void test_mod_category_enum() {
    MemoryFiles tf;
    tf.add("Data\\XML\\Enum\\GameObjectCategoryType.xml",
           "<EnumDefinition><Fighter>0x1</Fighter><Infantry>0x100</Infantry><Vehicle>0x200</Vehicle>"
           "<AirSpeeder>0x400</AirSpeeder><AirGunship>0x800</AirGunship><Structure>0x1000</Structure>"
           "<InfantryHero>0x8000000</InfantryHero><All>0xFFFFFFFFFFFFFFFF</All><None>0</None></EnumDefinition>");
    tf.add("Data\\XML\\GameObjectFiles.xml", "<L><File>ModTypes.xml</File></L>");
    tf.add("Data\\XML\\ModTypes.xml",
           "<Types><GroundInfantry Name=\"Mod_Trooper\"><CategoryMask>Infantry</CategoryMask></GroundInfantry>"
           "<GroundVehicle Name=\"Mod_Gunship\"><CategoryMask>AirGunship</CategoryMask></GroundVehicle>"
           "<GroundStructure Name=\"Mod_Barracks\"><CategoryMask>Structure</CategoryMask></GroundStructure></Types>");
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    CHECK(raw.load(tf) && types.build(raw, &tf) && types.size() == 3);
    const auto mod = tactical_category_resolver(&types);
    CHECK(mod && !tactical_category_resolver(nullptr));
    if (!mod) return;
    CHECK(mod("Infantry") == 0x100 && mod("AirGunship") == 0x800 && mod("infantryhero") == 0x8000000 && mod("LandHero") == 0);
    const TacticalPerception stock;  // the built-in vanilla table: Infantry 0x80, no AirGunship
    CHECK(stock.config().category_mask("Infantry") == 0x80 && stock.config().category_mask("AirGunship") == 0);
    std::vector<PerceptionType> pts(types.size());
    for (objects::TypeIndex t = 0; t < types.size(); ++t) {
        pts[t].name = std::string(types.raw().types().name[t]);
        pts[t].category = types.get_mask(t, "CategoryMask");
    }
    CHECK(pts[0].category == 0x100 && pts[1].category == 0x800);
    TaskForceDef d;
    CHECK(parse_task_force({"MainForce", "Infantry | Vehicle | AirGunship | AirSpeeder = 1, 10"}, d) && d.teams.size() == 1);
    if (d.teams.size() != 1) return;
    CHECK((pp_team_types(d, d.teams[0], pts, mod) == std::vector<int32_t>{0, 1}));
    CHECK(pp_team_types(d, d.teams[0], pts, stock.config().category_mask).empty());  // the old lookup: no candidates
    // The solve: one free trooper fills the team (min 1) through the mod resolver.
    PlanDefinition def;
    def.name = "MOD_TEST";
    def.task_forces.push_back(d);
    SimRng rng{5u};
    TacticalPpInput in;
    in.mode = TacticalMode::Land;
    in.def = &def;
    in.player = 0;
    in.faction = "Empire";
    in.types = &pts;
    in.category_mask = mod;
    in.rng = &rng;
    in.free_units = {{21, 0, {}, 1.0f, false}};
    TacticalPpResult r;
    CHECK(solve_tactical_pp(in, r) && r.picks.size() == 1 && r.picks[0].source == PpSource::FreeStore && r.picks[0].ref == 21);
    in.category_mask = stock.config().category_mask;
    CHECK(!solve_tactical_pp(in, r) && r.last_veto == "Plan");
    std::printf("mod category enum: OK\n");
}

// #2408: tactical PotentialPlan contrast layer classification (0x5f1d00, 0x6bf840) never uses
// GameObjectCategoryType enum ordering relative to INFANTRY. Space categories declared above INFANTRY (including high
// 64-bit bits) and ground categories declared below INFANTRY are classified from the battle mode / contrast entries.
void test_space_layer_categories() {
    MemoryFiles tf;
    tf.add("Data\\XML\\Enum\\GameObjectCategoryType.xml",
           "<EnumDefinition>"
           "<Droid>0x10</Droid>"
           "<Infantry>0x100</Infantry>"
           "<Vehicle>0x200</Vehicle>"
           "<Gunship>0x10000</Gunship>"
           "<SpaceStructure>0x800000</SpaceStructure>"
           "<Destroyer>0x1000000000000</Destroyer>"
           "<All>0xFFFFFFFFFFFFFFFF</All><None>0</None>"
           "</EnumDefinition>");
    tf.add("Data\\XML\\GameObjectFiles.xml", "<L><File>ModTypes.xml</File></L>");
    tf.add("Data\\XML\\ModTypes.xml",
           "<Types>"
           "<SpaceUnit Name=\"Mod_Gunship\"><CategoryMask>Gunship</CategoryMask></SpaceUnit>"
           "<SpaceUnit Name=\"Mod_Destroyer\"><CategoryMask>Destroyer</CategoryMask></SpaceUnit>"
           "<GroundInfantry Name=\"Mod_Droid\"><CategoryMask>Droid</CategoryMask></GroundInfantry>"
           "</Types>");
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    CHECK(raw.load(tf) && types.build(raw, &tf) && types.size() == 3);
    const auto mod = tactical_category_resolver(&types);
    CHECK(mod != nullptr);
    if (!mod) return;
    CHECK(mod("Droid") == 0x10ull && mod("Infantry") == 0x100ull && mod("Gunship") == 0x10000ull &&
          mod("SpaceStructure") == 0x800000ull && mod("Destroyer") == 0x1000000000000ull);

    std::vector<PerceptionType> pts(types.size());
    for (objects::TypeIndex t = 0; t < types.size(); ++t) {
        pts[t].name = std::string(types.raw().types().name[t]);
        pts[t].category = types.get_mask(t, "CategoryMask");
        pts[t].combat_power = 1000.0f;
    }

    // Pick 1 meets the typed row, pick 2 is allowed by the open layer total and subtracts from that total, and pick 3
    // is vetoed once both are met. Retest (without Setup C) verifies both typed pick 0 and untyped pick 1 subtract
    // from the mode's total, and that dropping pick 1 leaves 1000 / 2000 > tolerance (1/3) and fails retest.
    auto run_case = [&](TacticalMode mode, const char* plan_name, const char* team_spec, const char* enemy_cat,
                        std::initializer_list<const char*> friendly_cats, std::vector<PpFreeUnit> units, uint32_t seed) {
        galactic::ContrastTable ct;
        galactic::ContrastRow row;
        row.enemy = enemy_cat;
        row.enemy_mask = mod(enemy_cat);
        for (const char* fc : friendly_cats) row.friendly.push_back({fc, mod(fc), 1.5f});
        ct.rows.push_back(row);

        TaskForceDef d;
        CHECK(parse_task_force({"MainForce", team_spec}, d) && d.teams.size() == 1);
        PlanDefinition def;
        def.name = plan_name;
        def.task_forces.push_back(d);
        SimRng rng{seed};
        const uint64_t enemy_row = mod(enemy_cat);
        TacticalPpInput in;
        in.mode = mode;
        in.def = &def;
        in.player = 0;
        in.faction = "Empire";
        in.has_target = true;
        in.target_object = mode == TacticalMode::Space ? 900 : 901;
        in.types = &pts;
        in.category_mask = mod;
        in.contrast = &ct;
        in.enemy_strength = [enemy_row](uint64_t m) { return m == enemy_row ? 400.0 : 2000.0; };
        in.rng = &rng;
        in.free_units = std::move(units);
        TacticalPpResult r;
        CHECK(solve_tactical_pp(in, r));
        const bool is_space = mode == TacticalMode::Space;
        CHECK(r.picks.size() == 2 && r.layer_space == is_space && r.layer_ground == !is_space);
        if (r.picks.size() != 2) return;
        CHECK(r.picks[0].contrast_entry >= 0 && r.picks[1].contrast_entry == -1);
        std::vector<PpRetestPick> retest;
        for (const TacticalPpPick& p : r.picks) retest.push_back({p.type, p.tf, p.team, p.contrast_entry, 1.0f});
        CHECK(retest_tactical_pp(in, retest, r.layer_space, r.layer_ground));
        std::vector<PpRetestPick> one = {retest[0]};
        CHECK(!retest_tactical_pp(in, one, r.layer_space, r.layer_ground));
    };

    // 1. Space mode with space categories declared AFTER INFANTRY (Gunship 0x10000, SpaceStructure 0x800000,
    //    Destroyer 0x1000000000000).
    run_case(TacticalMode::Space, "MOD_SPACE_REORDERED", "Gunship | Destroyer = 1, 3", "SpaceStructure",
             {"Gunship", "Destroyer"},
             {{31, 0, {100.0f, 0.0f, 0.0f}, 1.0f, false},
              {32, 1, {200.0f, 0.0f, 0.0f}, 1.0f, false},
              {33, 1, {300.0f, 0.0f, 0.0f}, 1.0f, false}},
             5u);

    // 2. Land mode with a ground category declared BEFORE INFANTRY (Droid 0x10 < Infantry 0x100).
    run_case(TacticalMode::Land, "MOD_LAND_REORDERED", "Droid = 1, 3", "Vehicle", {"Droid"},
             {{51, 2, {100.0f, 0.0f, 0.0f}, 1.0f, false},
              {52, 2, {200.0f, 0.0f, 0.0f}, 1.0f, false},
              {53, 2, {300.0f, 0.0f, 0.0f}, 1.0f, false}},
             7u);

    std::printf("space layer categories (reordered enum): OK\n");
}

void test_potential_plan() {
    // 1. Reinforcement (AI_GALACTIC_3 §1.4): a pool unit scores 2.0 and replaces a free unit of its type that is not at
    //    the stage (key >= 300); the 50 % rule; a used entry no longer matches; then the remaining free unit.
    {
        PpFixture f;
        f.plan({{"MainForce", "Frigate | Corvette = 1,3"}});
        TacticalPpInput in = f.input(TacticalMode::Space);
        in.has_target = true;
        in.target_position = {1000.0f, 0.0f, 0.0f};
        in.free_units = {{11, 0, {-3000.0f, 0.0f, 0.0f}, 1.0f, false}, {12, 0, {500.0f, 0.0f, 0.0f}, 1.0f, false},
                         {13, 1, {0.0f, 0.0f, 0.0f}, 1.0f, true}};  // 13 reserved by another PP
        in.pool = {{2001, 1, 1.0f, 1, -1, false, 1, false}, {2002, 0, 2.0f, 1, -1, false, 1, false}};
        TacticalPpResult r;
        const uint64_t d0 = f.rng.draws();
        CHECK(solve_tactical_pp(in, r));
        CHECK(f.rng.draws() == d0);  // one team per candidate: Setup C draws nothing; the marshallers never draw
        CHECK(r.candidates == 2);
        CHECK(r.picks.size() == 3);
        if (r.picks.size() == 3) {
            CHECK(r.picks[0].source == PpSource::Reinforcement && r.picks[0].ref == 2002 && r.picks[0].type == 0);
            CHECK(r.picks[1].source == PpSource::Reinforcement && r.picks[1].ref == 2001 && r.picks[1].type == 1);
            CHECK(r.picks[2].source == PpSource::FreeStore && r.picks[2].ref == 12);  // nearest free frigate
        }
        for (const TacticalPpPick& k : r.picks) CHECK(k.tf == 0 && k.team == 0);
        TacticalPpResult again;
        f.rng = SimRng{77u};
        CHECK(solve_tactical_pp(in, again) && again.picks.size() == r.picks.size());
        // A free unit already at the stage (key < 300) is kept; a full pop cap disables the pool (veto without a free unit).
        in.free_units = {{12, 0, {1010.0f, 0.0f, 0.0f}, 1.0f, false}};
        CHECK(solve_tactical_pp(in, r));
        // The frigate selection keeps unit 12; only once 12 is taken does the frigate pool entry 2002 serve.
        size_t at12 = r.picks.size(), at2002 = r.picks.size();
        for (size_t k = 0; k < r.picks.size(); ++k) {
            if (r.picks[k].source == PpSource::FreeStore && r.picks[k].ref == 12) at12 = std::min(at12, k);
            if (r.picks[k].ref == 2002) at2002 = std::min(at2002, k);
        }
        CHECK(at12 < r.picks.size() && at12 < at2002);
        in.free_units.clear();
        in.pop_cap = 5.0f;
        in.pop_used = 4.5f;  // room for one unit is 1.0 > 0.5
        CHECK(!solve_tactical_pp(in, r));
    }
    // #1778: a captured type stays in the free store while another plan holds its only deployed ship.
    // A separate reserve of that type can still be requested if it fits.
    {
        PpFixture f;
        f.types[0].affiliation = {"Rebel"};
        f.types[0].population = 33.0f;
        f.plan({{"MainForce", "Frigate = 1,1"}});
        TacticalPpInput in = f.input(TacticalMode::Space);
        in.pool = {{2001, 0, 33.0f, 1, -1, false, 1, false}};
        in.pop_cap = 300.0f;
        in.pop_used = 263.0f;
        TacticalPpResult r;
        CHECK(!solve_tactical_pp(in, r));
        in.free_units = {{13, 0, {}, 1.0f, true}};
        CHECK(solve_tactical_pp(in, r));
        CHECK(r.picks.size() == 1 && r.picks.front().source == PpSource::Reinforcement && r.picks.front().ref == 2001);
        in.pop_used = 270.0f;
        CHECK(!solve_tactical_pp(in, r));
        in.pop_used = 263.0f;
        in.pool.front().reserved = true;
        CHECK(!solve_tactical_pp(in, r));
    }
    // 2. A company entry serves count(E) selections of its member type in one TF, charged once; minimum not met fails;
    //    Setup C draws one int per candidate with >= 2 teams.
    {
        PpFixture f;
        f.plan({{"MainForce", "Corvette = 2,3"}});
        TacticalPpInput in = f.input(TacticalMode::Land);
        in.pool = {{3001, 2, 1.0f, 2, 1, false, 2, false}};  // a "station" company of 2 corvettes
        TacticalPpResult r;
        CHECK(solve_tactical_pp(in, r) && r.picks.size() == 2 && r.picks[0].ref == 3001 && r.picks[1].ref == 3001);
        f.plan({{"MainForce", "Frigate = 2,2", "Frigate | Corvette = 0,1"}});
        in = f.input(TacticalMode::Land);
        in.free_units = {{11, 0, {}, 1.0f, false}};
        const uint64_t d0 = f.rng.draws();
        CHECK(!solve_tactical_pp(in, r) && r.last_veto == "Plan");
        CHECK(f.rng.draws() >= d0 + 1);  // Syn_Frigate sits in 2 teams
    }
    // 3. TacticalBuild (§1.8-1.9): a pad structure needs a goal target, an open pad that accepts it (the nearest to the
    //    target is taken) and the credits; vetoes are permanent.
    {
        PpFixture f;
        f.types[4].under_construction = true;
        f.types[4].tactical_cost = 100.0f;
        f.plan({{"Builder", "UC_Syn_Turret = 1"}});
        f.def.allow_free_store_units = false;
        TacticalPpInput in = f.input(TacticalMode::Land);
        in.has_target = true;
        in.target_position = {100.0f, 0.0f, 0.0f};
        in.credits = 150.0f;
        in.pads = {{40, {0.0f, 0.0f, 0.0f}, {1}, false}, {41, {900.0f, 0.0f, 0.0f}, {4}, false}, {42, {120.0f, 0.0f, 0.0f}, {4}, false}};
        TacticalPpResult r;
        CHECK(solve_tactical_pp(in, r) && r.picks.size() == 1 && r.picks[0].source == PpSource::Build && r.picks[0].ref == 42);
        // b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §6 "b0138" step 1): Commit 0x728000 sums the pad price into the net
        // cost PP+0x44; outside skirmish the price is the base price x the planet factor, truncated (0x3744e0), and the
        // Score's affordability test uses that price; a MagicPlan keeps its pad pick and pays nothing.
        CHECK(r.net == 100.0f);
        in.pad_price_factor = 1.255f;  // 125.5 -> 125
        CHECK(solve_tactical_pp(in, r) && r.picks.size() == 1 && r.net == 125.0f);
        in.credits = 120.0f;  // 125 > 120: vetoed, though the base price 100 fits
        CHECK(!solve_tactical_pp(in, r));
        in.credits = 150.0f;
        in.pad_price_factor = 1.0f;
        f.def.magic_plan = true;
        CHECK(solve_tactical_pp(in, r) && r.picks.size() == 1 && r.picks[0].source == PpSource::Build && r.net == 0.0f);
        f.def.magic_plan = false;
        in.credits = 50.0f;
        CHECK(!solve_tactical_pp(in, r));
        in.credits = 150.0f;
        in.has_target = false;
        CHECK(!solve_tactical_pp(in, r));
        in.has_target = true;
        in.pads[1].reserved = in.pads[2].reserved = true;
        CHECK(!solve_tactical_pp(in, r));
        // A normal unit in a build plan: only when a builder can build it now (none in S10 battles).
        f.plan({{"Builder", "Corvette = 1"}});
        f.def.allow_free_store_units = false;
        f.types[1].tactical_cost = 100.0f;
        in = f.input(TacticalMode::Land);
        in.credits = 150.0f;
        CHECK(!solve_tactical_pp(in, r));
        in.can_build_now = [](int32_t t) { return t == 1; };
        CHECK(solve_tactical_pp(in, r) && r.picks.size() == 1 && r.picks[0].source == PpSource::Produce);
        CHECK(r.net == 100.0f);  // b0147: PP+0x44 also sums a to-be-produced pick's tactical price (no planet factor)
        in.pad_price_factor = 2.0f;
        CHECK(solve_tactical_pp(in, r) && r.net == 100.0f);
    }
    // 4. IgnoreTarget: one synced contrast float per viable candidate per iteration.
    {
        PpFixture f;
        f.plan({{"MainForce", "Corvette = 1,1"}});
        f.def.ignore_target = true;
        TacticalPpInput in = f.input(TacticalMode::Space);
        in.pool = {{1, 1, 1.0f, 1, -1, false, 1, false}};
        TacticalPpResult r;
        const uint64_t d0 = f.rng.draws();
        CHECK(solve_tactical_pp(in, r) && r.picks.size() == 1);
        CHECK(f.rng.draws() == d0 + 1);  // iteration 2: the team is full, Plan's (permanent) veto comes before Contrast
    }
    // 5. Hero records (§2): a scripted hero never attaches in a plan that allows hero attach; with DenyHeroAttach on every
    //    TF it is a plain unit.
    {
        PpFixture f;
        f.types[1].is_hero = true;
        f.types[1].has_ai_script = true;
        TacticalPpInput in;
        TacticalPpResult r;
        f.plan({{"MainForce", "Corvette = 1,1"}});
        in = f.input(TacticalMode::Space);
        in.pool = {{1, 1, 1.0f, 1, -1, false, 1, false}};
        CHECK(!solve_tactical_pp(in, r));
        f.plan({{"MainForce", "DenyHeroAttach", "Corvette = 1,1"}});
        in = f.input(TacticalMode::Space);
        in.pool = {{1, 1, 1.0f, 1, -1, false, 1, false}};
        CHECK(solve_tactical_pp(in, r) && r.picks.size() == 1);
    }
    // 7. q6 t19 - the tactical escort list (AI_TACTICAL §7.7.1, AI_GALACTIC_TOKENS §9.10): a plan with an EscortForce TF
    //    has a second contrast list (escort_strength: the target's defenders). Frigates (1000 x weight 1.5) against a
    //    corvette target of 400 (main row 400 x 1.5 = 600: one frigate) with defenders of D (escort row D x 1.5). MainForce
    //    1-2, GuardForce (EscortForce) 0-1. The commit walk puts the second MainForce frigate - placed after main is met -
    //    into the escort list, so D = 2000 (escort row 3000 = 2 frigates) is covered by the guard plus that frigate; with
    //    D = 3000 (4500) the teams fill up short of the escort list and Finalize fails.
    {
        PpFixture f;
        f.plan({{"MainForce", "Syn_Frigate = 1,2"}, {"GuardForce", "EscortForce", "Syn_Frigate = 0,1"}});
        CHECK(f.def.task_forces.size() == 2 && f.def.task_forces[1].escort && !f.def.task_forces[0].escort);
        galactic::ContrastTable ct;
        galactic::ContrastRow row;
        row.enemy = "Corvette";
        row.enemy_mask = f.mask("Corvette");
        row.friendly.push_back({"Frigate", f.mask("Frigate"), 1.5f});
        ct.rows.push_back(row);
        auto solve = [&](double defenders, TacticalPpResult& r) {
            TacticalPpInput in = f.input(TacticalMode::Space);
            in.has_target = true;
            in.target_object = 900;
            in.target_position = {0.0f, 0.0f, 0.0f};
            in.contrast = &ct;
            in.enemy_strength = [](uint64_t) { return 400.0; };
            in.escort_strength = [defenders](uint64_t) { return defenders; };
            in.free_units = {{11, 0, {100.0f, 0.0f, 0.0f}, 1.0f, false},
                             {12, 0, {200.0f, 0.0f, 0.0f}, 1.0f, false},
                             {13, 0, {300.0f, 0.0f, 0.0f}, 1.0f, false},
                             {14, 0, {400.0f, 0.0f, 0.0f}, 1.0f, false}};
            return solve_tactical_pp(in, r);
        };
        TacticalPpResult r;
        const bool covered = solve(2000.0, r);
        int32_t main_n = 0, guard_n = 0;
        for (const TacticalPpPick& k : r.picks) (k.tf == 0 ? main_n : guard_n) += 1;
        std::printf("  escort list: covered %d (%zu picks: main %d, guard %d)", covered, r.picks.size(), main_n, guard_n);
        CHECK(covered && r.picks.size() == 3 && main_n == 2 && guard_n == 1);
        const bool short_of = solve(3000.0, r);
        std::printf(", defenders 3000: solved %d (failed %s)\n", short_of, r.last_veto.c_str());
        CHECK(!short_of && r.last_veto == "Contrast");
    }
    // 8. The tactical solve weighs with the AI PotentialPlan weight 0x5f1f90 (ContrastTable::ai_weight, the solver
    //    0x6c3da0 is shared with galactic; A2K_T02_RE_ANSWERS Q2(b)) [H]: the mean of the matching entries != 1.0. Two Frigate
    //    entries 0.25 and 2.75 -> 1.5: one frigate (1000 x 1.5) meets a corvette target of 400 x 1.5; with only 0.25 it fails.
    {
        PpFixture f;
        f.plan({{"MainForce", "Syn_Frigate = 1"}});
        auto solve = [&](bool both, TacticalPpResult& r) {
            galactic::ContrastTable ct;
            galactic::ContrastRow row;
            row.enemy = "Corvette";
            row.enemy_mask = f.mask("Corvette");
            row.friendly.push_back({"Frigate", f.mask("Frigate"), 0.25f});
            if (both) row.friendly.push_back({"Frigate", f.mask("Frigate"), 2.75f});
            ct.rows.push_back(row);
            CHECK(ct.ai_weight(0, "Syn_Frigate", f.mask("Frigate")) == (both ? 1.5f : 0.25f));
            TacticalPpInput in = f.input(TacticalMode::Space);
            in.has_target = true;
            in.target_object = 900;
            in.target_position = {0.0f, 0.0f, 0.0f};
            in.contrast = &ct;
            in.enemy_strength = [](uint64_t) { return 400.0; };
            in.free_units = {{11, 0, {100.0f, 0.0f, 0.0f}, 1.0f, false}};
            return solve_tactical_pp(in, r);
        };
        TacticalPpResult r;
        CHECK(solve(true, r) && r.picks.size() == 1);
        CHECK(!solve(false, r) && r.last_veto == "Contrast");
    }
    // 9. ref5 t05 slice 2 (AI_GALACTIC_TOKENS §9.8a): a pair counts only with P > 0, w > 0 and R > 0, and after v <= 0 the
    //    plan-wide gate lets a candidate in only while an untyped total of its layer is still open. Frigates (1000 x
    //    weight 1.5) against a corvette row of 400 and an untyped enemy total of 2000: frigate 1 meets the row (scores),
    //    frigate 2 is allowed by the open total (1000 left), frigate 3 is vetoed (row met, total met) although the team
    //    takes 3. The old rules scored the met row at full weight and took all three.
    {
        PpFixture f;
        f.plan({{"MainForce", "Syn_Frigate = 1,3"}});
        galactic::ContrastTable ct;
        galactic::ContrastRow row;
        row.enemy = "Corvette";
        row.enemy_mask = f.mask("Corvette");
        row.friendly.push_back({"Frigate", f.mask("Frigate"), 1.5f});
        ct.rows.push_back(row);
        const uint64_t corvettes = f.mask("Corvette");
        TacticalPpInput in = f.input(TacticalMode::Space);
        in.has_target = true;
        in.target_object = 900;
        in.target_position = {0.0f, 0.0f, 0.0f};
        in.contrast = &ct;
        in.enemy_strength = [corvettes](uint64_t m) { return m == corvettes ? 400.0 : 2000.0; };
        in.free_units = {{11, 0, {100.0f, 0.0f, 0.0f}, 1.0f, false},
                         {12, 0, {200.0f, 0.0f, 0.0f}, 1.0f, false},
                         {13, 0, {300.0f, 0.0f, 0.0f}, 1.0f, false}};
        TacticalPpResult r;
        const bool solved = solve_tactical_pp(in, r);
        std::printf("  retail contrast rules: solved %d, %zu picks (row met by 1, total by 2)\n", solved, r.picks.size());
        CHECK(solved && r.picks.size() == 2);
        // The untyped total is what lets frigate 2 in: with the total at the row's strength only frigate 1 is taken.
        in.enemy_strength = [](uint64_t) { return 400.0; };
        CHECK(solve_tactical_pp(in, r) && r.picks.size() == 1);
    }
    // 6. Team expansion: category masks over types (mask overlap), names, exclusions.
    {
        PpFixture f;
        TaskForceDef d;
        CHECK(parse_task_force({"T", "Frigate | Corvette = 1,2", "Syn_Station = 1", "-Syn_Corvette"}, d));
        const std::vector<int32_t> a = pp_team_types(d, d.teams[0], f.types, f.mask);
        const std::vector<int32_t> b = pp_team_types(d, d.teams[1], f.types, f.mask);
        CHECK(a == std::vector<int32_t>{0});
        CHECK(b == std::vector<int32_t>{2});
    }
    std::printf("tactical potential plan: OK\n");
}

// the AllowedTime base of tactical goals with a PotentialPlan (0x6c0450 in a tactical mode): the sum of the
// selection's btime(T, none) (Build_Time_Seconds x Production_Speed_Factor, truncated) x Land_ / Space_Build_Time_Multiplier
// of the player's difficulty adjustment, 1.0 without one; AllowedTime = that x Build_Time_Delay_Tolerance.
struct NominalSample {
    uint32_t serial = 0, type = 0;
    float nominal = 0.0f, allowed = 0.0f;
    bool pp = false;
};
std::vector<NominalSample> nominal_run(const std::vector<TacticalAiDifficulty>& diffs, RunResult& out) {
    std::vector<NominalSample> s;
    g_difficulties = &diffs;
    out = run(30 * 60, 1, 0, nullptr, false, [&s](int32_t, MockHost&, TacticalAiWorld& world) {
        const AiContext* c = world.context(0);
        if (!c) return;
        for (const std::vector<Goal>& cat : c->goals.active())
            for (const Goal& g : cat)
                s.push_back({g.serial, g.type, g.nominal_time, c->goals.allowed_time(g), g.pp_valid && g.plan != kAiNone});
    });
    g_difficulties = nullptr;
    return s;
}

void test_nominal_allowed_time() {
    // 1. The multiplier lookup (0x4b0500 field by mode) and the selection sum.
    {
        std::vector<TacticalAiDifficulty> d(2);
        d[0].name = "Easy_Default";
        d[0].land_build_time = 1.5f;
        d[0].space_build_time = 1.25f;
        d[1].name = "Hard_Default";
        d[1].land_build_time = 0.9f;
        d[1].space_build_time = 0.8f;
        CHECK(tactical_build_time_multiplier(d, "easy_default", TacticalMode::Land) == 1.5f);  // names case-insensitive
        CHECK(tactical_build_time_multiplier(d, "Easy_Default", TacticalMode::Space) == 1.25f);
        CHECK(tactical_build_time_multiplier(d, "Hard_Default", TacticalMode::Land) == 0.9f);
        CHECK(tactical_build_time_multiplier(d, "Hard_Default", TacticalMode::Space) == 0.8f);
        CHECK(tactical_build_time_multiplier(d, "Normal_Default", TacticalMode::Land) == 1.0f);  // no entry: all-1.0
        CHECK(tactical_build_time_multiplier({}, "Easy_Default", TacticalMode::Space) == 1.0f);
        std::vector<PerceptionType> types(3);
        types[0].build_time_seconds = 40;
        types[1].build_time_seconds = 15;
        types[2].build_time_seconds = 10;
        std::vector<TacticalPpPick> picks(4);
        picks[0].type = 0;
        picks[0].source = PpSource::FreeStore;  // free-store entries count too
        picks[1].type = 1;
        picks[1].source = PpSource::Reinforcement;
        picks[2].type = 2;
        picks[2].source = PpSource::Build;
        picks[3].type = 7;  // out of range: adds 0 [port]
        CHECK(tactical_nominal_time(picks, types, 1.0f, 1.0f) == 65.0f);
        CHECK(tactical_nominal_time(picks, types, 1.0f, 1.5f) == 97.5f);
        CHECK(tactical_nominal_time(picks, types, 0.5f, 1.0f) == 32.0f);  // T0 truncated per type: 20 + 7 + 5
        CHECK(tactical_nominal_time({}, types, 1.0f, 1.5f) == 0.0f);
    }
    // 2. DifficultyAdjustments.xml: Land_ / Space_Build_Time_Multiplier, 1.0 when absent.
    {
        MemoryFiles f;
        f.add("Data\\XML\\DifficultyAdjustments.xml",
              "<DifficultyAdjustments><DifficultyAdjustment Name=\"Easy_Default\"><Land_Build_Time_Multiplier>1.5</Land_Build_Time_Multiplier>"
              "<Space_Build_Time_Multiplier>1.25</Space_Build_Time_Multiplier></DifficultyAdjustment>"
              "<DifficultyAdjustment Name=\"Normal_Default\"><Land_AI_Contrast_Multiplier>1.0</Land_AI_Contrast_Multiplier></DifficultyAdjustment>"
              "</DifficultyAdjustments>");
        const std::vector<TacticalAiDifficulty> d = load_tactical_ai_difficulties(f);
        CHECK(d.size() == 2);
        if (d.size() == 2) {
            CHECK(d[0].name == "Easy_Default" && d[0].land_build_time == 1.5f && d[0].space_build_time == 1.25f);
            CHECK(d[1].name == "Normal_Default" && d[1].land_build_time == 1.0f && d[1].space_build_time == 1.0f);
        }
    }
    // 3. The world, land and space: player 0 (Normal) with Normal_Default's multipliers 1.5 (land) / 1.25 (space) against
    //    a run whose adjustments have no Normal_Default (the all-1.0 one). Tactical goals carry ETA 0, so the decisions
    //    and orders are the same; every goal with a PP has nominal time (64 a + 8 b + c) x the multiplier, and
    //    AllowedTime = nominal time (the synthetic goals' Build_Time_Delay_Tolerance is 1).
    for (const bool land : {false, true}) {
        g_land = land;
        const float m = land ? 1.5f : 1.25f;
        std::vector<TacticalAiDifficulty> scaled(1), none(1);
        scaled[0].name = "Normal_Default";
        scaled[0].land_build_time = 1.5f;
        scaled[0].space_build_time = 1.25f;
        none[0].name = "Other_Default";
        none[0].land_build_time = none[0].space_build_time = 3.0f;  // not the player's: unused
        RunResult ra, rb;
        const std::vector<NominalSample> a = nominal_run(scaled, ra);
        const std::vector<NominalSample> b = nominal_run(none, rb);
        g_land = false;
        CHECK(ra.decisions == rb.decisions && ra.executed == rb.executed);
        CHECK(a.size() == b.size());
        size_t with_pp = 0, bad = 0;
        float first = 0.0f;
        for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
            if (a[i].serial != b[i].serial || a[i].type != b[i].type || a[i].pp != b[i].pp) {
                ++bad;
                continue;
            }
            if (!a[i].pp) continue;
            ++with_pp;
            if (first == 0.0f) first = b[i].nominal;
            if (!(b[i].nominal >= 1.0f && std::floor(b[i].nominal) == b[i].nominal)) ++bad;  // a sum of 64 / 8 / 1
            if (a[i].nominal != b[i].nominal * m) ++bad;
            if (a[i].allowed != a[i].nominal || b[i].allowed != b[i].nominal) ++bad;
        }
        std::printf("nominal allowed time (%s): %zu goal samples, %zu with a PP (first %.0f s, x %.2f), %zu mismatches\n",
                    land ? "land" : "space", a.size(), with_pp, static_cast<double>(first), static_cast<double>(m), bad);
        CHECK(with_pp > 0 && bad == 0);
    }
}

void test_skirmish() {
    const int32_t frames = 30 * 120;
    const RunResult a = run(frames, 1);
    std::printf("synthetic skirmish: %s, %zu decisions, %zu Lua errors\n", a.summary.c_str(), a.decisions.size(), a.errors.size());
    for (size_t i = 0; i < a.errors.size() && i < 10; ++i) std::printf("  lua error: %s\n", a.errors[i].c_str());
    for (const std::string& s : a.pp_stats) std::printf("  %s\n", s.c_str());
    CHECK(a.errors.empty());
    CHECK(a.opponent0 == 1 && a.opponent1 == 0);
    // Targets: 9 objects (8 units / stations + the pad) + the 4 x 4 CELL grid of AI_SpaceEvaluatorRegionSize 2000.
    CHECK(a.targets0 == 9 + 16);
    CHECK(a.fs0 == 3);  // the station and the pad are not admitted
    CHECK(a.orders > 10 && a.rejected == 0);
    auto has = [&a](const std::string& needle) {
        for (const std::string& d : a.decisions)
            if (d.find(needle) != std::string::npos) return true;
        return false;
    };
    auto exec_has = [&a](const std::string& needle) {
        for (const std::string& d : a.executed)
            if (d.find(needle) != std::string::npos) return true;
        return false;
    };
    CHECK(has("plan ") && has("SYNDESTROY") && has("SYNSWEEP") && has("SYNESCORT"));
    CHECK(has("refused: pad may be occupied"));  // Build_All refusal (host check), no TacticalBuild issued
    CHECK(!exec_has("TacticalBuild"));
    CHECK(exec_has("Reinforce"));
    CHECK(exec_has("Attack") && exec_has("PortExtension"));
    CHECK(a.retreat1);  // Syn_Retreat after 75 s: Withdraw_Units -> Retreat
    // A2 tactical: the first sweep takes the first corvette entry of the pool in pool order (Reinforcement 2.0 beats the
    // free corvettes, AI_GALACTIC_3 §1.4) and drops it with QuickReinforce.
    size_t first_reinforce = a.executed.size();
    for (size_t i = 0; i < a.executed.size() && first_reinforce == a.executed.size(); ++i)
        if (a.executed[i].find("p0 Reinforce") != std::string::npos) first_reinforce = i;
    CHECK(first_reinforce < a.executed.size() && a.executed[first_reinforce].find("key 1001") != std::string::npos);
    const RunResult b = run(frames, 1);
    CHECK(b.crc == a.crc && b.decisions == a.decisions && b.executed == a.executed);
    std::printf("  second run: %s\n", b.crc == a.crc ? "identical" : "DIVERGED");
    // Easy: Space_AI_Goal_Cycle_Sleep_Duration 15 s after the first commit (slot 11).
    const RunResult e = run(300, 0);
    std::printf("  easy: countdown after the first commit %d\n", e.countdown_easy);
    CHECK(e.countdown_easy == 15 * 30);
    const std::string text = golden_text(a);
    const std::string path =
        (g_golden_out.empty() ? std::string(ALAMO_AI_TACTICAL_GOLDEN_DIR) : g_golden_out) + "/ai_tactical_world_crc.txt";
    if (g_write_golden) {
        std::ofstream(std::filesystem::path(path), std::ios::binary) << text;
        std::printf("  wrote %s\n", path.c_str());
    }
}

}  // namespace

namespace {
// AI_GALACTIC_3 §1.11: a skirmish build plan buys its non-UC type through Production at a builder (first the host
// accepts, in the host's order); only the completion signal finishes Produce_Force.
void test_tactical_production() {
    const RunResult r = run(30 * 60, 1, 2);
    auto count = [](const std::vector<std::string>& v, const std::string& needle) {
        size_t n = 0;
        for (const std::string& d : v) n += d.find(needle) != std::string::npos ? 1u : 0u;
        return n;
    };
    size_t accepted = 0, refused = 0;
    for (const std::string& e : r.executed)
        if (e.find("p0 Production type 1") != std::string::npos) ++(e.find("REJECTED") == std::string::npos ? accepted : refused);
    const size_t completed = count(r.decisions, "tf Builder produced Syn_Corvette (signal 0x22)");
    CHECK(count(r.decisions, "tf Builder produced Syn_Corvette") == completed);
    std::printf("tactical production: %zu Production orders accepted, %zu refused at the pad, %u built, %zu signalled completion, "
                "%zu Lua errors\n", accepted, refused, r.built, completed, r.errors.size());
    for (size_t i = 0; i < r.errors.size() && i < 5; ++i) std::printf("  lua error: %s\n", r.errors[i].c_str());
    CHECK(r.errors.empty());
    CHECK(accepted > 0 && refused == accepted);  // the pad (lower id in the list) is tried first every time
    CHECK(r.built > 0 && completed > 0 && completed <= r.built);
    CHECK(count(r.decisions, "in production") > 0);
    const RunResult again = run(30 * 60, 1, 2);
    CHECK(again.crc == r.crc && again.decisions == r.decisions && again.executed == r.executed);
}

// b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §6 "b0138" AI purchase path, §7.3): the plan pays its TacticalBuild net cost
// at the accept (first reserve 0x6c2d60) into an escrow; a TF Build / Build_All match and an accepted Production enqueue
// (0x6c1e80) draw it down by the base price; plan end (0x5f6a50, also at battle end) refunds the rest. Every mode:
// the synthetic battle is a skirmish-like world, the campaign flag plays no part in the rule.
size_t count_lines(const std::vector<std::string>& v, const std::string& needle, const std::string& without = {}) {
    size_t n = 0;
    for (const std::string& d : v) n += d.find(needle) != std::string::npos && (without.empty() || d.find(without) == std::string::npos) ? 1u : 0u;
    return n;
}

void test_pad_escrow() {
    auto amounts = [](const RunResult& r, int32_t player) {
        std::vector<float> v;
        for (const auto& [f, p, a] : r.credit_log)
            if (p == player) v.push_back(a);
        return v;
    };
    // 1. Every pad check refuses (the golden mock): each Syn_Build plan pays the pad price 150 at its accept, never
    //    builds, and gets the 150 back at its end: charge, refund, charge, refund, ...; the account ends where it began.
    {
        const RunResult r = run(30 * 120, 1);
        const std::vector<float> v = amounts(r, 0);
        bool paired = !v.empty() && v.size() % 2 == 0;
        for (size_t i = 0; i < v.size(); ++i) paired = paired && v[i] == (i % 2 == 0 ? -150.0f : 150.0f);
        std::printf("pad escrow (pads refused): %zu credit moves for player 0, account %.0f\n", v.size(), static_cast<double>(r.account0));
        CHECK(paired && r.account0 == 1000.0f);
        CHECK(amounts(r, 1).empty());  // the Rebel has no pad and buys nothing
        CHECK(count_lines(r.decisions, "into its escrow") * 2 == v.size() && count_lines(r.decisions, "refunds its escrow") * 2 == v.size());
        CHECK(!count_lines(r.executed, "TacticalBuild"));
    }
    // 2. The pad check passes: Build_All's match draws the 150 down to 0 before the build, so no refund follows; the
    //    build itself is not charged (the host's contract: TacticalBattle::ai_tactical_build). Player 0 pays once per pad.
    {
        g_pad_ok = true;
        const RunResult r = run(30 * 120, 1);
        g_pad_ok = false;
        const std::vector<float> v = amounts(r, 0);
        const size_t builds = count_lines(r.executed, "p0 TacticalBuild", "REJECTED");
        float sum = 0.0f;
        size_t refunds = 0;
        bool prices = true;
        for (const float a : v) {
            sum += a;
            refunds += a > 0.0f ? 1u : 0u;
            prices = prices && (a == -150.0f || a == 150.0f);
        }
        std::printf("pad escrow (pads open): %zu builds, %zu credit moves (%zu refunds), net %.0f\n", builds, v.size(), refunds,
                    static_cast<double>(sum));
        CHECK(builds > 0 && prices && sum == -150.0f * static_cast<float>(builds));
        CHECK(refunds <= 1);  // only a plan still holding its escrow at the battle end
        CHECK(r.account0 == 1000.0f + sum && r.errors.empty());
    }
    // 3. Skirmish production (variant 2): the plan pays the corvette's tactical price 100 at the accept; the Production
    //    the station accepts draws it (the pad's refusal does not), so the enqueue is not paid a second time.
    {
        const RunResult r = run(30 * 60, 1, 2);
        const std::vector<float> v = amounts(r, 0);
        const size_t accepted = count_lines(r.executed, "p0 Production type 1", "REJECTED");
        float sum = 0.0f;
        bool prices = true;
        for (const float a : v) {
            sum += a;
            prices = prices && (a == -100.0f || a == 100.0f);
        }
        std::printf("production escrow: %zu Production orders accepted, %zu credit moves, net %.0f\n", accepted, v.size(), static_cast<double>(sum));
        CHECK(accepted > 0 && prices && sum == -100.0f * static_cast<float>(accepted));
    }
}


// land TF.Reinforce placement (0x6eaf60, A1_READINGS §30.7 [H]): own / allied live reinforcement points sorted
// stably by their float key, the units (LAST first) one per accepted spot on the r/2 ring of each point in turn.
void test_reinforce_landing() {
    PerceptionWorld w;
    w.players.resize(3);
    w.relation = {0, 1, 0, 1, 0, 1, 0, 1, 0};  // players 0 and 2 allied, 1 hostile to both
    std::vector<TacticalAiObject> facts;
    auto add = [&](int32_t id, int32_t owner, float x, float y, float radius, bool alive) {
        PerceptionObject o;
        o.id = id;
        o.owner = owner;
        o.alive = alive;
        o.position = {x, y, 0.0f};
        w.objects.push_back(o);
        TacticalAiObject a;
        a.applies.reinforcement_enabling_radius = radius;
        facts.push_back(a);
    };
    add(1, 1, 900.0f, 0.0f, 250.0f, true);    // enemy point next to the target: never used
    add(2, 0, 0.0f, 0.0f, 250.0f, true);      // own point, 1000 from the target
    add(3, 2, 500.0f, 400.0f, 250.0f, true);  // allied point, 640 from the target
    add(4, 0, 950.0f, 0.0f, 250.0f, false);   // dead own point
    add(5, 0, 990.0f, 0.0f, 0.0f, true);      // own unit without an enabling radius
    const Vec3f target{1000.0f, 0.0f, 0.0f};
    {
        // Steps 1-3: candidates = own / allied live objects with a radius; default key = 2-D distance (float).
        const std::vector<ReinforcePoint> pts = reinforce_points(w, facts, 0, target);
        CHECK(pts.size() == 2);
        CHECK(pts[0].position.x == 500.0f && pts[0].radius == 250.0f && pts[0].key == std::sqrt(500.0f * 500.0f + 400.0f * 400.0f));
        CHECK(pts[1].position.x == 0.0f && pts[1].key == 1000.0f);
        // Rank: drops the allied point; equal keys keep snapshot order; a failed path (1e18) sorts last.
        int asked = 0;
        const std::vector<ReinforcePoint> ranked = reinforce_points(w, facts, 0, target, [&asked](const Vec3f& pt, float& key) {
            ++asked;
            key = 3.0f;
            return pt.x != 500.0f;
        });
        CHECK(asked == 2 && ranked.size() == 1 && ranked[0].position.x == 0.0f);
        CHECK(reinforce_points(w, facts, 0, target, [](const Vec3f&, float&) { return false; }).empty());
        add(6, 2, -50.0f, 0.0f, 100.0f, true);   // allied: tie with point 3 (key 3) -> after it (snapshot order)
        add(7, 0, 2000.0f, 0.0f, 100.0f, true);  // own: unreachable (1e18) -> last
        const std::vector<ReinforcePoint> mixed = reinforce_points(w, facts, 0, target, [](const Vec3f& pt, float& key) {
            key = pt.x == 2000.0f ? 1.0e18f : pt.x == 0.0f ? 7.0f : 3.0f;
            return true;
        });
        CHECK(mixed.size() == 4 && mixed[0].position.x == 500.0f && mixed[1].position.x == -50.0f && mixed[2].position.x == 0.0f &&
              mixed[3].position.x == 2000.0f);
        w.objects.resize(5);
        facts.resize(5);
    }
    {
        // Step 4 ring: θ += 0.7853982f while θ < 6.2831855f -> nine float steps (the ninth θ = 6.283185 ≈ 2π).
        const std::vector<Vec3f> ring = reinforce_ring({{100.0f, 200.0f, 7.0f}, 40.0f, 0.0f});
        CHECK(ring.size() == 9);
        CHECK(ring[0].x == 120.0f && ring[0].y == 200.0f && ring[0].z == 7.0f);
        CHECK(std::fabs(ring[1].x - (100.0f + 20.0f * 0.70710678f)) < 1e-4f && std::fabs(ring[1].y - (200.0f + 20.0f * 0.70710678f)) < 1e-4f);
        CHECK(std::fabs(ring[2].x - 100.0f) < 1e-4f && std::fabs(ring[2].y - 220.0f) < 1e-4f);
        CHECK(std::fabs(ring[4].x - 80.0f) < 1e-4f && std::fabs(ring[4].y - 200.0f) < 1e-4f);
        CHECK(std::fabs(ring[8].x - 120.0f) < 1e-4f && std::fabs(ring[8].y - 200.0f) < 1e-4f);
    }
    auto unit = [](int32_t key, float pop) {
        TacticalReinforcement r;
        r.key = key;
        r.type = 0;
        r.population = pop;
        return r;
    };
    struct Landed {
        int32_t key;
        Vec3f at;
    };
    const float inf = HUGE_VALF;
    {
        // Spec test (§30.7): two allied points, three pending units -> p1 + r/2 (1, 0), p1 + r/2 (0.7071, 0.7071),
        // p1 + r/2 (0, 1), the LAST unit first.
        const std::vector<ReinforcePoint> pts = reinforce_points(w, facts, 0, target);
        std::vector<TacticalReinforcement> pending = {unit(11, 1.0f), unit(12, 1.0f), unit(13, 1.0f)};
        std::vector<Landed> landed;
        CHECK(reinforce_place(pts, pending, inf, {}, [&landed](const TacticalReinforcement& r, const Vec3f& at) {
            landed.push_back({r.key, at});
            return true;
        }));
        CHECK(pending.empty() && landed.size() == 3);
        const Vec3f p1 = pts[0].position;
        const float h = pts[0].radius * 0.5f;
        CHECK(landed[0].key == 13 && landed[0].at.x == p1.x + h && landed[0].at.y == p1.y);
        CHECK(landed[1].key == 12 && std::fabs(landed[1].at.x - (p1.x + h * 0.70710678f)) < 1e-3f &&
              std::fabs(landed[1].at.y - (p1.y + h * 0.70710678f)) < 1e-3f);
        CHECK(landed[2].key == 11 && std::fabs(landed[2].at.x - p1.x) < 1e-3f && std::fabs(landed[2].at.y - (p1.y + h)) < 1e-3f);
        // Same inputs, same bits (no RNG, no state).
        std::vector<TacticalReinforcement> again = {unit(11, 1.0f), unit(12, 1.0f), unit(13, 1.0f)};
        std::vector<Landed> landed2;
        CHECK(reinforce_place(pts, again, inf, {}, [&landed2](const TacticalReinforcement& r, const Vec3f& at) {
            landed2.push_back({r.key, at});
            return true;
        }));
        CHECK(landed2.size() == 3 && std::memcmp(&landed2[2].at, &landed[2].at, sizeof(Vec3f)) == 0);
    }
    {
        // Cascade: refused spots go on with the same unit; the first point refuses everything -> all land on point 2.
        const std::vector<ReinforcePoint> pts = reinforce_points(w, facts, 0, target);
        std::vector<TacticalReinforcement> pending = {unit(21, 1.0f), unit(22, 1.0f)};
        std::vector<Landed> landed;
        int tries = 0;
        CHECK(reinforce_place(pts, pending, inf, {}, [&](const TacticalReinforcement& r, const Vec3f& at) {
            ++tries;
            if (std::fabs(at.x - pts[0].position.x) <= pts[0].radius) return false;
            landed.push_back({r.key, at});
            return true;
        }));
        CHECK(tries == 9 + 2 && landed.size() == 2 && landed[0].key == 22 && landed[0].at.x == pts[1].position.x + pts[1].radius * 0.5f);
        // A refused spot (the host's land_drop_ok) sends the same unit to the next ring spot: spot 0 refused -> unit 22 at
        // spot 1, unit 21 at spot 2 (one unit per accepted spot).
        const std::vector<Vec3f> ring0 = reinforce_ring(pts[0]);
        std::vector<TacticalReinforcement> two = {unit(23, 1.0f), unit(24, 1.0f)};
        std::vector<Landed> next;
        std::vector<Vec3f> asked_at;
        CHECK(reinforce_place(pts, two, inf, {}, [&](const TacticalReinforcement& r, const Vec3f& at) {
            asked_at.push_back(at);
            if (std::memcmp(&at, &ring0[0], sizeof(Vec3f)) == 0) return false;
            next.push_back({r.key, at});
            return true;
        }));
        CHECK(asked_at.size() == 3 && next.size() == 2);
        CHECK(next[0].key == 24 && std::memcmp(&next[0].at, &ring0[1], sizeof(Vec3f)) == 0);
        CHECK(next[1].key == 23 && std::memcmp(&next[1].at, &ring0[2], sizeof(Vec3f)) == 0);
        // Ten units on one point of nine spots: nine placed, one left -> false.
        std::vector<ReinforcePoint> one = {pts[0]};
        std::vector<TacticalReinforcement> many;
        for (int32_t k = 0; k < 10; ++k) many.push_back(unit(30 + k, 1.0f));
        CHECK(!reinforce_place(one, many, inf, {}, [](const TacticalReinforcement&, const Vec3f&) { return true; }));
        CHECK(many.size() == 1 && many[0].key == 30);
    }
    {
        // Cap read once (remaining 3): unit 44 (pop 1) lands, then the trailing null 43 (popped, removed) and non-fitting
        // 42 (pop 5, popped, kept pending) go; 41 (pop 2) lands; remaining 0 < 1 stops. Not all placed -> false.
        const std::vector<ReinforcePoint> pts = reinforce_points(w, facts, 0, target);
        std::vector<TacticalReinforcement> pending = {unit(40, 1.0f), unit(41, 2.0f), unit(42, 5.0f), unit(43, 1.0f), unit(44, 1.0f)};
        std::vector<int32_t> keys;
        CHECK(!reinforce_place(pts, pending, 3.0f, [](const TacticalReinforcement& r) { return r.key == 43; },
                               [&keys](const TacticalReinforcement& r, const Vec3f&) {
                                   keys.push_back(r.key);
                                   return true;
                               }));
        CHECK(keys == std::vector<int32_t>({44, 41}));
        CHECK(pending.size() == 2 && pending[0].key == 40 && pending[1].key == 42);
        // [port] the trailing pop also runs before the first spot: a non-fitting last unit does not block the others.
        std::vector<TacticalReinforcement> front = {unit(50, 1.0f), unit(51, 9.0f)};
        keys.clear();
        CHECK(!reinforce_place(pts, front, 2.0f, {}, [&keys](const TacticalReinforcement& r, const Vec3f&) {
            keys.push_back(r.key);
            return true;
        }));
        CHECK(keys == std::vector<int32_t>({50}) && front.size() == 1 && front[0].key == 51);
    }
    CHECK(reinforce_points(w, facts, 1, target).size() == 1);  // player 1 owns point 1
    w.objects[0].alive = false;
    CHECK(reinforce_points(w, facts, 1, target).empty());  // no live point of its own or an ally's
    {
        // 0x6bf3d0 (A1_READINGS §28.4): a delivered unit fills the first null slot (a pick of another source) of its type,
        // keeping that slot's task force / team, else it is appended as a FreeStore pick of the given task force.
        auto pick = [](int32_t type, PpSource src, int32_t ref, int32_t tf, int32_t team) {
            TacticalPpPick k;
            k.type = type;
            k.source = src;
            k.ref = ref;
            k.tf = tf;
            k.team = team;
            return k;
        };
        std::vector<TacticalPpPick> picks = {pick(3, PpSource::FreeStore, 10, 0, 0), pick(3, PpSource::Reinforcement, 77, 1, 2),
                                             pick(3, PpSource::Build, 5, 1, 3), pick(4, PpSource::Produce, -1, 0, 1)};
        TacticalPpPick old;
        CHECK(reinforce_join_pp(picks, 900, 3, 1, &old));  // the FreeStore unit 10 is not a null slot; the pool slot is
        CHECK(old.source == PpSource::Reinforcement && old.ref == 77 && old.tf == 1 && old.team == 2);
        CHECK(picks.size() == 4 && picks[1].source == PpSource::FreeStore && picks[1].ref == 900 && picks[1].tf == 1 &&
              picks[1].team == 2 && picks[1].type == 3);
        CHECK(reinforce_join_pp(picks, 901, 3, 0, &old));  // next null slot of type 3: the build pad pick
        CHECK(old.source == PpSource::Build && old.ref == 5 && picks[2].ref == 901 && picks[2].source == PpSource::FreeStore);
        CHECK(!reinforce_join_pp(picks, 902, 3, 0));  // no null slot of type 3 left: appended
        CHECK(picks.size() == 5 && picks[4].type == 3 && picks[4].source == PpSource::FreeStore && picks[4].ref == 902 &&
              picks[4].tf == 0 && picks[4].team == -1);
        CHECK(reinforce_join_pp(picks, 903, 4, 0));  // the type-4 "to be produced" slot
        CHECK(picks[3].ref == 903 && picks[3].source == PpSource::FreeStore && picks[3].team == 1);
        CHECK(!reinforce_join_pp(picks, 904, 9, 2));  // another type: appended
        CHECK(picks.size() == 6 && picks[5].type == 9 && picks[5].tf == 2);
    }
    std::printf("reinforce landing: OK\n");
}
}  // namespace

namespace {
// Script_<File>.Evaluate in the tactical world (AI_GALACTIC_2 §4.4): the shared Data/Scripts/Evaluators VM gets
// PlayerObject / Target (the goal's AI target) and the parameters, Evaluator_Clean_Up runs after each call, a non-number
// result or a missing file fails the equation (so its goal is never proposed), and the run stays deterministic.
void test_script_evaluators() {
    const RunResult r = run(30 * 120, 1, 3);
    auto stat = [&r](const std::string& k) {
        const auto it = r.stats.find(k);
        return it == r.stats.end() ? 0u : it->second;
    };
    std::printf("script evaluators: SynProbe ok %u fail %u, SynNil fail %u, SynMissing missing %u; proposed destroy %u, "
                "retreat %u, sweep %u; %zu Lua errors\n", stat("script evaluator ok SynProbe"), stat("script evaluator FAIL SynProbe"),
                stat("script evaluator FAIL SynNil"), stat("script evaluator missing SynMissing"), stat("~ proposed Syn_Destroy_Desire"),
                stat("~ proposed Syn_Want_Retreat"), stat("~ proposed Syn_Sweep_Desire"), r.errors.size());
    for (size_t i = 0; i < r.errors.size() && i < 5; ++i) std::printf("  lua error: %s\n", r.errors[i].c_str());
    CHECK(r.errors.empty());
    CHECK(stat("script evaluator ok SynProbe") > 0 && stat("script evaluator FAIL SynProbe") == 0);
    CHECK(stat("~ proposed Syn_Destroy_Desire") > 0);  // the probe returned 1: arguments, globals and Target all as specified
    CHECK(stat("script evaluator FAIL SynNil") > 0 && stat("~ proposed Syn_Want_Retreat") == 0);
    CHECK(stat("script evaluator missing SynMissing") > 0 && stat("~ proposed Syn_Sweep_Desire") == 0);
    CHECK(!r.retreat1);
    const RunResult again = run(30 * 120, 1, 3);
    CHECK(again.crc == r.crc && again.decisions == r.decisions && again.executed == r.executed);
}
}  // namespace

namespace {
// ---------------------------------------------------------------- N1 stage 2: save / load mid-battle

enum class SaveProbe { None, Units, Plans, ServiceErrors };

const char* kServiceErrors = R"(
calls = 0
function On_Unit_Service(u)
  calls = calls + 1
  u.Prevent_AI_Usage(true)
  if calls == 3 then error("first failure") end
  if calls == 12 then error("second failure") end
end
)";

// One session of run()'s battle (same data, units, pools and config), stepped by the caller.
struct SaveSession {
    MemoryFiles files;
    AiDefinitions defs;
    EquationSet eqs;
    MemoryFiles type_files;
    objects::ObjectTypeDatabase raw_types;
    objects::GameObjectTypes types;
    objects::IdCounter ids;
    objects::ObjectStore store{g_land ? objects::ModeKind::Land : objects::ModeKind::Space, objects::StoreKind::Primary, types, &ids};
    GameRandom rng{2027u, 5u};
    MockHost host{store, rng};
    std::unique_ptr<TacticalAiWorld> world;

    explicit SaveSession(int variant, SaveProbe probe = SaveProbe::None, bool amortize = false, ParallelFor pf = serial_for,
                         BackgroundStart background = {}) {
        // The store saves type indices guarded by the type count: one bare SpaceUnit per SynType.
        std::string xml = "<SpaceUnits>";
        for (int32_t t = 0; t < tTypes; ++t) xml += "<SpaceUnit Name=\"Syn_Type_" + std::to_string(t) + "\"/>";
        type_files.add("Data\\XML\\GameObjectFiles.xml", "<L><File>SynTypes.xml</File></L>");
        type_files.add("Data\\XML\\SynTypes.xml", xml + "</SpaceUnits>");
        CHECK(raw_types.load(type_files) && types.build(raw_types) && types.size() == static_cast<size_t>(tTypes));
        syn_data(files, defs, eqs, variant == 3);
        // the empty-task-force and ambush plans with Report() a no-op (no Lua error at the end).
        auto quiet = [](const char* text) {
            std::string t = text;
            const std::string from = "function Report(m) error(m) end", to = "function Report(m) end";
            t.replace(t.find(from), from.size(), to);
            return t;
        };
        if (variant == 5) files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", quiet(kPlanEmptyTf));
        if (variant == 6) files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", quiet(kPlanAmbush));
        if (variant == 8) files.add("Data\\Scripts\\AI\\LandMode\\SynLandOnly.lua", quiet(kPlanLanding));  // a1j t01 (g_land)
        if (variant == 11) files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", quiet(kPlanAttackPos));  // mcx6 t06 (g_land)
        if (variant >= 5) files.add("Data\\Scripts\\AI\\SpaceMode\\SynEscort.lua", kPlanEscortOff);
        if (variant == 1) {
            files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", kPlanMagic);
            files.add("Data\\Scripts\\AI\\SpaceMode\\SynSweep.lua", kPlanOpportunity);
        }
        host.emit_opportunity = host.allow_hijack = variant == 1;
        host.ring_test = variant == 4;  // refixf t06
        TacticalAiConfig cfg;
        cfg.mode = g_land ? TacticalMode::Land : TacticalMode::Space;
        cfg.ai_lane = g_ai_lane;  // sp3
        cfg.background = std::move(background);
        cfg.lua_gc_pf = cfg.pf = pf;
        cfg.players = {{0, "SynEmpire", 1}, {1, "SynRebel", 1}};
        // Easy's build time multiplier is read only after a Set_Difficulty (test_set_difficulty_save, #911)
        cfg.difficulties = {{"Easy_Default", 15.0f, 15.0f, 0.67f, 0.75f, 1.5f, 1.5f}, {"Normal_Default", 0.0f, 0.0f, 1.0f, 1.0f}};
        lua::LuaPlayerSetup a, b;
        a.faction = "Empire";
        a.ai = true;
        b.faction = "Rebel";
        b.ai = true;
        cfg.lua_players = {a, b};
        cfg.attacker = 1;
        cfg.defender = 0;
        cfg.map = {-4000.0f, -4000.0f, 4000.0f, 4000.0f};
        cfg.plan_files = tactical_plan_files(TacticalMode::Space, [this](std::string_view glob) {
            const std::string g(glob);
            return files.list(g.substr(0, g.find('*')));
        });
        if (probe == SaveProbe::None) {
            host.spawn_skirmish();
            host.add_skirmish_pools();
        } else {
            host.record_commands = true;
            cfg.amortize_ai = amortize;
            cfg.players.resize(1);
            cfg.plan_files = {"Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua"};
            spawn_probe(probe);
        }
        world = std::make_unique<TacticalAiWorld>(store, &types, &files, rng, defs, eqs, host, cfg);
        CHECK(world->load_plans());
        CHECK(world->start());
    }
    void spawn_probe(SaveProbe probe) {
        if (probe == SaveProbe::Units || probe == SaveProbe::ServiceErrors) {
            for (int i = 0; i < 17; ++i) host.spawn(0, tCorvette, -3000.0f, 100.0f * static_cast<float>(i));
            if (probe == SaveProbe::ServiceErrors) {
                files.add("Data\\Scripts\\FreeStore\\SynTacticalFreeStore.lua", R"(
require("SynBase")
function Base_Definitions() ServiceRate = 100 UnitServiceRate = 2 end
function main() while true do PumpEvents() end end
)" + std::string(kServiceErrors));
                return;
            }
            files.add("Data\\Scripts\\FreeStore\\SynTacticalFreeStore.lua", R"(
require("SynBase")
function Base_Definitions() ServiceRate = 100 UnitServiceRate = 2 end
function main() while true do PumpEvents() end end
function On_Unit_Service(u)
  GameRandom(0, 127)
  u.Attack_Move(u)
end
)");
        } else {
            for (int i = 0; i < 3; ++i) {
                host.spawn(0, tFrigate, -3000.0f, 500.0f * static_cast<float>(i));
                host.spawn(1, tCorvette, 3000.0f, 500.0f * static_cast<float>(i));
            }
            files.add("Data\\Scripts\\AI\\SpaceMode\\SynDestroy.lua", R"(
require("SynAICommands")
ScriptPoolCount = 3
function Definitions()
  Category = "Syn_Destroy_Unit"
  TaskForce = { { "MainForce", "Frigate = 1,1" } }
end
function MainForce_Thread()
  MainForce.Set_As_Goal_System_Removable(false)
  BlockOnCommand(MainForce.Produce_Force())
  local u = MainForce.Get_Unit_Table()[1]
  while true do
    GameRandom(0, 127)
    u.Attack_Move(u)
    PumpEvents()
  end
end
)");
        }
    }
    ~SaveSession() {
        if (world) world->end_battle();
    }
    void step(int32_t f) {
        host.commands_this_tick.clear();
        host.tick(static_cast<uint32_t>(f));
        world->update(f, static_cast<uint32_t>(f));
    }
    uint64_t crc() {
        StateHasher h;
        world->hash(h);
        host.hash(h);
        rng.synced().hash(h);
        return h.digest();
    }
    std::vector<uint8_t> ai_bytes() const {
        ByteWriter w;
        world->write(w);
        return w.bytes();
    }
    // A load as the battle host does it: the object store, the RNG and the host's own state first (its chunks), then
    // the AI chunk + relink().
    bool restore_host(const SaveSession& from) {
        ByteWriter ws, wr;
        from.store.write(ws);
        from.rng.write(wr);
        ByteReader rs(ws.bytes()), rr(wr.bytes());
        const bool s = store.read(rs) && rs.done();
        const bool g = rng.read(rr) && rr.done();
        const bool m = host.copy_state_from(from.host);
        if (!(s && g && m)) std::printf("  restore_host: store %d rng %d host %d\n", s, g, m);
        return s && g && m;
    }
    bool load_ai(std::span<const uint8_t> ai, bool quiet = false) {
        ByteReader ra(ai);
        const bool rd = world->read(ra);
        const bool dn = rd && ra.done();
        const bool rl = dn && world->relink();
        if (!rl && !quiet) std::printf("  load_ai: read %d done %d relink %d (at %zu of %zu)\n", rd, dn, rl, ai.size() - ra.remaining(), ai.size());
        return rl;
    }
};

std::string decision_line(const TacticalAiDecision& d) { return std::to_string(d.frame) + " p" + std::to_string(d.player) + " " + d.text; }

void test_save_load(int variant, int32_t save_at, int32_t frames);

// Each service issues one order from a distinct unit and consumes one synced draw. The decision log
// identifies its source (free-store unit or plan), and the host sees the full command payload.
struct ServiceTick {
    std::vector<std::string> decisions;
    std::vector<commands::EventData> commands;
    SimRng rng;
    uint64_t crc;
    bool operator==(const ServiceTick&) const = default;
};

ServiceTick service_tick(SaveSession& s, int frame) {
    const auto& log = s.world->decision_log();
    const size_t begin = log.size();
    s.step(frame);
    ServiceTick tick{{}, s.host.commands_this_tick, s.rng.synced(), s.crc()};
    for (size_t i = begin; i < log.size(); ++i) tick.decisions.push_back(decision_line(log[i]));
    return tick;
}

void check_service_batch(const ServiceTick& tick, SaveProbe probe, size_t first, size_t count) {
    CHECK(tick.commands.size() == count);
    CHECK(tick.decisions.size() == count);
    for (size_t i = 0; i < tick.decisions.size(); ++i) {
        const std::string id = std::to_string(first + i);
        const std::string source = probe == SaveProbe::Units ? "fs order attack-move Syn_Corvette " + id + " "
                                                             : "plan " + id + " lua order ";
        CHECK(tick.decisions[i].find(source) != std::string::npos);
    }
}

// A Lua order can change membership through the world bridge. Only the planner owns
// reservations, so model that host response against a real free store during dispatch.
void test_service_reservation() {
    SaveSession s(0, SaveProbe::Units);
    TacticalFreeStore fs;
    for (int id = 1; id <= 17; ++id) CHECK(fs.admit(id, tCorvette));
    auto sched = busy_tactical_schedule();
    FreeStoreServiceStep step;
    free_store_service(sched, fs, 63, step);
    CHECK(step.units.size() == 17);
    lua::LuaHost host;
    host.store = &s.store;
    host.types = &s.types;
    lua::ObjectBridge bridge;
    std::vector<int> calls;
    bridge.prevent_ai_usage = [&](objects::ObjectHandle h, bool) {
        calls.push_back(static_cast<int>(s.store.id(h)));
        if (calls.back() == 1) CHECK(fs.reserve(2, 42));
        return lua::PreventAiResult::Done;
    };
    lua::LuaVm vm(host);
    lua::attach_object_bridge(vm, &bridge);
    CHECK(vm.run(kServiceErrors, "reservation"));
    std::vector<std::string> errors;
    const FreeStoreUnitService service{fs, s.store, vm, errors, 0};
    for (int id : step.units) service.dispatch(id);
    CHECK((calls == std::vector<int>{1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17}));
    CHECK(errors.size() == 2 && errors[0].find("first failure") != std::string::npos &&
          errors[1].find("second failure") != std::string::npos);
}

void test_service_callbacks() {
    for (bool sliced : {false, true}) {
        SaveSession s(0, SaveProbe::ServiceErrors, sliced);
        std::vector<int> calls;
        s.world->object_bridge().prevent_ai_usage = [&](objects::ObjectHandle h, bool) {
            calls.push_back(static_cast<int>(s.store.id(h)));
            if (calls.back() == 1) return s.world->prevent_ai_usage(2, 0, true);
            return lua::PreventAiResult::Done;
        };
        const int burst = sliced ? 62 : 61;
        for (int f = 1; f < burst; ++f) s.step(f);
        CHECK(calls.empty());
        s.step(burst);
        if (sliced) {
            CHECK((calls == std::vector<int>{1, 3, 4}));
            const auto errors = s.world->lua_errors();
            CHECK(errors.size() == 1 && errors[0].find("first failure") != std::string::npos);
            for (int extra = 1; extra <= 4; ++extra) s.step(burst + extra);
        }
        CHECK((calls == std::vector<int>{1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17}));
        const auto errors = s.world->lua_errors();
        CHECK(errors.size() == 2 && errors[0].find("first failure") != std::string::npos &&
              errors[1].find("second failure") != std::string::npos);
    }
}

enum class SavePoint { Pending, Drained, Unsliced };

std::vector<ServiceTick> service_continuation(SaveProbe probe, SavePoint point, unsigned workers) {
    const bool units = probe == SaveProbe::Units;
    const bool amortize = point != SavePoint::Unsliced;
    // Execution moves off the planning clock when sliced. By frame 73 all three plan threads
    // have produced their frigate and issue an order every planning period (three frames).
    const int burst = units ? (amortize ? 62 : 61) : 73;
    const size_t total = units ? 17 : 3;
    const size_t batch = amortize ? (units ? 4 : 1) : total;
    const size_t batches = (total + batch - 1) / batch;
    const ParallelFor pf = test::make_thread_parallel_for(workers + 1);
    SaveSession a(0, probe, amortize, pf);
    for (int f = 1; f < burst; ++f) a.step(f);
    std::vector<ServiceTick> trace;
    trace.push_back(service_tick(a, burst));
    CHECK((units ? a.world->free_store_size(0) : a.world->running_plans()) == total);
    check_service_batch(trace.back(), probe, 1, batch);
    const bool drained = point == SavePoint::Drained;
    const int save_at = burst + (drained ? static_cast<int>(batches - 1) : 0);
    if (drained) {
        for (size_t b = 1; b < batches; ++b) {
            trace.push_back(service_tick(a, burst + static_cast<int>(b)));
            check_service_batch(trace.back(), probe, b * batch + 1, std::min(batch, total - b * batch));
        }
    }

    SaveSession b(0, probe, amortize, pf);
    const auto image = a.ai_bytes();
    CHECK(b.restore_host(a) && b.load_ai(image));
    CHECK(b.ai_bytes() == image);
    CHECK(a.crc() == b.crc());
    CHECK(a.rng.synced() == b.rng.synced());
    // Include the next full service so equality cannot pass on idle ticks alone.
    const int end = burst + (units ? 66 : 6);
    size_t later = 0;
    for (int f = save_at + 1; f <= end; ++f) {
        auto x = service_tick(a, f), y = service_tick(b, f);
        if (point == SavePoint::Pending && f > burst && f < burst + static_cast<int>(batches)) {
            const size_t bi = static_cast<size_t>(f - burst);
            check_service_batch(y, probe, bi * batch + 1, std::min(batch, total - bi * batch));
        }
        CHECK(x == y);
        if (f >= burst + static_cast<int>(batches)) later += x.commands.size();
        trace.push_back(std::move(x));
    }
    CHECK(later >= total);
    CHECK(a.world->lua_errors().empty() && b.world->lua_errors().empty());
    return trace;
}

void test_pending_save() {
    for (auto probe : {SaveProbe::Units, SaveProbe::Plans}) {
        for (auto point : {SavePoint::Pending, SavePoint::Drained, SavePoint::Unsliced}) {
            const auto serial = service_continuation(probe, point, 0);
            for (unsigned workers : {1u, 4u, 16u}) CHECK(service_continuation(probe, point, workers) == serial);
        }
    }

    SaveSession a(0, SaveProbe::Units, true);
    for (int f = 1; f <= 62; ++f) a.step(f);
    const auto image = a.ai_bytes();
    const auto crc = a.crc();
    // One AI player. The unit cursor and batch precede the empty plan snapshot (count, cursor, batch).
    const size_t cursor = image.size() - 5 * sizeof(uint32_t);
    auto reject = [&](size_t offset, uint8_t value) {
        auto bad = image;
        bad.at(offset) = value;
        CHECK(!a.load_ai(bad, true));
        CHECK(a.crc() == crc && a.ai_bytes() == image);
    };
    reject(cursor - 4, 16);  // duplicate last ID
    reject(cursor, 17);      // past the last callback
    reject(cursor, 1);       // inside a batch
    reject(cursor + 4, 0);   // no progress

    SaveSession unsliced(0, SaveProbe::Units, false);
    CHECK(unsliced.restore_host(a));
    // Removing just the snapshot must change the CRC even before either world runs a callback.
    auto empty = image;
    empty.resize(cursor - 18 * sizeof(uint32_t));  // remove count and 17 IDs
    empty.resize(empty.size() + 6 * sizeof(uint32_t), 0);  // two empty snapshots
    CHECK(unsliced.load_ai(empty) && unsliced.crc() != crc);
    CHECK(unsliced.load_ai(image));
    CHECK(unsliced.crc() == crc);
    CHECK(service_tick(unsliced, 63).commands.empty());
    // Re-enabling slicing on another load must not revive the discarded callbacks.
    CHECK(a.restore_host(unsliced) && a.load_ai(unsliced.ai_bytes()));
    CHECK(service_tick(a, 64).commands.empty());
}

uint32_t first_u32(const std::vector<uint8_t>& b) {
    return b.size() < 4 ? 0u : static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) | (static_cast<uint32_t>(b[2]) << 16) |
                                   (static_cast<uint32_t>(b[3]) << 24);
}

// sp3 (TacticalAiConfig::ai_lane): an AI-lane world saves its own stream. A lane-on world also accepts
// a lane-off save. A lane-off world refuses a lane-on save.
void test_ai_lane_save() {
    const int32_t save_at = 30 * 35;
    g_ai_lane = false;
    std::vector<uint8_t> off_image;
    uint64_t off_session_draws = 0;
    {
        SaveSession a(0);
        for (int32_t f = 1; f <= save_at; ++f) a.step(f);
        off_image = a.ai_bytes();
        off_session_draws = a.rng.synced().draws();
    }
    CHECK(first_u32(off_image) == 24u);
    g_ai_lane = true;
    test_save_load(1, 30 * 30, 30 * 60);  // round trip and continuation with the lane on (variant 0's corruption offsets are v12's)
    SaveSession a(0);
    for (int32_t f = 1; f <= save_at; ++f) a.step(f);
    const std::vector<uint8_t> on_image = a.ai_bytes();
    CHECK(first_u32(on_image) == 25u);
    // The AI's own draws left the session stream (what remains are the host's).
    CHECK(a.rng.synced().draws() < off_session_draws);
    {
        SaveSession b(0);  // a lane-off image into a lane-on world
        g_ai_lane = false;
        SaveSession from(0);
        for (int32_t f = 1; f <= save_at; ++f) from.step(f);
        CHECK(b.restore_host(from) && b.load_ai(off_image));
        CHECK(first_u32(b.ai_bytes()) == 25u);
    }
    {
        g_ai_lane = false;
        SaveSession c(0);  // a lane-on image is refused by a lane-off world
        CHECK(c.restore_host(a) && !c.load_ai(on_image, true));
    }
    {  // #960: refusal names the chunk, the saved version and the version this lane-off build reads.
        SaveSession d(0);
        SaveSession from(0);
        for (int32_t f = 1; f <= save_at; ++f) from.step(f);
        CHECK(d.restore_host(from));
        std::vector<std::string> warnings;
        log::set_sink([&warnings](log::Level level, std::string_view channel, std::string_view message) {
            if (level == log::Level::Warn && channel == "save") warnings.emplace_back(message);
        });
        bool all_refused = true;
        for (uint8_t v = 12; v <= 23; ++v) {
            std::vector<uint8_t> older = off_image;
            older[0] = v;
            all_refused = !d.load_ai(older, true) && all_refused;
        }
        log::set_sink(nullptr);
        CHECK(all_refused && warnings.size() == 12);
        CHECK(!warnings.empty() && warnings.back().find("battle.ai (TacticalAiWorld) is save version 23") != std::string::npos &&
              warnings.back().find("reads only version 24") != std::string::npos);
        CHECK(d.load_ai(off_image));  // the current image still loads into the same world
    }
    g_ai_lane = false;
    std::printf("sp3 ai_lane save: lane-off image %zu bytes (v12), lane-on %zu bytes (v13); session draws %llu off, %llu on\n",
                off_image.size(), on_image.size(), static_cast<unsigned long long>(off_session_draws),
                static_cast<unsigned long long>(a.rng.synced().draws()));
}

// A battle saved mid-fight (plans running with Lua threads suspended in their task-force loops, task forces holding
// units, free stores, PotentialPlan reservations, the threat grid and leaf cache filled; variant 1 adds opportunity-fire
// subscriptions and HIJACK spawns, variant 3 the Script_ evaluator VMs) is restored into a session rebuilt from the same
// data and continues identically; write -> read -> write gives the same bytes; truncated or corrupted AI chunks are
// refused and leave the reader as it was.
void test_save_load(int variant, int32_t save_at, int32_t frames) {
    SaveSession a(variant);
    for (int32_t f = 1; f <= save_at; ++f) a.step(f);
    const std::vector<uint8_t> image = a.ai_bytes();
    const size_t plans_at_save = a.world->running_plans();
    CHECK(plans_at_save > 0);

    SaveSession b(variant);
    CHECK(b.restore_host(a) && b.load_ai(image));
    const uint64_t crc_at_save = a.crc();
    CHECK(b.crc() == crc_at_save);
    CHECK(b.ai_bytes() == image);  // write -> read -> write
    CHECK(b.world->running_plans() == plans_at_save && b.world->opponent(0) == a.world->opponent(0) &&
          b.world->free_store_size(0) == a.world->free_store_size(0) && b.world->live_targets(1) == a.world->live_targets(1));
    for (int32_t p = 0; p < 2; ++p)
        for (const float x : {-3000.0f, 0.0f, 2900.0f}) CHECK(b.world->point_danger(p, x, 0.0f) == a.world->point_danger(p, x, 0.0f));
    // The rejection reader (variant 0): the other chunks restored, the AI not loaded yet.
    std::unique_ptr<SaveSession> c;
    if (variant == 0) {
        c = std::make_unique<SaveSession>(variant);
        CHECK(c->restore_host(a));
    }

    const size_t exec_at_save = a.host.executed.size();
    const size_t dec_a = a.world->decision_log().size(), dec_b = b.world->decision_log().size();
    int32_t first_diff = -1;
    for (int32_t f = save_at + 1; f <= frames; ++f) {
        a.step(f);
        b.step(f);
        if (first_diff < 0 && a.crc() != b.crc()) first_diff = f;
    }
    CHECK(first_diff < 0);
    CHECK(b.host.executed == a.host.executed && a.host.executed.size() > exec_at_save);
    CHECK(b.host.released == a.host.released && b.host.hijacks == a.host.hijacks && b.host.deaths_ == a.host.deaths_);
    std::vector<std::string> da, db;
    for (size_t i = dec_a; i < a.world->decision_log().size(); ++i) da.push_back(decision_line(a.world->decision_log()[i]));
    for (size_t i = dec_b; i < b.world->decision_log().size(); ++i) db.push_back(decision_line(b.world->decision_log()[i]));
    CHECK(!da.empty() && da == db);
    // lua_errors also lists SCRIPT ERROR lines (not saved: diagnostics); variant 6's empty-task-force / ambush
    // plans make some (Move_To(), bad Prepare_Ambush arguments). No other error.
    auto only_script_errors = [variant](const std::vector<std::string>& e) {
        for (const std::string& x : e)
            if (variant != 6 || x.find("SCRIPT ERROR: ") == std::string::npos) return false;
        return true;
    };
    CHECK(only_script_errors(a.world->lua_errors()) && only_script_errors(b.world->lua_errors()));
    CHECK(b.ai_bytes() == a.ai_bytes());
    std::printf("save / load variant %d: AI chunk %zu bytes at frame %d (%zu plans running); %d frames after the load %s "
                "(%zu orders, %zu decisions)\n", variant, image.size(), save_at, plans_at_save, frames - save_at,
                first_diff < 0 ? "identical" : "DIVERGED", a.host.executed.size() - exec_at_save, da.size());
    if (first_diff >= 0) std::printf("  first CRC difference at frame %d\n", first_diff);
    if (variant != 0) return;

    // Rejection (variant 0): `c` (rebuilt and restored like `b`, AI chunk not read) refuses every truncation and the
    // corruptions below and stays a freshly started world (same CRC and bytes); then the intact image loads.
    const uint64_t fresh_crc = c->crc();
    const std::vector<uint8_t> fresh = c->ai_bytes();
    size_t tried = 0;
    auto rejects = [&](std::span<const uint8_t> data, bool check_bytes) {
        ++tried;
        ByteReader r(data);
        const bool ok = c->world->read(r);
        return !ok && c->crc() == fresh_crc && (!check_bytes || c->ai_bytes() == fresh);
    };
    const size_t n = image.size();
    const size_t stride = std::max<size_t>(1, n / 192);
    bool all = true;
    for (size_t cut = 0; cut < n; cut += cut < 256 ? 1 : stride) all = all && rejects(std::span<const uint8_t>(image.data(), cut), cut % 64 == 0);
    for (size_t cut = n > 64 ? n - 64 : 0; cut < n; ++cut) all = all && rejects(std::span<const uint8_t>(image.data(), cut), false);
    CHECK(all);
    // Header: u32 version, u32 AI player count + one bool each, u32 plan library size, u32 runtime size, u8 mode, i64
    // now, u32 mode frame, i32 current plan, i32 x 4 id counters (next plan first), u64 orders / rejected, the gate.
    const size_t lib_at = 8 + 2, mode_at = lib_at + 8, next_plan_at = mode_at + 1 + 8 + 4 + 4;
    ByteWriter gw;
    AiEnableGate().write(gw);
    const size_t perception_world_at = next_plan_at + 16 + 16 + gw.size();
    auto corrupt = [&](size_t at, std::initializer_list<uint8_t> v) {
        std::vector<uint8_t> bad = image;
        std::copy(v.begin(), v.end(), bad.begin() + static_cast<std::ptrdiff_t>(at));
        return rejects(bad, true);
    };
    CHECK(corrupt(0, {static_cast<uint8_t>(image[0] + 1)}));  // version (a future one)
    CHECK(corrupt(4, {3}));                                  // AI player count
    CHECK(corrupt(8, {7}));                                  // the pattern's first bool
    CHECK(corrupt(9, {0}));                                  // player 1 not an AI player
    CHECK(corrupt(lib_at, {static_cast<uint8_t>(image[lib_at] + 1)}));  // plan library size
    CHECK(corrupt(mode_at, {1}));                            // land instead of space
    CHECK(corrupt(next_plan_at, {0, 0, 0, 0}));              // next plan id 0 (plan ids start at 1)
    CHECK(corrupt(perception_world_at, {9}));                // PerceptionWorld version (2 since a1g t03)
    CHECK(corrupt(perception_world_at + 4, {7}));            // PerceptionWorld mode
    // An empty plan snapshot with a nonzero batch.
    CHECK(corrupt(n - 1, {0x80}));
    std::printf("  rejection: %zu truncated / corrupted AI chunks refused, reader unchanged\n", tried);
    CHECK(c->load_ai(image) && c->crc() == crc_at_save && c->ai_bytes() == image);  // control: the intact image loads
}

// b0147: a battle saved while a plan holds its escrow continues identically (the escrow, net cost and TacticalBuild picks
// are saved: version 20 / 21; the CRC reads them).
void test_escrow_save() {
    SaveSession a(0);
    int32_t save_at = -1;
    for (int32_t f = 1; f <= 30 * 120 && save_at < 0; ++f) {
        a.step(f);
        std::vector<std::string> log;
        for (const TacticalAiDecision& d : a.world->decision_log()) log.push_back(d.text);
        if (count_lines(log, "into its escrow") > count_lines(log, "refunds its escrow")) save_at = f;
    }
    CHECK(save_at > 0);
    if (save_at < 0) return;
    const std::vector<uint8_t> image = a.ai_bytes();
    CHECK(first_u32(image) == 24u);
    SaveSession b(0);
    CHECK(b.restore_host(a) && b.load_ai(image));
    CHECK(b.crc() == a.crc() && b.ai_bytes() == image);
    int32_t first_diff = -1;
    for (int32_t f = save_at + 1; f <= save_at + 600; ++f) {
        a.step(f);
        b.step(f);
        if (first_diff < 0 && a.crc() != b.crc()) first_diff = f;
    }
    a.world->end_battle();
    b.world->end_battle();
    std::printf("escrow save: saved at frame %d holding an escrow, %zu credit moves after 600 frames, %s\n", save_at,
                a.host.credit_log.size(), first_diff < 0 ? "identical" : "DIVERGED");
    CHECK(first_diff < 0 && b.host.credit_log == a.host.credit_log && a.host.credit_log.size() >= 2);
    CHECK(a.host.account[0] == 1000.0f);  // refunded (pads refused)
}

// The damage-tracking store (the host saves it, TacticalAiHost::damage_tracking): round trip, write -> read -> write,
// refused truncations / corruptions leave the store unchanged.
void test_damage_tracking_save() {
    DamageTrackingStore s;
    s.enable(7, 900.0f, 100.0f);
    s.enable(3, 400.0f, 0.0f);
    s.enable(12, 50.0f, 0.0f);
    s.record(7, 20, 15.5f);
    s.record(7, 4, 2.0f);
    s.record(3, 9, 30.0f);
    ByteWriter w;
    s.write(w);
    DamageTrackingStore t;
    t.enable(99, 1.0f, 1.0f);
    ByteReader r(w.bytes());
    CHECK(t.read(r) && r.done());
    StateHasher hs, ht;
    s.hash(hs);
    t.hash(ht);
    CHECK(hs.digest() == ht.digest() && !t.tracks(99) && t.tracks(12));
    ByteWriter again;
    t.write(again);
    CHECK(again.bytes() == w.bytes());
    const std::vector<uint8_t>& img = w.bytes();
    auto rejects = [&t, &ht](std::span<const uint8_t> data) {
        ByteReader rr(data);
        StateHasher h;
        const bool ok = t.read(rr);
        t.hash(h);
        return !ok && h.digest() == ht.digest();
    };
    bool all = true;
    for (size_t cut = 0; cut < img.size(); ++cut) all = all && rejects(std::span<const uint8_t>(img.data(), cut));
    CHECK(all);
    std::vector<uint8_t> bad = img;
    bad[0] = 2;  // version
    CHECK(rejects(bad));
    bad = img;
    bad[8] = 8;  // first victim id 3 -> 8 (> the next one, 7): not ascending
    CHECK(rejects(bad));
    std::printf("save: damage tracking store (%zu bytes) round trip, %zu truncations refused\n", img.size(), img.size());
}

// The AI pipeline's event bus gets a CommandResult per direct order, and nothing subscribes to it or reads it: it must be
// empty after every AI frame however many orders the battle gives. Together with test_save_load (a loaded world, whose
// bus was never saved, continues identically) this is the whole contract of the bus.
// a task force's Attack_Move is ONE PortExtension order carrying all its movable units (MOVEMENT §6.3: one
// coordinator), and Attack_Target(x, "Shield_Generator") orders hard-point type 1 (ref2 = 1 + type) [M: short name form].
// the battle runs the retail goal cadence (TacticalAiConfig::retail_cadence, the default since bkx1 t01);
// it reaches Attack_Target(Shield_Generator) at both difficulties. The earlier [port]-cadence run was dropped: it
// tested the same plan under a knob no host uses.
void test_group_orders() {
    const RunResult r = run(30 * 120, 1, 4);
    size_t groups = 0, single = 0, shield = 0;
    for (const std::string& e : r.executed) {
        if (e.find("PortExtension sub 2 units ") != std::string::npos) {
            const int n = std::atoi(e.c_str() + e.find(" units ") + 7);
            (n >= 2 ? groups : single) += 1;
        }
        if (e.find(" Attack ref2 2") != std::string::npos) ++shield;
    }
    // refixf t06 (AI_TACTICAL §7.4): every space drop passed the host's drop test - a ring point, never behind a station.
    size_t drops = 0, bad_drops = 0, ring_drops = 0;
    for (const std::string& e : r.executed) {
        if (e.find(" Reinforce key ") == std::string::npos || e.find("REJECTED") != std::string::npos) continue;
        const size_t p = e.find(" at ");
        if (p == std::string::npos) continue;
        const int x = std::atoi(e.c_str() + p + 4);
        if (drops++ < 6) std::printf("  %s\n", e.c_str());
        bad_drops += (x < -3200 || x > 3200) ? 1u : 0u;
        ring_drops += ((x >= -3200 && x <= -2900) || (x >= 2900 && x <= 3200)) ? 1u : 0u;  // ring 500 around a station at +-3500
    }
    std::printf("space reinforce ring search: %zu drops (%zu on ring 500 at a station), %zu outside the allowed strip\n", drops, ring_drops,
                bad_drops);
    CHECK(drops > 0 && bad_drops == 0 && ring_drops > 0);
    // a1h t05 (A1_READINGS §32.1): a space delivery only joins the task force. SpaceReinforceBlockStatus's handler
    // (0x723ac0) never calls 0x6bf3d0, so no delivered unit joins a plan's PP (the land path logs "reinforce unit").
    size_t pp_joins = 0;
    for (const std::string& d : r.decisions) pp_joins += d.find(": reinforce unit ") != std::string::npos ? 1u : 0u;
    std::printf("space reinforce: %zu PP joins (0x6bf3d0 is land only)\n", pp_joins);
    CHECK(pp_joins == 0);
    std::printf("group orders: %zu attack-move group orders (2+ units), %zu one-unit, %zu Shield_Generator attacks, %zu Lua errors\n",
                groups, single, shield, r.errors.size());
    for (size_t i = 0; i < r.errors.size() && i < 5; ++i) std::printf("  lua error: %s\n", r.errors[i].c_str());
    CHECK(r.errors.empty());
    CHECK(groups > 0);
    CHECK(shield > 0);
    // Easy (difficulty 0): its own goal-cadence timing, the same orders reached.
    const RunResult easy = run(30 * 120, 0, 4);
    size_t easy_groups = 0, easy_shield = 0;
    for (const std::string& e : easy.executed) {
        if (e.find("PortExtension sub 2 units ") != std::string::npos && std::atoi(e.c_str() + e.find(" units ") + 7) >= 2) ++easy_groups;
        if (e.find(" Attack ref2 2") != std::string::npos) ++easy_shield;
    }
    std::printf("group orders (Easy): %zu attack-move group orders, %zu Shield_Generator attacks, %zu Lua errors\n", easy_groups,
                easy_shield, easy.errors.size());
    CHECK(easy.errors.empty() && easy_groups > 0 && easy_shield > 0);
}

// skm1 t03 (AI_TACTICAL §7.4, 0x6e8620): a space skirmish TF.Reinforce with no live allied DUMMY_STAR_BASE (the host's
// space_reinforce_base_alive false) returns nil: no SpaceReinforceBlockStatus, so no drop is tested or executed. The same
// run with the starbase drops (test_group_orders). The world reports each AI player's build-time multiplier of
// its difficulty adjustment for the tactical build queue (Easy 1.5 / Normal 1.0 in space here).
void test_space_reinforce_needs_starbase() {
    g_no_starbase = true;
    const RunResult r = run(30 * 120, 1, 4);
    g_no_starbase = false;
    size_t drops = 0;
    for (const std::string& e : r.executed) drops += e.find(" Reinforce key ") != std::string::npos ? 1u : 0u;
    size_t refused = 0;
    for (const std::string& d : r.decisions) refused += d.find("Reinforce refused: no allied starbase") != std::string::npos ? 1u : 0u;
    std::printf("space reinforce without a starbase: %zu refusals, %zu drops, %zu Lua errors\n", refused, drops, r.errors.size());
    CHECK(refused > 0 && drops == 0);
    std::vector<TacticalAiDifficulty> diffs(2);
    diffs[0].name = "Easy_Default";
    diffs[0].space_build_time = 1.5f;
    diffs[0].land_build_time = 1.25f;
    diffs[1].name = "Normal_Default";
    g_difficulties = &diffs;
    float easy = -1.0f, normal = -1.0f, none = -1.0f;
    (void)run(3, 0, 0, nullptr, false, [&](int32_t, MockHost&, TacticalAiWorld& world) {
        easy = world.build_time_multiplier(0);
        normal = world.build_time_multiplier(1);
        none = world.build_time_multiplier(5);
    });
    g_difficulties = nullptr;
    std::printf("tactical build-time multiplier: Easy %.2f, Normal %.2f, no AI %.2f\n", static_cast<double>(easy), static_cast<double>(normal),
                static_cast<double>(none));
    CHECK(easy == 1.5f && normal == 1.0f && none == 1.0f);
}

// The Empire's first Report line of a plan (`tag` player=0 ...), and whether every Lua error is a Report line of that tag
// (one per plan VM: the goal system runs the plan more than once) with at least one from the Empire.
std::string report_of(const RunResult& r, const char* tag) {
    const std::string needle = std::string(tag) + " player=0 ";
    for (const std::string& e : r.errors)
        if (e.find(needle) != std::string::npos) return e;
    return {};
}
// lua_errors also lists the plans' "SCRIPT ERROR: ..." lines; those of the plan under test are allowed here
// (the tests count them separately with script_errors()).
bool only_reports(const RunResult& r, const char* tag) {
    size_t mine = 0;
    for (const std::string& e : r.errors) {
        if (e.find("SCRIPT ERROR: ") != std::string::npos) continue;
        if (e.find(std::string(tag) + " player=") == std::string::npos) return false;
        mine += e.find(std::string(tag) + " player=0 ") != std::string::npos ? 1u : 0u;
    }
    return mine > 0;
}
size_t count_reports(const RunResult& r, const char* tag) {
    size_t n = 0;
    for (const std::string& e : r.errors) n += e.find("SCRIPT ERROR: ") == std::string::npos && e.find(std::string(tag) + " player=") != std::string::npos ? 1u : 0u;
    return n;
}
size_t script_errors(const RunResult& r, const std::string& needle) {
    size_t n = 0;
    for (const std::string& e : r.errors) n += e.find("SCRIPT ERROR: " + needle) != std::string::npos ? 1u : 0u;
    return n;
}
size_t count_decisions(const RunResult& r, const std::string& needle) {
    size_t n = 0;
    for (const std::string& d : r.decisions) n += d.find(needle) != std::string::npos ? 1u : 0u;
    return n;
}
int32_t decision_frame(const std::string& line) { return std::atoi(line.c_str()); }

// ref5 t07 (BattleFacts, battle_facts.hpp): the lane-off AI reads its battle live, so an order it gives inside an AI frame
// changes what it reads later in the same frame. Variant 13 (kPlanSameFrame) polls a space Reinforce block twice in one Lua
// run while the population cap leaves room for one corvette per frame (g_room_for_one): the first poll drops a corvette,
// the second sees the new population and drops nothing. The same run with the mock's facts captured once per AI frame
// (g_frame_snapshot: the design t07 rules out for the lane-off AI) drops both - the proof that this test sees a stale read.
struct SameFrameReport {
    int32_t before = -1, one = -1, two = -1;
    bool same = false;
};
SameFrameReport same_frame_report(const RunResult& r) {
    SameFrameReport out;
    const std::string line = report_of(r, "SAMEFRAME");
    const size_t at = line.find("SAMEFRAME player=0 ");
    if (at == std::string::npos) return out;
    int pl = -1, before = -1, one = -1, two = -1;
    char same[8] = {};
    if (std::sscanf(line.c_str() + at, "SAMEFRAME player=%d before=%d one=%d two=%d same=%7s", &pl, &before, &one, &two, same) == 5) {
        out.before = before;
        out.one = one;
        out.two = two;
        out.same = std::strcmp(same, "true") == 0;
    }
    return out;
}
void test_facts_same_frame() {
    auto run_one = [](bool frame_snapshot) {
        g_room_for_one = true;
        g_frame_snapshot = frame_snapshot;
        const RunResult r = run(30 * 60, 1, 13);
        g_room_for_one = g_frame_snapshot = false;
        return same_frame_report(r);
    };
    const SameFrameReport live = run_one(false), snap = run_one(true);
    std::printf("facts in one frame: live %d -> %d -> %d (same frame %d), frame snapshot %d -> %d -> %d (same frame %d)\n", live.before,
                live.one, live.two, live.same ? 1 : 0, snap.before, snap.one, snap.two, snap.same ? 1 : 0);
    CHECK(live.same && live.before >= 0 && live.one == live.before + 1 && live.two == live.one);
    CHECK(snap.same && snap.before >= 0 && snap.one == snap.before + 1 && snap.two == snap.one + 1);
}

// S7 t20 (AI_TACTICAL §7.3.2): the empty task force. 5 frames after MainForce is complete (its Activate_Ability marker),
// every Empire mobile unit dies;
// No_Units_Remaining is queued in the AI frame of the deaths (from the removal signal, not a poll); the plan's override
// keeps the thread alive and it projects from (0, 0, 0), moves (finished at once) and gets nil for the bad Move_To calls.
void test_empty_task_force() {
    int32_t kill_frame = -1;
    const RunResult r = run(30 * 60, 1, 5, nullptr, false, [&kill_frame](int32_t f, MockHost& host, TacticalAiWorld& world) {
        if (kill_frame >= 0) return;
        for (const TacticalAiDecision& d : world.decision_log())
            if (d.player == 0 && d.text.find("tf MainForce activate ability:") != std::string::npos && f >= d.frame + 5) {
                host.kill_mobile(0);
                kill_frame = f;
                break;
            }
    });
    const std::string rep_line = report_of(r, "EMPTYTF");
    if (rep_line.empty())
        for (const std::string& e : r.errors) std::printf("  lua error: %s\n", e.c_str());
    int32_t lost_frame = -1;
    for (const std::string& d : r.decisions)
        if (lost_frame < 0 && d.find("p0 tf MainForce no units remaining") != std::string::npos) lost_frame = decision_frame(d);
    std::printf("empty task force: units killed after frame %d, No_Units_Remaining at frame %d; %s\n", kill_frame, lost_frame,
                rep_line.c_str());
    CHECK(kill_frame > 0 && lost_frame == kill_frame + 1);
    CHECK(rep_line.find("count=0 p=true b=true fin=true n1=nil n2=nil lost=1 dist=true") != std::string::npos);  // dist
    CHECK(only_reports(r, "EMPTYTF"));  // the bad Move_To calls do not unwind
    // their script errors are in lua_errors (one per instance that reported: each plan VM reports once)
    const size_t n_no_dest = script_errors(r, "No destination set for TaskForce MainForce");
    const size_t n_bad_dest = script_errors(r, "Parameter 1 is not a valid destination for TaskForce MainForce");
    std::printf("  script errors: no destination %zu, invalid destination %zu (of %zu lua errors)\n", n_no_dest, n_bad_dest, r.errors.size());
    CHECK(n_no_dest >= 1 && n_no_dest == n_bad_dest);
    CHECK(r.errors.size() == n_no_dest + n_bad_dest + count_reports(r, "EMPTYTF"));
    const RunResult again = run(30 * 60, 1, 5, nullptr, false, [kill_frame](int32_t f, MockHost& host, TacticalAiWorld&) {
        if (f == kill_frame) host.kill_mobile(0);
    });
    CHECK(again.crc == r.crc && again.decisions == r.decisions);
}

// a1k t01 (A1_READINGS §39): variant 9. (1) Collect_All_Free_Units("Corvette") takes only free corvettes (kPlanCollect
// raises "COLLECT took ..." otherwise). (2) A task force's Set_Targeting_Priorities lasts while the unit is a member: every
// unit that carried a plan's set is reported to the host as leaving its task force (0x5ff610) by the end, its script
// record is cleared then, and on the free-store path the leave comes before its unit_released (Active_By_Default) in the
// same frame. (3) Re-plan timing (§39.1): after a DestroyUnit plan ends, its goal is dropped at the next commit and the
// next DestroyUnit plan of the player starts at most two commits later (Normal: no sleep after a commit, so within about
// two proposal passes); Easy (15 s sleep after each commit) re-plans later than Normal.
// (2) and (3) in full at the original planning timing (no stagger, synced PotentialPlan draws: §39.1 is the original's
// cadence). At the port's default timing plans start later, so a unit may still be a member at the end
// and Easy may not re-plan within the run: there a leave and a cleared record still go together, unit by unit.
struct ReplanTimeline {
    RunResult r;
    std::vector<int32_t> commits;              // player 0's commit frames
    std::map<int32_t, int32_t> set_first;      // object id -> first frame it carried a plan's set
    std::map<int32_t, int32_t> cleared;        // object id -> first later frame its record was empty again
    std::map<int32_t, bool> set_at_end;        // object id -> its record held a set on the last frame
    std::vector<std::pair<int32_t, int32_t>> gaps;  // (plan end frame, next DestroyUnit start frame) of player 0
};
ReplanTimeline replan_run(int32_t difficulty0, int32_t frames, bool original_timing) {
    ReplanTimeline t;
    uint32_t seen = 0;
    g_original_timing = original_timing;
    t.r = run(frames, difficulty0, 9, nullptr, false, [&t, &seen](int32_t f, MockHost& host, TacticalAiWorld& world) {
        if (const AiContext* c = world.context(0); c && c->goals.commits() != seen) {
            seen = c->goals.commits();
            t.commits.push_back(f);
        }
        for (const MockUnit& u : host.units_) {
            const lua::ScriptObjectState* s = world.object_bridge().find_state(static_cast<objects::ObjectId>(u.id));
            const bool set = s && !s->targeting_priorities.empty();
            if (set && !t.set_first.count(u.id)) t.set_first[u.id] = f;
            if (!set && t.set_first.count(u.id) && !t.cleared.count(u.id)) t.cleared[u.id] = f;
            if (set && t.cleared.count(u.id) && t.cleared[u.id] < t.set_first[u.id]) t.cleared.erase(u.id);
            t.set_at_end[u.id] = set;
        }
    });
    g_original_timing = false;
    int32_t ended = -1;
    for (const std::string& d : t.r.decisions) {
        if (d.find(" p0 plan ") == std::string::npos || d.find(" SYNDESTROY ") == std::string::npos) continue;
        if (d.find(" ended ") != std::string::npos) ended = decision_frame(d);
        else if (d.find(" for Syn_Destroy_Unit") != std::string::npos && ended >= 0) {
            t.gaps.emplace_back(ended, decision_frame(d));
            ended = -1;
        }
    }
    return t;
}
struct LeaveCounts {
    size_t carried = 0, left = 0, cleared = 0, ordered = 0, releases = 0;
    size_t paired = 0;  // units whose leave and cleared record agree (no clear without a leave, no leave without a clear)
};
LeaveCounts leave_counts(const ReplanTimeline& n) {
    LeaveCounts c;
    for (const auto& [id, first] : n.set_first) {
        ++c.carried;
        bool saw_left = false;
        for (size_t i = 0; i < n.r.calls.size(); ++i) {
            const auto& [frame, obj, kind] = n.r.calls[i];
            if (obj != id || static_cast<int32_t>(frame) < first) continue;
            if (kind == 0) saw_left = true;
            if (kind == 1 + static_cast<int32_t>(TacticalAiHost::UnitRelease::TaskForce)) {
                ++c.releases;
                // the leave of the same unit in the same frame came first
                bool before = false;
                for (size_t j = 0; j < i; ++j)
                    before = before || (std::get<0>(n.r.calls[j]) == frame && std::get<1>(n.r.calls[j]) == obj && std::get<2>(n.r.calls[j]) == 0);
                c.ordered += before ? 1u : 0u;
            }
        }
        const auto cl = n.cleared.find(id);
        const bool was_cleared = cl != n.cleared.end() && cl->second > first;
        const auto e = n.set_at_end.find(id);
        const bool still_set = e != n.set_at_end.end() && e->second;
        c.left += saw_left ? 1u : 0u;
        c.cleared += was_cleared ? 1u : 0u;
        // a unit that left had its record cleared (a later plan may set it again); one that has not left still carries its set
        c.paired += saw_left ? (was_cleared ? 1u : 0u) : (!was_cleared && still_set ? 1u : 0u);
    }
    return c;
}
void test_replan_and_priority_lifetime() {
    // the original planning timing: (1), (2) and (3) in full
    const ReplanTimeline n = replan_run(1, 30 * 120, true);
    for (const std::string& e : n.r.errors) std::printf("  lua error: %s\n", e.c_str());
    CHECK(script_errors(n.r, "COLLECT took") == 0);
    CHECK(n.r.errors.empty());
    const LeaveCounts c = leave_counts(n);
    // (3) re-plan timing
    int32_t worst_commits = 0, worst_frames = 0;
    for (const auto& [end, start] : n.gaps) {
        int32_t k = 0;
        for (const int32_t cm : n.commits) k += cm > end && cm <= start ? 1 : 0;
        worst_commits = std::max(worst_commits, k);
        worst_frames = std::max(worst_frames, start - end);
    }
    const ReplanTimeline e = replan_run(0, 30 * 120, true);
    int32_t easy_frames = 0;
    for (const auto& [end, start] : e.gaps) easy_frames = std::max(easy_frames, start - end);
    std::printf("re-plan / priority lifetime: %zu units carried a plan's set, %zu left their task force, %zu cleared, %zu of %zu "
                "free-store releases after the leave; %zu re-plans (Normal), worst %d frames / %d commits (Easy: %zu, worst %d "
                "frames); %zu commits\n", c.carried, c.left, c.cleared, c.ordered, c.releases, n.gaps.size(), worst_frames,
                worst_commits, e.gaps.size(), easy_frames, n.commits.size());
    CHECK(c.carried >= 2);  // a frigate (Syn_Destroy_Set) and a corvette (Syn_Sweep_Set)
    CHECK(c.left == c.carried && c.cleared == c.carried && c.paired == c.carried);
    CHECK(c.releases > 0 && c.ordered == c.releases);
    CHECK(n.gaps.size() >= 2);
    CHECK(worst_commits >= 1 && worst_commits <= 2);
    CHECK(!e.gaps.empty() && easy_frames > worst_frames);
    const ReplanTimeline again = replan_run(1, 30 * 120, true);
    CHECK(again.r.crc == n.r.crc && again.r.calls == n.r.calls);
    // the port's default timing: (1), and (2) unit by unit (a unit may still be a member at the end)
    const ReplanTimeline d = replan_run(1, 30 * 120, false);
    CHECK(script_errors(d.r, "COLLECT took") == 0);
    CHECK(d.r.errors.empty());
    const LeaveCounts dc = leave_counts(d);
    std::printf("  default timing: %zu carried a set, %zu left (and cleared: %zu), %zu still members; %zu of %zu releases after "
                "the leave; %zu re-plans\n", dc.carried, dc.left, dc.cleared, dc.carried - dc.left, dc.ordered, dc.releases,
                d.gaps.size());
    CHECK(dc.carried >= 2 && dc.left >= 1);
    CHECK(dc.paired == dc.carried);
    CHECK(dc.releases > 0 && dc.ordered == dc.releases);
    CHECK(!d.gaps.empty());
}

// S7 t21 (AI_TACTICAL §7.3.1): Prepare_Ambush through the space task force. The first ambush order goes to the target's
// position - 1000 x facing (+x: "back" = -x), every unit of the force; while flying it re-plans (> 150 frames since
// the last plan, polled by BlockOnCommand); the block finishes (movement finished for every mover, or a death rule).
// under the retail goal cadence (the default since bkx1 t01) an Empire instance's movers arrive
// (Unit_Move_Finished) before its report; the earlier [port]-cadence run was dropped.
void test_prepare_ambush() {
    bool checked = false, point_ok = false;
    const RunResult r = run(30 * 120, 1, 6, nullptr, false, [&](int32_t, MockHost& host, TacticalAiWorld& world) {
        if (checked) return;
        for (const TacticalAiDecision& d : world.decision_log()) {
            const size_t at = d.text.find("tf MainForce ambush on ");
            if (d.player != 0 || at == std::string::npos) continue;
            int target = -1, n = 0;
            double x = 0.0, y = 0.0;
            if (std::sscanf(d.text.c_str() + at, "tf MainForce ambush on %d %d units -> (%lf, %lf)", &target, &n, &x, &y) == 4)
                if (const MockUnit* t = host.unit(target))
                    point_ok = std::fabs(x - (static_cast<double>(t->pos.x) - 1000.0)) < 1.0 &&
                               std::fabs(y - static_cast<double>(t->pos.y)) < 1.0 && n > 0;
            checked = true;
            break;
        }
    });
    const std::string rep_line = report_of(r, "AMBUSH");
    const size_t replans = count_decisions(r, "ambush re-plan on");
    std::printf("prepare ambush: point %d, %zu re-plans, no-point decisions %zu; %s\n", point_ok, replans,
                count_decisions(r, "ambush: no point"), rep_line.c_str());
    CHECK(checked && point_ok);
    CHECK(replans > 0);
    // every ambush group move (first plan and re-plans) carries the tolerance (Lua MoveTo group order, threshold T)
    CHECK(count_decisions(r, "ambush on ") + replans == count_decisions(r, " threat 1e+09"));
    CHECK(count_decisions(r, "p0 tf MainForce ambush: no point") >= 1);  // the "front" call with tolerance -1
    CHECK(rep_line.find("errors=true nopoint=true imm=false fin=true") != std::string::npos);
    CHECK(only_reports(r, "AMBUSH"));
    // the four argument errors are script errors counted in lua_errors (per reporting instance). An instance whose
    // target died during the block gets "Target object is already dead" for the calls that take the target.
    const size_t n_amb = script_errors(r, "Invalid number of parameters") + script_errors(r, "Unrecognized direction sideways") +
                         script_errors(r, "Parameter 3 is not a positive number") +
                         script_errors(r, "Parameter 1 is not a game object or an AI target") +
                         script_errors(r, "Target object is already dead");
    std::printf("  ambush script errors %zu, reports %zu\n", n_amb, count_reports(r, "AMBUSH"));
    CHECK(n_amb >= 4 && n_amb % 4 == 0);
    bool arrived = false;  // an Empire instance saw its movers arrive (Unit_Move_Finished from the ambush block)
    for (const std::string& e : r.errors)
        arrived = arrived || (e.find("AMBUSH player=0 ") != std::string::npos && e.find(" moved=0") == std::string::npos);
    CHECK(arrived);
    const RunResult again = run(30 * 120, 1, 6);
    CHECK(again.crc == r.crc && again.decisions == r.decisions);
}

// S7 t33 (AI_TACTICAL §7.3.1, §7.3 table): the variant-6 plans in a land battle (no reinforcement pool: the task forces take
// the free-store units). The land TF.Move_To(Target, 5000) passes its threat tolerance to the group move (Lua MoveTo order
// with the threshold), and the land Prepare_Ambush(Target, "BACK", 1000, 1e9) moves the force to the target's position -
// 1000 x facing (+x) with the tolerance, in the same AI frame as the Move_To (to the target's position). Deterministic.
void test_prepare_ambush_land() {
    g_land = true;
    const RunResult r = run(30 * 120, 1, 6);
    const RunResult again = run(30 * 120, 1, 6);
    g_land = false;
    struct Move {
        int32_t frame = -1;
        std::string player;
        double x = 0.0, y = 0.0;
    };
    const auto moves_with = [&r](const char* threat) {
        std::vector<Move> out;
        for (const std::string& d : r.decisions) {
            if (d.find(" order tf MainForce move ") == std::string::npos || d.find(threat) == std::string::npos) continue;
            Move m;
            m.frame = decision_frame(d);
            m.player = d.substr(d.find(' ') + 1, 2);
            const size_t at = d.find("-> (");
            if (at == std::string::npos || std::sscanf(d.c_str() + at, "-> (%lf, %lf)", &m.x, &m.y) != 2) continue;
            out.push_back(m);
        }
        return out;
    };
    const std::vector<Move> to_target = moves_with(" threat 5000"), ambush = moves_with(" threat 1e+09");
    size_t paired = 0;
    for (const Move& m : to_target)
        for (const Move& a : ambush)
            if (a.frame == m.frame && a.player == m.player && std::fabs(a.x - (m.x - 1000.0)) < 1.0 && std::fabs(a.y - m.y) < 1.0) ++paired;
    const std::string rep_line = report_of(r, "AMBUSH");
    std::printf("prepare ambush (land): Move_To with the tolerance %zu, ambush moves %zu, paired (target - 1000 x) %zu; %s\n",
                to_target.size(), ambush.size(), paired, rep_line.c_str());
    CHECK(!to_target.empty() && !ambush.empty() && paired >= 1);
    // The script reaches its report in some instance (either player: which one gets there within 120 s follows the
    // battle), and every non-script error is such a report.
    std::string any_rep;
    for (const std::string& e : r.errors)
        if (any_rep.empty() && e.find("SCRIPT ERROR: ") == std::string::npos && e.find("AMBUSH player=") != std::string::npos) any_rep = e;
    CHECK(any_rep.find("errors=true") != std::string::npos && count_reports(r, "AMBUSH") + script_errors(r, "") == r.errors.size());
    CHECK(again.crc == r.crc && again.decisions == r.decisions);
}

// S7 t15 A1: the task-force Activate_Ability's AbilityBlockStatus and plan event 19. The frigates fail (no SPRINT):
// their Unit_Ability_Finished is queued at once; the corvettes activated, so the block waits until the host reports
// signal 0x29 for them (60 frames after the activation; a signal for a frigate or an enemy changes nothing).
void test_ability_finished() {
    int32_t act_frame = -1;
    size_t activated = 0, failed = 0;
    std::vector<int32_t> corvettes;
    const RunResult r = run(30 * 60, 1, 7, nullptr, false, [&](int32_t f, MockHost& host, TacticalAiWorld& world) {
        if (act_frame < 0) {
            for (const TacticalAiDecision& d : world.decision_log())
                if (d.player == 0 && d.text.find("tf MainForce activate ability: ") != std::string::npos) {
                    size_t a = 0, b = 0;
                    if (std::sscanf(d.text.c_str() + d.text.find(": ") + 2, "%zu activated, %zu failed", &a, &b) == 2 && a > 0) {
                        act_frame = static_cast<int32_t>(d.frame);
                        activated = a;
                        failed = b;
                        break;
                    }
                }
            return;
        }
        if (f == act_frame + 30) {  // unrelated ids first: an enemy unit and a frigate of the force
            for (const MockUnit& u : host.units_)
                if ((u.owner == 1 && u.type == tStation) || (u.owner == 0 && u.type == tFrigate)) host.ability_signals.push_back(u.id);
        }
        if (f == act_frame + 60)
            for (const MockUnit& u : host.units_)
                if (u.owner == 0 && u.type == tCorvette) {
                    host.ability_signals.push_back(u.id);
                    corvettes.push_back(u.id);
                }
    });
    const std::string rep_line = report_of(r, "ABILITY");
    std::printf("ability finished: activated %zu failed %zu at frame %d; %s\n", activated, failed, act_frame, rep_line.c_str());
    CHECK(act_frame > 0 && activated > 0 && failed > 0);
    CHECK(rep_line.find("imm=false queued=0 fin=true") != std::string::npos && only_reports(r, "ABILITY"));  // queued events run at the next PumpEvents
    // events: the failed frigates (queued at once), the frigates' unrelated signals at +30 (raised: they are TF members),
    // and the corvettes' signals at +60; the decision log has the signalled ones (the queued ones are in "activate ability").
    char want[64];
    std::snprintf(want, sizeof want, "events=%zu", failed * 2 + activated);
    CHECK(rep_line.find(want) != std::string::npos);
    CHECK(count_decisions(r, "p0 event Unit_Ability_Finished (tf MainForce)") >= failed + activated);
}

// S7 t26 (AI_TACTICAL §7.3.3 item 2): signal 0xb (a new order replaces the unit's order: TacticalAiWorld::order_replaced,
// raised by the host when it executes an order) ends the task-force AbilityBlockStatus count of that unit like 0x29, but
// raises no Unit_Ability_Finished. 20 frames after the activation the corvettes get a new order: the block finishes with
// only the failed frigates' queued events. A 0xb before the activation (the activation's own) does not count.
// a1j t01 (A1_READINGS §36): land TF.Reinforce with landings (variant 8). The ReinforceBlockStatus stays unfinished until
// the landing's signal 0x19 record (kLandingDelay frames after the order), then the unit is in the task force and the
// block's Result is the placement result. lost: the landing dies before its unit is out (the host's record without
// units, TacticalBattle's detach rule): the block still finishes and the task force gains nothing.
void test_landing_wait(bool lost) {
    g_land = true;
    g_landing = lost ? 2 : 1;
    // under the retail contrast rules MainForce is accepted only after the free units fought (one of them dies
    // during the wait at the cap 6); with room for 10 its force is all pool landings, so the counts measure only them.
    g_pop_cap = 10.0f;
    const RunResult r = run(30 * 60, 1, 8);
    g_pop_cap = 6.0f;
    g_land = false;
    g_landing = 0;
    const std::string rep_line = report_of(r, "LANDING");
    int polls = -1, before = -1, after = -1;
    double waited = -1.0;
    char result[16] = {};
    if (!rep_line.empty())
        std::sscanf(rep_line.c_str() + rep_line.find("LANDING"), "LANDING player=0 polls=%d waited=%lf before=%d after=%d result=%15s", &polls,
                    &waited, &before, &after, result);
    int32_t order_frame = -1, unload_frame = -1;
    for (const std::string& d : r.decisions) {
        if (order_frame < 0 && d.find(" p0 order skirmish reinforce ") != std::string::npos && d.find("(tf MainForce)") != std::string::npos)
            order_frame = decision_frame(d);
        if (unload_frame < 0 && d.find(" p0 tf MainForce: reinforcements unloaded ") != std::string::npos) unload_frame = decision_frame(d);
    }
    std::printf("landing wait (%s): order at %d, unloaded at %d; %s\n", lost ? "lost" : "unloaded", order_frame, unload_frame, rep_line.c_str());
    CHECK(only_reports(r, "LANDING"));
    CHECK(order_frame > 0 && unload_frame == order_frame + static_cast<int32_t>(kLandingDelay));
    CHECK(polls > 0 && waited >= static_cast<double>(kLandingDelay) / 30.0 - 0.1);
    CHECK(before >= 0 && (lost ? after == before : after > before));
    CHECK(std::string(result) == "true" || std::string(result) == "false");
    CHECK(count_decisions(r, lost ? "(0 units, 0 in flight)" : "(1 units, 0 in flight)") >= 1);
}

// save / load with a landing in flight (the status's landings and saved removable flag, the mock's landing).
void test_landing_save() {
    g_land = true;
    g_landing = 1;
    int32_t save_at = -1;
    {
        SaveSession probe(8);
        for (int32_t f = 1; f <= 30 * 60 && save_at < 0; ++f) {
            probe.step(f);
            if (!probe.host.landings_.empty()) save_at = f + static_cast<int32_t>(kLandingDelay) / 2;
        }
    }
    CHECK(save_at > 0);
    if (save_at > 0) test_save_load(8, save_at, save_at + 300);
    g_land = false;
    g_landing = 0;
}

// save / load with slot-10 solves pending (a slice's PotentialPlan solves started, applied on the next frame):
// the AI chunk carries the pending goals and the solves' results; the loaded run continues identically.
void test_pp_pending_save() {
    int32_t save_at = -1;
    {
        SaveSession probe(0);
        for (int32_t f = 1; f <= 30 * 60 && save_at < 0; ++f) {
            probe.step(f);
            for (int32_t p = 0; p < 2 && save_at < 0; ++p) {
                const AiContext* c = probe.world->context(p);
                if (c && c->goals.accept_pending() && probe.world->running_plans() > 0) save_at = f;
            }
        }
    }
    CHECK(save_at > 0);
    if (save_at > 0) test_save_load(0, save_at, save_at + 30 * 30);
}

// #2154: a world that is destroyed, or loads a save, while a planner solve runs. The solve here starts only when it is
// waited for, as on a busy machine; the world must wait before it takes anything apart.
void test_end_during_solve(bool load) {
    bool ending = false;
    int waited = 0;  // since `ending`; the solve is the first job waited for (a closed VM's free may follow)
    const TacticalAiWorld* world = nullptr;
    const auto pending = [&world] {
        for (int32_t p = 0; p < 2; ++p)
            if (const AiContext* c = world->context(p); c && c->goals.accept_pending()) return true;
        return false;
    };
    const BackgroundStart late = [&](std::function<void()> work) {
        return [&, work = std::move(work)] {
            if (ending && ++waited == 1) CHECK(pending() && !world->world().types.empty());
            work();
        };
    };
    SaveSession s(0, SaveProbe::None, false, serial_for, late);
    world = s.world.get();
    for (int32_t f = 1; f <= 30 * 60 && !pending(); ++f) s.step(f);
    CHECK(pending());
    ending = true;
    if (load) {
        SaveSession saved(0);
        for (int32_t f = 1; f <= 30; ++f) saved.step(f);
        CHECK(s.restore_host(saved) && s.load_ai(saved.ai_bytes()));
    } else {
        s.world.reset();
    }
    CHECK(waited > 0);
}

void test_ability_order_replaced() {
    int32_t act_frame = -1;
    size_t activated = 0, failed = 0;
    const RunResult r = run(30 * 60, 1, 7, nullptr, false, [&](int32_t f, MockHost& host, TacticalAiWorld& world) {
        if (act_frame < 0) {
            for (const TacticalAiDecision& d : world.decision_log())
                if (d.player == 0 && d.text.find("tf MainForce activate ability: ") != std::string::npos) {
                    size_t a = 0, b = 0;
                    if (std::sscanf(d.text.c_str() + d.text.find(": ") + 2, "%zu activated, %zu failed", &a, &b) == 2 && a > 0) {
                        act_frame = static_cast<int32_t>(d.frame);
                        activated = a;
                        failed = b;
                        break;
                    }
                }
            return;
        }
        if (f == act_frame + 20)
            for (const MockUnit& u : host.units_)
                if (u.owner == 0 && u.type == tCorvette) world.order_replaced(u.id);
    });
    const std::string rep_line = report_of(r, "ABILITY");
    std::printf("ability block, order replaced: activated %zu failed %zu at frame %d; %s\n", activated, failed, act_frame, rep_line.c_str());
    CHECK(act_frame > 0 && activated > 0 && failed > 0);
    char want[96];
    std::snprintf(want, sizeof want, "imm=false queued=0 fin=true events=%zu", failed);  // no event for the 0xb units
    CHECK(rep_line.find(want) != std::string::npos && only_reports(r, "ABILITY"));
    CHECK(count_decisions(r, "p0 event Unit_Ability_Finished (tf MainForce)") == 0);
}

// aitac t01 (SIM_PARALLEL_DESIGN 11.5): the story session's world reaches the tactical AI - its Suspend_AI pauses the AI
// (no order while suspended), its Purge_Goals ends the player's running plans and its GiveDesireBonus requests are taken
// (the story world's queues are drained; one for a player without a tactical AI is dropped).
void test_story_world() {
    lua::LuaPlayerWorld story;  // outlives the AI world (run() ends the battle before it returns)
    uint64_t orders_suspended = 0, orders_resumed = 0;
    size_t plans_before = 0, plans_at_drain = 0;
    int32_t drained_at = -1;
    run(30 * 60, 1, 0, nullptr, false, [&](int32_t f, MockHost&, TacticalAiWorld& world) {
        if (f == 1) {
            world.attach_story_world(&story);
            CHECK(world.context(0) && world.context(0)->goals.config().like_sets);  // Is_Like in the battle goals
        }
        if (f == 600) {
            story.set_ai_suspended(true);
            orders_suspended = world.orders_issued();
        }
        if (f == 1200) {
            orders_resumed = world.orders_issued();
            story.set_ai_suspended(false);
            plans_before = world.running_plans();
            story.purge_goal_requests.push_back(0);
            lua::DesireBonusRequest r;
            r.player = 7;  // no tactical AI
            r.goal = "Syn_Goal";
            r.bonus = 1.0;
            story.desire_bonuses.push_back(r);
        }
        if (f > 1200 && drained_at < 0 && story.purge_goal_requests.empty() && story.desire_bonuses.empty()) {
            drained_at = f;
            plans_at_drain = world.running_plans();
        }
    });
    std::printf("story world: orders %llu at the suspend, %llu at the resume; plans %zu before the purge, %zu after (frame %d)\n",
                static_cast<unsigned long long>(orders_suspended), static_cast<unsigned long long>(orders_resumed), plans_before,
                plans_at_drain, drained_at);
    CHECK(orders_suspended > 0 && orders_resumed == orders_suspended);
    CHECK(drained_at > 1200 && drained_at <= 1230);
    CHECK(plans_before > 0 && plans_at_drain < plans_before);
}

// aitac t07 (L1_S4_REMAINING §2.3.1): Explore_Area picks a fogged threat cell of the target's area (a unit target: the square
// of half-side its max attack range; every cell never seen, so the first in scan order) and moves the task force there; with
// nothing fogged no cell qualifies and the block finishes at once with true, no move.
void test_explore_area() {
    const RunResult clear = run(30 * 40, 1, 12);
    g_explore_fog = true;
    const RunResult fog = run(30 * 40, 1, 12);
    g_explore_fog = false;
    std::string rep;
    for (const std::string& e : clear.errors)
        if (rep.empty() && e.find("EXRESULT player=") != std::string::npos) rep = e;
    const size_t moves_clear = count_decisions(clear, "explore area to ("), moves_fog = count_decisions(fog, "explore area to (");
    std::printf("explore area: no fog %zu move(s), %s; all fogged %zu move(s)\n", moves_clear, rep.empty() ? "(no report)" : rep.c_str(),
                moves_fog);
    CHECK(moves_clear == 0 && rep.find("res=true") != std::string::npos);
    CHECK(moves_fog >= 1);
}

// #1403 (0x69b670): EvaluateTypeList in a tactical plan answers from the perception grid's cells at the enemy unit target's
// location, and an absent category (Infantry) is false. Before #1403 only the target object itself was tested; in this
// skirmish the first target is a corvette with an enemy frigate in its cells, so the frigate entry is true although the
// target object is not a frigate (the unit near the target decides, not the target alone).
void test_evaluate_type_list() {
    const RunResult r = run(30 * 20, 1, 14);
    std::string rep;
    for (const std::string& e : r.errors)
        if (rep.empty() && e.find("ETLRESULT") != std::string::npos) rep = e;
    std::printf("evaluate type list: %s\n", rep.empty() ? "(no report)" : rep.c_str());
    const bool corvette = rep.find("type=SYN_CORVETTE") != std::string::npos;
    CHECK(corvette || rep.find("type=SYN_FRIGATE") != std::string::npos);
    CHECK(rep.find(corvette ? "frigate=true" : "corvette=true") != std::string::npos);  // a type other than the target's
    CHECK(rep.find("infantry=false") != std::string::npos);
}

// S7 t27 (AI_TACTICAL §7.3.3 item 5): the land Prepare_Ambush step = Land_FOW_Reveal_Range x weather sight factor (not a
// terrain factor), else the max attack range; <= 0 -> no walk.
// S7 t26 (AI_TACTICAL §7.3.3 item 4): No_Units_Remaining fires when every remaining entry is a hero / special weapon.
// MainForce (the frigate and both corvettes) loses its corvettes: with Syn_Frigate Is_Named_Hero the event fires in the
// AI frame of the deaths; without the flag the frigate keeps the task force and nothing fires.
void test_no_units_remaining_heroes() {
    const auto kill_corvettes = [](int32_t& kill_frame) {
        return [&kill_frame](int32_t f, MockHost& host, TacticalAiWorld& world) {
            if (kill_frame >= 0) return;
            for (const TacticalAiDecision& d : world.decision_log())
                if (d.player == 0 && d.text.find("tf MainForce activate ability:") != std::string::npos && f >= d.frame + 5) {
                    host.kill_type(0, tCorvette);
                    kill_frame = f;
                    break;
                }
        };
    };
    int32_t k_plain = -1, k_hero = -1;
    g_hero_team = true;
    const RunResult plain = run(30 * 20, 1, 5, nullptr, false, kill_corvettes(k_plain));
    g_hero_frigate = true;
    const RunResult hero = run(30 * 20, 1, 5, nullptr, false, kill_corvettes(k_hero));
    g_hero_frigate = false;
    g_hero_team = false;
    int32_t lost_frame = -1;
    for (const std::string& d : hero.decisions)
        if (lost_frame < 0 && d.find("p0 tf MainForce no units remaining") != std::string::npos) lost_frame = decision_frame(d);
    const size_t plain_lost = count_decisions(plain, "p0 tf MainForce no units remaining");
    std::printf("no units remaining, hero left: corvettes killed after frame %d/%d; event at frame %d (hero), %zu (plain)\n", k_plain,
                k_hero, lost_frame, plain_lost);
    CHECK(k_plain > 0 && k_hero > 0 && plain_lost == 0 && lost_frame == k_hero + 1);
}

void test_land_ambush_step() {
    CHECK(land_ambush_step(400.0f, 0.5f, 300.0f) == 200.0f);  // rain: the sight modifier halves the step
    CHECK(land_ambush_step(400.0f, 1.0f, 300.0f) == 400.0f);
    CHECK(land_ambush_step(0.0f, 0.5f, 300.0f) == 300.0f);    // no reveal range: the max attack range
    CHECK(land_ambush_step(400.0f, 0.0f, 300.0f) == 300.0f);  // a zero weather factor too
    CHECK(land_ambush_step(0.0f, 1.0f, 0.0f) <= 0.0f);        // no walk
    std::printf("land ambush step: reveal x weather, else max attack range\n");
}

void test_order_results_bounded(int variant, int32_t frames) {
    SaveSession a(variant);
    size_t worst = 0;
    for (int32_t f = 1; f <= frames; ++f) {
        a.step(f);
        worst = std::max(worst, a.world->pending_order_results());
    }
    CHECK(a.world->orders_issued() > 0 && !a.host.executed.empty());
    CHECK(worst == 0);
    std::printf("order results: variant %d, %d frames, %llu orders, %zu executed, at most %zu results left on the bus after a frame\n",
                variant, frames, static_cast<unsigned long long>(a.world->orders_issued()), a.host.executed.size(), worst);
}

// #2619: a goal commit holds the host's pads, pool and population for its solves, stages its plan scripts on any thread and
// frees the closed ones in the background. Every frame is the one of a world that asks the host for every solve.
void test_commit_work_shared() {
    std::vector<std::thread> jobs;
    const BackgroundStart background = [&jobs](std::function<void()> work) -> std::function<void()> {
        std::packaged_task<void()> job(std::move(work));
        const std::shared_future<void> done = job.get_future().share();
        jobs.emplace_back(std::move(job));
        return [done] { done.get(); };
    };
    int held = 0, asked = 0;
    {
        SaveSession serial(0), threaded(0, SaveProbe::None, false, test::make_thread_parallel_for(4), background);
        serial.host.reask = true;
        serial.host.release_moves_pad = threaded.host.release_moves_pad = true;
        bool same = true;
        for (int32_t f = 1; f <= 30 * 120 && same; ++f) {
            serial.step(f);
            threaded.step(f);
            same = serial.crc() == threaded.crc();
            if (!same) std::printf("  commit work: first difference on frame %d\n", f);
        }
        CHECK(same && serial.ai_bytes() == threaded.ai_bytes());
        CHECK(serial.host.executed == threaded.host.executed);
        held = threaded.host.pad_asks;
        asked = serial.host.pad_asks;
        CHECK(!serial.world->release_scripts());
        const std::function<void()> wait = threaded.world->release_scripts();
        CHECK(wait);
        if (wait) wait();
    }
    std::printf("commit work: %zu background jobs, %d pad queries for %d solves\n", jobs.size(), held, asked);
    for (std::thread& t : jobs) t.join();
    CHECK(!jobs.empty() && held < asked);
}

// q6 (AI_GALACTIC_TOKENS 9.3, AI_TACTICAL_PERCEPTION 3.4): the battle budget. Filled at the first AI service from the active
// template's <Budget> / Tactical_Budget_Allowance entries (normalised over the listed categories only), reweighted at each
// proposal-pass end (Tactical_Targeted follows Game.Age; Map_Control reads Variable_Self.BudgetAllocation of Defensive, so it
// is 0 at the init and the previous Defensive weight after), negatives -> 0, an allowance-only category listed with weight
// 0, an unlisted category 0; cleared at battle end. The plain synthetic template has no <Budget>: every weight stays 0.
void test_battle_budget() {
    const int32_t frames = 30 * 60;
    AiDefinitions defs;
    {
        MemoryFiles files;
        EquationSet eqs;
        syn_data(files, defs, eqs);
    }
    const int32_t def = defs.find_category("Defensive"), tt = defs.find_category("Tactical_Targeted"),
                  mc = defs.find_category("Map_Control"), tu = defs.find_category("Tactical_Untargeted"),
                  hero = defs.find_category("Hero"), off = defs.find_category("Offensive");
    CHECK(def >= 0 && tt >= 0 && mc >= 0 && tu >= 0 && hero >= 0 && off >= 0);
    std::vector<float> first, last;
    uint32_t changes = 0;
    const auto capture = [&](int32_t, MockHost&, TacticalAiWorld& world) {
        const AiContext* c = world.context(0);
        if (!c || !c->initialised()) return;
        std::vector<float> now;
        for (size_t k = 0; k < c->budget.size(); ++k) now.push_back(c->budget.weight(static_cast<int32_t>(k)));
        if (first.empty()) first = now;
        else if (now != last) ++changes;
        last = now;
    };
    g_budget = true;
    const RunResult r = run(frames, 1, 0, nullptr, false, capture);
    g_budget = false;
    CHECK(r.errors.empty());
    const auto at = [](const std::vector<float>& v, int32_t k) { return k >= 0 && static_cast<size_t>(k) < v.size() ? v[static_cast<size_t>(k)] : -1.0f; };
    CHECK(!first.empty() && !last.empty());
    // Init (frame of the first service, Game.Age = f / 30): Defensive 3, Tactical_Targeted Age, Map_Control 0, the rest 0.
    float sum = 0.0f;
    for (const float x : first) sum += x;
    CHECK(std::fabs(sum - 1.0f) < 1e-5f);
    CHECK(at(first, def) > 0.9f && at(first, tt) > 0.0f && at(first, tt) < 0.1f && at(first, mc) == 0.0f);
    CHECK(at(first, tu) == 0.0f && at(first, hero) == 0.0f && at(first, off) == 0.0f);
    // Reweighted at the pass ends: Tactical_Targeted grows with Game.Age, Map_Control = the previous Defensive weight > 0.
    sum = 0.0f;
    for (const float x : last) sum += x;
    CHECK(std::fabs(sum - 1.0f) < 1e-5f);
    CHECK(changes > 0 && at(last, tt) > at(first, tt) && at(last, mc) > 0.0f && at(last, tu) == 0.0f && at(last, off) == 0.0f);
    std::printf("battle budget: init Defensive %.4f Tactical_Targeted %.4f Map_Control %.4f; after %u reweights Defensive %.4f "
                "Tactical_Targeted %.4f Map_Control %.4f\n", static_cast<double>(at(first, def)), static_cast<double>(at(first, tt)),
                static_cast<double>(at(first, mc)), changes, static_cast<double>(at(last, def)), static_cast<double>(at(last, tt)),
                static_cast<double>(at(last, mc)));
    // Without a <Budget> block nothing is listed: every weight stays 0 (the shipped-equation-free synthetic golden).
    bool zero = true;
    const RunResult plain = run(30 * 20, 1, 0, nullptr, false, [&](int32_t, MockHost&, TacticalAiWorld& world) {
        if (const AiContext* c = world.context(0))
            for (size_t k = 0; k < c->budget.size(); ++k) zero = zero && c->budget.weight(static_cast<int32_t>(k)) == 0.0f;
    });
    CHECK(zero && plain.errors.empty());
}

// q6 t19 (A1_READINGS §33.2.2): in land a task force's Attack_Move block on an enemy unit ends at once when the target dies
// (30 frames after the order, units still approaching) and BlockOnCommand returns nil (was true).
void test_attack_move_result() {
    g_land = true;
    int32_t target = -1, kill_frame = -1;
    const RunResult r = run(30 * 60, 1, 10, nullptr, false, [&](int32_t f, MockHost& host, TacticalAiWorld& world) {
        if (kill_frame >= 0) return;
        for (const TacticalAiDecision& d : world.decision_log()) {
            const size_t at = d.text.find(" attack-move ");
            const size_t obj = d.text.find(" obj ", at == std::string::npos ? 0 : at);
            if (at == std::string::npos || obj == std::string::npos || d.text.find("tf MainForce") == std::string::npos) continue;
            if (f < d.frame + 30) return;
            target = std::atoi(d.text.c_str() + obj + 5);
            host.kill_id(target);
            kill_frame = f;
            return;
        }
    });
    g_land = false;
    std::string rep_line;  // whichever player's Destroy plan reached its target first (player 1 in this setup)
    for (const std::string& e : r.errors)
        if (rep_line.empty() && e.find("AMRESULT player=") != std::string::npos) rep_line = e;
    const size_t ended = count_decisions(r, "ended: target destroyed");
    std::printf("land attack-move result: target %d killed at %d, %zu block(s) ended by the death, %s\n", target, kill_frame, ended,
                rep_line.empty() ? "(no report)" : rep_line.c_str());
    CHECK(target >= 0 && ended >= 1);
    CHECK(rep_line.find("res=nil") != std::string::npos && rep_line.find("valid=false") != std::string::npos);
}

void test_diversion_events() {
    enum class End { Arrival, Replacement, Team, TeamRefused, Normal };  // the Team cases: the last member's order is pending (#2585)
    for (bool land : {false, true}) {
        g_land = land;
        for (End end : {End::Arrival, End::Replacement, End::Team, End::TeamRefused, End::Normal}) {
            const bool team = end == End::Team || end == End::TeamRefused;
            if (!land && team) continue;
            lua::ScriptHooks hooks;
            objects::ObjectHandle ship, last;
            Vec3 goal{};
            int start = 0, now = 0, delivered = 0;
            bool observed = false;
            hooks.move_to = [&](objects::ObjectHandle unit, Vec3 point) {
                ship = unit;
                goal = point;
                start = now;
                return true;
            };
            hooks.move_goal = [&](objects::ObjectHandle unit, Vec3& current) {
                current = goal;
                if (now < start + 3) return true;
                if (end == End::Replacement) {
                    current.x += 100.0f;
                    return true;
                }
                return unit == last && now < start + 7;
            };
            const int variant = end == End::Arrival ? 18 : end == End::Normal ? 20 : 19;
            const RunResult r = run(land ? 445 : 60, 1, variant, nullptr, false,
                [&](int frame, MockHost& host, TacticalAiWorld& world) {
                    now = frame;
                    auto& bridge = world.object_bridge();
                    bridge.script_hooks = &hooks;
                    const auto& store = world.view_store();
                    for (const auto& u : host.units_) {
                        const auto* state = bridge.find_state(u.id);
                        if (state && state->prevent_all_fire && !delivered) delivered = frame;
                        if (state && state->prevent_opportunity_fire) observed = true;
                    }
                    // This synchronous event follows the signal pass, before space drains its Lua queue.
                    host.weapons_online.clear();
                    if (end == End::Replacement && ship && frame == start + 3) host.weapons_online.push_back(store.id(ship));
                    if (ship && team && !last) {
                        bridge.remaining_state(store.id(ship)).diversion = lua::Diversion::None;
                        last = host.team_member(ship);
                        for (auto member : {host.team_member(ship), last}) {
                            auto& state = bridge.remaining_state(store.id(member));
                            state.diversion = member == last ? lua::Diversion::Pending : lua::Diversion::Active;
                            state.divert_goal = goal;
                        }
                    }
                    if (last && frame == start + 6)
                        bridge.remaining_state(store.id(last)).diversion =
                            end == End::Team ? lua::Diversion::Active : lua::Diversion::None;
                });
            for (const auto& line : r.errors) std::printf("  %s\n", line.c_str());
            CHECK(r.errors.empty());
            if (end == End::Normal) CHECK(start == 0 && delivered == 0);
            else {
                CHECK(start > 0);
                CHECK(delivered == start + (end == End::Team ? 8 : end == End::TeamRefused ? 7 : 4));
                if (end == End::Replacement) CHECK(observed);
            }
        }
    }
    g_land = false;
}

void test_target_events() {
    enum class Change { Original, Capture, Current, Unrelated, Guard };
    for (const bool land : {false, true}) {
        g_land = land;
        for (const Change change : {Change::Original, Change::Capture, Change::Current, Change::Unrelated, Change::Guard}) {
            const bool guard = change == Change::Guard;
            if (guard && land) continue;
            const bool movement_death = change == Change::Current || guard;
            const char* order = guard ? "tf MainForce guard " : "tf MainForce attack-move ";
            int32_t changed = -1;
            const RunResult r = run(land ? 500 : 100, 1, guard ? 17 : 16, nullptr, false, [&](int32_t f, MockHost& host, TacticalAiWorld& world) {
                if (changed >= 0) return;
                for (const auto& d : world.decision_log()) {
                    const auto obj = d.text.find(" obj ");
                    if (obj == std::string::npos || d.text.find(order) == std::string::npos) continue;
                    const int32_t current = std::atoi(d.text.c_str() + obj + 5);
                    CHECK(host.unit(current) && (host.unit(current)->type == tStation) == guard);
                    changed = f;
                    if (movement_death) return host.kill_id(current);
                    if (change == Change::Unrelated) return host.kill_type(0, tPad);
                    for (MockUnit& u : host.units_) {
                        if (u.type != tStation || u.owner == d.player) continue;
                        if (change == Change::Capture) return host.capture(u, d.player);
                        return host.kill_id(u.id);
                    }
                    CHECK(false);
                }
            });
            std::printf("target events land=%d change=%d frame=%d\n", land, static_cast<int>(change), changed);
            for (const auto& line : r.errors) std::printf("  %s\n", line.c_str());
            CHECK(changed >= 0);
            std::vector<std::string> expected;
            if (change == Change::Original) expected = {"original main", "original guard"};
            if (change == Change::Capture) expected = {"owner changed"};
            if (movement_death && !land) expected = {"current main", "current guard"};
            if (movement_death && land) expected = {"move result nil"};
            CHECK(r.errors.size() == expected.size());
            for (size_t i = 0; i < std::min(r.errors.size(), expected.size()); ++i) CHECK(r.errors[i].ends_with(expected[i]));
        }
    }
    g_land = false;
}

// aitac t05 (A1_READINGS §33.2 signal 0xb rows): a task force's Attack_Move block on an enemy unit ends (Result nil) when
// the target is given a new order (signal 0xb of the object), the target still alive; and a block whose units all get other
// orders (0xb of each unit, not a task-force order of this AI) ends too.
void test_block_new_order_signals() {
    g_land = true;
    for (const bool units : {false, true}) {
        int32_t target = -1, signal_frame = -1;
        const RunResult r = run(30 * 60, 1, 10, nullptr, false, [&](int32_t f, MockHost& host, TacticalAiWorld& world) {
            if (signal_frame >= 0) return;
            for (const TacticalAiDecision& d : world.decision_log()) {
                const size_t at = d.text.find(" attack-move ");
                const size_t obj = d.text.find(" obj ", at == std::string::npos ? 0 : at);
                if (at == std::string::npos || obj == std::string::npos || d.text.find("tf MainForce") == std::string::npos) continue;
                if (f < d.frame + 30) return;
                target = std::atoi(d.text.c_str() + obj + 5);
                if (!units) {
                    world.order_replaced(target);
                } else {
                    for (const MockUnit& u : host.units_)
                        if (u.owner == d.player) world.order_replaced(u.id);
                }
                signal_frame = f;
                return;
            }
        });
        const char* why = units ? "ended: every unit given another order" : "ended: target given a new order";
        const size_t ended = count_decisions(r, why);
        std::printf("block 0xb (%s): target %d signalled at %d, %zu block(s) %s\n", units ? "units" : "target", target, signal_frame,
                    ended, why);
        CHECK(target >= 0 && signal_frame > 0 && ended >= 1);
    }
    g_land = false;
}

// skai t15 (SKAI_T15_PLAN_RETEST §1): TacticalAiConfig::plan_retest runs the running-plan contrast re-test at every commit
// and on the old-candidate path. A re-test that passes changes nothing: in this world no plan's target gains enemies its
// selection does not cover within 30 s, so the run with the switch on is the run with it off, frame for frame. The failing
// case (a plan ended at the next commit) is alamo_headless_skirmish_plan_retest (the headless synthetic skirmish, frame 302).
// 30 s (was 60 s). Since space task-force members stay reserved free-store entries (SKAI_T22_SPACE_AI_RE Part 5),
// this space world's plans lose units to other accepts (the stolen test, frames 678 / 700, in both runs alike), and a
// SYNDESTROY re-test fails at frame 943.
void test_plan_retest() {
    g_plan_retest = true;
    const RunResult on = run(30 * 30, 1);
    g_plan_retest = false;
    const RunResult off = run(30 * 30, 1);
    uint32_t failed = 0;
    for (const auto& [k, v] : on.stats)
        if (k.find("running-plan contrast re-test failed") != std::string::npos) failed += v;
    CHECK(failed == 0);
    CHECK(!on.crc.empty() && on.crc == off.crc);
    CHECK(on.decisions == off.decisions);
}

// skai t22 (SKAI_T22_SPACE_AI_RE Q1.1, Part 3): an object the host marks no_owner_list (a space skirmish's
// team-marker start station) still projects its threat: the Rebel's danger at the Empire station is the same with the
// flag on and off, and the run is otherwise the same. (The owner-list side: test_ai_tactical_perception, grid projection.)
void test_outside_owner_lists() {
    float in_lists = -1.0f, outside = -1.0f;
    for (const bool out : {false, true}) {
        g_station_outside_grid = out;
        run(60, 1, 0, nullptr, false, [&](int32_t frame, MockHost&, TacticalAiWorld& world) {
            if (frame == 60) (out ? outside : in_lists) = world.point_danger(1, -3500.0f, 0.0f);
        });
    }
    g_station_outside_grid = false;
    std::printf("outside_owner_lists: Rebel danger at the Empire station %.3f listed, %.3f not listed\n",
                static_cast<double>(in_lists), static_cast<double>(outside));
    CHECK(in_lists > 0.0f && outside == in_lists);
}

// mcx6 t06 (legacy docs/re/LUA_API.md "Task force: Enable_Attack_Positioning and Release_Reinforcements"), variant 11 (land): the task
// force's members get the UnitAI attack-positioning flag. A flagged member whose formation attacks an object computes,
// when its +0x34 stamp is due (at once: the drawn stamp lies in the past), the centre of the lowest-threat 40 x 40 square at
// the target (the target's extent 40 < half the unit's range) and, being at least its max attack range from that point,
// walks there alone (a move of that unit only). Only flagged units move so; the run is deterministic.
void test_attack_positioning() {
    struct Move {
        int32_t frame = -1, unit = -1, target = -1;
        double x = 0.0, y = 0.0;
        bool flagged = false, moved = false, at_target = false, out_of_range = false;
    };
    std::vector<Move> moves;
    size_t seen = 0;
    g_land = true;
    const RunResult r = run(30 * 60, 1, 11, nullptr, false, [&](int32_t f, MockHost& host, TacticalAiWorld& world) {
        const std::vector<TacticalAiDecision>& dl = world.decision_log();
        for (; seen < dl.size(); ++seen) {
            const size_t at = dl[seen].text.find("attack position unit ");
            if (at == std::string::npos) continue;
            Move m;
            m.frame = f;
            if (std::sscanf(dl[seen].text.c_str() + at, "attack position unit %d target %d -> (%lf, %lf)", &m.unit, &m.target, &m.x,
                            &m.y) != 4)
                continue;
            m.flagged = world.attack_positioning(m.unit);
            const MockUnit* u = host.unit(m.unit);
            const MockUnit* t = host.unit(m.target);
            m.moved = dl[seen].text.find(" rejected ") == std::string::npos;  // the host executed the unit's move
            m.at_target = t && std::fabs(std::fabs(m.x - t->pos.x) - 20.0) < 0.06 && std::fabs(std::fabs(m.y - t->pos.y) - 20.0) < 0.06;
            if (u) {
                const double dx = m.x - u->pos.x, dy = m.y - u->pos.y;
                m.out_of_range = std::sqrt(dx * dx + dy * dy) >= static_cast<double>(MockHost::range_of(u->type));
            }
            moves.push_back(m);
        }
    });
    const RunResult again = run(30 * 60, 1, 11);
    g_land = false;
    const size_t on = count_decisions(r, "attack positioning on"), released = count_decisions(r, "release reinforcements");
    size_t ok = 0;
    std::map<int32_t, int32_t> last;
    bool spaced = true;
    for (const Move& m : moves) {
        ok += m.flagged && m.moved && m.at_target && m.out_of_range ? 1u : 0u;
        if (const auto it = last.find(m.unit); it != last.end()) spaced = spaced && m.frame - it->second >= 150;
        last[m.unit] = m.frame;
    }
    std::string rep;
    for (const std::string& e : r.errors)
        if (rep.empty() && e.find("ATTACKPOS player=") != std::string::npos) rep = e;
    std::printf("attack positioning: %zu flag call(s), %zu release call(s), %zu attack-position move(s), %zu as specified, %zu "
                "unit(s); %s\n", on, released, moves.size(), ok, last.size(), rep.empty() ? "(no report)" : rep.c_str());
    CHECK(on >= 1 && released >= 1);
    CHECK(!moves.empty() && ok == moves.size() && spaced);
    CHECK(rep.empty() || rep.find("on=nil") != std::string::npos);  // no return value
    CHECK(again.crc == r.crc && again.decisions == r.decisions);
}

// a land battle saved right after an attack-position move (the flags set, the +0x34 stamps advanced) loads into
// a rebuilt session with the same CRC and bytes, keeps the flags, and continues identically.
void test_attack_positioning_save() {
    g_land = true;
    SaveSession a(11);
    int32_t save_at = -1, unit = -1;
    size_t seen = 0;
    for (int32_t f = 1; f <= 30 * 120 && save_at < 0; ++f) {
        a.step(f);
        const std::vector<TacticalAiDecision>& dl = a.world->decision_log();
        for (; seen < dl.size() && save_at < 0; ++seen)
            if (const size_t at = dl[seen].text.find("attack position unit "); at != std::string::npos) {
                save_at = f;
                unit = std::atoi(dl[seen].text.c_str() + at + 21);
            }
    }
    CHECK(save_at > 0 && a.world->attack_positioning(unit));
    // Release_Reinforcements before Produce_Force (the session has reinforcement pools): the accepted plan's pool slots are
    // freed (Produce_Force then gathers its picks all the same, so nothing is taken back at a later Commit here).
    size_t freed = 0;
    for (const TacticalAiDecision& d : a.world->decision_log())
        if (const size_t at = d.text.find("release reinforcements: pp "); at != std::string::npos) {
            const size_t fr = d.text.find(" frees ", at);
            if (fr != std::string::npos && std::atoi(d.text.c_str() + fr + 7) > 0) ++freed;
        }
    CHECK(freed >= 1);
    if (save_at < 0) {
        g_land = false;
        return;
    }
    const std::vector<uint8_t> image = a.ai_bytes();
    SaveSession b(11);
    CHECK(b.restore_host(a) && b.load_ai(image));
    CHECK(b.crc() == a.crc() && b.ai_bytes() == image && b.world->attack_positioning(unit));
    const size_t dec_a = a.world->decision_log().size(), dec_b = b.world->decision_log().size();
    int32_t first_diff = -1;
    for (int32_t f = save_at + 1; f <= save_at + 30 * 30; ++f) {
        a.step(f);
        b.step(f);
        if (first_diff < 0 && a.crc() != b.crc()) first_diff = f;
    }
    std::vector<std::string> da, db;
    for (size_t i = dec_a; i < a.world->decision_log().size(); ++i) da.push_back(decision_line(a.world->decision_log()[i]));
    for (size_t i = dec_b; i < b.world->decision_log().size(); ++i) db.push_back(decision_line(b.world->decision_log()[i]));
    std::printf("attack positioning save: saved at frame %d after unit %d's move; %zu decisions after the load %s\n", save_at, unit,
                da.size(), first_diff < 0 && da == db ? "identical" : "DIVERGED");
    CHECK(first_diff < 0 && da == db && b.ai_bytes() == a.ai_bytes());
    g_land = false;
}

// #911: Prevent_AI_Usage(true) on a unit the AI has not perceived yet holds it out of the free store at its first
// admission, and a save taken in between keeps that pending id: after the load the AI still leaves the unit alone.
void test_prevent_ai_usage_save() {
    SaveSession a(0);
    // #1657: a TR object's first Prevent_AI_Usage(false) must leave the
    // script alive to schedule its fighter waves before the first AI update.
    const auto initial = a.ai_bytes();
    CHECK(a.world->prevent_ai_answer(0) == lua::PreventAiResult::NoFreeStore);
    CHECK(a.world->prevent_ai_usage(0, 0, false) == lua::PreventAiResult::NoFreeStore);
    CHECK(a.world->prevent_ai_usage(0, 0, true) == lua::PreventAiResult::NoFreeStore);
    CHECK(a.world->prevent_ai_answer(-1) == lua::PreventAiResult::NoAiPlayer);
    CHECK(a.ai_bytes() == initial);
    a.step(1);
    CHECK(a.world->prevent_ai_answer(0) == lua::PreventAiResult::Done);
    const int32_t save_at = 30 * 10;
    for (int32_t f = 2; f <= save_at; ++f) a.step(f);
    const int32_t unit = a.host.spawn(0, tCorvette, -2800.0f, 400.0f);  // not perceived before the next update
    CHECK(a.world->prevent_ai_usage(unit, 0, true) == lua::PreventAiResult::Done);
    const size_t fs_at_save = a.world->free_store_size(0);
    const std::vector<uint8_t> image = a.ai_bytes();
    SaveSession b(0);
    CHECK(b.restore_host(a) && b.load_ai(image));
    CHECK(b.ai_bytes() == image);
    a.step(save_at + 1);
    b.step(save_at + 1);
    // the new unit is perceived, and not admitted (the free store does not grow)
    CHECK(a.world->free_store_size(0) == fs_at_save);
    CHECK(b.world->free_store_size(0) == fs_at_save);
    int32_t first_diff = -1;
    for (int32_t f = save_at + 2; f <= save_at + 30 * 20; ++f) {
        a.step(f);
        b.step(f);
        if (first_diff < 0 && a.crc() != b.crc()) first_diff = f;
    }
    std::printf("prevent ai usage save: unit %d held out of the free store across the load, %s\n", unit,
                first_diff < 0 ? "identical" : "DIVERGED");
    CHECK(first_diff < 0);
}

// #911: a Set_Difficulty mid-battle survives a save: the loaded world has the saved difficulty and its build time
// multiplier (Easy_Default: 1.5 in this session), and the run goes on identically (goal sleep, contrast multiplier).
void test_set_difficulty_save() {
    SaveSession a(0);
    const int32_t change_at = 30 * 5, save_at = 30 * 10;
    for (int32_t f = 1; f <= save_at; ++f) {
        a.step(f);
        if (f == change_at) CHECK(a.world->set_difficulty(0, 0));
    }
    CHECK(a.world->difficulty(0) == 0 && a.world->build_time_multiplier(0) == 1.5f);
    const std::vector<uint8_t> image = a.ai_bytes();
    SaveSession b(0);
    CHECK(b.world->difficulty(0) == 1 && b.world->build_time_multiplier(0) == 1.0f);  // the battle-start difficulty
    CHECK(b.restore_host(a) && b.load_ai(image));
    CHECK(b.world->difficulty(0) == 0 && b.world->build_time_multiplier(0) == 1.5f && b.world->difficulty(1) == 1);
    CHECK(b.ai_bytes() == image);
    const size_t dec_a = a.world->decision_log().size(), dec_b = b.world->decision_log().size();
    int32_t first_diff = -1;
    for (int32_t f = save_at + 1; f <= save_at + 30 * 60; ++f) {
        a.step(f);
        b.step(f);
        if (first_diff < 0 && a.crc() != b.crc()) first_diff = f;
    }
    std::vector<std::string> da, db;
    for (size_t i = dec_a; i < a.world->decision_log().size(); ++i) da.push_back(decision_line(a.world->decision_log()[i]));
    for (size_t i = dec_b; i < b.world->decision_log().size(); ++i) db.push_back(decision_line(b.world->decision_log()[i]));
    std::printf("set difficulty save: Easy from frame %d, saved at %d; %zu decisions after the load %s\n", change_at, save_at,
                da.size(), first_diff < 0 && da == db ? "identical" : "DIVERGED");
    CHECK(first_diff < 0 && da == db);
}

// mcx6 t07 (legacy docs/re/LUA_API.md "Discovery scans list *.lua only"): the plan discovery asks every plan folder for *.lua only, so a
// plan that exists only as .lc is never found (a VFS-like lister: the folder prefix and the pattern's extension).
void test_plan_discovery_lua_only() {
    const std::vector<std::string> files = {"Data\\Scripts\\AI\\A.lua", "Data\\Scripts\\AI\\B.lc", "Data\\Scripts\\AI\\LandMode\\C.lc",
                                            "Data\\Scripts\\AI\\LandMode\\D.lua", "Data\\Scripts\\AI\\SpaceMode\\E.lc"};
    std::vector<std::string> globs;
    const auto lister = [&](std::string_view glob) {
        globs.emplace_back(glob);
        const std::string g(glob);
        const std::string dir = g.substr(0, g.find('*')), ext = g.substr(g.find('*') + 1);
        std::vector<std::string> out;
        for (const std::string& f : files)
            if (f.rfind(dir, 0) == 0 && f.size() >= ext.size() && f.compare(f.size() - ext.size(), ext.size(), ext) == 0) out.push_back(f);
        return out;
    };
    const std::vector<std::string> got = tactical_plan_files(TacticalMode::Land, lister);
    bool lua_only = !globs.empty();
    for (const std::string& g : globs) lua_only = lua_only && g.size() > 5 && g.compare(g.size() - 5, 5, "*.lua") == 0;
    size_t lc = 0;
    for (const std::string& f : got)
        lc += f.size() > 3 && (f.compare(f.size() - 3, 3, ".lc") == 0 || f.compare(f.size() - 3, 3, ".LC") == 0) ? 1u : 0u;
    std::printf("plan discovery: %zu folder pattern(s), %zu plan file(s) found\n", globs.size(), got.size());
    CHECK(lua_only && lc == 0 && got.size() == 2);
}

// with TacticalAiConfig::log_decisions off the world keeps no decision log and no stats (their text is built only
// while the log is on), and plays the same battle: same CRC stream, same executed orders.
void test_logging_off() {
    const RunResult on = run(30 * 30, 1);
    g_log_decisions = false;
    const RunResult off = run(30 * 30, 1);
    g_log_decisions = true;
    CHECK(!on.decisions.empty() && on.stats.size() > 1);
    CHECK(off.decisions.empty());
    CHECK(off.stats.size() == 1 && off.stats.count("~ evaluations") == 1);  // the evaluation counter only
    CHECK(!on.crc.empty() && on.crc == off.crc && on.executed == off.executed);
    std::printf("logging off: %zu decisions / %zu stats keys with the log on, %zu / %zu off; CRC stream and %zu orders identical\n",
                on.decisions.size(), on.stats.size(), off.decisions.size(), off.stats.size(), on.executed.size());
}

// #143 (docs/MODS.md "Limits policy"): a task-force group order of kTfGroupOrderMaxUnits ids is encoded whole; one id more
// is refused (no event), never cut to the guard.
void test_group_order_guard() {
    using namespace alamo::ai::tactical;
    std::vector<uint32_t> ids(kTfGroupOrderMaxUnits + 1);
    for (size_t i = 0; i < ids.size(); ++i) ids[i] = static_cast<uint32_t>(i + 1);
    const std::span<const uint32_t> all(ids);
    const auto fits = tf_group_order_event(0x100u, all.first(kTfGroupOrderMaxUnits), -1, 1.0f, 2.0f, 3.0f, 0u);
    CHECK(fits.has_value());
    if (fits) {
        const std::span<const uint8_t> b = fits->bytes_view("data");
        CHECK(b.size() == 24 + 4 * (kTfGroupOrderMaxUnits - 1));
        const size_t last = b.size() - 4;
        const uint32_t v = static_cast<uint32_t>(b[last]) | (static_cast<uint32_t>(b[last + 1]) << 8) |
                           (static_cast<uint32_t>(b[last + 2]) << 16) | (static_cast<uint32_t>(b[last + 3]) << 24);
        CHECK(v == kTfGroupOrderMaxUnits);  // the last id is there
    }
    CHECK(!tf_group_order_event(0x100u, all, -1, 1.0f, 2.0f, 3.0f, 0u).has_value());
    std::printf("group order guard: %zu ids encoded, %zu refused\n", kTfGroupOrderMaxUnits, ids.size());
}

// #1530: dynamic ServiceRate / UnitServiceRate updates inside FreeStoreService() take effect on subsequent ticks.
void test_dynamic_free_store_rates() {
    using namespace alamo::ai::tactical;
    const char* kDynFs = R"(
require("SynBase")
function Base_Definitions()
  ServiceRate = 1
  UnitServiceRate = 100
  fs_runs = 0
end
function FreeStoreService()
  fs_runs = fs_runs + 1
  if fs_runs == 1 then
    ServiceRate = 10
  end
  local u = Find_First_Object("Syn_Corvette")
  if TestValid(u) then u.Move_To(u) end
end
function On_Unit_Service(obj) end
function main()
  while true do
    FreeStoreService()
    PumpEvents()
  end
end
)";
    MemoryFiles files;
    AiDefinitions defs;
    EquationSet eqs;
    syn_data(files, defs, eqs, false);
    files.add("Data\\Scripts\\FreeStore\\SynTacticalFreeStore.lua", kDynFs);
    objects::GameObjectTypes types;
    MemoryFiles type_files;
    objects::ObjectTypeDatabase raw_types;
    CHECK(syn_object_types(type_files, raw_types, types, false));
    objects::IdCounter ids;
    objects::ObjectStore store(objects::ModeKind::Space, objects::StoreKind::Primary, types, &ids);
    GameRandom rng(1530u, 5u);
    MockHost host(store, rng);
    host.spawn(0, tCorvette, -1000.0f, 0.0f);
    TacticalAiConfig cfg;
    cfg.mode = TacticalMode::Space;
    cfg.players = {{0, "SynEmpire", 1}};
    cfg.difficulties = {{"Normal_Default", 0.0f, 0.0f, 1.0f, 1.0f}};
    lua::LuaPlayerSetup a;
    a.faction = "Empire";
    a.ai = true;
    cfg.lua_players = {a};
    cfg.map = {-4000.0f, -4000.0f, 4000.0f, 4000.0f};
    TacticalAiWorld world(store, &types, &files, rng, defs, eqs, host, cfg);
    std::vector<std::string> diags;
    CHECK(world.start(&diags));
    // Run to 4 s (120 frames): first FreeStoreService runs just past 1 s and bumps ServiceRate to 10 s,
    // so only 1 Move_To order must be issued by 4 s (not 3).
    for (int32_t f = 1; f <= 120; ++f) {
        host.tick(static_cast<uint32_t>(f));
        world.update(f, static_cast<uint32_t>(f));
    }
    const size_t early_orders = host.executed.size();
    // Run to 13 s (390 frames): after 10 s elapsed, the second FreeStoreService must run and issue a 2nd Move_To.
    for (int32_t f = 121; f <= 390; ++f) {
        host.tick(static_cast<uint32_t>(f));
        world.update(f, static_cast<uint32_t>(f));
    }
    const size_t late_orders = host.executed.size();
    CHECK(early_orders == 1 && late_orders == 2);
}

}  // namespace

ALAMO_TEST_MAIN_ARGS("alamo_ai_tactical_world_tests") {
    // --only <name>: run only the scenarios whose name contains <name> (one scenario per run while iterating;
    // --shard i/N: run deterministic round-robin shard i of N (0 <= i < N); --list prints the names).
    const char* only = nullptr;
    bool list = false;
    size_t shard_index = 0, shard_total = 1;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--write-golden") == 0) g_write_golden = true;
        if (std::strcmp(argv[i], "--golden-out") == 0 && i + 1 < argc) {  // wr1 t05
            g_write_golden = true;
            g_golden_out = argv[++i];
        }
        if (std::strcmp(argv[i], "--only") == 0 && i + 1 < argc) only = argv[++i];
        if (std::strcmp(argv[i], "--shard") == 0 && i + 1 < argc) {
            const char* spec = argv[++i];
            const char* slash = std::strchr(spec, '/');
            char* end1 = nullptr;
            char* end2 = nullptr;
            const bool valid_digits = slash && spec[0] >= '0' && spec[0] <= '9' && slash[1] >= '0' && slash[1] <= '9';
            const unsigned long idx = valid_digits ? std::strtoul(spec, &end1, 10) : 0;
            const unsigned long tot = valid_digits ? std::strtoul(slash + 1, &end2, 10) : 0;
            if (!valid_digits || end1 == spec || end1 != slash || !end2 || end2 == slash + 1 || *end2 != '\0' || tot == 0 ||
                idx >= tot) {
                std::printf("alamo_ai_tactical_world_tests: invalid --shard '%s' (expected <i>/<N> with 0 <= i < N)\n",
                            spec);
                return 2;
            }
            shard_index = static_cast<size_t>(idx);
            shard_total = static_cast<size_t>(tot);
        }
        if (std::strcmp(argv[i], "--list") == 0) list = true;
    }
    if (g_write_golden && g_golden_out.empty()) {
        std::printf("%s: --regen / --write-golden needs --golden-out DIR (wr1 t07: no stored goldens in the source tree)\n", "alamo_ai_tactical_world_tests");
        return 2;
    }
    size_t scenario_idx = 0;
    size_t ran = 0;
    const auto scenario = [&](const char* name, const std::function<void()>& fn) {
        const size_t idx = scenario_idx++;
        if (shard_total > 1 && (idx % shard_total) != shard_index) return;
        if (list) {
            std::printf("%s\n", name);
            return;
        }
        if (only && !std::strstr(name, only)) return;
        ++ran;
        fn();
    };
    scenario("potential_plan", test_potential_plan);
    scenario("mod_category_enum", test_mod_category_enum);  // q6 t03
    scenario("space_layer_categories", test_space_layer_categories);  // q6 t03
    scenario("nominal_allowed_time", test_nominal_allowed_time);  // A2g t06
    scenario("skirmish", test_skirmish);
    scenario("commit_work_shared", test_commit_work_shared);
    scenario("battle_budget", test_battle_budget);  // q6 (AI_GALACTIC_TOKENS 9.3)
    scenario("opportunity_and_hijack", test_opportunity_and_hijack);
    scenario("group_orders", test_group_orders);
    scenario("group_order_guard", test_group_order_guard);  // #143
    scenario("space_reinforce_needs_starbase", test_space_reinforce_needs_starbase);  // skm1 t03 / t04
    scenario("facts_same_frame", test_facts_same_frame);  // ref5 t07
    scenario("tactical_production", test_tactical_production);
    scenario("pad_escrow", test_pad_escrow);  // b0147
    scenario("reinforce_landing", test_reinforce_landing);
    scenario("script_evaluators", test_script_evaluators);
    // N1 stage 2: save / load mid-battle
    scenario("damage_tracking_save", test_damage_tracking_save);
    scenario("pending_save_ai", test_pending_save);
    scenario("save_load_0", [] { test_save_load(0, 30 * 35, 30 * 120); });  // the golden skirmish (2 plans running at frame 1050)
    scenario("save_load_1", [] { test_save_load(1, 30 * 30, 30 * 60); });   // opportunity-fire subscriptions, HIJACK spawns
    scenario("save_load_3", [] { test_save_load(3, 30 * 40, 30 * 80); });   // Script_ evaluator VMs
    scenario("unit_target_contrast", test_unit_target_contrast);
    scenario("pp_pending_save", test_pp_pending_save);  // OPT2 t10
    scenario("teardown_during_solve", [] { test_end_during_solve(false); });  // #2154
    scenario("load_during_solve", [] { test_end_during_solve(true); });
    scenario("ai_lane_save", test_ai_lane_save);        // sp3
    scenario("escrow_save", test_escrow_save);          // b0147
    scenario("order_results_bounded_0", [] { test_order_results_bounded(0, 30 * 120); });
    scenario("order_results_bounded_1", [] { test_order_results_bounded(1, 30 * 60); });  // with the opportunity-fire and HIJACK plans
    // S7 t20 / t21 / t15 A1
    scenario("empty_task_force", test_empty_task_force);
    scenario("prepare_ambush", test_prepare_ambush);
    scenario("land_ambush_step", test_land_ambush_step);  // S7 t27
    scenario("prepare_ambush_land", test_prepare_ambush_land);  // S7 t33
    scenario("ability_order_replaced", test_ability_order_replaced);  // S7 t26
    scenario("story_world", test_story_world);  // aitac t01
    scenario("explore_area", test_explore_area);  // aitac t07
    scenario("block_new_order_signals", test_block_new_order_signals);  // aitac t05
    scenario("evaluate_type_list", test_evaluate_type_list);  // #1403
    scenario("no_units_remaining_heroes", test_no_units_remaining_heroes);  // S7 t26
    scenario("ability_finished", test_ability_finished);
    scenario("save_load_6", [] { test_save_load(6, 30 * 4, 30 * 40); });  // an ambush block in flight (member / moving lists, plan frame)
    scenario("landing_wait_unloaded", [] { test_landing_wait(false); });  // a1j t01
    scenario("landing_wait_lost", [] { test_landing_wait(true); });
    scenario("landing_save", test_landing_save);
    scenario("replan_and_priority_lifetime", test_replan_and_priority_lifetime);  // a1k t01
    scenario("plan_retest", test_plan_retest);  // skai t15
    scenario("logging_off", test_logging_off);  // REF1 t04
    scenario("outside_owner_lists", test_outside_owner_lists);  // skai t22
    scenario("attack_positioning", test_attack_positioning);  // mcx6 t06
    scenario("attack_move_result", test_attack_move_result);  // q6 t19
    scenario("diversion_events", test_diversion_events);
    scenario("target_events", test_target_events);
    scenario("attack_positioning_save", test_attack_positioning_save);  // mcx6 t06
    scenario("prevent_ai_usage_save", test_prevent_ai_usage_save);      // #911
    scenario("set_difficulty_save", test_set_difficulty_save);          // #911
    scenario("plan_discovery_lua_only", test_plan_discovery_lua_only);  // mcx6 t07
    scenario("service_reservation", test_service_reservation);
    scenario("service_callbacks", test_service_callbacks);
    scenario("dynamic_free_store_rates", test_dynamic_free_store_rates);  // #1530
    if (list) return 0;
    if (only && ran == 0) {
        std::printf("alamo_ai_tactical_world_tests: no scenario matches --only %s (--list prints the names)\n", only);
        return 1;
    }
    std::printf(g_fail ? "alamo_ai_tactical_world_tests: %d FAILED\n" : "alamo_ai_tactical_world_tests: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
