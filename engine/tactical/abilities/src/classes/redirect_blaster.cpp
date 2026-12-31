// Redirect_Blaster_Ability (4.6, TACTICAL_COMBAT 3.8): a shot that hits the user is sent back at the shooter, or blocked.
#include "redirect_blaster.hpp"

#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

constexpr int32_t kAnimIdleBlockBlaster = 0x1e;  // the block / redirect (0x709c90)

// (-180, 180] (0x20b6d0) [port: own form]
float wrap_deg(float a) {
    while (a > 180.0f) a = a - 360.0f;
    while (a <= -180.0f) a = a + 360.0f;
    return a;
}
float yaw_deg(Vec3 v) { return dmath::atan2(v.y, v.x) * (180.0f / dmath::kPiF); }

bool redirect_shot(ClassCall& c, ObjectId target, const combat::ListenerShot& shot, float angle, SimRng& rng) {
    // 0x4cca10 (MCX4_T10_RE_ANSWERS §12): a new shot of the projectile's own type at the projectile's position, owned by
    // the victim's player, with the old shot's damage. With a target it is aimed at the target (led: launch_projectile);
    // without one (a block) its heading is the projectile's yaw + 180 + U(-angle, angle), level, and when a second draw
    // < 0.5 its pitch is U(-angle, angle) [port: dir.z = sin(pitch); the offset is symmetric, so the sign convention does
    // not matter]. The draws are synced (retail: game LCG for U, its own LCG for the 0.5 test).
    combat::CombatSystem& cs = c.h.combat();
    combat::ProjectileLaunch l;
    l.shooter = c.o.id;
    l.owner = cs.owner(c.o.id);
    l.projectile = static_cast<uint32_t>(shot.projectile_desc);
    l.from = shot.pos;
    l.damage = shot.damage;
    l.sent_on = true;
    if (target != kNoObject) {
        l.target = target;
    } else {
        const float yaw = (yaw_deg(shot.dir) + 180.0f + rng.range_float(-angle, angle)) * kDegToRad;
        float pitch = 0.0f;
        if (rng.range_float(0.0f, 1.0f) < 0.5f) pitch = rng.range_float(-angle, angle) * kDegToRad;
        const float cp = dmath::cos(pitch);
        l.dir = Vec3{cp * dmath::cos(yaw), cp * dmath::sin(yaw), dmath::sin(pitch)};
        l.point = shot.pos;
    }
    return cs.launch_projectile(l, c.frame);
}

// Arc test on yaws: d = wrap(victim yaw - projectile yaw); -h < d < h with h = (360 - Reaction_Arc) / 2 means the
// shot flies the way the victim faces (from behind): not blocked. [port] A hit without flight data (a queued
// Damage_Delay hit) skips the arc test and sends no shot on.
bool from_behind(const ClassCall& c, const combat::ListenerShot& shot) {
    if (!shot.flight) return false;
    const auto& f = class_fields<RedirectBlasterFields>(c.s);
    const float vy = wrap_deg(yaw_deg(c.h.combat().facing(c.o.id)));
    const float d = wrap_deg(vy - wrap_deg(yaw_deg(shot.dir)));
    const float h = (360.0f - f.reaction_arc_deg) / 2.0f;
    if (!(-h < d && d < h)) return false;
    // Turn_To_Face_Unblockable_Shots: a facing order to the arc edge overshot by 1.01 (the host gives it
    // only while the victim's clip is idle-like, 0x27b5e0); the damage lands.
    if (f.turn_to_unblockable && c.h.host().face_direction) {
        const float ad = d < 0.0f ? -d : d;
        const float ty = (d > 0.0f ? vy + (h - ad) * 1.01f : vy - (h - ad) * 1.01f) * kDegToRad;
        c.h.host().face_direction(c.o.id, Vec3{dmath::cos(ty), dmath::sin(ty), 0.0f});
    }
    return true;
}

// The shot was sent on. The user plays Idle_Blockblaster (0x1e), 0xFFFF, one-shot, blend 0.1, speed 2 when its primary clip is
// idle-like or a finished Idle_Blockblaster (the host tests that). A user whose current clip is Move (2) does not handle the
// hit: the next listener, then the damage (cmb3 t08, SAP_On_Take_Damage 0x37d160 -> 0x37b580 [H]).
bool sent_on(ClassCall& c, AbilityEventKind k, ObjectId source) {
    c.h.event(k, 0, c.o.id, source, c.frame);
    if (c.h.host().primary_clip && c.h.host().primary_clip(c.o.id) == 2) return false;
    c.h.queue_play(c.o.id, kAnimIdleBlockBlaster, kDrawVariant, false, 0.1f, 2.0f, c.frame, true);
    return true;
}

// mcx4 t23 (vf30 0x709c90, MCX4_T10_RE_ANSWERS §12 / §12a) [H]: the redirect target is the shooter (the record
// Take_Damage builds from the projectile pack's shooter id, 0x37d160): without one, or one the target filter
// refuses, nothing happens. Categories 0, 5, 7 only (1, 2, 3, 4, 6, 8, 9 are ignored).
bool take_damage(ClassCall& c, ObjectId source, const combat::ListenerShot& shot, SimRng& rng) {
    if (!c.h.alive_unit(source)) return false;
    const auto& f = class_fields<RedirectBlasterFields>(c.s);
    const combat::ProjectileDesc& pd = c.h.combat().data().projectiles[static_cast<size_t>(shot.projectile_desc)];
    using Category = combat::ProjectileCategory;
    if (pd.category != Category::Default && pd.category != Category::StaticBomb && pd.category != Category::Laser) return false;
    if (from_behind(c, shot)) return false;
    // Redirect roll (< Projectile_Redirect_Chance_Modifier x Redirect_Chance): a new shot at the shooter; when the
    // roll fails or the shot cannot be made, the block roll: a new shot sent back with the
    // Max_Projectile_Redirection_Angle_In_Degrees spread. Either way the original shot is consumed.
    if (rng.range_float(0.0f, 1.0f) < pd.redirect_chance_modifier * f.redirect_chance &&
        (!shot.flight || redirect_shot(c, source, shot, 0.0f, rng)))
        return sent_on(c, AbilityEventKind::Redirected, source);
    if (rng.range_float(0.0f, 1.0f) < pd.block_chance_modifier * f.block_chance &&
        (!shot.flight || redirect_shot(c, kNoObject, shot, f.max_angle_deg, rng)))
        return sent_on(c, AbilityEventKind::Blocked, source);
    return false;
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    // ledger: consumes Redirect_Blaster_Ability.Max_Projectile_Redirection_Angle_In_Degrees
    s.fields = RedirectBlasterFields{p.number("Redirect_Chance"), p.number("Block_Chance"), p.number("Reaction_Arc_In_Degrees", 360.0f),
                                     p.number("Max_Projectile_Redirection_Angle_In_Degrees"), p.flag("Turn_To_Face_Unblockable_Shots")};
}

}  // namespace

const ClassRules kRedirectBlasterRules{.take_damage = take_damage, .parse = parse, .service_frames = 0};

}  // namespace alamo::tactical::abilities
