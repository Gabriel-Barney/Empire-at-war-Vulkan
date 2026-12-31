// Cluster_Bomb_Ability (TACTICAL_GAPS §2.3.12): Bomb_Type bombs around the user, armed with Detonation_Time_In_Secs.
#include "cluster_bomb.hpp"

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "class_tools.hpp"
#include "creations.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId, int32_t) {
    if (c.s.projectile < 0) return false;
    const auto& f = class_fields<ClusterBombFields>(c.s);
    combat::ProjectileLaunch l = launch_of(c);
    l.from = c.h.position(c.o);
    l.point = l.from;
    l.fuse_seconds = f.fuse_secs;
    const int32_t n = f.count > 0 ? f.count : 12;
    for (int32_t i = 0; i < n; ++i) c.h.combat().launch_projectile(l, c.frame);  // [port] scatter not traced: all at the user
    c.h.start_recharge(c.o, kClusterBomb);
    c.h.event(AbilityEventKind::EffectOn, kClusterBomb, c.o.id, kNoObject, c.frame);
    return true;
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.projectile = p.launched_projectile();
    s.fields = ClusterBombFields{p.creation_count(), p.fuse_time()};
}

}  // namespace

const ClassRules kClusterBombRules{.accepts = accepts_self, .apply = apply, .parse = parse, .service_frames = 0};

}  // namespace alamo::tactical::abilities
