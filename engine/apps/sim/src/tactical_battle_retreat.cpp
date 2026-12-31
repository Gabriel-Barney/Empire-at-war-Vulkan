// Tactical retreat gates, countdown, removal and the space retreat coordinator's jump-out flight (legacy docs/re/TRU1_C_RE.md §2; tactical_battle.hpp "TRU1 t06").
// Between the retreat countdown's end and completion (coordinator state 3) the listed units are lined up at the
// ATTACKER ENTRY POSITION marker and fly off one by one while the retreat cinematic runs. Serial code, no synced draws.
#include "tactical_battle_internal.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

using namespace bo3split;

namespace {

constexpr float kCreepStep = 8.125f;      // per-frame step of every unit not yet released (0x533ac0)
constexpr int32_t kReleaseFrame = 30;     // counter >= 30: units are released
constexpr int32_t kFlightEndFrame = 89;   // counter > 89: the jump-out step is done
constexpr int32_t kBaseKillFrame = 180;   // counter > 180: the player's star bases die (state 4, 0x533e30)
constexpr float kFormationRadius = 2500.0f;
constexpr float kSortDistance = 10000.0f;

}  // namespace

RetreatRules TacticalBattle::retreat_rules() const {
    return {req_.info.defender, req_.info.attacker, frame_, story_state_.retreat_allowed_frame, finished_, victory_.declared};
}

bool TacticalBattle::retreat_prevented(int32_t player) const {
    return retreat_obstacle(player) != RetreatObstacle::None;
}

bool TacticalBattle::ai_retreat_available(int32_t player) const {
    return retreat_rules().ready(retreat_.side) && !retreat_prevented(player);
}

RetreatObstacle TacticalBattle::retreat_obstacle(int32_t player) const {
    // cu8 t01 (TACTICAL_GAPS §1.5, BATTLE_TRANSITIONS §3.4 request check): an interdict / Retreat_Prevention entry that
    // targets the player refuses the request (0x282750 space / 0x2825e0 land).
    if (abilities_) {
        const int32_t kind = abilities_->retreat_block_kind(player);
        if (kind == 0) return RetreatObstacle::Interdict;
        if (kind == 1) return RetreatObstacle::Ability;
    }
    if (retreat_off(player)) return RetreatObstacle::Story;  // the story's DISABLE_RETREAT
    // cu8f t07 (legacy docs/re/CU8F_T01_T02_T07_RE.md §3.2): space only, the fallback query 0x2a9ff0 - behaviour 0x2C
    // TACTICAL_SUPER_WEAPON in the requesting player's own object list, no distance or hostility test: a player who owns
    // such an object in the battle (FoC: Death_Star, Death_Star_II) cannot retreat (reason 6). Land has no such query.
    // [port] live (not dead, not retreated) battle units, current owner.
    if (!space_ || !combat_) return RetreatObstacle::None;
    for (const Unit& u : units_) {
        if (!u.alive || u.retreated || !bt_is_super_weapon(u.type)) continue;
        int32_t owner = -1;
        if (combat_->has_unit(u.id)) {
            owner = combat_->owner(u.id);
        } else if (l1_.battle_mode() && l1_.battle_mode()->primary().alive(u.h)) {
            owner = l1_.battle_mode()->primary().owner(u.h);
        }
        if (owner == player) return RetreatObstacle::SuperWeapon;
    }
    return RetreatObstacle::None;
}

float TacticalBattle::retreat_duration(int32_t player) const {
    const uint32_t f = player >= 0 && static_cast<size_t>(player) < galaxy_->players().size()
                           ? galaxy_->players()[static_cast<size_t>(player)].faction
                           : galactic::kNoIndex;
    return space_ ? rules_->faction(f).space_retreat_countdown : rules_->faction(f).land_retreat_countdown;
}

