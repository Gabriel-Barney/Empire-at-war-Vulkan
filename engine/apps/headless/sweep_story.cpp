// #1869 / #1886: directed story sweep (--sweep story / story-synthetic).
// Drives story events through their real trigger evaluators and sweeps tactical plot sets inside a battle,
// falling back to sweep_fire / sweep_fire_tactical when a non-template event's trigger cannot fire.
#if defined(ALAMO_HEADLESS_HAVE_SIM) && defined(ALAMO_SIM_HAVE_BATTLES)
#include "sweep_detail.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/ai/ai_definitions.hpp"
#include "alamo/ai/ai_lua_runtime.hpp"
#include "alamo/ai/perception_equations.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/data/xml_values.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/game/difficulty_rules.hpp"
#include "alamo/lua/story_events.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/sim/battle_recipe.hpp"
#include "alamo/sim/battle_sweep.hpp"
#include "alamo/sim/galactic_ai_wiring.hpp"
#include "alamo/sim/story_rewards.hpp"
#include "alamo/sim/story_session.hpp"
#include "alamo/vfs/vfs.hpp"
#include "audit_out.hpp"
#include "speech_frames.hpp"

namespace alamo_headless::sweep {

namespace fs = std::filesystem;

namespace {

// Frames ticked after each fire: past the plot scripts' default ServiceRate (0.2 s, 6 frames at 30 a second), so the
// plot's script has been serviced and its state machine has reacted to the event.
constexpr uint32_t kStoryTicks = 8;

// #1869 / #1886: the synthetic story (--sweep story-synthetic): exercises flag, conquest, elapsed clock, prereq
// cascade, UI click, script-filled template (skipped cleanly), undriven trigger type (STORY_DIFFICULTY_LEVEL),
// tactical plot set discovery & battle sweep (STORY_SPACE_TACTICAL -> elapsed / tactical destroy / victory), plus
// the planted disabler/disabled, Lua error, bad planet, unknown reward and crash-resume cases.
const char* kStoryPlots = R"(<Story_Mode_Plots>
 <Lua_Script>SWP_Story</Lua_Script>
 <Active_Plot>SWP_Story.xml</Active_Plot>
</Story_Mode_Plots>
)";
const char* kStoryPlot = R"(<Story>
 <Event Name="SWP_Story_Credits"><Event_Type>STORY_FLAG</Event_Type><Event_Param1>SWP_FLAG_CREDITS</Event_Param1>
  <Event_Param2>1</Event_Param2><Reward_Type>CREDITS</Reward_Type><Reward_Param1>100</Reward_Param1></Event>
 <Event Name="SWP_Story_Disabler"><Event_Type>STORY_FLAG</Event_Type><Event_Param1>SWP_FLAG_DISABLE</Event_Param1>
  <Event_Param2>1</Event_Param2><Reward_Type>DISABLE_STORY_EVENT</Reward_Type><Reward_Param1>SWP_Story_Disabled</Reward_Param1>
  <Reward_Param2>1</Reward_Param2></Event>
 <Event Name="SWP_Story_Disabled"><Event_Type>STORY_FLAG</Event_Type><Event_Param1>SWP_NEVER</Event_Param1>
  <Event_Param2>1</Event_Param2><Reward_Type>CREDITS</Reward_Type><Reward_Param1>100</Reward_Param1></Event>
 <Event Name="SWP_Story_Prereq_Cascade"><Event_Type>STORY_TRIGGER</Event_Type><Prereq>SWP_Story_Disabler</Prereq>
  <Reward_Type>CREDITS</Reward_Type><Reward_Param1>50</Reward_Param1></Event>
 <Event Name="SWP_Story_Lua_Error"><Event_Type>STORY_CLICK_GUI</Event_Type><Event_Param1>SWP_Gui_Btn</Event_Param1></Event>
 <Event Name="SWP_Story_Bad_Planet"><Event_Type>STORY_CONQUER</Event_Type><Event_Param1>SWP_Planet</Event_Param1>
  <Reward_Type>REVEAL_PLANET</Reward_Type><Reward_Param1>SWP_No_Such_Planet</Reward_Param1>
  <Reward_Param2>1</Reward_Param2></Event>
 <Event Name="SWP_Story_Unknown_Reward"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>60</Event_Param1>
  <Reward_Type>SWP_NO_SUCH_REWARD</Reward_Type></Event>
 <Event Name="SWP_Story_Template"><Event_Type>STORY_AI_NOTIFICATION</Event_Type><Event_Param2>SWP_Template_Msg</Event_Param2>
  <Reward_Type>ENABLE_BUILDABLE</Reward_Type></Event>
 <Event Name="SWP_Story_Undriven"><Event_Type>STORY_DIFFICULTY_LEVEL</Event_Type><Event_Param1>1</Event_Param1>
  <Reward_Type>CREDITS</Reward_Type><Reward_Param1>10</Reward_Param1></Event>
 <Event Name="SWP_Story_Space_Battle"><Event_Type>STORY_SPACE_TACTICAL</Event_Type>
  <Event_Param1>SWP_Tactical_Plots.xml</Event_Param1><Event_Param2>SWP_Planet</Event_Param2>
  <Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>SWP_SPACE_STARTED</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>
 <Event Name="SWP_Story_Link_Land"><Event_Type>STORY_FLAG</Event_Type><Event_Param1>SWP_FLAG_LINK_LAND</Event_Param1>
  <Event_Param2>1</Event_Param2><Reward_Type>LINK_TACTICAL</Reward_Type><Reward_Param1>SWP_Planet</Reward_Param1>
  <Reward_Param2>LAND</Reward_Param2><Reward_Param3>Sweep_Blue</Reward_Param3><Reward_Param5>Sweep_Red</Reward_Param5>
  <Reward_Param7>SWP_Tactical_Land_Plots.xml</Reward_Param7><Reward_Param8>1</Reward_Param8></Event>
</Story>
)";
const char* kStoryScript =
    "function Base_Definitions()\n  ServiceRate = 0.2\nend\nfunction main()\nend\n"
    "function Story_Event_Trigger(name)\n  if name == \"SWP_Story_Lua_Error\" then\n    local t = nil\n    return t.missing\n  end\nend\n";
const char* kTacticalPlots = R"(<Story_Mode_Plots>
 <Lua_Script>SWP_Tactical</Lua_Script>
 <Active_Plot>SWP_Tactical.xml</Active_Plot>
</Story_Mode_Plots>
)";
const char* kTacticalPlot = R"(<Story>
 <Event Name="SWP_Tac_Elapsed"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>30</Event_Param1>
  <Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>SWP_TAC_ELAPSED</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>
 <Event Name="SWP_Tac_Destroy"><Event_Type>STORY_TACTICAL_DESTROY</Event_Type><Event_Param1>SWP_Frigate</Event_Param1>
  <Event_Param3>1</Event_Param3><Reward_Type>CREDITS</Reward_Type><Reward_Param1>25</Reward_Param1></Event>
 <Event Name="SWP_Tac_Victory"><Event_Type>STORY_VICTORY</Event_Type><Event_Param1>Sweep_Blue</Event_Param1>
  <Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>SWP_TAC_WON</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>
</Story>
)";
const char* kTacticalLandPlots = R"(<Story_Mode_Plots>
 <Lua_Script>SWP_Tactical</Lua_Script>
 <Active_Plot>SWP_Tactical_Land.xml</Active_Plot>
</Story_Mode_Plots>
)";
const char* kTacticalLandPlot = R"(<Story>
 <Event Name="SWP_Tac_Land_Elapsed"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>10</Event_Param1>
  <Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>SWP_TAC_LAND</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>
 <Event Name="SWP_Tac_Land_Undriven"><Event_Type>STORY_UNIT_PROXIMITY</Event_Type><Event_Param1>SWP_Tank</Event_Param1>
  <Event_Param2>SWP_Tank</Event_Param2><Event_Param3>50</Event_Param3>
  <Reward_Type>CREDITS</Reward_Type><Reward_Param1>15</Reward_Param1></Event>
</Story>
)";
const char* kTacticalScript = R"(function Base_Definitions()
  ServiceRate = 0.2
end
function main()
end
function Story_Event_Trigger(name)
  if name == "SWP_Tac_Elapsed" and not Find_First_Object("SWP_Corvette") then
    error("missing mission corvette")
  end
end
)";

void write_text(const fs::path& p, const char* s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}

bool needs_story_sweep(const data::CampaignDef& c, const std::set<std::string>& files_done) {
    for (const auto& [tag, value] : c.raw) {
        if (ascii_iends_with(tag, "_Story_Name") && !files_done.contains(ascii_upper(ascii_trim(value)))) return true;
        if (!ascii_iequals(tag, "Story_Name")) continue;
        const std::vector<std::string_view> items = data::xml_values::to_list(value);
        // Keep malformed declarations visible. A header without any story tags needs no session.
        if (items.empty() || items.size() % 2 != 0) return true;
        for (size_t i = 1; i < items.size(); i += 2)
            if (!files_done.contains(ascii_upper(items[i]))) return true;
    }
    return false;
}

std::string reward_effect(std::string_view reward) {
    if (reward.empty() || ascii_iequals(reward, "NONE")) return "none";
    const sim::StoryRewardRow* row = sim::find_story_reward(reward);
    if (!row) return "unknown";
    switch (row->owner) {
        case sim::StoryRewardOwner::Session:
        case sim::StoryRewardOwner::Model: return "applied";
        case sim::StoryRewardOwner::Ui: return "ui";
        case sim::StoryRewardOwner::Other: return "other";
        case sim::StoryRewardOwner::Retail: return "ignored";
        case sim::StoryRewardOwner::Missing: return "missing";
    }
    return "unknown";
}

std::string plot_base(std::string_view plot) {
    const size_t slash = plot.find_last_of("\\/");
    return ascii_upper(slash == std::string_view::npos ? plot : plot.substr(slash + 1));
}

std::string_view param_at(const lua::StoryEventDef& def, size_t i) {
    return i < def.event_params.size() ? ascii_trim(def.event_params[i].text) : std::string_view();
}

std::string_view reward_param_at(const lua::StoryEventDef& def, size_t i) {
    return i < def.reward_params.size() ? ascii_trim(def.reward_params[i].text) : std::string_view();
}

bool has_extra_event_params(const lua::StoryEventDef& def) {
    for (size_t i = 1; i < def.event_params.size(); ++i)
        if (!def.event_params[i].empty()) return true;
    return false;
}

