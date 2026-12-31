#include "victim_group.hpp"

#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::tactical::abilities {

void collect_victims(const ClassCall& c, const VictimGroup& g, ObjectId primary, std::vector<ObjectId>& out) {
    out.clear();
    if (!c.h.alive_unit(primary)) return;
    out.push_back(primary);
    const combat::CombatSystem& cs = c.h.combat();
    const auto cap = static_cast<size_t>(g.max > 0 ? g.max : 1);
    const Vec3 at = cs.position(primary);
    const auto np = static_cast<int32_t>(cs.player_count());
    for (int32_t p = 0; p < np && out.size() < cap; ++p) {
        if (!c.h.enemy(c.o.owner, p)) continue;
        for (size_t i = 0; i < cs.unit_count() && out.size() < cap; ++i) {
            const ObjectId u = cs.unit_id_at(i);
            if (u == primary || cs.owner(u) != p || combat::distance_xy(at, cs.position(u)) > g.radius) continue;
            if (class_rules(c.s.cls)->accepts(c.h, c.o, c.s, u, 0)) out.push_back(u);
        }
    }
}

}  // namespace alamo::tactical::abilities
