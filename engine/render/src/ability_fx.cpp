#include "alamo/render/ability_fx.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>

#include "alamo/core/ascii.hpp"
#include "alamo/render/beams.hpp"

#include "alamo/objects/game_object_types.hpp"
#ifdef ALAMO_SIM_HAVE_BATTLES
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#endif

namespace alamo::render {

namespace {

// SnapshotEffect::percent of a one-shot (the key is fx_seq; the percent only labels it) [port].
constexpr uint8_t kEffectAbilityShot = 236;
constexpr int32_t kForceLightningAnim = 0x28;  // #728 FL_Attack (ModelAnimType; ability_classes.cpp kAnimFlAttack)

// A particle object type's model, else the name itself as a particle file (as the jammer / lob particles do).
std::string particle_asset(const std::string& name, const SnapshotTypeTable* table) {
    if (table) {
        const objects::TypeIndex ti = table->find(name);
        if (ti != objects::kNone && table->valid(ti) && !(*table)[ti].model.empty()) return (*table)[ti].model;
    }
    return name;
}

}  // namespace

void AbilityFxTracker::reset() {
    live_.clear();
    next_seq_ = 1;
    visual_serial = 0;
    stun_serial = 0;
}

void AbilityFxTracker::apply(const AbilityFxInput& in, SimSnapshot& snap, const SnapshotTypeTable* table) {
    for (const AbilityFxInput::OneShot& s : in.shots) {
        if (s.particle.empty() || !snap.find(s.target)) continue;
        const std::string asset = particle_asset(s.particle, table);
        // [port] a type without a lifetime (retail: lives until destroyed) is kept once per target and asset, so a repeated
        // trigger does not pile up systems.
        if (s.lifetime == 0 && std::any_of(live_.begin(), live_.end(), [&](const Live& o) {
                return o.target == s.target && o.end == std::numeric_limits<uint32_t>::max() && o.asset == asset;
            }))
            continue;
        Live l;
        l.seq = next_seq_++;
        if (next_seq_ == 0) next_seq_ = 1;
        l.target = s.target;
        l.asset = asset;
        l.bones = s.bones;
        l.start = s.frame;
        l.end = s.lifetime > 0 ? s.frame + s.lifetime : std::numeric_limits<uint32_t>::max();
        live_.push_back(std::move(l));
    }
    // Retail removes the particle object at creation + Particle_Lifetime_Frames; a one-shot also ends with its target.
    std::erase_if(live_, [&](const Live& l) { return in.frame >= l.end || !snap.find(l.target); });
    std::vector<SnapshotEffect> fx;
    fx.reserve(in.states.size() + live_.size());
    for (const AbilityFxInput::State& s : in.states) {
        if (s.particle.empty()) continue;
        // one system per (target, percent): a second applier on the same target shares it
        if (std::any_of(fx.begin(), fx.end(), [&](const SnapshotEffect& e) { return e.id == s.target && e.percent == s.percent; }))
            continue;
        SnapshotEffect e;
        e.id = s.target;
        e.asset = particle_asset(s.particle, table);
        e.percent = s.percent;
        e.frame = in.frame;
        e.bone = s.bones;
        fx.push_back(std::move(e));
    }
    for (const Live& l : live_) {
        SnapshotEffect e;
        e.id = l.target;
        e.asset = l.asset;
        e.percent = kEffectAbilityShot;
        e.frame = l.start;
        e.bone = l.bones;
        e.fx_seq = l.seq;
        fx.push_back(std::move(e));
    }
    append_snapshot_effects(snap, fx);
}

std::vector<JamBlob> heal_range_blobs(const InterpolatedFrame& frame, std::span<const uint32_t> selected, int32_t local_player) {
    std::vector<JamBlob> out;
    for (const SnapshotJammer& h : frame.jamming.heal_blobs) {
        if (h.owner != local_player || !(h.radius > 0.0f) || !std::isfinite(h.radius)) continue;
        if (!std::binary_search(selected.begin(), selected.end(), static_cast<uint32_t>(h.id))) continue;
        const auto it = std::lower_bound(frame.objects.begin(), frame.objects.end(), h.id,
                                         [](const SnapshotObject& o, objects::ObjectId v) { return o.id < v; });
        if (it == frame.objects.end() || it->id != h.id) continue;
        if ((it->flags & (kSnapDying | kSnapContained | kSnapCorpse)) != 0 || !(it->fade > 0.0f)) continue;
        JamBlob b;
        b.jammer = h.id;
        b.center = it->position;
        b.half_size = h.radius;
        b.material = h.blob_material;
        for (size_t k = 0; k < 3; ++k) b.color[k] = h.blob_color[k];
        b.color[3] = 1.0f;
        out.push_back(std::move(b));
    }
    return out;
}

#ifdef ALAMO_SIM_HAVE_BATTLES
namespace {

std::string trimmed(std::string_view v) { return std::string(ascii_trim(v)); }

// A particle type's Particle_Lifetime_Frames (0 = none); false when `name` is no object type (retail: no particle).
bool particle_lifetime(const objects::GameObjectTypes* types, const std::string& name, uint32_t& lifetime) {
    const objects::TypeIndex t = types && !name.empty() ? types->resolve_name(name) : objects::kNone;
    if (t == objects::kNone) return false;
    const int32_t life = types->get_int(t, "Particle_Lifetime_Frames");
    lifetime = life > 0 ? static_cast<uint32_t>(life) : 0u;
    return true;
}

std::string join_bones(const std::vector<std::string>& bones) {
    std::string out;
    for (const std::string& b : bones) {
        if (!out.empty()) out += ',';
        out += b;
    }
    return out;
}

}  // namespace

void special_target_states(const tactical::abilities::SpecialAbilityDesc& d, objects::ObjectId target,
                           std::vector<AbilityFxInput::State>& out) {
    namespace ab_ns = tactical::abilities;
    if (target == objects::kNoObjectId) return;
    if ((d.cls == ab_ns::SpecialClass::Earthquake || d.cls == ab_ns::SpecialClass::Telekinesis) && !d.target_particle_effect.empty())
        out.push_back({target, kEffectTargetState, d.target_particle_effect, join_bones(d.target_particle_bones)});
    // ledger: consumes Leech_Shields_Ability.Leech_Effect
    if (d.cls == ab_ns::SpecialClass::LeechShields && !d.leech_effect.empty())
        out.push_back({target, kEffectLeech, d.leech_effect, std::string()});
}

void special_owner_states(const tactical::abilities::SpecialAbilityDesc& d, objects::ObjectId owner, uint8_t phase,
                          std::vector<AbilityFxInput::State>& out) {
    if (d.cls != tactical::abilities::SpecialClass::Blast) return;
    // ledger: consumes Blast_Ability.Charging_Effect
    // ledger: consumes Blast_Ability.Charged_Effect
    const std::string& p = phase == 0 ? d.blast_charging_effect : d.blast_charged_effect;
    if (!p.empty()) out.push_back({owner, phase == 0 ? kEffectBlastCharging : kEffectBlastCharged, p, std::string()});
}

bool force_lightning_shows(int32_t anim_type, float clip_frame, float start_frame) {
    // ledger: consumes Tractor_Beam_Attack_Ability.Start_Lightning_Frame_Number
    return anim_type == kForceLightningAnim && clip_frame >= 0.0f && start_frame <= clip_frame;
}

void visual_particle(uint8_t kind, const tactical::abilities::SpecialAbilityDesc& d, std::string_view status_bones,
                     std::string& particle, std::string& bones) {
    namespace ab_ns = tactical::abilities;
    switch (static_cast<ab_ns::AbilityVisualKind>(kind)) {
        case ab_ns::AbilityVisualKind::StunnedEffect:  // §4: the status bone list
            particle = d.stunned_effect;
            bones = std::string(status_bones);
            return;
        case ab_ns::AbilityVisualKind::Bribed:  // #1294 0x5b07c0: attached to the bribed unit
            // ledger: consumes Tactical_Bribe_Ability.Bribed_Effect_Small
            particle = d.bribed_effect_small;
            bones.clear();
            return;
        case ab_ns::AbilityVisualKind::TargetParticle:  // §2: the first Target_Particle_Bone_Name the model has
            break;
    }
    particle = d.target_particle_effect;
    bones = join_bones(d.target_particle_bones);
}

void apply_battle_ability_fx(const sim::BattleReadView& battle, AbilityFxTracker& tracker, std::string_view status_bones,
                             const objects::GameObjectTypes* types, SimSnapshot& snap, const SnapshotTypeTable* table) {
    namespace ab_ns = tactical::abilities;
    if (!battle.ability_system() || !battle.combat_system()) return;  // a hand-built view: no ability visuals
    const ab_ns::AbilitySystem& ab = *battle.ability_system();
    const tactical::combat::CombatSystem& combat = *battle.combat_system();
    AbilityFxInput in;
    in.frame = battle.frame();
    // [port] the victim keeps no infector type: Infection_Particle of the first special that names one (vanilla: IG-88 only).
    std::string infection;
    for (uint32_t i = 0; const ab_ns::SpecialAbilityDesc* d = ab.special_desc(i); ++i)
        if (!d->infection_particle.empty()) {
            infection = d->infection_particle;
            break;
        }
    std::vector<ab_ns::AppliedSpecialView> applied;
    snap.jamming.heal_blobs.clear();
    snap.world_effects.clear();
    for (const SnapshotObject& o : snap.objects) {  // ascending id
        if ((o.flags & kSnapCorpse) != 0) continue;
        if (ab.has_object(o.id)) {
            ab.applied_specials(o.id, applied);
            for (const ab_ns::AppliedSpecialView& a : applied) {
                const ab_ns::SpecialAbilityDesc* d = ab.special_desc(a.special);
                if (!d) continue;
                // Earthquake / Telekinesis (§2.2), Leech_Shields (#1294): the target particle while the effect holds.
                special_target_states(*d, a.target, in.states);
                special_owner_states(*d, o.id, a.phase, in.states);  // #1294 Blast's charge effects on the caster
                // vis1 t08 Force_Healing range blob (§8): listed while the special runs; drawn when selected (heal_range_blobs).
                if (d->cls == ab_ns::SpecialClass::ForceHealing && !d->blob_material.empty() && d->heal_range > 0.0f) {
                    SnapshotJammer h;
                    h.id = o.id;
                    h.owner = o.owner;
                    h.radius = d->heal_range;
                    h.blob_material = d->blob_material;
                    for (size_t k = 0; k < 4; ++k) h.blob_color[k] = d->blob_color[k];
                    snap.jamming.heal_blobs.push_back(std::move(h));
                }
                // vis1 t08 Drain_Life (§5): one lightning per victim while the drain runs. #728 Force_Lightning (0x6fdc40 [M]):
                // one per victim from the caster's source bone while the FL_Attack cast plays (0x6fd880 ends it with the
                // clip). #1294: from the clip frame Start_Lightning_Frame_Number on (0x6fd880).
                const bool drain = d->cls == ab_ns::SpecialClass::DrainLife && !d->drain_effect.empty();
                const bool lightning = d->cls == ab_ns::SpecialClass::ForceLightning && !d->lightning_effect.empty() &&
                                       force_lightning_shows(ab.anim_type_at(o.id, battle.frame()),
                                                             ab.anim_clip_frame(o.id, battle.frame()), d->start_lightning_frame);
                if (drain || lightning) {
                    for (const ab_ns::ObjectId v : a.victims) {
                        const SnapshotObject* vo = snap.find(static_cast<objects::ObjectId>(v));
                        // The lightning kills its victims on the cast: its bolts reach the corpses while the clip plays.
                        if (!vo || (drain && (vo->flags & kSnapCorpse) != 0)) continue;
                        SnapshotBeam b;
                        b.kind = drain ? kBeamDrain : kBeamForceLightning;
                        b.owner = o.id;
                        b.target = vo->id;
                        b.frame = battle.frame();
                        const float z = types && vo->type < types->size() ? types->get_float(vo->type, "Ranged_Target_Z_Adjust") : 0.0f;
                        b.end_z_adjust = std::isfinite(z) ? z : 0.0f;
                        b.style.texture.clear();  // lightning only
                        b.style.lightning = drain ? d->drain_effect : d->lightning_effect;
                        b.style.start_bone = drain ? d->drain_source_bone : d->lightning_source_bone;
                        b.style.end_bone = drain ? d->drain_target_bone : d->lightning_target_bone;
                        snap.beams.push_back(std::move(b));
                    }
                }
            }
        }
        if (!combat.has_unit(o.id)) continue;
        // Infection (§7): while the victim's INFECTION behaviour is active (attached, not suspended).
        if (!infection.empty() && combat.infection_attached(o.id) && combat.infection_suspend_count(o.id) == 0)
            in.states.push_back({o.id, kEffectInfection, infection, std::string(status_bones)});
        // vis1 t08 Base_Shield_Penetration_Particle (§6): world-placed at the dome contact while the unit straddles a shield.
        // #76 t08: oriented as retail (the normal's angles with pitch + 90, shield_penetration_pose) and anchored to the
        // unit so it is drawn at the contact relative to the interpolated unit.
        // Not while the unit is fogged for the local player [port: retail's particle object fog rule not read].
        if (types && o.type < types->size() && (o.flags & kSnapFogHidden) == 0 &&
            combat.base_shield_straddled(o.id) != tactical::combat::kNoObject) {
            const std::string pen = trimmed(types->get_string(o.type, "Base_Shield_Penetration_Particle"));
            tactical::Vec3 point{}, normal{};
            if (!pen.empty() && types->resolve_name(pen) != objects::kNone && combat.base_shield_contact(o.id, point, normal)) {
                SimWorldEffect w;
                w.key = shield_penetration_key(o.id);
                w.asset = particle_asset(pen, table);
                w.position = Vec3{point.x - o.position.x, point.y - o.position.y, point.z - o.position.z};
                w.anchor = o.id;
                w.use_rotation = true;
                shield_penetration_pose(Vec3{normal.x, normal.y, normal.z}, w.rotation_deg);
                snap.world_effects.push_back(std::move(w));
            }
        }
    }
    // One-shots: the visual events after the last serial taken (a smaller newest serial: a new system, start over).
    const std::span<const ab_ns::AbilityVisualEvent> visuals = ab.visual_events();
    if (!visuals.empty() && visuals.back().serial < tracker.visual_serial) tracker.visual_serial = 0;
    for (const ab_ns::AbilityVisualEvent& v : visuals) {
        if (v.serial <= tracker.visual_serial) continue;
        tracker.visual_serial = v.serial;
        const ab_ns::SpecialAbilityDesc* d = ab.special_desc(v.special);
        if (!d) continue;
        AbilityFxInput::OneShot s;
        s.frame = v.frame;
        s.target = v.target;
        visual_particle(static_cast<uint8_t>(v.kind), *d, status_bones, s.particle, s.bones);
        // §1.2: a null or unknown particle type does nothing (vanilla HUGE_DUD).
        if (!particle_lifetime(types, s.particle, s.lifetime)) continue;
        in.shots.push_back(std::move(s));
    }
    // vis1 t08 Projectile_Stun_Spawn_Effect (§3): one per stun of a stun detonation, at the status bones (same cursor rule).
    const std::span<const tactical::combat::StunVisualEvent> stuns = combat.stun_visual_events();
    if (!stuns.empty() && stuns.back().serial < tracker.stun_serial) tracker.stun_serial = 0;
    for (const tactical::combat::StunVisualEvent& e : stuns) {
        if (e.serial <= tracker.stun_serial) continue;
        tracker.stun_serial = e.serial;
        if (!types || e.projectile >= combat.data().projectiles.size()) continue;
        const objects::TypeIndex pt = types->resolve_name(combat.data().projectiles[e.projectile].name);
        if (pt == objects::kNone) continue;
        AbilityFxInput::OneShot s;
        s.frame = e.frame;
        s.target = static_cast<objects::ObjectId>(e.victim);
        s.particle = trimmed(types->get_string(pt, "Projectile_Stun_Spawn_Effect"));
        s.bones = std::string(status_bones);
        if (!particle_lifetime(types, s.particle, s.lifetime)) continue;
        in.shots.push_back(std::move(s));
    }
    tracker.apply(in, snap, table);
}
#endif

void shield_penetration_pose(Vec3 n, float (&rot)[3]) {
    constexpr float kDeg = 57.295776f;
    float yaw = 0.0f;
    if (n.x != 0.0f || n.y != 0.0f) {  // 0x20acd0 leaves the yaw 0 when x and y are both equal
        yaw = std::atan2(n.y, n.x) * kDeg;
        if (yaw < 0.0f) yaw += 360.0f;
    }
    // the pitch only when z or x differs (otherwise 0)
    const float pitch = (n.z != 0.0f || n.x != 0.0f) ? -std::atan2(n.z, std::sqrt(n.x * n.x + n.y * n.y)) * kDeg : 0.0f;
    rot[0] = 0.0f;
    rot[1] = pitch + 90.0f;
    rot[2] = yaw;
}

}  // namespace alamo::render
