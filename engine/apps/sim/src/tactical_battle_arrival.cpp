#include "tactical_battle_internal.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

// The roster contains battle units. Dummy targets, death-clone obstacles and squad containers
// have their own lifetimes and never join units_.
struct TacticalBattle::ArrivalPolicy {
    enum class Motion { BeforeTeams, BeforeCombat, AfterRegistration, Fixed, Restore };
    Motion motion;
    bool map = false;
    bool damage_tracking = false;
    bool in_roster = false;  // place_member already put it in units_; the hangar adopts it before its range is read
    bool single_spawn = false;
};

TacticalBattle::ArrivalPolicy TacticalBattle::arrival_policy(ArrivalCause cause, bool member) {
    // #2307: preserve the order and owners characterised by alamo_sim_unit_arrival_tests. Only deployment
    // enables the AI damage tracker (the separate L1 damage-rate tracker runs on all new units). The reason
    // is unknown. Late movers miss the s4_register occupant check because they are still immobile then.
    using M = ArrivalPolicy::Motion;
    switch (cause) {
        case ArrivalCause::Deployment:  // deploy builds all movers before the team helper (0x2a5a60)
            return {.motion = M::BeforeTeams, .damage_tracking = true, .in_roster = true};
        case ArrivalCause::Map:  // §3.1: map units of any owner (#334) can move and may be third parties
            return {.motion = M::BeforeCombat, .map = true};
        case ArrivalCause::Pad:  // [port] pad objects are structures, never registered with movement
            return {.motion = M::Fixed};
        case ArrivalCause::Squadron:  // q6: no team type (e.g. Boba_Fett_Team_Land_MP) uses the single-unit locomotor gate
            return {.motion = member ? M::BeforeCombat : M::AfterRegistration};
        case ArrivalCause::Wingman:  // REPLENISH_WINGMEN adds a member to an existing team
            return {.motion = member ? M::BeforeCombat : M::Fixed};
        case ArrivalCause::Spawn:  // also self-registers SimpleSpace ships and checks stationary land mine obstacles
            return {.motion = M::AfterRegistration, .single_spawn = true};
        case ArrivalCause::GarrisonExit:  // already in combat. Zero yaw on re-entry remains unexplained.
            return {.motion = M::Restore};
    }
    return {.motion = M::Fixed};
}

mv::UnitDesc TacticalBattle::arrival_mover(uint32_t type) const {
    const objects::GameObjectTypes& types = catalog_->types();
    mv::UnitDesc md = mv::unit_desc_from_type(types, type);
    md.locomotor = mv::locomotor_kind_from_type(types, type, space_ ? mv::MoveMode::Space : mv::MoveMode::Land);  // REMAINING_GAPS §4.3-4.7
    return md;
}

void TacticalBattle::add_arrival_mover(const Unit& u, const ArrivalPolicy& p, Vec3 pos, Vec3 facing, mv::UnitDesc& md) {
    md.id = u.id;
    md.pos = {pos.x, pos.y};
    md.z = pos.z;
    if (p.motion != ArrivalPolicy::Motion::Restore) {
        md.yaw_deg = yaw_of(facing);
        md.owner = parts_[u.participant].owner;  // crush hostility
    }
    mv_type_extents(md, u.type);  // s78n t20
    arrival_note(md.id, ArrivalStep::Movement, md.owner);
    movement_->add_unit(md);
}

void TacticalBattle::add_arrival_mover(const Unit& u, const ArrivalPolicy& p, Vec3 pos, Vec3 facing) {
    mv::UnitDesc md = arrival_mover(u.type);
    add_arrival_mover(u, p, pos, facing, md);
}

void TacticalBattle::restore_garrison_mover(TacticalMode& mode, const Unit& u, Vec3 at, objects::ObjectId holder) {
    mv::UnitDesc md = arrival_mover(u.type);
    md.owner = mode.primary().owner(u.h);  // crush hostility. The participant keeps the owner the unit arrived with
    add_arrival_mover(u, arrival_policy(ArrivalCause::GarrisonExit), at, {}, md);
    (void)movement_->restore_deploy(u.id, frame_);  // s78n t26.1 review: deployed on entry -> deployed on exit
    s4_rejoin_squad(mode, u, at);
    // s78n t18 (MOVEMENT §5.3 "Garrison host id"): the host id lasts until the unit's next order - standing beside its
    // former host it forms no collision object with it (a squad: its container, s4_apply)
    if (holder != objects::kNoObjectId) (void)movement_->set_garrison_exit(u.id, holder);
}

