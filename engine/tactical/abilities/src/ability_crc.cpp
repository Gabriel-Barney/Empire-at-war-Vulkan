#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"

#include <algorithm>

#include "alamo/core/dmath.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::tactical::abilities {

// ================================================================================================
// CRC
// ================================================================================================

void AbilitySystem::hash(StateHasher& h) const {
    h.u32(static_cast<uint32_t>(objs_.size()));
    for (const Obj& o : objs_) {
        h.i32(o.id);
        h.u32(o.desc);
        h.i32(o.owner);
        h.i32(o.container);
        h.u8(o.is_container);
        h.u8(o.dead);
        h.u32(static_cast<uint32_t>(o.members.size()));
        for (ObjectId m : o.members) h.i32(m);
        for (uint32_t t = 0; t < kAbilitySlots; ++t) {
            const uint8_t bits = static_cast<uint8_t>(o.active[t] | (o.autofire[t] << 1) | (o.behavior[t] << 2));
            if (bits) {
                h.u32(t);
                h.u8(bits);
            }
        }
        o.cd.hash(h);
        h.i32(o.pending_target);
        h.i32(o.pending_hp);
        h.u32(o.pending_crc);
        h.i32(o.pending_type);
        h.u32(o.nebula_frame);
        h.u32(o.force_frame);
        h.u32(o.ion_storm_frame);
        h.u8(o.locomotor_busy);
        h.u8(o.sap_disabled);
        h.u8(o.corrupted);
        h.u8(o.weapons_disabled);
        h.i32(o.garrison_count);
        h.u8(o.gravity_well_destroyed);
        h.u8(o.tractored);
        h.u8(o.interdicting);
        h.i32(o.immobilize);
        h.u8(o.stealthed);
        h.i32(o.stealth_frames);
        h.u32(o.last_detected);
        h.u8(o.bribed);
        for (size_t k = 0; k < 2; ++k) {
            h.i32(o.shot_target[k]);
            h.i32(o.shot_hp[k]);
            h.i32(o.shot_proj[k]);
        }
        h.u8(o.lucky_fired);
        h.u32(static_cast<uint32_t>(o.specials.size()));
        for (const SpecialState& sp : o.specials) {
            h.u32(sp.due);
            h.u8(sp.applied);
            h.u8(sp.fired);
            h.u8(sp.trigger);
            h.i32(sp.target);
            h.i32(sp.hp);
            h.i32(sp.frames);
            h.i32(sp.cooldown);
            // OI abilities: class state
            h.u32(sp.next);
            h.i32(sp.counter);
            h.u8(sp.phase);
            h.u8(sp.direct);
            h.u8(sp.aura);
            h.f32(sp.radius);
            h.f32(sp.value);
            h.f32(sp.point.x);
            h.f32(sp.point.y);
            h.f32(sp.point.z);
            h.u32(static_cast<uint32_t>(sp.victims.size()));
            for (ObjectId v : sp.victims) h.i32(v);
            if (sp.restore != kNoObject) {  // only while a cancelled effect waits (keeps the old digests)
                h.u32(0x52535452u);  // "RSTR"
                h.i32(sp.restore);
            }
        }
        // OI abilities: object state
        h.u32(o.heal_due);
        h.u32(static_cast<uint32_t>(o.autofire_map.size()));
        for (const auto& [c, v] : o.autofire_map) {
            h.u32(c);
            h.u8(v);
        }
        h.u32(o.hunt_due);
        h.u8(static_cast<uint8_t>(o.deployed | (o.spread << 1) | (o.self_destruct << 2) | (o.confused << 3) | (o.barrage << 4) |
                                  (o.stunned << 5) | (o.pending_direct << 6)));
        h.u32(o.confuse_end);
        h.i32(o.barrage_dummy);
        // REMAINING_GAPS §5.2: DEPLOY_TROOPERS data, only once used (keeps the digests of trooper-less states)
        if (o.troopers_deployed != 0 || !o.troopers.empty()) {
            h.u32(0x54525053u);  // "TRPS"
            h.i32(o.troopers_deployed);
            h.u32(static_cast<uint32_t>(o.troopers.size()));
            for (ObjectId t : o.troopers) h.i32(t);
            // the squad numbers (CU8F_T04_T06_RE §3.2)
            h.i32(o.squads_formed);
            for (const int32_t q : o.trooper_squads) h.i32(q);
        }
        // the timed DEPLOY_TROOPERS machine and the rope landing, only while running
        if (o.troop_state != 0 || o.rope_state != 0) {
            h.u32(0x45504f52u);  // "ROPE"
            h.u8(o.troop_state);
            h.u8(o.troop_deploy);
            h.u32(o.troop_end);
            h.u8(o.rope_state);
            h.u32(o.rope_end);
            h.f32(o.rope_z);
            h.i32(o.rope_owner);
        }
        if (o.cable_holds != 0) {  // cables holding a walker
            h.u32(0x4c424143u);  // "CABL"
            h.u8(o.cable_holds);
        }
        // gravity control field state, only for generators and slowed units (keeps the other digests)
        if (desc(o).gravity_field || o.in_gravity_field != 0 || !o.gravity_list.empty()) {
            h.u32(0x56415247u);  // "GRAV"
            h.u32(o.gravity_due);
            h.u8(o.gravity_on);
            h.u8(o.in_gravity_field);
            h.u32(static_cast<uint32_t>(o.gravity_list.size()));
            for (const ObjectId g : o.gravity_list) h.i32(g);
        }
        // the LURE data pack, only once used (keeps lure-less digests)
        if (o.lure_on != 0 || o.lure_pulses != 0 || o.lure_effect != kNoObject) {
            h.u32(0x4552554Cu);  // "LURE"
            h.u8(o.lure_on);
            h.i32(o.lure_pulses);
            h.u32(o.lure_next);
            h.i32(o.lure_effect);
        }
        // OI follow-up t01 / t04: the animation record and the lock pairs, only once set (keeps record-less digests)
        if (o.anim_type >= 0 || o.lock_flags != 0) {
            h.u32(0x4D494E41u);  // "ANIM"
            h.i32(o.anim_type);
            h.u32(o.anim_start);
            h.f32(o.anim_rate);
            h.f32(o.anim_end);
            h.u8(o.anim_loop);
            h.u8(o.anim_then);
            h.u8(o.lock_flags);
        }
    }
    // OI abilities: mines, player / source lists, remote bombs, the spawn serial
    h.u32(static_cast<uint32_t>(mines_.size()));
    for (const Mine& m : mines_) {
        h.u32(m.serial);
        h.i32(m.id);
        h.i32(m.owner);
        h.f32(m.pos.x);
        h.f32(m.pos.y);
        h.f32(m.pos.z);
        h.f32(m.trigger);
        h.u32(m.arm);
    }
    if (!buzz_.empty()) {  // hashed only while a cloud lives, so battles without one keep their CRCs
        h.u32(static_cast<uint32_t>(buzz_.size()));
        for (const BuzzCloud& c : buzz_) {
            h.u32(c.serial);
            h.i32(c.id);
            h.u32(c.end);
            h.f32(c.point.x);
            h.f32(c.point.y);
            h.f32(c.point.z);
        }
    }
    h.u32(static_cast<uint32_t>(player_entries_.size()));
    for (const PlayerEntry& e : player_entries_) {
        h.i32(e.player);
        h.u8(e.list);
        h.i32(e.category);
        h.f32(e.value);
        h.i32(e.source);
        h.u32(e.crc);
    }
    h.u32(static_cast<uint32_t>(source_entries_.size()));
    for (const SourceEntry& e : source_entries_) {
        h.i32(e.player);
        h.i32(e.source);
        h.u32(e.crc);
        h.u8(e.kind);
    }
    h.u32(static_cast<uint32_t>(remote_bombs_.size()));
    for (const RemoteBomb& b : remote_bombs_) {
        h.i32(b.player);
        h.u32(b.serial);
    }
    h.u32(spawn_serial_);
    h.u32(static_cast<uint32_t>(overrides_.size()));
    for (const PlayerOverride& p : overrides_) {
        h.i32(p.player);
        h.u32(p.crc);
        h.u8(p.enabled);
    }
    if (!type_overrides_.empty()) {  // §9.6 type overrides: only once one exists (older battles keep their bytes)
        h.u32(0x54594f56u);
        h.u32(static_cast<uint32_t>(type_overrides_.size()));
        for (const TypeOverride& t : type_overrides_) {
            h.i32(t.player);
            h.u32(t.desc);
            h.u32(t.crc);
            h.u8(t.enabled);
        }
    }
    // P4 tactical: bm_blocked_ is not hashed. It is a battle-start input, a pure function of the galactic purchases
    // (galactic CRC / save) and the battle tables, rebuilt by the host at setup; its effects are in the state above.
}

void AbilitySystem::register_crc(CrcRegistry& registry, const std::string& prefix, const std::string& combat_prefix) const {
    registry.add(prefix + ".objects", [this](StateHasher& h) { hash(h); });
    combat_->register_extended_crc(registry, combat_prefix);
}

}  // namespace alamo::tactical::abilities
