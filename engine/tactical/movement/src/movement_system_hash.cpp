#include "movement_system_internal.hpp"

namespace alamo::tactical::movement {

// ---------------------------------------------------------------- CRC
void MovementSystem::hash_units(StateHasher& h) const {
    h.u32(quota_used_);
    // SIMP sp6: tree hash, blocks of kCrcBlockItems hashed in parallel (same digest for any worker count)
    hash_blocks(h, static_cast<uint32_t>(units_.size()), [&](StateHasher& bh, uint32_t blk_first, uint32_t blk_last) {
        for (uint32_t blk_i = blk_first; blk_i < blk_last; ++blk_i) {
            const Unit& u = units_[blk_i];
            bh.i32(u.d.id);
            bh.f32(u.m.pos.x);
            bh.f32(u.m.pos.y);
            bh.f32(u.z);
            bh.f32(u.m.yaw);
            bh.f32(u.m.speed);
            bh.u8(static_cast<uint8_t>(u.m.state));
            bh.u32(u.m.next);
            bh.u32(static_cast<uint32_t>(u.m.path.size()));
            for (const V2& p : u.m.path) {
                bh.f32(p.x);
                bh.f32(p.y);
            }
            bh.boolean(u.has_goal);
            bh.boolean(u.need_path);
            if (u.space_plan.tries.done != 0) {  // #2217: a retry chain spread over ticks
                bh.u32(u.space_plan.tries.done);
                bh.f32(u.space_plan.tries.weight_dist);
                bh.f32(u.space_plan.tries.farthest);
            }
            if (u.space_plan.avoid != kSpaceDefaultMask) bh.u32(u.space_plan.avoid);
            if (u.need_path && cfg_.mode == MoveMode::Space) bh.u32(u.space_plan.since);
            bh.boolean(u.arrived);
            bh.f32(u.goal.x);
            bh.f32(u.goal.y);
            bh.u32(u.start_frame);
            bh.u32(u.pend);            // cu8j t01
            bh.boolean(u.adopted);     // cu8j t02
            // Unit::blocked_frames / replans are gone (the blocked-frames re-plan); mov1 t04 hashes the
            // approximation byte and countdown in their place (0 in space: the format and the space goldens are unchanged)
            bh.u32(u.near_end ? 1u : 0u);
            bh.u32(static_cast<uint32_t>(u.approx_countdown));
            bh.u32(u.path_change);  // s78n t18 (in the place of the dropped Unit::waits; 0 in space: the format is unchanged)
            bh.i32(u.check_countdown);
            // Unit::speed_cap / hold_until / nudge_frames are gone (the MovingVsMoving stand-in); their constants
            // keep the hash format (the space goldens do not move)
            bh.f32(3.0e38f);
            bh.u32(0);
            bh.u32(0);
            bh.boolean(u.following);
            bh.u32(u.path_start);
            bh.u32(static_cast<uint32_t>(u.wps.size()));
            for (const SpaceWaypoint& w : u.wps) {
                bh.f32(w.pos.x);
                bh.f32(w.pos.y);
                bh.f32(w.heading);
                bh.f32(w.time);
            }
            bh.boolean(u.turning);
            if (u.aturn != LocoState::None) {  // the arrival turn state, hashed only while a turn runs
                bh.u8(static_cast<uint8_t>(u.aturn));
                if (u.aturn_start) bh.u8(0xE9);  // a start turn in place
                bh.f32(u.aturn_rate);
                bh.i32(u.tclip);
                bh.u32(u.tclip_start);
                bh.f32(u.tclip_speed);
            }
            bh.f32(u.jiggle.x);  // OI tactical
            bh.f32(u.jiggle.y);
            bh.boolean(u.in_formation);
            if (u.d.team_container) {  // appended only for squad containers and their members
                bh.u8(0xC7);
                bh.boolean(u.laid_out);  // s78n t14
                bh.f32(u.lay_dir.x);
                bh.f32(u.lay_dir.y);
                bh.boolean(u.spread);
                bh.boolean(u.team_target);
                bh.boolean(u.coast);  // s78n t18
                bh.boolean(u.fturn);
                bh.boolean(u.path_started);
            }
            if (u.anchor >= 0) {
                bh.i32(u.anchor);
                bh.f32(u.tslot.x);
                bh.f32(u.tslot.y);
                bh.u32(u.tindex);
                bh.u8(u.recovery);  // the recovery state (was a bool)
                bh.u32(u.start_delay);  // s78n t14
            }
            if (u.exit_host >= 0) {  // the garrison-host gate of a unit that left, only while set
                bh.u8(0xE7);
                bh.i32(u.exit_host);
            }
            if (u.idle_due >= 0 || u.idle_drift) {  // #714: the idle drift state, only while set (FoC never sets it)
                bh.u8(0x5D);
                bh.i32(u.idle_due);
                bh.u8(u.idle_drift ? 1 : 0);
            }
            if (u.d.no_locomotor) {  // s78n t20 batch 1: an object without a locomotor (a death clone), only for such a unit
                bh.u8(0xD1);
                bh.boolean(u.d.death_clone_obstacle);
            }
            if (!u.m.frac.empty() || u.m.turn_done) {  // the order path's fractions / turn-done byte (land only)
                bh.u8(0xEA);
                bh.boolean(u.m.turn_done);
                bh.u32(static_cast<uint32_t>(u.m.frac.size()));
                for (const float f : u.m.frac) bh.f32(f);
            }
            // s78n t26 closing review (land only): a Walk_Transition unit's clip state, only while it is not the default
            if (u.m.wt_clip != -1 || u.m.wt_pos != 0.0f || u.m.wt_rate != 0.0f || u.m.wt_f4 != 0.0f || u.m.wt_f0 != 0.0f) {
                bh.u8(0x35);
                bh.i32(u.m.wt_clip);
                bh.f32(u.m.wt_pos);
                bh.f32(u.m.wt_rate);
                bh.f32(u.m.wt_f4);
                bh.f32(u.m.wt_f0);
            }
            // s78n t26.4 (land only): the coast vector, the previous tick's position and an unstarted order path
            if (u.m.last_dir.x != 0.0f || u.m.last_dir.y != 0.0f || u.prev_pos.x != 0.0f || u.prev_pos.y != 0.0f || !u.m.started) {
                bh.u8(0xEB);
                bh.f32(u.m.last_dir.x);
                bh.f32(u.m.last_dir.y);
                bh.f32(u.prev_pos.x);
                bh.f32(u.prev_pos.y);
                bh.boolean(u.m.started);
            }
            if (u.hover != 0 || u.hover_off != 0.0f) {  // the hover state, only once it left the ground
                bh.u8(0xE8);
                bh.u8(u.hover);
                bh.f32(u.hover_off);
            }
            if (!u.around.empty()) {  // the top path's id list (decision step 3), only while any
                bh.u8(0xD7);
                bh.u32(u.around_frame);
                bh.u32(static_cast<uint32_t>(u.around.size()));
                for (const ObjectId id : u.around) bh.i32(id);
            }
            if (u.form_id != 0 || u.self_arrive) {  // the formation of the last land order (land only)
                bh.u8(0xF7);
                bh.u32(u.form_id);
                bh.f32(u.form_slot.x);
                bh.f32(u.form_slot.y);
                bh.boolean(u.self_arrive);
                if (u.self_arrive) {  // s78n t20 F5
                    bh.f32(u.self_goal.x);
                    bh.f32(u.self_goal.y);
                }
            }
            if (!u.lane.empty()) {  // s78p: a lane the next plan takes
                bh.u8(0x1A);
                bh.u32(static_cast<uint32_t>(u.lane.size()));
                for (const V2 p : u.lane) {
                    bh.f32(p.x);
                    bh.f32(p.y);
                }
                bh.f32(u.lane_d);
                if (u.lane_z != 0.0f) bh.f32(u.lane_z);  // bkm1 t06
            }
            if (!u.lane.empty() || u.slot_on) {  // the slot shape the plan / the walk reads
                bh.u8(0x1B);
                bh.boolean(u.slot_on);
                bh.f32(u.mslot.left);
                bh.u32(static_cast<uint32_t>(u.mslot.shift.size()));
                for (size_t k = 0; k < u.mslot.shift.size(); ++k) {
                    bh.f32(u.mslot.shift[k]);
                    bh.u32(k < u.mslot.entry.size() ? u.mslot.entry[k] : 0u);
                }
                bh.u32(static_cast<uint32_t>(u.mslot.entry_left.size()));
                for (const float e : u.mslot.entry_left) bh.f32(e);
                bh.f32(u.mslot.depth);
                bh.f32(u.mslot.rot_full);
                bh.f32(u.mslot.rot_start);
                bh.f32(u.mslot.rot_rate);
                bh.f32(u.mslot.end_shift);
                bh.f32(u.mslot.stop.x);
                bh.f32(u.mslot.stop.y);
            }
            if (u.lp.secondary) {  // bkm1 t08 (land only): the secondary yaw of a UseSecondaryFacing unit
                bh.u8(0xED);
                bh.f32(u.m.yaw2);
            }
            if (u.m.end_z != 0.0f) {  // bkm1 t06 (land only): a stored last-waypoint height
                bh.u8(0xEC);
                bh.f32(u.m.end_z);
                bh.f32(u.m.end_at.x);
                bh.f32(u.m.end_at.y);
            }
            if (u.atk_rho > 0.0f || u.atk_form != 0) {  // the attack block of a land attack order (land only)
                bh.u8(0xA5);
                bh.f32(u.atk_theta);
                bh.f32(u.atk_rho);
                bh.u32(u.atk_form);
                bh.i32(u.atk_target);
            }
            if (u.pushed) {  // hashed only while a top record (collision-owned, or #715's form-up lead-in) is on the stack
                if (u.push_flee) bh.u8(0x07);  // s78n t14 part B: a crush-flee path (kind 7)
                bh.u32(u.push_next);
                bh.u32(u.push_turn_done ? 1u : 0u);  // the record's turn-done byte (in the place of push_turn_first)
                bh.u32(static_cast<uint32_t>(u.push_path.size()));
                for (const V2& p : u.push_path) {
                    bh.f32(p.x);
                    bh.f32(p.y);
                }
                bh.u32(static_cast<uint32_t>(u.push_frac.size()));  // the record's speed fractions
                for (const float f : u.push_frac) bh.f32(f);
                bh.u8(u.push_kind);  // the record's kind, owner, weight, resume index and hold tags
                bh.u8(u.push_weight);
                bh.u32(u.push_owner);
                bh.u32(u.push_resume);
                bh.u32(static_cast<uint32_t>(u.push_tags.size()));
                for (const HoldTag& t : u.push_tags) {
                    bh.u32(t.index);
                    bh.i32(t.obstacle);
                    bh.f32(t.pt.x);
                    bh.f32(t.pt.y);
                    bh.f32(t.dir.x);
                    bh.f32(t.dir.y);
                }
            }
        }
    });
    h.u32(static_cast<uint32_t>(crush_.size()));  // OI tactical
    for (const CrushEvent& e : crush_) {
        h.i32(e.crusher);
        h.i32(e.victim);
    }
    if (!push_kills_.empty()) {  // s78n t20 batch 1: the death clones a push killed this tick, only while any
        h.u8(0xD2);
        h.u32(static_cast<uint32_t>(push_kills_.size()));
        for (const ObjectId id : push_kills_) h.i32(id);
    }
    if (!formation_attacks_.empty()) {  // the formation attack blocks of this tick, only while any
        h.u32(static_cast<uint32_t>(formation_attacks_.size()));
        for (const FormationAttack& e : formation_attacks_) {
            h.i32(e.mover);
            h.i32(e.target);
        }
    }
    if (!deploy_kept_.empty()) {  // s78n t26.1 review: the kept deploy states of garrisoned units, only while any exists
        h.u8(0xDC);
        h.u32(static_cast<uint32_t>(deploy_kept_.size()));
        for (const DeployKeep& k : deploy_kept_) {
            h.i32(k.id);
            h.u8(static_cast<uint8_t>(k.deploy));
            h.u8(k.walk_deployed ? 1 : 0);
            h.i32(k.dclip);
            h.f32(k.dclip_pos);
        }
    }
    if (!parked_.empty()) {  // s78n review: parked squad members (garrisoned), appended only while any exists
        h.u8(0xC8);
        h.u32(static_cast<uint32_t>(parked_.size()));
        for (const LandTeamSlot& p : parked_) {
            h.i32(p.member);
            h.i32(p.container);
            h.u32(p.tindex);
            h.f32(p.slot.x);
            h.f32(p.slot.y);
            h.f32(p.off.x);  // s78n t14
            h.f32(p.off.y);
            h.f32(p.hx);  // s78n t18 review: the absent member's entry data (the joint box and the rate read them)
            h.f32(p.hy);
            h.f32(p.max_speed);
            h.f32(p.decel);
        }
    }
    if (cfg_.mode == MoveMode::Land) coll_.hash(h);  // S7 collision layer (land only: the space format is unchanged)
    hash_special(h);  // §4.2-4.7: appended only when used (the format is unchanged otherwise)
    hash_fighters(h);  // FIGHTER_FLYING: appended only with space fighters / squadrons
    hash_deploy(h);    // appended only while a Walk is in a deploy state / has a deploy clip
    hash_turrets(h);   // appended only when a Deploys unit has a TURRET
}

void MovementSystem::register_crc(CrcRegistry& registry, const std::string& name) const {
    registry.add(name, [this](StateHasher& h) { hash_units(h); });
    registry.add(name + ".grid", [this](StateHasher& h) { grid_.hash(h); });
    registry.add(name + ".space", [this](StateHasher& h) {
        space_.hash(h);
        if (fgrids_.built) fgrids_.hash(h);  // FIGHTER_FLYING §5: cell membership (only once the grids exist)
    });
}

void MovementSystem::hash_speed(StateHasher& h) const {
    h.u32(static_cast<uint32_t>(units_.size()));
    for (const Unit& u : units_) {
        h.i32(u.d.id);
        h.f32(u.speed_factor);
        h.f32(u.path_lag);
        if (u.speed_override >= 0.0f) {  // OI abilities: only while overridden
            h.u8(0x29);
            h.f32(u.speed_override);
        }
        if (u.cohesion_speed < kInf) {  // [port] fleet cohesion: only while capped (loose moves hash as before)
            h.u8(0x43);
            h.f32(u.cohesion_speed);
        }
        if (u.cohesion_group != 0) {  // [port] #157: only in a tight group (loose moves hash as before)
            h.u8(0x47);
            h.u32(u.cohesion_group);
        }
    }
}

void MovementSystem::register_speed_crc(CrcRegistry& registry, const std::string& name) const {
    registry.add(name, [this](StateHasher& h) { hash_speed(h); });
}

namespace bo3split {

void hash_f3(StateHasher& h, F3 v) {
    h.f32(v.x);
    h.f32(v.y);
    h.f32(v.z);
}
void hash_att(StateHasher& h, FAttitude o) {
    h.f32(o.roll);
    h.f32(o.pitch);
    h.f32(o.yaw);
}
void hash_cell(StateHasher& h, FighterCell c) {
    h.i32(c.i);
    h.i32(c.j);
}
void hash_target(StateHasher& h, const FighterTarget& t) {
    h.i32(t.id);
    h.boolean(t.point);
    h.i32(t.hard_point);
    hash_f3(h, t.pos);
    h.f32(t.radius);
    h.boolean(t.dying);
    h.boolean(t.hidden);
}
}  // namespace bo3split

void MovementSystem::hash_fighters(StateHasher& h) const {
    uint32_t n = 0;
    for (const Unit& u : units_)
        if (is_fighter(u)) ++n;
    if (n == 0 && squads_.empty() && fevents_.empty()) return;  // unchanged format without fighters
    h.u32(0x46474854u);                                         // "FGHT"
    h.u32(n);
    for (const Unit& u : units_) {
        if (!is_fighter(u)) continue;
        const FighterState& f = u.fs;
        h.i32(u.d.id);
        hash_f3(h, f.b.p);
        hash_f3(h, f.b.v);
        hash_att(h, f.b.o);
        h.boolean(f.b.loop);
        hash_f3(h, f.dest);
        hash_att(h, f.stored);
        h.u32(f.idx);
        hash_cell(h, f.dog);
        hash_cell(h, f.park);
        h.i32(f.lock);
        h.u32(f.lock_start);
        h.u32(f.lock_frames);
        h.i32(f.hold);
        hash_target(h, f.target);
        h.i32(f.squad);
    }
    h.u32(static_cast<uint32_t>(squads_.size()));
    for (const FighterSquad& s : squads_) {
        h.i32(s.id);
        h.u32(static_cast<uint32_t>(s.members.size()));
        for (ObjectId m : s.members) h.i32(m);
        for (const F3& sl : s.slots) hash_f3(h, sl);
        h.f32(s.tolerance);
        h.f32(s.error);
        hash_f3(h, s.spread);
        hash_cell(h, s.dog);
        hash_cell(h, s.park);
        hash_f3(h, s.dest);
        hash_target(h, s.target);
        if (!s.guard_follow) h.u8(0x47);  // only when not following (format unchanged otherwise)
    }
    h.u32(static_cast<uint32_t>(fevents_.size()));
    for (const FighterEvent& e : fevents_) {
        h.u8(static_cast<uint8_t>(e.kind));
        h.i32(e.who);
        h.i32(e.target);
    }
    if (!fforms_.empty()) {  // s78f t02 (replaces S7 t37's "GRDD")
        h.u32(0x46464F52u);  // "FFOR"
        h.u32(static_cast<uint32_t>(fforms_.size()));
        for (const FighterFormation& g : fforms_) {
            h.i32(g.key);
            h.u32(static_cast<uint32_t>(g.blocks.size()));
            for (const FighterBlock& b : g.blocks) {
                h.u8(b.kind);
                h.i32(b.object);
                h.i32(b.hard_point);
                h.f32(b.point.x);
                h.f32(b.point.y);
                h.f32(b.facing);
                h.f32(b.threat);
                h.u8(b.flags);
                h.boolean(b.pushed);
                h.boolean(b.own_speed);
                h.boolean(b.loop);
            }
            h.u8(g.state);
            h.f32(g.goal.x);
            h.f32(g.goal.y);
            h.u32(g.next);
            h.f32(g.speed);
            h.boolean(g.single_arrived);
            h.boolean(g.follow);
        }
    }
}

}  // namespace alamo::tactical::movement