bool TacticalBattle::request_retreat(int32_t player) {
    if (!retreat_.start(retreat_rules(), *this, player)) return false;
    const int32_t side = retreat_.side;
    for (const Unit& u : units_)
        if (retreat_side_unit(u, side) && u.alive) combat_->set_flag(u.id, tc::kUnitRetreating, true);
    // #84 (TRL2_A_RE_ANSWERS Q3, land vf8 0x534d90 [H]): the land retreat list is taken now, so units made during the
    // countdown are not on it. [port] The listing rule: the side's live movers (team members included) and garrisoned
    // units (retail: the player's objects with a locomotor plus Stay_In_Transport_During_Ground_Battle objects). Retail
    // also lists the units inside a transport; the port spawns a landing's cargo while it unloads, so the side's landings
    // that have not taken off are listed too, and their units join the list as they unload (landing_service).
    retreat_.land.clear();
    if (!space_) {
        for (const Unit& u : units_)
            if (retreat_side_unit(u, side) && u.alive && !u.retreated && (u.movable || garrison_.garrisoned(u.id)))
                retreat_.land.push_back(u.id);
        for (const Landing& l : deployment_.landings)
            if (l.state != 3 && l.participant < parts_.size() && parts_[l.participant].side == side)
                retreat_.land.push_back(l.id);
    }
    // tru2 t02 (TRU1_C_RE §2.1, TRL2_A_RE_ANSWERS Q4; space vf14 0x533080 -> 0x533220 [H]): every unit of the retreat list
    // (vf8: the player's live movers that are not team members) gets a turn in place to the reverse of the ATTACKER ENTRY
    // POSITION marker's yaw (locomotor vf +0x218), so the ships turn away during the countdown. The marker query walks the
    // map markers in order: the first of that name, else the last one examined (retail quirk); no marker: no turn.
    // #88 (TRL2_A_RE_ANSWERS Q4.2 [H]): a solo fighter takes the heading only in Dead_Stop 0x1F (turn_in_place), and a
    // squadron (a mover that is no team member: its container) forwards it to its members. [port] the squadrons come
    // after the units, once each, in the order of their first live member (the call draws nothing, so the order changes
    // nothing); a space team without a fighter squadron (no FighterSquad) is not turned.
    Vec3 mface{};
    if (space_ && movement_ && bt_retreat_marker_facing(mface)) {
        if (mface.x != 0.0f || mface.y != 0.0f) {
            const float heading = yaw_of(Vec3{-mface.x, -mface.y, 0.0f});
            std::vector<uint8_t> squad_done(teams_.containers.size(), 0);
            for (const Unit& u : units_)
                if (retreat_listed(u, static_cast<uint8_t>(side))) (void)movement_->turn_in_place(u.id, heading, frame_);
            for (const Unit& u : units_) {
                if (u.container == kNoContainer || u.container >= teams_.containers.size() || squad_done[u.container]) continue;
                if (!retreat_side_unit(u, side) || !u.alive || u.retreated || !u.movable || l1_.departing(u.id)) continue;
                squad_done[u.container] = 1;
                (void)movement_->turn_in_place(teams_.containers[u.container].id, heading, frame_);
            }
        }
    }
    return true;
}

bool TacticalBattle::script_request_retreat(int32_t player) {
    if (cfg_.skirmish || !vm_player_playable(player)) return false;
    const RetreatRules rules = retreat_rules();
    const int32_t blocking_side = retreat_.side == rules.side_of(player) ? -1 : retreat_.side;
    if (rules.gate(*this, player, blocking_side).block != 0) return false;
    if (player != galaxy_->local_player()) (void)request_retreat(player);
    return true;
}

bool TacticalBattle::retreat_listed(const Unit& u, uint8_t side) const {
    return retreat_side_unit(u, side) && u.alive && !u.retreated && u.movable && u.container == kNoContainer && !l1_.departing(u.id);
}

bool TacticalBattle::retreat_cancellable(int32_t player) const {
    return retreat_rules().cancellable(player, retreat_.side, retreat_.complete, retreat_.flight.state);
}

bool TacticalBattle::cancel_retreat(int32_t player, bool by_player) {
    if (!retreat_cancellable(player)) return false;
    const auto side = static_cast<uint8_t>(retreat_.side);
    RetreatCancel rec;
    rec.player = player;
    rec.by_player = by_player;
    std::vector<objects::ObjectId> stop;
    for (const Unit& u : units_) {
        if (!retreat_side_unit(u, side) || !u.alive || u.retreated) continue;
        combat_->set_flag(u.id, tc::kUnitRetreating, false);
        if (!retreat_listed(u, side)) continue;  // the retreat list (vf8): what the start turned
        rec.units.push_back(u.id);
        if (space_) stop.push_back(u.id);
    }
    // Space 0x532ee0: each unit of the retreat list gets a locomotor stop (the start's heading turn ends). [port] a
    // squadron is not stopped (retail's list holds its container; TEAM_LOCOMOTOR's stop forwarding is untraced), so a
    // Dead_Stop member keeps the start's heading (#88; no battle path enters Dead_Stop yet).
    if (movement_ && !stop.empty()) movement_->stop(stop);
    retreat_.clear();
    records_.retreat_cancels_.push_back(std::move(rec));
    return true;
}

