#include "battle_hooks.hpp"
#include "tactical_battle_internal.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/sim/battle_tables.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

void TacticalBattle::consume_events(TacticalMode& mode, SimRng& rng) {
    objects::ObjectStore& store = mode.primary();
    // #360 / #382 / #402: events_.consumed is kUnread from the combat tick (abilities_combat); each step below marks its list read
    // a. damage events -> DAMAGE_TRACKING (call order, before the deaths disable the victims).
    // A1_READINGS §7 [H; M flag names]: amount = the actual hull + shield loss (shield absorbed + hull damage; a hit
    // routed to a hard point changes neither), recorded only when > 0 and only for DAMAGE_TRACKING victims. A per-attacker
    // entry needs the source type's Is_Valid_Target (+0x6b) and Collidable_By_Projectile_Living (+0x41); its key is the
    // source's TEAM parent when it has one. §30.2 [H]: the hull part is the clamped loss (hullBefore - max(0, hullAfter),
    // 0 when the cannot-die restore ran), so the killing hit records at most the remaining hull. [port] The running total /
    // last-damage frame (+0x8 / +0x50) are not kept (nothing reads them yet).
    {
        const objects::GameObjectTypes& dtypes = catalog_->types();
        for (const tc::DamageEvent& e : combat_->damage_events()) {
            if (e.source == tc::kNoObject || !damage_tracking_.tracks(static_cast<int32_t>(e.victim))) continue;
            const float amount = e.absorbed + (e.hardpoint < 0 ? e.hull_lost : 0.0f);
            if (!(amount > 0.0f)) continue;
            const objects::ObjectHandle sh = store.find(static_cast<objects::ObjectId>(e.source));
            if (!store.alive(sh)) continue;
            const objects::TypeIndex st = store.type(sh);
            if (st >= dtypes.size() || !dtypes.get(st, objects::tags::Is_Valid_Target) || !dtypes.get(st, objects::tags::Collidable_By_Projectile_Living))
                continue;
            auto key = static_cast<int32_t>(e.source);
            if (const Unit* su = unit_by_id(static_cast<objects::ObjectId>(e.source)); su && su->container != 0xFFFFFFFFu &&
                                                                                       teams_.containers[su->container].team)
                key = static_cast<int32_t>(teams_.containers[su->container].id);
            damage_tracking_.record(static_cast<int32_t>(e.victim), key, amount);
        }
    }
    // b. projectile detonations -> PARTICLE objects: detonation particle, then the synced hit pick.
    for (const tc::HitEvent& e : combat_->hit_events()) {
        if (e.projectile_desc >= tables_state_.data->projectiles.size()) continue;
        const ProjectileVisuals& pv = tables_state_.data->projectiles[e.projectile_desc];
        const Vec3 at = sv(e.position);
        if (e.victim == tc::kNoObject) {  // tru1 t08 (TRU1_A_RE_ANSWERS B1 / B2): ground hit or expiry, no fallback
            spawn_particle(mode, e.ground ? pv.ground : pv.lifetime, at, e.owner);
            continue;
        }
        const int32_t det = e.absorbed ? pv.absorbed : (e.armor_reduced && pv.armor_reduced >= 0 ? pv.armor_reduced : pv.detonation);
        // #733 (0x4c73d0 [H]): an absorbed hit's particles face the hit normal, minus the projectile's LastKnownVelocity
        // [port: no struck-mesh normal]; Particle_Attach_To_Collision types stick to the victim (place_hit_particle).
        const objects::ObjectHandle vh = store.find(e.victim);
        const Vec3 normal{-e.travel.x, -e.travel.y, -e.travel.z};
        const Vec3* turn = e.absorbed ? &normal : nullptr;
        place_hit_particle(store, spawn_particle(mode, det, at, e.owner), vh, at, turn);
        hooks_->anim_hit(e, pv.flinch_intensity);  // R3 anim: flinch
        if (e.pick < 0 || !store.exists(vh)) continue;
        if (const UnitVisuals* vis = visuals_of_type(static_cast<uint32_t>(store.type(vh)))) {
            const std::vector<int32_t>& list = e.absorbed ? vis->shield_hit : vis->hit;
            if (static_cast<size_t>(e.pick) < list.size())
                place_hit_particle(store, spawn_particle(mode, list[static_cast<size_t>(e.pick)], at, store.owner(vh)), vh, at, turn);
        }
    }
    // c. hardpoint destructions: Death_Explosion_Particles, then Death_Breakoff_Prop (each an id).
    for (const tc::HardpointEvent& e : combat_->hardpoint_events()) consume_hardpoint_event(mode, e);
    events_.consumed.hardpoints = static_cast<uint32_t>(combat_->hardpoint_events().size());
    // before the deaths take their objects away: SELF_DESTRUCT creates its object, then its user dies (0x630c20)
    spawn_ability_objects(mode);
    // d. deaths: destroy, death clone object, one Death_Explosions entry (synced pick, #358).
    for (const tc::DeathEvent& d : combat_->deaths()) process_death(mode, d, rng);
    events_.consumed.deaths = static_cast<uint32_t>(combat_->deaths().size());
    release_contents(mode, rng);  // #755: the contents of the hosts that died (here or since the last pass)
    // e. damaged smoke (render attachment).
    for (const tc::SmokeEvent& e : combat_->smoke_events()) {
        const objects::ObjectHandle h = store.find(e.id);
        if (!store.exists(h)) continue;
        const UnitVisuals* vis = visuals_of_type(static_cast<uint32_t>(store.type(h)));
        visuals_.effects.push_back({e.id, vis ? vis->smoke : std::string(), e.percent, frame_});
        ++stats_.smoke;
    }
    // f. ability events.
    records_.engines_restarted_.clear();
    for (const ta::AbilityEvent& e : abilities_->events()) {
        ++stats_.ability_events;
        if (e.kind == ta::AbilityEventKind::Activated) {
            ++stats_.activations;
            records_.story_generics_.push_back({"activate_deployed_ability", -1});  // STY1 t03 (0x4b4d70 case 1) [port: every activation]
        }
        if (e.kind == ta::AbilityEventKind::EnginesOffline)
            if (Unit* u = unit_by_id(e.id)) {
                engine_loops_.engines_offline(e.id, frame_);  // §3.3: both engine loops off
                if (e.value == 1) {  // destroyed: Locomotor_Set_Engines(destroyed = 1), permanent
                    u->engines_offline = true;
                    l1_engines_destroyed(e.id);
                } else {  // disabled by the station-upgrade copy: EngineControl::disable(id, -1) (HARDPOINT_DISABLED §9.1)
                    l1_.disable_engines(e.id, -1.0f, frame_);
                }
            }
        if (e.kind == ta::AbilityEventKind::EnginesOnline)
            if (Unit* u = unit_by_id(e.id)) {  // an ENGINE hardpoint repaired to max (0x393980 -> 0x554640)
                l1_.repair_engines(e.id, frame_);
                u->engines_offline = false;
                records_.engines_restarted_.push_back(e.id);
                engine_loops_.engines_online(e.id, frame_);  // §3.3: idle loop on
            }
        // cu8g t01 (legacy docs/re/CU8F_T01_T02_T07_RE.md §2.3): Saber_Throw's throw snaps the saber holstered (0x635450: suppress, fade 0).
        // cu8k t01 (§2.7 items 1-4): the apply records T (e.point); the throw comes kSaberThrowDelay frames later (anim 0x6c
        // past its half [M]) and spawns the Saber_Name projectile (saber_throw_service); hg_holster_service snaps the saber
        // holstered at the throw, holds the draw while it flies (to the ability's end, resolved by the machine) and snaps
        // drawn only on a real catch. value 0 = the activation failed (the forwarding path's Unhandled): nothing thrown.
        if (e.kind == ta::AbilityEventKind::Unhandled && e.type == ta::kSaberThrow && e.value > 0) {
            SaberThrowState st;
            st.thrower = e.id;
            st.target = e.target;
            st.aim = Vec3{e.point.x, e.point.y, e.point.z};
            st.throw_frame = frame_ + ta::kSaberThrowDelay;
            if (abilities_) abilities_->saber_params(e.id, st.projectile, st.catch_dist);
            std::vector<SaberThrowState>& sabers = hg_.sabers;
            sabers.erase(std::remove_if(sabers.begin(), sabers.end(), [&](const SaberThrowState& x) { return x.thrower == e.id; }),
                         sabers.end());  // a new throw replaces a pending one (as saber_schedule)
            sabers.push_back(st);
            engine_loops_.saber_schedule(e.id, st.throw_frame, 0u, tactical::hangar::EngineLoops::kSaberOpenEnd);
            // r3h t01 (CU8F_T01_T02_T07_RE §2.7 item 1): the apply plays SWORD_THROW (0x6c) one-shot, blend 0.1, speed 3.
            play_battle_clip(e.id, 0x6c, false, 3.0f, 0.1f);
        }
        // S7 t15 A1 (ABILITIES_HARDPOINTS §2.6): every ability end raises signal 0x29, including the Remote_Bomb toss, which
        // ends at its Toss_Anim end (LOB_SOLVER §3.5 step 4).
        if (e.kind == ta::AbilityEventKind::Ended) records_.ability_finished_.push_back(e.id);
        if (e.kind == ta::AbilityEventKind::Cancelled || e.kind == ta::AbilityEventKind::Ready)
            records_.ability_availability_.push_back({e.id, e.type, e.kind == ta::AbilityEventKind::Cancelled});
        if (e.kind == ta::AbilityEventKind::GravityFieldPower) records_.gravity_power_.push_back({e.id, e.value != 0});  // mcx4 t13
        // S7 t26 (AI_TACTICAL §7.3.3 item 3): DEPLOY raises 0x29 when the deploy (anim 25 -> state 0x19) or undeploy (anim
        // 26 -> state 0) clip ends, at once on a blocked reverse: oi_deploy_sync raises it from the movement deploy
        // events, not the AbilitySystem Deployed event, which fires at the request.
    }
    oi_events(mode);  // OI abilities: ability moves / stops / owner changes, ability spawns, death survivors
    events_.consumed.survivors = static_cast<uint32_t>(combat_->survivor_events().size());  // #360 / #402: read by oi_events step c
    oi_deploy_sync(mode);  // this pass's deploy requests and jetpack swaps
    abilities_->clear_events();
}