std::vector<std::string> list_entries(std::string_view s) {
    std::vector<std::string> out;
    for (const std::string_view item : data::xml_values::to_list(s))
        if (!item.empty()) out.emplace_back(item);
    return out;
}

std::string first_entry(std::string_view s) {
    const auto v = list_entries(s);
    return v.empty() ? std::string() : v.front();
}

int32_t parse_int_or(std::string_view s, int32_t fallback) {
    s = ascii_trim(s);
    if (s.empty()) return fallback;
    char* end = nullptr;
    const std::string copy(s);
    const long v = std::strtol(copy.c_str(), &end, 10);
    return end == copy.c_str() ? fallback : static_cast<int32_t>(v);
}

double parse_float_or(std::string_view s, double fallback) {
    s = ascii_trim(s);
    if (s.empty()) return fallback;
    char* end = nullptr;
    const std::string copy(s);
    const double v = std::strtod(copy.c_str(), &end);
    return end == copy.c_str() || !std::isfinite(v) ? fallback : v;
}

// Mirrors enum_value / battle_keyword / corruption_keyword in engine/lua/src/story_events.cpp.
int32_t story_enum_value(std::string_view s) {
    static constexpr std::pair<std::string_view, int32_t> kNames[] = {
        {"FILTER_NONE", 0}, {"FILTER_FRIENDLY_ONLY", 1}, {"FILTER_NEUTRAL_ONLY", 2}, {"FILTER_ENEMY_ONLY", 3},
        {"FILTER_FRIENDLY_AND_NEUTRAL", 4}, {"FILTER_ENEMY_AND_NEUTRAL", 5}, {"FILTER_FRIENDLY_AND_ENEMY", 6},
        {"GREATER_THAN", 1}, {"LESS_THAN", 2}, {"EQUAL_TO", 3}, {"NOT_EQUAL_TO", 4},
        {"GREATER_THAN_EQUAL_TO", 5}, {"LESS_THAN_EQUAL_TO", 6}};
    s = ascii_trim(s);
    for (const auto& [n, v] : kNames)
        if (ascii_iequals(n, s)) return v;
    return parse_int_or(s, 0);
}

int32_t story_battle_keyword(std::string_view s) {
    static constexpr std::pair<std::string_view, int32_t> kNames[] = {
        {"GROUND", 0}, {"SPACE", 1}, {"EITHER", 2},
        {"FRIENDLY_CONTAINS", 1}, {"FRIENDLY_ONLY_CONTAINS", 2}, {"ENEMY_CONTAINS", 3}, {"ENEMY_ONLY_CONTAINS", 4},
        {"CLASS_FIGHTER", 0}, {"CLASS_BOMBER", 1}, {"CLASS_TRANSPORT", 2}, {"CLASS_CORVETTE", 3},
        {"CLASS_FRIGATE", 4}, {"CLASS_CAPITAL", 5}, {"CLASS_SUPER", 6}};
    s = ascii_trim(s);
    for (const auto& [n, v] : kNames)
        if (s == n) return v;
    return story_enum_value(s);
}

int32_t story_corruption_value(std::string_view s) {
    static constexpr std::string_view kNames[] = {"INTIMIDATION",    "PIRACY",  "KIDNAPPING",   "RACKETEERING",
                                                  "CORRUPT_MILITIA", "BRIBERY", "BLACK_MARKET", "BONDED_CITIZENS"};
    s = ascii_trim(s);
    if (s.empty() || s == "CORRUPTION_ANY") return 0;  // INTIMIDATION satisfies CORRUPTION_ANY (8)
    if (s == "CORRUPTION_NONE") return -1;
    for (int32_t i = 0; i < 8; ++i)
        if (s == kNames[i]) return i;
    return 0;
}

bool is_paramless_reward(std::string_view r) {
    static constexpr std::string_view kNoParam[] = {
        "ACTIVATE_RETRY_DIALOG", "DISABLE_AUTORESOLVE", "DISABLE_BOUNTY_COLLECTION", "DISABLE_DIRECT_INVASION",
        "ENABLE_AUTORESOLVE", "ENABLE_BOUNTY_COLLECTION", "ENABLE_CAMPAIGN_VICTORY_MOVIE", "ENABLE_COMBAT_CINEMATIC",
        "ENABLE_DIRECT_INVASION", "ENABLE_FLEET_COMBINE", "HIDE_AUTORESOLVE", "HIDE_RAID_SLOT", "HIDE_SMUGGLE_SLOT",
        "HIDE_STEAL_SLOT", "HIDE_TUTORIAL_CURSOR", "INFORMATION", "PAUSE_GALACTIC", "PAUSE_GALACTIC_GAME",
        "PAUSE_GAME", "RANDOM_STORY", "REMOVE_ALL_OBJECTIVES", "RESET_GALACTIC_FILTERS", "REVEAL_ALL_PLANETS",
        "SET_SANDBOX_OBJECTIVES", "SHOW_COMMAND_BAR", "SHOW_RAID_SLOT", "SHOW_SMUGGLE_SLOT", "SHOW_SPECIAL_SLOT",
        "SHOW_STEAL_SLOT", "START_CINEMATIC_MODE", "STOP_CINEMATIC_MODE", "STOP_COMMANDBAR_MOVIE",
        "UNPAUSE_GALACTIC", "USE_RETRY_DIALOG"};
    for (std::string_view k : kNoParam)
        if (ascii_iequals(r, k)) return true;
    return false;
}

// Template events: STORY_AI_NOTIFICATION with a parameterized reward whose Reward_Param1 is blank.
bool is_template_event(const lua::StoryEventDef& def) {
    if (!ascii_iequals(def.type, "STORY_AI_NOTIFICATION")) return false;
    if (def.reward_type.empty() || ascii_iequals(def.reward_type, "NONE")) return false;
    if (is_paramless_reward(def.reward_type) || !def.reward_param_list.empty()) return false;
    return def.reward_params.empty() || ascii_trim(def.reward_params[0].text).empty();
}

bool is_driven_trigger_type(std::string_view type) {
    static constexpr std::string_view kUndriven[] = {
        "STORY_CAPTURE_HERO", "STORY_CORRUPTION_INCREASED", "STORY_DIFFICULTY_LEVEL",
        "STORY_FOG_OBJECT_REVEAL", "STORY_FOG_POSITION_REVEAL", "STORY_UNIT_PROXIMITY"};
    for (std::string_view u : kUndriven)
        if (ascii_iequals(type, u)) return false;
    return lua::find_story_event_type(type) != nullptr;
}

std::vector<std::string> undriven_trigger_types() {
    std::vector<std::string> out;
    for (const lua::StoryEventInfo* info : lua::story_event_types())
        if (!is_driven_trigger_type(info->name)) out.emplace_back(info->name);
    std::sort(out.begin(), out.end());
    return out;
}

struct StoryEventEntry {
    std::string campaign, plot, event, event_type, reward, effect, skipped, error;
    bool fired = false, triggered = false, tactical = false;
    std::string trigger_via, trigger_reason;
    std::vector<std::string> errors, failed;
};

std::string story_event_json(const StoryEventEntry& e) {
    return "{\"campaign\": " + json_string(e.campaign) + ", \"plot\": " + json_string(e.plot) + ", \"event\": " + json_string(e.event) +
           ", \"event_type\": " + json_string(e.event_type) + ", \"reward\": " + json_string(e.reward) + ", \"effect\": " +
           json_string(e.effect) + ", \"fired\": " + (e.fired ? "true" : "false") +
           ", \"triggered\": " + (e.triggered ? "true" : "false") + ", \"trigger_via\": " + json_string(e.trigger_via) +
           ", \"trigger_reason\": " + json_string(e.trigger_reason) + ", \"tactical\": " + (e.tactical ? "true" : "false") +
           ", \"skipped\": " + json_string(e.skipped) + ", \"errors\": " + json_strings(e.errors) +
           ", \"error\": " + json_string(e.error) + ", \"failed\": " + json_strings(e.failed) + "}";
}

// Monotonic cursor over StorySession::log() recording the first non-sweep firing cause per (plot_set, plot, event).
struct LogTracker {
    struct Key {
        uint32_t set = 0;
        std::string plot, event;
        auto operator<=>(const Key&) const = default;
    };
    std::map<Key, std::string> via_by_event;
    uint64_t cursor = 0;

    void reset() {
        via_by_event.clear();
        cursor = 0;
    }
    void sync(const sim::StorySession* story) {
        if (!story) return;
        const auto& entries = story->log();
        const uint64_t base = story->log_dropped();
        const uint64_t total = base + static_cast<uint64_t>(entries.size());
        if (cursor < base) cursor = base;
        for (uint64_t pos = cursor; pos < total; ++pos) {
            const sim::StoryLogEntry& e = entries[static_cast<size_t>(pos - base)];
            if (e.via != "sweep") via_by_event.try_emplace(Key{e.plot_set, plot_base(e.plot), ascii_upper(e.event)}, e.via);
        }
        cursor = total;
    }
    const std::string* find(uint32_t set, std::string_view plot, std::string_view event) const {
        const auto it = via_by_event.find(Key{set, plot_base(plot), ascii_upper(event)});
        return it == via_by_event.end() ? nullptr : &it->second;
    }
};

galactic::ConflictKind conflict_kind_of(std::string_view s) {
    return (ascii_iequals(s, "LAND") || ascii_iequals(s, "GROUND")) ? galactic::ConflictKind::Land : galactic::ConflictKind::Space;
}