int32_t TacticalBattle::retreat_block(int32_t player) const {
    return retreat_rules().gate(*this, player, retreat_.side).block;
}

int32_t TacticalBattle::retreat_refusal(int32_t player) const {
    return retreat_rules().gate(*this, player, retreat_.side).refusal;
}

float TacticalBattle::retreat_allowed_progress(int32_t player) const {
    return retreat_off(player) ? 1.0f : retreat_rules().allowed_progress();
}

float TacticalBattle::retreat_seconds_left() const {
    if (retreat_.side < 0 || retreat_.complete) return -1.0f;
    return retreat_rules().seconds_left(retreat_.deadline);
}

float TacticalBattle::retreat_countdown_progress() const {
    if (retreat_.side < 0 || retreat_.complete) return -1.0f;
    const int32_t player = side_player(static_cast<uint8_t>(retreat_.side));
    return retreat_rules().progress(retreat_.deadline, retreat_duration(player));
}

void TacticalBattle::retreat_policy() {
    if (!(cfg_.retreat_ratio > 0.0f) || !retreat_rules().ready(retreat_.side)) return;
    for (uint8_t side = 0; side < 2; ++side)
        if (side_power(side) < cfg_.retreat_ratio * side_power(static_cast<uint8_t>(1 - side))) {
            request_retreat(side_player(side));
            return;
        }
}

bool TacticalBattle::retreat_flight(uint8_t side, bool starting) {
    if (!starting) return !rt_flight_tick(*services_.tick.mode);
    bt_retreat_attrition(side, *services_.tick.rng);  // vf12 before jump-out, once
    return rt_begin_flight(*services_.tick.mode, side);
}

void TacticalBattle::remove_retreating(TacticalMode& mode, uint8_t side) {
    // Post-retreat (vf11): the retreating units leave the map and are preserved in the galaxy. Playtest QA D1: every other
    // object of the player dies (BT §3.4): in space that is what cannot jump out, the station and other units without a
    // locomotor. They go through this tick's combat phase D like the attrition victims, so they break up and count as losses.
    // trl2 t05 (TRL2_A_RE_ANSWERS Q3, land vf8 0x534d90 / vf11 0x535900 [H]): on land a TRANSPORT object is always kept;
    // the listed units (a locomotor: the side's movers, team members and garrisoned units included) are kept only while
    // the retreating player or an ally holds an object with Reinforcement_Enabling_Radius > 0, else they die too;
    // everything else of the player (structures, turrets, pads, captured points, markers) dies with the normal death.
    // #84: the list was taken at the request (retreat_.land), so units made during the countdown are not listed;
    // units with destroyed engines still count as retreatable.
    {
        const objects::ObjectStore* st = &mode.primary();
        bool rp_held = space_;
        if (!space_) {
            const int32_t r = side_player(side);
            const objects::GameObjectTypes& types = catalog_->types();
            for (const objects::ObjectHandle h : st->all_objects()) {
                if (rp_held) break;
                if (!st->alive(h) || st->dying(h) || st->type(h) >= types.size()) continue;
                if (!(types.get(st->type(h), objects::tags::Reinforcement_Enabling_Radius) > 0.0f)) continue;
                const int32_t o = st->owner(h);
                rp_held = o == r || (o >= 0 && owner_side(o) == side && !combat_->is_enemy(r, o));
            }
        }
        for (const Unit& u : units_) {
            if (!retreat_side_unit(u, side) || !u.alive || u.retreated || rt_listed(u.id)) continue;  // flown out
            if (!space_ && st->alive(u.h) && st->has_behavior(u.h, objects::beh::Transport)) continue;
            const bool listed = space_ ? u.movable
                                       : std::find(retreat_.land.begin(), retreat_.land.end(), u.id) !=
                                             retreat_.land.end();
            if (listed && rp_held) continue;
            bt_.add_attrition(u.id);
        }
    }
    for (Unit& u : units_) {
        if (!retreat_side_unit(u, side) || !u.alive || u.retreated) continue;
        // battle host: retreat attrition victims stay to be killed at this tick's combat phase D (§4.9)
        if (bt_.has_attrition(u.id)) continue;
        // aud1 t05 / TRU1 t06 (legacy docs/re/AUDIO.md §9.6, TRU1_C_RE §2.3): the jump sound plays when the flight releases the unit
        // (rt_flight_tick), not here; without the retreat cinematic nothing flies and no jump sound plays.
        remove_unit(mode, u, RemovalCause::Retreat);
    }
    // #87 (vf11 0x5335f0 [H]): the post-retreat destroys every remaining object of the player that is not retreated, not
    // inside a retreated flagship and not a fleet object (0x391310(obj, 0)). In space that includes the campaign ground
    // special weapon (bt_ground_special_weapons: a special weapon object without a battle unit, no fleet); it is removed
    // like the port's other non-unit objects, and the L1 pass drops its special weapon record. [port] other non-unit
    // objects of the player (none the space battle creates for it) are not swept.
    if (space_) {
        objects::ObjectStore& st = mode.primary();
        const int32_t r = side_player(side);
        std::vector<objects::ObjectHandle> gone;
        for (const objects::ObjectHandle h : st.owned_by(r))
            if (st.alive(h) && !st.dying(h) && l1_.special_weapons().has(st.id(h)) && !unit_by_id(st.id(h))) gone.push_back(h);
        for (const objects::ObjectHandle h : gone) mode.destroy(h);
    }
}