void TacticalBattle::consume_hardpoint_event(TacticalMode& mode, const tc::HardpointEvent& e) {
    objects::ObjectStore& store = mode.primary();
    ++stats_.hardpoints_destroyed;
    const objects::ObjectHandle oh = store.find(e.owner);
    if (!store.exists(oh)) return;
    Vec3 at = store.position(oh);
    // battle host: at the hard point's attachment bone (bind pose, BattleCatalog model data; unit centre without it):
    // unit-local (x forward, y left, z up) rotated by the unit's yaw.
    if (combat_->has_unit(e.owner)) {
        const tc::UnitDesc& ud = combat_->data().units[combat_->desc_index(e.owner)];
        if (e.index < ud.hardpoints.size() && ud.hardpoints[e.index] < combat_->data().hardpoints.size()) {
            const auto off = combat_->data().hardpoints[ud.hardpoints[e.index]].attach_offset;
            const Vec3 f = store.facing(oh);
            const float len = dmath::sqrt(f.x * f.x + f.y * f.y);
            const float fx = len > 0.0f ? f.x / len : 1.0f, fy = len > 0.0f ? f.y / len : 0.0f;
            at = Vec3{at.x + fx * off.x - fy * off.y, at.y + fy * off.x + fx * off.y, at.z + off.z};
        }
    }
    spawn_particle(mode, e.explosion_type, at, store.owner(oh));
    if (e.breakoff_type >= 0 && spawn_prop(mode, e.breakoff_type, at, store.facing(oh), store.owner(oh))) ++stats_.props;
}

