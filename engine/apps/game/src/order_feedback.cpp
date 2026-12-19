// #1914 (05c): capture and lookup of immutable tactical order-feedback facts.
#include "alamo/game/order_feedback.hpp"

#include <algorithm>
#include <set>

#include "alamo/core/ascii.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::game {

namespace {

std::string_view child_text(const objects::ObjectTypeDatabase& db, objects::FieldIndex f, std::string_view tag) {
    const objects::FieldColumns& fc = db.fields();
    if (f >= fc.size()) return {};
    const objects::FieldIndex end = db.types().field_end[fc.type[f]];
    std::string_view out;
    for (objects::FieldIndex g = f + 1; g < end && fc.depth[g] > fc.depth[f]; ++g)
        if (fc.parent[g] == f && ascii_iequals(db.tag_name(g), tag)) out = fc.text[g];
    return out;
}

bool non_hero_variant_active_for(const objects::GameObjectTypes& types, objects::TypeIndex member_type,
                                 const sim::BattleReadView& battle, objects::ObjectId member_id) {
    if (member_type >= types.size()) return false;
    const objects::ObjectTypeDatabase& db = types.raw();
    const std::span<const objects::FieldIndex> recs = types.get_sub_objects(member_type, "Unit_Abilities_Data");
    for (size_t i = 0; i < recs.size() && i < 2; ++i) {
        const uint8_t t = tactical::abilities::ability_type_from_name(ascii_trim(child_text(db, recs[i], "Type")));
        if (t != 0 && battle.ability_active(member_id, t)) return true;
    }
    return false;
}

bool stolen_vehicle_for(const sim::BattleReadView& b, objects::ObjectId id) {
    return b.has_combat_unit(id) && (b.combat_flags(id) & tactical::combat::kUnitStolenVehicle) != 0;
}

void resolve_speaker_into(const objects::ObjectStore& store, objects::ObjectHandle speaker,
                          objects::ObjectHandle container, std::span<const objects::ObjectId> members,
                          bool container_stolen, CopiedOrderUnit& out) {
    out.resolve_exit = CopiedResolveExit::Normal;
    out.resolve_plain_source_type = objects::kNone;
    if (!store.exists(speaker)) return;
    if (store.has_behavior(speaker, objects::beh::DummyGroundStructure) ||
        store.has_behavior(speaker, objects::beh::DummyOrbitalStructure)) {
        out.resolve_exit = CopiedResolveExit::Plain;
        return;
    }
    objects::ObjectHandle o = speaker;
    if (store.exists(container)) {
        if (store.has_behavior(container, objects::beh::TacticalBuildObjects)) {
            out.resolve_exit = CopiedResolveExit::Plain;
            return;
        }
        if (container_stolen) {
            out.resolve_exit = CopiedResolveExit::MoveLine;
            return;
        }
        o = container;
    }
    if (store.has_behavior(o, objects::beh::Team)) {
        if (members.empty()) {
            out.resolve_exit = CopiedResolveExit::Silent;
            return;
        }
        o = store.find(members.front());
    }
    if (store.exists(o)) out.resolve_plain_source_type = store.type(o);
}

}  // namespace

const CopiedOrderUnit* CopiedOrderFacts::find(uint32_t id) const {
    const auto it = std::lower_bound(units.begin(), units.end(), id,
                                     [](const CopiedOrderUnit& u, uint32_t key) { return u.id < key; });
    return (it != units.end() && it->id == id) ? &*it : nullptr;
}

bool CopiedOrderFacts::is_enemy(int32_t player) const {
    return std::binary_search(hostile_players.begin(), hostile_players.end(), player);
}

uint32_t CopiedOrderFacts::field_kinds_at(float x, float y) const {
    if (!space) return 0u;
    if (space_fields.empty()) return fallback_field_kinds;
    uint32_t mask = 0u;
    for (const tactical::abilities::SpaceField& f : space_fields) {
        const float dx = x - f.x;
        const float dy = y - f.y;
        if (dx * dx + dy * dy <= f.radius * f.radius) mask |= f.kinds;
    }
    return mask;
}

