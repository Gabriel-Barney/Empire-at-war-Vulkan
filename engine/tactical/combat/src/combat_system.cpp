#include "combat_system_internal.hpp"

#include <format>

#include "alamo/core/visual_log.hpp"

namespace alamo::tactical::combat {

namespace combat_detail {

Vec3 normalize(Vec3 v) {
    const float l2 = dot(v, v);
    if (!(l2 > 0.0f)) return Vec3{1.0f, 0.0f, 0.0f};
    const float inv = 1.0f / dmath::sqrt(l2);
    return v * inv;
}

float wrap_deg(float a) {
    while (a > 180.0f) a -= 360.0f;
    while (a < -180.0f) a += 360.0f;
    return a;
}

float abs_f(float v) { return v < 0.0f ? -v : v; }
}  // namespace combat_detail

// ================================================================================================
// construction / host API
// ================================================================================================

CombatSystem::CombatSystem(const CombatData& data, CombatConfig config, std::vector<PlayerInfo> players)
    : data_(&data), cfg_(std::move(config)), players_(std::move(players)) {
    if (cfg_.fps == 0) cfg_.fps = kDefaultFps;
    if (cfg_.grain == 0) cfg_.grain = 1;
    const auto n = static_cast<uint32_t>(players_.size());
    relation_.assign(static_cast<size_t>(n) * n, 0);
    for (uint32_t a = 0; a < n; ++a)
        for (uint32_t b = 0; b < n; ++b) relation_[static_cast<size_t>(a) * n + b] = a != b ? 1 : 0;
    player_mods_.resize(n);
    sw_hp_enabled_.assign(n, 1);  // player tactical data +0x2f0 init (0x526890)
    for (ModifierSet& s : player_mods_) s.reserve(16);
    // OI tactical: Diminishing_Firepower natural cubic spline (TACTICAL_GAPS 3.3): points sorted by x (stable), second
    // derivatives with y'' = 0 at both ends (tridiagonal solve, float).
    std::vector<std::pair<float, float>> pts = cfg_.diminishing_firepower;
    std::stable_sort(pts.begin(), pts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    const size_t m = pts.size();
    dim_x_.resize(m);
    dim_y_.resize(m);
    dim_y2_.assign(m, 0.0f);
    for (size_t i = 0; i < m; ++i) {
        dim_x_[i] = pts[i].first;
        dim_y_[i] = pts[i].second;
    }
    if (m >= 3) {
        std::vector<float> u(m, 0.0f);
        for (size_t i = 1; i + 1 < m; ++i) {
            const float h0 = dim_x_[i] - dim_x_[i - 1], h1 = dim_x_[i + 1] - dim_x_[i], h2 = dim_x_[i + 1] - dim_x_[i - 1];
            if (!(h0 > 0.0f) || !(h1 > 0.0f)) continue;
            const float sig = h0 / h2;
            const float p = sig * dim_y2_[i - 1] + 2.0f;
            dim_y2_[i] = (sig - 1.0f) / p;
            const float d = (dim_y_[i + 1] - dim_y_[i]) / h1 - (dim_y_[i] - dim_y_[i - 1]) / h0;
            u[i] = (6.0f * d / h2 - sig * u[i - 1]) / p;
        }
        dim_y2_[m - 1] = 0.0f;
        for (size_t k = m - 1; k-- > 0;) dim_y2_[k] = dim_y2_[k] * dim_y2_[k + 1] + u[k];
        dim_y2_[0] = 0.0f;
    }
}

void apply_game_constants(CombatConfig& c, const data::GameConstants& gc) {
    c.low_health_threshold = gc.shared.health_low_percent_threshold.value_or(c.low_health_threshold);  // GameConstants::shared
    c.turn_multiplier_space = gc.shared.object_max_speed_multiplier_space.value_or(c.turn_multiplier_space);  // S9 t05
    c.turn_multiplier_land = gc.shared.object_max_speed_multiplier_land.value_or(c.turn_multiplier_land);
    c.auto_rotate_space_targeting = gc.get_bool("Auto_Rotate_For_Space_Targeting", c.auto_rotate_space_targeting);  // #1248
    c.short_range_cutoff = gc.get_float("Melee_Cutoff_Range", c.short_range_cutoff);
    c.opportunity_recharge_cutoff = gc.get_float("Hardpoint_Recharge_Cutoff_For_Opportunity_Fire", c.opportunity_recharge_cutoff);
    // the remaining data-backed knobs (FoC: only Base_Shield_Vulnerability_Modifier 2.0f differs from the
    // defaults; AITestGameConstants changes the shield / energy ones).
    c.base_shield_vulnerability = gc.get_float("Base_Shield_Vulnerability_Modifier", c.base_shield_vulnerability);
    c.base_shield_delay_time = gc.get_float("Base_Shield_Delay_Time", c.base_shield_delay_time);  // tru1 t02
    c.base_shield_speed = gc.get_float("Base_Shield_Speed_Modifier", c.base_shield_speed);
    c.hull_vs_hardpoints_constraint = gc.get_float("Hull_Vs_Hard_Points_Health_Constraint", c.hull_vs_hardpoints_constraint);
    c.under_construction_damage_multiplier = gc.get_float("Under_Construction_Damage_Multiplier", c.under_construction_damage_multiplier);
    c.depleted_shield_regen_cap = gc.get_float("Depleted_Shield_Regen_Cap", c.depleted_shield_regen_cap);
    c.depleted_shield_disable_time = gc.get_float("Depleted_Shield_Disable_Time", c.depleted_shield_disable_time);
    c.depleted_shield_damage_increment =
        gc.get_float("Depleted_Shield_Damage_Increment", c.depleted_shield_damage_increment);  // MCX4_T10_RE_ANSWERS §16
    c.shield_recharge_interval_secs = gc.get_float("ShieldRechargeIntervalInSecs", c.shield_recharge_interval_secs);
    c.energy_recharge_interval_secs = gc.get_float("EnergyRechargeIntervalInSecs", c.energy_recharge_interval_secs);
    c.energy_to_shield_exchange_rate = gc.get_float("EnergyToShieldExchangeRate", c.energy_to_shield_exchange_rate);
    c.sensor_jamming_time = gc.get_float("Sensor_Jamming_Time", c.sensor_jamming_time);
    c.max_secs_for_ae_delayed_damage = gc.get_float("Max_Secs_For_AE_Delayed_Damage", c.max_secs_for_ae_delayed_damage);
    c.crouch_move_fire_angle_cutoff = gc.get_float("Crouch_Move_Fire_Angle_Cutoff", c.crouch_move_fire_angle_cutoff);  // mcx4
    if (const auto v = gc.get("Diminishing_Firepower")) {
        std::vector<float> nums;
        std::string_view s = *v;
        size_t i = 0;
        while (i < s.size()) {
            while (i < s.size() && (s[i] == ' ' || s[i] == ',' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
            size_t j = i;
            while (j < s.size() && !(s[j] == ' ' || s[j] == ',' || s[j] == '\t' || s[j] == '\r' || s[j] == '\n')) ++j;
            if (j > i) nums.push_back(static_cast<float>(std::strtod(std::string(s.substr(i, j - i)).c_str(), nullptr)));
            i = j;
        }
        c.diminishing_firepower.clear();
        for (size_t k = 0; k + 1 < nums.size(); k += 2) c.diminishing_firepower.emplace_back(nums[k], nums[k + 1]);
    }
}

void CombatSystem::set_relation(int32_t a, int32_t b, uint8_t relation) {
    const auto n = static_cast<int32_t>(players_.size());
    if (a < 0 || b < 0 || a >= n || b >= n) return;
    relation_[static_cast<size_t>(a) * static_cast<size_t>(n) + static_cast<size_t>(b)] = relation;
}

int32_t CombatSystem::relation(int32_t a, int32_t b) const {
    const auto n = static_cast<int32_t>(players_.size());
    if (a < 0 || b < 0 || a >= n || b >= n) return -1;
    return relation_[static_cast<size_t>(a) * static_cast<size_t>(n) + static_cast<size_t>(b)];
}

void CombatSystem::set_player_difficulty(int32_t player, float damage_multiplier, float health_multiplier, float shield_multiplier) {
    if (player < 0 || static_cast<size_t>(player) >= players_.size()) return;
    PlayerInfo& pi = players_[static_cast<size_t>(player)];
    const float hr = pi.faction_health > 0.0f ? health_multiplier / pi.faction_health : 1.0f;
    const float sr = pi.faction_shield > 0.0f ? shield_multiplier / pi.faction_shield : 1.0f;
    // 0x4b0dc0 [H]: the new difficulty first, so a hard point's maximum (0x385ae0) reads the new multiplier.
    pi.ai_damage_multiplier = damage_multiplier;
    pi.faction_health = health_multiplier;
    pi.faction_shield = shield_multiplier;
    for (Unit& u : units_) {
        if (u.owner != player || !live(&u)) continue;
        u.health *= hr;
        u.shield *= sr;
        // #434: each hard point with health > 0 to current x new / old, clamped to [0, the new maximum] (0x387ca0, which
        // does nothing for a type that cannot take damage: hard-point type +0x4D Is_Destroyable clear)
        for (uint32_t i = 0; i < u.hp_count; ++i) {
            Hardpoint& h = hps_[u.hp_begin + i];
            if (data_->hardpoints[h.desc].destroyable && h.health > 0.0f) h.health = std::clamp(h.health * hr, 0.0f, hp_max(u, h));
        }
    }
}

void CombatSystem::reserve(uint32_t units, uint32_t projectiles, uint32_t candidates_per_unit, uint32_t delayed) {
    units_.reserve(units);
    hps_.reserve(static_cast<size_t>(units) * 4);
    flush_hps_.reserve(static_cast<size_t>(units) * 4);
    cands_.reserve(units);
    cand_reserve_ = candidates_per_unit;
    for (auto& c : cands_) c.reserve(candidates_per_unit);
    projectiles_.reserve(projectiles);
    sweep_.reserve(projectiles);
    rocket_next_.reserve(projectiles);  // refixf t01
    delayed_.reserve(delayed);
    deaths_.reserve(units);
    hp_events_.reserve(static_cast<size_t>(units) * 4);
    stun_visuals_.reserve(units);  // vis1 t08
    smoke_events_.reserve(units);
    emitters_.reserve(units);
    damage_events_.reserve(std::max<size_t>(projectiles, static_cast<size_t>(units) * 4));
    hit_events_.reserve(projectiles);  // S10-int
    shot_events_.reserve(projectiles);  // OI fog
    effect_scratch_.reserve(units);     // OI abilities
    survivor_events_.reserve(16);
    attack_events_.reserve(units);  // at most one signal 0x1E per unit and tick
    leaders_.reserve(units);
    team_heads_.reserve(units);  // OI tactical
    team_members_.reserve(units);  // cu8f t04a
    land_teams_.reserve(units);  // s78h t06
    serial_ctx_.reserve(std::max<uint32_t>(candidates_per_unit, units));
}

const PlayerInfo& CombatSystem::player(int32_t p) const {
    if (p < 0 || p >= static_cast<int32_t>(players_.size())) return kDefaultPlayer;
    return players_[static_cast<size_t>(p)];
}

void CombatSystem::index_unit(size_t i) {
    ++share_ver_;
    const ObjectId id = units_[i].id;
    if (id < 0 || id >= kDirectIds) return;
    if (static_cast<size_t>(id) >= slot_by_id_.size()) slot_by_id_.resize(static_cast<size_t>(id) + 1 + slot_by_id_.size() / 2, -1);
    slot_by_id_[static_cast<size_t>(id)] = static_cast<int32_t>(i);
}

void CombatSystem::reindex_units() {
    ++share_ver_;
    for (const ObjectId id : unit_ids_)
        if (id >= 0 && static_cast<size_t>(id) < slot_by_id_.size()) slot_by_id_[static_cast<size_t>(id)] = -1;
    unit_ids_.resize(units_.size());
    for (size_t i = 0; i < units_.size(); ++i) {
        unit_ids_[i] = units_[i].id;
        index_unit(i);
    }
}

int32_t CombatSystem::find(ObjectId id) const {
    if (id >= 0 && id < kDirectIds) return static_cast<size_t>(id) < slot_by_id_.size() ? slot_by_id_[static_cast<size_t>(id)] : -1;
    const auto it = std::lower_bound(unit_ids_.begin(), unit_ids_.end(), id);
    if (it == unit_ids_.end() || *it != id) return -1;
    return static_cast<int32_t>(it - unit_ids_.begin());
}

CombatSystem::Unit* CombatSystem::unit(ObjectId id) {
    const int32_t i = find(id);
    return i < 0 ? nullptr : &units_[static_cast<size_t>(i)];
}

const CombatSystem::Unit* CombatSystem::unit(ObjectId id) const {
    const int32_t i = find(id);
    return i < 0 ? nullptr : &units_[static_cast<size_t>(i)];
}

bool CombatSystem::add_unit(const UnitSpawn& s, uint32_t frame, SimRng& rng) {
    if (s.id == kNoObject || s.desc >= data_->units.size()) return false;
    if (!units_.empty() && s.id <= units_.back().id) return false;
    const UnitDesc& ud = data_->units[s.desc];
    Unit u;
    u.id = s.id;
    u.desc = s.desc;
    u.owner = s.owner;
    u.team = s.team;
    u.team_leader = s.team_leader ? 1 : 0;
    u.damage_team = s.team != 0 ? s.team : s.damage_team;  // s78g t06
    u.damage_parent = s.damage_parent;
    u.flags = s.flags & ~(kUnitDead | kUnitRemoved);
    if (u.flags & kUnitInfected) u.infect_attached = 1;  // spawned infected = the behaviour, no parameters
    u.pos = s.position;
    u.last_pos = s.position;
    u.prev_pos = s.position;  // OI tactical
    u.facing = s.facing;
    u.lob_turret.pitch = ud.turret_rest.pitch;  // the TURRET starts at Turret_Rest_Angle
    u.lob_turret.yaw = ud.turret_rest.yaw;
    u.next_scan = frame;  // first scan due at once [L]
    u.mods.reserve(4);  // host / ability inserts stay allocation-free for the usual few entries
    u.hp_begin = static_cast<uint32_t>(hps_.size());
    u.hp_count = static_cast<uint32_t>(ud.hardpoints.size());
    for (uint32_t hd_index : ud.hardpoints) {
        Hardpoint h;
        h.desc = hd_index;
        const HardpointDesc& hd = data_->hardpoints[hd_index];
        // HardPoint ctor: first cooldown Get_Int(0, int(FPS x Fire_Max_Recharge_Seconds)), list order [H]
        // (no draw when the span is 0, e.g. non-weapon hardpoints).
        h.cooldown = hp_first_cooldown(hd.max_recharge, cfg_.fps, rng);
        h.pulses = hd.pulse_count;
        hps_.push_back(h);
    }
    unit_ids_.push_back(u.id);
    units_.push_back(std::move(u));
    index_unit(units_.size() - 1);
    cands_.emplace_back();
    cands_.back().reserve(cand_reserve_);
    Unit& nu = units_.back();
    nu.ability_state = s.ability_state;
    nu.ability_active = s.ability_state.active;
    refresh_unit_cache(nu);
    nu.health = unit_max_hull(nu) * s.health_fraction;
    nu.shield = unit_max_shield(nu);
    for (uint32_t i = 0; i < nu.hp_count; ++i) {
        Hardpoint& h = hps_[nu.hp_begin + i];
        h.health = hp_max(nu, h);
    }
    nu.shield_regen_countdown = std::max<int32_t>(
        1, shield_regen_interval_frames(cfg_.fps, mult(nu, ModKind::ShieldRegenInterval), cfg_.shield_recharge_interval_secs));
    if (has_energy_pool(nu)) {  // S9: full pool at spawn [L]
        nu.energy = unit_max_energy(nu);
        nu.energy_countdown = std::max<int32_t>(
            1, shield_regen_interval_frames(cfg_.fps, mult(nu, ModKind::EnergyRegenInterval), cfg_.energy_recharge_interval_secs));
    }
    // Missile-shield emitters (TACTICAL_GAPS §1.7 [H]): creation registers once when either of the first two
    // Unit_Abilities_Data entries is MISSILE_SHIELD (32) and once more with a Passive_Missile_Shield_Radius; the
    // ability system sets the qualifying radius (passive, 32 active, jamming).
    nu.emitter_radius = ud.passive_missile_shield_radius > 0.0f ? ud.passive_missile_shield_radius : 0.0f;
    {
        bool ms = false;
        for (size_t slot = 0; slot < 2; ++slot) ms = ms || (nu.ability_state.present[slot] && nu.ability_state.type[slot] == 32);
        nu.emitter_entries = (ms ? 1u : 0u) + (ud.passive_missile_shield_radius > 0.0f ? 1u : 0u);
    }
    if (ud.weapon_projectile >= 0) {
        // S8 t12 (TACTICAL_COMBAT §3.1.1 "First service after spawn" / "Cooldowns"): the attach vf9 0x54c210 sets the initial
        // delay TD +0x24 = Get_Int(0, int(FPS x Projectile_Fire_Recharge_Seconds)), one synced draw (was a weapon_reset
        // stand-in [L]). [M] The pulse count before the first shot: Projectile_Fire_Pulse_Count (the step-7 reset value).
        nu.weapon_cooldown = hp_first_cooldown(ud.weapon_recharge, cfg_.fps, rng);
        nu.weapon_pulses = ud.weapon_pulse_count;
    }
    if (ud.base_shield) {
        // BASE_SHIELD initialise vf9 0x56aca0 -> 0x4c2f90, interval 15 > 1: one synced Get_Int(0, 14) for the
        // service phase (TACTICAL_GAPS §6.4). The first evaluation runs at the unit's first tick (base_shield.cpp).
        nu.bshield_next = frame + static_cast<uint32_t>(rng.range_int(0, 14));
    }
    if (nu.team != 0) {  // s78n review: a team unit added between ticks is in the member lists at once (as after a load)
        const std::pair<uint32_t, ObjectId> e{nu.team, nu.id};
        team_members_.insert(std::lower_bound(team_members_.begin(), team_members_.end(), e), e);
    }
    return true;
}

bool CombatSystem::remove_unit(ObjectId id) {
    Unit* u = unit(id);
    if (!u) return false;
    u->flags |= kUnitDead | kUnitRemoved;
    flush();
    return true;
}

void CombatSystem::set_position(ObjectId id, Vec3 p) {
    if (Unit* u = unit(id)) u->pos = p;
}

void CombatSystem::set_team_position(uint32_t team, Vec3 p) {
    const auto it = std::lower_bound(team_pos_.begin(), team_pos_.end(), team,
                                     [](const std::pair<uint32_t, Vec3>& e, uint32_t t) { return e.first < t; });
    if (it != team_pos_.end() && it->first == team) it->second = p;
    else team_pos_.insert(it, {team, p});
}

Vec3 CombatSystem::scan_pos(const Unit& u) const {
    // s78n t03 (TACTICAL_COMBAT §5.4.4 item 2.1): TeamTargeting scans and range-tests from the container, which walks its
    // own path (it is not its members' centre). [port] The head is the team_leader member standing in for the container.
    if (cfg_.mode != GameMode::Land || u.team == 0 || team_pos_.empty()) return u.pos;
    if (!u.team_leader && static_cast<uint32_t>(u.id) != u.team) return u.pos;
    const auto it = std::lower_bound(team_pos_.begin(), team_pos_.end(), u.team,
                                     [](const std::pair<uint32_t, Vec3>& e, uint32_t t) { return e.first < t; });
    return it != team_pos_.end() && it->first == u.team ? it->second : u.pos;
}

void CombatSystem::set_facing(ObjectId id, Vec3 f) {
    if (Unit* u = unit(id)) u->facing = f;
}

bool CombatSystem::set_owner(ObjectId id, int32_t owner) {
    // S10-int: Change_Owner (Lua / story) on a live unit; the player-set modifier cache is rebuilt.
    Unit* u = unit(id);
    if (!live(u)) return false;
    u->owner = owner;
    u->mod_valid = 0;
    return true;
}

void CombatSystem::set_flag(ObjectId id, uint32_t flag, bool on) {
    Unit* u = unit(id);
    if (!u) return;
    flag &= ~(kUnitDead | kUnitRemoved);
    if (flag & kUnitInfected) {  // the flag mirrors the INFECTION behaviour (attach + active / suspended)
        flag &= ~kUnitInfected;
        if (on) {
            u->infect_attached = 1;
            u->infect_suspend = 0;
            u->flags |= kUnitInfected;
        } else if (u->infect_attached) {
            u->infect_suspend = std::max<uint32_t>(u->infect_suspend, 1);
            u->flags &= ~kUnitInfected;
        }
    }
    if (on) {
        u->flags |= flag;
    } else {
        u->flags &= ~flag;
    }
}

void CombatSystem::set_ability_state(ObjectId id, const UnitAbilityState& state) {
    Unit* u = unit(id);
    if (!u) return;
    u->ability_state = state;
    u->ability_active = state.active;
    refresh_unit_cache(*u);
}

void CombatSystem::restore_ability_state(ObjectId id, const UnitAbilityState& state) {
    Unit* u = unit(id);
    if (!u) return;
    u->ability_state = state;
    u->ability_state.active = u->ability_active;  // the saved activity is the unit's
}

bool CombatSystem::ability_active(ObjectId id, int slot) const {
    const Unit* u = unit(id);
    if (!u || slot < 0 || slot > 1) return false;
    return u->ability_active[static_cast<size_t>(slot)] != 0;
}

void CombatSystem::order_attack(ObjectId attacker, ObjectId target, int32_t hardpoint) {
    Unit* u = unit(attacker);
    if (!u) return;
    // s78n t06 (TACTICAL_COMBAT §2.8 B step 5, HERO_CLASH §5.2): Set_Target 0x569160 refuses (no change) a target with
    // +0x3b4, and the pairing rule refuses a clashing unit any other target.
    if (const Unit* t = unit(target); t && (t->flags & kUnitHeroClash)) return;
    if (!clash_allows(attacker, target)) return;
    auto order = [&](Unit& w) {
        ALAMO_VISUAL_LOG(
            if (const Unit* t = unit(target); t && (w.ordered_target != target || w.ordered_hp != hardpoint)) {
                const auto cause = &w == u ? "Attack order" : std::format("Squad attack order from #{}", attacker);
                visual_log::line(w.id, "target", {w.pos.x, w.pos.y, w.pos.z}, {t->pos.x, t->pos.y, t->pos.z},
                                 std::format("{} on #{}{}", cause, target, hardpoint < 0 ? "" : std::format(" hardpoint {}", hardpoint)));
            });
        w.ordered_target = target;
        w.ordered_hp = hardpoint;
        w.locked = 0;
        w.aim_target = kNoObject;  // the order re-aims the hardpoints
        w.aim_hp = -1;
        w.auto_target = kNoObject;  // an order drops the auto target (0x565e50)
        w.auto_hp = -1;
        w.target_score = 0.0f;
    };
    order(*u);
    // S8 t17 (FIGHTER_FLYING §4.10 B writer 2, TACTICAL_COMBAT §2.8 C step 3): the set path writes the squadron's team
    // target, so every member is ordered (index order = id order; the host's per-member orders make this idempotent).
    if (u->share_group != kNoObject) {
        if (share_memo_ver_ != share_ver_ || share_memo_group_ != u->share_group) {
            share_memo_.clear();
            for (size_t i = 0; i < units_.size(); ++i)
                if (units_[i].share_group == u->share_group) share_memo_.push_back(static_cast<uint32_t>(i));
            share_memo_ver_ = share_ver_;
            share_memo_group_ = u->share_group;
        }
        for (const uint32_t i : share_memo_) {
            Unit& w = units_[i];
            if (&w != u && !(w.flags & kUnitDead)) order(w);
        }
    }
}

void CombatSystem::set_share_group(ObjectId id, ObjectId group) {
    if (Unit* u = unit(id)) {
        u->share_group = group;
        ++share_ver_;
    }
}

ObjectId CombatSystem::share_group(ObjectId id) const {
    const Unit* u = unit(id);
    return u ? u->share_group : kNoObject;
}

void CombatSystem::share_target(const Unit& u, ObjectId t, float score) {
    // 0x406370(team, t, hp): every member (team list, index order [port: id order]) Set_Target(t, hp, order 0, lock 0)
    // [M: the scan's order flag 0x4061d0 read as 0]. [port] A member holding a live ordered target keeps it (the port keeps
    // the ordered slot apart from the scan's); its auto slot is not touched.
    const Unit* tu = unit(t);
    if (!live(tu)) return;
    for (Unit& w : units_) {
        if (&w == &u || w.share_group != u.share_group || (w.flags & kUnitDead)) continue;
        if (w.ordered_target != kNoObject && live(unit(w.ordered_target))) continue;
        if (w.auto_target != t) {
            ALAMO_VISUAL_LOG(visual_log::line(w.id, "target", {w.pos.x, w.pos.y, w.pos.z}, {tu->pos.x, tu->pos.y, tu->pos.z},
                                             std::format("Squad member #{} acquired #{} with score {}", u.id, t, score)));
            w.auto_hp = choose_target_hardpoint(w, *tu);
        }
        w.auto_target = t;
        w.target_score = score;
        w.aim_target = kNoObject;
        w.aim_hp = -1;
        w.acquired = 1;
    }
}

void CombatSystem::clear_order(ObjectId attacker) {
    if (Unit* u = unit(attacker)) {
        u->ordered_target = kNoObject;
        u->ordered_hp = -1;
        u->locked = 0;
    }
}

// ---- Attack_Move on an object (TACTICAL_COMBAT §2.8) ----
void CombatSystem::set_attack_goal(ObjectId attacker, ObjectId target, int32_t hardpoint) {
    if (Unit* u = unit(attacker)) {
        u->goal_target = target;
        u->goal_hp = target == kNoObject ? -1 : hardpoint;
    }
}

ObjectId CombatSystem::attack_goal(ObjectId id) const {
    const Unit* u = unit(id);
    return u ? u->goal_target : kNoObject;
}

int32_t CombatSystem::attack_goal_hardpoint(ObjectId id) const {
    const Unit* u = unit(id);
    return u && u->goal_target != kNoObject ? u->goal_hp : -1;
}

int32_t CombatSystem::space_goal_hardpoint(ObjectId id) const {
    const Unit* u = unit(id);
    const Unit* t = u && u->goal_hp >= 0 ? unit(u->goal_target) : nullptr;
    Vec3 at;
    if (!t) return -1;
    if (space_aim_hardpoint(*t, u->goal_hp, at)) return u->goal_hp;
    return u->ordered_target == t->id && space_aim_hardpoint(*t, u->ordered_hp, at) ? u->ordered_hp : -1;
}

// 0x5673b0 / 0x4f6e40 with a hard point: the range runs to the hard point (0x396ce0) and the target adds its radius
// (0x397780) in place of its footprint extent. [port] space only: on land the hull rule stands in.
bool CombatSystem::space_aim_hardpoint(const Unit& t, int32_t hp, Vec3& at) const {
    if (cfg_.mode != GameMode::Space || hp < 0 || static_cast<uint32_t>(hp) >= t.hp_count) return false;
    const Hardpoint& h = hps_[t.hp_begin + static_cast<uint32_t>(hp)];
    if (hp_dead(h)) return false;
    at = hp_world(t, data_->hardpoints[h.desc]);
    return true;
}

float CombatSystem::extent_2d(ObjectId id) const {
    const Unit* u = unit(id);
    if (!u) return 0.0f;
    float ex = 0.0f, ey = 0.0f;
    (void)footprint_extents(*u, ex, ey);
    return dmath::sqrt(ex * ex + ey * ey);
}

// A large targeting footprint can cover an attacker that cannot fire from here.
// Bound the XY test in fire_hardpoint without sampling aim points or deciding
// cones, cooldown or facing. Own weapons have no second range gate (0x54d090).
// `from_hardpoint`: the distance is measured from the ordered hard point, not from the target's position.
float CombatSystem::hardpoint_reach(const Unit& a, const Unit& t, bool from_hardpoint) const {
    const auto& sd = desc_of(a);
    const auto& td = desc_of(t);
    if (sd.weapon_projectile >= 0 || !sd.weapon_projectiles.empty()) return 0.0f;
    // With a live targetable point, fire_hardpoint checks XY and adds the target radius. Otherwise pick_aim_point tests
    // 3D distances: to the target's bones and hard points without the radius, to its position with it (0x383f70).
    float offset = 0.0f;
    bool targetable = false, bare = td.target_bones.empty();
    for (uint32_t i = 0; i < t.hp_count; ++i) {
        const auto& h = hps_[t.hp_begin + i];
        if (hp_dead(h)) continue;
        const auto& hd = data_->hardpoints[h.desc];
        bare = false;
        targetable = targetable || hd.targetable;
        offset = std::max(offset, distance_xy({}, hd.attach_offset));
    }
    for (const Vec3& bone : td.target_bones) offset = std::max(offset, distance_xy({}, bone));
    if (from_hardpoint) offset = 0.0f;
    float longest = 0.0f;
    for (uint32_t i = 0; i < a.hp_count; ++i) {
        const auto& h = hps_[a.hp_begin + i];
        const auto& hd = data_->hardpoints[h.desc];
        if (hd.projectile < 0 || hp_dead(h) || (hd.fire_category_restrictions & td.category_mask)) continue;
        const Vec3 ref = hd.has_bone_b ? (hd.bone_a + hd.bone_b) * 0.5f : hd.bone_a;
        const float range = fire_range(hd.fire_range, mod_r(a, ModList::FireRange)), wide = range + td.radius;
        float reach = targetable ? wide + offset : bare ? 0.0f : range + offset;
        if (!targetable && !from_hardpoint) {
            const float dz = lob_target_point(t).z - (a.pos.z + ref.z);
            if (wide > abs_f(dz)) reach = std::max(reach, dmath::sqrt(wide * wide - dz * dz));
        }
        if (reach > 0.0f) longest = std::max(longest, reach + distance_xy({}, ref));
    }
    return longest;
}

CanHit CombatSystem::space_attack_hit_from(ObjectId attacker, Vec3 from, ObjectId target, int32_t hardpoint) const {
    const auto hit = can_hit_from(attacker, from, target, nullptr, hardpoint);
    if (hit != CanHit::Yes) return hit;
    const auto& t = *unit(target);
    Vec3 at = t.pos;
    const bool aimed = space_aim_hardpoint(t, hardpoint, at);
    const float limit = hardpoint_reach(*unit(attacker), t, aimed);
    return limit > 0.0f && distance_xy(from, at) > limit ? CanHit::OutOfMaxRange : hit;
}

float CombatSystem::space_attack_offset(ObjectId attacker, ObjectId target, float reach, int32_t hardpoint) const {
    const Unit* a = unit(attacker);
    const Unit* t = unit(target);
    if (!a || !t) return 0.0f;
    float ex = 0.0f, ey = 0.0f;
    (void)footprint_extents(*t, ex, ey);
    Vec3 at;
    const bool aimed = space_aim_hardpoint(*t, hardpoint, at);
    // 0x4f6e40 gives the initial offset. A hardpoint may have a shorter reach.
    const float weapon_limit = hardpoint_reach(*a, *t, aimed);
    float preferred = 0.9f * (reach + (aimed ? desc_of(*t).radius : std::min(ex, ey)));
    // When the targeting point cannot fire, apply the same approach factor
    // to the shorter reach. Exact boundary points can round out of range.
    if (weapon_limit > 0.0f && preferred >= weapon_limit) preferred = 0.9f * weapon_limit;
    const float minimum = desc_of(*a).min_attack_distance;
    if (minimum <= 0.0f) return preferred;
    // The minimum is exclusive. For a narrow band, aim midway between the
    // two limits on this bearing, using the same geometry as range_test.
    float distance = 0.0f, inner = 0.0f, outer = 0.0f;
    min_range_geometry(*t, a->pos, distance, inner, aimed ? &at : nullptr);
    if (preferred > minimum + inner) return preferred;
    if (aimed) outer = desc_of(*t).radius;
    else range_geometry(*t, a->pos, distance, outer);
    const float lower = minimum + inner;
    const float upper = weapon_limit > 0.0f ? std::min(weapon_limit, reach + outer) : reach + outer;
    return 0.5f * (lower + (upper > lower ? upper : reach + outer));
}

ObjectId CombatSystem::weapon_aim(ObjectId id) const {
    const Unit* u = unit(id);
    return u ? u->aim_target : kNoObject;
}

bool CombatSystem::order_locked(ObjectId id) const {
    const Unit* u = unit(id);
    return u && u->ordered_target != kNoObject && u->locked != 0;
}

bool CombatSystem::ability_type_active(const Unit& u, int32_t type) const {
    // S8 t11 (TACTICAL_COMBAT §3.1.1 "ROCKET_ATTACK detection"): 0x39b950 reads the per-type slot filled from every
    // Unit_Abilities_Data entry; the host mirrors entries past slot 1 as kUnitRocketAttack.
    if (type == kAbilityRocketAttack && (u.flags & kUnitRocketAttack)) return true;
    return u.ability_state.type_active(type);
}

bool CombatSystem::order_attack_issue(ObjectId attacker, ObjectId target, int32_t hardpoint) {
    Unit* u = unit(attacker);
    const Unit* t = unit(target);
    if (!u || !live(t)) return false;
    // C step 1: refusals.
    if (!is_enemy(u->owner, t->owner)) return false;
    if ((t->flags & kUnitHeroClash) || !clash_allows(u->id, t->id)) return false;  // Set_Target / pairing
    if ((t->flags & kUnitStealthed) && !desc_of(*u).target_stealth_units && u->owner != t->owner) return false;
    if (t->flags & kUnitContained) return false;
    if (hover_refused(*u, *t)) return false;  // s78n t20 batch 2: the can-attack test 0x38d730 (MOVEMENT §5.3)
    // Members without TEAM / TARGETING get no Order_Attack (0x739200 step 3): a unit with no weapon at all [port].
    bool armed = desc_of(*u).weapon_projectile >= 0;
    for (uint32_t i = 0; i < u->hp_count && !armed; ++i) armed = is_weapon(data_->hardpoints[hps_[u->hp_begin + i].desc].kind);
    if (!armed && u->team == 0) return true;
    const int32_t hp = hardpoint >= 0 && static_cast<uint32_t>(hardpoint) < t->hp_count ? hardpoint : -1;
    const bool space = cfg_.mode == GameMode::Space;
    const bool weapon_path = !(space && ability_type_active(*u, 5));  // space unless BARRAGE; land: ordered = 1
    if (weapon_path && u->team == 0 && !ability_type_active(*u, 34)) {
        // C step 2: lock released (slot 32(0): a locked target stays the current target, unlocked), the weapon hardpoints
        // aim at the target; the unit's own target is untouched.
        if (u->ordered_target != kNoObject && u->locked) {
            u->auto_target = u->ordered_target;
            u->auto_hp = u->ordered_hp;
            u->target_score = 0.0f;
            u->ordered_target = kNoObject;
            u->ordered_hp = -1;
            u->locked = 0;
        }
        u->aim_target = t->id;
        u->aim_hp = hp;
        return true;
    }
    // C step 3: the set path - Set_Target(target, hp, ordered 1, lock 1).
    order_attack(attacker, target, hp);
    u->locked = 1;
    return true;
}

float CombatSystem::base_attack_range_of(ObjectId id) const {
    const Unit* u = unit(id);
    return u ? base_attack_range(*u) : 0.0f;
}

float CombatSystem::min_attack_distance(ObjectId id) const {
    const Unit* u = unit(id);
    return u ? desc_of(*u).min_attack_distance : 0.0f;
}

bool CombatSystem::inside_min_range(ObjectId attacker, ObjectId target) const {
    const Unit* a = unit(attacker);
    const Unit* t = unit(target);
    if (!a || !t) return false;
    return min_range_hit(*t, a->pos, desc_of(*a).min_attack_distance);  // slot 46, not slot 43's E
}

bool CombatSystem::inside_min_range_of(ObjectId attacker, ObjectId target, float r) const {
    const Unit* a = unit(attacker);
    const Unit* t = unit(target);
    if (!a || !t) return false;
    return min_range_hit(*t, a->pos, r);
}

bool CombatSystem::min_range_geometry_of(ObjectId target, Vec3 from, float& D, float& E) const {
    D = 0.0f;
    E = 0.0f;
    const Unit* t = unit(target);
    if (!t) return false;
    min_range_geometry(*t, from, D, E);
    return true;
}

bool CombatSystem::range_geometry_of(ObjectId target, Vec3 from, float& d, float& E) const {
    d = 0.0f;
    E = 0.0f;
    const Unit* t = unit(target);
    if (!t) return false;
    range_geometry(*t, from, d, E);
    return true;
}

bool CombatSystem::has_grenade_weapon(ObjectId id) const {
    const Unit* u = unit(id);
    return u && grenade_weapon(*u) != nullptr;
}

bool CombatSystem::weapon_lob_reaches(ObjectId id, Vec3 from, Vec3 to) const {
    // as lob_in_range (one pass at Max_Speed decides the yes / no, LOB_SOLVER §2.3).
    const Unit* u = unit(id);
    const ProjectileDesc* gw = u ? grenade_weapon(*u) : nullptr;
    if (!gw) return false;
    LobSolution s;
    return lob_solve(from, to, gw->max_speed, lob_g(*gw), false, s);
}

bool CombatSystem::melee_attacker(ObjectId id) const {
    const Unit* u = unit(id);
    return u && desc_of(*u).max_attack_distance <= cfg_.short_range_cutoff;
}

bool CombatSystem::hover_refused(const Unit& a, const Unit& t) const {
    // s78n t20 batch 2 (MOVEMENT §5.3 "Hover in full", 0x567c50 / 0x5662b0 / 0x38d730): a melee attacker
    // (Targeting_Max_Attack_Distance <= Melee_Cutoff_Range) rejects a target with Hover_Height > 0 in hover state 1.
    return (t.flags & kUnitHoverRaised) != 0 && desc_of(a).max_attack_distance <= cfg_.short_range_cutoff;
}

ObjectId CombatSystem::ordered_target(ObjectId id) const {
    const Unit* u = unit(id);
    return u ? u->ordered_target : kNoObject;
}

int32_t CombatSystem::ordered_hardpoint(ObjectId id) const {
    const Unit* u = unit(id);
    return u ? u->ordered_hp : -1;
}

ModifierSet* CombatSystem::unit_modifiers(ObjectId id) {
    Unit* u = unit(id);
    return u ? &u->mods : nullptr;
}

ModifierSet& CombatSystem::player_modifiers(int32_t p) { return player_mods_.at(static_cast<size_t>(p)); }

const ModifierSet* CombatSystem::modifiers_of(ObjectId id) const {
    const Unit* u = unit(id);
    return u ? &u->mods : nullptr;
}

void CombatSystem::insert_player_modifier(int32_t player, ModList list, int32_t category, float value, uint32_t expiry,
                                          uint32_t source_crc, int32_t source_id) {
    player_modifiers(player).insert(list, category, value, expiry, source_crc, source_id);
}

bool CombatSystem::insert_unit_modifier(ObjectId id, ModList list, int32_t category, float value, uint32_t expiry,
                                        uint32_t source_crc, int32_t source_id) {
    Unit* u = unit(id);
    if (u) u->mods.insert(list, category, value, expiry, source_crc, source_id);
    return u != nullptr;
}

bool CombatSystem::set_unit_modifier(ObjectId id, ModList list, int32_t category, float value, uint32_t expiry,
                                     uint32_t source_crc, int32_t source_id) {
    Unit* u = unit(id);
    if (u) u->mods.set_by_source(list, category, value, expiry, source_crc, source_id);
    return u != nullptr;
}

uint32_t CombatSystem::remove_unit_modifiers(ObjectId id, int32_t source_id, uint32_t source_crc) {
    Unit* u = unit(id);
    return u ? u->mods.remove_source(source_id, source_crc) : 0;
}

uint32_t CombatSystem::remove_unit_modifiers_in_list(ObjectId id, ModList list, int32_t source_id, uint32_t source_crc) {
    Unit* u = unit(id);
    return u ? u->mods.remove_source_in_list(list, source_id, source_crc) : 0;
}

void CombatSystem::set_health(ObjectId id, float h) {
    if (Unit* u = unit(id)) u->health = h;
}

void CombatSystem::set_shield(ObjectId id, float s) {
    if (Unit* u = unit(id)) u->shield = s;
}

void CombatSystem::set_out_of_combat(ObjectId id, bool out_of_combat) {
    Unit* u = unit(id);
    if (!u) return;
    const float adj = desc_of(*u).out_of_combat_defense_adjustment;
    if (adj == 0.0f) return;
    const float v = out_of_combat ? adj : 0.0f;
    const uint32_t src = name_crc("Out_Of_Combat_Defense_Adjustment");  // [port] the source key
    for (const ModifierEntry& e : u->mods.entries())  // unchanged: no write (keeps the set's version, so no cache refresh)
        if (e.source_id == static_cast<int32_t>(id) && e.source_crc == src && e.list == static_cast<uint8_t>(ModList::Defense))
            if (e.value == v) return;
    u->mods.set_by_source(ModList::Defense, 0, v, kPermanent, src, static_cast<int32_t>(id));
    ensure_cache(*u);  // the reduced lists as they are now (writes only this unit; reads the player sets)
}

// ================================================================================================
// modifiers
// ================================================================================================

void CombatSystem::refresh_unit_cache(Unit& u) {
    const ModifierSet* ps = (u.owner >= 0 && static_cast<size_t>(u.owner) < player_mods_.size())
                                ? &player_mods_[static_cast<size_t>(u.owner)]
                                : nullptr;
    reduce_all(ps, &u.mods, default_list_clamps(), u.mod_r);
    u.mod_ver = u.mods.version();
    u.player_ver = ps ? ps->version() : 0;
    u.mod_valid = 1;
    u.own_mult = u.ability_state.mult;
    u.mult = u.own_mult;
}

void CombatSystem::ensure_cache(Unit& u) {
    const ModifierSet* ps = (u.owner >= 0 && static_cast<size_t>(u.owner) < player_mods_.size())
                                ? &player_mods_[static_cast<size_t>(u.owner)]
                                : nullptr;
    if (u.mod_valid && u.mod_ver == u.mods.version() && u.player_ver == (ps ? ps->version() : 0)) return;
    reduce_all(ps, &u.mods, default_list_clamps(), u.mod_r);
    u.mod_ver = u.mods.version();
    u.player_ver = ps ? ps->version() : 0;
    u.mod_valid = 1;
}

float CombatSystem::modifier(ObjectId id, ModList list) {
    Unit* u = unit(id);
    if (!u) return 0.0f;
    ensure_cache(*u);
    return mod_r(*u, list);
}

float CombatSystem::mod_multiplier(ObjectId id, ModKind kind) const {
    const Unit* u = unit(id);
    return u ? mult(*u, kind) : 1.0f;
}

float CombatSystem::modifier_cached(ObjectId id, ModList list) const {
    const Unit* u = unit(id);
    return u ? mod_r(*u, list) : 0.0f;
}

float CombatSystem::fire_rate_of(ObjectId id) const {
    const Unit* u = unit(id);
    return u ? fire_rate(*u) : 1.0f;
}

}  // namespace alamo::tactical::combat