void TacticalBattle::place_member(TacticalMode& mode, uint32_t pi, const objects::SpawnParams& sp,
                                  objects::ObjectHandle h, mv::UnitDesc& md) {
    Participant& P = parts_[pi];
    Unit u;
    u.id = mode.primary().id(h);
    u.h = h;
    u.participant = pi;
    u.type = sp.type;
    u.side = P.side;
    u.movable = mode.movable(h) && !P.starbase && !P.structure;
    const auto& ti = galaxy_->rules().types;
    u.power = u.type < ti.size() ? ti[u.type].ai_combat_power : 0.0f;
    if (u.movable) add_arrival_mover(u, arrival_policy(ArrivalCause::Deployment), sp.position, sp.facing, md);
    if (P.side < kMaxSides && u.movable && !P.reserve && !P.built && !stats_.start_placed[P.side]) {  // s78n t20 (stats only)
        stats_.start_placed[P.side] = true;
        stats_.first_start[P.side] = sp.position;
    }
    units_.push_back(u);
    ++P.spawned;
    ++P.alive;
    ++stats_.spawned;
    if (P.reserve) records_.story_reinforced_.push_back(u.id);  // L1/S4 wave 2b story hook (STORY_REINFORCE)
}

void TacticalBattle::register_members(TacticalMode& mode, size_t first, SimRng& rng) {
    const ArrivalPolicy policy = arrival_policy(ArrivalCause::Deployment);
    for (size_t i = first; i < units_.size(); ++i) {
        Unit& u = units_[i];
        const bool leader = i == first || units_[i - 1].container != u.container;
        register_arrival(mode, u, policy, rng, leader, 1.0f);
    }
}

TacticalBattle::Unit& TacticalBattle::register_arrival(TacticalMode& mode, Unit& u, const ArrivalPolicy& policy,
                                                        SimRng& rng, bool leader, float health) {
    tc::UnitSpawn cs;
    cs.id = u.id;
    cs.desc = desc_of(u.type);
    cs.owner = parts_[u.participant].owner;
    cs.health_fraction = std::clamp(health, 0.0f, 1.0f);
    cs.position = tv(mode.primary().position(u.h));
    cs.facing = tv(mode.primary().facing(u.h));
    // s78f t07 (TACTICAL_COMBAT §3.1.1 "Team targeting copies"): a land team member joins combat with its team (the
    // container's object id); the chunk's first member (list order, the lowest id, as slot 31's 0x4ec820) is the
    // team_leader standing in for the container, which is no combat unit here. This runs the TeamTargeting copy,
    // team scoring and the Take_Damage redirect / share and convert team rules. [port] Space squadrons keep their
    // FIGHTER_FLYING §4.10 B shared target and are not registered (no space team targeting service).
    if (!space_ && u.container != kNoContainer) {
        cs.team = static_cast<uint32_t>(teams_.containers[u.container].id);
        cs.team_leader = leader;
    }
    // s78g t06 (TACTICAL_COMBAT §3.6 step 2, no mode gate): a space squadron member still counts in its squadron for
    // the Take_Damage redirect / share rules (vanilla Luke_XWing in Red Squadron, TIE_Prototype in Vader's squadron).
    if (space_ && u.container != kNoContainer) cs.damage_team = static_cast<uint32_t>(teams_.containers[u.container].id);
    arrival_note(cs.id, ArrivalStep::Abilities, cs.owner);
    abilities_->add_unit(cs, cs.desc, frame_, rng, u.container != kNoContainer ? teams_.containers[u.container].id : tc::kNoObject);

    // Deployment already inserted the whole group in id order. Other arrivals historically read the
    // range before insertion and hangar adoption. Keep both orders even where the range happens to agree.
    const auto set_range = [this, &u] {
        arrival_note(u.id, ArrivalStep::Range);
        u.range = combat_->attack_range(u.id);
    };
    Unit* placed = &u;  // no step below adds to units_, so the pointer and the returned reference stay valid
    if (!policy.in_roster) {
        set_range();
        const auto it = std::lower_bound(units_.begin(), units_.end(), u.id, [](const Unit& a, objects::ObjectId v) { return a.id < v; });
        placed = &*units_.insert(it, u);
    }
    arrival_note(placed->id, ArrivalStep::Hangar);
    hg_adopt(*placed, rng);  // engine mode enter, SPAWN_SQUADRON add_carrier (attach order)
    if (policy.in_roster) {
        set_range();
    } else {
        ++stats_.spawned;
    }
    arrival_note(placed->id, ArrivalStep::Garrison);
    s4_register(mode, *placed);  // S4: garrison holder / occupant
    arrival_note(placed->id, ArrivalStep::SpecialWeapons);
    l1_register(mode, placed->h, static_cast<int32_t>(placed->type));  // L1 systems: special-weapon / TSW pack
    if (policy.damage_tracking && mode.primary().has_behavior(placed->h, kDamageTrackingBehavior)) {
        arrival_note(placed->id, ArrivalStep::DamageTracking);
        damage_tracking_.enable(placed->id, combat_->max_health(placed->id), combat_->max_shield_of(placed->id));
        placed->tracked = true;
        placed->dt_next = frame_;  // a new behaviour instance is due at once
    }
    return *placed;
}

