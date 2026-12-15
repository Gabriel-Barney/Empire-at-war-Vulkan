#include "tactical_battle_internal.hpp"
#include "alamo/core/frames.hpp"

namespace alamo::sim {

void TacticalBattle::hash(StateHasher& h) const {
    h.u32(frame_);
    h.boolean(finished_);
    h.i32(retreat_.side);
    h.u32(retreat_.deadline);
    h.boolean(retreat_.complete);
    if (!retreat_.land.empty()) {  // #84: only during a land retreat countdown
        h.u32(static_cast<uint32_t>(retreat_.land.size()));
        for (const objects::ObjectId id : retreat_.land) h.i32(id);
    }
    if (spawners_.used) {  // indigenous spawners and debris pieces (absent until one exists)
        h.u32(static_cast<uint32_t>(spawners_.scanned));
        h.u32(static_cast<uint32_t>(spawners_.sources.size()));
        for (const IndigenousSpawner& s : spawners_.sources) {
            h.i32(s.id);
            h.i32(s.state);
            h.u32(s.next);
            h.u32(static_cast<uint32_t>(s.spawned.size()));
            for (const objects::ObjectId id : s.spawned) h.i32(id);
        }
        h.u32(static_cast<uint32_t>(spawners_.debris.size()));
        for (const DebrisPiece& d : spawners_.debris) {
            h.i32(d.id);
            h.i32(d.particle);
            h.u32(d.expiry);
            h.f32(d.roll);
            h.f32(d.pitch);
            h.f32(d.yaw);
        }
    }
    if (!spawners_.indigenous.empty() || !spawners_.homes.empty()) {  // INDIGENOUS_UNIT objects and their homes
        h.u32(static_cast<uint32_t>(spawners_.indigenous.size()));
        for (const objects::ObjectId id : spawners_.indigenous) h.i32(id);
        h.u32(static_cast<uint32_t>(spawners_.homes.size()));
        for (const IndigenousHome& e : spawners_.homes) {
            h.i32(e.id);
            h.f32(e.home.x);
            h.f32(e.home.y);
            h.f32(e.home.z);
            h.f32(e.leash);
        }
    }
    if (retreat_.flight.state != 0) {  // the retreat jump-out flight (absent while none runs)
        h.u8(retreat_.flight.state);
        h.i32(retreat_.flight.counter);
        h.i32(retreat_.flight.release);
        h.i32(retreat_.flight.sound);
        h.i32(retreat_.flight.wait);
        h.u32(static_cast<uint32_t>(retreat_.flight.list.size()));
        for (const objects::ObjectId id : retreat_.flight.list) h.i32(static_cast<int32_t>(id));
    }
    for (const SkGarrison& g : production_state_.sk_garrisons) {  // a slot's re-delivery once armed (absent before)
        if (g.ids.empty()) {
            h.i32(g.player);
            h.i32(g.timer);
            h.u32(static_cast<uint32_t>(g.pending.size()));
        }
        // tru3 t05 review: the type list a Garrison_Upgrade_Ability changes during play (re-delivered later)
        h.u32(static_cast<uint32_t>(g.types.size()));
        for (const uint32_t t : g.types) h.u32(t);
    }
    if (victory_.cp_armed) {  // the domination timer (absent while not armed)
        h.i32(victory_.cp_timer);
        h.i32(victory_.cp_player);
    }
    if (victory_.declared || victory_.hold != 0 || !victory_.queue.empty()) {  // the victory monitor (absent while idle)
        h.boolean(victory_.declared);
        h.u8(victory_.declaration.type);
        h.i32(victory_.declaration.player);
        h.i32(victory_.countdown);
        h.i32(victory_.hold);
        h.u32(static_cast<uint32_t>(victory_.queue.size()));
        for (const auto& [type, player] : victory_.queue) {
            h.u8(type);
            h.i32(player);
        }
    }
    if (!contained_.empty()) {  // #758: the contained units (absent without any: battles hash as before)
        h.u8(0x46);
        h.u32(static_cast<uint32_t>(contained_.size()));
        for (const ContainedUnit& c : contained_) {
            h.u32(static_cast<uint32_t>(c.galactic));
            h.u32(static_cast<uint32_t>(c.flagship));
            h.i32(c.owner);
            h.u32(c.type);
            h.u8(static_cast<uint8_t>(c.state));
            h.f32(c.at.x);
            h.f32(c.at.y);
            h.f32(c.at.z);
            h.f32(c.face.x);
            h.f32(c.face.y);
            h.f32(c.face.z);
            h.u32(c.participant);
        }
    }
    for (size_t p = 0; p < fleet_state_.cohesion.size(); ++p)  // [port] fleet cohesion: only tight players (none: as before)
        if (fleet_state_.cohesion[p] != 0) {
            h.u8(0x43);
            h.u32(static_cast<uint32_t>(p));
        }
    if (!teams_.attack_blocks.empty()) {  // s78n t20 stage A (absent while none: space and older land states hash as before)
        h.u32(static_cast<uint32_t>(teams_.attack_blocks.size()));
        for (const AttackBlock& r : teams_.attack_blocks) {
            h.i32(r.mover);
            h.i32(r.target);
            h.u8(r.flags);
            h.u32(r.next);
            h.f32(r.gx);
            h.f32(r.gy);
            h.f32(r.ox);  // the last-observed point
            h.f32(r.oy);
            h.f32(r.oz);
            h.u32(r.retry);  // cmb2 t03
            h.i32(r.hp);     // cmb2 t04
        }
    }
    h.u32(deployment_.placed[0]);
    h.u32(deployment_.placed[1]);
    for (uint8_t s = 2; s < side_count(); ++s) h.u32(deployment_.placed[s]);  // only with more than two sides
    h.u32(static_cast<uint32_t>(parts_.size()));
    for (const Participant& p : parts_) {
        h.i32(p.galactic_id);
        h.boolean(p.deployed);
        h.u32(p.spawned);
        h.u32(p.alive);
    }
    h.u32(static_cast<uint32_t>(units_.size()));
    for (const Unit& u : units_) {
        h.i32(u.id);
        h.boolean(u.alive);
        h.boolean(u.retreated);
    }
    h.i32(result_.winner);
    h.u8(result_.victory);
    h.i32(result_.retreated);
    h.boolean(result_.starbase_destroyed);
    h.u32(static_cast<uint32_t>(result_.destroyed.size()));
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
    damage_tracking_.hash(h);
#else
    h.u32(0);  // empty DAMAGE_TRACKING store (same layout without engine/ai)
#endif
    if (fleet_state_.queue_used) hash_queues(h);  // [port: Gabriel] order queues (absent until an order was queued)
    if (fleet_state_.groups.used()) fleet_state_.groups.hash(h);  // [port] fleet groups (absent until a group was made; never with the switch off)
    s4_hash(h);                       // S4: garrisons / capture points (absent while none exist)
    if (bt_.used) bt_hash(h);         // battle host: pad units, HIJACK reserves, lead object, attrition (absent until used)
    if (!fighters_.records.empty()) {      // fighter formations (absent while none)
        h.u32(static_cast<uint32_t>(fighters_.records.size()));
        for (const FighterFormationRecord& r : fighters_.records) {
            h.i32(r.key);
            h.u8(r.flags);
            h.f32(r.goal.x);
            h.f32(r.goal.y);
            h.f32(r.goal.z);
            h.i32(r.goal_object);  // the auto blocks are hashed with the movement formation
        }
    }
    if (!land_formations_.records.empty()) {  // land formation records (absent while none: space and older land states as before)
        h.u8(0x4C);
        h.u32(static_cast<uint32_t>(land_formations_.records.size()));
        for (const LandFormationRecord& r : land_formations_.records) {
            h.i32(r.mover);
            h.u8(r.flags());  // #488: the same bytes as before the stack (blocks[0] and the auto block on top)
            h.f32(r.goal().x);
            h.f32(r.goal().y);
            h.f32(r.goal().z);
            h.i32(r.goal_object());
            h.i32(r.pushed());
            h.u32(r.next);
            h.f32(r.seen.x);
            h.f32(r.seen.y);
            h.f32(r.seen.z);
            if (r.wait) {  // #510: a state-6 wait (absent otherwise: the bytes as before)
                h.u8(6);
                h.u32(r.deadline);
            }
            // #489: a stack holding queued waypoints (0x08) adds every block (absent otherwise: the bytes as before)
            if (std::any_of(r.blocks.begin(), r.blocks.end(), [](const mv::FighterBlock& b) { return (b.flags & mv::kMoveFlagQueue) != 0; })) {
                h.u32(static_cast<uint32_t>(r.blocks.size()));
                for (const mv::FighterBlock& b : r.blocks) {
                    h.u8(b.kind);
                    h.i32(b.object);
                    h.i32(b.hard_point);
                    h.f32(b.point.x);
                    h.f32(b.point.y);
                    h.f32(b.facing);
                    h.f32(b.threat);
                    h.u8(b.flags);
                    h.u8(static_cast<uint8_t>((b.pushed ? 1 : 0) | (b.own_speed ? 2 : 0) | (b.loop ? 4 : 0)));
                }
            }
        }
    }
    if (!clash_.manager.empty()) clash_.manager.hash(h);  // running hero clashes (absent while none)
    if (!deployment_.cancelled_reinforcements.empty()) {
        h.u32(static_cast<uint32_t>(deployment_.cancelled_reinforcements.size()));
        for (uint32_t participant : deployment_.cancelled_reinforcements) h.u32(participant);
    }
    if (!deployment_.landings.empty()) {         // landing objects waiting for take-off (absent while none)
        h.u32(static_cast<uint32_t>(deployment_.landings.size()));
        for (const Landing& l : deployment_.landings) {
            h.i32(l.id);
            h.u8(l.state);
            h.u32(l.unloaded);
            h.u32(l.timer_start + l.timer_len);
            h.u32(l.remove_frame);
            h.u32(l.anim_start);  // the Land / Takeoff clip that gates states 1 and 3
            h.u32(l.anim_count);
            h.f32(l.anim_rate);
        }
    }
}

void TacticalBattle::hash_abilities(StateHasher& h) const {
    if (abilities_) abilities_->hash(h);
    if (combat_) combat_->hash_extended(h);
    if (movement_) movement_->hash_speed(h);
    h.u32(static_cast<uint32_t>(units_.size()));
    for (const Unit& u : units_) {
        h.u8(u.side);
        h.boolean(u.engines_offline);
    }
    h.u32(static_cast<uint32_t>(teams_.containers.size()));
    for (const Container& c : teams_.containers) {
        h.i32(c.id);
        h.u32(c.alive);
    }
    h.u32(static_cast<uint32_t>(visuals_.particles.size()));
    for (const TimedObject& p : visuals_.particles) {
        h.i32(p.id);
        h.u32(p.frame);
    }
    if (!visuals_.hit_particles.empty()) {  // #733 (absent while none)
        h.u32(static_cast<uint32_t>(visuals_.hit_particles.size()));
        for (const HitParticle& r : visuals_.hit_particles) {
            h.i32(r.id);
            h.i32(r.host);
        }
    }
    h.u32(static_cast<uint32_t>(visuals_.dummies.size()));
    for (const TimedObject& d : visuals_.dummies) {
        h.i32(d.id);
        h.u32(d.frame);
    }
    if (!visuals_.death_clones.empty()) {  // refixf t04 (absent while none)
        h.u32(static_cast<uint32_t>(visuals_.death_clones.size()));
        for (const TimedObject& c : visuals_.death_clones) {
            h.i32(c.id);
            h.u32(c.frame);
        }
    }
    if (!visuals_.spin_wrecks.empty()) spin_hash(h);  // #357 (absent while none)
    if (!visuals_.structure_turrets.empty()) structure_turret_hash(h);  // #1205 (absent while none)
    if (l1_.used) l1_hash(h);  // L1 systems (absent until a pack / jump / engine entry existed)
    if (pads_.used) pads_hash(h);  // Int-final: build pads (absent until a pad was used)
    if (!events_.oi_respawns.empty()) oi_hash(h);  // OI abilities: pending Tactical_Respawn creations (absent while none)
    if (hg_.used) hg_hash(h);  // hangars: carriers, launches, upgrade tech (absent until a carrier / upgrade existed)
}

}  // namespace alamo::sim
