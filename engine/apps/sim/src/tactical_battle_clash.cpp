// the battle side of the land hero clashes (legacy docs/re/HERO_CLASH.md §2-§6): the HeroClashHost of
// tactical::combat::HeroClashManager over the battle's object store, MovementSystem and CombatSystem. Serial code only;
// the manager owns the exchange and action draws. Movement and animation use the same synced stream.
#include <algorithm>
#include <cmath>

#include "battle_hooks.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/core/dmath.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "tactical_battle_common.hpp"
#include "alamo/anim/anim_state.hpp"
#include "alamo/anim/anim_types.hpp"
#include "alamo/sim/sim_anim.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

namespace {

int32_t clash_type(const objects::GameObjectTypes& types, std::string_view name) {
    const auto type = name.empty() ? objects::kNone : types.resolve_name(name);
    return type == objects::kNone ? -1 : static_cast<int32_t>(type);
}

Vec3 clash_facing(float yaw_deg) {
    float s = 0.0f, c = 1.0f;
    dmath::sincos(yaw_deg * (dmath::kPiF / 180.0f), s, c);
    return {c, s, 0.0f};
}

}  // namespace

class BattleClashHost final : public tc::HeroClashHost {
public:
    BattleClashHost(TacticalBattle& b, TacticalMode& mode, SimRng& rng, uint64_t gframe)
        : b_(b), mode_(mode), st_(mode.primary()), rng_(rng), gframe_(gframe) {}