bool TacticalBattle::has_unconsumed_kill_events() const {
    const auto past = [](size_t size, uint32_t k) { return k != kUnread && k < size; };
    return combat_ && (past(combat_->hardpoint_events().size(), events_.consumed.hardpoints) || past(combat_->deaths().size(), events_.consumed.deaths) ||
                       past(combat_->survivor_events().size(), events_.consumed.survivors));
}

void TacticalBattle::consume_kill_events(TacticalMode& mode, SimRng& rng) {
    // #360 (TACTICAL_GAPS §1.9 [H] Die step 7, ABILITIES_HARDPOINTS §4.9 Die step 5): consume_events' order - hardpoints (step
    // c), deaths (step d), then oi_events' survivors (its step c) - for the events from events_.consumed on (copies: the consumers
    // may add to the lists; what they add stays for the next consumer). A list the running consume_events still reads (a
    // kill from inside it, e.g. oi_events step b's s4_board -> s4_apply) is left to it; at any other time its events would
    // be dropped (the combat tick clears the lists).
    // the unconsumed tail of `list` from mark `k` (none while kUnread); moves `k` to the list's end
    const auto take_unconsumed = [](const auto& list, uint32_t& k) {
        using E = typename std::decay_t<decltype(list)>::value_type;
        if (k == kUnread) return std::vector<E>{};
        std::vector<E> out(list.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(k, list.size())), list.end());
        k = static_cast<uint32_t>(list.size());
        return out;
    };
    const std::vector<tc::HardpointEvent> hardpoints = take_unconsumed(combat_->hardpoint_events(), events_.consumed.hardpoints);
    const std::vector<tc::DeathEvent> deaths = take_unconsumed(combat_->deaths(), events_.consumed.deaths);
    const std::vector<tc::SurvivorEvent> survivors = take_unconsumed(combat_->survivor_events(), events_.consumed.survivors);
    for (const tc::HardpointEvent& e : hardpoints) consume_hardpoint_event(mode, e);
    for (const tc::DeathEvent& d : deaths) process_death(mode, d, rng);
    // #755: a host killed here releases its contents at the next consume_events (callers of this one may hold a Unit*)
    for (const tc::SurvivorEvent& s : survivors) oi_survivor(mode, s);
}

