#pragma once
// the test-only seam of TacticalBattle. The battle's public interface hands out read-only views of its inner
// systems; tests that drive them (activate an ability, reveal the fog, crush a unit) or call the test hooks go through
// this friend instead. Tests only: engine code never includes this header.
#include "alamo/sim/tactical_battle.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

struct TacticalBattleTestAccess {
    // #661: mark the running battle a sandbox story battle (BattleRequest::sandbox; the pad / upgrade persistence gates).
    static void set_sandbox(TacticalBattle& b, bool sandbox) { b.req_.sandbox = sandbox; }
    // #1841: the relation table (0 friendly, 1 enemy, 2 neutral)
    static int32_t relation(const TacticalBattle& b, int32_t p, int32_t q) { return b.bt_relation(p, q); }
    static bool owner_neutral(const TacticalBattle& b, int32_t p) { return b.bt_owner_neutral(p); }
    // #418: the BOMBARD_DELAY story reward's override (TacticalBattle::reward_bombard_delay; 0 = none)
    static float bombard_delay_override(const TacticalBattle& b) { return b.story_state_.bombard_delay_override; }
    static tactical::abilities::AbilitySystem& abilities(TacticalBattle& b) { return *b.abilities_; }
    // #699: the coordinator-system stop (0x4261f0) on one unit, as a kStopLeave StopOrder runs it
    static bool stop_leave(TacticalBattle& b, TacticalMode& mode, objects::ObjectId id) { return b.oi_stop_leave(mode, id); }
    // #487: the battle's special-weapon packs, mutable (a test restarts a new pack's charge: packs start ready).
    static tactical::abilities::SpecialWeaponSystem& special_weapons(TacticalBattle& b) { return b.l1_.weapons; }
    // #88: the battle's movement system, mutable (a test puts fighters in Dead_Stop, whose retail writer is untraced).
    static tactical::movement::MovementSystem& movement(TacticalBattle& b) { return *b.movement_; }
    // #952: the battle's combat system, mutable (a test clears the host-set hero clash pairs before a part read).
    static tactical::combat::CombatSystem& combat(TacticalBattle& b) { return *b.combat_; }
    // #755: Die on a battle unit between ticks, its events consumed as a script kill's (consume_kill_events)
    static void kill(TacticalBattle& b, TacticalMode& mode, objects::ObjectId id) {
        b.combat_->kill_unit(id, tactical::combat::kNoObject, tactical::combat::kKindNormal, b.frame_);
        if (b.bt_.synced_rng()) b.consume_kill_events(mode, *b.bt_.synced_rng());
    }
    // #757: the host of contained record `i` died now at its last transform (its contents turn Pending), as on a jump-out
    static void contents_host_died(TacticalBattle& b, size_t i) {
        if (i < b.contained_.size()) b.contents_host_died(b.contained_[i].flagship, b.contained_[i].at, b.contained_[i].face);
    }
    // #491: the land formation records, mutable (a test puts a block flag no port writer sets, 0x40).
    static std::vector<LandFormationRecord>& land_formations(TacticalBattle& b) { return b.land_formations_.records; }
    // #44 t01: a unit's DEPLOY_TROOPERS attachment (the walker and the bone index; kNoObjectId / -1 when free). False for
    // an unknown unit.
    static bool attachment(TacticalBattle& b, objects::ObjectId id, objects::ObjectId& to, int32_t& bone) {
        const TacticalBattle::Unit* u = b.unit_by_id(id);
        if (!u) return false;
        to = u->attached_to;
        bone = u->attach_bone;
        return true;
    }
    // #733: the hit particles turned to a hit normal or attached to their victim (TacticalBattle::visuals_.hit_particles).
    struct HitParticleView {
        objects::ObjectId id, host;
        Vec3 normal;
    };
    static std::vector<HitParticleView> hit_particles(const TacticalBattle& b) {
        std::vector<HitParticleView> out;
        for (const TacticalBattle::HitParticle& r : b.visuals_.hit_particles) out.push_back({r.id, r.host, r.normal});
        return out;
    }
    // The battle's fog, mutable (null when fog is off or the battle is not set up).
    static tactical::fog::FogOfWar* fog(TacticalBattle& b) { return b.fog_rw(); }
    // #90: the Redirect_Blaster facing order the battle installs as AbilityHost::face_direction.
    static void face_direction(TacticalBattle& b, objects::ObjectId id, tactical::Vec3 dir) { b.ab_face_direction(id, dir); }
    static ai::tactical::DamageTrackingStore& damage_tracking(TacticalBattle& b) { return b.damage_tracking_; }
    // CombatHooks::attack_idle on `id` and a clip play on the battle's animation world (TacticalBattle::test_*).
    static bool attack_idle(TacticalBattle& b, objects::ObjectId id, bool arg, SimRng& rng) { return b.test_attack_idle(id, arg, rng); }
    static bool play_clip(TacticalBattle& b, objects::ObjectId id, int32_t clip_type) { return b.test_play_clip(id, clip_type); }
    // `crusher` crushes `victim` now, as a movement crush event does.
    static bool crush(TacticalBattle& b, objects::ObjectId crusher, objects::ObjectId victim) { return b.test_crush(crusher, victim); }
    // #357: spin-away wreck `id`'s path control points (empty when V = 0) and travelled distance; false: no such wreck.
    static bool spin_wreck(const TacticalBattle& b, objects::ObjectId id, std::vector<Vec3>& pts, float& dist) {
        for (const TacticalBattle::SpinWreck& w : b.visuals_.spin_wrecks)
            if (w.id == id) {
                pts = w.pts;
                dist = w.dist;
                return true;
            }
        return false;
    }
    // #2307: trace registration from setup onwards. Drive a hangar launch without waiting for a carrier.
    using ArrivalStep = TacticalBattle::ArrivalStep;
    using ArrivalNote = TacticalBattle::ArrivalNote;
    static void set_arrival_trace(TacticalBattle& b, std::vector<ArrivalNote>* trace) { b.unit_trace_.arrivals = trace; }
    static std::vector<objects::ObjectId> launch(TacticalBattle& b, TacticalMode& mode, uint32_t company, std::span<const int32_t> members,
                                                 int32_t owner, Vec3 at, SimRng& rng) {
        std::vector<objects::ObjectId> ordered;
        b.hg_spawn_squadron(mode, static_cast<int32_t>(company), members, owner, at, {1, 0, 0}, true, rng, ordered);
        return ordered;
    }
    static objects::ObjectId launch_member(TacticalBattle& b, TacticalMode& mode, uint32_t company, uint32_t type, SimRng& rng) {
        const int32_t members[] = {static_cast<int32_t>(type)};
        const auto ordered = launch(b, mode, company, members, 1, {700, 1300, 0}, rng);
        return ordered.empty() ? objects::kNoObjectId : ordered.front();
    }
    // As in the Wingman request: attach another object of the same type to an existing team.
    static objects::ObjectId wingman(TacticalBattle& b, TacticalMode& mode, objects::ObjectId member, SimRng& rng) {
        const TacticalBattle::Unit* u = b.unit_by_id(member);
        if (!u || u->container >= b.teams_.containers.size()) return objects::kNoObjectId;
        const uint32_t team = u->container;
        objects::SpawnParams sp;
        sp.type = static_cast<objects::TypeIndex>(u->type);
        sp.owner = b.teams_.containers[team].owner;
        sp.position = mode.primary().position(u->h);
        sp.facing = mode.primary().facing(u->h);
        const auto h = mode.spawn(sp, 1.0f);
        if (!h || b.adopt_unit(mode, h, &rng, {TacticalBattle::ArrivalCause::Wingman, sp.owner, 1.0f, team}) == 0xFFFFFFFFu)
            return objects::kNoObjectId;
        return mode.primary().id(h);
    }
    // #2308: the activities an order can end, put on a unit directly where a public order would end another of them.
    static objects::ObjectId container_of(TacticalBattle& b, objects::ObjectId id) {
        const TacticalBattle::Unit* u = b.unit_by_id(id);
        return u && u->container < b.teams_.containers.size() ? b.teams_.containers[u->container].id : objects::kNoObjectId;
    }
    static void queue_order(TacticalBattle& b, objects::ObjectId id, const TacticalBattle::QueuedOrder& o) {
        (void)b.fleet_state_.enqueue(std::span<const objects::ObjectId>(&id, 1), o, [](objects::ObjectId) { return true; });
    }
    // `o` is next in the queue of a unit whose current queue order is done, and the queues advance
    static void start_queued(TacticalBattle& b, TacticalMode& mode, objects::ObjectId id, const TacticalBattle::QueuedOrder& o, SimRng& rng) {
        std::erase_if(b.fleet_state_.queues, [id](const auto& q) { return q.id == id; });
        queue_order(b, id, o);
        for (auto& q : b.fleet_state_.queues)
            if (q.id == id) {
                q.has_current = true;
                q.current = TacticalBattle::QueuedOrder::Kind::Ability;
            }
        b.advance_queues(mode, rng);
    }
    static bool approach_garrison(TacticalBattle& b, objects::ObjectId id, objects::ObjectId holder) {
        return b.garrison_.order_enter(id, holder);
    }
    static bool attacks_team(const TacticalBattle& b, objects::ObjectId id, objects::ObjectId team) {
        for (const auto& r : b.teams_.team_attacks)
            if (r.attacker == id && r.container == team) return true;
        return false;
    }
    static bool has_attack_block(const TacticalBattle& b, objects::ObjectId id, objects::ObjectId target) {
        for (const auto& r : b.teams_.attack_blocks)
            if (r.mover == id && r.target == target) return true;
        return false;
    }
    static bool stop_hold(TacticalBattle& b, TacticalMode& mode, objects::ObjectId id) { return b.oi_stop_hold(mode, id); }
    // the block of the unit's formation (its own or its squadron's) that names `target`, on land or in space
    static bool formation_names(const TacticalBattle& b, objects::ObjectId id, objects::ObjectId target) {
        std::span<const tactical::movement::FighterBlock> blocks;
        if (!b.space_) {
            if (const LandFormationRecord* r = b.land_formation(b.attack_mover(id))) blocks = r->blocks;
        } else if (const TacticalBattle::Unit* u = const_cast<TacticalBattle&>(b).unit_by_id(id)) {
            if (const auto* f = b.movement_->fighter_formation(b.fighter_key(*u))) blocks = f->blocks;
        }
        for (const auto& k : blocks)
            if (k.kind == tactical::movement::kFighterBlockObject && k.object == target) return true;
        return false;
    }
    // #819: the unit-removal trace (TacticalBattle::unit_trace_.removals; null detaches it), and the removal sites without a
    // public entry: the post-retreat of `player`'s side, and a garrison Killed event for an occupant with no combat entry.
    using RemovalStep = TacticalBattle::RemovalStep;
    using RemovalNote = TacticalBattle::RemovalNote;
    static void set_removal_trace(TacticalBattle& b, std::vector<RemovalNote>* trace) { b.unit_trace_.removals = trace; }
    static void complete_retreat(TacticalBattle& b, TacticalMode& mode, int32_t player) {
        const auto side = b.owner_side(player);
        b.remove_retreating(mode, side);
        b.retreat_.finish(b, b.side_player(side));
    }
    static bool board(TacticalBattle& b, TacticalMode& mode, objects::ObjectId holder, objects::ObjectId occupant) {
        const objects::ObjectStore& st = mode.primary();
        const objects::ObjectHandle hh = st.find(holder);
        if (!st.alive(hh) || !b.garrison_.board(occupant, holder, st.position(hh), b.frame_)) return false;
        b.s4_apply(mode);
        return true;
    }
    static bool garrison_kill(TacticalBattle& b, TacticalMode& mode, objects::ObjectId holder, objects::ObjectId occupant) {
        if (!board(b, mode, holder, occupant)) return false;
        const objects::ObjectStore& st = mode.primary();
        const objects::ObjectHandle hh = st.find(holder);
        if (b.combat_->has_unit(occupant)) (void)b.combat_->remove_unit(occupant);  // no combat entry: the direct removal
        b.garrison_.remove(holder, st.position(hh), st.facing(hh), b.frame_, true);  // the occupants die with the host
        b.s4_apply(mode);                                                           // Killed
        return true;
    }
    // a battle unit's flags (false: not a battle unit)
    static bool unit_flags(TacticalBattle& b, objects::ObjectId id, bool& alive, bool& retreated, bool& movable, bool& tracked) {
        const TacticalBattle::Unit* u = b.unit_by_id(id);
        if (!u) return false;
        alive = u->alive;
        retreated = u->retreated;
        movable = u->movable;
        tracked = u->tracked;
        return true;
    }
    // #221: the battle's-end removal of every death clone left (no Death_Explosions_End spawn).
    static void drop_death_clones(TacticalBattle& b, TacticalMode& mode) { b.remove_death_clones(mode, nullptr); }
    // the joint box half-extents of movement-backed land squad container `id`.
    static bool squad_joint_box(const TacticalBattle& b, const objects::ObjectStore& st, objects::ObjectId id, float& hx, float& hy) {
        return b.squad_joint_box(st, id, hx, hy);
    }
    // tst2 t03 (bkt1 coverage): the land attack staging 0x40e260 (attack_stage_goal), a land attack plan
    // (land_attack_order; returns the AttackPlan as an int) and the map extents the staging's search keeps inside.
    static Vec3 stage_goal(TacticalBattle& b, const TacticalMode& mode, std::span<const objects::ObjectId> ids, objects::ObjectId target,
                           Vec3 tp, size_t movers) {
        return b.attack_stage_goal(mode, ids, target, tp, movers);
    }
    static int land_attack_order(TacticalBattle& b, TacticalMode& mode, std::span<const objects::ObjectId> ids, objects::ObjectId target,
                                 Vec3 tp, uint8_t flags, SimRng& rng, bool guard) {
        return static_cast<int>(b.land_attack_order(mode, ids, target, tp, flags, false, rng, guard));
    }
    static tactical::Aabb map_extents(const TacticalBattle& b, const TacticalMode& mode) { return b.map_extents(mode); }
    // #156: the land terrain box map_extents caches at setup (nullopt: no terrain grid).
    static std::optional<tactical::Aabb> land_terrain_box(const terrain::Terrain& t) { return TacticalBattle::land_terrain_box(t); }
    // attack_target_unseen for battle unit `viewer` (false, false when it is not one).
    static void target_unseen(TacticalBattle& b, const objects::ObjectStore& st, objects::ObjectId viewer, objects::ObjectId target,
                              bool& hidden, bool& stealthed) {
        hidden = stealthed = false;
        if (const TacticalBattle::Unit* u = b.unit_by_id(viewer)) b.attack_target_unseen(st, *u, target, hidden, stealthed);
    }
    // #91: the last-observed point (AttackBlock::ox / oy / oz) of mover `mover`'s land attack block (false: no block).
    static bool attack_block_seen(const TacticalBattle& b, objects::ObjectId mover, Vec3& p) {
        for (const TacticalBattle::AttackBlock& r : b.teams_.attack_blocks)
            if (r.mover == mover) {
                p = Vec3{r.ox, r.oy, r.oz};
                return true;
            }
        return false;
    }
    // the 8 (x, y) points of object `h`'s fog multisample footprint.
    static void fog_footprint(const TacticalBattle& b, const objects::ObjectStore& st, objects::ObjectHandle h, float* xy16) {
        b.fog_footprint_samples(st, h, xy16);
    }
};

}  // namespace alamo::sim
