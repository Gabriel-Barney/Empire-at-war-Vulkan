#include "movement_system_internal.hpp"
#include "alamo/core/crc_dump.hpp"

namespace alamo::tactical::movement {

// ---------------------------------------------------------------- CRC
void MovementSystem::hash_units(StateHasher& h) const {
    crc_fields(h, [&](auto fields) {
        fields.item("movement", 0);
        fields.u32("quota_used", planning_.land_quota_used);
        if (planning_.space_flight == Flight::Steered) fields.boolean("fleet_steered", true);
        fields.blocks("units", static_cast<uint32_t>(units_.size()), [&](auto block, uint32_t blk_first, uint32_t blk_last) {
            for (uint32_t blk_i = blk_first; blk_i < blk_last; ++blk_i) {
                const Unit& u = units_[blk_i];
                block.item("object", u.d.id);
                block.i32("id", u.d.id);
                block.f32("position.x", u.m.pos.x);
                block.f32("position.y", u.m.pos.y);
                block.f32("position.z", u.z);
                block.f32("m.yaw", u.m.yaw);
                block.f32("m.speed", u.m.speed);
                block.u8("m.state", static_cast<uint8_t>(u.m.state));
                block.u32("m.next", u.m.next);
                block.u32("m.path_count", static_cast<uint32_t>(u.m.path.size()));
                for (const V2& p : u.m.path) {
                    block.f32("m.path.x", p.x);
                    block.f32("m.path.y", p.y);
                }
                block.boolean("has_goal", u.has_goal);
                block.boolean("need_path", u.need_path);
                if (u.space_plan.tries.done != 0) {  // #2217: a retry chain spread over ticks
                    block.u32("space_plan.tries.done", u.space_plan.tries.done);
                    block.f32("space_plan.tries.weight_dist", u.space_plan.tries.weight_dist);
                    block.f32("space_plan.tries.farthest", u.space_plan.tries.farthest);
                }
                if (u.space_plan.avoid != kSpaceDefaultMask) block.u32("space_plan.avoid", u.space_plan.avoid);
                if (u.need_path && cfg_.mode == MoveMode::Space) block.u32("space_plan.since", u.space_plan.since);
                block.boolean("arrived", u.arrived);
                block.f32("goal.x", u.goal.x);
                block.f32("goal.y", u.goal.y);
                if (const V2 asked = order_goal(u); !(asked == u.goal)) {  // #2620
                    block.f32("space_plan.asked.x", asked.x);
                    block.f32("space_plan.asked.y", asked.y);
                }
                block.u32("start_frame", u.start_frame);
                block.u32("pend", u.pend);            // cu8j t01
                block.boolean("adopted", u.adopted);     // cu8j t02
                // Unit::blocked_frames / replans are gone (the blocked-frames re-plan); mov1 t04 hashes the
                // approximation byte and countdown in their place (0 in space: the format and the space goldens are unchanged)
                block.u32("near_end", u.near_end ? 1u : 0u);
                block.u32("approx_countdown", static_cast<uint32_t>(u.approx_countdown));
                block.u32("path_change", u.path_change);  // s78n t18 (in the place of the dropped Unit::waits; 0 in space: the format is unchanged)
                block.i32("check_countdown", u.check_countdown);
                // Unit::speed_cap / hold_until / nudge_frames are gone (the MovingVsMoving stand-in); their constants
                // keep the hash format (the space goldens do not move)
                block.f32("speed_cap", 3.0e38f);
                block.u32("hold_until", 0);
                block.u32("nudge_frames", 0);
                block.boolean("following", u.following);
                block.u32("path_start", u.path_start);
                block.u32("wps_count", static_cast<uint32_t>(u.wps.size()));
                for (const SpaceWaypoint& w : u.wps) {
                    block.f32("w.pos.x", w.pos.x);
                    block.f32("w.pos.y", w.pos.y);
                    block.f32("w.heading", w.heading);
                    block.f32("w.time", w.time);
                }
                block.boolean("turning", u.turning);
                if (u.aturn != LocoState::None) {  // the arrival turn state, hashed only while a turn runs
                    block.u8("aturn", static_cast<uint8_t>(u.aturn));
                    if (u.aturn_start) block.u8("aturn_start", 0xE9);  // a start turn in place
                    block.f32("aturn_rate", u.aturn_rate);
                    block.i32("tclip", u.tclip);
                    block.u32("tclip_start", u.tclip_start);
                    block.f32("tclip_speed", u.tclip_speed);
                }
                block.f32("jiggle.x", u.jiggle.x);  // OI tactical
                block.f32("jiggle.y", u.jiggle.y);
                block.boolean("in_formation", u.in_formation);
                if (u.d.team_container) {  // appended only for squad containers and their members
                    block.u8("team_container", 0xC7);
                    block.boolean("laid_out", u.laid_out);  // s78n t14
                    block.f32("lay_dir.x", u.lay_dir.x);
                    block.f32("lay_dir.y", u.lay_dir.y);
                    block.boolean("spread", u.spread);
                    block.boolean("team_target", u.team_target);
                    block.boolean("coast", u.coast);  // s78n t18
                    block.boolean("fturn", u.fturn);
                    block.boolean("path_started", u.path_started);
                }
                if (u.anchor >= 0) {
                    block.i32("anchor", u.anchor);
                    block.f32("tslot.x", u.tslot.x);
                    block.f32("tslot.y", u.tslot.y);
                    block.u32("tindex", u.tindex);
                    block.u8("recovery", u.recovery);  // the recovery state (was a bool)
                    block.u32("start_delay", u.start_delay);  // s78n t14
                }
                if (u.exit_host >= 0) {  // the garrison-host gate of a unit that left, only while set
                    block.u8("exit_host_tag", 0xE7);
                    block.i32("exit_host", u.exit_host);
                }
                if (u.idle_due >= 0 || u.idle_drift) {  // #714: the idle drift state, only while set (FoC never sets it)
                    block.u8("idle_tag", 0x5D);
                    block.i32("idle_due", u.idle_due);
                    block.u8("idle_drift", u.idle_drift ? 1 : 0);
                }
                if (u.d.no_locomotor) {  // s78n t20 batch 1: an object without a locomotor (a death clone), only for such a unit
                    block.u8("no_locomotor", 0xD1);
                    block.boolean("d.death_clone_obstacle", u.d.death_clone_obstacle);
                }
                if (!u.m.frac.empty() || u.m.turn_done) {  // the order path's fractions / turn-done byte (land only)
                    block.u8("frac_tag", 0xEA);
                    block.boolean("m.turn_done", u.m.turn_done);
                    block.u32("m.frac_count", static_cast<uint32_t>(u.m.frac.size()));
                    for (const float f : u.m.frac) block.f32("m.frac", f);
                }
                // s78n t26 closing review (land only): a Walk_Transition unit's clip state, only while it is not the default
                if (u.m.wt_clip != -1 || u.m.wt_pos != 0.0f || u.m.wt_rate != 0.0f || u.m.wt_f4 != 0.0f || u.m.wt_f0 != 0.0f) {
                    block.u8("walk_transition_tag", 0x35);
                    block.i32("m.wt_clip", u.m.wt_clip);
                    block.f32("m.wt_pos", u.m.wt_pos);
                    block.f32("m.wt_rate", u.m.wt_rate);
                    block.f32("m.wt_f4", u.m.wt_f4);
                    block.f32("m.wt_f0", u.m.wt_f0);
                }
                // s78n t26.4 (land only): the coast vector, the previous tick's position and an unstarted order path
                if (u.m.last_dir.x != 0.0f || u.m.last_dir.y != 0.0f || u.prev_pos.x != 0.0f || u.prev_pos.y != 0.0f || !u.m.started) {
                    block.u8("coast_tag", 0xEB);
                    block.f32("m.last_dir.x", u.m.last_dir.x);
                    block.f32("m.last_dir.y", u.m.last_dir.y);
                    block.f32("prev_pos.x", u.prev_pos.x);
                    block.f32("prev_pos.y", u.prev_pos.y);
                    block.boolean("m.started", u.m.started);
                }
                if (u.hover != 0 || u.hover_off != 0.0f) {  // the hover state, only once it left the ground
                    block.u8("hover_tag", 0xE8);
                    block.u8("hover", u.hover);
                    block.f32("hover_off", u.hover_off);
                }
                if (!u.around.empty()) {  // the top path's id list (decision step 3), only while any
                    block.u8("around_tag", 0xD7);
                    block.u32("around_frame", u.around_frame);
                    block.u32("around_count", static_cast<uint32_t>(u.around.size()));
                    for (const ObjectId id : u.around) block.i32("around", id);
                }
                if (u.form_id != 0 || u.self_arrive) {  // the formation of the last land order (land only)
                    block.u8("form_tag", 0xF7);
                    block.u32("form_id", u.form_id);
                    block.f32("form_slot.x", u.form_slot.x);
                    block.f32("form_slot.y", u.form_slot.y);
                    block.boolean("self_arrive", u.self_arrive);
                    if (u.self_arrive) {  // s78n t20 F5
                        block.f32("self_goal.x", u.self_goal.x);
                        block.f32("self_goal.y", u.self_goal.y);
                    }
                }
                if (!u.lane.empty()) {  // s78p: a lane the next plan takes
                    block.u8("lane_tag", 0x1A);
                    block.u32("lane_count", static_cast<uint32_t>(u.lane.size()));
                    for (const V2 p : u.lane) {
                        block.f32("lane.x", p.x);
                        block.f32("lane.y", p.y);
                    }
                    block.f32("lane_d", u.lane_d);
                    if (u.lane_z != 0.0f) block.f32("lane_z", u.lane_z);  // bkm1 t06
                }
                if (!u.lane.empty() || u.slot_on) {  // the slot shape the plan / the walk reads
                    block.u8("slot_tag", 0x1B);
                    block.boolean("slot_on", u.slot_on);
                    block.f32("mslot.left", u.mslot.left);
                    block.u32("mslot.shift_count", static_cast<uint32_t>(u.mslot.shift.size()));
                    for (size_t k = 0; k < u.mslot.shift.size(); ++k) {
                        block.f32("mslot.shift", u.mslot.shift[k]);
                        block.u32("mslot.entry", k < u.mslot.entry.size() ? u.mslot.entry[k] : 0u);
                    }
                    block.u32("mslot.entry_left_count", static_cast<uint32_t>(u.mslot.entry_left.size()));
                    for (const float e : u.mslot.entry_left) block.f32("mslot.entry_left", e);
                    block.f32("mslot.depth", u.mslot.depth);
                    block.f32("mslot.rot_full", u.mslot.rot_full);
                    block.f32("mslot.rot_start", u.mslot.rot_start);
                    block.f32("mslot.rot_rate", u.mslot.rot_rate);
                    block.f32("mslot.end_shift", u.mslot.end_shift);
                    block.f32("mslot.stop.x", u.mslot.stop.x);
                    block.f32("mslot.stop.y", u.mslot.stop.y);
                }
                if (u.lp.secondary) {  // bkm1 t08 (land only): the secondary yaw of a UseSecondaryFacing unit
                    block.u8("secondary", 0xED);
                    block.f32("m.yaw2", u.m.yaw2);
                }
                if (u.m.end_z != 0.0f) {  // bkm1 t06 (land only): a stored last-waypoint height
                    block.u8("end_z_tag", 0xEC);
                    block.f32("m.end_z", u.m.end_z);
                    block.f32("m.end_at.x", u.m.end_at.x);
                    block.f32("m.end_at.y", u.m.end_at.y);
                }
                if (u.atk_rho > 0.0f || u.atk_form != 0) {  // the attack block of a land attack order (land only)
                    block.u8("attack_tag", 0xA5);
                    block.f32("atk_theta", u.atk_theta);
                    block.f32("atk_rho", u.atk_rho);
                    block.u32("atk_form", u.atk_form);
                    block.i32("atk_target", u.atk_target);
                }
                if (u.pushed) {  // hashed only while a top record (collision-owned, or #715's form-up lead-in) is on the stack
                    if (u.push_flee) block.u8("push_flee", 0x07);  // s78n t14 part B: a crush-flee path (kind 7)
                    block.u32("push_next", u.push_next);
                    block.u32("push_turn_done", u.push_turn_done ? 1u : 0u);  // the record's turn-done byte (in the place of push_turn_first)
                    block.u32("push_path_count", static_cast<uint32_t>(u.push_path.size()));
                    for (const V2& p : u.push_path) {
                        block.f32("push_path.x", p.x);
                        block.f32("push_path.y", p.y);
                    }
                    block.u32("push_frac_count", static_cast<uint32_t>(u.push_frac.size()));  // the record's speed fractions
                    for (const float f : u.push_frac) block.f32("push_frac", f);
                    block.u8("push_kind", u.push_kind);  // the record's kind, owner, weight, resume index and hold tags
                    block.u8("push_weight", u.push_weight);
                    block.u32("push_owner", u.push_owner);
                    block.u32("push_resume", u.push_resume);
                    block.u32("push_tags_count", static_cast<uint32_t>(u.push_tags.size()));
                    for (const HoldTag& t : u.push_tags) {
                        block.u32("t.index", t.index);
                        block.i32("t.obstacle", t.obstacle);
                        block.f32("t.pt.x", t.pt.x);
                        block.f32("t.pt.y", t.pt.y);
                        block.f32("t.dir.x", t.dir.x);
                        block.f32("t.dir.y", t.dir.y);
                    }
                }
            }
        });
        fields.item("movement", 0);
        fields.u32("crush_count", static_cast<uint32_t>(crush_.size()));  // OI tactical
        uint32_t crush = 0;
        for (const CrushEvent& e : crush_) {
            fields.item("crush", crush++);
            fields.i32("crusher", e.crusher);
            fields.i32("victim", e.victim);
        }
        if (!push_kills_.empty()) {  // s78n t20 batch 1: the death clones a push killed this tick, only while any
            fields.item("movement", 0);
            fields.u8("push_kills_tag", 0xD2);
            fields.u32("push_kills_count", static_cast<uint32_t>(push_kills_.size()));
            for (const ObjectId id : push_kills_) fields.i32("push_kill", id);
        }
        if (!formation_attacks_.empty()) {  // the formation attack blocks of this tick, only while any
            fields.item("movement", 0);
            fields.u32("formation_attacks_count", static_cast<uint32_t>(formation_attacks_.size()));
            uint32_t attack = 0;
            for (const FormationAttack& e : formation_attacks_) {
                fields.item("formation_attack", attack++);
                fields.i32("mover", e.mover);
                fields.i32("target", e.target);
            }
        }
        if (!deploy_kept_.empty()) {  // s78n t26.1 review: the kept deploy states of garrisoned units, only while any exists
            fields.item("movement", 0);
            fields.u8("deploy_kept_tag", 0xDC);
            fields.u32("deploy_kept_count", static_cast<uint32_t>(deploy_kept_.size()));
            for (const DeployKeep& k : deploy_kept_) {
                fields.item("deploy_kept", k.id);
                fields.i32("id", k.id);
                fields.u8("deploy", static_cast<uint8_t>(k.deploy));
                fields.u8("walk_deployed", k.walk_deployed ? 1 : 0);
                fields.i32("dclip", k.dclip);
                fields.f32("dclip_pos", k.dclip_pos);
            }
        }
        if (!parked_.empty()) {  // s78n review: parked squad members (garrisoned), appended only while any exists
            fields.item("movement", 0);
            fields.u8("parked_tag", 0xC8);
            fields.u32("parked_count", static_cast<uint32_t>(parked_.size()));
            for (const LandTeamSlot& p : parked_) {
                fields.item("parked", p.member);
                fields.i32("member", p.member);
                fields.i32("container", p.container);
                fields.u32("tindex", p.tindex);
                fields.f32("slot.x", p.slot.x);
                fields.f32("slot.y", p.slot.y);
                fields.f32("off.x", p.off.x);  // s78n t14
                fields.f32("off.y", p.off.y);
                fields.f32("hx", p.hx);  // s78n t18 review: the absent member's entry data (the joint box and the rate read them)
                fields.f32("hy", p.hy);
                fields.f32("max_speed", p.max_speed);
                fields.f32("decel", p.decel);
            }
        }
        if (cfg_.mode == MoveMode::Land) coll_.hash(h);  // S7 collision layer (land only: the space format is unchanged)
        hash_special(h);  // §4.2-4.7: appended only when used (the format is unchanged otherwise)
        hash_fighters(h);  // FIGHTER_FLYING: appended only with space fighters / squadrons
        hash_deploy(h);    // appended only while a Walk is in a deploy state / has a deploy clip
        hash_turrets(h);   // appended only when a Deploys unit has a TURRET
    });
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

void MovementSystem::hash_fighters(StateHasher& h) const {
    crc_fields(h, [&](auto fields) {
        uint32_t n = 0;
        for (const Unit& u : units_)
            if (is_fighter(u)) ++n;
        if (n == 0 && squads_.empty() && fevents_.empty()) return;  // unchanged format without fighters
        fields.item("movement", 0);
        fields.u32("fighter_tag", 0x46474854u);                                         // "FGHT"
        fields.u32("fighter_count", n);
        const auto target = [&](const FighterTarget& t) {
            fields.i32("target.id", t.id);
            fields.boolean("target.point", t.point);
            fields.i32("target.hard_point", t.hard_point);
            fields.f32("target.pos.x", t.pos.x);
            fields.f32("target.pos.y", t.pos.y);
            fields.f32("target.pos.z", t.pos.z);
            fields.f32("target.radius", t.radius);
            fields.boolean("target.dying", t.dying);
            fields.boolean("target.hidden", t.hidden);
        };
        for (const Unit& u : units_) {
            if (!is_fighter(u)) continue;
            const FighterState& f = u.fs;
            fields.item("fighter", u.d.id);
            fields.i32("id", u.d.id);
            fields.f32("position.x", f.b.p.x);
            fields.f32("position.y", f.b.p.y);
            fields.f32("position.z", f.b.p.z);
            fields.f32("velocity.x", f.b.v.x);
            fields.f32("velocity.y", f.b.v.y);
            fields.f32("velocity.z", f.b.v.z);
            fields.f32("orientation.roll", f.b.o.roll);
            fields.f32("orientation.pitch", f.b.o.pitch);
            fields.f32("orientation.yaw", f.b.o.yaw);
            fields.boolean("loop", f.b.loop);
            fields.f32("dest.x", f.dest.x);
            fields.f32("dest.y", f.dest.y);
            fields.f32("dest.z", f.dest.z);
            fields.f32("stored.roll", f.stored.roll);
            fields.f32("stored.pitch", f.stored.pitch);
            fields.f32("stored.yaw", f.stored.yaw);
            fields.u32("idx", f.idx);
            fields.i32("dog.i", f.dog.i);
            fields.i32("dog.j", f.dog.j);
            fields.i32("park.i", f.park.i);
            fields.i32("park.j", f.park.j);
            fields.i32("lock", f.lock);
            fields.u32("lock_start", f.lock_start);
            fields.u32("lock_frames", f.lock_frames);
            fields.i32("hold", f.hold);
            target(f.target);
            fields.i32("squad", f.squad);
        }
        fields.item("movement", 0);
        fields.u32("squads_count", static_cast<uint32_t>(squads_.size()));
        for (const FighterSquad& s : squads_) {
            fields.item("squad", s.id);
            fields.i32("id", s.id);
            fields.u32("members_count", static_cast<uint32_t>(s.members.size()));
            for (ObjectId m : s.members) fields.i32("member", m);
            for (const F3& sl : s.slots) {
                fields.f32("slot.x", sl.x);
                fields.f32("slot.y", sl.y);
                fields.f32("slot.z", sl.z);
            }
            fields.f32("tolerance", s.tolerance);
            fields.f32("error", s.error);
            fields.f32("spread.x", s.spread.x);
            fields.f32("spread.y", s.spread.y);
            fields.f32("spread.z", s.spread.z);
            fields.i32("dog.i", s.dog.i);
            fields.i32("dog.j", s.dog.j);
            fields.i32("park.i", s.park.i);
            fields.i32("park.j", s.park.j);
            fields.f32("dest.x", s.dest.x);
            fields.f32("dest.y", s.dest.y);
            fields.f32("dest.z", s.dest.z);
            target(s.target);
            if (!s.guard_follow) fields.u8("no_guard_follow", 0x47);  // only when not following (format unchanged otherwise)
        }
        fields.item("movement", 0);
        fields.u32("fevents_count", static_cast<uint32_t>(fevents_.size()));
        uint32_t index = 0;
        for (const FighterEvent& e : fevents_) {
            fields.item("fighter_event", index++);
            fields.u8("kind", static_cast<uint8_t>(e.kind));
            fields.i32("who", e.who);
            fields.i32("target", e.target);
        }
        if (!fforms_.empty()) {  // s78f t02 (replaces S7 t37's "GRDD")
            fields.item("movement", 0);
            fields.u32("formation_tag", 0x46464F52u);  // "FFOR"
            fields.u32("fforms_count", static_cast<uint32_t>(fforms_.size()));
            for (const FighterFormation& g : fforms_) {
                fields.item("fighter_formation", g.key);
                fields.i32("key", g.key);
                fields.u32("blocks_count", static_cast<uint32_t>(g.blocks.size()));
                for (const FighterBlock& b : g.blocks) {
                    fields.u8("block.kind", b.kind);
                    fields.i32("block.object", b.object);
                    fields.i32("block.hard_point", b.hard_point);
                    fields.f32("block.point.x", b.point.x);
                    fields.f32("block.point.y", b.point.y);
                    fields.f32("block.facing", b.facing);
                    fields.f32("block.threat", b.threat);
                    fields.u8("block.flags", b.flags);
                    fields.boolean("block.pushed", b.pushed);
                    fields.boolean("block.own_speed", b.own_speed);
                    fields.boolean("block.loop", b.loop);
                }
                fields.u8("state", g.state);
                fields.f32("goal.x", g.goal.x);
                fields.f32("goal.y", g.goal.y);
                fields.u32("next", g.next);
                fields.f32("speed", g.speed);
                fields.boolean("single_arrived", g.single_arrived);
                fields.boolean("follow", g.follow);
            }
        }
    });
}

}  // namespace alamo::tactical::movement
