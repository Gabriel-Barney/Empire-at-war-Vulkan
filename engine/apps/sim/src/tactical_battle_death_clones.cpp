#include "tactical_battle_internal.hpp"
#include "alamo/core/frames.hpp"

namespace alamo::sim {

void TacticalBattle::schedule_death_clone(TacticalMode& mode, objects::ObjectHandle clone, objects::ObjectId dying, int32_t clone_type, uint8_t kind, SimRng& rng,
                                          const float* persistence_override, const DeathMotion& motion) {
    const auto t = static_cast<objects::TypeIndex>(clone_type);
#ifdef ALAMO_SIM_HAVE_ANIM
    SimAnimation* src = anim_ ? anim_ : visuals_.clone_models;
    if (!src && catalog_->files()) {
        if (!own_clone_models_) own_clone_models_ = std::make_unique<SimAnimation>(catalog_->types(), *catalog_->files());
        src = own_clone_models_.get();
    }
    const auto death_params = [&] {
        anim::DeathParams dp = anim::death_params(anim::type_anim_params(catalog_->types(), t, mode.kind()));
        if (persistence_override) dp.persistence_seconds = *persistence_override;  // mcx4 tac2: 0x29f270 Infantry override
        return dp;
    };
    const anim::DeathPlan plan = src ? src->plan_clone_death(t, mode.kind(), kind, rng, persistence_override)
                                     : anim::plan_death(nullptr, death_params(), kind, rng);
    const bool remove_now = plan.remove_now, forever = plan.forever, spin = plan.spin;
    uint64_t lifetime = plan.lifetime;
    // #221: the DEATH service 0x58d430 deletes a clone whose Death_Explosions_End is not empty at once when its
    // persistence ends: no Death_Fade_Time (the spin-away countdown has none to drop).
    if (!remove_now && !forever && !plan.spin && !catalog_->types().get(t, objects::tags::Death_Explosions_End).empty()) {
        const uint64_t fade = anim::seconds_to_frames(death_params().fade_seconds);
        lifetime = lifetime > fade ? lifetime - fade : 0;
    }
#else
    // [port] a build without engine/anim has no clip data and no spin-away: Remove_Upon_Death -> at once, else
    // Death_Persistence_Duration (< 0 forever, default) + Death_Fade_Time (default 0.25 s), int(30 x s) each.
    (void)rng, (void)kind, (void)motion;
    const objects::GameObjectTypes& types = catalog_->types();
    const auto seconds = [&types, t](const objects::FloatTag& field, float def) {
        return types.get_string(t, field).empty() ? def : types.get(t, field);
    };
    const auto frames = [](float s) { return s > 0.0f ? uint64_t{static_cast<uint32_t>(frames_trunc(s * 30.0f))} : uint64_t{0}; };
    const bool remove_now = types.get(t, objects::tags::Remove_Upon_Death);
    const float persist = persistence_override ? *persistence_override : seconds(objects::tags::Death_Persistence_Duration, -1.0f);
    const bool forever = !remove_now && persist < 0.0f;
    // #221: no Death_Fade_Time for a clone with a Death_Explosions_End list (as the anim build above).
    const bool end_list = !types.get(t, objects::tags::Death_Explosions_End).empty();
    const uint64_t lifetime = frames(persist) + (end_list ? uint64_t{0} : frames(seconds(objects::tags::Death_Fade_Time, 0.25f)));
    const bool spin = false;
#endif
    // #358 (0x58cdb0 [H]): the clone's DeathBehavior Initialise plays its death clip and makes the spin draw (the plan
    // above), then runs 0x58cf90 phase 0 (phase 1 when spinning), then deletes a clone without a clip (phase 2 below).
    {
        const objects::ObjectStore& st = mode.primary();
        spawn_death_explosion_start(mode, static_cast<uint32_t>(clone_type), st.position(clone), st.owner(clone), rng, spin);
    }
    // #357: a spin-away is removed by its wreck's service (0x58d430), never at once and never by a countdown.
    if (!spin && (remove_now || (!forever && lifetime == 0))) {
        spawn_death_explosion_end(mode, clone, rng);  // #221: the deletion runs phase 2
        mode.destroy(clone);
        ++stats_.death_clones_removed;
        return;
    }
    uint32_t at = kForeverFrame;
    if (!forever && !spin) at = lifetime >= static_cast<uint64_t>(kForeverFrame - 1u - frame_) ? kForeverFrame - 1u : frame_ + static_cast<uint32_t>(lifetime);
    visuals_.death_clones.push_back({mode.primary().id(clone), clone, at});
    register_clone_obstacle(mode, clone, clone_type);  // s78n t20 batch 1
    if (spin) {  // #357: the wreck (0x29f270 writes V; the clone starts at the dying object's orientation)
        const objects::ObjectStore& st = mode.primary();
        SpinWreck w;
        w.id = st.id(clone);
        w.h = clone;
        w.v = motion.v;
        w.roll = motion.roll;
        w.pitch = motion.pitch;
        w.born = frame_;
        w.yaw = yaw_of(st.facing(clone));
        if (w.yaw < 0.0f) w.yaw += 360.0f;
        visuals_.spin_wrecks.push_back(std::move(w));
    }
#ifdef ALAMO_SIM_HAVE_ANIM
    hooks_->anim_clone(clone, dying, kind, &plan);
#endif
}

// s78n t20 batch 1 (MOVEMENT §5.4.5 item 2, §5.2 item 4): the clone is in the land layer as an object without a locomotor
// (obj +0x333 = -1): never Moving, never a checker, the obstacle b of the movers' collision records. Its footprint is
// its type's (Custom_Hard_X/YExtent x Scale_Factor, else the radius; UnitCollisionClass through Variant_Of_Existing_Type).
// [port] registered only on land and only for clones that stay (a Remove_Upon_Death clone is destroyed before). s78n t23
// step 0: also a Proximity_Mine created by an ability (oi_spawn_unit, the battle unit's death removes it); not yet a
// resting Proj_Remote_Bomb (a CombatSystem projectile, no battle object).
void TacticalBattle::register_clone_obstacle(TacticalMode& mode, objects::ObjectHandle clone, int32_t clone_type) {
    if (space_ || !movement_ || clone_type < 0) return;
    const objects::GameObjectTypes& types = catalog_->types();
    const auto t = static_cast<objects::TypeIndex>(clone_type);
    if (t >= types.size() || !types.get(t, objects::tags::IsDeathCloneObstacle)) return;
    mv::UnitDesc md = mv::unit_desc_from_type(types, t);
    if (md.collision_class < 0) return;
    const objects::ObjectStore& store = mode.primary();
    const Vec3 pos = store.position(clone), face = store.facing(clone);
    md.id = store.id(clone);
    md.pos = {pos.x, pos.y};
    md.z = pos.z;
    md.yaw_deg = yaw_of(face);
    md.owner = store.owner(clone);
    md.no_locomotor = true;
    md.death_clone_obstacle = true;
    // the locomotor-side data of the variant's base type does not apply (the clone's behaviours were stripped)
    md.locomotor = mv::LocomotorKind::Default;
    md.crusher = md.supercrusher = false;
    md.turret = false;
    md.hover_height = 0.0f;
    md.uses_multiple_locomotors = md.has_secondary_locomotor = false;
    mv_type_extents(md, t);
    movement_->add_unit(md);
}

void TacticalBattle::kill_pushed_clones(TacticalMode& mode, SimRng& rng) {
    if (space_ || !movement_ || movement_->push_kills().empty()) return;
    // 0x391310(b, 1): the clone dies by the normal death. [port] it is destroyed here (its own death plan ends at once;
    // a clone has no death clone of its own), and leaves the movement system and the battle's clone list.
    const std::vector<objects::ObjectId> ids(movement_->push_kills().begin(), movement_->push_kills().end());
    objects::ObjectStore& store = mode.primary();
    for (const objects::ObjectId id : ids) {
        movement_->remove_unit(id);
        const auto it = std::find_if(visuals_.death_clones.begin(), visuals_.death_clones.end(), [id](const TimedObject& o) { return o.id == id; });
        if (it == visuals_.death_clones.end()) continue;
        if (store.alive(it->h)) {
            spawn_death_explosion_end(mode, it->h, rng);  // #221: the deletion runs phase 2
            mode.destroy(it->h);
            ++stats_.death_clones_removed;
        }
        visuals_.death_clones.erase(it);
    }
    drop_gone_wrecks(store);  // #357
}

void TacticalBattle::remove_death_clones(TacticalMode& mode, SimRng* due_rng) {
    // Due clones go at their planned frame; at the battle's end (all) every clone left - forever ones included - goes with
    // it [port]: the tactical store is dropped when the mode pops (BT §3.1), and nothing of a clone (a removing object, no
    // battle unit) reaches the galactic write-back (units / participants only), the removal records or a later save.
    // #221: a due clone's deletion spawns its Death_Explosions_End entry (spawn_death_explosion_end). [port] The battle's
    // end spawns none: retail's mode pop runs the same destructor, but what it would create is dropped with the store in
    // the same teardown, never simulated or seen; the port takes no draw and no object id there (recorded on #221).
    const bool all = due_rng == nullptr;
    objects::ObjectStore& store = mode.primary();
    size_t w = 0;
    for (size_t i = 0; i < visuals_.death_clones.size(); ++i) {
        if (all || frame_ >= visuals_.death_clones[i].frame) {
            if (store.alive(visuals_.death_clones[i].h)) {
                if (due_rng) spawn_death_explosion_end(mode, visuals_.death_clones[i].h, *due_rng);
                mode.destroy(visuals_.death_clones[i].h);
                ++stats_.death_clones_removed;
            }
            if (movement_) movement_->remove_unit(visuals_.death_clones[i].id);  // s78n t20 batch 1 (a registered clone obstacle)
            continue;
        }
        visuals_.death_clones[w++] = visuals_.death_clones[i];
    }
    visuals_.death_clones.resize(w);
    drop_gone_wrecks(store);  // #357: a wreck goes with its clone
}

void TacticalBattle::expire_objects(TacticalMode& mode, SimRng& rng) {
    service_spin_wrecks(mode, rng);   // #357: an ended wreck is due now
    remove_death_clones(mode, &rng);  // refixf t04
    objects::ObjectStore& store = mode.primary();
    size_t w = 0;
    for (size_t i = 0; i < visuals_.particles.size(); ++i) {
        if (frame_ >= visuals_.particles[i].frame) {
            if (store.alive(visuals_.particles[i].h)) store.destroy(visuals_.particles[i].h);
            continue;
        }
        visuals_.particles[w++] = visuals_.particles[i];
    }
    visuals_.particles.resize(w);
    follow_hit_particles(store);  // #733
    // Dummy targets: removed once no unit holds a pending ability on them (or after dummy_lifetime) [port].
    w = 0;
    for (size_t i = 0; i < visuals_.dummies.size(); ++i) {
        const TimedObject d = visuals_.dummies[i];
        bool used = frame_ <= d.frame;
        if (!used && frame_ < d.frame + cfg_.dummy_lifetime)
            for (const Unit& u : units_)
                used = used || (u.alive && !u.retreated && abilities_->pending_target(u.id) == d.id);
        if (used) {
            visuals_.dummies[w++] = d;
            continue;
        }
        abilities_->remove(d.id);
        if (store.alive(d.h)) store.destroy(d.h);
    }
    visuals_.dummies.resize(w);
}

}  // namespace alamo::sim