void TacticalBattle::contents_host_died(objects::ObjectId host_galactic, Vec3 at, Vec3 face) {
    if (host_galactic == objects::kNoObjectId) return;
    for (ContainedUnit& c : contained_)
        if (c.state == ContainedState::Inside && c.flagship == host_galactic) {
            c.state = ContainedState::Pending;
            c.at = at;
            c.face = face;
        }
}

bool TacticalBattle::contents_swept(const ContainedUnit& c) const {
    return space_ && retreat_.complete && retreat_.side >= 0 && owner_side(c.owner) == static_cast<uint8_t>(retreat_.side);
}

void TacticalBattle::release_contents(TacticalMode& mode, SimRng& rng) {
    // #755 (0x37a060 [H]): each Pending record, in record order, is created at its host's position and facing. [port] as
    // a new participant of the owner's side, deployed with every member at that point (deployment_.drop_pos / deployment_.drop_face); retail's
    // contents keep their own object, so their order in the object list is not modelled.
    for (size_t i = 0; i < contained_.size(); ++i) {
        if (contained_[i].state != ContainedState::Pending) continue;
        const ContainedUnit c = contained_[i];
        if (contents_swept(c)) {  // #757: released after the post-retreat - removed with the rest of the side
            contained_[i].state = ContainedState::Lost;
            continue;
        }
        contained_[i].state = ContainedState::Released;
        const objects::ObjectHandle g = galaxy_->store().find(c.galactic);
        const size_t before = parts_.size();
        add_participant(g, c.owner, owner_side(c.owner), false, false, false);
        if (parts_.size() == before) continue;  // the galactic unit is gone
        const auto pi = static_cast<uint32_t>(before);
        parts_[pi].released = true;
        contained_[i].participant = pi;
        const size_t n = spawn_types(parts_[pi]).size();
        deployment_.drop_pos.assign(n, c.at);
        deployment_.drop_face.assign(n, c.face);
        deploy(mode, pi, rng);
        deployment_.drop_pos.clear();
        deployment_.drop_face.clear();
    }
}

