// #822: the battle's hangar and production rules over a BattleHangarHost (battle_hangar_glue.hpp). Moved from
// tactical_battle_hangar.cpp (the hg_* build-check family, the queue rules, the tech level and the launch ring spot);
// the rules and their order are unchanged.
#include "alamo/sim/battle_hangar_glue.hpp"

#include <algorithm>

#include "alamo/core/ascii.hpp"
#include "alamo/core/dmath.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/tactical/hangar/contents.hpp"

namespace alamo::sim {

namespace {
std::string_view hg_trim(std::string_view s) { return ascii_trim(s); }
bool hg_same(std::string_view a, std::string_view b) { return ascii_iequals(ascii_trim(a), ascii_trim(b)); }
// The builder type's buildable-list entries in `faction`'s row (buildable_list_tag, #660): the tokens naming a type
// after the faction's row marker; a token naming no type is a row marker.
// hg_same(a, b) == (hg_match_key(a) == hg_match_key(b)): trimmed, upper case.
std::string hg_match_key(std::string_view s) {
    std::string k(ascii_trim(s));
    for (char& c : k) c = ascii_to_upper(c);
    return k;
}
// The match keys of those tokens.
std::vector<std::string> hg_row_tokens(const objects::GameObjectTypes& types, const objects::ListTag& tag, objects::TypeIndex builder_type,
                                       std::string_view faction) {
    std::vector<std::string> out;
    bool in_row = false;
    for (const std::string_view tok : types.get(builder_type, tag)) {
        if (types.resolve_name(hg_trim(tok)) == objects::kNone) {
            in_row = hg_same(tok, faction);
            continue;
        }
        if (in_row) out.push_back(hg_match_key(tok));
    }
    return out;
}
uint64_t hg_count_key(objects::TypeIndex type, int32_t owner) {
    return (static_cast<uint64_t>(type) << 32) | static_cast<uint32_t>(owner);
}
}  // namespace

int32_t BattleHangarGlue::queue_of(objects::TypeIndex type) const {
    const int32_t q = host_->types().get(type, objects::tags::Tactical_Production_Queue);
    return q == 2 || q == 3 ? q - 2 : -1;  // the build manager's queue index (+0 / +0x18)
}

bool BattleHangarGlue::queue_full(int32_t player, objects::TypeIndex type) const {
    // mcx4 t04 (SKIRMISH_SETUP §3 [H], build bar item 4): a human player's queue for the type's Tactical_Production_Queue
    // takes fewer than GC Max_Build_Queue entries; an AI player is not limited.
    const tactical::hangar::TacticalProduction* production = host_->production();
    if (!production || player < 0 || static_cast<size_t>(player) >= host_->player_count()) return false;
    if (!host_->human(player)) return false;
    const int32_t q = queue_of(type);
    if (q < 0) return false;
    const int32_t cap = host_->max_build_queue();
    return static_cast<int64_t>(production->count_queue(player, static_cast<uint8_t>(q))) >= static_cast<int64_t>(cap);
}

int32_t BattleHangarGlue::tech(int32_t player) const {
    int32_t t = 0;
    if (player >= 0 && static_cast<size_t>(player) < host_->player_count()) t = host_->galactic_tech_level(player);
    return t + host_->tech_bonus(player);
}

bool BattleHangarGlue::type_buildable(int32_t player, objects::TypeIndex type) const {
    const objects::GameObjectTypes& types = host_->types();
    if (!host_->production_enabled() || player < 0 || static_cast<size_t>(player) >= host_->player_count()) return false;
    if (type == objects::kNone || type >= types.size()) return false;
    // mcx4 t04 (check 0x497140, first test [H]; SKIRMISH_SETUP §7): the type's Tactical_Production_Queue (+0xa30) must be
    // Tactical_Units (2) or Tactical_Upgrades (3); the default -1 (and Land / Space) is never built in a battle.
    if (queue_of(type) < 0) return false;
    if (!host_->in_battle_tables(static_cast<uint32_t>(type))) return false;
    // skm1 t02 (0x288b80): named heroes (+0x13 Is_Named_Hero) only with the heroes option bit 0x1, skirmish super weapons
    // (+0x1c Is_Skirmish_Tactical_Super_Weapon) only with bit 0x4 (BattleConfig::skirmish_options, skirmish battles).
    const HangarSkirmishOptions o = host_->skirmish_options();
    if (o.skirmish && o.set) {
        if (!o.heroes && types.get(type, objects::tags::Is_Named_Hero)) return false;
        if (!o.super_weapons && types.get(type, objects::tags::Is_Skirmish_Tactical_Super_Weapon)) return false;
    }
    return true;
}

void BattleHangarGlue::builders(const objects::ObjectStore& st, int32_t player, std::span<const objects::TypeIndex> types_in,
                                std::vector<std::vector<objects::ObjectId>>& out, RowCache* rows) const {
    out.assign(types_in.size(), {});
    // the types passing the tests before the builder and the type-only ones after its list (price and time, #663); the
    // builders are the player's own (tactical_builders), so the list row is the player's faction
    std::vector<size_t> ok;
    for (size_t i = 0; i < types_in.size(); ++i)
        if (type_buildable(player, types_in[i]) && type_priced(types_in[i])) ok.push_back(i);
    if (ok.empty()) return;
    const objects::GameObjectTypes& types = host_->types();
    const uint32_t f = host_->faction(player);
    const std::string_view faction = host_->faction_name(f);
    // the types by name match key (two types may share one)
    std::unordered_map<std::string, std::vector<size_t>> by_name;
    for (const size_t i : ok) by_name[hg_match_key(host_->type_name(types_in[i]))].push_back(i);
    // build_check's unit test: the last unit record with the id decides (reverse order, stable sort, first kept)
    std::vector<std::pair<objects::ObjectId, bool>> unit_live;
    host_->units(unit_live);
    std::reverse(unit_live.begin(), unit_live.end());
    std::stable_sort(unit_live.begin(), unit_live.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    unit_live.erase(std::unique(unit_live.begin(), unit_live.end(), [](const auto& a, const auto& b) { return a.first == b.first; }),
                    unit_live.end());
    // per builder type: the indexes of `types_in` its faction row lists (the tests are all-of: the cheap ones first)
    std::unordered_map<objects::TypeIndex, std::vector<size_t>> lists;
    RowCache local;
    RowCache& row_cache = rows ? *rows : local;
    const objects::ListTag& list_tag = host_->buildable_list_tag();
    const auto listed_for = [&](objects::TypeIndex bt) -> const std::vector<size_t>& {
        auto it = lists.find(bt);
        if (it == lists.end()) {
            const uint64_t key = (static_cast<uint64_t>(bt) << 32) | f;
            auto row = row_cache.find(key);
            if (row == row_cache.end()) row = row_cache.emplace(key, hg_row_tokens(types, list_tag, bt, faction)).first;
            std::vector<size_t> listed;  // each type once, whatever the number of tokens naming it
            for (const std::string& tok : row->second)
                if (const auto n = by_name.find(tok); n != by_name.end()) listed.insert(listed.end(), n->second.begin(), n->second.end());
            std::sort(listed.begin(), listed.end());
            listed.erase(std::unique(listed.begin(), listed.end()), listed.end());
            it = lists.emplace(bt, std::move(listed)).first;
        }
        return it->second;
    };
    // The player's active objects that are live battle units: walked from the units (fewer than the player's objects;
    // the store's owned_by(player) holds exactly the objects it owns, and the lists are sorted below).
    for (const auto& [id, live] : unit_live) {
        if (!live) continue;
        const objects::ObjectHandle h = st.find(id);
        if (!st.active(h) || !st.alive(h) || st.owner(h) != player) continue;
        for (const size_t i : listed_for(st.type(h))) out[i].push_back(id);
    }
    for (std::vector<objects::ObjectId>& v : out) std::sort(v.begin(), v.end());
}

uint8_t BattleHangarGlue::build_check(const objects::ObjectStore& st, int32_t player, objects::ObjectId builder,
                                      objects::TypeIndex type) const {
    if (!type_buildable(player, type)) return 1;
    const objects::GameObjectTypes& types = host_->types();
    // #663 (0x497140 [H]): the builder is the player's or an ally's (0x39a2c0: relation 0, bt_allied).
    const objects::ObjectHandle bh = st.find(builder);
    if (!st.alive(bh)) return 1;
    const int32_t builder_owner = st.owner(bh);
    if (builder_owner != player && !host_->allied(player, builder_owner)) return 1;
    if (!host_->unit_live(builder)) return 1;
    const auto list = types.get(st.type(bh), host_->buildable_list_tag());
    if (list.empty()) return 1;
    // The builder type's buildable list (buildable_list_tag, #660), the row of the builder owner's faction (#663, 0x497140
    // [H]: an ally's builder offers its own faction's row).
    std::string_view faction;
    if (builder_owner >= 0 && static_cast<size_t>(builder_owner) < host_->player_count()) faction = host_->faction_name(host_->faction(builder_owner));
    const std::string_view name = host_->type_name(type);
    bool listed = false, in_row = false;
    for (const std::string_view tok : list) {
        if (types.resolve_name(hg_trim(tok)) == objects::kNone) {
            in_row = hg_same(tok, faction);
            continue;
        }
        if (in_row && hg_same(tok, name)) {
            listed = true;
            break;
        }
    }
    if (!listed) return 1;
    if (!type_priced(type)) return 1;  // #663
    return build_limits(st, player, type);
}

// #663 (0x497140 [H]): the price 0x496d80 (tactical_price) and the build time 0x496f00 (Tactical_Build_Time_Seconds x the
// GC Tactical_Build_Time_Multiplier; the AI and corruption factors are > 0) must both be > 0. [port] tested after the list
// (retail: after the build limits): parity tier 1, the same types are buildable (only the port's HUD block code of a type
// failing both differs).
bool BattleHangarGlue::type_priced(objects::TypeIndex type) const {
    const objects::GameObjectTypes& types = host_->types();
    if (host_->tactical_price(type) <= 0) return false;
    return static_cast<float>(types.get(type, objects::tags::Tactical_Build_Time_Seconds)) * host_->build_time_multiplier() > 0.0f;
}

uint32_t BattleHangarGlue::TypeCounts::get(objects::TypeIndex type, int32_t owner) const {
    const uint64_t k = hg_count_key(type, owner);
    const auto it = std::lower_bound(n.begin(), n.end(), k, [](const std::pair<uint64_t, uint32_t>& e, uint64_t x) { return e.first < x; });
    return it != n.end() && it->first == k ? it->second : 0u;
}

BattleHangarGlue::TypeCounts BattleHangarGlue::type_counts(const objects::ObjectStore& st) {
    std::vector<uint64_t> keys;
    for (const objects::ObjectHandle h : st.all_objects())
        if (st.active(h)) keys.push_back(hg_count_key(st.type(h), st.owner(h)));
    std::sort(keys.begin(), keys.end());
    TypeCounts c;
    for (const uint64_t k : keys) {
        if (c.n.empty() || c.n.back().first != k) c.n.emplace_back(k, 0u);
        ++c.n.back().second;
    }
    return c;
}

uint8_t BattleHangarGlue::build_limits(const objects::ObjectStore& st, int32_t player, objects::TypeIndex type,
                                       const TypeCounts* counts, bool queued) const {
    const objects::GameObjectTypes& types = host_->types();
    const tactical::hangar::TacticalProduction* production = host_->production();  // set while production is enabled
    // Tactical_Build_Prerequisites: every listed type owned alive by the player [port: all-of].
    for (const std::string_view tok : types.get(type, objects::tags::Tactical_Build_Prerequisites)) {
        const objects::TypeIndex pre = types.resolve_name(hg_trim(tok));
        if (pre == objects::kNone) continue;
        bool have = false;
        if (counts) {
            have = counts->get(pre, player) > 0;
        } else {
            for (const objects::ObjectHandle h : st.all_objects())
                if (st.active(h) && st.type(h) == pre && st.owner(h) == player) {
                    have = true;
                    break;
                }
        }
        if (!have) return 4;
    }
    // mcx4 t04 (check 0x497140, SKIRMISH_SETUP §7 [H]): the lifetime limits. Build_Limit_Lifetime_Per_Player (+0x888) and
    // Build_Limit_Lifetime_For_All_Allies (+0x88c): 0 refuses; > 0 refuses once the lifetime count (player +0x198, read by
    // 0x281c70) reaches it - the player's own count, or the sum over the player and its allies. [port] the lifetime count
    // is the galactic campaign's built count (GalacticSim player `built`) plus this battle's completed builds; 0x281c70's
    // company / squadron member terms (+0x958, +0x938, +0x978) are not added.
    auto lifetime = [&](int32_t p) -> int64_t {
        int64_t n = production->built_count(p, static_cast<int32_t>(type));
        if (p >= 0 && static_cast<size_t>(p) < host_->player_count()) n += host_->galactic_built(p, static_cast<uint32_t>(type));
        return n;
    };
    const int32_t life_own = types.get(type, objects::tags::Build_Limit_Lifetime_Per_Player);  // default -1: none
    if (life_own == 0 || (life_own > 0 && lifetime(player) >= life_own)) return 5;
    const int32_t life_allies = types.get(type, objects::tags::Build_Limit_Lifetime_For_All_Allies);  // default -1: none
    if (life_allies == 0) return 5;
    const uint32_t players = host_->battle_players();
    if (life_allies > 0) {
        int64_t n = 0;
        for (uint32_t p = 0; p < players; ++p)
            if (static_cast<int32_t>(p) == player || host_->friendly(player, static_cast<int32_t>(p))) n += lifetime(static_cast<int32_t>(p));
        if (n >= life_allies) return 5;
    }
    // Build_Limit_Current_For_All_Allies: live objects of the player and allies plus their queued orders.
    const int32_t limit = types.get(type, objects::tags::Build_Limit_Current_For_All_Allies);  // default -1: none
    if (limit > 0) {
        auto allied = [&](int32_t o) { return o == player || (o >= 0 && host_->friendly(player, o)); };
        uint32_t n = 0;
        if (counts) {
            for (auto it = std::lower_bound(counts->n.begin(), counts->n.end(), hg_count_key(type, 0),
                                            [](const std::pair<uint64_t, uint32_t>& e, uint64_t x) { return (e.first >> 32) < (x >> 32); });
                 it != counts->n.end() && (it->first >> 32) == static_cast<uint64_t>(type); ++it)
                if (allied(static_cast<int32_t>(static_cast<uint32_t>(it->first)))) n += it->second;
        } else {
            for (const objects::ObjectHandle h : st.all_objects())
                if (st.active(h) && st.type(h) == type && allied(st.owner(h))) ++n;
        }
        for (uint32_t p = 0; queued && p < players; ++p)
            if (allied(static_cast<int32_t>(p))) n += production->count_type(static_cast<int32_t>(p), static_cast<int32_t>(type));
        if (n >= static_cast<uint32_t>(limit)) return 5;
    }
    // skai t10 (STRATEGIC_GAPS 23, the galactic rule; SKAI_T06_LAND_RUNS 3 item 6: retail fields one Han_Solo_Team_Land_MP,
    // the port landed a second while the first lived): Build_Limit_Current_Per_Player 0 -> fail; > 0 -> the player's live
    // count + queued orders < limit. [port] Live count = the player's battle participants of that type (one per galactic-level
    // object: a company counts once) that wait in the reinforcement pool or are on the field with a live unit.
    const int32_t per_player = types.get(type, objects::tags::Build_Limit_Current_Per_Player);  // default -1: none
    if (per_player == 0) return 5;
    if (per_player > 0) {
        const uint32_t n = (queued ? production->count_type(player, static_cast<int32_t>(type)) : 0u) +
                           host_->participants(player, static_cast<uint32_t>(type));
        if (n >= static_cast<uint32_t>(per_player)) return 5;
    }
    return 0;
}

bool BattleHangarGlue::bar_listed(const objects::ObjectStore& st, int32_t player, objects::TypeIndex type) const {
    if (build_limits(st, player, type, nullptr, false) != 0) return false;
    const objects::GameObjectTypes& types = host_->types();
    objects::TypeIndex next = types.resolve_name(hg_trim(types.get(type, objects::tags::Next_Upgrade_Level_Type)));
    for (int guard = 0; guard < 16 && next != objects::kNone && next < types.size(); ++guard) {
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.active(h) && st.alive(h) && st.owner(h) == player && st.type(h) == next) return false;
        next = types.resolve_name(hg_trim(types.get(next, objects::tags::Next_Upgrade_Level_Type)));
    }
    return true;
}

bool BattleHangarGlue::ring_spot(Vec3 center, std::span<const Vec3> occupied, Vec3& at) {
    at = center;
    for (int ring = 0; ring <= 4; ++ring) {
        const int steps = ring == 0 ? 1 : 8;
        for (int k = 0; k < steps; ++k) {
            const float a = static_cast<float>(k) * (dmath::kPiF / 4.0f);
            const float rr = 200.0f * static_cast<float>(ring);
            const Vec3 p{center.x + rr * dmath::cos(a), center.y + rr * dmath::sin(a), center.z};
            bool free = true;
            for (const Vec3& q : occupied) {
                const float dx = q.x - p.x, dy = q.y - p.y;
                if (dx * dx + dy * dy < 100.0f * 100.0f) {
                    free = false;
                    break;
                }
            }
            if (free) {
                at = p;
                return true;
            }
        }
    }
    return false;
}

}  // namespace alamo::sim