// Topological prereq order within one plot (deterministic tie-break by XML event index), returning (event_idx, phase).
// For tactical plots (`defer_victory`), events with VICTORY reward run in phase 1 and STORY_VICTORY (+ dependants) in phase 2.
std::vector<std::pair<uint32_t, uint8_t>> ordered_plot_events(const lua::StoryPlot& plot, bool defer_victory) {
    const uint32_t n = static_cast<uint32_t>(plot.events.size());
    std::vector<uint8_t> phase(n, 0);
    if (defer_victory) {
        std::vector<uint32_t> q;
        for (uint32_t i = 0; i < n; ++i) {
            if (ascii_iequals(plot.events[i].type, "STORY_VICTORY")) {
                phase[i] = 2;
                q.push_back(i);
            } else if (ascii_iequals(plot.events[i].reward_type, "VICTORY")) {
                phase[i] = 1;
            }
        }
        for (size_t h = 0; h < q.size(); ++h)
            for (const uint32_t dep : plot.events[q[h]].dependants)
                if (dep < n && phase[dep] < 2) {
                    phase[dep] = 2;
                    q.push_back(dep);
                }
    }
    std::vector<uint32_t> indeg(n, 0);
    std::vector<std::vector<uint32_t>> adj(n);
    for (uint32_t e = 0; e < n; ++e) {
        std::set<uint32_t> deps;
        for (const auto& group : plot.events[e].prereqs)
            for (const uint32_t p : group)
                if (p < n && p != e) deps.insert(p);
        for (const uint32_t p : deps) {
            adj[p].push_back(e);
            ++indeg[e];
        }
    }
    using Item = std::pair<uint8_t, uint32_t>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> ready;
    for (uint32_t i = 0; i < n; ++i)
        if (indeg[i] == 0) ready.push({phase[i], i});
    std::vector<std::pair<uint32_t, uint8_t>> order;
    order.reserve(n);
    std::vector<uint8_t> seen(n, 0);
    while (!ready.empty()) {
        const uint32_t u = ready.top().second;
        ready.pop();
        if (seen[u]) continue;
        seen[u] = 1;
        order.emplace_back(u, phase[u]);
        for (const uint32_t v : adj[u])
            if (--indeg[v] == 0) ready.push({phase[v], v});
    }
    for (uint8_t ph = 0; ph < 3; ++ph)
        for (uint32_t i = 0; i < n; ++i)
            if (!seen[i] && phase[i] == ph) order.emplace_back(i, ph);
    return order;
}

struct DiscoveredTactical {
    std::string plots_file, planet_hint, map_hint;
    galactic::ConflictKind kind = galactic::ConflictKind::Space;
    int32_t owner_player = -1;
};

void record_discovered_tactical(std::vector<DiscoveredTactical>& out, std::set<std::string>& seen_keys,
                                std::string_view file, std::string_view planet, std::string_view map,
                                galactic::ConflictKind kind, int32_t owner_player) {
    file = ascii_trim(file);
    if (file.empty() || ascii_iequals(file, "NONE") || ascii_iequals(file, "TBD")) return;
    if (!seen_keys.insert(ascii_upper(file)).second) return;
    out.push_back({std::string(file), first_entry(planet), std::string(ascii_trim(map)), kind, owner_player});
}

void scan_tactical_plot_sets(const sim::StorySession& story, std::vector<DiscoveredTactical>& out, std::set<std::string>& seen_keys) {
    for (size_t si = 0; si < story.plot_set_count(); ++si) {
        const lua::StoryModel& m = story.model(si);
        const int32_t owner = story.plot_set_player(si);
        for (uint32_t p = 0; p < m.plot_count(); ++p) {
            const lua::StoryPlot& plot = m.plot(p);
            const int32_t powner = plot.player >= 0 ? plot.player : owner;
            for (const lua::StoryEventDef& def : plot.events) {
                if (ascii_iequals(def.type, "STORY_SPACE_TACTICAL"))
                    record_discovered_tactical(out, seen_keys, param_at(def, 0), param_at(def, 1), {}, galactic::ConflictKind::Space, powner);
                else if (ascii_iequals(def.type, "STORY_LAND_TACTICAL"))
                    record_discovered_tactical(out, seen_keys, param_at(def, 0), param_at(def, 1), {}, galactic::ConflictKind::Land, powner);
                if (ascii_iequals(def.reward_type, "LINK_TACTICAL")) {
                    record_discovered_tactical(out, seen_keys, reward_param_at(def, 6), reward_param_at(def, 0), reward_param_at(def, 3),
                                               conflict_kind_of(reward_param_at(def, 1)), powner);
                }
            }
        }
    }
}

void scan_runtime_linked_tactical(const sim::StorySession& story, std::vector<DiscoveredTactical>& out, std::set<std::string>& seen_keys) {
    for (const sim::StoryLinkedTactical& l : story.linked_tactical()) {
        if (l.params.size() < 7) continue;
        const int32_t owner = (l.plot_set >= 0 && static_cast<size_t>(l.plot_set) < story.plot_set_count())
                                  ? story.plot_set_player(static_cast<size_t>(l.plot_set)) : -1;
        record_discovered_tactical(out, seen_keys, l.params[6], l.params[0],
                                   l.params.size() > 3 ? std::string_view(l.params[3]) : std::string_view(),
                                   conflict_kind_of(ascii_trim(l.params[1])), owner);
    }
}

struct StoryAi {
    bool loaded = false;
    ai::AiDefinitions defs;
    ai::EquationSet equations;
    std::vector<std::string> plan_files;
    std::vector<ai::GalacticAiDifficulty> difficulties;
    std::vector<ai::GalacticAiTypeInfo> type_info;
    std::map<std::string, std::string> basic_ai;

    void load(const Data& d) {
        if (!d.vfs) return;
        const vfs::Vfs* files = d.vfs;
        const auto lister = [files](std::string_view g) { return files->list(g); };
        if (!(loaded = ai::load_ai_definitions(*files, ai::list_ai_data(lister), defs))) return;
        ai::load_equation_files(*files, files->list(ai::kPerceptionEquationGlob), equations);
        plan_files = ai::list_plan_files(lister);
        difficulties = ai::load_ai_difficulties(*files);
        type_info = ai::make_galactic_ai_type_info(d.types);
        basic_ai = ai::load_faction_basic_ai(d.rules.factions);
    }
};

struct StorySweepSession {
    sim::GalacticAiWiring galactic_ai;
    std::unique_ptr<sim::SimHost> host;
    std::unique_ptr<sim::CampaignBattles> battles;
    std::vector<sim::StoryPlotSet> sets;
    LogTracker tracker;

    bool start(Data& d, jobs::JobSystem& js, const Args& a, const data::CampaignDef& c, const StoryAi& story_ai, std::string& err) {
        battles.reset();
        host.reset();
        galactic_ai.reset();
        tracker.reset();
        std::vector<std::string> diag;
        if (!d.synthetic) d.setup = galactic::build_campaign_setup(d.db, d.rules, c.name, {}, &diag);
        sim::SessionOptions so;
        so.config.seed = a.seed;
        so.config.players = sim::session_players(d.setup.players.size());
        if (const auto scoring = d.db.constants().get("Game_Scoring_Script_Name")) {
            so.scoring_files = d.files.get();
            so.scoring_script = std::string(*scoring);
        }
        so.scoring_campaign = c.name;
        so.story = true;
        so.story_before_battles = true;
        sim::story_sweep(so);
        const FileProvider* files = d.files.get();
        so.map_loader = [files, synthetic = d.synthetic](const std::string& map_name, terrain::MapData& out) {
            if (!map_name.empty() && files && !ascii_iequals(map_name, "SWP_Space") && !ascii_iequals(map_name, "SWP_Flat_Land"))
                if (terrain::load_map(*files, map_name, out)) return true;
            if (ascii_iequals(map_name, "SWP_Flat_Land")) flat_land_map(out);
            else {
                out = {};
                box_map(out);
                if (synthetic) {
                    terrain::ObjectPlacement actor;
                    actor.type_crc = name_crc("SWP_Corvette");
                    actor.owner = 0;
                    out.objects.push_back(actor);
                }
            }
            return true;
        };
        if (story_ai.loaded) {
            constexpr int32_t kNormal = 1;
            sim::GalacticAiStart& ga = so.galactic_ai_start;
            ga.types = &d.types;
            ga.files = d.files.get();
            ga.defs = &story_ai.defs;
            ga.equations = &story_ai.equations;
            ga.type_info = &story_ai.type_info;
            ga.plan_files = &story_ai.plan_files;
            ga.config.difficulties = story_ai.difficulties;
            ga.config.contrast = &d.crules.contrast;
            ga.config.ai_uses_fog_galactic = d.db.constants().shared.ai_uses_fog_of_war_galactic.value_or(ga.config.ai_uses_fog_galactic);
            for (const std::string_view v : c.raw_values("Markup_Filename")) ga.config.markup_files.emplace_back(v);
            for (size_t p = 0; p < d.setup.players.size(); ++p) {
                galactic::PlayerSetup& ps = d.setup.players[p];
                ga.controlled_players.push_back(static_cast<int32_t>(p));
                const bool neutral = ps.faction < d.rules.factions.size() && d.rules.factions[ps.faction].is_neutral;
                const std::string fac = ps.faction < d.rules.factions.size() ? d.rules.factions[ps.faction].name : std::string();
                const std::string type = ai::campaign_ai_type(c.ai_player_control, story_ai.basic_ai, fac, ps.named);
                const ai::AiPlayerTypeDef* def = type.empty() ? nullptr : story_ai.defs.find_player(type);
                if (!def || neutral) continue;
                ps.human = false;
                ps.ai = true;
                ps.difficulty = game::difficulty_row(d.rules, &def->difficulty, kNormal);
                ga.config.players.push_back({static_cast<int32_t>(p), type, kNormal});
            }
            ga.config.stagger = true;
            ga.story_perception = true;
            so.galactic_ai = true;
        }
        sim::SessionHooks hooks;
        hooks.story = [&](galactic::GalacticSim& g, sim::StoryStart& st) {
            st.plot_sets = sim::campaign_plot_sets(c, g);
            sets = st.plot_sets;
            return !sets.empty();
        };
        hooks.battle_options = [&d](sim::SimHost&, galactic::GalacticSim&, sim::CampaignBattleOptions& b) {
            sim::load_battle_data(b, *d.files, d.rules, d.db.constants(), nullptr, headless::clash_speech_frames(*d.files));
            return true;
        };
        sim::SessionParts parts;
        parts.host = &host;
        parts.battles = &battles;
        parts.galactic_ai = &galactic_ai;
        sim::SessionInputs in;
        in.types = &d.types;
        in.js = &js;
        in.rules = &d.rules;
        in.setup = &d.setup;
        in.crules = &d.crules;
        in.catalog = d.catalog.get();
        in.files = d.files.get();
        diag.clear();
        const sim::SessionResult r = sim::assemble_session(parts, in, so, hooks, &diag);
        if (r.ok() && !host->story() && sets.empty()) return true;
        if (!r.ok() || !host->story()) {
            err = (r.failed == sim::SessionResult::Failed::Story ? "story not started" : "session not assembled") +
                  (r.failed_diag_first < diag.size() ? ": " + diag[r.failed_diag_first] : diag.empty() ? std::string() : ": " + diag.back());
            return false;
        }
        err.clear();
        if (host->story()->plot_set_count() < sets.size()) {
            err = "story partly loaded";
            for (const std::string& m : diag)
                if (m.starts_with("story: ")) err += ": " + m;
        }
        tracker.sync(host->story());
        return true;
    }

