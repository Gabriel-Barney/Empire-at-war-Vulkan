// Force_Healing_Ability (TACTICAL_GAPS §2.3.1): a pass every Heal_Interval that heals the allies in range, or harms the
// enemies there with a negative amount.
#include "force_healing.hpp"

#include <optional>

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

constexpr int32_t kAnimHeal = 0x76;

bool apply(ClassCall& c, ObjectId, int32_t) {
    c.sp.applied = 1;
    return true;
}

// 0x6fb940: the damaged targetable hardpoint with the LOWEST fraction, else the hull: max x percent + amount + cur.
void heal(combat::CombatSystem& cs, ObjectId id, const ForceHealingFields& f) {
    int32_t best = -1;
    float best_f = 2.0f;
    for (uint32_t k = 0; k < cs.hardpoint_count(id); ++k) {
        if (!cs.hardpoint_targetable(id, k)) continue;
        const float mx = cs.hardpoint_max(id, k);
        if (!(mx > 0.0f)) continue;
        const float x = cs.hardpoint_health(id, k) / mx;
        if (x < 1.0f && x < best_f) {
            best = static_cast<int32_t>(k);
            best_f = x;
        }
    }
    if (best >= 0) {
        const auto k = static_cast<uint32_t>(best);
        cs.set_hardpoint_health(id, k, cs.hardpoint_max(id, k) * f.percent + f.amount + cs.hardpoint_health(id, k));
    } else {
        const float mx = cs.max_health(id);
        const float h = mx * f.percent + f.amount + cs.health(id);
        cs.set_health(id, h < mx ? h : mx);
    }
}

// The units of a pass, ascending id: those within Heal_Range that pass the filter and `candidate`, which gives their health
// fraction (none: not one). Single_Target_Heal keeps the lowest fraction; the first wins a tie.
template <class Candidate>
void reach(const ClassCall& c, const ForceHealingFields& f, std::vector<ObjectId>& out, Candidate candidate) {
    const combat::CombatSystem& cs = c.h.combat();
    const Vec3 me = c.h.position(c.o);
    const bool any_unit = c.s.applicable_categories == 0 && c.s.applicable_types.empty();
    float lowest = 0.0f;
    out.clear();
    for (size_t i = 0; i < cs.unit_count(); ++i) {
        // the range first: it needs no id lookup, and the tests below are pure, so their order changes nothing
        if (combat::distance_xy(me, cs.position_at(i)) > f.range) continue;
        const ObjectId u = cs.unit_id_at(i);
        if (!c.h.alive_unit(u) || (cs.flags(u) & combat::kUnitSkipTargeting)) continue;
        if (!any_unit && !c.h.target_filter(c.s, u)) continue;
        const std::optional<float> fraction = candidate(u);
        if (!fraction) continue;
        if (!f.single_target) {
            out.push_back(u);
        } else if (out.empty() || *fraction < lowest) {
            out.assign(1, u);
            lowest = *fraction;
        }
    }
}

// vis1 t06 (ABILITY_PARTICLES §2.1): Target_Particle_Effect on each unit healed / harmed with Heal_Range > 0 (not on a
// self-healer). Presentation only.
void show(ClassCall& c, ObjectId u) {
    if (!c.s.look.target_particle_effect.empty()) c.h.visual(AbilityVisualKind::TargetParticle, c.frame, c.o.id, u, c.sp.desc);
}

void heal_pass(ClassCall& c, const ForceHealingFields& f) {
    combat::CombatSystem& cs = c.h.combat();
    // the combined fraction (0x396e60) [M]
    const auto damaged = [&](ObjectId u) { return cs.script_hull(u) < 1.0f ? std::optional(cs.script_hull(u)) : std::nullopt; };
    if (!(f.range > 0.0f)) {
        if (damaged(c.o.id)) heal(cs, c.o.id, f);
        return;
    }
    reach(c, f, c.h.scratch(), [&](ObjectId u) -> std::optional<float> {
        // s78n t07 (TACTICAL_GAPS §2.3.1): the candidate is allied (0x39a230: relation 0, `friendly`; not a neutral).
        if (!c.h.friendly(c.o.owner, cs.owner(u)) || (cs.flags(u) & combat::kUnitConverted)) return std::nullopt;
        return damaged(u);
    });
    for (const ObjectId u : c.h.scratch()) {
        heal(cs, u, f);
        show(c, u);
    }
}

// vf33 0x6fbc20: enemies in range with health > 0, not garrisoned: Take_Damage(kind 5, -amount).
void harm_pass(ClassCall& c, const ForceHealingFields& f) {
    combat::CombatSystem& cs = c.h.combat();
    if (!(f.range > 0.0f)) return;
    reach(c, f, c.h.scratch(), [&](ObjectId u) -> std::optional<float> {
        if (!c.h.enemy(c.o.owner, cs.owner(u)) || (cs.flags(u) & combat::kUnitGarrisoned)) return std::nullopt;
        const float mh = cs.max_health(u);
        return mh > 0.0f ? cs.health(u) / mh : 0.0f;  // the hull fraction
    });
    for (const ObjectId u : c.h.scratch()) {
        combat::DamageRequest r;
        r.victim = u;
        r.amount = -f.amount;
        r.kind = kKind5;
        r.source = c.o.id;
        cs.take_damage(r, c.frame);
        show(c, u);
        if (c.o.dead) return;
    }
    // r3h t01 (TACTICAL_GAPS §2.3.1 "Animation state 0x76 when present"): a harm pass that hits someone plays Heal (0x76)
    // on the owner [M: the owner; 0xFFFF, blend 0, one-shot].
    if (!c.h.scratch().empty()) c.h.queue_play(c.o.id, kAnimHeal, kDrawVariant, false, 0.0f, 1.0f, c.frame);
}

void update(ClassCall& c) {
    // 0x6fbb20: skipped when garrisoned (+0x3a7) [port: garrison-style objects]; fires when frame >= the object's due frame
    // (+0x25c, shared by its healing abilities); due := now + int(FPS x interval + 0.5).
    const auto& f = class_fields<ForceHealingFields>(c.s);
    if (!c.o.combat_unit || c.o.dead) return;
    if (c.h.combat().flags(c.o.id) & combat::kUnitGarrisoned) return;
    if (c.frame < c.o.heal_due) return;
    c.o.heal_due = c.frame + static_cast<uint32_t>(trunc_i32(static_cast<float>(c.h.config().fps) * f.interval_secs + 0.5f));
    if (f.amount > 0.0f || f.percent > 0.0f) heal_pass(c, f);
    else if (f.amount < 0.0f && f.percent <= 0.0f) harm_pass(c, f);
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    const ForceHealingFields f{p.number("Heal_Range"), p.number("Heal_Percent"), p.number("Heal_Amount"),
                               p.number("Heal_Interval_In_Secs"), p.flag("Single_Target_Heal")};
    s.fields = f;
    s.look.blob_material = p.e.text("Heal_Range_Blob_Material");
    s.look.blob_radius = f.range;
    p.blob_color(s.look);
}

}  // namespace

const ClassRules kForceHealingRules{.apply = apply, .update = update, .parse = parse, .automatic = true};

}  // namespace alamo::tactical::abilities
