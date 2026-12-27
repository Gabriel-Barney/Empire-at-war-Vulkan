#include "tactical_battle_host_internal.hpp"

namespace alamo::sim {

using namespace bo3split;

// ---- land skirmish base (t50) ---------------------------------------------------------------------------------------

int32_t TacticalBattle::skirmish_slot_player(int32_t slot) const {
    if (!cfg_.skirmish_slots.empty()) {  // the host's slot list
        if (slot < 0 || slot >= skirmish_slot_count()) return -1;
        const int32_t p = cfg_.skirmish_slots[static_cast<size_t>(slot)].player;
        return p >= 0 && bt_owner_valid(p) ? p : -1;
    }
    // [M] a skirmish's slots are its two battle sides' players in ascending player order (the host builds the galaxy with
    // the human first; the headless runs with the first AI first), so slot 0 / 1 = "Player_0" / "Team_00" and "Player_1" / "Team_01".
    int32_t ids[2] = {req_.info.defender, req_.info.attacker};
    if (ids[0] > ids[1]) std::swap(ids[0], ids[1]);
    int32_t out[2] = {-1, -1};
    int32_t n = 0;
    for (const int32_t v : ids)
        if (v >= 0 && bt_owner_valid(v) && (n == 0 || out[n - 1] != v)) out[n++] = v;
    return slot >= 0 && slot < n ? out[slot] : -1;
}

int32_t TacticalBattle::skirmish_slot_count() const {
    if (!cfg_.skirmish_slots.empty()) return static_cast<int32_t>(std::min<size_t>(cfg_.skirmish_slots.size(), kMaxSides));
    return 2;
}

int32_t TacticalBattle::skirmish_slot_of(int32_t player) const {
    if (player < 0) return -1;
    for (int32_t s = 0; s < skirmish_slot_count(); ++s)
        if (skirmish_slot_player(s) == player) return s;
    return -1;
}

int32_t TacticalBattle::skirmish_team(int32_t player) const {
    const int32_t s = skirmish_slot_of(player);
    return s >= 0 && !cfg_.skirmish_slots.empty() ? cfg_.skirmish_slots[static_cast<size_t>(s)].team : -1;
}

uint8_t TacticalBattle::side_count() const {
    return skirmish_map() ? static_cast<uint8_t>(std::max(2, skirmish_slot_count())) : uint8_t{2};
}

uint8_t TacticalBattle::owner_side(int32_t owner) const {
    if (owner == req_.info.defender) return 0;
    // The slot list as configured (the constructor assigns sides before the battle's player count is known).
    if (skirmish_map() && owner >= 0)
        for (size_t s = 2; s < cfg_.skirmish_slots.size() && s < kMaxSides; ++s)
            if (cfg_.skirmish_slots[s].player == owner) return static_cast<uint8_t>(s);
    return 1;
}

float TacticalBattle::skirmish_land_unit_cap(int32_t player) const {
    if (!galaxy_ || player < 0 || static_cast<size_t>(player) >= galaxy_->players().size()) return -1.0f;
    int32_t count = 0;
    for (int32_t slot = 0; slot < skirmish_slot_count(); ++slot) count += skirmish_slot_player(slot) >= 0 ? 1 : 0;
    return rules_->faction(galaxy_->players()[static_cast<size_t>(player)].faction).unit_cap_for_players(static_cast<float>(count));
}

objects::TypeIndex TacticalBattle::bt_skirmish_preplaced(const objects::ObjectStore& st, objects::ObjectHandle ph) const {
    const objects::GameObjectTypes& types = catalog_->types();
    if (!st.active(ph) || !st.has_behavior(ph, pad_behavior()) ||
        !types.get(st.type(ph), objects::tags::Respects_Skirmish_Pre_Build_Bases_Option))
        return objects::kNone;
    const int32_t owner = st.owner(ph);
    if (owner < 0 || skirmish_slot_of(owner) < 0) return objects::kNone;  // every slot
    if (pad_contents(st.id(ph)) != objects::kNoObjectId) return objects::kNone;
    const uint32_t f = galaxy_->players()[static_cast<size_t>(owner)].faction;
    if (f >= galaxy_->rules().factions.size()) return objects::kNone;
    const std::string& faction = galaxy_->rules().factions[f].name;
    objects::TypeIndex uc = objects::kNone;
    bool in_row = false;
    for (const std::string_view tok : types.get(st.type(ph), buildable_list_tag())) {
        const objects::TypeIndex x = types.raw().find(tok);
        if (x == objects::kNone || x >= types.size()) {
            in_row = iequal_trim(tok, faction);
            continue;
        }
        if (in_row && uc == objects::kNone && types.has_behavior(x, objects::BehaviorSet::Union, uc_behavior())) uc = x;
    }
    return uc;
}

void TacticalBattle::bt_skirmish_pad_sell(const objects::ObjectStore& st) {
    // tru3 t06 (SKIRMISH_SETUP 2.6, ABILITIES_HARDPOINTS §4.15 "Build pads" [H]): pad vf13 0x42df80 in a skirmish whose
    // pre-built-bases option (flag 0x8) is off plays Pad_Sell (0x75; 0xFFFF, one-shot, blend 0, speed 1) on each empty pad
    // that holds a pre-placed type, instead of building it. [port] The pads' AnimWorld rows exist from the first tick
    // (not at map load), so the battle plays it in the first tick's animation service (r3h [port] (5): index 0). The pads
    // are found again here (stateless: a save loaded before the first tick plays it as the unbroken run does).
    if (frame_ != 1 || !skirmish_land() || !cfg_.skirmish_options.set || cfg_.skirmish_options.prebuilt_base) return;
    if (pad_behavior() == objects::kNoBehavior || uc_behavior() == objects::kNoBehavior) return;
    for (const objects::ObjectHandle ph : st.all_objects())
        if (bt_skirmish_preplaced(st, ph) != objects::kNone) {
            play_battle_clip(st.id(ph), 0x75, false, 1.0f, 0.0f);
        }
}

void TacticalBattle::bt_skirmish_base(TacticalMode& mode) {
    // SKIRMISH_SETUP 2.6 [H]: pad vf13 0x42df80 creates the pad's map-saved pre-placed type (data pack +0x18) for the pad owner at
    // the build bone with the pad orientation (an under-construction type -> its Tactical_Buildable_Constructed), in skirmish only
    // with the pre-built-bases option (MP_Default_Pre_Built_Base, shipped yes) and the pad type's
    // Respects_Skirmish_Pre_Build_Bases_Option (+0xe5, default true). skai t08 (SKAI_T06_LAND_RUNS 2, retail Utapau frame 0):
    // every pad of each slot starts built (Command Center, Barracks, Light / Heavy Vehicle Factory, Research Facility, Base
    // Shield, both Turbolaser Towers, Communications Array, Power Generator); the five <FACTION>_BUILD_PAD of a slot (the only
    // types with the flag false) and every Neutral pad start empty. [port] The pre-placed type itself is not decoded from the
    // map: an owned slot pad whose type respects the option gets the first under-construction type of its owner's faction row
    // (the same structure for every shipped base pad).
    if (!skirmish_land() || !combat_ || pad_behavior() == objects::kNoBehavior || uc_behavior() == objects::kNoBehavior) return;
    const objects::GameObjectTypes& types = catalog_->types();
    objects::ObjectStore& st = mode.primary();
    std::vector<objects::ObjectHandle> pads;
    // the option flag 0x8 off (BattleConfig::skirmish_options) - no pad pre-builds (every skirmish pad respects it or
    // is skipped here); those pads play Pad_Sell instead (bt_skirmish_pad_sell, at the first tick).
    const bool prebuild = !cfg_.skirmish_options.set || cfg_.skirmish_options.prebuilt_base;
    for (const objects::ObjectHandle h : st.all_objects())
        if (prebuild && st.active(h) && st.has_behavior(h, pad_behavior()) && types.get(st.type(h), objects::tags::Respects_Skirmish_Pre_Build_Bases_Option))
            pads.push_back(h);
    for (const objects::ObjectHandle ph : pads) {
        const int32_t owner = st.owner(ph);
        const objects::TypeIndex uc = bt_skirmish_preplaced(st, ph);
        if (uc == objects::kNone || bt_pad_prebuild(mode, ph, uc, owner) == objects::kNone) continue;
        const objects::ObjectHandle bh = st.find(pad_contents(st.id(ph)));
        // skai t15 (SKAI_T15_TARGET_CHOICE Q5 [H]): the pad pre-builds its structure (0x42df80 -> 0x4f5950) before the
        // skirmish start deletes and rebuilds the threat grid (0xeed80: 0x365540 / 0x3b86f0), and UNIT_AI registers once,
        // so the structure stays out of every AI owner list (force sums, DistanceToNearest, Find_Nearest) all battle; its
        // cells are projected again at its first service [M]. Structures built later register normally.
        if (st.alive(bh)) st.set_flag(bh, objects::kFlagNoAiOwnerList);
        ++stats_.skirmish_prebuilt;
    }
    for (const objects::ObjectHandle h : st.all_objects())
        if (st.active(h) && st.has_behavior(h, pad_behavior()) &&
            skirmish_slot_of(st.owner(h)) >= 0)
            ++stats_.skirmish_pads;
}

uint8_t TacticalBattle::bt_skirmish_anchors() {
    // t50 [M]: a land skirmish side starts at its slot's map marker: "Player_<slot>_Spawn_Point_Marker" owned by the slot's player
    // (the explicit-faction MP maps carry one per faction and slot), else "Team_0<slot>_Spawn_Point_Marker" /
    // "Team_0<slot>_Base_Position_Marker" (the team maps; the first in map order). No marker: the fallback anchor stays.
    if (!skirmish_land() && !skirmish_map()) return 0;
    const objects::GameObjectTypes& types = catalog_->types();
    uint8_t found = 0;
    for (uint8_t side = 0; side < side_count(); ++side) {  // every slot
        const int32_t player = side_player(side);
        const int32_t slot = skirmish_slot_of(player);
        if (slot < 0) continue;
        // skm2 t02 (SKIRMISH_SETUP §2.2 team game, TACTICAL_GAPS §4.2.2): the team markers are the slot's team's (tt = the
        // team, else the slot), and a team's k-th slot (k = its index among the team's slots) takes the k-th match.
        const int32_t team = skirmish_team(player) >= 0 ? skirmish_team(player) : slot;
        int32_t k_in_team = 0;
        for (int32_t s = 0; s < slot; ++s) {
            const int32_t ps = skirmish_slot_player(s);
            k_in_team += ps >= 0 && (skirmish_team(ps) >= 0 ? skirmish_team(ps) : s) == team ? 1 : 0;
        }
        char tt[8];
        std::snprintf(tt, sizeof tt, "%02d", static_cast<int>(team));
        // skm2 t02 (TACTICAL_GAPS §4.2.2, 0x2a4fc0): with the slot list, a free-for-all game (no +0xb5) takes PLAYER_<k>, k = the
        // slot's index among the slots of its faction, owned by a player of that faction; a team game only TEAM_tt markers.
        // [port] either falls back to the next kind when the map has none (no slot list: the two-slot order as before).
        const bool slots = !cfg_.skirmish_slots.empty();
        const bool team_game = slots && cfg_.skirmish_team_game;
        const auto& gps = galaxy_->players();
        const uint32_t faction = static_cast<size_t>(player) < gps.size() ? gps[static_cast<size_t>(player)].faction : galactic::kNoIndex;
        int32_t k_in_faction = 0;
        for (int32_t s = 0; s < slot; ++s) {
            const int32_t ps = skirmish_slot_player(s);
            k_in_faction += ps >= 0 && static_cast<size_t>(ps) < gps.size() && gps[static_cast<size_t>(ps)].faction == faction ? 1 : 0;
        }
        const auto owner_faction = [&gps](int32_t o) {
            return o >= 0 && static_cast<size_t>(o) < gps.size() ? gps[static_cast<size_t>(o)].faction : galactic::kNoIndex;
        };
        const std::string player_marker = "Player_" + std::to_string(slots ? k_in_faction : slot) + "_Spawn_Point_Marker";
        const std::string team_spawn = std::string("Team_") + tt + "_Spawn_Point_Marker";
        const std::string team_base = std::string("Team_") + tt + "_Base_Position_Marker";
        const MapMarker* pick = nullptr;
        // skai t07 (SKAI_T06_LAND_RUNS 2 [H, trace]: retail Utapau puts both start companies of a slot on the LAST of its three
        // TEAM_tt_SPAWN_POINT_MARKERs in id order, 93302 / 93300) [M: why the last]. Land takes the last match in map order
        // (the port's ids follow it); [port] a space skirmish keeps the first (its retail-checked station / fleet layout).
        // skm2 t02 [port]: the team's k-th slot steps k matches back from that one (land) or on from it (space), wrapping.
        std::vector<const MapMarker*> matches;
        for (const std::string* want : {&player_marker, &team_spawn, &team_base}) {
            matches.clear();
            for (const MapMarker& m : bt_.markers) {
                if (m.type == objects::kNone || m.type >= types.size()) continue;
                if (!iequal_trim(types.name(m.type), *want)) continue;
                if (want == &player_marker && (team_game || (slots ? owner_faction(m.owner) != faction : m.owner != player))) continue;
                matches.push_back(&m);
            }
            if (matches.empty()) continue;
            const size_t k = want == &player_marker ? 0u : static_cast<size_t>(k_in_team) % matches.size();
            pick = space_ ? matches[k] : matches[matches.size() - 1 - k];
            break;
        }
        if (pick) {
            deployment_.anchor[side] = Vec3{pick->pos.x, pick->pos.y, 0.0f};
            map_state_.set_start_look(player, deployment_.anchor[side]);
            // s78i t02 (TACTICAL_COMBAT §3.1.1 "other spawns", Creating_Starting_Forces_For_Skirmish): the side's mode
            // +0x288 record = that spawn marker's facing; no marker -> the record stays zero (yaw 0).
            deployment_.drop_facing[side] = pick->facing;
            // s78n t20 (SKIRMISH_SETUP §2.2 [H]: each start company is placed at the spawn marker "with the marker
            // orientation"): on land the start rows (slot_position) face the marker's way.
            // [port] land only: a space skirmish keeps the older anchors (its station / fleet placement reads them, and the
            // retail-checked space parity scenario depends on it).
            if (!space_) {
                deployment_.facing[side] = pick->facing;
                found = static_cast<uint8_t>(found | (1u << side));
            } else if (side >= 2) {
                // skm2 t02 [port]: a space slot 2.. (no older anchor rule) faces the playable box's centre from its marker.
                float mn[2], mx[2];
                if (map_state_.map.playable_box(mn, mx)) {
                    const float dx = 0.5f * (mn[0] + mx[0]) - deployment_.anchor[side].x, dy = 0.5f * (mn[1] + mx[1]) - deployment_.anchor[side].y;
                    const float len = dmath::sqrt(dx * dx + dy * dy);
                    if (len > 0.0f) deployment_.facing[side] = Vec3{dx / len, dy / len, 0.0f};
                }
            }
            stats_.skirmish_marked[side] = true;
            stats_.skirmish_marker[side] = deployment_.anchor[side];
        }
    }
    return found;
}

}  // namespace alamo::sim