    void tick_and_sync(uint32_t ticks) {
        for (uint32_t t = 0; t < ticks && host && host->story(); ++t) {
            host->tick_once();
            tracker.sync(host->story());
        }
    }

    void dismiss_battle(int32_t winner = -1) {
        if (!battles || !host) return;
        for (int i = 0; i < 4 && battles->battle_pending() && !battles->battle(); ++i) {
            host->tick_once();
            tracker.sync(host->story());
        }
        if (!battles->battle()) return;
        sim::sweep_end_battle(*host, *battles, winner >= 0 ? winner : 0);
        tracker.sync(host->story());
    }

    bool start_battle(const Data& d, galactic::ConflictKind kind, PlanetIndex planet, std::string_view map_hint,
                      std::string_view plots_file, int32_t owner_player) {
        if (!battles || !host) return false;
        dismiss_battle();
        if (battles->battle() || battles->battle_pending()) return false;
        const auto* gm = host->galactic_mode();
        const auto* gsim = gm ? gm->sim() : nullptr;
        const size_t nplayers = gsim ? gsim->players().size() : 0;
        const int32_t neutral = gsim ? gsim->neutral_player() : -1;
        int32_t defender = (owner_player >= 0 && static_cast<size_t>(owner_player) < nplayers) ? owner_player : -1;
        if (defender < 0)
            for (size_t i = 0; i < nplayers; ++i)
                if (static_cast<int32_t>(i) != neutral) {
                    defender = static_cast<int32_t>(i);
                    break;
                }
        if (defender < 0) defender = 0;
        int32_t attacker = -1;
        for (size_t i = 0; i < nplayers; ++i)
            if (static_cast<int32_t>(i) != defender && static_cast<int32_t>(i) != neutral) {
                attacker = static_cast<int32_t>(i);
                break;
            }
        if (attacker < 0) attacker = nplayers > 1 ? (defender == 0 ? 1 : 0) : defender;

        const bool space = kind == galactic::ConflictKind::Space;
        std::string resolved_map = space ? "SWP_Space" : "SWP_Flat_Land";
        if (!map_hint.empty() && d.files) {
            terrain::MapData probe;
            if (terrain::load_map(*d.files, std::string(map_hint), probe) && probe.is_space() == space) resolved_map = std::string(map_hint);
        }
        galactic::BattleRequest r;
        r.info.kind = kind;
        r.info.planet = planet;
        r.info.defender = defender;
        r.info.attacker = attacker;
        r.info.map = r.map = resolved_map;
        r.linked = true;
        r.plots_file = std::string(plots_file);
        if (!battles->start_map_battle(std::move(r))) return false;
        for (int i = 0; i < 10 && !battles->battle(); ++i) {
            host->tick_once();
            tracker.sync(host->story());
        }
        if (!sim::sweep_hold_battle(*host, *battles)) return false;
        tracker.sync(host->story());
        return true;
    }
};

std::vector<std::string> story_messages(const sim::StorySession* story, uint64_t from) {
    std::vector<std::string> out;
    if (!story) return out;
    const auto& msgs = story->lua_messages();
    const uint64_t base = story->lua_messages_dropped();
    const uint64_t total = base + static_cast<uint64_t>(msgs.size());
    if (from < base) from = base;
    for (uint64_t pos = from; pos < total; ++pos) {
        std::string_view m = msgs[static_cast<size_t>(pos - base)];
        const size_t space = m.find(' ');
        if (space != std::string_view::npos && m.substr(0, space).find_first_not_of("0123456789") == std::string_view::npos) m.remove_prefix(space + 1);
        out.emplace_back(m);
    }
    return out;
}

std::string planet_type_of(const galactic::GalacticSim& sim, PlanetIndex p) {
    if (p >= sim.planets().size()) return {};
    const uint32_t t = sim.planets()[p].type;
    if (t < sim.rules().types.size()) return sim.rules().types[t].name;
    const auto& names = sim.map().planets.name;
    return p < names.size() ? names[p] : std::string();
}

PlanetIndex find_planet_index(const galactic::GalacticSim& sim, std::string_view name) {
    if (name.empty()) return sim.planets().empty() ? kInvalidPlanet : PlanetIndex{0};
    for (PlanetIndex i = 0; i < sim.planets().size(); ++i)
        if (ascii_iequals(planet_type_of(sim, i), name) || (i < sim.map().planets.name.size() && ascii_iequals(sim.map().planets.name[i], name)))
            return i;
    return kInvalidPlanet;
}

std::string default_planet_type(const galactic::GalacticSim& sim) {
    return sim.planets().empty() ? std::string("SWP_Planet") : planet_type_of(sim, 0);
}

struct OwnerPick {
    bool valid = false;
    int32_t player = -1;
    bool neutral = false;
};

OwnerPick pick_owner_for_filter(std::string_view filter_text, int32_t default_filter, int32_t plot_player,
                                const galactic::GalacticSim& sim) {
    const int32_t filter = filter_text.empty() ? default_filter : story_enum_value(filter_text);
    const int32_t neutral = sim.neutral_player();
    const auto faction_of = [&](int32_t p) -> int32_t {
        return (p >= 0 && static_cast<size_t>(p) < sim.players().size()) ? static_cast<int32_t>(sim.players()[static_cast<size_t>(p)].faction) : -1;
    };
    const int32_t pf = faction_of(plot_player);
    const bool plot_neutral = plot_player >= 0 && plot_player == neutral;
    switch (filter) {
        case 0: case 1: case 4: case 6:
            if (plot_player >= 0) return {true, plot_player, plot_neutral};
            return sim.players().empty() ? OwnerPick{} : OwnerPick{true, 0, neutral == 0};
        case 2:
            return neutral >= 0 ? OwnerPick{true, neutral, true} : OwnerPick{};
        case 3: case 5: {
            for (size_t i = 0; i < sim.players().size(); ++i) {
                const int32_t p = static_cast<int32_t>(i);
                if (p == neutral) continue;
                const int32_t f = faction_of(p);
                if (!((pf >= 0 && f >= 0) ? (f == pf) : (p == plot_player))) return {true, p, false};
            }
            return (filter == 5 && neutral >= 0) ? OwnerPick{true, neutral, true} : OwnerPick{};
        }
        default: return {true, plot_player >= 0 ? plot_player : 0, plot_neutral};
    }
}

enum class DriveOutcome : uint8_t { Driven, MissingTarget, NoMatch };

