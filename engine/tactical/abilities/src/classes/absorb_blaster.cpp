// Absorb_Blaster_Ability (4.6; 0x6ee840 [H], MCX4_RE_ANSWERS_TACTICAL §7): a shot that hits the user may heal it instead.
#include "absorb_blaster.hpp"

#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::tactical::abilities {
namespace {

// Never a MISSILE (1) or GRENADE (3) shot; one roll < Absorb_Chance absorbs it and sets the victim's health to health +
// the heal, clamped to [0, max] (0x3a89d0). [port] the roll is a synced draw (retail draws from its own LCG 0x5324d0).
bool take_damage(ClassCall& c, ObjectId source, const combat::ListenerShot& shot, SimRng& rng) {
    combat::CombatSystem& cs = c.h.combat();
    const auto& f = class_fields<AbsorbBlasterFields>(c.s);
    const combat::ProjectileDesc& pd = cs.data().projectiles[static_cast<size_t>(shot.projectile_desc)];
    if (pd.category == combat::ProjectileCategory::Missile || pd.category == combat::ProjectileCategory::Grenade) return false;
    if (!(rng.range_float(0.0f, 1.0f) < f.chance)) return false;
    float health = cs.health(c.o.id) + pd.damage * f.damage_share + f.heal_amount;
    const float max = cs.max_health(c.o.id);
    if (health > max) health = max;
    if (health < 0.0f) health = 0.0f;
    cs.set_health(c.o.id, health);
    c.h.event(AbilityEventKind::Blocked, 0, c.o.id, source, c.frame);
    return true;
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {  // load checks: a share outside [0, 1] and a negative amount read as 0
    AbsorbBlasterFields f{p.number("Absorb_Chance"), p.number("Damage_Absorb_Percentage"), p.number("Damage_Absorb_Amount")};
    if (f.damage_share < 0.0f || f.damage_share > 1.0f) f.damage_share = 0.0f;
    if (f.heal_amount < 0.0f) f.heal_amount = 0.0f;
    s.fields = f;
}

}  // namespace

const ClassRules kAbsorbBlasterRules{.take_damage = take_damage, .parse = parse, .service_frames = 0};

}  // namespace alamo::tactical::abilities
