// OI abilities - the unit-ability framework pieces of legacy docs/re/TACTICAL_GAPS.md §1 / §2.1 / §2.2 / §7.3-7.4 on top of
// the S9 AbilitySystem: SAP-init draws, Active_By_Default, the autofire driver, order cancel, event-driven classes
// (Combat_Bonus / Enhance_Defense auras, Battlefield_Modifier, Base_Power, Weatherproof, Retreat_Prevention,
// Enable_Ability), the handler bodies (DEPLOY, JET_PACK, BARRAGE, SPREAD_OUT, REPLENISH_WINGMEN, instant effects) and
// the HUNT / SELF_DESTRUCT / CONFUSE behaviours, proximity mines and the combat effect hook.
//
// RNG: every draw goes through draw_*() on the bound synced RNG (the tick's, or bind_rng() outside a tick), in the
// order the spec gives; no draw happens in a parallel phase (all of this runs in the combat tick's serial phase D or
// in command / Lua calls).
#include <algorithm>
#include <array>

#include "alamo/core/dmath.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/category_reduce.hpp"

namespace alamo::tactical::abilities {

using combat::CombatSystem;
using combat::ModList;

// ================================================================================================
// helpers
// ================================================================================================

float AbilitySystem::draw_unit() { return rng_ ? rng_->inline_unit_float() : 0.0f; }
float AbilitySystem::draw_float(float lo, float hi) { return rng_ ? rng_->range_float(lo, hi) : lo; }
int32_t AbilitySystem::draw_int(int32_t lo, int32_t hi) { return rng_ ? rng_->range_int(lo, hi) : lo; }

bool AbilitySystem::moving(const Obj& o) const {
    if (host_.moving) return host_.moving(o.id);
    if (o.combat_unit) return combat_->moved(o.id);  // [port] fallback: position changed since the last tick
    for (ObjectId m : o.members)
        if (alive_unit(m) && combat_->moved(m)) return true;
    return false;
}

void AbilitySystem::move_order(ObjectId id, Vec3 p, uint32_t frame, uint8_t type) {
    AbilityEvent e;
    e.kind = AbilityEventKind::MoveOrder;
    e.type = type;
    e.id = id;
    e.point = p;
    e.frame = frame;
    events_.push_back(e);
}

void AbilitySystem::stop_order(ObjectId id, uint32_t frame, int32_t hold) {
    event(AbilityEventKind::StopOrder, 0, id, kNoObject, frame);
    events_.back().value = hold;
}

void AbilitySystem::change_owner(Obj& o, int32_t owner, uint32_t frame) {
    // 0x38e5a0 (Hack / Tactical_Bribe / convert): the object and, for a team member, its container.
    auto one = [&](Obj& x) {
        if (x.dead || x.owner == owner) return;
        x.owner = owner;
        if (x.combat_unit) combat_->set_owner(x.id, owner);
        AbilityEvent e;
        e.kind = AbilityEventKind::OwnerChanged;
        e.id = x.id;
        e.value = owner;
        e.frame = frame;
        events_.push_back(e);
    };
    const ObjectId cid = o.container;
    one(o);
    if (cid != kNoObject)
        if (Obj* c = obj(cid)) one(*c);
}

uint32_t AbilitySystem::request_spawn(SpawnRequest r) {
    r.serial = spawn_serial_++;
    spawns_.push_back(r);
    return r.serial;
}

bool AbilitySystem::bind_spawn(uint32_t serial, ObjectId id) {
    for (Mine& m : mines_)
        if (m.serial == serial) {
            m.id = id;
            return true;
        }
    for (BuzzCloud& c : buzz_)  // mcx4 (§15): the Buzz_Droids cloud object
        if (c.serial == serial && c.id == kNoObject) {
            c.id = id;
            return true;
        }
    // REMAINING_GAPS §5.2: a DEPLOY_TROOPERS trooper joins its owner's trooper list (+0x10), spawn order.
    for (const SpawnRequest& r : spawns_)
        if (r.serial == serial && r.purpose == SpawnPurpose::Troopers) {
            Obj* o = obj(r.source);
            if (!o) return false;
            o->troopers.push_back(id);
            o->trooper_squads.push_back(r.squad);  // its squad (CU8F_T04_T06_RE §3.2)
            // in the timed machine the trooper hangs on its bone (Rope Slide, +0x3a2 |= 2) until state 5 ends;
            // it does not move until its LANDING has ended. The lock is taken at its first rope service (state 3): the
            // host binds between its event pass and the event clear, so a lock here would lose its Immobilised event.
            if (o->troop_state != 0)
                if (Obj* t = obj(id)) {
                    t->rope_state = 3;
                    t->rope_z = r.position.z;
                    t->rope_owner = o->id;
                }
            return true;
        }
    // mcx4 t06 (Spawn_Ability, MCX4_RE_ANSWERS_TACTICAL §14): the bomber of a user still waiting for it becomes the
    // tracked bomber (+0x39c); the orders follow at the user's next update.
    for (const SpawnRequest& r : spawns_)
        if (r.serial == serial && r.purpose == SpawnPurpose::Bomber) {
            Obj* o = obj(r.source);
            if (!o || o->dead) return false;
            for (SpecialState& sp : o->specials)
                if (data_->specials[sp.desc].cls == SpecialClass::Spawn && sp.phase == 2) {
                    sp.victims.assign(1, id);
                    sp.phase = 3;
                    return true;
                }
            return false;
        }
    // cu8f t06 (CU8F_T04_T06_RE §3.1): the LURE Particle_Effect object (LureDataPack +0x18). False (not bound:
    // the host removes it silently) when the lure was deactivated since the request, or its owner is gone.
    for (const SpawnRequest& r : spawns_)
        if (r.serial == serial && r.purpose == SpawnPurpose::LureEffect) {
            Obj* o = obj(r.source);
            if (!o || r.cancelled || o->dead) return false;
            o->lure_effect = id;
            return true;
        }
    return false;
}

float AbilitySystem::max_health_and_shield(ObjectId id) const {
    // (max tactical health 0x3727a0 + max shield 0x3725f0)
    return combat_->max_health(id) + combat_->max_shield_of(id);
}

bool AbilitySystem::map_rect(Vec3& lo, Vec3& hi) const {
    if (host_.map_rect && host_.map_rect(lo, hi)) return hi.x > lo.x && hi.y > lo.y;
    // [port] fallback: the bounding box of the live combat units, grown by 1000.
    bool any = false;
    for (size_t i = 0; i < combat_->unit_count(); ++i) {
        const ObjectId u = combat_->unit_id_at(i);
        if (!combat_->alive(u)) continue;
        const Vec3 p = combat_->position(u);
        if (!any) {
            lo = hi = p;
            any = true;
        }
        lo.x = std::min(lo.x, p.x);
        lo.y = std::min(lo.y, p.y);
        hi.x = std::max(hi.x, p.x);
        hi.y = std::max(hi.y, p.y);
    }
    if (!any) return false;
    lo.x -= 1000.0f;
    lo.y -= 1000.0f;
    hi.x += 1000.0f;
    hi.y += 1000.0f;
    return true;
}

// ================================================================================================
// creation: SAP init (§4.3) and Active_By_Default (§1.2)
// ================================================================================================

void AbilitySystem::sap_init(Obj& o, uint32_t frame, SimRng* rng) {
    // 0x37c050 (Init_From_Type 0x3989a0) [H draws, M path]: one synced Get_Int(now, now + interval) per special ability
    // with a service interval > 0 that is allowed in the mode (the first due frame stagger), Abilities list order.
    for (SpecialState& sp : o.specials) {
        const SpecialAbilityDesc& s = data_->specials[sp.desc];
        sp.victims.reserve(8);
        if (interval_of(s) <= 0 || !allowed(s)) continue;
        const auto now = static_cast<int32_t>(frame);
        sp.due = rng ? static_cast<uint32_t>(rng->range_int(now, now + interval_of(s))) : frame;
    }
}

void AbilitySystem::active_by_default(Obj& o, uint32_t frame) {
    // 0x3a82a0: the type's FIRST TWO Unit_Abilities_Data entries; each with Active_By_Default ->
    // Set_Unit_Ability_Active(obj, t, on, pos 0, owner, no target).
    const AbilityObjectDesc& d = desc(o);
    for (size_t i = 0; i < d.unit_abilities.size() && i < 2; ++i) {
        const UnitAbilityRecord& r = d.unit_abilities[i];
        if (!r.active_by_default) continue;
        if (o.dead) return;
        if (!active_state(o, r.type)) set_active(o, r.type, true, frame, kNoObject);
    }
}

void AbilitySystem::apply_active_by_default(ObjectId id, uint32_t frame) {
    if (Obj* o = obj(id)) {
        active_by_default(*o, frame);
        if (Obj* p = obj(id)) sync_combat(*p);
    }
}

// ================================================================================================
// autofire (§1.3) and order cancel (§1.1)
// ================================================================================================

bool AbilitySystem::set_ability_autofire(ObjectId id, uint8_t type, bool on) {
    // 0x3a78b0: slot byte +9 and the +0x100 map entry; Supports_Autofire required unless the owner is AI.
    Obj* o = obj(id);
    if (!o || type < 1 || type > kMaxAbilityType || !has(*o, type)) return false;
    const UnitAbilityRecord* r = record_of(*o, type);
    if (!r) return false;
    if (!r->supports_autofire && !combat_->ai_player(o->owner)) return false;
    o->autofire[type] = on ? 1 : 0;
    const uint32_t crc = r->gui_name_crc;
    for (auto& [c, v] : o->autofire_map)
        if (c == crc) {
            v = on ? 1 : 0;
            return true;
        }
    o->autofire_map.emplace_back(crc, static_cast<uint8_t>(on ? 1 : 0));
    return true;
}

bool AbilitySystem::autofire_on(ObjectId id, uint8_t type) const {
    const Obj* o = obj(id);
    if (!o) return false;
    const UnitAbilityRecord* r = record_of(*o, type);
    const uint32_t crc = r ? r->gui_name_crc : 0u;
    for (const auto& [c, v] : o->autofire_map)
        if (c == crc) return v != 0;
    return combat_->ai_player(o->owner);  // AI-controlled and not human (0x2814d0 / player +0x62)
}

void AbilitySystem::autofire_driver(Obj& o, ObjectId target, uint32_t frame) {
    // Issue_Auto_Target (0x38d730) for a targeting-acquired target -> 0x37d280 (no explicit ability) [H].
    if (o.dead || o.sap_disabled || o.pending_type >= 0 || !cfg_.abilities_enabled || !alive_unit(target)) return;  // cu8f t01
    std::array<uint16_t, 32> cand{};
    std::array<uint8_t, 32> cand_type{};
    uint32_t n = 0;
    for (size_t i = 0; i < o.specials.size() && n < cand.size(); ++i) {
        const SpecialAbilityDesc& s = data_->specials[o.specials[i].desc];
        if (s.style != ActivationStyle::SpecialAttack && s.style != ActivationStyle::UserInput) continue;
        // the unit ability that forwards to it (its countdown and autofire state); none = no countdown gate [M]
        uint8_t t = 0;
        for (uint32_t k = 1; k <= kMaxAbilityType && t == 0; ++k)
            if (const UnitAbilityRecord* r = record_of(o, k); r && has(o, k) && r->gui_name_crc == s.name_crc) t = static_cast<uint8_t>(k);
        if (s.style == ActivationStyle::UserInput) {  // (1) User_Input needs autofire on (0x48e240 -> 0x48d5e0)
            if (t == 0) continue;
            if (!autofire_on(o.id, t)) continue;
        }
        if (t != 0 && desc(o).countdown && o.cd.blocks_activation(t)) continue;  // (2) countdown ready (0x42f820)
        if (!allowed(s) || !enabled(o, s) || !accepts(o, s, target, frame)) continue;  // (3)
        if (bm_blocked(o.owner, s.must_be_bought_on_black_market, s.name_crc)) continue;   // black-market gate 0x39b0b0
        cand[n] = static_cast<uint16_t>(i);
        cand_type[n] = t;
        ++n;
    }
    if (n == 0) {
        // Fallback 0x37c9a0: an immediate style-9 trigger (0x37b580(9, ...)); success aborts the attack order.
        for (SpecialState& sp : o.specials) {
            const SpecialAbilityDesc& s = data_->specials[sp.desc];
            if (s.style != ActivationStyle::SpecialAttack || !allowed(s) || !enabled(o, s)) continue;
            if (!accepts(o, s, target, frame) || bm_blocked(o.owner, s.must_be_bought_on_black_market, s.name_crc)) continue;
            const ObjectId oid = o.id;
            direct_ctx_ = 0;
            const bool ok = apply(o, sp, target, -1, frame);
            direct_ctx_ = 1;
            if (ok) {
                if (Obj* self = obj(oid); self && self->combat_unit) combat_->clear_order(oid);
                return;
            }
            if (!obj(oid)) return;
        }
        return;
    }
    // one candidate -> it; n >= 2 -> one synced Get_Int(0, n - 1).
    const uint32_t pick = n == 1 ? 0u : static_cast<uint32_t>(draw_int(0, static_cast<int32_t>(n) - 1));
    const SpecialAbilityDesc& s = data_->specials[o.specials[cand[pick]].desc];
    // The pick becomes the pending ability (targeting vfunc +0x130), fired through the pending mechanism (§2.9).
    o.pending_target = target;
    o.pending_hp = -1;
    o.pending_crc = s.name_crc;
    o.pending_type = cand_type[pick];
    o.pending_direct = 0;
}

void AbilitySystem::order_cancel(ObjectId id, uint32_t frame) {
    // 0x38f5d0 (every new move / attack / escort order): BARRAGE, LUCKY_SHOT, ION_CANNON_SHOT (on the team container)
    // and HUNT go off when active. (The garrison (0x51) service is the S4 host's.)
    Obj* o = obj(id);
    if (!o || o->dead) return;
    if (active_state(*o, kBarrage)) set_active(*o, kBarrage, false, frame, kNoObject);
    Obj* team = o->container != kNoObject ? obj(o->container) : o;
    if (!team) team = o;
    for (const uint32_t t : {uint32_t{kLuckyShot}, uint32_t{kIonCannonShot}}) {
        if (team->active[t]) {  // the special's next update finds it inactive and removes it (recharge rules §1.11)
            team->active[t] = 0;
            sync_combat(*team);
            for (ObjectId m : team->members)
                if (Obj* mo = obj(m)) {
                    mo->active[t] = 0;
                    sync_combat(*mo);
                }
            event(AbilityEventKind::Deactivated, static_cast<uint8_t>(t), team->id, kNoObject, frame);
        }
    }
    if (Obj* self = obj(id); self && active_state(*self, kHunt)) set_active(*self, kHunt, false, frame, kNoObject);
}

// ================================================================================================
// queries
// ================================================================================================

bool AbilitySystem::retreat_blocked(int32_t player) const {
    for (const SourceEntry& e : source_entries_)
        if (e.player == player && e.kind <= 1) return true;
    return false;
}

int32_t AbilitySystem::retreat_block_kind(int32_t player) const {
    for (const SourceEntry& e : source_entries_)
        if (e.player == player && e.kind <= 1) return e.kind;
    return -1;
}

bool AbilitySystem::repair_hardpoint(ObjectId id, uint32_t hp, int32_t player) {
    return combat_->add_hardpoint_repairer(id, hp, player);
}

bool AbilitySystem::set_targeting_priorities(ObjectId id, std::string_view set_name) {
    Obj* o = obj(id);
    if (!o || o->dead) return false;
    int32_t set = -1;
    if (!set_name.empty()) {
        set = combat_->priority_set_index(set_name);
        if (set < 0) return false;
    }
    bool ok = false;
    if (o->combat_unit) ok = combat_->set_priority_override(id, set);
    for (ObjectId m : o->members)  // [port] a container's members (they score with their head's set)
        if (alive_unit(m)) ok = combat_->set_priority_override(m, set) || ok;
    return ok;
}

float AbilitySystem::player_reduce(int32_t player, uint8_t list) const {
    // max-then-sum over stacking categories in ascending order (0x33fb70), allocation-free; the sum starts at 0.0f.
    return reduce_by_category(
        [&](auto&& f) {
            for (const PlayerEntry& e : player_entries_)
                if (e.player == player && e.list == list) f(e.category, e.value);
        },
        [](float v, float best) { return v > best; }, false);
}

float AbilitySystem::player_list(int32_t player, PlayerList l) const { return player_reduce(player, static_cast<uint8_t>(l)); }

uint32_t AbilitySystem::player_gate(int32_t player, PlayerGate g, bool& all) const {
    // cu8f t06 (CU8F_T04_T06_RE §3.3, 0x2800d0 with BitwiseAnd<bool>): the AND of the list's values, insertion order.
    all = true;
    uint32_t n = 0;
    for (const PlayerEntry& e : player_entries_)
        if (e.player == player && e.list == static_cast<uint8_t>(g)) {
            ++n;
            all = all && e.value != 0.0f;
        }
    return n;
}

void AbilitySystem::set_player_gate_entry(int32_t player, PlayerGate g, uint32_t key, bool allowed) {
    // Lua Disable_Bombing_Run / Disable_Orbital_Bombardment (L1_S4_REMAINING §3.7: no expiry, keyed insert): one entry per
    // key, no object source; a later call replaces its value.
    const float v = allowed ? 1.0f : 0.0f;
    for (PlayerEntry& e : player_entries_)
        if (e.player == player && e.list == static_cast<uint8_t>(g) && e.source == kNoObject && e.crc == key) {
            e.value = v;
            return;
        }
    player_entries_.push_back(PlayerEntry{player, static_cast<uint8_t>(g), 0, v, kNoObject, key});
}

void AbilitySystem::gate_entries(const Obj& src, const SpecialAbilityDesc& s, bool push) {
    // cu8f t06 (CU8F_T04_T06_RE §3.3 [H]): apply 0x6f02c0 pushes {true, no expiry, source = this ability on this object}
    // per set Enable_* flag onto each affected player's list; remove 0x6f13b0 deletes the entries of that source. Affected
    // players (0x6f1130): the owner, or with Apply_To_All_Allies every player allied with it (index order).
    // "allied" is the relation-0 test (`friendly`, CU8F_T04_T06_RE §3.3): a neutral player gets nothing.
    if (!push) {
        player_entries_.erase(std::remove_if(player_entries_.begin(), player_entries_.end(),
                                             [&](const PlayerEntry& e) {
                                                 return e.list >= static_cast<uint8_t>(PlayerGate::BombingRuns) &&
                                                        e.source == src.id && e.crc == s.name_crc;
                                             }),
                              player_entries_.end());
        return;
    }
    if (!s.enable_bombing_runs && !s.enable_special_weapons && !s.enable_bombardment) return;
    const auto np = static_cast<int32_t>(combat_->player_count());
    for (int32_t p = 0; p < np; ++p) {
        if (p != src.owner && !(s.apply_to_all_allies && friendly(src.owner, p))) continue;
        auto put = [&](bool on, PlayerGate g) {
            if (on) player_entries_.push_back(PlayerEntry{p, static_cast<uint8_t>(g), 0, 1.0f, src.id, s.name_crc});
        };
        put(s.enable_bombing_runs, PlayerGate::BombingRuns);       // +0x191 -> list +0x1c8
        put(s.enable_special_weapons, PlayerGate::SpecialWeapons);  // +0x192 -> list +0x1e0
        put(s.enable_bombardment, PlayerGate::Bombardment);         // +0x193 -> list +0x250
    }
}

void AbilitySystem::modifier_entries(const Obj& src, uint32_t desc, const SpecialAbilityDesc& s, bool push) {
    // Battlefield_Modifier apply 0x6f02c0 (push) / remove 0x6f13b0 (delete by source); cu8g t05 (CU8F_T04_T06_RE §3.3 [H]):
    // Reverse_Application_Logic swaps the two (the caller passes push = !reverse on apply, reverse on remove), and the
    // affected players are always the owner, or every player allied with it (index order) with Apply_To_All_Allies
    // (0x6f1130; the earlier "reverse -> the enemies" reading [M] is gone; allied = relation 0, `friendly`,
    // so a neutral player is not affected). Per player, permanent append inserts keyed by
    // the source: the reveal list +0x1f8 (FOW §5.2) and the float lists, then the Enable_* gate lists (gate_entries).
    const auto np = static_cast<int32_t>(combat_->player_count());
    const uint64_t key = (static_cast<uint64_t>(desc) << 32) | static_cast<uint32_t>(src.id);
    if (!push) {
        if (host_.fow_reveal_remove && s.fow_reveal_multiplier != 1.0f)
            for (int32_t p = 0; p < np; ++p) host_.fow_reveal_remove(p, key);
        player_entries_.erase(std::remove_if(player_entries_.begin(), player_entries_.end(),
                                             [&](const PlayerEntry& e) {
                                                 return e.list < static_cast<uint8_t>(PlayerGate::BombingRuns) && e.source == src.id &&
                                                        e.crc == s.name_crc;
                                             }),
                              player_entries_.end());
        if (s.base_shield_upgrade)  // every entry of this source and this ability
            for (int32_t p = 0; p < np; ++p) combat_->remove_base_shield_upgrade(p, src.id, s.name_crc);
        gate_entries(src, s, false);
        return;
    }
    for (int32_t p = 0; p < np; ++p) {
        if (p != src.owner && !(s.apply_to_all_allies && friendly(src.owner, p))) continue;
        if (s.fow_reveal_multiplier != 1.0f && host_.fow_reveal_add)  // list +0x1f8 <- m - 1 (FOW §5.2)
            host_.fow_reveal_add(p, s.stacking_category, key, s.fow_reveal_multiplier);
        auto put = [&](PlayerList l, float m) {
            if (m == 1.0f) return;
            player_entries_.push_back(PlayerEntry{p, static_cast<uint8_t>(l), s.stacking_category, m - 1.0f, src.id, s.name_crc});
        };
        // +0x230 holds round(F x m) - F frames (F = the reinforcement-time constant, unknown here): kept as m - 1, the
        // host scales its own timer [port].
        put(PlayerList::ReinforcementTime, s.reinforcement_time_multiplier);
        put(PlayerList::StealthDuration, s.stealth_duration_multiplier);
        put(PlayerList::CaptureTime, s.capture_time_multiplier);
        put(PlayerList::ReinforcementDeploy, s.reinforcement_deploy_multiplier);
        if (s.base_shield_upgrade) combat_->add_base_shield_upgrade(p, src.id, s.name_crc);  // tru1 t02 / tru3 t03 (A1 step 6)
    }
    gate_entries(src, s, true);
}

bool AbilitySystem::weather_affected(int32_t player) const {
    // player +0x410: empty or the AND of the values; every Weatherproof entry is false (§7.4).
    for (const SourceEntry& e : source_entries_)
        if (e.player == player && e.kind == 2) return false;
    return true;
}

bool AbilitySystem::hunting(ObjectId id) const {
    const Obj* o = obj(id);
    return o && o->behavior[kHunt] != 0;
}
bool AbilitySystem::deployed(ObjectId id) const {
    const Obj* o = obj(id);
    return o && active_state(*o, kDeploy);
}
bool AbilitySystem::spread_out(ObjectId id) const {
    const Obj* o = obj(id);
    return o && o->spread != 0;
}

}  // namespace alamo::tactical::abilities