std::vector<float> TacticalBattle::retreat_pursue_factors() const {
    // trn1 t06 (MOVEMENT §3.4 item 6, 0x376990): per player, x its faction's pursue factor for the battle's mode while
    // another (non-neutral) player's retreat runs; 1 otherwise. "Neutral" = the first player whose faction is Is_Neutral
    // (0x294aa0), as retail.
    const size_t n = galaxy_ ? galaxy_->players().size() : 0;
    std::vector<float> out(n, 1.0f);
    const int32_t r = retreating_player();
    if (r < 0 || !rules_) return out;
    int32_t neutral = -1;
    for (size_t p = 0; p < n && neutral < 0; ++p)
        if (bt_owner_neutral(static_cast<int32_t>(p))) neutral = static_cast<int32_t>(p);
    for (size_t p = 0; p < n; ++p) {
        if (static_cast<int32_t>(p) == r || static_cast<int32_t>(p) == neutral) continue;
        const galactic::ConflictFactionInfo& fi = rules_->faction(galaxy_->players()[p].faction);
        out[p] = space_ ? fi.space_retreat_pursue : fi.land_retreat_pursue;
    }
    return out;
}

bool TacticalBattle::retreat_side_unit(const Unit& u, int32_t side) const {
    return static_cast<int32_t>(u.side) == side && !(u.participant < parts_.size() && parts_[u.participant].third);
}

bool TacticalBattle::rt_listed(objects::ObjectId id) const {
    return retreat_.flight.state != 0 && std::find(retreat_.flight.list.begin(), retreat_.flight.list.end(), id) != retreat_.flight.list.end();
}

void TacticalBattle::rt_move(TacticalMode& mode, objects::ObjectId id, float step) {
    // Non-forced teleport step along the flight direction (0x3a8f90 flag 0): store, combat and trees follow.
    Unit* u = unit_by_id(id);
    if (!u || !u->alive || u->retreated) return;
    objects::ObjectStore& st = mode.primary();
    if (!st.alive(u->h)) return;
    const Vec3 p0 = st.position(u->h);
    const Vec3 p{p0.x + retreat_.flight.dir.x * step, p0.y + retreat_.flight.dir.y * step, p0.z + retreat_.flight.dir.z * step};
    st.set_position(u->h, p);
    if (combat_->has_unit(u->id)) combat_->set_position(u->id, tv(p));
    mode.trees().update(static_cast<tactical::EntityHandle>(u->id), mode.bounds_of(u->h));
}