DriveOutcome drive_event_trigger(StorySweepSession& session, const Data& d, size_t set_idx, uint32_t plot_idx, uint32_t ev_idx,
                                 bool tactical, bool is_last_victory) {
    using namespace lua::story_type;
    sim::StorySession& story = *session.host->story();
    const galactic::GalacticSim& gsim = *session.host->galactic_mode()->sim();
    lua::StoryModel& model = tactical ? *story.tactical_model() : story.model(set_idx);
    const lua::StoryPlot& plot = model.plot(plot_idx);
    const lua::StoryEventDef& def = plot.events[ev_idx];
    const lua::StoryEventState& st = plot.state[ev_idx];
    const int32_t plot_player = model.player_of(plot_idx);
    const std::string_view type = def.type, p1 = param_at(def, 0), p2 = param_at(def, 1), p3 = param_at(def, 2), p4 = param_at(def, 3);
    const std::string planet0 = default_planet_type(gsim);

    if (ascii_iequals(type, "STORY_TRIGGER")) return DriveOutcome::NoMatch;
    if (ascii_iequals(type, "STORY_ELAPSED") || ascii_iequals(type, "STORY_OBJECTIVE_TIMEOUT")) {
        story.sweep_advance_clock(std::max(0.0, parse_float_or(p1, 0.0) - st.timer_acc) + 0.1, set_idx, tactical);
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_FLAG")) {
        const std::string flag_name = first_entry(p1);
        if (flag_name.empty()) return DriveOutcome::MissingTarget;
        const int32_t op = p3.empty() ? 3 : story_enum_value(p3), target = parse_int_or(p2, 0);
        if (op != 1 && op != 2 && op != 3 && op != 5 && op != 6) return DriveOutcome::NoMatch;
        model.set_flag(flag_name, op == 1 ? target + 1 : op == 2 ? target - 1 : target);
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_AI_NOTIFICATION")) {
        const std::string msg = first_entry(p2);
        if (msg.empty()) return DriveOutcome::MissingTarget;
        const std::string obj = first_entry(p1);
        story.sweep_story_event(msg, obj, !obj.empty(), tactical);
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    }

    const auto send_ui = [&](sim::StoryUiEvent kind, std::string name, bool as_tactical) {
        story.notify_ui({kind, as_tactical ? story.tactical_player() : plot_player, 0, std::move(name), as_tactical});
        return DriveOutcome::Driven;
    };
    if (ascii_iequals(type, "STORY_SELECT_PLANET")) return has_extra_event_params(def) ? DriveOutcome::NoMatch : send_ui(sim::StoryUiEvent::SelectPlanet, std::string(p1), false);
    if (ascii_iequals(type, "STORY_ZOOM_INTO_PLANET")) return has_extra_event_params(def) ? DriveOutcome::NoMatch : send_ui(sim::StoryUiEvent::ZoomIntoPlanet, std::string(p1), false);
    if (ascii_iequals(type, "STORY_ZOOM_OUT_PLANET")) return has_extra_event_params(def) ? DriveOutcome::NoMatch : send_ui(sim::StoryUiEvent::ZoomOutPlanet, std::string(p1), false);
    if (ascii_iequals(type, "STORY_MOVIE_DONE")) return has_extra_event_params(def) ? DriveOutcome::NoMatch : send_ui(sim::StoryUiEvent::MovieDone, std::string(p1), false);
    if (ascii_iequals(type, "STORY_CLICK_GUI")) return send_ui(sim::StoryUiEvent::ClickGui, first_entry(p1), tactical);
    if (ascii_iequals(type, "STORY_SPEECH_DONE")) return send_ui(sim::StoryUiEvent::SpeechDone, first_entry(p1), tactical);
    if (ascii_iequals(type, "STORY_MISSION_LOST")) return send_ui(sim::StoryUiEvent::MissionLost, first_entry(p1), false);
    if (ascii_iequals(type, "STORY_BUY_BLACK_MARKET")) return send_ui(sim::StoryUiEvent::BuyBlackMarket, first_entry(p1), false);
    if (ascii_iequals(type, "STORY_OPEN_CORRUPTION")) return send_ui(sim::StoryUiEvent::OpenCorruption, first_entry(p1), false);
    if (ascii_iequals(type, "STORY_GENERIC")) return send_ui(sim::StoryUiEvent::Generic, first_entry(p1), tactical);

    const auto drive_counted = [&](const lua::StoryEventType<lua::StoryObject>& ev_type, sim::TacticalStoryEvent tac_kind,
                                   bool use_tac_notify, std::string_view via) -> DriveOutcome {
        const auto names = list_entries(p1);
        if (names.empty()) return DriveOutcome::MissingTarget;
        const OwnerPick owner = pick_owner_for_filter(p3, 1, plot_player, gsim);
        if (!owner.valid) return DriveOutcome::MissingTarget;
        const auto counts = list_entries(p2);
        const int32_t need = std::clamp(!st.countdowns.empty() ? st.countdowns[0] : (counts.empty() ? 1 : parse_int_or(counts[0], 1)), 1, 64);
        for (int32_t i = 0; i < need; ++i) {
            if (tactical && use_tac_notify) {
                sim::TacticalStoryNotification n;
                n.kind = tac_kind;
                n.player = owner.player;
                n.name = names[0];
                story.notify_tactical(n);
            } else {
                story.sweep_dispatch({ev_type, {names[0], (&ev_type == &kConquer) ? names[0] : planet0, owner.player, owner.neutral, true}},
                                     tactical, via);
            }
        }
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    };
    if (ascii_iequals(type, "STORY_CONQUER")) return drive_counted(kConquer, sim::TacticalStoryEvent::Count, false, "trigger:PlanetOwnerChanged");
    if (ascii_iequals(type, "STORY_CONSTRUCT")) return drive_counted(kConstruct, sim::TacticalStoryEvent::Count, false, "trigger:ProductionCompleted");
    if (ascii_iequals(type, "STORY_DEFEAT_HERO")) return drive_counted(kDefeatHero, sim::TacticalStoryEvent::Count, false, "trigger:ObjectDestroyed");
    if (ascii_iequals(type, "STORY_SELECT_UNIT")) return drive_counted(kSelectUnit, sim::TacticalStoryEvent::SelectUnit, true, "trigger:UiSelectUnit");
    if (ascii_iequals(type, "STORY_ATTACK_HARDPOINT")) return drive_counted(kAttackHardpoint, sim::TacticalStoryEvent::HardpointDestroyed, true, "trigger:TacHardpointDestroyed");
    if (ascii_iequals(type, "STORY_REINFORCE")) return drive_counted(kReinforce, sim::TacticalStoryEvent::Reinforced, true, "trigger:TacReinforced");
    if (ascii_iequals(type, "STORY_UNIT_ARRIVED")) return drive_counted(kUnitArrived, sim::TacticalStoryEvent::UnitArrived, true, "trigger:TacUnitArrived");
    if (ascii_iequals(type, "STORY_FULL_STOP")) return drive_counted(kFullStop, sim::TacticalStoryEvent::FullStop, true, "trigger:TacFullStop");
    if (ascii_iequals(type, "STORY_GARRISON_UNIT")) return drive_counted(kGarrisonUnit, sim::TacticalStoryEvent::Garrisoned, true, "trigger:TacGarrisoned");

    if (ascii_iequals(type, "STORY_DESTROY") || ascii_iequals(type, "STORY_TACTICAL_DESTROY")) {
        const auto names = list_entries(p1);
        if (names.empty()) return DriveOutcome::MissingTarget;
        const auto planets = list_entries(p2), counts = list_entries(p3);
        const int32_t need = std::clamp(!st.countdowns.empty() ? st.countdowns[0] : (counts.empty() ? 1 : parse_int_or(counts[0], 1)), 1, 64);
        if (ascii_iequals(type, "STORY_TACTICAL_DESTROY")) {
            if (!planets.empty()) return DriveOutcome::NoMatch;
            for (int32_t i = 0; i < need; ++i) {
                if (tactical) {
                    sim::TacticalStoryNotification n;
                    n.kind = sim::TacticalStoryEvent::Destroyed;
                    n.name = names[0];
                    story.notify_tactical(n);
                } else {
                    story.sweep_dispatch({kTacticalDestroy, {names[0]}}, false, "trigger:TacDestroyed");
                }
            }
            session.tracker.sync(&story);
            return DriveOutcome::Driven;
        }
        OwnerPick owner{true, -1, false};
        if (!planets.empty() && !(owner = pick_owner_for_filter(p4, 0, plot_player, gsim)).valid) return DriveOutcome::MissingTarget;
        for (int32_t i = 0; i < need; ++i)
            story.sweep_dispatch({kDestroy, {names[0], planets.empty() ? std::string() : planets[0], !planets.empty(), owner.player, owner.neutral}},
                                 false, "trigger:ObjectDestroyed");
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    }

    const auto drive_fleet = [&](const lua::StoryEventType<lua::StoryFleet>& ev_type, bool scoped, std::string_view via) -> DriveOutcome {
        const std::string planet = p1.empty() ? planet0 : first_entry(p1);
        if (planet.empty()) return DriveOutcome::MissingTarget;
        const OwnerPick owner = pick_owner_for_filter(p2, 0, plot_player, gsim);
        if (!owner.valid) return DriveOutcome::MissingTarget;
        lua::StoryFleet fl{.planet = planet, .owner = owner.player, .owner_neutral = owner.neutral,
                           .units = list_entries(p3), .orbit_units = list_entries(p4), .raid = true};
        fl.direct = static_cast<int32_t>(fl.units.size());
        story.sweep_dispatch({ev_type, std::move(fl), scoped ? plot_player : -1}, tactical, via);
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    };
    if (ascii_iequals(type, "STORY_ENTER")) return drive_fleet(kEnter, false, "trigger:FleetArrived");
    if (ascii_iequals(type, "STORY_LAND_ON")) return drive_fleet(kLandOn, false, "trigger:UnitsLanded");
    if (ascii_iequals(type, "STORY_FLEET_BOUNCED")) return drive_fleet(kFleetBounced, false, "trigger:FleetBounced");
    if (ascii_iequals(type, "STORY_INVASION_BOUNCED")) return drive_fleet(kInvasionBounced, true, "trigger:BattleLost");
    if (ascii_iequals(type, "STORY_PLANET_DESTROYED")) return drive_fleet(kPlanetDestroyed, false, "trigger:PlanetDestroyed");

    if (ascii_iequals(type, "STORY_MOVE") || ascii_iequals(type, "STORY_DEPLOY")) {
        lua::StoryMove mv{.planet = first_entry(p2)};
        if (const std::string u = first_entry(p1); !u.empty()) mv.units.push_back(u);
        const bool is_move = ascii_iequals(type, "STORY_MOVE");
        story.sweep_dispatch({is_move ? kMove : kDeploy, std::move(mv)}, false, is_move ? "trigger:FleetArrived" : "trigger:UnitsLanded");
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_CONSTRUCT_LEVEL")) {
        const std::string planet = first_entry(p1);
        if (planet.empty()) return DriveOutcome::MissingTarget;
        story.sweep_dispatch({kConstructLevel, {planet, parse_int_or(p2, 0), !ascii_iequals(p3, "GROUND")}}, false, "trigger:ProductionCompleted");
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_CONQUER_COUNT")) {
        const int32_t need = std::clamp(parse_int_or(p1, 1) - st.count, 1, 256);
        for (int32_t i = 0; i < need; ++i) story.sweep_dispatch({kConquerCount, {planet0}}, false, "trigger:PlanetOwnerChanged");
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_CORRUPTION_CHANGED") || ascii_iequals(type, "STORY_CORRUPTION_TACTICAL_COMPLETE") ||
        ascii_iequals(type, "STORY_CORRUPTION_TACTICAL_FAILED")) {
        const std::string planet = first_entry(p1);
        if (planet.empty()) return DriveOutcome::MissingTarget;
        const int32_t ct = story_corruption_value(p2);
        const bool chg = ascii_iequals(type, "STORY_CORRUPTION_CHANGED"), won = ascii_iequals(type, "STORY_CORRUPTION_TACTICAL_COMPLETE");
        story.sweep_dispatch({chg ? kCorruptionChanged : won ? kCorruptionMissionWon : kCorruptionMissionLost, {planet, ct}}, false,
                             chg ? "trigger:CorruptionChanged" : won ? "trigger:CorruptionMissionComplete" : "trigger:CorruptionMissionFailed");
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_GALACTIC_SABOTAGE")) {
        story.sweep_dispatch({kGalacticSabotage, {first_entry(p1), planet0}}, false, "trigger:GalacticSabotage");
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_TECH_LEVEL") || ascii_iequals(type, "STORY_BEGIN_ERA")) {
        const auto& ev_t = ascii_iequals(type, "STORY_TECH_LEVEL") ? kTechLevel : kBeginEra;
        const int32_t want = parse_int_or(p1, 0);
        if (want == -1) {
            const int32_t base = st.seen_level >= 0 ? st.seen_level : 0;
            if (st.seen_level < 0) story.sweep_dispatch({ev_t, {base}, plot_player}, false, "poll");
            story.sweep_dispatch({ev_t, {base + 1}, plot_player}, false, "poll");
        } else {
            story.sweep_dispatch({ev_t, {want}, plot_player}, false, "poll");
        }
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_ACCUMULATE")) {
        const int32_t raw_op = story_enum_value(p2), op = raw_op == 0 ? 1 : raw_op;
        if (op != 1 && op != 2 && op != 3 && op != 5 && op != 6) return DriveOutcome::NoMatch;
        const double target = parse_float_or(p1, 0.0);
        story.sweep_dispatch({kAccumulate, {op == 1 ? target + 1.0 : op == 2 ? target - 1.0 : target}, plot_player}, false, "poll");
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_WIN_BATTLES") || ascii_iequals(type, "STORY_LOSE_BATTLES")) {
        const bool won = ascii_iequals(type, "STORY_WIN_BATTLES");
        const int32_t want_loc = p2.empty() ? 2 : story_battle_keyword(p2), location = (want_loc == 0) ? 1 : 2;
        const auto p3_list = list_entries(p3);
        const int32_t op = p3_list.size() >= 2 ? story_battle_keyword(p3_list[0]) : 0;
        lua::StoryBattleResult br{.planet = p4.empty() ? planet0 : first_entry(p4), .location = location, .local_player = plot_player};
        if (location == 2 && op >= 1 && op <= 4) {
            std::vector<int32_t> classes;
            for (size_t i = 1; i < p3_list.size(); ++i) classes.push_back(story_battle_keyword(p3_list[i]));
            (op <= 2 ? br.local_classes : br.other_classes) = std::move(classes);
        }
        const int32_t need = std::clamp(parse_int_or(p1, 1) - st.count, 1, 64);
        for (int32_t i = 0; i < need; ++i)
            story.sweep_dispatch({won ? kWinBattles : kLoseBattles, br, plot_player}, false, won ? "trigger:BattleWon" : "trigger:BattleLost");
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_RETREAT")) {
        if (has_extra_event_params(def)) return DriveOutcome::NoMatch;
        story.sweep_dispatch({kRetreat, {std::string(p1)}, plot_player}, false, "trigger:BattleRetreat");
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_LOAD_TACTICAL_MAP")) {
        const std::string planet = first_entry(p1);
        if (planet.empty()) return DriveOutcome::MissingTarget;
        const int32_t kind = ascii_iequals(p3, "SPACE") ? 1 : ascii_iequals(p3, "EITHER") ? 2
                             : (ascii_iequals(p3, "GROUND") || ascii_iequals(p3, "LAND")) ? 0 : parse_int_or(p3, 0);
        if (kind != 0 && kind != 1) return DriveOutcome::NoMatch;
        const PlanetIndex pidx = find_planet_index(gsim, planet);
        if (list_entries(p2).empty() && pidx != kInvalidPlanet) story.load_tactical_map(pidx, kind == 1, session.host->frame());
        else story.sweep_dispatch({kLoadTacticalMap, {planet, kind == 1, [](std::string_view, size_t) { return true; }}}, false, "trigger:LoadTacticalMap");
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_SPACE_TACTICAL") || ascii_iequals(type, "STORY_LAND_TACTICAL")) {
        const bool space = ascii_iequals(type, "STORY_SPACE_TACTICAL");
        const std::string planet_hint = first_entry(p2);
        const PlanetIndex pidx = find_planet_index(gsim, planet_hint);
        if (pidx != kInvalidPlanet && session.start_battle(d, space ? galactic::ConflictKind::Space : galactic::ConflictKind::Land,
                                                           pidx, {}, {}, plot_player)) {
            session.tracker.sync(&story);
            return DriveOutcome::Driven;
        }
        story.sweep_dispatch({space ? kSpaceTactical : kLandTactical, {planet_hint}}, false, "trigger:BattleStarted");
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    }

    if (ascii_iequals(type, "STORY_DESTROY_BASE")) {
        if (has_extra_event_params(def)) return DriveOutcome::NoMatch;
        if (tactical) {
            sim::TacticalStoryNotification n;
            n.kind = sim::TacticalStoryEvent::BaseDestroyed;
            n.name = std::string(p1);
            story.notify_tactical(n);
        } else {
            story.sweep_dispatch({kDestroyBase, {std::string(p1)}}, false, "trigger:TacBaseDestroyed");
            session.tracker.sync(&story);
        }
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_CAPTURE_STRUCTURE")) {
        const std::string name = first_entry(p1);
        if (name.empty() || p2.empty()) return DriveOutcome::MissingTarget;
        const int32_t owner = gsim.player_of_faction(std::string(p2));
        if (tactical && owner >= 0) {
            sim::TacticalStoryNotification n;
            n.kind = sim::TacticalStoryEvent::StructureCaptured;
            n.player = owner;
            n.name = name;
            story.notify_tactical(n);
        } else {
            story.sweep_dispatch({kCaptureStructure, {name, std::string(p2)}}, tactical, "trigger:TacStructureCaptured");
            session.tracker.sync(&story);
        }
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_COMMAND_UNIT")) {
        const std::string unit = first_entry(p1), target = first_entry(p2);
        if (unit.empty()) return DriveOutcome::MissingTarget;
        const double range = parse_float_or(p3, 0.0);
        if (tactical && (target.empty() || range == 0.0)) {
            sim::TacticalStoryNotification n;
            n.kind = sim::TacticalStoryEvent::UnitCommanded;
            n.name = unit;
            story.notify_tactical(n);
        } else {
            story.sweep_dispatch({kCommandUnit, {unit, {}, target, range * 0.5}}, tactical, "trigger:TacUnitCommanded");
            session.tracker.sync(&story);
        }
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_GUARD_UNIT")) {
        const std::string unit = first_entry(p1), guarded = first_entry(p2);
        if (unit.empty() || guarded.empty()) return DriveOutcome::MissingTarget;
        story.sweep_dispatch({kGuardUnit, {unit, guarded}}, tactical, "trigger:TacUnitGuarding");
        session.tracker.sync(&story);
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_CHECK_DESTROYED")) {
        if (!ascii_iequals(p2, "DESTROY_ALL_INDIGENOUS_SPAWNERS") && (p1.empty() || gsim.player_of_faction(std::string(p1)) < 0))
            return DriveOutcome::MissingTarget;
        return DriveOutcome::Driven;
    }
    if (ascii_iequals(type, "STORY_VICTORY")) {
        if (p1.empty()) return DriveOutcome::MissingTarget;
        const int32_t winner = gsim.player_of_faction(std::string(p1));
        if (tactical && is_last_victory && winner >= 0 && session.battles->battle()) {
            sim::sweep_end_battle(*session.host, *session.battles, winner);
            session.tracker.sync(session.host->story());
        } else {
            story.sweep_dispatch({kVictory, {std::string(p1)}}, tactical, "trigger:BattleEnded");
            session.tracker.sync(&story);
        }
        return DriveOutcome::Driven;
    }
    return DriveOutcome::NoMatch;
}

