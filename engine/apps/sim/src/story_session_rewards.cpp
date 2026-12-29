#include "story_session_impl.hpp"

#include "alamo/sim/story_rewards.hpp"
#include "story_random_story.hpp"  // mcx6 RANDOM_STORY

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <unordered_map>

#include "alamo/commands/pipeline.hpp"  // INVADE_PLANET
#include "alamo/core/sim_rng.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/lua/story_events.hpp"

namespace alamo::sim {

namespace {

int32_t to_int(std::string_view s, int32_t fallback) {
    s = ascii_trim(s);
    if (s.empty()) return fallback;
    bool neg = false;
    size_t i = 0;
    if (s[0] == '-' || s[0] == '+') {
        neg = s[0] == '-';
        i = 1;
    }
    if (i >= s.size()) return fallback;
    int64_t v = 0;
    for (; i < s.size(); ++i) {
        if (s[i] < '0' || s[i] > '9') break;  // "2.0" -> 2
        v = v * 10 + (s[i] - '0');
        if (v > 0x7FFFFFFF) return fallback;
    }
    return static_cast<int32_t>(neg ? -v : v);
}

}  // namespace

// Story reward INVADE_PLANET 0x45f5c0 (A1_READINGS §31.6). Nothing when the planet is friendly to the plot's player.
// Otherwise the first ground unit (a galactic land transport) among the direct contents of the fleets in orbit that are
// friendly to the plot's player (orbit order, content order) whose type name, upper-cased, equals `company` exactly
// (no filter when empty; a mismatch is logged) goes alone into one Invade event issued as the LOCAL player, not the plot's
// player. The galactic executor (0x48ff50) then applies its pause / linked-battle gates and lands the unit only when the
// local player owns it, so an AI plot's reward does nothing. [port] The event runs on the direct path at this frame (the
// original queues it for the next command step, before the next tick); the combatant test (vf+0x138) is the unit kind.
void StorySession::invade_planet_reward(int32_t plot_player, PlanetIndex planet, const std::string& company) {
    const auto friendly = [this, plot_player](int32_t owner) { return owner >= 0 && sim_->allied(owner, plot_player); };
    const galactic::PlanetState& ps = sim_->planets()[planet];
    if (friendly(ps.owner)) return;
    const objects::ObjectStore& store = sim_->store();
    for (const uint32_t f : ps.orbit) {
        const galactic::FleetState& fl = sim_->fleets()[f];
        if (!fl.alive || !friendly(fl.owner)) continue;
        for (const objects::ObjectHandle u : fl.contents) {
            if (!store.alive(u) || sim_->rules().types[store.type(u)].kind != galactic::UnitKind::GroundUnit) continue;
            std::string name = sim_->rules().types[store.type(u)].name;
            ascii_upper_in_place(name);
            if (!company.empty() && name != company) {
                lua_messages_.push_back(std::to_string(frame_) + " story: INVADE PLANET - " + name + " does not match " + company);
                continue;
            }
            const int32_t issuer = sim_->local_player();
            if (issuer < 0 || issuer > 0xFF) return;  // the galactic sim's player ids are uint8_t (refuse, never truncate)
            commands::EventData ev(commands::EventType::Invade);
            ev.set("planet", static_cast<uint32_t>(store.id(ps.object)));
            ev.set_ids("units", {static_cast<uint32_t>(store.id(u))});
            gates_.script_invade = true;  // the story's own invasion is not refused by its invasion locks
            sync_gates();
            if (lua_->bridge.pipeline)
                lua_->bridge.pipeline->execute_direct(frame_, static_cast<uint16_t>(issuer), commands::CommandSource::Script, ev);
            else
                sim_->execute(static_cast<uint8_t>(issuer), ev);
            gates_.script_invade = false;
            sync_gates();
            return;
        }
    }
}

// the rewards the session applies, one handler per Reward_Type name (story_rewards.hpp: the Session rows; the
// coverage test fails for a Session row without one). Names are unique, so the table order is not a dispatch order. The STY1
// families' handlers are in story_rewards_apply.cpp.
std::span<const StorySession::RewardHandler> StorySession::reward_handlers() {
    static constexpr RewardHandler kHandlers[] = {
        {"SET_TECH_LEVEL", &StorySession::reward_set_tech_level},
        {"CREDITS", &StorySession::reward_credits},
        {"LINK_TACTICAL", &StorySession::reward_link_tactical},
        {"ENABLE_FOW", &StorySession::reward_enable_fow},
        {"SWITCH_CONTROL", &StorySession::reward_switch_control},
        {"ENABLE_VICTORY", &StorySession::reward_enable_victory},
        {"VICTORY", &StorySession::reward_enable_victory},
        {"SET_TACTICAL_MAP", &StorySession::reward_set_tactical_map},
        {"GIVE_BLACK_MARKET", &StorySession::reward_give_black_market},
        {"SABOTAGE_STRUCTURE", &StorySession::reward_sabotage_structure},
        {"INVADE_PLANET", &StorySession::reward_invade_planet},
        {"LOCK_UNIT", &StorySession::reward_lock_unit},
        {"BUILDABLE_UNIT", &StorySession::reward_buildable_unit},
        {"ENABLE_BUILDABLE", &StorySession::reward_enable_buildable},
        {"REMOVE_CORRUPTION", &StorySession::reward_remove_corruption},
        {"REVEAL_PLANET", &StorySession::reward_reveal_planet},
        {"REVEAL_ALL_PLANETS", &StorySession::reward_reveal_all_planets},
        {"ENABLE_GALACTIC_REVEAL", &StorySession::reward_enable_galactic_reveal},
        {"SET_PLANET_VISIBILITY_LEVEL", &StorySession::reward_set_planet_visibility_level},
        {"DISABLE_BUILDABLE", &StorySession::reward_disable_buildable},
        {"UNIQUE_UNIT", &StorySession::reward_unique_unit},
        {"SPAWN_HERO", &StorySession::reward_unique_unit},
        {"SET_MAX_TECH_LEVEL", &StorySession::reward_set_max_tech_level},
        {"DISABLE_AUTORESOLVE", &StorySession::reward_disable_autoresolve},
        {"ENABLE_AUTORESOLVE", &StorySession::reward_disable_autoresolve},
        {"RESTRICT_AUTORESOLVE", &StorySession::reward_restrict_autoresolve},
        {"TRIGGER_AI", &StorySession::reward_trigger_ai},
        {"PICK_PLANET", &StorySession::reward_pick_planet},
        {"RANDOM_STORY", &StorySession::reward_random_story},
        {"SET_PLANET_RESTRICTED", &StorySession::reward_set_planet_restricted},
        {"PLANET_FACTION", &StorySession::reward_planet_faction},
        {"FORCE_RESPAWN", &StorySession::reward_force_respawn},
        {"REMOVE_UNIT", &StorySession::reward_remove_unit},
        {"NEW_POWER_FOR_ALL", &StorySession::reward_new_power_for_all},
        {"REMOVE_POWER_FROM_ALL", &StorySession::reward_new_power_for_all},
        {"MOVE_FLEET", &StorySession::reward_move_fleet},
        {"DISABLE_DIRECT_INVASION", &StorySession::reward_disable_direct_invasion},
        {"ENABLE_DIRECT_INVASION", &StorySession::reward_disable_direct_invasion},
        {"SET_PLANET_SPAWN", &StorySession::reward_set_planet_spawn},
        {"SET_WEATHER", &StorySession::reward_set_weather},
        {"SWITCH_SIDES", &StorySession::reward_switch_sides},
        {"STATISTIC_CHANGE", &StorySession::reward_statistic_change},
        {"FORCE_RETREAT", &StorySession::reward_force_retreat},
        {"SET_HEALTH", &StorySession::reward_force_retreat},
        {"SET_SPAWN", &StorySession::reward_force_retreat},
        {"DISABLE_SPECIAL_STRUCTURE", &StorySession::reward_force_retreat},
        {"LOAD_CAMPAIGN", &StorySession::reward_load_campaign},
        {"TUTORIAL_PLAYER", &StorySession::reward_tutorial_player},
        {"FINISHED_TUTORIAL", &StorySession::reward_finished_tutorial},
        {"DISABLE_EVENT", &StorySession::reward_disable_event},
        {"ENABLE_EVENT", &StorySession::reward_disable_event},
        {"SKIRMISH_RULES", &StorySession::reward_skirmish_rules},
        {"RESET_GALACTIC_FILTERS", &StorySession::reward_reset_galactic_filters},
        {"SET_SANDBOX_OBJECTIVES", &StorySession::reward_set_sandbox_objectives},
        {"ENABLE_INVASION", &StorySession::reward_enable_invasion},
        {"RESTRICT_SABOTAGE", &StorySession::reward_restrict_sabotage},
        {"RESTRICT_CORRUPTION", &StorySession::reward_restrict_corruption},
        {"ENABLE_FLEET_COMBINE", &StorySession::reward_enable_fleet_combine},
        {"ENABLE_BOUNTY_COLLECTION", &StorySession::reward_enable_bounty_collection},
        {"DISABLE_BOUNTY_COLLECTION", &StorySession::reward_enable_bounty_collection},
        {"ENABLE_CAMPAIGN_VICTORY_MOVIE", &StorySession::reward_enable_campaign_victory_movie},
        {"ENABLE_SABOTAGE", &StorySession::reward_enable_sabotage},
        {"ENABLE_COMBAT_CINEMATIC", &StorySession::reward_enable_combat_cinematic},
        {"RESTRICT_BLACK_MARKET", &StorySession::reward_restrict_black_market},
        {"RESTRICT_ALL_ABILITIES", &StorySession::reward_restrict_all_abilities},
        {"DISABLE_REINFORCEMENTS", &StorySession::reward_disable_reinforcements},
        {"DISABLE_RETREAT", &StorySession::reward_disable_retreat},
        {"CHANGE_OWNER", &StorySession::reward_change_owner},
        {"DESTROY_OBJECT", &StorySession::reward_change_owner},
        {"BOMBARD_DELAY", &StorySession::reward_change_owner},
    };
    return kHandlers;
}

bool StorySession::tactical_set(const Set& s) const { return tactical_ && tactical_->set.get() == &s; }

bool StorySession::has_reward_handler(std::string_view name) {
    for (const RewardHandler& h : reward_handlers())
        if (h.name == name) return true;
    return false;
}

std::vector<std::string_view> StorySession::reward_names() {
    std::vector<std::string_view> out;
    for (const RewardHandler& h : reward_handlers()) out.push_back(h.name);
    return out;
}

void StorySession::apply_reward(Set& s, uint32_t plot, const std::string& type, const std::vector<std::string>& params) {
    // A reward can fire further events, whose rewards nest here.
    RewardSource outer = std::exchange(reward_, {s.model.player_of(plot), std::string(s.model.firing_planet())});
    dispatch_reward(s, type, params);
    reward_ = std::move(outer);
}

void StorySession::dispatch_reward(Set& s, const std::string& type, const std::vector<std::string>& params) {
    static const auto kDispatch = [] {
        std::unordered_map<std::string_view, void (StorySession::*)(Set&, const std::string&, const std::vector<std::string>&)> m;
        for (const RewardHandler& h : reward_handlers()) m.emplace(h.name, h.fn);
        return m;
    }();
    if (const auto it = kDispatch.find(type); it != kDispatch.end()) {
        (this->*it->second)(s, type, params);
        return;
    }
    if (const StoryRewardRow* row = find_story_reward(type); row && row->owner == StoryRewardOwner::Session) {
        note("reward " + type + " has no handler");  // the coverage table says the session owns it: a table / handler mismatch
    } else if (row && row->owner == StoryRewardOwner::Missing) {
        note("reward " + type + " not implemented (story ledger: missing)");  // retail acts, the port skips it
    } else if (!row) {
        // a Reward_Type the coverage table does not know (a mod's, or a typo) is logged instead of falling off
        // silently; nothing is applied [port: retail's dispatcher ignores an unknown type, 0x456970 default case [M]].
        note("reward " + type + " unknown (no row in the story reward table)");
    }
}

// SET_TECH_LEVEL
void StorySession::reward_set_tech_level(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    const int32_t player = sim_->player_of_faction(at(0));
    // REMAINING_GAPS 1.4 (0x461fc0): raises the max first when needed, then Set_Tech_Level with the sweep.
    const int32_t level = to_int(at(1), 1);
    if (player >= 0 && sim_->max_tech_level(player) < level) sim_->set_max_tech_level(player, level);
    if (player >= 0) sim_->set_tech_level(player, level, true);
}

// CREDITS
void StorySession::reward_credits(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    if (reward_.player >= 0) sim_->add_credits(reward_.player, static_cast<float>(to_int(at(0), 0)), true);  // 0x456970: notify on (A2K_T10 Q3)
}

// LINK_TACTICAL: wave 2a: recorded for the battle host / begin_battle (not applied here)
void StorySession::reward_link_tactical(Set& s, const std::string& /*type*/, const std::vector<std::string>& params) {
    StoryLinkedTactical l;
    l.frame = frame_;
    l.plot_set = static_cast<int32_t>(s.number);
    l.params = params;
    linked_.push_back(std::move(l));
}

// ENABLE_FOW: fog follow-up (legacy docs/re/FOG_OF_WAR.md §6.6): no Param1 -> FOW off; atoi(P1) 0 -> off + hidden
void StorySession::reward_enable_fow(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    const std::string p1 = std::string(ascii_trim(at(0)));
    if (enable_fow_) enable_fow_(!p1.empty(), static_cast<int32_t>(std::atoi(p1.c_str())));
}

// SWITCH_CONTROL: q6 (legacy docs/re/AI_GALACTIC.md §1.2, reward case 0x30): the host's AI (header)
void StorySession::reward_switch_control(Set& s, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    StorySwitchControl sw;
    sw.frame = frame_;
    sw.plot_set = s.number;
    sw.player_text = std::string(ascii_trim(at(0)));
    sw.ai_type = std::string(ascii_trim(at(1)));
    if (sw.player_text.rfind("#player:", 0) == 0) {
        const int32_t p = to_int(sw.player_text.substr(8), -1);
        sw.player = p >= 0 && static_cast<size_t>(p) < sim_->players().size() ? p : -1;
    } else {
        sw.player = sim_->player_of_faction(sw.player_text);
    }
    if (switch_control_) switch_control_(sw);
}

// ENABLE_VICTORY / VICTORY: story t06 wiring: tactical plot set -> the battle
void StorySession::reward_enable_victory(Set& s, const std::string& type, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    const bool tactical = tactical_ && tactical_->set.get() == &s;
    const std::string p1 = std::string(ascii_trim(at(0))), p2 = std::string(ascii_trim(at(1)));
    if (tactical && type == "ENABLE_VICTORY" && enable_victory_)
        enable_victory_(!p1.empty(), static_cast<int32_t>(std::atoi(p1.c_str())));
    else if (tactical && type == "VICTORY" && victory_)
        victory_(p1, std::atoi(p2.c_str()) != 0);
    else if (!tactical && type == "ENABLE_VICTORY" && !p1.empty()) {  // the galactic monitor
        if (std::atoi(p1.c_str()) == 0) sim_->victory_hold_raise();
        else sim_->victory_hold_release();
    } else if (!tactical && type == "VICTORY") {  // campaign end (0x462b70 on the galactic monitor)
        const int32_t player = sim_->player_of_faction(p1);
        if (player < 0) lua_messages_.push_back(std::to_string(frame_) + " story: Unable to find faction " + p1 + " to force victory");
        else sim_->story_victory(player, std::atoi(p2.c_str()) != 0);
    }
}

// SET_TACTICAL_MAP
void StorySession::reward_set_tactical_map(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // S4 (legacy docs/re/L1_S4_REMAINING.md §4.4, 0x461d90): Reward_Param1 = map file; Reward_Param2 location via the CRC keyword map
    // (SPACE 1 -> space slot; 0 / missing -> land slot; anything else: "invalid location (GROUND/SPACE)", ignored);
    // Reward_Param3 = a faction name kept with the slot (forced faction [M], not applied by the port).
    const std::string loc_text = at(1);
    const std::string_view loc = ascii_trim(loc_text);
    const std::string map = std::string(ascii_trim(at(0)));
    if (loc.empty() || loc == "0" || ascii_iequals(loc, "GROUND") || ascii_iequals(loc, "LAND")) tactical_map_[0] = map;
    else if (ascii_iequals(loc, "SPACE") || loc == "1") tactical_map_[1] = map;
    else lua_messages_.push_back(std::to_string(frame_) + " story: SET_TACTICAL_MAP failed due to invalid location (GROUND/SPACE): '" +
                                 std::string(loc) + "' (" + std::to_string(params.size()) + " params)");
}

// --- P4 lua (P4_SIM_SYSTEMS 1.4 / 2.4) ---
// GIVE_BLACK_MARKET: 0x7E: the item whose Name equals Param1 (exact), to the plot's player, free
void StorySession::reward_give_black_market(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    const std::string item = at(0);
    if (reward_.player >= 0) sim_->bm_give_item(reward_.player, ascii_trim(item));
}

// SABOTAGE_STRUCTURE
void StorySession::reward_sabotage_structure(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // 0x81: Param1 planet, Param2 structure type: the first structure of that type there is destroyed (no cost, no
    // saboteur; GALACTIC_SABOTAGE to every plot set, counter + 1). L1P4_LUA_GAPS 3: both params required; Param1 is a
    // game object type name (case-insensitive), the planet is the first planet row of that type (no map-name match);
    // Param2 the structure type, ground special structures only (GalacticSim::sabotage_structure_reward).
    const std::string p1 = std::string(ascii_trim(at(0))), p2 = std::string(ascii_trim(at(1)));
    if (p1.empty() || p2.empty()) {
        lua_messages_.push_back(std::to_string(frame_) +
                                " story: SABOTAGE_STRUCTURE takes two parameters, a planet name and building type");
    } else {
        PlanetIndex row = kInvalidPlanet;
        for (PlanetIndex i = 0; i < sim_->planets().size() && row == kInvalidPlanet; ++i)
            if (ascii_iequals(planet_type_name(i), p1)) row = i;
        const uint32_t type_index = sim_->rules().find_type(p2);
        if (row == kInvalidPlanet)
            lua_messages_.push_back(std::to_string(frame_) + " story: SABOTAGE_STRUCTURE failed due to invalid planet " + p1);
        else if (type_index == galactic::kNoIndex || !sim_->sabotage_structure_reward(row, type_index))
            lua_messages_.push_back(std::to_string(frame_) + " story: SABOTAGE_STRUCTURE failed due to non-existent structure " + p2);
    }
}

// --- end P4 lua ---
// --- a1h t04 (A1_READINGS §31.6) ---
// INVADE_PLANET
void StorySession::reward_invade_planet(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    const std::string p1 = std::string(ascii_trim(at(0))), p2 = std::string(ascii_trim(at(1)));
    PlanetIndex row = kInvalidPlanet;
    for (PlanetIndex i = 0; !p1.empty() && i < sim_->planets().size() && row == kInvalidPlanet; ++i)
        if (ascii_iequals(planet_type_name(i), p1)) row = i;
    if (!p1.empty() && row == kInvalidPlanet)  // [port] the original logs and then crashes on the null planet
        lua_messages_.push_back(std::to_string(frame_) + " story: INVADE_PLANET unable to find planet " + p1);
    else if (row != kInvalidPlanet)
        invade_planet_reward(reward_.player, row, p2);
}

// --- OI lua (P4_SIM_SYSTEMS 3.3 / 6.4) ---
// LOCK_UNIT
void StorySession::reward_lock_unit(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // 0x4D: Param1 = unit type name (shipped data), locked for the plot's player in the same list as the super-weapon
    // hack and Lua Lock_Tech (GalacticSim::lock_type). Unknown type: logged, ignored [port message].
    const std::string p1 = at(0);
    const uint32_t type_index = sim_->rules().find_type(ascii_trim(p1));
    if (reward_.player >= 0 && type_index != galactic::kNoIndex) sim_->lock_type(reward_.player, type_index, true);
    else if (type_index == galactic::kNoIndex)
        lua_messages_.push_back(std::to_string(frame_) + " story: LOCK_UNIT failed due to unknown unit type '" + p1 + "'");
}

// BUILDABLE_UNIT
void StorySession::reward_buildable_unit(Set& /*s*/, const std::string& type, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // REMAINING_GAPS 1.5 item 2 (reward 1, 0x45e8b0): Param1 leaves the locked list and joins the unlocked list,
    // Param2 (the type it supersedes, e.g. Z95 -> X-Wing) joins the locked list; then the Good_Side_Name faction
    // raises its tech when no sliceable candidate remains (GalacticSim::buildable_unit_reward).
    const std::string p1 = at(0), p2 = at(1);
    const uint32_t type_index = sim_->rules().find_type(ascii_trim(p1));
    const uint32_t obsolete = ascii_trim(p2).empty() ? galactic::kNoIndex : sim_->rules().find_type(ascii_trim(p2));
    if (reward_.player >= 0 && type_index != galactic::kNoIndex) sim_->buildable_unit_reward(reward_.player, type_index, obsolete);
    else if (type_index == galactic::kNoIndex)
        lua_messages_.push_back(std::to_string(frame_) + " story: " + type + " failed due to unknown unit type '" + p1 + "'");
}

// ENABLE_BUILDABLE
void StorySession::reward_enable_buildable(Set& /*s*/, const std::string& type, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // REMAINING_GAPS 1.5 (reward 0x70): Param1 leaves the plot player's production-disabled list (GUI build bar and
    // AI production only; not buildability, not an unlock).
    const std::string p1 = at(0);
    const uint32_t type_index = sim_->rules().find_type(ascii_trim(p1));
    if (reward_.player >= 0 && type_index != galactic::kNoIndex) sim_->set_production_disabled(reward_.player, type_index, false);
    else if (type_index == galactic::kNoIndex)
        lua_messages_.push_back(std::to_string(frame_) + " story: " + type + " failed due to unknown unit type '" + p1 + "'");
}

// REMOVE_CORRUPTION
void StorySession::reward_remove_corruption(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // Param1 planet (map name, else planet type name [port]): a corrupted planet starts the
    // timed removal (wrapper 0x3f6770, GRC 4.3) over Param2 seconds (default 10.0; the sim's guard refuses an
    // uncorrupted planet or a running transition). No shipped event uses it.
    const std::string p1 = at(0);
    const std::string_view pn = ascii_trim(p1);
    const auto& names = sim_->map().planets.name;
    PlanetIndex row = kInvalidPlanet;
    for (PlanetIndex i = 0; i < sim_->planets().size() && row == kInvalidPlanet; ++i)
        if ((i < names.size() && ascii_iequals(names[i], pn)) || ascii_iequals(planet_type_name(i), pn)) row = i;
    if (row == kInvalidPlanet)
        lua_messages_.push_back(std::to_string(frame_) + " story: REMOVE_CORRUPTION failed due to unknown planet '" + p1 + "'");
    else {
        const std::string p2 = std::string(ascii_trim(at(1)));
        const float seconds = p2.empty() ? 10.0f : std::strtof(p2.c_str(), nullptr);
        sim_->begin_corruption_removal(row, seconds);
    }
}

// --- GRC reveal (legacy docs/re/GALACTIC_REVEAL_CORRUPTION.md §1.5, 0x456970) ---
// REVEAL_PLANET
void StorySession::reward_reveal_planet(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // 0x33: Param1 planet TYPE name, Param2 int; both required (else a no-op): every planet of that type gets the
    // local player's revealed byte := atoi(Param2) != 0.
    const std::string p1 = std::string(ascii_trim(at(0))), p2 = std::string(ascii_trim(at(1)));
    if (!p1.empty() && !p2.empty()) {
        const uint32_t type_index = sim_->rules().find_type(p1);
        if (type_index != galactic::kNoIndex) sim_->reveal_planets_of_type(type_index, to_int(p2, 0) != 0);
        else lua_messages_.push_back(std::to_string(frame_) + " story: REVEAL_PLANET failed due to unknown planet type '" + p1 + "'");
    }
}

// REVEAL_ALL_PLANETS: 0x39
void StorySession::reward_reveal_all_planets(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& /*params*/) {
    sim_->reveal_all_planets();
}

// ENABLE_GALACTIC_REVEAL: 0x44: auto-reveal := atoi(Param1) != 0; missing Param1 -> logged
void StorySession::reward_enable_galactic_reveal(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    const std::string p1 = std::string(ascii_trim(at(0)));
    if (p1.empty()) lua_messages_.push_back(std::to_string(frame_) + " story: ENABLE_GALACTIC_REVEAL failed due to missing Param1");
    else sim_->set_planet_auto_reveal(to_int(p1, 0) != 0);
}

// SET_PLANET_VISIBILITY_LEVEL
void StorySession::reward_set_planet_visibility_level(Set& /*s*/, const std::string& type, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // 0x51 (GRC 2.3, 0x461a60): Param1 planet (map name, else planet type name [port], as REMOVE_CORRUPTION), Param2
    // faction, Param3 level name or "none" (remove), Param4 entry key, Param5 seconds (missing = -1 = never).
    const std::string p1 = at(0);
    const std::string_view pn = ascii_trim(p1);
    const auto& names = sim_->map().planets.name;
    PlanetIndex row = kInvalidPlanet;
    for (PlanetIndex i = 0; i < sim_->planets().size() && row == kInvalidPlanet; ++i)
        if ((i < names.size() && ascii_iequals(names[i], pn)) || ascii_iequals(planet_type_name(i), pn)) row = i;
    const std::string p2 = std::string(ascii_trim(at(1))), p3 = std::string(ascii_trim(at(2))), p4 = std::string(ascii_trim(at(3))),
                      p5 = std::string(ascii_trim(at(4)));
    const float seconds = p5.empty() ? -1.0f : static_cast<float>(std::atof(p5.c_str()));
    if (row == kInvalidPlanet)
        lua_messages_.push_back(std::to_string(frame_) + " story: " + type + " failed due to unknown planet '" + p1 + "'");
    else
        sim_->story_set_planet_visibility(row, p2, p3, p4, seconds);
}

// --- end GRC reveal ---
// --- end OI lua ---
// --- OI galactic (owner: galactic agent; STRATEGIC_GAPS 1.3 / 4, shipped event data) ---
// DISABLE_BUILDABLE
void StorySession::reward_disable_buildable(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // REMAINING_GAPS 1.5 (reward 0x6F): Param1 joins the plot player's production-disabled list (GUI build bar and
    // AI production only; buildability ignores it). ENABLE_BUILDABLE removes it.
    const std::string p1 = at(0);
    const uint32_t type_index = sim_->rules().find_type(ascii_trim(p1));
    if (reward_.player >= 0 && type_index != galactic::kNoIndex) sim_->set_production_disabled(reward_.player, type_index, true);
    else if (type_index == galactic::kNoIndex)
        lua_messages_.push_back(std::to_string(frame_) + " story: DISABLE_BUILDABLE failed due to unknown unit type '" + p1 + "'");
}

// UNIQUE_UNIT / SPAWN_HERO
void StorySession::reward_unique_unit(Set& /*s*/, const std::string& type, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // GALAXY_MAP_PRESENTATION §7.1 (handler 0x4626a0, shared by both rewards): Param1 type, Param2 planet (map name, else
    // planet type name [port]), Param3 copy count (atoi; empty -> 1; < 1 -> none). Anchor = that planet; missing from
    // the map -> the lowest-index planet the plot player owns ([M] the per-owner list order; §7.2: Corellia in Heart of
    // the Maw); none -> fails (logged). Not owned by the player -> the nearest owned planet (squared distance from the
    // anchor, strict <, row order); then an enemy fleet in its orbit (GalacticSim::blockaded) -> the nearest owned
    // planet without one, none -> keep. [port] "fully owned" = PlanetState::owner (the port keeps one owner field).
    // Each copy goes through GalacticSim::spawn_unit (the planet create path 0x400b40; companies as transports).
    const std::string p1 = at(0), p2 = at(1), p3 = at(2);
    const std::string_view pn = ascii_trim(p2);
    const uint32_t type_index = sim_->rules().find_type(ascii_trim(p1));
    const auto& names = sim_->map().planets.name;
    const auto& planets = sim_->planets();
    PlanetIndex row = kInvalidPlanet;
    if (!pn.empty())
        for (PlanetIndex i = 0; i < planets.size() && row == kInvalidPlanet; ++i)
            if ((i < names.size() && ascii_iequals(names[i], pn)) || ascii_iequals(planet_type_name(i), pn)) row = i;
    const int32_t pl = reward_.player;
    auto owned = [&](PlanetIndex i) { return planets[i].is_planet && !planets[i].destroyed && planets[i].owner == pl; };
    if (row == kInvalidPlanet && pl >= 0)
        for (PlanetIndex i = 0; i < planets.size() && row == kInvalidPlanet; ++i)
            if (owned(i)) row = i;
    auto nearest = [&](PlanetIndex from, bool unblocked) {
        PlanetIndex best = kInvalidPlanet;
        float best_d = 0.0f;
        for (PlanetIndex i = 0; i < planets.size(); ++i) {
            if (!owned(i) || (unblocked && sim_->blockaded(i, pl))) continue;
            const float dx = planets[i].position.x - planets[from].position.x, dy = planets[i].position.y - planets[from].position.y,
                        dz = planets[i].position.z - planets[from].position.z;
            const float d = dx * dx + dy * dy + dz * dz;
            if (best == kInvalidPlanet || d < best_d) {
                best = i;
                best_d = d;
            }
        }
        return best;
    };
    if (row != kInvalidPlanet && pl >= 0 && !owned(row))
        if (const PlanetIndex n = nearest(row, false); n != kInvalidPlanet) row = n;
    if (row != kInvalidPlanet && pl >= 0 && sim_->blockaded(row, pl))
        if (const PlanetIndex n = nearest(row, true); n != kInvalidPlanet) row = n;
    const int32_t copies = ascii_trim(p3).empty() ? 1 : to_int(p3, 1);
    if (pl >= 0 && type_index != galactic::kNoIndex && row != kInvalidPlanet) {
        // Each created copy raises CONSTRUCT inside the creation call (spawn hook), as 0x400b40 does (A2I_T01 §3.3,
        // legacy docs/re/A2K_T07_STORY_LOAD_RE.md §4): at load and at T9 alike.
        for (int32_t k = 0; k < copies; ++k) sim_->spawn_unit(pl, row, type_index);
    } else if (!ascii_trim(p1).empty()) {
        lua_messages_.push_back(std::to_string(frame_) + " story: " + type + " failed for '" + p1 + "' at '" + p2 + "'");
    }
}

// SET_MAX_TECH_LEVEL
void StorySession::reward_set_max_tech_level(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // Param1 faction, Param2 level (shipped: Rebel acts I-IV, 1..4): the player's max tech (P +0x88), which
    // buildability step 7 compares with Build_Advances_Tech_Level [inferred from SET_TECH_LEVEL's params].
    const int32_t player = sim_->player_of_faction(at(0));
    if (player >= 0) sim_->set_max_tech_level(player, to_int(at(1), 5));
}

// DISABLE_AUTORESOLVE / ENABLE_AUTORESOLVE
void StorySession::reward_disable_autoresolve(Set& /*s*/, const std::string& type, const std::vector<std::string>& /*params*/) {
    autoresolve_disabled_ = type == "DISABLE_AUTORESOLVE";  // BT §1.6 story lock, global flag [M]
}

// RESTRICT_AUTORESOLVE
void StorySession::reward_restrict_autoresolve(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    const auto at = [&params](size_t i) { return i < params.size() ? params[i] : std::string(); };
    // Param1 planet (map name, else planet type name [port]), Param2 1 = add to the lock list, 0 = remove [M].
    const std::string p1 = at(0);
    const std::string_view pn = ascii_trim(p1);
    const auto& names = sim_->map().planets.name;
    PlanetIndex row = kInvalidPlanet;
    for (PlanetIndex i = 0; i < sim_->planets().size() && row == kInvalidPlanet; ++i)
        if ((i < names.size() && ascii_iequals(names[i], pn)) || ascii_iequals(planet_type_name(i), pn)) row = i;
    if (row != kInvalidPlanet) {
        const auto it = std::find(autoresolve_planets_.begin(), autoresolve_planets_.end(), row);
        if (to_int(at(1), 1) != 0) {
            if (it == autoresolve_planets_.end()) autoresolve_planets_.push_back(row);
        } else if (it != autoresolve_planets_.end()) {
            autoresolve_planets_.erase(it);
        }
    } else {
        lua_messages_.push_back(std::to_string(frame_) + " story: RESTRICT_AUTORESOLVE failed due to unknown planet '" + p1 + "'");
    }
}

// --- end OI galactic ---
// TRIGGER_AI
void StorySession::reward_trigger_ai(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    // STY1 §5.x: P1 flag, P2 faction (both required, silent otherwise), P3 optional planet type. Sets the AI flag that
    // Check_Story_Flag reads (the port keeps AI flags on the plot models: raised on every set's model [port]).
    const std::string flag = params.size() > 0 ? std::string(ascii_trim(params[0])) : std::string();
    const std::string faction = params.size() > 1 ? std::string(ascii_trim(params[1])) : std::string();
    if (!flag.empty() && !faction.empty()) {
        const int32_t player = sim_->player_of_faction(faction);
        if (player < 0) {
            note("TRIGGER_AI failed: unknown faction " + faction);
        } else {
            int32_t loc = -1;  // "no target", the value Check_Story_Flag looks up for a nil location
            if (params.size() > 2 && !ascii_trim(params[2]).empty()) {
                const PlanetIndex row = reward_planet(std::string(ascii_trim(params[2])));
                if (row == kInvalidPlanet) note("TRIGGER_AI: Unable to find planet " + std::string(ascii_trim(params[2])));
                else loc = static_cast<int32_t>(sim_->store().id(sim_->planets()[row].object));
            }
            for (auto& set : sets_) set->model.raise_ai_flag(player, flag, loc);
        }
    }
}

// PICK_PLANET
void StorySession::reward_pick_planet(Set& /*s*/, const std::string& /*type*/, const std::vector<std::string>& params) {
    pick_planet(params);  // mcx6 (STORY_REWARDS_GALACTIC §1.16)
}

// RANDOM_STORY
void StorySession::reward_random_story(Set& s, const std::string& /*type*/, const std::vector<std::string>& /*params*/) {
    random_story(s);  // mcx6 (§1.15)
}

// --- mcx6: PICK_PLANET and RANDOM_STORY (legacy docs/re/STORY_REWARDS_GALACTIC.md §1.15, §1.16) ---
namespace {
constexpr uint32_t kRandomStorySalt = 0x52414e44u;  // "RAND": the RANDOM_STORY stream's seed = synced state ^ this
}  // namespace
void StorySession::pick_planet(const std::vector<std::string>& params) {
    // P1 FILTER name (exact; unknown = FILTER_NONE), P2 placeholder; both required (silent). The first planet in row order
    // that passes the filter against the LOCAL player [port: row order stands in for the mode's planet object order].
    const std::string p1 = params.size() > 0 ? std::string(ascii_trim(params[0])) : std::string();
    const std::string p2 = params.size() > 1 ? std::string(ascii_trim(params[1])) : std::string();
    if (p1.empty() || p2.empty()) return;
    static constexpr std::string_view kFilters[] = {"FILTER_NONE",          "FILTER_FRIENDLY_ONLY",    "FILTER_NEUTRAL_ONLY",
                                                    "FILTER_ENEMY_ONLY",    "FILTER_FRIENDLY_AND_NEUTRAL",
                                                    "FILTER_ENEMY_AND_NEUTRAL", "FILTER_FRIENDLY_AND_ENEMY"};
    int32_t filter = 0;
    for (size_t i = 0; i < std::size(kFilters); ++i)
        if (p1 == kFilters[i]) filter = static_cast<int32_t>(i);
    const int32_t local = sim_->local_player();
    PlanetIndex pick = kInvalidPlanet;
    for (PlanetIndex i = 0; i < sim_->planets().size() && pick == kInvalidPlanet; ++i) {
        const galactic::PlanetState& p = sim_->planets()[i];
        if (!p.is_planet) continue;
        const bool friendly = sim_->allied(local, p.owner);              // 0x39a230
        const bool enemy = local >= 0 && sim_->relation(local, p.owner) == galactic::Relation::Enemy;  // 0x39a450
        bool pass = true;
        switch (filter) {
        case 1: pass = friendly; break;
        case 2: pass = !friendly && !enemy; break;
        case 3: pass = enemy; break;
        case 4: pass = !enemy; break;
        case 5: pass = !friendly; break;
        case 6: pass = friendly || enemy; break;
        default: break;
        }
        if (pass) pick = i;
    }
    if (pick == kInvalidPlanet) return;  // no planet passes: nothing, no log
    DefinitionEdit e;
    e.kind = 1;
    e.a = ascii_upper(p2);
    e.b = planet_type_name(pick);
    note("Replacing all instances of " + e.a + " with planet " + e.b);
    // The current mode's story manager: the attached battle's tactical plot set, else every galactic plot set. Each
    // replacement logs its "EVENT ..." line (0x45db20 / the list overrides).
    if (tactical_ && tactical_->set) {
        e.tactical = true;
        e.set = tactical_->set->number;
    }
    std::vector<std::string> lines;
    add_definition_edit(std::move(e), &lines);
    for (const std::string& l : lines) note(l);
}

void StorySession::add_definition_edit(DefinitionEdit e, std::vector<std::string>* log) {
    std::vector<EditChange> undo;
    if (!apply_definition_edit(e, &undo, log)) return;
    if (e.tactical) ++tactical_applied_;
    def_edits_.push_back(std::move(e));
    def_undo_.push_back(std::move(undo));
}

bool StorySession::apply_definition_edit(const DefinitionEdit& e, std::vector<EditChange>* undo, std::vector<std::string>* log) {
    Set* tac = tactical_ && tactical_->set && tactical_->set->number == e.set ? tactical_->set.get() : nullptr;
    if (e.tactical && !tac) return false;
    if (e.kind == 1) {
        auto replace = [&](lua::StoryModel& m, uint32_t model) {
            std::vector<lua::StoryModel::ParamChange> changes;
            m.replace_placeholder(e.a, e.b, log, &changes);
            if (undo)
                for (lua::StoryModel::ParamChange& c : changes)
                    undo->push_back({model, c.plot, c.event, c.index, c.reward, std::move(c.before)});
        };
        if (e.tactical) {
            replace(tac->model, kTacticalModel);
        } else {
            for (size_t i = 0; i < sets_.size(); ++i) replace(sets_[i]->model, static_cast<uint32_t>(i));
        }
        return true;
    }
    if (e.kind != 0) return false;
    Set* target = e.tactical ? tac : nullptr;
    if (!e.tactical)
        for (const auto& sp : sets_)
            if (sp->number == e.set) target = sp.get();
    if (!target) return false;
    std::string err;
    if (target->model.add_plot(e.a, e.b, true, {}, &err) == UINT32_MAX) {
        note("RANDOM_STORY: " + err);
        return false;
    }
    if (!e.tactical) {
        std::vector<lua::StoryModel*> models;  // the new plot joins the galactic plot table
        for (const auto& sp : sets_) models.push_back(&sp->model);
        lua_->table.assign(std::move(models));
    }
    return true;
}

void StorySession::undo_definition_edit(const DefinitionEdit& e, const std::vector<EditChange>& undo) {
    Set* tac = tactical_ && tactical_->set ? tactical_->set.get() : nullptr;
    if (e.kind == 1) {
        for (auto it = undo.rbegin(); it != undo.rend(); ++it) {
            lua::StoryModel* m = nullptr;
            if (it->model == kTacticalModel) m = tac ? &tac->model : nullptr;
            else if (it->model < sets_.size()) m = &sets_[it->model]->model;
            if (m) m->undo_changes({lua::StoryModel::ParamChange{it->plot, it->event, it->reward, it->index, it->before}});
        }
        return;
    }
    if (e.kind != 0) return;
    if (e.tactical) {
        if (tac) tac->model.remove_last_plot();
        return;
    }
    for (const auto& sp : sets_)
        if (sp->number == e.set) sp->model.remove_last_plot();
    std::vector<lua::StoryModel*> models;
    for (const auto& sp : sets_) models.push_back(&sp->model);
    lua_->table.assign(std::move(models));
}

void StorySession::drop_tactical_edits() {
    for (size_t i = def_edits_.size(); i-- > 0;)
        if (def_edits_[i].tactical) {
            def_edits_.erase(def_edits_.begin() + static_cast<std::ptrdiff_t>(i));
            def_undo_.erase(def_undo_.begin() + static_cast<std::ptrdiff_t>(i));
        }
    tactical_applied_ = 0;
}

void StorySession::random_story(Set& s) {
    // §1.15: pools from the current galaxy (the local player's view), plot Random_Plot_<k>, every draw on the free RNG.
    const galactic::GalacticSim& g = *sim_;
    const galactic::GalacticRules& rules = g.rules();
    const int32_t local = g.local_player();
    RandomStoryInput in;
    in.local_player = local;
    in.triggers = rules.constants.random_story_triggers;
    in.rewards = rules.constants.random_story_rewards;
    in.max_triggers = rules.constants.random_story_max_triggers;
    // The side's lists: [0] Rebel for the Good_Side_Name faction, else [1] Empire [M].
    size_t side = 1;
    if (local >= 0 && static_cast<size_t>(local) < g.players().size()) {
        const uint32_t f = g.players()[static_cast<size_t>(local)].faction;
        if (f < rules.factions.size() && ascii_iequals(rules.factions[f].name, rules.constants.good_side_name)) side = 0;
        in.local_credits = g.players()[static_cast<size_t>(local)].account.credits;
    }
    in.construction = rules.constants.random_story_construction[side];
    in.destroy = rules.constants.random_story_destroy[side];
    in.buildable = rules.constants.random_story_buildable[side];
    in.unit = rules.constants.random_story_unit[side];
    for (PlanetIndex i = 0; i < g.planets().size(); ++i) {
        const galactic::PlanetState& p = g.planets()[i];
        if (!p.is_planet || p.destroyed) continue;
        RandomStoryInput::Planet rp;
        rp.name = planet_type_name(i);
        rp.owner = p.owner;
        rp.ground_level = g.ground_base_level(i);
        const int32_t slots = p.type < rules.types.size() ? rules.types[p.type].ground_structure_slots : -1;  // 0x372400 [M]
        rp.ground_max = std::min(5, slots >= 0 ? slots : 5);
        rp.space_level = p.starbase_level;
        rp.space_max = g.max_starbase_level(i);
        if (local >= 0 && p.owner == local) in.own_planets.push_back(std::move(rp));
        else if (g.planet_revealed_raw(i)) in.other_planets.push_back(std::move(rp));
    }
    for (const objects::ObjectHandle h : g.store().all_objects()) {  // named heroes, object order
        if (!g.store().alive(h)) continue;
        const auto t = static_cast<uint32_t>(g.store().type(h));
        if (t >= rules.types.size() || !rules.types[t].named_hero) continue;
        if (g.store().owner(h) == local) in.own_heroes.push_back(rules.types[t].name);
        else in.enemy_heroes.push_back(rules.types[t].name);
    }
    const uint32_t k = ++random_story_count_;
    // [port] The session's own RANDOM_STORY stream (retail: the free RNG), seeded at the first one from the synced state.
    if (k == 1) random_story_rng_.seed(rng_->synced().state() ^ kRandomStorySalt);
    const RandomStoryPlot plot = build_random_story(k, in, random_story_rng_);
    for (const std::string& line : plot.log) note(line);
    // Plot player := the local player: the plot joins that player's set (the current mode's story manager); a running
    // battle's tactical set takes it while a battle is attached (a tactical edit: replayed when a load rebuilds the battle).
    DefinitionEdit e;
    e.kind = 0;
    e.a = plot.name;
    e.b = plot.xml;
    if (tactical_ && tactical_->set) {
        e.tactical = true;
        e.set = tactical_->set->number;
    } else {
        Set* target = &s;
        for (const auto& sp : sets_)
            if (sp->player == local) {
                target = sp.get();
                break;
            }
        e.set = target->number;
    }
    add_definition_edit(std::move(e));
}
// --- end mcx6 ---

// --- OI galactic (owner: galactic agent): story lock 0x4472a0 ---
bool StorySession::autoresolve_locked(PlanetIndex planet) const {
    return autoresolve_disabled_ ||
           std::find(autoresolve_planets_.begin(), autoresolve_planets_.end(), planet) != autoresolve_planets_.end();
}
// --- end OI galactic ---

// --- mcx6 t03 (legacy docs/re/STORY.md §5 "Battle composition" / "Enter family match") ---
void StorySession::record_battle_composition(PlanetIndex planet) {
    comp_local_.clear();
    comp_other_.clear();
    if (planet >= sim_->planets().size()) return;
    const int32_t local = sim_->local_player();
    const objects::ObjectStore& st = sim_->store();
    for (const uint32_t f : sim_->planets()[planet].orbit) {
        if (f >= sim_->fleets().size() || !sim_->fleets()[f].alive) continue;
        const galactic::FleetState& fl = sim_->fleets()[f];
        std::vector<int32_t>& side = fl.owner == local ? comp_local_ : comp_other_;
        for (const objects::ObjectHandle h : fl.contents) {
            if (!st.exists(h)) continue;
            const objects::TypeIndex t = st.type(h);
            side.push_back(t < types_->raw().type_count() ? types_->get(t, objects::tags::Ship_Class) : -1);
        }
    }
}

// The fleet of a FleetArrived / FleetBounced event, without its unit names: the dispatched one, or the owner's fleets in orbit
// when it merged on arrival (the same T9: the stream is routed as it is drained).
lua::StoryFleet StorySession::arrived_fleet(const galactic::GalacticEvent& e) const {
    std::vector<uint32_t> fleets;
    if (e.fleet < sim_->fleets().size() && sim_->fleets()[e.fleet].alive) fleets.push_back(e.fleet);
    else if (e.planet < sim_->planets().size()) fleets = sim_->fleets_at(e.planet, e.player);
    std::vector<objects::ObjectHandle> contents;
    for (const uint32_t f : fleets)
        for (const objects::ObjectHandle h : sim_->fleets()[f].contents) contents.push_back(h);
    lua::StoryFleet out;
    out.planet = planet_type_name(e.planet);
    out.owner = e.player;
    out.owner_neutral = neutral_owner(e.player);
    out.orbit_units = orbit_names(e.planet);
    out.direct = static_cast<int32_t>(contents.size());
    out.hidden = !contents.empty() && std::all_of(contents.begin(), contents.end(), [this](objects::ObjectHandle h) {
        return sim_->hidden(h);  // galactic stealth
    });
    out.raid = raid_test_ && !contents.empty() && raid_test_(e.player, contents);
    return out;
}

// The units of an UnitsLanded event: the last `value` surface units of the player at the planet [port] (invade appends them in
// landing order; the stream is routed at the start of the next T9).
std::vector<objects::ObjectHandle> StorySession::landed_units(const galactic::GalacticEvent& e) const {
    std::vector<objects::ObjectHandle> mine;
    if (e.planet >= sim_->planets().size() || e.value <= 0) return mine;
    for (const objects::ObjectHandle u : sim_->planets()[e.planet].surface)
        if (sim_->store().alive(u) && sim_->store().owner(u) == e.player) mine.push_back(u);
    const size_t landed = std::min(mine.size(), static_cast<size_t>(e.value));
    mine.erase(mine.begin(), mine.end() - static_cast<std::ptrdiff_t>(landed));
    return mine;
}

std::vector<std::string> StorySession::orbit_names(PlanetIndex planet) const {
    std::vector<std::string> out;
    if (planet >= sim_->planets().size()) return out;
    for (const uint32_t f : sim_->planets()[planet].orbit)
        if (f < sim_->fleets().size() && sim_->fleets()[f].alive)
            for (const objects::ObjectHandle h : sim_->fleets()[f].contents) add_unit_names(h, out);
    return out;
}
// --- end mcx6 t03 ---

// --- S4 (owner: S4 agent): STORY_LOAD_TACTICAL_MAP / SET_TACTICAL_MAP (legacy docs/re/L1_S4_REMAINING.md §4.4) ---
void StorySession::load_tactical_map(PlanetIndex planet, bool space, uint64_t frame) {
    frame_ = frame;
    StoryTrigger t;
    t.frame = frame;
    t.index = static_cast<uint32_t>(triggers_.size());
    t.kind = "LoadTacticalMap";
    t.event.kind = galactic::GalacticEventKind::Count;
    t.event.planet = planet;
    t.event.value = space ? 1 : 0;
    const auto& names = sim_->map().planets.name;
    if (planet < names.size()) t.planet = names[planet];
    lines_.push_back(t.text());
    triggers_.push_back(t);
    // The index-th object of that type in the galactic store (newest first [port]): its first container ancestor that is a
    // planet must be the battle planet.
    const auto hero_at_planet = [this, planet](std::string_view type, size_t index) {
        const objects::TypeIndex ti = types_->resolve_name(type);
        if (ti == objects::kNone) return false;
        const std::vector<objects::ObjectHandle> all = store_->find_all_of_type(ti);
        if (index >= all.size()) return false;
        objects::ObjectHandle h = all[index];
        for (int depth = 0; depth < 8 && h; ++depth) {
            const objects::ObjectHandle c = sim_->container_of(h);
            if (!c) break;
            for (PlanetIndex p = 0; p < sim_->planets().size(); ++p)
                if (sim_->planets()[p].object == c) return p == planet;
            h = c;
        }
        return false;
    };
    // the current (galactic) story, all plots, synchronously
    raise({{lua::story_type::kLoadTacticalMap, {planet_type_name(planet), space, hero_at_planet}}},
          "trigger:LoadTacticalMap#" + std::to_string(t.index));
}

std::string StorySession::take_tactical_map(bool space) { return std::exchange(tactical_map_[space ? 1 : 0], std::string()); }
// --- end S4 ---

}  // namespace alamo::sim