void TacticalBattle::process_death(TacticalMode& mode, const tc::DeathEvent& d, SimRng& rng, bool silent) {
    objects::ObjectStore& store = mode.primary();
    {
        Unit* u = unit_by_id(d.id);
        if (!u || !u->alive) return;  // not a battle unit (dummy targets are invulnerable)
        Vec3 at{}, face{};
        int32_t owner = -1;
        DeathMotion motion;
        // remove_unit (#820, RemovalCause::Death): dead, hangars, [the death handler's records], the store object, hover,
        // movement, damage tracking, [the death effects], the container.
        remove_unit(mode, *u, RemovalCause::Death, [&] {
            // battle host: object removal record (death)
            bt_.record_removal({store.owner(u->h), u->type, recorded_type(*u), false});
            at = store.position(u->h);
            face = store.facing(u->h);
            owner = store.owner(u->h);
            if (!silent && !contained_.empty() && u->participant < parts_.size())  // #755: Die only (0x37a060)
                contents_host_died(parts_[u->participant].galactic_id, at, face);
            int32_t killer = -1;  // the killer's player (-1 when the killer is unknown or gone)
            if (const Unit* k = d.killer != tc::kNoObject ? unit_by_id(d.killer) : nullptr; k && store.alive(k->h))
                killer = store.owner(k->h);
            if (callbacks_.scoring_death) callbacks_.scoring_death(u->h, killer);  // Tactical_Unit_Destroyed_Event while the object is still in the store
            // #574 (Die 0x39bdb0 -> 0x392600 [H]): the Bounty_On_Faction kill bounty; a silent removal (Remove_From_World) does
            // not reach the death handler
            if (!silent) pay_kill_bounty(mode, *u, killer);
            if (!silent) store.set_health(u->h, 0.0f);  // storyb t17 (STORYB_T17 §3.1 [H]): Die sets health 0 before the kill
            victory_.deaths.push_back(u->id);  // the victory monitor sees this tick's deaths in this order
            motion = death_motion(*u);    // #357: the clone's V and orientation, before the mover goes
        }, [&] { death_effects(mode, *u, d, rng, silent, at, face, owner, motion); });
    }
}