// Evaluates one galactic or tactical event: trigger-first, skipping template/disabled events, falling back to sweep_fire.
struct EventRun {
    StoryEventEntry entry;
    bool opened_battle = false;
    bool replaced = false;
};

EventRun sweep_one_event(StorySweepSession& session, const Data& d, const std::string& campaign_name,
                         size_t set_idx, uint32_t log_set_num, uint32_t plot_idx, uint32_t ev_idx, bool tactical,
                         bool is_last_victory) {
    EventRun out;
    sim::StorySession& story = *session.host->story();
    session.tracker.sync(&story);
    const lua::StoryModel& model = tactical ? *story.tactical_model() : story.model(set_idx);
    const lua::StoryPlot& plot = model.plot(plot_idx);
    const lua::StoryEventDef& def = plot.events[ev_idx];
    const lua::StoryEventState& st = plot.state[ev_idx];

    StoryEventEntry& entry = out.entry;
    entry.campaign = campaign_name;
    entry.plot = plot.name;
    entry.event = def.name;
    entry.event_type = def.type;
    entry.reward = def.reward_type;
    entry.effect = reward_effect(def.reward_type);
    entry.tactical = tactical;

    const std::string plot_name = plot.name, event_name = def.name, event_type = def.type;
    const double inactive_delay = def.inactive_delay;
    const bool plot_active = plot.active, armed = st.armed, disabled = !st.enabled;
    const uint64_t before = story.lua_messages_dropped() + static_cast<uint64_t>(story.lua_messages().size());

    if (const std::string* via = session.tracker.find(log_set_num, plot_name, event_name)) {
        entry.fired = entry.triggered = true;
        entry.trigger_via = *via;
    } else if (is_template_event(def)) {
        entry.trigger_reason = "template_event";
        entry.skipped = "template event (empty reward parameters; filled by script)";
    } else if (disabled) {
        entry.trigger_reason = "disabled";
        entry.skipped = "disabled when its turn came (an earlier event's reward, or its plot's start)";
    } else if (st.fire_count > 0) {
        entry.fired = true;
        entry.trigger_reason = "fired_by_sweep";
    } else {
        try {
            const bool driven_type = is_driven_trigger_type(event_type);
            DriveOutcome outcome = DriveOutcome::NoMatch;
            if (plot_active && armed && driven_type) {
                outcome = drive_event_trigger(session, d, set_idx, plot_idx, ev_idx, tactical, is_last_victory);
                if (!tactical) out.opened_battle = session.battles && session.battles->battle() != nullptr;
                const bool should_tick = outcome == DriveOutcome::Driven &&
                                         (tactical ? (session.host->story() && session.battles->battle() != nullptr) : !out.opened_battle);
                if (should_tick) session.tick_and_sync(kStoryTicks);
            }
            session.tracker.sync(session.host->story());
            if (const std::string* via = session.tracker.find(log_set_num, plot_name, event_name)) {
                entry.fired = entry.triggered = true;
                entry.trigger_via = *via;
            } else {
                if (!plot_active) entry.trigger_reason = "suspended_plot";
                else if (!armed) entry.trigger_reason = "unmet_prereq";
                else if (!driven_type) entry.trigger_reason = "undriven_trigger_type";
                else if (outcome == DriveOutcome::MissingTarget) entry.trigger_reason = "missing_target";
                else if (inactive_delay > 0.0) entry.trigger_reason = "inactive_delay";
                else entry.trigger_reason = "notification_did_not_match";
                if (out.opened_battle) {
                    session.dismiss_battle();
                    out.opened_battle = false;
                }
                if (sim::StorySession* cur = session.host->story()) {
                    // Driving the trigger can itself replace the tactical set. Its indexes
                    // are valid only in the mission that supplied them.
                    // A completed battle still needs its post-event ticks. Replaying its
                    // victory can displace the next linked mission.
                    const bool live = tactical && cur->tactical_model();
                    out.replaced = live && cur->tactical_set_number() != log_set_num;
                    if (!out.replaced) {
                        entry.fired = tactical ? (live && cur->sweep_fire_tactical(plot_idx, ev_idx))
                                               : cur->sweep_fire(set_idx, plot_idx, ev_idx);
                        session.tick_and_sync(kStoryTicks);
                    }
                }
                if (!entry.fired)
                    entry.skipped = inactive_delay > 0.0 ? "has an Inactive_Delay: fires only after that long without input" : "did not fire";
            }
        } catch (const std::exception& x) {
            entry.error = x.what();
            entry.failed.push_back("exception");
            entry.trigger_reason = "exception";
        }
    }
    entry.errors = story_messages(session.host->story(), before);
    return out;
}