    void candidates(int32_t type, std::vector<tc::ObjectId>& out) override {
        // Battle units only: team containers are not battle units ([port], HeroClashHost::candidates).
        // s78n t06 review [port]: a garrisoned unit (obj +0x3a7, hidden in its host) is no candidate. 0x56c540 has no
        // +0x3a7 test (HERO_CLASH §2.2), but a garrisoned hero takes no damage (Take_Damage returns at +0x3a7, §8.4.1
        // step 7), so such a clash could never end by an exchange, and its snap would move a unit inside its host.
        for (const TacticalBattle::Unit& u : b_.units_)
            if (u.alive && !u.retreated && st_.exists(u.h) && static_cast<int32_t>(st_.type(u.h)) == type && !garrisoned(u.id))
                out.push_back(u.id);
    }
    bool alive(tc::ObjectId id) override {
        // Not dying / a death clone / removed: a live, non-retreated battle unit whose combat unit is not dead (the combat
        // kill flag is set at once; the battle's record follows at the death flush).
        const TacticalBattle::Unit* u = b_.unit_by_id(id);
        if (!u || !u->alive || u->retreated || !st_.alive(u->h)) return false;
        return !b_.combat_->has_unit(id) || b_.combat_->alive(id);
    }
    int32_t type_of(tc::ObjectId id) override {
        const objects::ObjectHandle h = st_.find(id);
        return st_.exists(h) ? static_cast<int32_t>(st_.type(h)) : -1;
    }
    int32_t owner(tc::ObjectId id) override {
        const objects::ObjectHandle h = st_.find(id);
        return st_.exists(h) ? st_.owner(h) : -1;
    }
    bool hero_type(int32_t type) override {
        if (type < 0) return false;
        return b_.catalog_->types().is_hero(static_cast<objects::TypeIndex>(type));
    }
    bool enemies(int32_t a, int32_t c) override { return b_.combat_->is_enemy(a, c); }
    tactical::Vec3 position(tc::ObjectId id) override {
        const objects::ObjectHandle h = st_.find(id);
        if (!st_.exists(h)) return {};
        const Vec3 p = st_.position(h);
        return {p.x, p.y, p.z};
    }
    float yaw_deg(tc::ObjectId id) override {
        if (b_.movement_->has_unit(id)) return b_.movement_->view(id).yaw;
        const objects::ObjectHandle h = st_.find(id);
        if (!st_.exists(h)) return 0.0f;
        const Vec3 f = st_.facing(h);
        return dmath::atan2(f.y, f.x) * (180.0f / dmath::kPiF);
    }
    float health(tc::ObjectId id) override { return b_.combat_->has_unit(id) ? b_.combat_->health(id) : 0.0f; }
    bool jetpacking(tc::ObjectId id) override {
        if (!b_.movement_->has_unit(id)) return false;
        const mv::UnitView v = b_.movement_->view(id);
        return v.secondary_locomotor && v.locomotor == mv::LocomotorKind::Jetpack;
    }
    tc::ObjectId attack_target(tc::ObjectId id) override {
        // 0x397a40(obj, 0): the formation attack target (the port's Attack_Move object goal), else the targeting data's
        // target (a ground team member: its container's, CombatSystem::current_target).
        if (!b_.combat_->has_unit(id)) return tc::kNoObject;
        const tc::ObjectId g = b_.combat_->attack_goal(id);
        return g != tc::kNoObject ? g : b_.combat_->current_target(id);
    }
    bool walking(tc::ObjectId id) override {
        // Locomotor vf +0x1c0(0): the walk has a path on its stack. s78n t06 [port]: an order that is moving (not waiting
        // for its composition at the next coordinator update, MOVEMENT §4.7.4, nor for a later start frame) or the arrival
        // turn (its path is still on the stack). So the start frame's Move_To is not walking yet and the heroes
        // snap (slide) to their spots on the start frame (HERO_CLASH §3.3 [M]).
        if (!b_.movement_->has_unit(id)) return false;
        const mv::UnitView v = b_.movement_->view(id);
        if (v.arrival_turn) return true;
        return v.has_goal && v.start_frame != mv::kStartPending && v.start_frame <= b_.frame_;
    }
    bool in_clash(tc::ObjectId id) override {
        return b_.combat_->has_unit(id) && (b_.combat_->flags(id) & tc::kUnitHeroClash) != 0;
    }
    void set_in_clash(tc::ObjectId id, bool on) override {
        // +0x3b4 = the combat flag: TARGETING suspended (CombatSystem::targeting_idle / phase D), the movement orders locked
        // (TacticalBattle::movement_locked), the pairing rule (CombatSystem::clash_allows). A new flag or a release also
        // ends a Lua TEAM Unlock's release of the clash's lock share (kUnitHeroClashUnlocked, s78n t06 review).
        if (b_.combat_->has_unit(id)) {
            b_.combat_->set_flag(id, tc::kUnitHeroClash, on);
            b_.combat_->set_flag(id, tc::kUnitHeroClashUnlocked, false);
        }
        if (on) {
            // s78n t06 review: Begin 0x6abde0 leaves the hero's coordinators, which ends a garrison order in progress.
            // [port] Both its approach and its entry fade end (as the exit order cancels them, GarrisonSystem::order_exit),
            // so a duelling hero is never garrisoned; order_garrison also refuses a clashing unit.
            if (const tactical::garrison::ObjectId ph = b_.garrison_.pending_holder(id);
                ph != tactical::garrison::kNoObject && !b_.garrison_.garrisoned(id)) {
                const objects::ObjectHandle hh = st_.find(ph);
                const Vec3 hp = st_.exists(hh) ? st_.position(hh) : Vec3{};
                const Vec3 hf = st_.exists(hh) ? st_.facing(hh) : Vec3{1.0f, 0.0f, 0.0f};
                if (b_.garrison_.order_exit(id, hp, hf, b_.frame_)) b_.s4_apply(mode_);
            }
            // s78n t06 review [port]: a land-squad steering member (mod data) leaves its squad's steering for the clash, so
            // the clash's move / snap / hold act on the hero itself (not on its container, the squad's formation unit);
            // the release steers it back to its slot (MovementSystem::suspend_team_member / rejoin_land_team).
            if (b_.movement_->has_unit(id)) (void)b_.movement_->suspend_team_member(id);
        } else if (b_.movement_->team_member_parked(id) && b_.movement_->has_unit(id) && alive(id)) {
            (void)b_.movement_->rejoin_land_team(id);
        }
    }
    void move_to(tc::ObjectId id, tactical::Vec3 spot) override {
        // Begin 0x6abde0: leave the coordinators, a new coordinator with a Move_To to the spot (no draw here; its
        // formation is composed, with its ctor draw, at the next coordinator update).
        if (!b_.movement_->has_unit(id)) return;
        b_.movement_->stop_and_leave(id);
        mv::MoveOrder o;
        o.units = {id};
        o.destination = {spot.x, spot.y};
        b_.movement_->move(o, rng_, b_.frame_);
    }
    void place(tc::ObjectId id, tactical::Vec3 pos, float yaw) override {
        // 0x3a8f90 / 0x3a8710: no pathing, no collision; the battle's teleport (store, movement, combat, trees).
        b_.teleport(mode_, id, Vec3{pos.x, pos.y, pos.z}, clash_facing(yaw));
    }
    void face(tc::ObjectId id, float yaw) override {
        if (b_.movement_->has_unit(id)) b_.movement_->snap_yaw(id, yaw);
        const objects::ObjectHandle h = st_.find(id);
        const Vec3 f = clash_facing(yaw);
        if (st_.alive(h)) st_.set_facing(h, f);
        if (b_.combat_->has_unit(id)) b_.combat_->set_facing(id, tactical::Vec3{f.x, f.y, f.z});
    }
    void hold(tc::ObjectId id, bool on) override {
        // Fight: the locomotor (slot 1) suspended - the hero stops where it stands. s78n t06 [port]: IDLE (slot 7) is only
        // the idle animation (not modelled for the hold); the resume (release) has nothing to undo (the orders stay
        // locked until the flag clears).
        if (on && b_.movement_->has_unit(id)) {
            const tc::ObjectId ids[1] = {id};
            b_.movement_->stop(ids);
        }
    }
    bool clip(tc::ObjectId id, std::string_view anim, uint32_t variant, uint32_t& variants, uint32_t& frames, float& fps) override {
        variants = 0;
        frames = 0;
        fps = 0.0f;
        if (!b_.anim_) return false;
        const objects::ObjectHandle h = st_.find(id);
        if (!st_.exists(h)) return false;
        const anim::AnimModel* m = b_.anim_->model_for(st_.type(h), mode_.kind());
        if (!m) return false;
        // The model is known: a missing clip is the retail case "nothing played" (variants 0), not the fallback.
        const int32_t t = anim::find_anim_type(anim);
        if (t < 0) return true;
        variants = m->variant_count(t);
        const anim::ClipRef* c = m->clip(t, variant);
        if (c && c->clip && c->clip->frame_count > 0) {
            frames = c->clip->frame_count;
            fps = c->clip->fps;
        }
        return true;
    }
    void play(tc::ObjectId id, std::string_view anim, uint32_t variant) override {
        // r3h t02 (HERO_CLASH §3.6): the exchange clip on the battle's animation world (Play_Animation: one-shot, blend 0.1,
        // speed 1, the manager's variant - no draw here).
        play_clip(id, anim, static_cast<int32_t>(variant), false, 0.1f, 1.0f);
    }
    // MCX4_T10_RE_ANSWERS §11. set_hero_clash_data enables the attack entries the battle can service.
    bool action_clashes() override { return true; }
    int32_t type_by_name(std::string_view name) override { return clash_type(b_.catalog_->types(), name); }
    float health_fraction(tc::ObjectId id) override { return b_.combat_->script_hull(id); }
    void action_hold(tc::ObjectId id, bool on) override {
        set_in_clash(id, on);
        hold(id, on);
    }
    bool play_clip(tc::ObjectId id, std::string_view name, int32_t index, bool loop, float blend, float speed) override {
        anim::AnimWorld* w = b_.anim_world_now();
        if (!w || !w->contains(id)) return true;  // no model service: use the manager's fallback duration
        anim::PlayRequest r;
        r.type = anim::find_anim_type(name);
        if (r.type == anim::kNoAnimType) return false;
        r.index = static_cast<uint32_t>(index);
        r.loop = loop;
        r.blend_seconds = blend;
        r.speed = speed;
        if (w->play(id, r, index == tc::kAnyVariant ? &rng_ : nullptr, gframe_) != anim::PlayResult::Played) return false;
        ++b_.stats_.anim_plays;
        return true;
    }
    int32_t clip_state(tc::ObjectId id, std::string_view name) override {
        const anim::AnimWorld* w = b_.anim_world_now();
        if (!w || !w->contains(id)) return -1;
        const anim::SlotView slot = w->slot(id);
        if (slot.type == anim::kNoAnimType || slot.type != anim::find_anim_type(name)) return 0;
        return slot.mode == anim::SlotMode::Finished ? 2 : 1;
    }
    void fire_projectile(tc::ObjectId shooter, std::string_view bone, tc::ObjectId target, std::string_view projectile) override {
        const int32_t index = b_.l1_projectile_of_type(type_by_name(projectile));
        if (index < 0) return;
        tc::ProjectileLaunch shot;
        shot.shooter = shooter;
        shot.owner = owner(shooter);
        shot.target = target;
        shot.projectile = static_cast<uint32_t>(index);
        shot.from = position(shooter);
        // 0x71ef10 uses bone zero for a missing muzzle. Without a model use the object's position.
        const auto h = st_.find(shooter);
        int32_t muzzle = 0;
        if (!b_.hooks_->clash_muzzle(shooter, bone, muzzle, shot.from)) {
            const auto* model = b_.catalog_->model_info(st_.type(h), false, true);
            if (model && !model->bones.empty()) {
                muzzle = std::max(0, model->find(ascii_upper(bone)));
                Vec3 p;
                if (b_.model_bone_point(st_, h, model->bones[static_cast<size_t>(muzzle)], p) > 0) shot.from = {p.x, p.y, p.z};
            }
        }
        // The projectile carries its own damage. Only melee exchanges queue a separate hit.
        if (b_.combat_->launch_projectile(shot, b_.frame_) && b_.anim_)
            b_.anim_->muzzle_flash(mode_, shooter, -1, muzzle, gframe_);
    }
    void damage(tc::ObjectId victim, float amount, tc::ObjectId source) override {
        // Take_Damage kind 1, the winner as a non-projectile source, no hardpoint: queued for combat phase D of this tick
        // (BattleHooks::before_units, like crush and attrition) so a death is reported by this tick's combat.
        tc::DamageRequest r;
        r.victim = victim;
        r.amount = amount;
        r.kind = tc::kKindNormal;
        r.source = source;
        r.source_is_projectile = false;  // a non-projectile source without +0x3a1 & 0x10 - no diminishing firepower
        b_.clash_.hits.push_back(r);
    }

private:
    bool garrisoned(tc::ObjectId id) const {
        return b_.garrison_.garrisoned(id) || (b_.combat_->has_unit(id) && (b_.combat_->flags(id) & tc::kUnitGarrisoned));
    }