// process_death's effects once the unit has left its systems (remove_unit's before_container step): the death count, the
// death clone / corpse, Death_Explosions, the animation, the presentation record.
void TacticalBattle::death_effects(TacticalMode& mode, Unit& unit, const tc::DeathEvent& d, SimRng& rng, bool silent, Vec3 at, Vec3 face,
                                   int32_t owner, const DeathMotion& motion) {
    objects::ObjectStore& store = mode.primary();
    {
        Unit* u = &unit;
        ++stats_.deaths;
        // Die step 8 clone (0x29f270, legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §1.1 / §1.6 [H]): every tactical death with kind != 15
        // makes one - the picked Death_Clone type, else the dying type itself - at the dying object's transform,
        // owned by its player, with +0x3a0 |= 0xc0 (TacticalMode::spawn_death_clone; the store's active()
        // searches skip it), carrying the death sequence (anim: the clone's own, by the killing kind). the
        // infantry corpse path takes no object (death_clone_corpse_path).
        objects::ObjectHandle ch{};
        bool corpse_path = false;
        // mcx4 tac2 (MCX4_T10_RE_ANSWERS §16 / §18, 0x29f270 [H]): a dying Infantry type's clone (either path) persists for
        // Override_Death_Persistence_Duration (the clone's DEATH data +0x30), not the clone type's own duration.
        const float override_persist = catalog_->override_death_persistence();  // ledger: consumes GameConstants.Override_Death_Persistence_Duration
        const float* persist = infantry_type(u->type) ? &override_persist : nullptr;
        if (d.death_clone >= 0) {
            corpse_path = death_clone_corpse_path(u->type, d.death_clone, d.clone_key);
            if (!corpse_path) ch = spawn_death_clone(mode, d.death_clone, at, face, owner);
            if (ch) ++stats_.death_clones;
        }
        // the clone's DeathBehavior (spin-away, death clip, Remove_Upon_Death, persistence, fade) is planned
        // here from data and the battle removes the clone object at the planned frame - identical with and without the
        // animation service, which only plays the planned clip (schedule_death_clone).
        const bool carried_by_clone = static_cast<bool>(ch);
        // #358: phase 0 (one Death_Explosions entry) is the DeathBehavior holder's (0x58cdb0 -> 0x58cf90 [H]): the clone's,
        // spawned by schedule_death_clone after the clone's death plan and before a remove-at-once deletion (phase 2, #221);
        // the corpse path's clone type below, after its death sequence. [port, tier 3] A death without a clone (kind 15, death
        // clones off, a failed spawn) spawns the dying type's here, as before #358.
        if (!silent && !ch && !corpse_path) spawn_death_explosion_start(mode, u->type, at, owner, rng, false);
        if (ch) schedule_death_clone(mode, ch, u->id, d.death_clone, d.kind, rng, persist, motion);
        {  // R3 anim: death clip / corpse of the unit (unless a clone carries it), or the infantry corpse path
            bool carried = carried_by_clone || silent;  // s78n t12 review: a silent removal plays no death clip
            // #359 (gap 20, [port] as "with a Death_Clone the original plays no death clip"): the corpse path carries the death
            // even when the clone type has no animated model (nothing stays then).
            if (!ch && corpse_path) {
                hooks_->anim_corpse_clone(u->id, d.death_clone, d.kind, persist);
                carried = true;
            }
            hooks_->anim_death(u->id, carried, d.kind, d.death_clone < 0 ? std::optional<bool>(d.spin_away) : std::nullopt);
        }
        if (!silent && corpse_path) spawn_death_explosion_start(mode, static_cast<uint32_t>(d.death_clone), at, owner, rng, false);  // #358
        // #327 t06: the death for the presentation (Unit_Lost, the clone's Start_Die), late and between-tick deaths too.
        if (!silent) {
            rm_note(u->id, RemovalStep::Presented);
            present_unit_died(owner, u->id, u->type, d.death_clone, ch ? store.id(ch) : objects::kNoObjectId, at);
        }
    }
}

// S9 SpawnObject (0x3a3e20 [H]): the record's Spawned_Object_Type at the target's position (the user's without one), with
// the user's owner and facing. Retail creates it with the general creator (0x29f810), as Lua Spawn_Unit's single path does,
// and sets no lifetime: the object ends by its own type's behaviours. Read by index: a spawned unit may add events.
// [port] Two gaps, harmless because no shipped or surveyed mod type has them: BOMB objects are not armed with
// Bomb_Countdown_Seconds, and an Active_By_Default ability of the spawned unit that spawns an object itself does nothing.
void TacticalBattle::spawn_ability_objects(TacticalMode& mode) {
    const size_t count = abilities_->events().size();
    for (size_t i = 0; i < count; ++i) {
        const ta::AbilityEvent e = abilities_->events()[i];
        if (e.kind == ta::AbilityEventKind::SpawnObject) spawn_ability_object(mode, e);
    }
}

void TacticalBattle::spawn_ability_object(TacticalMode& mode, const ta::AbilityEvent& e) {
    objects::ObjectStore& store = mode.primary();
    const objects::ObjectHandle user = store.find(e.id);
    if (!store.alive(user)) return;
    const ta::UnitAbilityRecord* r = abilities_->record(e.id, e.type);
    if (!r)  // the user died in this combat tick, which drops its abilities (SELF_DESTRUCT): its type's record
        for (const ta::UnitAbilityRecord& own : tables_state_.data->abilities.objects[desc_of(static_cast<uint32_t>(store.type(user)))].unit_abilities)
            if (own.type == e.type) r = &own;
    if (!r || r->spawned_object_type.empty()) return;
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::TypeIndex t = types.raw().find(r->spawned_object_type);
    if (t == objects::kNone || t >= types.size()) return;
    const objects::ObjectHandle target = store.find(e.target);
    objects::SpawnParams p;
    p.type = t;
    p.owner = store.owner(user);
    p.position = store.position(store.alive(target) ? target : user);
    p.facing = store.facing(user);
    if (types.has_behavior(t, objects::BehaviorSet::Union, objects::beh::Projectile)) {
        // The shipped FOW_REVEAL_PING projectiles have no speed, range or Projectile_Max_Lifetime, so retail ends them at
        // their first service (0x4c7050). [port] Combat does not know this one: it expires next tick, the same end, and
        // reveals until then.
        const objects::ObjectHandle h = spawn_prop(mode, static_cast<int32_t>(t), p.position, p.facing, p.owner);
        if (!h) return;
        visuals_.particles.push_back({store.id(h), h, frame_ + 1});
        fog_ping(store.id(h));
    } else if (types.has_behavior(t, objects::BehaviorSet::Union, objects::beh::Particle)) {
        const objects::ObjectHandle h = spawn_particle(mode, static_cast<int32_t>(t), p.position, p.owner);
        if (h) store.set_facing(h, p.facing);
    } else {
        script_spawn(mode, p);
    }
}

