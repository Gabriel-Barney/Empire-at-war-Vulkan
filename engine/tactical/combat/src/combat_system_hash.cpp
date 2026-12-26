#include "combat_system_internal.hpp"

namespace alamo::tactical::combat {

// ================================================================================================
// CRC
// ================================================================================================

void CombatSystem::hash_units(StateHasher& h) const {
    // SIMP sp6: tree hash, blocks of kCrcBlockItems hashed in parallel (same digest for any worker count)
    hash_blocks(h, static_cast<uint32_t>(units_.size()), [&](StateHasher& bh, uint32_t blk_first, uint32_t blk_last) {
        for (uint32_t blk_i = blk_first; blk_i < blk_last; ++blk_i) {
            const Unit& u = units_[blk_i];
            bh.i32(u.id);
            bh.u32(u.desc);
            bh.i32(u.owner);
            bh.u32(u.flags & ~kUnitHostMirrorFlags);  // the host mirrors are derived state
            bh.f32(u.health);
            bh.f32(u.shield);
            bh.u8(u.shield_depleted);
            bh.u32(u.shield_depleted_frame);
            bh.i32(u.shield_regen_countdown);
            bh.u32(u.next_scan);
            bh.i32(u.auto_target);
            bh.i32(u.ordered_target);
            bh.f32(u.target_score);
            bh.i32(u.weapon_cooldown);
            bh.i32(u.weapon_pulses);
            bh.u8(u.ability_active[0]);
            bh.u8(u.ability_active[1]);
            bh.u8(u.ever_hit);
            bh.u32(u.last_hit_frame);
            for (uint32_t b = 0; b < 5; ++b) {
                bh.f32(u.dmg_bucket[b]);
                bh.u32(u.dmg_second[b]);
            }
            bh.u32(u.hp_count);
            for (uint32_t i = 0; i < u.hp_count; ++i) {
                const Hardpoint& hp = hps_[u.hp_begin + i];
                bh.u32(hp.desc);
                bh.f32(hp.health);
                bh.i32(hp.cooldown);
                bh.i32(hp.pulses);
                bh.u8(hp.destroyed);
                bh.u8(hp.disabled);
                bh.i32(hp.target);
                bh.i32(hp.target_hp);
            }
        }
    });
}

void CombatSystem::hash_projectiles(StateHasher& h) const {
    h.u32(next_serial_);
    h.u32(static_cast<uint32_t>(projectiles_.size()));
    for (const Projectile& p : projectiles_) {
        h.u32(p.serial);
        h.u32(p.desc);
        h.i32(p.shooter);
        h.i32(p.owner);
        h.i32(p.target);
        h.i32(p.target_hp);
        h.f32(p.pos.x);
        h.f32(p.pos.y);
        h.f32(p.pos.z);
        h.f32(p.dir.x);
        h.f32(p.dir.y);
        h.f32(p.dir.z);
        h.f32(p.speed);
        h.f32(p.travelled);
        h.f32(p.max_travel);
        h.u32(p.spawn_frame);
        h.f32(p.damage);
        h.u16(p.damage_type);
        h.u8(p.kind);
    }
}

void CombatSystem::hash_modifiers(StateHasher& h) const {
    h.u32(static_cast<uint32_t>(player_mods_.size()));
    for (const ModifierSet& s : player_mods_) s.hash(h);
    h.u32(static_cast<uint32_t>(units_.size()));
    for (const Unit& u : units_) {
        h.i32(u.id);
        u.mods.hash(h);
    }
}

void CombatSystem::hash_delayed(StateHasher& h) const {
    h.u32(static_cast<uint32_t>(delayed_.size()));
    for (const Delayed& d : delayed_) {
        h.i32(d.victim);
        h.i32(d.frames);
        h.f32(d.amount);
        h.u16(d.damage_type);
        h.u8(d.kind);
        h.u8(d.source_is_projectile);
        h.i32(d.source);
        h.i32(d.projectile_desc);
        h.i32(d.hardpoint);
        h.i32(d.projectile_target);  // s78n t12
    }
}

void CombatSystem::hash_extended(StateHasher& h) const {
    h.u32(static_cast<uint32_t>(units_.size()));
    for (const Unit& u : units_) {
        h.i32(u.id);
        h.i32(u.ordered_hp);
        h.f32(u.energy);
        h.i32(u.energy_countdown);
        h.u8(u.burning);
        h.i32(u.burn_countdown);
        h.u32(u.ion_stun_end);
        h.u32(u.jammed_frame);
        h.u8(u.ever_jammed);
        h.u8(u.regen_blocked);
        h.f32(u.emitter_radius);
        // OI abilities
        h.i32(u.priority_override);
        if (u.stickiness != 0.0f) {  // TD +0x158 stickiness threshold (format unchanged at the spawn 0.0)
            h.u8(0x58);
            h.f32(u.stickiness);
        }
        if (u.sfx_ready != 0 || u.terrain_damage != 0.0f || u.terrain_next != 0 || u.terrain_delay != 0.0f) {
            h.u8(0x5B);  // SurfaceFX instances and the terrain damage timer (format unchanged at the spawn values)
            h.u8(u.sfx_ready);
            for (const uint8_t p : u.sfx_prev) h.u8(p);
            for (const uint8_t p : u.sfx_prev_more) h.u8(p);  // empty for every base FoC type
            h.f32(u.terrain_damage);
            h.u32(u.terrain_next);
            h.f32(u.terrain_delay);
        }
        h.u32(u.stun_end);
        h.u32(u.invuln_end);
        h.u32(u.emitter_entries);
        if (u.weapon_index != 0) {  // OI abilities: swapped weapons only (format unchanged otherwise)
            h.u8(0x24);
            h.i32(u.weapon_index);
        }
        if (u.weapon_bone != 0) {  // S8 t06 B4: the fire-bone cycle index (format unchanged at 0)
            h.u8(0x0A);
            h.u32(u.weapon_bone);
        }
        if (u.lob_pending || u.lob_charged || u.lob_stamp != 0) {  // fire-at-position order (format unchanged without)
            h.u8(0x37);
            h.f32(u.lob_point.x);
            h.f32(u.lob_point.y);
            h.f32(u.lob_point.z);
            h.u8(u.lob_pending);
            h.u8(u.lob_charged);
            h.u32(u.lob_stamp);
        }
        if (desc_of(u).lobbing_superweapon && desc_of(u).turret) {  // the lobbing turret's angles
            h.u8(0x3B);
            h.f32(u.lob_turret.pitch);
            h.f32(u.lob_turret.yaw);
        }
        if (u.tstate != 0) {  // targeting state TD +0x18 and its target (format unchanged at 0)
            h.u8(0x18);
            h.u8(u.tstate);
            h.i32(u.ttarget);
        }
        if (u.auto_hp >= 0) {  // refixf t06 round 3: the scan target's fixed hardpoint (format unchanged without one)
            h.u8(0x29);
            h.i32(u.auto_hp);
        }
        if (u.goal_target != kNoObject || u.aim_target != kNoObject || u.locked) {  // refixf t06 (format unchanged otherwise)
            h.u8(0x28);
            h.i32(u.goal_target);
            h.i32(u.goal_hp);
            h.i32(u.aim_target);
            h.i32(u.aim_hp);
            h.u8(u.locked);
        }
        if (u.infect_attached) {  // INFECTION behaviour state (format unchanged without one)
            h.u8(0x54);
            h.u32(u.infect_suspend);
            h.i32(u.infect_desc);
            h.i32(u.infect_player);
            h.i32(u.infect_source);
            h.i32(u.infect_left);  // cu8f t06
        }
        if (u.infect_seen != 0xFFFFFFFFu) {  // the spread counter on a candidate, once counted
            h.u8(0x55);
            h.u32(u.infect_seen);
            h.i32(u.infect_count);
        }
        // BASE_SHIELD state (generators only: add_unit sets the service frame) and the straddled shield
        if (u.bshield_state != 0 || u.bshield_next != 0 || u.bshield_off_stamp != 0) {
            h.u8(0x56);
            h.u8(u.bshield_state);
            h.u8(u.bshield_upgraded);
            h.u32(u.bshield_off_stamp);
            h.u32(u.bshield_next);
        }
        if (u.bshield_in != kNoObject) {
            h.u8(0x57);
            h.i32(u.bshield_in);
        }
        for (uint32_t i = 0; i < u.hp_count; ++i) {
            const Hardpoint& hp = hps_[u.hp_begin + i];
            h.i32(hp.opp_target);
            h.i32(hp.opp_hp);
            h.u32(hp.opp_next_scan);
            if (data_->hardpoints[hp.desc].turret && data_->hardpoints[hp.desc].turret_model) {  // r1b t10
                h.f32(hp.turret_pitch);
                h.f32(hp.turret_yaw);
            }
        }
    }
    h.u32(static_cast<uint32_t>(projectiles_.size()));
    for (const Projectile& p : projectiles_) {
        h.u32(p.serial);
        h.u32(p.jammed_frame);
        h.u8(p.ever_jammed);
        if (p.lob) {  // grenade flight state (absent for other shots: format unchanged)
            h.u8(0x33);
            h.f32(p.gravity);
            for (const Vec3& v : {p.launch, p.lob_dir}) {
                h.f32(v.x);
                h.f32(v.y);
                h.f32(v.z);
            }
            h.u8(p.stuck);
            if (p.stuck) {
                h.i32(p.stuck_to);
                h.f32(p.stuck_offset.x);
                h.f32(p.stuck_offset.y);
                h.f32(p.stuck_offset.z);
            }
        }
        if (p.fuse >= 0.0f) h.f32(p.fuse);  // OI abilities: armed bombs only
        if (p.rocket) {  // spline-rocket state (absent for other projectiles: format unchanged)
            h.u8(0x52);
            const Rocket* rk = find_rocket(p.serial);
            if (!rk) continue;
            h.u8(rk->planned);
            h.f32(rk->s);
            h.f32(rk->budget);
            for (const Vec3& v : {rk->fire_at, rk->launch, rk->last_vel}) {
                h.f32(v.x);
                h.f32(v.y);
                h.f32(v.z);
            }
            h.u32(static_cast<uint32_t>(rk->path.count()));
            for (const Vec3& v : rk->path.points()) {
                h.f32(v.x);
                h.f32(v.y);
                h.f32(v.z);
            }
            h.u32(static_cast<uint32_t>(rk->path.segments().size()));
            for (const RocketSpline::Segment& sg : rk->path.segments()) {
                for (const float c : sg.k) h.f32(c);
                h.f32(sg.length);
            }
            h.f32(rk->path.total());
            if (p.rocket == 2) h.i32(rk->thrower);  // cu8k t01
        }
    }
    // OI abilities: base-power entries, hardpoint repair lists (insertion order).
    h.u32(static_cast<uint32_t>(base_power_.size()));
    for (const auto& [pl, src] : base_power_) {
        h.i32(pl);
        h.i32(src);
    }
    if (!shield_upgrade_.empty()) {  // Base_Shield_Upgrade entries (format unchanged without one)
        h.u8(0x5A);
        h.u32(static_cast<uint32_t>(shield_upgrade_.size()));
        for (const ShieldUpgrade& e : shield_upgrade_) {
            h.i32(e.player);
            h.i32(e.source);
            h.u32(e.crc);  // tru3 t03
        }
    }
    h.u32(static_cast<uint32_t>(repairs_.size()));
    for (const Repairer& r : repairs_) {
        h.i32(r.unit);
        h.u32(r.hp);
        h.i32(r.player);
    }
    // Special-weapon hardpoint flags (player +0x2f0): hashed only once one is 0, so battles that never touch them keep
    // their bytes.
    bool any_off = false;
    for (const uint8_t f : sw_hp_enabled_) any_off = any_off || f == 0;
    if (any_off) {
        h.u32(0x5357u);  // tag
        for (const uint8_t f : sw_hp_enabled_) h.u8(f);
    }
}

void CombatSystem::register_extended_crc(CrcRegistry& registry, const std::string& prefix) const {
    registry.add(prefix + ".ext", [this](StateHasher& h) { hash_extended(h); });
}

void CombatSystem::register_crc(CrcRegistry& registry, const std::string& prefix) const {
    registry.add(prefix + ".units", [this](StateHasher& h) { hash_units(h); });
    registry.add(prefix + ".projectiles", [this](StateHasher& h) { hash_projectiles(h); });
    registry.add(prefix + ".modifiers", [this](StateHasher& h) { hash_modifiers(h); });
    registry.add(prefix + ".delayed", [this](StateHasher& h) { hash_delayed(h); });
}

}  // namespace alamo::tactical::combat
