#include "tactical_battle_internal.hpp"
#include "alamo/sim/reinforcement.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

// ---- P host (owner: game host agent): human reinforcements (Reinforce, legacy docs/re/COMMANDS.md id 12) ------------------------------

float TacticalBattle::population_used(int32_t player) const {
    if (!space_) {
        // trl2 t02 (BKG1_RE_ANSWERS §7.1 [H]). 0x29bcd0: the company type's object gets the whole pop, a listed member
        // pop / Company_Units count. Skirmish start forces (0x2a4fc0 -> 0x29e960 with the population flag off) are not
        // registered; campaign arrivals are (0x2a00b0). A timed landing in flight holds the whole company (0x2b5fe0) and
        // its unloaded members join only at the unload's finish (0x6438a0).
        const auto registered = [&](const Participant& P) { return P.owner == player && !(cfg_.skirmish && !P.reserve); };
        // #86 (TRL2_A_RE_ANSWERS Q2.2 [H]): 0x2a00b0 places the start forces without registering the contents its special
        // branches take - a Unique_Ground_Unit type (+0x1b60, the stand-in branch; [port] the hero is spawned as itself)
        // and a Stay_In_Transport_During_Ground_Battle type (+0x2d, carried into a structure - hero_holder, #685 row 1 - or
        // the transport; [port] it stands on the field). Reinforcement unloads (0x6438a0) were not read for these branches:
        // they count as before.
        const objects::GameObjectTypes& types = catalog_->types();
        // The branches take container contents only: a single object (no members) is registered at 0x2a1afa whatever its type.
        const auto start_unregistered = [&](const Participant& P, uint32_t t) {
            if (P.reserve || t >= types.size() || rules_->type(P.type).members.empty()) return false;
            if (types.get(t, objects::tags::Stay_In_Transport_During_Ground_Battle)) return true;
            const std::string_view name = ascii_trim(types.get(t, objects::tags::Unique_Ground_Unit));
            return !name.empty() && types.resolve_name(name) != objects::kNone;
        };
        std::vector<std::pair<objects::ObjectId, float>> list;
        std::vector<objects::ObjectId> held;
        for (const Landing& l : deployment_.landings) {
            if (!l.timed || l.state == 3 || l.participant >= parts_.size() || !registered(parts_[l.participant])) continue;
            list.emplace_back(l.id, parts_[l.participant].pop);
            held.insert(held.end(), l.units.begin(), l.units.end());
        }
        for (const Unit& u : units_) {
            if (!u.alive || u.retreated || u.participant >= parts_.size()) continue;
            const Participant& P = parts_[u.participant];
            if (!registered(P) || P.pop == 0.0f) continue;
            if (start_unregistered(P, u.type)) continue;
            if (std::find(held.begin(), held.end(), u.id) != held.end()) continue;
            int32_t members = 0;
            for (const auto& [mt, n] : rules_->type(P.type).members) members += n;
            list.emplace_back(u.id, members > 0 ? P.pop / static_cast<float>(members) : P.pop);
        }
        std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        float sum = 0.0f;
        for (const auto& e : list) sum += e.second;
        const float whole = std::floor(sum);
        return sum - whole > catalog_->allow_reinforcement_fraction() ? whole + 1.0f : whole;
    }
    float used = 0.0f;
    std::vector<uint8_t> counted(parts_.size(), 0);
    for (const Unit& u : units_)
        if (u.alive && !u.retreated && parts_[u.participant].owner == player && !counted[u.participant]) {
            counted[u.participant] = 1;
            used += parts_[u.participant].pop;
        }
    // #1168 (AI_GALACTIC_3 §3.2 [H]): rounded as on land, (int)sum + 1 past Allow_Reinforcement_Percentage_Normalized
    const float whole = std::floor(used);
    return used - whole > catalog_->allow_reinforcement_fraction() ? whole + 1.0f : whole;
}