bool sweep_tactical_battle(StorySweepSession& session, const Data& d, const Args& a, const std::string& campaign_name,
                           const DiscoveredTactical& dt, PlanetIndex pidx, std::set<std::string>& swept, Progress& progress,
                           const std::function<void(const std::string&, const std::string&)>& record,
                           alamo_headless::AuditOut& coverage, uint32_t& fired_now) {
    sim::StorySession* story = session.host->story();
    if (!story || !story->tactical_model()) {
        session.dismiss_battle();
        return true;
    }
    std::vector<uint32_t> tac_sets{story->tactical_set_number()};
    struct TacEv {
        std::string plot_name, event_name;
        uint8_t phase = 0;
        bool is_victory = false;
    };
    std::vector<TacEv> order;
    {
        const lua::StoryModel& m = *story->tactical_model();
        for (uint32_t p = 0; p < m.plot_count(); ++p) {
            const lua::StoryPlot& plot = m.plot(p);
            if (!plot.in_table) continue;
            for (const auto& [e, ph] : ordered_plot_events(plot, true)) {
                const std::string& ename = plot.events[e].name;
                if (swept.count(plot_base(plot.name) + "|" + ascii_upper(ename))) continue;
                order.push_back({plot.name, ename, ph, ascii_iequals(plot.events[e].type, "STORY_VICTORY")});
            }
        }
    }
    // Defer VICTORY rewards (phase 1) and STORY_VICTORY (+ dependants, phase 2) across all loaded tactical plots.
    std::stable_sort(order.begin(), order.end(), [](const TacEv& x, const TacEv& y) { return x.phase < y.phase; });
    size_t last_victory_idx = order.size();
    for (size_t i = 0; i < order.size(); ++i)
        if (order[i].is_victory) last_victory_idx = i;

    const auto find_logged = [&](std::string_view p, std::string_view e) -> const std::string* {
        for (const uint32_t s : tac_sets)
            if (const std::string* via = session.tracker.find(s, p, e)) return via;
        return nullptr;
    };
    const auto resolve_tac_event = [](const lua::StoryModel& m, std::string_view pname, std::string_view ename,
                                      uint32_t& out_plot, uint32_t& out_ev) -> bool {
        for (uint32_t p = 0; p < m.plot_count(); ++p) {
            if (!m.plot(p).in_table || !ascii_iequals(m.plot(p).name, pname)) continue;
            const uint32_t e = m.find_event(p, ename);
            if (e != UINT32_MAX) {
                out_plot = p;
                out_ev = e;
                return true;
            }
        }
        return false;
    };

    for (size_t i = 0; i < order.size(); ++i) {
        if (a.limit && fired_now >= a.limit) break;
        const TacEv& te = order[i];
        if (!swept.insert(plot_base(te.plot_name) + "|" + ascii_upper(te.event_name)).second) continue;
        const std::string key = "event|" + campaign_name + "|" + te.plot_name + "|" + te.event_name;
        progress.note("begin\t" + key);
        if (ascii_iequals(te.event_name, a.exit_at)) std::_Exit(70);
        story = session.host->story();
        session.tracker.sync(story);
        // A reward can replace the battle before the next event. Reopen the requested
        // mission once for an unlogged event, even if another tactical model is live.
        const auto in_mission = [&] { return story && story->tactical_set_number() == tac_sets.back(); };
        const auto reopen = [&] {
            const bool started = session.start_battle(d, dt.kind, pidx, dt.map_hint, dt.plots_file, dt.owner_player);
            story = session.host->story();
            if (!started || !story || !story->tactical_model()) return false;
            tac_sets.push_back(story->tactical_set_number());
            return true;
        };
        const bool original = in_mission();
        if (story && !original && !find_logged(te.plot_name, te.event_name)) reopen();
        StoryEventEntry entry;
        uint32_t p_idx = 0, e_idx = 0;
        if (const std::string* via = find_logged(te.plot_name, te.event_name)) {
            entry.campaign = campaign_name;
            entry.plot = te.plot_name;
            entry.event = te.event_name;
            entry.tactical = true;
            entry.fired = entry.triggered = true;
            entry.trigger_via = *via;
            if (in_mission() && resolve_tac_event(*story->tactical_model(), te.plot_name, te.event_name, p_idx, e_idx)) {
                const lua::StoryEventDef& def = story->tactical_model()->plot(p_idx).events[e_idx];
                entry.event_type = def.type;
                entry.reward = def.reward_type;
                entry.effect = reward_effect(def.reward_type);
            }
        } else if (in_mission() && resolve_tac_event(*story->tactical_model(), te.plot_name, te.event_name, p_idx, e_idx)) {
            const auto drive = [&] {
                return sweep_one_event(session, d, campaign_name, 0, tac_sets.back(), p_idx, e_idx, true, i == last_victory_idx);
            };
            EventRun run = drive();
            if (original && run.replaced && reopen() &&
                resolve_tac_event(*story->tactical_model(), te.plot_name, te.event_name, p_idx, e_idx)) {
                entry = drive().entry;
                entry.errors.insert(entry.errors.begin(), run.entry.errors.begin(), run.entry.errors.end());
            } else entry = std::move(run.entry);
        } else {
            entry.campaign = campaign_name;
            entry.plot = te.plot_name;
            entry.event = te.event_name;
            entry.tactical = true;
            entry.trigger_reason = "notification_did_not_match";
            entry.skipped = "tactical battle ended before its turn came";
        }
        ++fired_now;
        if (!coverage.checkpoint()) {
            progress.note("stop\t" + key);
            return false;
        }
        record(key, story_event_json(entry));
        if (!a.quiet && (!entry.errors.empty() || !entry.failed.empty()))
            std::printf("  [tactical] %s / %s: %zu message(s)%s\n", te.plot_name.c_str(), te.event_name.c_str(), entry.errors.size(),
                        entry.failed.empty() ? "" : " FAILED");
    }
    session.dismiss_battle();
    return true;
}

}  // namespace

void write_synthetic_story_files(const fs::path& root) {
    const fs::path x = root / "Data/XML";
    write_text(x / "CampaignFiles.xml", "<CampaignFiles><File>SWPCampaigns.xml</File></CampaignFiles>");
    write_text(x / "SWPCampaigns.xml", R"(<Campaigns>
 <Campaign Name="SWP_Header"/>
 <Campaign Name="SWP_Missing"><Story_Name>Sweep_Blue, SWP_Absent.xml</Story_Name></Campaign>
 <Campaign Name="SWP_Story"><Story_Name>Sweep_Blue, SWP_Story_Plots.xml</Story_Name></Campaign>
</Campaigns>)");
    write_text(x / "SWP_Story_Plots.xml", kStoryPlots);
    write_text(x / "SWP_Story.xml", kStoryPlot);
    write_text(root / "Data/Scripts/Story/SWP_Story.lua", kStoryScript);
    write_text(x / "SWP_Tactical_Plots.xml", kTacticalPlots);
    write_text(x / "SWP_Tactical.xml", kTacticalPlot);
    write_text(x / "SWP_Tactical_Land_Plots.xml", kTacticalLandPlots);
    write_text(x / "SWP_Tactical_Land.xml", kTacticalLandPlot);
    write_text(root / "Data/Scripts/Story/SWP_Tactical.lua", kTacticalScript);
}