size_t CopiedOrderFacts::retained_bytes() const {
    return sizeof(CopiedOrderFacts) + synced_selection.size() * sizeof(uint32_t) +
           hostile_players.size() * sizeof(int32_t) + units.size() * sizeof(CopiedOrderUnit) +
           space_fields.size() * sizeof(tactical::abilities::SpaceField);
}

CopiedOrderFacts capture_order_facts(const objects::ObjectStore& store, const sim::BattleReadView* battle,
                                     const objects::GameObjectTypes& types, int32_t local_player,
                                     std::span<const objects::ObjectId> synced_selection,
                                     uint64_t tick, uint64_t generation, uint64_t mode_instance) {
    CopiedOrderFacts out;
    out.tick = tick;
    out.generation = generation;
    out.mode_instance = mode_instance;
    out.tactical = true;
    out.local_player = local_player;
    if (battle) {
        out.space = battle->is_space();
        out.retreating_player = battle->retreating_player();
        out.local_retreat_cancellable = battle->retreat_cancellable(local_player);
        out.local_retreat_refusal = battle->retreat_refusal(local_player);
        const std::span<const tactical::abilities::SpaceField> fields = battle->space_fields();
        out.space_fields.assign(fields.begin(), fields.end());
        if (out.space && out.space_fields.empty()) out.fallback_field_kinds = battle->field_kinds_at(0.0f, 0.0f);
    }
    out.synced_selection.reserve(synced_selection.size());
    for (const objects::ObjectId id : synced_selection) out.synced_selection.push_back(static_cast<uint32_t>(id));
    std::sort(out.synced_selection.begin(), out.synced_selection.end());

    std::set<int32_t> seen_players;
    const std::span<const objects::ObjectHandle> all = store.all_objects();
    out.units.reserve(all.size());
    for (const objects::ObjectHandle h : all) {
        if (!store.exists(h)) continue;
        const objects::ObjectId sid = store.id(h);
        CopiedOrderUnit u;
        u.id = static_cast<uint32_t>(sid);
        u.handle = h.value;
        u.type = store.type(h);
        u.owner = store.owner(h);
        u.active = store.active(h);
        u.alive = store.alive(h);
        u.position = store.position(h);
        u.counts_for_group = u.alive && !store.has_behavior(h, objects::beh::Team) &&
                             !store.has_behavior(h, objects::beh::Fleet) &&
                             !store.has_behavior(h, objects::beh::Transport);
        if (u.owner >= 0) seen_players.insert(u.owner);
        if (battle) {
            if (local_player >= 0 && u.owner >= 0) u.enemy_to_local = battle->is_enemy(local_player, u.owner);
            u.vehicle_thief = battle->has_ability(sid, tactical::abilities::kEjectVehicleThief);
            u.bribed = battle->unit_hud_status(sid).bribed;
            const objects::ObjectId team = battle->container_of(sid);
            const std::span<const objects::ObjectId> team_members =
                battle->members_of(team != tactical::abilities::kNoObject ? team : sid);
            const objects::ObjectId m = team_members.empty() ? sid : team_members.front();
            const objects::ObjectHandle mh = store.find(m);
            if (store.exists(mh)) u.non_hero_ability = non_hero_variant_active_for(types, store.type(mh), *battle, m);

            const objects::ObjectId holder = battle->contained_by(sid);
            const objects::ObjectId container_id = holder != objects::kNoObjectId ? holder : team;
            const bool has_container =
                container_id != objects::kNoObjectId && container_id != tactical::abilities::kNoObject;
            const bool stolen = has_container && stolen_vehicle_for(*battle, container_id);
            resolve_speaker_into(store, h, has_container ? store.find(container_id) : objects::ObjectHandle{},
                                 battle->members_of(has_container ? container_id : sid), stolen, u);
        }
        out.units.push_back(u);
    }
    std::sort(out.units.begin(), out.units.end(),
              [](const CopiedOrderUnit& a, const CopiedOrderUnit& b) { return a.id < b.id; });
    if (battle && local_player >= 0) {
        for (const int32_t p : seen_players)
            if (battle->is_enemy(local_player, p)) out.hostile_players.push_back(p);
    }
    return out;
}

}  // namespace alamo::game