std::vector<TacticalBattle::IconLink> TacticalBattle::icon_links() const {
    std::vector<IconLink> out;
    std::vector<objects::ObjectId> by_part(parts_.size(), objects::kNoObjectId), by_cont(teams_.containers.size(), objects::kNoObjectId);
    for (const Unit& u : units_) {  // ascending id
        if (!u.alive || u.retreated || !u.movable) continue;
        objects::ObjectId* lead = u.container < by_cont.size()     ? &by_cont[u.container]
                                  : u.participant < by_part.size() ? &by_part[u.participant]
                                                                   : nullptr;
        if (!lead) continue;
        if (*lead == objects::kNoObjectId) *lead = u.id;
        out.push_back({u.id, *lead});
    }
    return out;
}

float TacticalBattle::population_cap(int32_t player) const {
    if (!galaxy_ || player < 0 || static_cast<size_t>(player) >= galaxy_->players().size()) return -1.0f;
    if (!space_) return l1_.battle_mode() ? land_population_cap(player, l1_.battle_mode()->primary(), l1_.battle_mode()->types()) : -1.0f;  // #1039
    return rules_->faction(galaxy_->players()[static_cast<size_t>(player)].faction).space_unit_cap;
}

// A2 tactical (AI_GALACTIC_3 §3.3 [H]); moved here from BattleAi::population_cap (#1039) so the HUD reads the same rule.
float TacticalBattle::land_population_cap(int32_t player, const objects::ObjectStore& st, const objects::GameObjectTypes& types) const {
    const auto& ps = galaxy_->players();
    const uint32_t f = player >= 0 && static_cast<size_t>(player) < ps.size() ? ps[static_cast<size_t>(player)].faction : galactic::kNoIndex;
    const auto& factions = galaxy_->rules().factions;
    int32_t capacity = f < factions.size() ? factions[f].base_population_capacity : 0;
    const auto add_owned = [&](int32_t q) {
        for (const objects::ObjectHandle h : st.owned_by(q))
            if (st.active(h) && st.type(h) < types.size()) capacity += types.get(st.type(h), objects::tags::Additional_Population_Capacity);
    };
    if (skirmish_land()) {
        const float curve = skirmish_land_unit_cap(player);
        for (int32_t q = 0; q < static_cast<int32_t>(ps.size()); ++q)
            if (q == player || !combat_->is_enemy(player, q)) add_owned(q);
        const float cap = static_cast<float>(capacity);
        return curve < 0.0f ? cap : std::min(cap, curve);
    }
    const float planet_cap = static_cast<float>(galaxy_->rules().constants.max_ground_forces_on_planet);
    if (player == req_.info.defender) return planet_cap;
    add_owned(player);
    return std::min(planet_cap, static_cast<float>(capacity));
}

std::vector<TacticalBattle::Reserve> TacticalBattle::reserves(int32_t player) const {
    std::vector<Reserve> out;
    for (const Participant& p : parts_) {
        if (!p.available_to(player)) continue;
        Reserve r;
        r.galactic_id = p.galactic_id;
        r.type = p.type;
        r.population = p.pop;
        r.units = static_cast<uint32_t>(spawn_types(p).size());
        out.push_back(r);
    }
    return out;
}

cmd::RejectReason TacticalBattle::reinforce_gate(int32_t player, uint32_t part, const TacticalMode* mode) const {
    using R = cmd::RejectReason;
    if (part >= parts_.size()) return R::InvalidUnit;
    const Participant& p = parts_[part];
    // #1176: the hyperspace hold does not refuse; the arriving ship waits hidden in state 4 (arrival_service).
    const ReinforcementGate gate{.disabled = reinforcements_off(player),
                                 .finished = finished_,
                                 .retreating = retreat_.side == static_cast<int32_t>(p.side),
                                 .has_movement = movement_ != nullptr,
                                 .has_player = galaxy_ && player >= 0 && static_cast<size_t>(player) < galaxy_->players().size()};
    return gate.check(player, p, [&] {
        const float cap = !space_ && mode ? land_population_cap(player, mode->primary(), mode->types()) : population_cap(player);
        return ReinforcementCapacity{population_used(player), cap};
    });
}