int story_sweep(Data& d, const Args& a, alamo_headless::AuditOut& coverage, std::string& out_err) {
    std::vector<const data::CampaignDef*> campaigns;
    for (const data::CampaignDef& c : d.db.campaigns())
        if (a.map.empty() || ascii_iequals(c.name, a.map)) campaigns.push_back(&c);
    if (campaigns.empty()) {
        out_err = std::string("sweep story: ") + (a.map.empty() ? "the data has no campaign" : "--map " + a.map + " names no campaign");
        return 2;
    }
    Progress progress;
    progress.crash = [](const std::string& key) {
        StoryEventEntry e;
        std::vector<std::string> part;
        std::stringstream ss(key);
        for (std::string t; std::getline(ss, t, '|');) part.push_back(t);
        if (part.size() == 4) {
            e.campaign = part[1];
            e.plot = part[2];
            e.event = part[3];
        }
        e.error = "the process ended while the event fired";
        e.trigger_reason = "crash";
        e.failed = {"crash"};
        return story_event_json(e);
    };
    const std::string progress_path = a.out.empty() ? std::string() : a.out + ".progress";
    if (!progress_path.empty()) {
        if (a.resume) progress.read(progress_path);
        progress.out.open(path_from_host_string(progress_path), a.resume ? std::ios::binary | std::ios::app : std::ios::binary | std::ios::trunc);
        for (const auto& [key, entry] : progress.done)
            if (entry.find("\"crash\"") != std::string::npos) progress.note("done\t" + key + "\t" + entry);
    }
    std::set<std::string> files_done, tactical_files_done, swept;
    for (const auto& [key, entry] : progress.done) {
        if (key.rfind("file|", 0) == 0) files_done.insert(key.substr(5));
        if (key.rfind("tactical_file|", 0) == 0) tactical_files_done.insert(key.substr(14));
        if (key.rfind("event|", 0) != 0) continue;
        const size_t plot = key.find('|', 6), event = plot == std::string::npos ? plot : key.find('|', plot + 1);
        if (event != std::string::npos) swept.insert(plot_base(key.substr(plot + 1, event - plot - 1)) + "|" + ascii_upper(key.substr(event + 1)));
    }
    std::map<std::string, std::string> results = progress.done;
    const auto note = [&](const std::string& key, const std::string& entry) {
        progress.note("done\t" + key + "\t" + entry);
        results[key] = entry;
    };
    // #2560: an event of a campaign an earlier run began fires in a session without the events before it. The journal
    // keeps which ones, so a second resume still knows.
    std::optional<Restart> restart;
    const auto note_restart = [&](const std::string& key, const Restart& r) {
        note("restart|" + key, r.reason + "\t" + r.first + "\t" + r.after);
    };
    const auto event_name = [](const std::string& key) { return key.substr(key.rfind('|') + 1); };
    const auto record = [&](const std::string& key, const std::string& entry) {
        if (restart && key.starts_with("event|")) {
            if (restart->first.empty()) restart->first = event_name(key);
            note_restart(key, *restart);
        }
        note(key, entry);
    };
    const std::string run_name = "sweep " + a.kind + (a.map.empty() ? std::string() : " " + a.map);
    coverage.set_run_name(run_name);
    const std::string inputs = sweep_inputs(a, run_name);
    const auto known = progress.done.find("inputs");
    bool checkpointed = false;  // an earlier run finished an event, so its coverage document has the data load
    for (const auto& [key, entry] : progress.done) {
        if (!key.starts_with("event|")) continue;
        checkpointed = checkpointed || !progress.crashed(key);
        if (known == progress.done.end()) note_restart(key, {"unrecorded", "", "", {}});
        else if (known->second != inputs) note_restart(key, {"inputs", "", "", {}});
    }
    note("inputs", inputs);
    if (checkpointed) coverage.exclude_recorded();
    jobs::JobSystem js(jobs::JobSystemConfig{a.workers});
    StoryAi story_ai;
    story_ai.load(d);
    uint32_t fired_now = 0;

    for (const data::CampaignDef* campaign : campaigns) {
        if (a.limit && fired_now >= a.limit) break;
        const data::CampaignDef& c = *campaign;
        const std::string& name = c.name;
        if (!needs_story_sweep(c, files_done)) continue;
        const std::string own_events = "event|" + name + "|";
        restart.reset();
        if (const auto it = progress.done.lower_bound(own_events); it != progress.done.end() && it->first.starts_with(own_events)) {
            const bool crash = progress.ended_at.starts_with(own_events);
            restart = Restart{crash ? "crash" : "restart", "", crash ? event_name(progress.ended_at) : "", {}};
        }
        StorySweepSession session;
        std::string err;
        bool live = session.start(d, js, a, c, story_ai, err);
        record("campaign|" + name, "{\"campaign\": " + json_string(name) + ", \"error\": " + json_string(err) + "}");
        if (!live) {
            if (!a.quiet) std::printf("  %s: %s\n", name.c_str(), err.c_str());
            continue;
        }

        std::vector<DiscoveredTactical> tactical_sets;
        std::set<std::string> discovered_keys;
        if (const sim::StorySession* first = session.host->story()) scan_tactical_plot_sets(*first, tactical_sets, discovered_keys);

        struct Ev { size_t set; uint32_t plot, event; };
        std::vector<Ev> events;
        if (const sim::StorySession* first = session.host->story())
            for (size_t si = 0; si < first->plot_set_count(); ++si) {
                const lua::StoryModel& m = first->model(si);
                for (uint32_t p = 0; p < m.plot_count(); ++p)
                    if (m.plot(p).in_table)
                        for (const auto& [e, ph] : ordered_plot_events(m.plot(p), false)) {
                            (void)ph;
                            events.push_back({si, p, e});
                        }
            }

        for (const Ev& ev : events) {
            if (a.limit && fired_now >= a.limit) break;
            if (!live && !(live = session.start(d, js, a, c, story_ai, err))) break;
            const sim::StorySession& story = *session.host->story();
            const lua::StoryPlot& plot = story.model(ev.set).plot(ev.plot);
            const lua::StoryEventDef& def = plot.events[ev.event];
            if (!swept.insert(plot_base(plot.name) + "|" + ascii_upper(def.name)).second) continue;

            const std::string key = "event|" + name + "|" + plot.name + "|" + def.name;
            const bool is_space_tac = ascii_iequals(def.type, "STORY_SPACE_TACTICAL");
            const bool is_land_tac = ascii_iequals(def.type, "STORY_LAND_TACTICAL");
            DiscoveredTactical inline_dt;
            if (is_space_tac || is_land_tac) {
                inline_dt.plots_file = std::string(param_at(def, 0));
                inline_dt.planet_hint = first_entry(param_at(def, 1));
                inline_dt.kind = is_space_tac ? galactic::ConflictKind::Space : galactic::ConflictKind::Land;
                inline_dt.owner_player = story.model(ev.set).player_of(ev.plot);
            }

            progress.note("begin\t" + key);
            if (ascii_iequals(def.name, a.exit_at)) std::_Exit(70);
            EventRun run = sweep_one_event(session, d, name, ev.set, static_cast<uint32_t>(ev.set), ev.plot, ev.event, false, false);
            ++fired_now;
            if (!run.entry.failed.empty() || !session.host->story()) live = false;
            if (!coverage.checkpoint()) {
                progress.note("stop\t" + key);
                return 2;
            }
            record(key, story_event_json(run.entry));
            if (!a.quiet && (!run.entry.errors.empty() || !run.entry.failed.empty()))
                std::printf("  %s / %s: %zu message(s)%s\n", run.entry.plot.c_str(), run.entry.event.c_str(), run.entry.errors.size(),
                            run.entry.failed.empty() ? "" : " FAILED");

            if (live && run.opened_battle) {
                const std::string tac_upper = ascii_upper(inline_dt.plots_file);
                if (!tac_upper.empty() && !tactical_files_done.count(tac_upper) && session.host->story() && session.host->story()->tactical_model()) {
                    const galactic::GalacticSim& gsim = *session.host->galactic_mode()->sim();
                    PlanetIndex pidx = find_planet_index(gsim, inline_dt.planet_hint);
                    if (pidx == kInvalidPlanet && !gsim.planets().empty()) pidx = 0;
                    if (!sweep_tactical_battle(session, d, a, name, inline_dt, pidx, swept, progress, record, coverage, fired_now)) return 2;
                    if (!a.limit || fired_now < a.limit)
                        if (tactical_files_done.insert(tac_upper).second) record("tactical_file|" + tac_upper, "{}");
                } else {
                    session.dismiss_battle();
                }
            } else if (live && session.battles && (session.battles->battle() || session.battles->battle_pending())) {
                if (session.host->story()) scan_runtime_linked_tactical(*session.host->story(), tactical_sets, discovered_keys);
                session.dismiss_battle();
            }
        }

        if (live && session.host->story()) scan_runtime_linked_tactical(*session.host->story(), tactical_sets, discovered_keys);
        for (const DiscoveredTactical& dt : tactical_sets) {
            if (a.limit && fired_now >= a.limit) break;
            const std::string upper_file = ascii_upper(dt.plots_file);
            if (tactical_files_done.count(upper_file)) continue;
            if (!live && !(live = session.start(d, js, a, c, story_ai, err))) break;
            const galactic::GalacticSim& gsim = *session.host->galactic_mode()->sim();
            PlanetIndex pidx = find_planet_index(gsim, dt.planet_hint);
            if (pidx == kInvalidPlanet && !gsim.planets().empty()) pidx = 0;
            if (!session.start_battle(d, dt.kind, pidx, dt.map_hint, dt.plots_file, dt.owner_player)) continue;
            if (!sweep_tactical_battle(session, d, a, name, dt, pidx, swept, progress, record, coverage, fired_now)) return 2;
            if (!a.limit || fired_now < a.limit)
                if (tactical_files_done.insert(upper_file).second) record("tactical_file|" + upper_file, "{}");
        }

        if (live && (!a.limit || fired_now < a.limit))
            for (const sim::StoryPlotSet& set : session.sets)
                if (files_done.insert(ascii_upper(set.plots_file)).second) record("file|" + ascii_upper(set.plots_file), "{}");
    }

    std::vector<std::string> events, campaign_entries;
    size_t fired = 0, triggered = 0, tactical_count = 0, with_errors = 0;
    Restarts restarts;
    for (const auto& [key, entry] : results) {
        if (key.starts_with("restart|")) {
            const size_t first = entry.find('\t') + 1, after = entry.find('\t', first) + 1;
            restarts.add(entry.substr(0, first - 1), entry.substr(first, after - 1 - first), entry.substr(after), event_name(key));
        }
        if (key.rfind("campaign|", 0) == 0) campaign_entries.push_back(entry);
        if (key.rfind("event|", 0) != 0) continue;
        events.push_back(entry);
        fired += entry.find("\"fired\": true") != std::string::npos;
        triggered += entry.find("\"triggered\": true") != std::string::npos;
        tactical_count += entry.find("\"tactical\": true") != std::string::npos;
        with_errors += entry.find("\"errors\": []") == std::string::npos || entry.find("\"failed\": []") == std::string::npos;
    }
    std::printf("sweep %s: %zu campaigns started, %zu events (%zu tactical), %zu fired (%zu triggered), %zu with errors\n",
                a.kind.c_str(), campaign_entries.size(), events.size(), tactical_count, fired, triggered, with_errors);
    if (const size_t n = restarts.affected())
        std::printf("sweep %s: %zu results are not comparable with a continuous run (restarts)\n", a.kind.c_str(), n);
    if (a.out.empty()) return 0;
    const auto list = [](const std::vector<std::string>& v) {
        std::string o = "[";
        for (size_t i = 0; i < v.size(); ++i) o += (i ? ",\n    " : "\n    ") + v[i];
        return o + (v.empty() ? "]" : "\n  ]");
    };
    const std::string doc = "{\n  \"schema\": \"alamo.sweep\",\n  \"version\": " + std::string(kSweepVersion) + ",\n  \"run\": " + json_string(run_name) + ",\n  \"kind\": " +
                            json_string(a.kind) + coverage.sweep_fields() + ",\n  \"map\": " + json_string(a.map) +
                            ",\n  \"restarts\": " + restarts.json() +
                            ",\n  \"undriven_triggers\": " + json_strings(undriven_trigger_types()) +
                            ",\n  \"types\": [],\n  \"scripts\": [],\n  \"campaigns\": " + list(campaign_entries) +
                            ",\n  \"events\": " + list(events) + "\n}\n";
    std::ofstream out(path_from_host_string(a.out), std::ios::binary);
    out << doc;
    if (!out.flush()) {
        out_err = "--sweep-out: cannot write " + a.out;
        return 2;
    }
    progress.out.close();
    std::error_code ec;
    fs::remove(path_from_host_string(progress_path), ec);
    std::printf("wrote %s\n", a.out.c_str());
    return 0;
}

}  // namespace alamo_headless::sweep
#endif
