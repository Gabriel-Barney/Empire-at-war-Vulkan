#include "alamo/game/battle_scene_facts.hpp"

#include <algorithm>

#include "alamo/core/ascii.hpp"
#include "alamo/objects/behaviors.hpp"

namespace alamo::game {

const BattleSceneFacts::Unit* BattleSceneFacts::unit(objects::ObjectId id) const {
    const auto it = std::lower_bound(units.begin(), units.end(), id, [](const Unit& u, objects::ObjectId v) { return u.id < v; });
    return it != units.end() && it->id == id ? &*it : nullptr;
}

std::span<const BattleSceneFacts::Hardpoint> BattleSceneFacts::hardpoints_of(objects::ObjectId id) const {
    const Unit* u = unit(id);
    if (!u) return {};
    return std::span<const Hardpoint>(hardpoints).subspan(u->first_hardpoint, u->hardpoint_count);
}

const BattleSceneFacts::Hardpoint* BattleSceneFacts::hardpoint(objects::ObjectId id, uint32_t index) const {
    const auto list = hardpoints_of(id);
    return index < list.size() ? &list[index] : nullptr;
}

bool BattleSceneFacts::hostile(int32_t a, int32_t b) const {
    if (a < 0 || b < 0 || b >= 32 || static_cast<size_t>(a) >= enemies.size()) return false;
    return (enemies[static_cast<size_t>(a)] >> b & 1u) != 0;
}

std::string_view BattleSceneFacts::ship_name(objects::ObjectId id) const {
    if (!ship_names) return {};
    const auto it = ship_names->find(id);
    return it != ship_names->end() ? std::string_view(it->second) : std::string_view();
}

size_t BattleSceneFacts::retained_bytes() const {
    size_t n = sizeof(*this) + units.capacity() * sizeof(Unit) + hardpoints.capacity() * sizeof(Hardpoint) +
               clashes.capacity() * sizeof(Clash) + enemies.capacity() * sizeof(uint32_t) +
               selection.capacity() * sizeof(objects::ObjectId);
    for (const Clash& c : clashes) n += c.who.capacity() * sizeof(objects::ObjectId);
    return n;
}

BattleSceneFacts BattleSceneCapture::capture(const sim::BattleReadView& view, const objects::ObjectStore& store,
                                             const objects::GameObjectTypes& types, int32_t local_player, uint32_t players) {
    const tactical::combat::CombatData& cd = view.combat_data();
    if (combat_data_ != &cd || hardpoint_types_.size() != cd.hardpoints.size()) {
        combat_data_ = &cd;
        hardpoint_types_.clear();
        flying_types_.clear();
        for (const auto& hp : cd.hardpoints) hardpoint_types_.push_back(types.resolve_name(hp.name));
    }

    BattleSceneFacts f;
    f.frame = view.frame();
    f.units.reserve(view.combat_unit_count());
    namespace beh = objects::beh;
    const auto flies = [&](objects::TypeIndex type) {
        const auto [it, added] = flying_types_.try_emplace(type, false);
        if (added) it->second = ascii_iequals(view.locomotor_token(static_cast<uint32_t>(type)), "FLYING_LOCOMOTOR");
        return it->second;
    };
    for (const objects::ObjectHandle h : store.all_objects()) {
        if (!store.alive(h)) continue;
        BattleSceneFacts::Unit u;
        u.id = store.id(h);
        u.moves = view.has_movement(u.id);
        u.fights = view.has_combat_unit(u.id);
        u.locomotor = store.has_behavior(h, beh::Locomotor);
        u.team = store.has_behavior(h, beh::Team);
        u.transport = store.has_behavior(h, beh::Transport);
        if (!u.moves && !u.fights && !u.locomotor && !u.team && !u.transport) continue;
        u.owner = store.owner(h);
        u.position = store.position(h);
        u.flying = flies(store.type(h));
        if (u.moves) u.speed = view.movement_speed(u.id);
        if (u.fights) {
            u.target = view.current_target(u.id);
            u.first_hardpoint = static_cast<uint32_t>(f.hardpoints.size());
            u.hardpoint_count = view.hardpoint_count(u.id);
            const uint32_t desc = u.hardpoint_count != 0 ? view.combat_desc_index(u.id) : 0;
            for (uint32_t i = 0; i < u.hardpoint_count; ++i) {
                BattleSceneFacts::Hardpoint hp;
                hp.target = view.hardpoint_target(u.id, i);
                hp.destroyed = view.hardpoint_destroyed(u.id, i);
                if (desc < cd.units.size() && i < cd.units[desc].hardpoints.size() &&
                    cd.units[desc].hardpoints[i] < hardpoint_types_.size())
                    hp.type = hardpoint_types_[cd.units[desc].hardpoints[i]];
                if (tactical::Vec3 p; view.hardpoint_world(u.id, static_cast<int32_t>(i), p)) hp.world = Vec3{p.x, p.y, p.z};
                f.hardpoints.push_back(hp);
            }
        }
        f.units.push_back(u);
    }
    std::sort(f.units.begin(), f.units.end(), [](const auto& a, const auto& b) { return a.id < b.id; });

    for (const auto& c : view.hero_clashes())
        f.clashes.push_back({(uint64_t{1} << 32) | static_cast<uint32_t>(c.hero1), {c.hero1, c.hero2}});
    for (const auto& c : view.hero_action_clashes())
        if (!c.objects.empty())
            f.clashes.push_back({(uint64_t{2} << 32) | static_cast<uint32_t>(c.objects.front()), {c.objects.begin(), c.objects.end()}});

    f.bombing_run_in_progress = view.bombing_run_in_progress(local_player);
    if (sim::presentation::BombingRunCamera cam; view.bombing_run_camera(local_player, cam)) f.bombing_run = cam;
    f.enemies.resize(std::min(players, 32u));
    for (size_t a = 0; a < f.enemies.size(); ++a)
        for (size_t b = 0; b < f.enemies.size(); ++b)
            if (view.is_enemy(static_cast<int32_t>(a), static_cast<int32_t>(b))) f.enemies[a] |= 1u << b;
    return f;
}

}  // namespace alamo::game