// a1i t05 (A1_READINGS §35.4 item 3): the campaign land refusals (silent): a type that stays in its transport during ground
// battles, or one the battle planet restricts (0x373490).
objects::ObjectId TacticalBattle::hero_holder(const TacticalMode& mode, int32_t owner) const {
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::ObjectStore& st = mode.primary();
    objects::ObjectId best = objects::kNoObjectId;
    float best_health = 0.0f;
    for (const objects::ObjectHandle h : st.all_objects()) {  // object order
        if (!st.alive(h) || st.dying(h) || st.owner(h) != owner) continue;
        const objects::TypeIndex t = st.type(h);
        // ledger: consumes GameObjectType.Can_Contain_Heroes_During_Ground_Battle (#685 row 1; [port] the pick only, see the header)
        if (t >= types.size() || !types.get(t, objects::tags::Can_Contain_Heroes_During_Ground_Battle)) continue;
        const float hp = st.health(h);
        if (best == objects::kNoObjectId || hp > best_health) {
            best = st.id(h);
            best_health = hp;
        }
    }
    return best;
}

bool TacticalBattle::reinforce_type_refused(const Participant& p) const {
    if (space_ || cfg_.skirmish) return false;
    const objects::GameObjectTypes& types = catalog_->types();
    if (p.type < types.size() && types.get(p.type, objects::tags::Stay_In_Transport_During_Ground_Battle)) return true;
    return galaxy_->planet_restricts(req_.info.planet, p.type);
}

cmd::RejectReason TacticalBattle::reinforce_block(int32_t player, objects::ObjectId galactic_id) const {
    using R = cmd::RejectReason;
    for (uint32_t i = 0; i < parts_.size(); ++i) {
        const Participant& p = parts_[i];
        if (p.galactic_id != galactic_id || !p.available_to(player)) continue;
        if (const R r = reinforce_gate(player, i, l1_.battle_mode()); r != R::None) return r;
        return reinforce_type_refused(p) ? R::NotAllowed : R::None;
    }
    return R::InvalidUnit;
}

float TacticalBattle::space_drop_facing_deg(int32_t player) const {
    if (campaign_space()) return player_drop_yaw(player);
    uint8_t side = 0;
    for (const Participant& p : parts_)
        if (p.owner == player) {
            side = p.side;
            break;
        }
    const Vec3 f = side_facing(side);
    return static_cast<float>(dmath::atan2(static_cast<double>(f.y), static_cast<double>(f.x)) * (180.0 / dmath::kPi));
}

bool TacticalBattle::space_drop_valid(const TacticalMode& mode, int32_t player, objects::ObjectId key, float x, float y,
                                      float facing_deg, float sweep) const {
    const ReinforcementDrop drop{parts_, player, key, x, y};
    const objects::GameObjectTypes& types = mode.types();
    const auto prevented = [&] {
        return space_drop_prevented(mode.primary(), types.size(), player, x, y,
                                    [&](objects::TypeIndex t) { return types.get(t, objects::tags::Reinforcement_Prevention_Radius); },
                                    [&](int32_t a, int32_t b) { return combat_->is_enemy(a, b); });
    };
    const auto unoccupied = [&](const Participant& part) {
        if (!movement_) return false;
        const auto ti = static_cast<objects::TypeIndex>(flies_as_transport(part) ? spawn_types(part).front() : part.type);
        if (ti >= types.size()) return false;
        const mv::UnitDesc ud = mv::unit_desc_from_type(types, ti);
        auto layer = static_cast<uint32_t>(types.get(ti, objects::tags::Space_Layer));
        if (layer == 0) layer = 4u;
        double sn = 0.0, cs = 1.0;
        dmath::sincos(static_cast<double>(facing_deg) * (dmath::kPi / 180.0), sn, cs);
        const mv::V2 to{x, y};
        const mv::V2 from{x - sweep * static_cast<float>(cs), y - sweep * static_cast<float>(sn)};
        const float now = static_cast<float>(frame_);
        return movement_->space().query_segment(from, to, now, now + 115.0f, ud.radius, layer | 8u, tc::kNoObject, true, frame_) == 0;
    };
    return drop.space_valid(mode.bounds(), prevented, [&] { return fog_reinforce_point_ok(player, x, y); }, unoccupied);
}