// --- OI tactical: crush (MOVEMENT.md 5.5) - 1,000,000 damage of the crusher type's Squash_Damage_Type ---
// r3g t05 (MOVEMENT §5.5, S9_DEATH_CLONE_SHIELDS §1.4): Squash_Damage_Type (type +0x36c) is a tDamageType, the kill's kind
// (the Death_Clone key), not a Damage_Types armour row. The type reset 0x367250 writes 14 (Damage_Crush) as its default,
// so every crusher without the tag kills through the victim's Damage_Crush clones (21 FoC types, Specific_Death_Anim_Type
// Crushed). No armour row (Take_Damage without a projectile).
void TacticalBattle::oi_apply_crush(uint32_t frame) {
    constexpr uint8_t kKindCrush = 14;  // Damage_Crush
    const objects::GameObjectTypes& types = catalog_->types();
    for (const mv::CrushEvent& e : events_.oi_crush) {
        const Unit* cr = unit_by_id(e.crusher);
        if (!cr || !combat_->alive(e.victim)) continue;
        tc::DamageRequest r;
        r.victim = e.victim;
        r.amount = mv::kCrushDamage;
        r.source = e.crusher;
        r.kind = kKindCrush;
        if (!types.get_string(cr->type, objects::tags::Squash_Damage_Type).empty()) {
            const int32_t k = types.get(cr->type, objects::tags::Squash_Damage_Type);
            if (k >= 0 && k <= 0xff) r.kind = static_cast<uint8_t>(k);
        }
        combat_->take_damage(r, frame);
    }
    events_.oi_crush.clear();
}

// --- end OI tactical ---

// DeathBehavior of a death clone object (ANIM_PARTICLES §A.7 death / corpse rows, TACTICAL_GAPS §1.9 [H]):
// spin-away decision, death clip (Specific_Death_Anim_Type / _Index, by damage kind), removal at once (no clip, no spin,
// Remove_Upon_Death), else the corpse countdown (death clip length, Death_Persistence_Duration < 0 = forever, then
// Death_Fade_Time) - anim::plan_death, with the clip data of the clone's model read from the files (the clip length is
// sim-visible, §A.8). The draws (spin float, random variant) happen here, at the spawn, in the sim's draw order, with or
// without the animation service; the service plays the planned clip and draws nothing more for the clone. [port] The
// original runs this in the clone's DEATH behaviour (0x58cdb0 / 0x58d430) and removes the object there; the port keeps
// the removal frame with the battle so a headless run removes the same objects on the same frame as alamo_game.
bool TacticalBattle::infantry_type(uint32_t type) const {
    const objects::GameObjectTypes& types = catalog_->types();
    if (type >= types.size()) return false;
    if (!queries_.infantry_category) {
        const auto m = types.enums().get(objects::EnumId::GameObjectCategory).lookup("Infantry");
        queries_.infantry_category = m ? static_cast<uint64_t>(*m) : ~uint64_t{0};
    }
    return *queries_.infantry_category != ~uint64_t{0} && (types.get(type, objects::tags::CategoryMask) & *queries_.infantry_category) != 0;
}

}  // namespace alamo::sim