bool TacticalBattle::rt_begin_flight(TacticalMode& mode, uint8_t side) {
    // Countdown end, state 1 -> 2 (§2.2): the cinematic runs only in space with In_Game_Cinematics; otherwise state 2
    // ends at its first update and the retreat completes at once (no flight).
    retreat_.flight = RetreatFlight{};
    if (!space_ || !l1_.cinematics_enabled() || !movement_) return false;
    objects::ObjectStore& st = mode.primary();
    const objects::GameObjectTypes& types = catalog_->types();
    // The retreat list (vf8 §2.1, pruned at the countdown end): the side's live units with a locomotor. [port] Battle units
    // in units_ order (the store order of their creation); a Hyperspace_Away departure and this tick's attrition victims
    // are left out.
    std::vector<objects::ObjectId> list;
    for (const Unit& u : units_) {
        if (!retreat_side_unit(u, side) || !u.alive || u.retreated || !u.movable || !st.alive(u.h)) continue;
        if (l1_.departing(u.id)) continue;
        if (bt_.has_attrition(u.id)) continue;
        list.push_back(u.id);
    }
    // Direction (0x49e060): (-1, 0, 0) turned by the marker's pitch and yaw = opposite the marker's facing. [port] No
    // Attacker Entry marker (scenario maps): the attacker side's fallback anchor / facing.
    Vec3 mpos = deployment_.anchor[1], mface = deployment_.facing[1];
    (void)bt_attacker_entry(mpos, mface);
    {
        const float len = dmath::sqrt(mface.x * mface.x + mface.y * mface.y + mface.z * mface.z);
        retreat_.flight.dir = len > 0.0f ? Vec3{-mface.x / len, -mface.y / len, -mface.z / len} : Vec3{-1.0f, 0.0f, 0.0f};
    }
    const Vec3 face = retreat_.flight.dir;
    // Formation (0x534110): largest Tactical_Health first (stable), each stopped and teleported to a free spot around the
    // marker (radius 2500), oriented away from the marker; then nearest first to the point 10000 out along that way.
    std::vector<std::pair<int32_t, objects::ObjectId>> by_health;  // Tactical_Health is an int field
    for (const objects::ObjectId id : list) {
        const Unit* u = unit_by_id(id);
        by_health.emplace_back(types.get(u->type, objects::tags::Tactical_Health), id);
    }
    std::stable_sort(by_health.begin(), by_health.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    constexpr uint64_t kLayer20 = 0x20;  // Space_Layer 0x20: never a blocker (space_member_spots)
    for (const auto& e : by_health) {
        Unit* u = unit_by_id(e.second);
        // Blockers: every other live object with a model box (as space_member_spots), at its current place.
        std::vector<FreePlacementBox> blockers;
        for (const objects::ObjectHandle h : st.all_objects()) {
            if (h == u->h || !st.alive(h) || st.dying(h)) continue;
            const objects::TypeIndex t = st.type(h);
            if (t >= types.size() || types.get(t, objects::tags::Is_Decoration)) continue;
            if (st.has_behavior(h, objects::beh::Projectile) || types.get(t, objects::tags::Space_Layer) == kLayer20) continue;
            const tactical::Aabb b = mode.bounds_of(h);
            if (!(b.max.x > b.min.x) && !(b.max.y > b.min.y)) continue;
            blockers.push_back({b.min.x, b.min.y, b.max.x, b.max.y});
        }
        float qx = mpos.x, qy = mpos.y;
        if (const BattleCatalog::ModelInfo* m = catalog_->model_info(u->type, true); m && m->has_bounds) {
            const FreePlacementBox local{m->min[0], m->min[1], m->max[0], m->max[1]};
            if (!find_free_placement(mpos.x, mpos.y, local, blockers, kFormationRadius, qx, qy)) {
                qx = mpos.x;
                qy = mpos.y;
            }
        }
        const Vec3 p{qx, qy, 0.0f};
        // Stop (locomotor vf +0x200): out of path following, the coordinator owns the position until the end.
        movement_->remove_unit(u->id);
        u->movable = false;
        if (abilities_->has_object(u->id)) abilities_->set_locomotor_busy(u->id, true);
        st.set_position(u->h, p);
        st.set_facing(u->h, face);
        if (combat_->has_unit(u->id)) combat_->set_position(u->id, tv(p));
        mode.trees().update(static_cast<tactical::EntityHandle>(u->id), mode.bounds_of(u->h));
    }
    const Vec3 far{mpos.x + face.x * kSortDistance, mpos.y + face.y * kSortDistance, 0.0f};
    std::vector<std::pair<float, objects::ObjectId>> by_dist;
    for (const auto& e : by_health) {
        const Vec3 p = st.position(unit_by_id(e.second)->h);
        const float dx = far.x - p.x, dy = far.y - p.y, dz = far.z - p.z;
        by_dist.emplace_back(dmath::sqrt(dx * dx + dy * dy + dz * dz), e.second);
    }
    std::stable_sort(by_dist.begin(), by_dist.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& e : by_dist) retreat_.flight.list.push_back(e.second);
    retreat_.flight.state = 2;
    bt_.mark_used();
    return true;
}

bool TacticalBattle::rt_flight_tick(TacticalMode& mode) {
    ++retreat_.flight.counter;  // [port] the cinematic camera's counter: one step per frame (counter > 19: the stretch effect, not modelled)
    const int32_t c = retreat_.flight.counter;
    const int32_t n = static_cast<int32_t>(retreat_.flight.list.size());
    if (retreat_.flight.state == 2) {
        if (c > kFlightEndFrame) {
            retreat_.flight.state = 4;  // the cinematic is still running
        } else if (c < kReleaseFrame) {
            for (const objects::ObjectId id : retreat_.flight.list) rt_move(mode, id, kCreepStep);
            return false;
        } else {
            objects::ObjectStore& st = mode.primary();
            if (retreat_.flight.release == retreat_.flight.sound) {
                // The released unit's jump sound (legacy docs/re/AUDIO.md §9.6; presentation log). [port] obj +0x3a0 bits 0x40 / 0x80 are
                // not modelled.
                if (retreat_.flight.release >= 0 && retreat_.flight.release < n)
                    if (const Unit* u = unit_by_id(retreat_.flight.list[static_cast<size_t>(retreat_.flight.release)]); u && u->alive && !u->retreated && st.alive(u->h))
                        records_.hyperspace_sfx_.push_back({HyperspaceSfx::Kind::Depart, u->id, u->type, st.owner(u->h), st.position(u->h)});
                ++retreat_.flight.sound;
            }
            const int32_t released = std::min(retreat_.flight.release, n - 1);
            const float flight = retreat_flight_increment(side_player(static_cast<uint8_t>(retreat_.side)));
            for (int32_t i = 0; i < n; ++i) rt_move(mode, retreat_.flight.list[static_cast<size_t>(i)], i <= released ? flight : kCreepStep);
            if (--retreat_.flight.wait < 1) {
                retreat_.flight.release = std::min(retreat_.flight.release + 1, n - 1);
                retreat_.flight.wait = retreat_increment_frames(side_player(static_cast<uint8_t>(retreat_.side)));
            }
            return false;
        }
    }
    // State 4 (0x533e30): past counter 180 the player's star bases die (remove_retreating kills every object of the player
    // that did not leave, the station included, through this tick's combat phase D). [port] The camera's own end is not
    // modelled: the wait ends there.
    if (c <= kBaseKillFrame) return false;
    // trl2 t05 (TRU1_C_RE §2.4, MCX4_T15_RE_ANSWERS): each star base of the retreating side first spawns its type's
    // Retreat_Self_Destruct_Explosion at its position (no draw). [port] star base = a starbase participant's live unit.
    objects::ObjectStore& st = mode.primary();
    const objects::GameObjectTypes& types = catalog_->types();
    for (const Unit& u : units_) {
        if (u.side != static_cast<uint8_t>(retreat_.side) || !u.alive || u.retreated || u.participant >= parts_.size() ||
            !parts_[u.participant].starbase || !st.alive(u.h))
            continue;
        // ledger: consumes GameObjectType.Retreat_Self_Destruct_Explosion
        const objects::TypeIndex x = types.get(static_cast<objects::TypeIndex>(u.type), objects::tags::Retreat_Self_Destruct_Explosion);
        if (x != objects::kNone && x < types.size()) spawn_particle(mode, static_cast<int32_t>(x), st.position(u.h), st.owner(u.h));
    }
    return true;
}

}  // namespace alamo::sim