bool TacticalBattle::reinforce_point_ok(const TacticalMode& mode, int32_t player, objects::ObjectId galactic_id, float x,
                                        float y) const {
    if (!std::isfinite(x) || !std::isfinite(y)) return false;
    if (space_)  // #1169: the human drop test is the AI's (box, prevention, fog, occupancy sweep)
        return space_drop_valid(mode, player, galactic_id, x, y, space_drop_facing_deg(player), catalog_->space_reinforcement_sweep());
    return land_drop_valid(mode, player, galactic_id, x, y, true, catalog_->use_reinforcement_points());
}

cmd::RejectReason TacticalBattle::order_reinforce(TacticalMode& mode, uint8_t player, objects::ObjectId galactic_id, float x, float y,
                                                  SimRng& rng, bool script) {
    using R = cmd::RejectReason;
    if (finished_ || !movement_) return R::NotAllowed;
    // #1172 (docs/re/REINFORCE_UNIT.md "Battle decided", 0x403cb0 [H]): ReinforceEvent Execute does nothing once the
    // victory monitor (mode +0x28, VictoryMonitorClass) has declared a winner (+0x20, set with the countdown by 0x343b90),
    // so a human or AI Reinforce during the victory countdown is refused. A script drop (Reinforce_Unit 0x6a0400) is not
    // an event and has no such gate.
    if (victory_.declared && !script) return R::NotAllowed;
    if (!std::isfinite(x) || !std::isfinite(y)) return R::InvalidPosition;
    for (uint32_t i = 0; i < parts_.size(); ++i) {
        Participant& p = parts_[i];
        if (p.galactic_id != galactic_id || !p.available_to(player)) continue;
        // #1168: the one gate (owner, undeployed, switch, retreat, hold, room 0x2b03e0), every issuer and the HUD's read
        // #1174: a script drop (script_reinforce) has no gate: its room rule and spot were settled by the caller.
        if (!script)
            if (const R r = reinforce_gate(static_cast<int32_t>(player), i, &mode); r != R::None) return r;
        // #1169: space drop validity 0x4d6fd0 (TACTICAL_GAPS §4.2) - outside the box, inside a non-allied prevention radius,
        // fogged (force 1) or swept by an arrival -> refused.
        if (space_ && !script &&
            !space_drop_valid(mode, static_cast<int32_t>(player), galactic_id, x, y, space_drop_facing_deg(player),
                              catalog_->space_reinforcement_sweep()))
            return R::InvalidPosition;
        if (!space_) {
            // a1h t06 (TACTICAL_GAPS §4.2.2 item 5): Execute re-runs the drop validity (force 0, landing rule on, movers
            // ignored only for an AI issuer); a refused drop is refused whole. Then the company layout around (x, y),
            // turned by the side's yaw - the slots just tested.
            const bool human = player < galaxy_->players().size() && galaxy_->players()[player].human;
            if (!script && !land_drop_valid(mode, static_cast<int32_t>(player), galactic_id, x, y, human,
                                            catalog_->use_reinforcement_points()))
                return R::InvalidPosition;
            // a1i t05 (A1_READINGS §35.4 item 3): campaign refusals after the validity (silent): a type that stays in its
            // transport during ground battles, or one the battle planet restricts (0x373490). [port] A transport whose
            // contents hold such a type cannot be in the port's pool (it holds companies). The "battle decided" gate is above (#1172).
            if (!script && reinforce_type_refused(p)) return R::NotAllowed;
            const float yaw = drop_yaw(p.side);
            const LandDropShape shape = land_drop_shape(p.type);
            LandDropLayout lay = land_drop_layout(shape, x, y, yaw);
            if (lay.ok && p.other_type < 0) {
                // a1i t04 (A1_READINGS §35.3): a company with a Company_Transport_Unit comes down in its landing object at
                // (x, y); the members leave it for the unload offsets (0x643130: the team grid from 3.0 x the team
                // bounds, turned by the landing's yaw) [port: placed there at once, snapped to a passable cell of their
                // movement class; no exit move]. Without one the members drop at the validity layout's slots [port].
                Landing landing = spawn_landing(mode, p, x, y);
                landing.participant = i;
                deployment_.drop_pos.clear();
                // q6 t19 (SKIRMISH_SETUP §3.1 item 3): in skirmish a pool type without a Company_Transport_Unit cannot be
                // dropped (0x2b5fe0 returns null: no landing object, no members).
                if (landing.id == objects::kNoObjectId && cfg_.skirmish) return R::NotAllowed;
                if (landing.id != objects::kNoObjectId) {
                    lay = land_drop_layout(shape, x, y, yaw, 3.0f);
                    const objects::GameObjectTypes& types = catalog_->types();
                    for (const LandDropSlot& s : lay.slots) {
                        const mv::UnitDesc md = mv::unit_desc_from_type(types, s.type);
                        deployment_.drop_pos.push_back(snap_passable(Vec3{s.x, s.y, 0.0f}, movement_->classes().mask(md.movement_class), false));
                    }
                    // Exit targets: the step's team offset / vehicle slot, on a cell passable for its first member.
                    for (size_t g = 0, m = 0; g < lay.group_x.size(); ++g) {
                        const uint32_t t = m < lay.slots.size() ? lay.slots[m].type : 0u;
                        const mv::UnitDesc md = mv::unit_desc_from_type(types, t);
                        landing.targets.push_back(
                            snap_passable(Vec3{lay.group_x[g], lay.group_y[g], 0.0f}, movement_->classes().mask(md.movement_class), false));
                        m += shape.create_team ? std::min<size_t>(std::max<uint32_t>(shape.squad, 1u), lay.slots.size()) : 1u;
                    }
                    // s78j t01 (TACTICAL_COMBAT §3.1.1 "Units leaving a land landing object") [H], the untimed unload
                    // placing everything at once: team step j faces along its offset O_j (the layout's, before the
                    // passable-cell snap) from the landing centre, step 0 the landing's facing; a vehicle placed at its
                    // slot ends on the landing's facing (0x3a8710).
                    const Vec3 psi = mode.primary().facing(landing.h);
                    deployment_.drop_face.assign(lay.slots.size(), psi);
                    if (shape.create_team) {
                        const size_t k = std::min<size_t>(std::max<uint32_t>(shape.squad, 1u), lay.slots.size());
                        for (size_t g = 1, m = k; g < lay.group_x.size() && m < lay.slots.size(); ++g, m += k)
                            for (size_t q = m; q < std::min(m + k, lay.slots.size()); ++q)
                                deployment_.drop_face[q] = offset_facing(lay.group_x[g] - x, lay.group_y[g] - y);
                    }
                    if (cfg_.landing_unload_timed) {
                        deployment_.drop_face.clear();  // landing_service picks the facings step by step
                        // §35.2: the company stays inside; landing_service runs the state machine. The reserve leaves the
                        // pool now (deployed), its members spawn step by step.
                        landing.timed = true;
                        // mcx4 tac2: the attach frame (+0xb8, attach 0x643b00) the skirmish clearance delay counts from,
                        // held in the timer fields until state 1 sets them (skirmish only: campaign landings are unchanged)
                        if (cfg_.skirmish) landing.timer_start = frame_;
                        deployment_.drop_pos.clear();
                        (void)p.begin_deploy(false);
                        deployment_.landings.push_back(std::move(landing));
                        ++stats_.reinforcements;
                        return R::None;
                    }
                } else {
                    for (const LandDropSlot& s : lay.slots) deployment_.drop_pos.push_back(Vec3{s.x, s.y, 0.0f});
                }
                const size_t first = units_.size();
                deployment_.deploy_unload = landing.id != objects::kNoObjectId;
                deploy(mode, i, rng);
                deployment_.deploy_unload = false;
                deployment_.drop_pos.clear();
                deployment_.drop_face.clear();
                if (landing.id != objects::kNoObjectId) {
                    // [port] Every unload step runs at the order (the tactical AI takes the units at once, §35.3): the
                    // signal 0x19 record is posted now; the landing object stays for the steps' timers, then leaves.
                    LandingUnload rec;
                    rec.landing = landing.id;
                    rec.galactic_id = p.galactic_id;
                    rec.owner = p.owner;
                    rec.carried_type = p.type;
                    for (size_t k = first; k < units_.size(); ++k) rec.units.push_back(units_[k].id);
                    // mcx4 tac2 (MCX4_T10_RE_ANSWERS §16a / §15 [H], 0x644330): team members unless the owner's
                    // Disable_Reinforcement_Vulnerability entry is set, single objects always.
                    const bool gated = reinforcement_vulnerability_disabled(p.owner);
                    for (size_t k = first; k < units_.size(); ++k)
                        if (!gated || units_[k].container == kNoContainer) apply_elevated_vulnerability(units_[k].id);
                    records_.landings_unloaded_.push_back(std::move(rec));
                    landing.state = 3;
                    landing.remove_frame = frame_ + (static_cast<uint32_t>(landing.targets.size()) + 1u) * landing_step_frames(p.owner);
                    deployment_.landings.push_back(std::move(landing));
                }
                ++stats_.reinforcements;
                return R::None;
            }
        }
        if (space_ && p.other_type < 0) {  // Find_Free_Placement per member (A1_READINGS §35.4 item 4)
            std::vector<Vec3> spots;
            if (space_member_spots(mode, p, x, y, spots)) {
                deployment_.drop_pos = std::move(spots);
                const size_t first = units_.size();
                deploy(mode, i, rng);
                deployment_.drop_pos.clear();
                // mcx4 tac2 (MCX4_T10_RE_ANSWERS §16a [H]): 0x2bf2d0 ends with Apply_Elevated_Vulnerability on the arriving
                // object, or on each member of its team container; not gated.
                for (size_t k = first; k < units_.size(); ++k) apply_elevated_vulnerability(units_[k].id);
                space_reinforce_arrivals(mode, first, i);  // aitac t05
                ++stats_.reinforcements;
                return R::None;
            }
        }
        // [port] landing position: the battle's row-of-6 slots around the requested point (clamped to the mode bounds).
        const tactical::Aabb& b = mode.bounds();
        const Vec3 save_anchor = deployment_.anchor[p.side];
        const uint32_t save_placed = deployment_.placed[p.side];
        deployment_.anchor[p.side] = {std::clamp(x, b.min.x, b.max.x), std::clamp(y, b.min.y, b.max.y), 0.0f};
        deployment_.placed[p.side] = 0;
        const size_t first = units_.size();
        deploy(mode, i, rng);
        deployment_.anchor[p.side] = save_anchor;
        deployment_.placed[p.side] = save_placed;
        if (space_) {  // mcx4 tac2: the space drop 0x2bf2d0 (above) [port: the row-of-6 fallback placement]
            for (size_t k = first; k < units_.size(); ++k) apply_elevated_vulnerability(units_[k].id);
            space_reinforce_arrivals(mode, first, i);  // aitac t05
        }
        ++stats_.reinforcements;
        return R::None;
    }
    return R::InvalidUnit;
}