uint32_t TacticalBattle::adopt_unit(TacticalMode& mode, objects::ObjectHandle h, SimRng* rng, const NewArrival& a) {
    objects::ObjectStore& st = mode.primary();
    if (!st.alive(h)) return 0xFFFFFFFFu;
    const uint32_t t = st.type(h);
    if (!rng || std::find(tables_state_.types_used.begin(), tables_state_.types_used.end(), t) == tables_state_.types_used.end()) {
        if (a.l1_props) adopt_object(mode, h);
        return 0xFFFFFFFFu;
    }
    if (!abilities_) return 0xFFFFFFFFu;
    const int32_t owner = a.owner;
    const uint32_t container = a.container;
    const bool member = container < teams_.containers.size();
    const ArrivalPolicy policy = arrival_policy(a.cause, member);
    Participant p;
    p.galactic_id = objects::kNoObjectId;
    p.owner = owner;
    p.type = t;
    p.side = owner_side(owner);
    p.deployed = true;
    p.built = true;
    p.map = policy.map;
    p.third = p.map && owner != req_.info.defender && owner != req_.info.attacker && p.side < 2;  // slots 2.. count
    p.pop = 0.0f;
    const auto& gt = galaxy_->rules().types;
    p.power = t < gt.size() ? gt[t].ai_combat_power : 0.0f;
    p.spawned = p.alive = 1;
    const auto pi = static_cast<uint32_t>(parts_.size());
    parts_.push_back(p);
    Unit u;
    u.id = st.id(h);
    u.h = h;
    u.participant = pi;
    u.type = t;
    u.side = p.side;
    u.movable = policy.motion == ArrivalPolicy::Motion::BeforeCombat && mode.movable(h);
    bool leader = false;  // the first member of an empty team leads it
    if (member) {
        u.container = container;
        leader = teams_.containers[container].alive == 0;
        ++teams_.containers[container].alive;
    }
    u.power = p.power;
    if (u.movable) add_arrival_mover(u, policy, st.position(h), st.facing(h));
    Unit& placed = register_arrival(mode, u, policy, *rng, leader, a.health);
    bt_.used = true;
    if (policy.motion != ArrivalPolicy::Motion::AfterRegistration || !movement_) return pi;

    // q6 land end chain: a launch without a container gets its mover here. Land production now goes
    // to the pool and lands through deploy (SKIRMISH_SETUP §3.1). Single scripted units keep their original pose.
    if (mode.movable(h) && catalog_->types().has_behavior(st.type(h), objects::BehaviorSet::Union, objects::beh::Locomotor)) {
        const Vec3 pos = policy.single_spawn ? a.pos : st.position(h);
        const Vec3 facing = policy.single_spawn ? a.facing : st.facing(h);
        add_arrival_mover(placed, policy, pos, facing);
        placed.movable = true;
        // cu8l t02 (CU8K_T02_T06_RE §3 rows 0x6a1f90 / 0x6a1d20, rules 1 / 8): a SimpleSpace ship created on its own (Lua
        // Spawn_Unit's single path 0x2bfdd0, ability spawns, respawns, survivors) registers itself at creation (0x625090):
        // no draw now, one space composition at the next step 10. [port] Land team containers are never made here.
        if (policy.single_spawn && space_ && mv_self_registers(t)) {
            const objects::ObjectId one[] = {u.id};
            (void)movement_->hold_from_birth(one);
        }
    } else if (policy.single_spawn && !space_) {
        // s78n t23 step 0 (MOVEMENT §5.4.5 item 2, t21 review item 2): a land object without a locomotor whose type is
        // IsDeathCloneObstacle with a UnitCollisionClass (FoC: Proximity_Mine, Infantry class) is a death-clone obstacle in
        // the land layer from its creation until it dies (the death / retreat removal drops it)
        register_clone_obstacle(mode, h, static_cast<int32_t>(t));
    }
    return pi;
}

}  // namespace alamo::sim
