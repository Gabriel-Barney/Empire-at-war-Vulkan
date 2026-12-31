// Proximity_Mines_Ability (TACTICAL_GAPS §2.3.3): scatters mines, which arm and detonate under the first enemy near them.
#include "proximity_mines.hpp"

#include <algorithm>

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "class_tools.hpp"
#include "creations.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t) {  // 0x71a4d0 + spawn 0x71a650
    auto& [h, o, sp, s, frame] = c;
    const auto& f = class_fields<ProximityMinesFields>(s);
    if (!h.range_ok(o, s, target)) return false;
    const Vec3 at = target_position(c, target);
    h.stop_order(o.id, frame, kStopHold);  // stop-and-hold 0x3a9880 (0x71a517, CU8K_T02_T06_RE §2)
    h.start_recharge(o, kProximityMines);
    for (const ObjectId m : o.members)
        if (AbilityObject* mo = h.obj(m)) h.start_recharge(*mo, kProximityMines);
    const UnitAbilityRecord* r67 = h.record_of(o, kProximityMines);
    const float R = r67 ? r67->area_effect_decal_distance : 0.0f;
    for (int32_t i = 0; i < f.count; ++i) {
        const float ang = h.draw_float(0.0f, 360.0f) * kDegToRad;  // angle Get_Float(0, 360) degrees
        const float rad = h.draw_float(-R, R);                      // radius Get_Float(-R, R)
        float sn = 0.0f, cs = 1.0f;
        dmath::sincos(ang, sn, cs);
        Vec3 p{at.x + cs * rad, at.y + sn * rad, at.z};
        p.z = h.world().ground_height(p.x, p.y);
        if (s.spawn_type < 0) continue;  // [port] unknown Mine_Type: draws consumed, nothing created
        Mine mine;
        mine.serial = h.request_spawn(creation_of(c, SpawnPurpose::Mine, p, kProximityMines));
        mine.owner = o.owner;
        mine.pos = p;
        mine.trigger = f.trigger_radius;
        mine.arm = frame + static_cast<uint32_t>(frames_of(f.arm_secs, h.config().fps)) + 1u;
        h.mines().push_back(mine);
    }
    h.event(AbilityEventKind::EffectOn, kProximityMines, o.id, target, frame);
    return true;
}

// The first live mobile non-projectile enemy (ascending id) within 3-D <= Trigger_Radius, or none.
ObjectId victim_of(const ClassHost& h, const Mine& m) {
    const combat::CombatSystem& cs = h.combat();
    for (size_t i = 0; i < cs.unit_count(); ++i) {
        const ObjectId u = cs.unit_id_at(i);
        if (u == m.id || !h.alive_unit(u) || !h.enemy(m.owner, cs.owner(u))) continue;
        if (!cs.data().units[cs.desc_index(u)].has_locomotor || (cs.flags(u) & combat::kUnitSkipTargeting)) continue;
        if (!(combat::distance3(cs.position(u), m.pos) > m.trigger)) return u;
    }
    return kNoObject;
}

// ProximityMineBehaviorClass 0x6373b0 (interval 1): after the arm frame, on frames = 0 (mod 5), a mine with a victim dies and
// detonates via its death clone / death projectile [M].
void service(ClassHost& h, uint32_t frame) {
    combat::CombatSystem& cs = h.combat();
    std::vector<Mine>& mines = h.mines();
    for (Mine& m : mines) {
        const bool placed = m.id != kNoObject && cs.has_unit(m.id);
        if (placed && !cs.alive(m.id)) {
            m.dead = 1;  // destroyed otherwise
            continue;
        }
        if (frame < m.arm || frame % 5u != 0u) continue;
        if (placed) m.pos = cs.position(m.id);
        const ObjectId victim = victim_of(h, m);
        if (victim == kNoObject) continue;
        m.dead = 1;
        AbilityEvent e;
        e.kind = AbilityEventKind::MineTriggered;
        e.type = kProximityMines;
        e.id = m.id;
        e.target = victim;
        e.point = m.pos;
        e.frame = frame;
        h.event_log().push_back(e);
        if (placed) cs.kill_unit(m.id, m.id, combat::kKindNormal, frame);
    }
    mines.erase(std::remove_if(mines.begin(), mines.end(), [](const Mine& m) { return m.dead != 0; }), mines.end());
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.spawn_type = p.created_type();
    s.fields = ProximityMinesFields{p.creation_count(), p.number("Activation_Time_In_Seconds"), p.number("Trigger_Radius")};
}

}  // namespace

const ClassRules kProximityMinesRules{.accepts = accepts_point, .apply = apply, .parse = parse, .service = service};

}  // namespace alamo::tactical::abilities