std::vector<objects::ObjectHandle> TacticalBattle::script_spawn_from_pool(TacticalMode& mode, objects::TypeIndex type, int32_t player,
                                                                          Vec3 position, SimRng& rng) {
    std::vector<objects::ObjectHandle> out;
    for (uint32_t i = 0; i < parts_.size(); ++i) {
        Participant& p = parts_[i];
        if (!p.available_to(player) || p.type != static_cast<uint32_t>(type)) continue;
        const tactical::Aabb& b = mode.bounds();
        const Vec3 save_anchor = deployment_.anchor[p.side];
        const uint32_t save_placed = deployment_.placed[p.side];
        deployment_.anchor[p.side] = {std::clamp(position.x, b.min.x, b.max.x), std::clamp(position.y, b.min.y, b.max.y), 0.0f};
        deployment_.placed[p.side] = 0;
        deployment_.drop_face.assign(spawn_types(p).size(), script_spawn_facing(position));  // as Spawn_Unit: toward the map origin
        const size_t first = units_.size();
        deploy(mode, i, rng);
        deployment_.drop_face.clear();
        deployment_.anchor[p.side] = save_anchor;
        deployment_.placed[p.side] = save_placed;
        std::vector<uint32_t> seen;
        for (size_t k = first; k < units_.size(); ++k) {
            const Unit& u = units_[k];
            if (u.container != kNoContainer && u.container < teams_.containers.size()) {
                if (std::find(seen.begin(), seen.end(), u.container) != seen.end()) continue;
                seen.push_back(u.container);
                out.push_back(teams_.containers[u.container].h);
            } else {
                out.push_back(u.h);
            }
        }
        return out;
    }
    return out;
}