    TacticalBattle& b_;
    TacticalMode& mode_;
    objects::ObjectStore& st_;
    SimRng& rng_;
    uint64_t gframe_ = 0;  // the host frame (animation time base)
};

void TacticalBattle::set_hero_clash_data(std::shared_ptr<const tc::HeroClashData> d) {
    std::vector<std::pair<int32_t, int32_t>> types;
    if (d) {
        const objects::GameObjectTypes& t = catalog_->types();
        for (const tc::HeroClashEntry& e : d->entries) {
            auto& pair = types.emplace_back(clash_type(t, e.first_type), clash_type(t, e.second_type));
            if (space_ || e.clash_type != tc::kClashActionDriven || pair.first < 0 || pair.second < 0) continue;
            // Movement and special ability actions still need host support. Keep those entries disabled, and never
            // lock a pair with no matching attack. Like bombardment these shots need not be unit weapons.
            if (std::any_of(e.actions.begin(), e.actions.end(), [](const auto& a) { return a.kind != tc::kActionAttack; })) {
                pair = {-1, -1};
                continue;
            }
            bool armed = false;
            for (const tc::ClashAction& a : e.actions) {
                if (a.relevance_type < 0 || (a.relevance_type == tc::kRelevanceConstant && a.relevance_constant <= 0.0f)) continue;
                const int32_t actor = clash_type(t, a.object_type), target = clash_type(t, a.target_type);
                if (!((actor == pair.first && target == pair.second) || (actor == pair.second && target == pair.first))) continue;
                const int32_t projectile = clash_type(t, a.projectile_type);
                if (projectile >= 0 && catalog_->extend_projectile(*tables_state_.build, static_cast<uint32_t>(projectile)) >= 0)
                    armed = true;
            }
            if (!armed) pair = {-1, -1};
        }
    }
    clash_.set_data(std::move(d), std::move(types));
}

void TacticalBattle::hero_clash_tick(TacticalMode& mode, SimRng& rng, uint64_t global_frame) {
    // HERO_CLASH §2.1: land only (the mode's manager is null in space); 0x56ce20(manager, global frame).
    if (space_ || !clash_.data || !combat_ || !movement_) return;
    BattleClashHost host(*this, mode, rng, global_frame);
    if (clash_.update(static_cast<uint32_t>(global_frame), host, rng)) refresh_unit_facts(FactMoment::HeroClashChange);
}

void TacticalBattle::hero_clash_apply_hits(uint32_t frame) {
    for (const tc::DamageRequest& r : clash_.hits)
        if (combat_->alive(r.victim)) combat_->take_damage(r, frame);
    clash_.hits.clear();
}

}  // namespace alamo::sim