// #1174 - Lua Reinforce_Unit host (docs/re/REINFORCE_UNIT.md).
bool TacticalBattle::script_reinforce(TacticalMode& mode, objects::TypeIndex type, int32_t player, bool has_location, Vec3 position,
                                      bool obey_zones, uint32_t block, SimRng& rng) {
    if (finished_ || !galaxy_ || player < 0 || static_cast<size_t>(player) >= galaxy_->players().size()) return false;
    // The script may name a type no side fielded (STORY_UNDERWORLD_ACTI_M01_LAND: IMPERIAL_STORMTROOPER_SQUAD on Kessel):
    // retail makes any type. Its types join the battle tables first, as Spawn_Unit of a company does, so the pool takes it.
    if (static_cast<uint32_t>(type) < catalog_->types().size() && static_cast<uint32_t>(type) < rules_->types.size())
        script_add_company_types(static_cast<uint32_t>(type));
    objects::ObjectId key = objects::kNoObjectId;
    if (!has_location) {
        // Add_Reinforcement: only a campaign battle has a pool to add to (0x28aa00 null in skirmish); the call returns nil.
        if (!cfg_.skirmish) add_built_reserve(player, static_cast<uint32_t>(type), key);
        return false;
    }
    if (!std::isfinite(position.x) || !std::isfinite(position.y) || player > 0xFF) return false;
    if (!add_built_reserve(player, static_cast<uint32_t>(type), key)) return false;
    const auto part = static_cast<uint32_t>(parts_.size() - 1);
    float x = position.x, y = position.y;
    bool ok = true;
    if (!space_) {
        if (obey_zones) {  // the room rule 0x2b03e0, land only, only when obeying the rules
            const float cap = land_population_cap(player, mode.primary(), mode.types());
            ok = reinforce_room(parts_[part].pop, population_used(player), cap);
        }
        Vec3 spot{};
        if (ok) ok = script_land_drop_spot(mode, player, key, position, obey_zones, spot);
        x = spot.x;
        y = spot.y;
    }
    if (ok) {
        parts_[part].script_block = block;
        ok = order_reinforce(mode, static_cast<uint8_t>(player), key, x, y, rng, true) == cmd::RejectReason::None;
    }
    if (!ok) parts_.pop_back();  // refused before anything spawned: the reserve leaves the pool again
    return ok;
}

bool TacticalBattle::script_reinforce_done(uint32_t block, std::vector<objects::ObjectId>& units) const {
    units.clear();
    if (block == 0) return false;
    for (uint32_t i = 0; i < parts_.size(); ++i) {
        const Participant& p = parts_[i];
        if (p.script_block != block) continue;
        if (!p.deployed) return false;
        for (const Landing& l : deployment_.landings)
            if (l.participant == i && l.timed && l.state != 3) return false;  // the unload's signal 0x19 comes later
        std::vector<uint32_t> seen;
        for (const Unit& u : units_) {
            if (u.participant != i) continue;
            if (u.container != kNoContainer && u.container < teams_.containers.size()) {
                if (std::find(seen.begin(), seen.end(), u.container) != seen.end()) continue;
                seen.push_back(u.container);
                units.push_back(teams_.containers[u.container].id);
            } else {
                units.push_back(u.id);
            }
        }
        return true;
    }
    return false;
}

bool TacticalBattle::script_land_drop_spot(const TacticalMode& mode, int32_t player, objects::ObjectId key, Vec3 at, bool obey_zones,
                                           Vec3& out) const {
    constexpr float kRange = 1000.0f;  // 0x447a0000, the Reinforce caller's radius
    constexpr float kTwoPi = 6.2831855f;
    const bool rp = catalog_->use_reinforcement_points();
    auto ring_point = [](Vec3 c, float r, float a) {
        float sn = 0.0f, cs = 1.0f;
        dmath::sincos(a, sn, cs);
        return Vec3{cs * r + c.x, sn * r + c.y, c.z};
    };
    if (obey_zones) {
        // The reinforcement points in range, nearest first (a multiset on the squared distance: ties keep GOM order).
        const objects::ObjectStore& st = mode.primary();
        const objects::GameObjectTypes& types = mode.types();
        std::vector<std::pair<float, objects::ObjectHandle>> near;
        for (const objects::ObjectHandle h : st.all_objects()) {  // GOM list +0x2f0
            if (!st.alive(h)) continue;
            const objects::TypeIndex t = st.type(h);
            if (t >= types.size() || !(types.get(t, objects::tags::Reinforcement_Enabling_Radius) > 0.0f)) continue;
            const int32_t o = st.owner(h);
            if (o < 0 || (o != player && combat_->is_enemy(player, o))) continue;  // 0x39a2c0: the owner is allied
            const Vec3 q = st.position(h);
            const float dx = at.x - q.x, dy = at.y - q.y, d2 = dx * dx + dy * dy;
            if (d2 <= kRange * kRange) near.emplace_back(d2, h);
        }
        std::stable_sort(near.begin(), near.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [d2, h] : near) {
            const float r = types.get(st.type(h), objects::tags::Reinforcement_Enabling_Radius) / 2.0f;
            for (float a = 0.0f; a < kTwoPi; a += 0.7853982f) {
                const Vec3 p = ring_point(st.position(h), r, a);
                if (land_drop_valid(mode, player, key, p.x, p.y, false, rp)) {
                    out = p;
                    return true;
                }
            }
        }
        return false;
    }
    for (float r = 0.0f; r < kRange; r += 50.0f) {
        float a = 0.0f;
        do {
            const Vec3 p = ring_point(at, r, a);
            if (land_drop_valid(mode, player, key, p.x, p.y, false, false)) {  // forced: no radius rule
                out = p;
                return true;
            }
        } while (r != 0.0f && (a += 0.3926991f) < kTwoPi);
    }
    return false;
}

}  // namespace alamo::sim
