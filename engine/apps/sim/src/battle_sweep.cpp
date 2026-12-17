// #1668: one step of alamo_headless --sweep (battle_sweep.hpp).
#include "alamo/sim/battle_sweep.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <iterator>
#include <map>
#include <set>
#include <span>
#include <string_view>
#include <utility>

#include "alamo/commands/command.hpp"
#include "alamo/core/dmath.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/object_scripts.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/tactical/combat/formulas.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/ability_host.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/abilities/countdown.hpp"
#include "tactical_battle_common.hpp"

namespace alamo::sim {

namespace {

using objects::ObjectId;

constexpr std::string_view kUnitWeapon = "<unit weapon>";  // as alamo::coverage::kUnitWeapon
// run_coverage's USED events (tools/modaudit/run_coverage.py): the ability was switched on, a targeted one issued or
// applied, or its effect went on.
bool use_event(ta::AbilityEventKind k) {
    return k == ta::AbilityEventKind::Activated || k == ta::AbilityEventKind::TargetIssued ||
           k == ta::AbilityEventKind::PendingFired || std::string_view(ta::ability_event_kind_name(k)) == "EffectOn";
}

bool finite(Vec3 p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }

float dist2d(Vec3 a, Vec3 b) { return dmath::hypot(a.x - b.x, a.y - b.y); }

constexpr float kNeverHit = 1.0e6f;  // seconds since the last hit, for a victim never hit (the spline's last point)

// The tolerances of the measured values (docs/MODS.md "Directed sweep", its measured values table).
constexpr double kSpeedOver = 0.05;   // faster than the fastest member's data by more than this fraction (no lower
                                      // bound: a slow-accelerating capital ship does not reach its speed on the move)
constexpr double kDamageOver = 0.02;  // a hit above its shot's damage x multipliers
constexpr double kDamageUnder = 0.5;  // no hit reached half of it
constexpr double kIntervalFrames = 1; // two shots closer than the recharge formulas allow, beyond one frame of rounding
constexpr double kRangeOver = 0.02;   // a shot beyond the range test's limit
constexpr double kAbilityFrames = 1;  // an ability's duration or recharge off its countdown's by more than a frame
constexpr double kAbilityStat = 0.001;  // a member's multiplier changed by other than the ability's bonus (float rounding)

class Step {
public:
    Step(SimHost& host, CampaignBattles& battles, const SweepLimits& lim, uint8_t player, uint8_t enemy)
        : host_(host), battles_(battles), lim_(lim), player_(player), enemy_(enemy) {}

    void run(uint32_t type, bool company, uint32_t target, bool target_company, SweepResult& r) {
        if (!battle() || !mode()) {
            r.error = "no running battle";
            return;
        }
        r.type = std::string(mode()->types().name(type));
        const uint64_t errors_before = lua_errors();
        const ObjectScriptHost* scripts = host_.object_scripts();
        const std::map<std::string, uint64_t> texts_before = scripts ? scripts->error_counts() : std::map<std::string, uint64_t>{};
        space_ = battle()->is_space_battle();
        float mn[2], mx[2];  // the arena: the middle of the playable box
        if (LiveBattleReadView(*battle()).map().playable_box(mn, mx)) centre_ = {(mn[0] + mx[0]) / 2.0f, (mn[1] + mx[1]) / 2.0f, 0.0f};
        group_ = spawn(type, company, base(), player_);
        r.fielded = static_cast<uint32_t>(group_.size());
        expected(r);
        classify(r);
        tick(r);
        if (!group_.empty()) {
            move(r);
            attack(target, target_company, r);
        }
        kill(r);
        r.lua_errors = lua_errors() - errors_before;
        if (scripts)
            for (const auto& [text, n] : scripts->error_counts()) {
                const auto it = texts_before.find(text);
                if (r.lua_texts.size() < 3 && n > (it == texts_before.end() ? 0 : it->second)) r.lua_texts.push_back(text);
            }
        judge(r);
    }

private:
    TacticalBattle* battle() { return battles_.battle(); }
    TacticalMode* mode() { return host_.tactical(); }
    SimRng& rng() { return host_.random().synced(); }

    uint64_t lua_errors() const {
        const ObjectScriptHost* s = host_.object_scripts();
        return s ? s->error_total() : 0;
    }

    Vec3 base() const { return {centre_.x - (space_ ? 600.0f : 150.0f), centre_.y, 0.0f}; }

    // A clear cell near `p` on land (the spiral of TacticalBattle::snap_passable), the terrain height under it.
    Vec3 place(Vec3 p) {
        if (space_) return p;
        const LiveBattleReadView view(*battle());
        const mv::PassabilityGrid& g = view.passability();
        const int32_t cx = mv::world_to_cell(p.x), cy = mv::world_to_cell(p.y);
        for (int32_t r = 0; r <= 60; ++r)
            for (int32_t dy = -r; dy <= r; ++dy)
                for (int32_t dx = -r; dx <= r; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dy)) != r || !g.passable_cell(cx + dx, cy + dy, mv::kPassClear)) continue;
                    const mv::V2 c = mv::cell_center(cx + dx, cy + dy);
                    return {c.x, c.y, battle()->ground_height(c.x, c.y)};
                }
        return {p.x, p.y, battle()->ground_height(p.x, p.y)};
    }

    // The battle units a spawn created (company and squadron members; containers are no battle units).
    std::vector<ObjectId> spawn(uint32_t type, bool company, Vec3 at, uint8_t owner) {
        TacticalBattle& b = *battle();
        const size_t before = b.units().size();
        objects::SpawnParams p;
        p.type = type;
        p.owner = owner;
        p.facing = {owner == player_ ? 1.0f : -1.0f, 0.0f, 0.0f};
        const uint32_t n = company ? 1 : std::max<uint32_t>(lim_.group, 1);
        for (uint32_t i = 0; i < n; ++i) {
            p.position = place({at.x, at.y + (static_cast<float>(i) - static_cast<float>(n - 1) / 2.0f) * (space_ ? 250.0f : 40.0f), at.z});
            if (company) b.script_spawn_company(*mode(), p);
            else b.script_spawn(*mode(), p, true);
        }
        std::vector<ObjectId> ids;
        for (size_t i = before; i < b.units().size(); ++i)
            if (b.units()[i].alive) ids.push_back(b.units()[i].id);
        return ids;
    }

    bool alive(ObjectId id) { return battle() && battle()->combat().alive(id); }

    Vec3 position(ObjectId id) {
        const objects::ObjectHandle h = mode()->primary().find(id);
        return h ? mode()->primary().position(h) : Vec3{};
    }

    Vec3 centroid(const std::vector<ObjectId>& ids) {
        Vec3 c{};
        float n = 0.0f;
        for (const ObjectId id : ids)
            if (alive(id)) {
                const Vec3 p = position(id);
                c = {c.x + p.x, c.y + p.y, c.z + p.z};
                n += 1.0f;
            }
        return n > 0.0f ? Vec3{c.x / n, c.y / n, c.z / n} : base();
    }

    // The weapons and abilities of the group's member types, from the battle's combat and ability tables.
    void expected(SweepResult& r) {
        TacticalBattle& b = *battle();
        const tc::CombatData& data = b.combat().data();
        std::set<uint32_t> descs;
        for (const ObjectId id : group_) descs.insert(b.combat().desc_index(id));
        std::set<uint8_t> abilities;
        std::set<uint8_t> on_at_spawn;  // Active_By_Default: the battle switched it on when the member spawned
        for (const uint32_t d : descs) {
            if (d >= data.units.size()) continue;
            const tc::UnitDesc& u = data.units[d];
            for (const uint32_t hp : u.hardpoints)
                if (hp < data.hardpoints.size() && data.hardpoints[hp].projectile >= 0) {
                    const tc::HardpointDesc& hd = data.hardpoints[hp];
                    const size_t slot = weapon_slot(u.name, hd.name, r);
                    // a special weapon fires only charged, at its Blast ability's Damage_Multiplier (#1867's to measure)
                    if (hd.kind != tc::HardpointKind::WeaponSpecial) shot_kind(d, hd.projectile, slot, hd.projectile_damage);
                    if (std::count(u.hardpoints.begin(), u.hardpoints.end(), hp) == 1) single_hardpoint_.insert(hp);
                }
            if (u.weapon_projectile >= 0 || !u.weapon_projectiles.empty()) {
                const size_t slot = weapon_slot(u.name, kUnitWeapon, r);
                shot_kind(d, u.weapon_projectile, slot, 0.0f);
                for (const int32_t p : u.weapon_projectiles) shot_kind(d, p, slot, 0.0f);
            }
            if (d < b.tables().abilities.objects.size())
                for (const ta::UnitAbilityRecord& a : b.tables().abilities.objects[d].unit_abilities)
                    if (a.type != 0) {
                        abilities.insert(a.type);
                        if (a.active_by_default) on_at_spawn.insert(a.type);
                    }
        }
        for (const uint8_t a : abilities) {
            ability_index_[a] = r.abilities.size();
            r.abilities.push_back({ta::ability_type_info(a).name, on_at_spawn.count(a) != 0});
        }
    }

    // SweepResult::classes from the members' data (combat, ability and movement tables), and the invariants they skip.
    void classify(SweepResult& r) {
        if (group_.empty()) return;
        TacticalBattle& b = *battle();
        const tc::CombatData& data = b.combat().data();
        const bool unarmed = r.weapons.empty();
        const bool self_destruct_only = !ability_index_.empty() &&
            std::all_of(ability_index_.begin(), ability_index_.end(), [](const auto& a) { return a.first == ta::kSelfDestruct; });
        const std::vector<ObjectId> ids = movers();
        const bool immobile = !ids.empty() && std::all_of(ids.begin(), ids.end(), [&](ObjectId id) {
            return !(b.movement().view(id).max_speed > 0.0f);
        });
        const objects::GameObjectTypes& types = mode()->types();
        const bool untargetable = std::all_of(group_.begin(), group_.end(), [&](ObjectId id) {
            const uint32_t d = b.combat().desc_index(id);
            if (d >= data.units.size()) return false;
            const int32_t t = data.units[d].object_type;
            return data.units[d].immune_to_damage ||
                   (t >= 0 && static_cast<size_t>(t) < types.size() && !types.get(static_cast<uint32_t>(t), objects::tags::Is_Valid_Target));
        });
        if (unarmed && self_destruct_only) r.classes.push_back("self_destruct");
        if (immobile) r.classes.push_back("immobile");
        if (unarmed) r.classes.push_back("unarmed");
        if (untargetable) r.classes.push_back("untargetable");
        if ((unarmed && self_destruct_only) || immobile) r.skipped = {"moved", "stuck"};
        if (unarmed) r.skipped.insert(r.skipped.end(), {"fired", "damage"});
        if (untargetable) r.skipped.push_back("destroyed");
    }

    bool skipped(const SweepResult& r, std::string_view invariant) const {
        return std::find(r.skipped.begin(), r.skipped.end(), invariant) != r.skipped.end();
    }

    // The damage one hit of projectile `p` fired by member desc `d` can deal before multipliers: at most the weapon's
    // Projectile_Damage override (else the projectile's) or its blast damage, whichever is larger; at least the direct
    // damage, unless it has a blast (a blast hit falls off with distance and is split over the victim's hard points).
    // And the weapon slots it counts for.
    void shot_kind(uint32_t d, int32_t p, size_t slot, float override_damage) {
        const tc::CombatData& data = battle()->combat().data();
        if (p < 0 || static_cast<size_t>(p) >= data.projectiles.size()) return;
        const tc::ProjectileDesc& pd = data.projectiles[static_cast<size_t>(p)];
        const float direct = override_damage > 0.0f ? override_damage : pd.damage;
        const bool blast = pd.blast_area_damage > 0.0f && pd.blast_area_range > 0.0f;
        ShotKind& k = shot_kinds_[{d, p}];
        const bool first = k.slots.empty();
        k.most = std::max({k.most, direct, blast ? pd.blast_area_damage : 0.0f});
        k.least = blast || !(direct > 0.0f) ? 0.0f : first ? direct : std::min(k.least, direct);
        if (std::find(k.slots.begin(), k.slots.end(), slot) == k.slots.end()) k.slots.push_back(slot);
    }

    size_t weapon_slot(std::string_view type, std::string_view weapon, SweepResult& r) {
        const auto key = std::make_pair(std::string(type), std::string(weapon));
        if (const auto it = weapon_index_.find(key); it != weapon_index_.end()) return it->second;
        weapon_index_[key] = r.weapons.size();
        r.weapons.push_back({key.first, key.second, 0});
        return r.weapons.size() - 1;
    }

    // One tick, then the battle's per-tick outputs for the group: shots, damage dealt, ability use, positions.
    bool tick(SweepResult& r) {
        host_.tick_once();
        TacticalBattle* b = battle();
        if (!b || !mode()) return false;
        const std::set<ObjectId> mine(group_.begin(), group_.end());
        const tc::CombatData& data = b->combat().data();
        std::map<uint32_t, size_t> flights;  // projectile serial -> index, for this tick's shots
        if (!b->combat().shot_events().empty())
            for (size_t i = 0; i < b->combat().projectile_count(); ++i) flights[b->combat().projectile(i).serial] = i;
        for (const tc::ShotEvent& s : b->combat().shot_events()) {
            if (!mine.contains(s.shooter)) continue;
            const uint32_t d = b->combat().desc_index(s.shooter);
            const std::string_view type = d < data.units.size() ? std::string_view(data.units[d].name) : std::string_view("<none>");
            const std::string_view weapon = s.hardpoint >= 0 && static_cast<size_t>(s.hardpoint) < data.hardpoints.size()
                                                ? std::string_view(data.hardpoints[static_cast<size_t>(s.hardpoint)].name)
                                                : kUnitWeapon;
            const size_t slot = weapon_slot(type, weapon, r);
            ++r.weapons[slot].shots;
            measure_shot(s, d, slot, r.weapons[slot], flights);
        }
        for (const tc::DamageEvent& e : b->combat().damage_events())
            if (mine.contains(e.source) && !mine.contains(e.victim)) {
                r.damage += e.after_multipliers;
                measure_damage(e, r);
            }
        ++frame_;
        read_ability_events(r);
        measure_abilities(r);
        for (const ObjectId id : group_)
            if (alive(id) && !finite(position(id))) r.non_finite = true;
        return true;
    }

    // A measure keeps the sample with the largest `ratio` (the one furthest against the data); true when it was kept.
    static bool keep(SweepMeasure& m, double measured, double expected, double& best, double ratio) {
        if (m.measured >= 0.0 && ratio <= best) return false;
        m = {measured, expected};
        best = ratio;
        return true;
    }

    // A shot of `slot`: for a hardpoint, its range (the XY distance from where the shot's projectile set off to the target's
    // centre, against the range test's limit: Fire_Range_Distance x (1 + list 8) plus the target's radius, plus the
    // radius again for an aim point on the target's hull, plus one frame of the projectile's flight) and, for a hardpoint
    // the member has once, the gap since its last shot against the least the recharge formulas gave at that shot (the
    // pulse delay inside a burst, Fire_Min_Recharge_Seconds between bursts, at its W and F). A unit weapon has no range test
    // at fire time (LOB_SOLVER section 8 item 22) and a random recharge, so neither is measured for it.
    void measure_shot(const tc::ShotEvent& s, uint32_t d, size_t slot, SweepWeapon& w, const std::map<uint32_t, size_t>& flights) {
        const tc::CombatSystem& c = battle()->combat();
        const tc::CombatData& data = c.data();
        if (d >= data.units.size() || s.hardpoint < 0 || static_cast<size_t>(s.hardpoint) >= data.hardpoints.size()) return;
        const tc::UnitDesc& ud = data.units[d];
        const tc::HardpointDesc* hd = &data.hardpoints[static_cast<size_t>(s.hardpoint)];
        const uint32_t td = c.desc_index(s.target);
        if (const auto f = flights.find(s.serial); f != flights.end() && td < data.units.size()) {
            const tc::ProjectileView p = c.projectile(f->second);
            const Vec3 from{p.pos.x - p.dir.x * p.travelled, p.pos.y - p.dir.y * p.travelled, p.pos.z - p.dir.z * p.travelled};
            const float step = p.desc < data.projectiles.size() ? data.projectiles[p.desc].max_speed : 0.0f;
            const double limit = tc::fire_range(hd->fire_range, c.modifier_cached(s.shooter, tc::ModList::FireRange)) +
                                 2.0 * data.units[td].radius + step;
            const double dist = dist2d(from, position(s.target));
            if (limit > 0.0) keep(w.range, dist, limit, best_[slot].range, dist / limit);
        }
        if (!single_hardpoint_.contains(static_cast<uint32_t>(s.hardpoint))) return;
        const auto it = std::find(ud.hardpoints.begin(), ud.hardpoints.end(), static_cast<uint32_t>(s.hardpoint));
        const float W = c.weapon_delay_factor(s.shooter, static_cast<uint32_t>(it - ud.hardpoints.begin()));
        const float F = c.fire_rate_of(s.shooter);
        SimRng fixed;  // min == max: the formula's draw has one value
        int32_t least = tc::hp_full_recharge(hd->min_recharge, hd->min_recharge, hd->pulse_count, W, F, c.config().fps, fixed).frames;
        if (hd->pulse_count > 1) least = std::min(least, tc::hp_pulse_recharge(hd->pulse_delay, 1, W, F, c.config().fps).frames);
        // the recharge runs from the shot at the W and F of that shot: the gap to the next is held against those
        const auto [last, first] = last_shot_.try_emplace(std::make_pair(s.shooter, s.hardpoint), LastShot{frame_, least});
        const LastShot before = last->second;
        last->second = {frame_, least};
        if (first) return;
        const double gap = static_cast<double>(frame_ - before.frame);
        keep(w.interval, gap, before.least, best_[slot].interval, static_cast<double>(before.least) - gap);
    }

    // A hit of the group's projectile: after_multipliers against the shot's damage times Take_Damage's multipliers of the
    // shooter and the victim this tick (CAUSE_DAMAGE, TAKE_DAMAGE, Get_Damage_Multiplier without the AI and cover terms,
    // which only lower a hit) and the largest diminishing-firepower factor.
    void measure_damage(const tc::DamageEvent& e, SweepResult& r) {
        if (!e.source_is_projectile || e.kind != tc::kKindNormal || e.projectile_desc < 0) return;
        if (ability_index_.contains(ta::kLuckyShot)) return;  // a lucky hit is x the ability's CAUSE_DAMAGE (#1867's to measure)
        const tc::CombatSystem& c = battle()->combat();
        const auto it = shot_kinds_.find({c.desc_index(e.source), e.projectile_desc});
        if (it == shot_kinds_.end() || !(it->second.most > 0.0f)) return;
        const float m = tc::damage_multiplier(c.modifier_cached(e.source, tc::ModList::Damage),
                                              c.modifier_cached(e.victim, tc::ModList::Defense), 1.0f, 1.0f);
        const double scale = static_cast<double>(c.mod_multiplier(e.source, tc::ModKind::CauseDamage)) *
                             c.mod_multiplier(e.victim, tc::ModKind::TakeDamage) * m;
        const double most = it->second.most * scale * diminishing_peak();
        if (!(most > 0.0)) return;
        for (const size_t slot : it->second.slots) {
            SweepMeasure& w = r.weapons[slot].damage;
            if (keep(w, e.after_multipliers, most, best_[slot].damage, e.after_multipliers / most) && it->second.least > 0.0f)
                w.least = it->second.least * scale * c.diminishing_at(kNeverHit);
        }
    }

    // The largest diminishing-firepower factor a hit can get: the spline sampled at every frame up to its last point
    // (a natural cubic spline can overshoot its points; the first hit gets the last point).
    float diminishing_peak() {
        if (dim_peak_ > 0.0f) return dim_peak_;
        const tc::CombatSystem& c = battle()->combat();
        const auto& pts = c.config().diminishing_firepower;
        const float fps = static_cast<float>(c.config().fps);
        const int32_t frames = pts.empty() ? 0 : frames_trunc(std::max(pts.back().first, 0.0f) * fps) + 1;
        dim_peak_ = c.diminishing_at(kNeverHit);
        for (int32_t f = 0; f <= frames; ++f) dim_peak_ = std::max(dim_peak_, c.diminishing_at(static_cast<float>(f) / fps));
        return dim_peak_;
    }

    // #1867: each member's abilities after a tick, by state rather than events (the battle consumes the ability events
    // inside its tick). An ability that went on: each Mod_Multiplier kind its data gives a bonus, the member's multiplier
    // after over the one before, when no other ability of the member changed that tick and the ability is in one of the
    // type's first two Unit_Abilities_Data entries (the only ones Mod_Multiplier reads, AbilitySystem::sync_combat). One
    // that went off once its countdown ran to the end: the frames it was on, against Expiration_Seconds through
    // Countdown::start_active. Then the frames until its countdown is back to 0, against Recharge_Seconds x (1 + list 9 of
    // its own modifier set) through Countdown::start_recharge.
    void measure_abilities(SweepResult& r) {
        TacticalBattle& b = *battle();
        const ta::AbilitySystem& ab = b.abilities();
        const tc::CombatSystem& c = b.combat();
        const objects::GameObjectTypes& types = mode()->types();
        const uint32_t fps = ab.config().fps;
        for (const ObjectId id : group_) {
            if (!alive(id)) continue;
            Multipliers now{};
            for (uint32_t k = 0; k < tc::kModKindCount; ++k) now[k] = c.mod_multiplier(id, static_cast<tc::ModKind>(k + 1));
            const auto before = mults_.find(id);
            uint32_t switched = 0;
            for (const auto& [type, index] : ability_index_)
                if (ab.has_ability(id, type) && ab.is_active(id, type) != tracks_[{id, type}].active) ++switched;
            const uint32_t d = c.desc_index(id);
            const int32_t t = d < c.data().units.size() ? c.data().units[d].object_type : -1;
            const bool misread = !lim_.misread_ability_type.empty() && t >= 0 && static_cast<size_t>(t) < types.size() &&
                                 types.name(static_cast<uint32_t>(t)) == lim_.misread_ability_type;
            const float scale = misread ? lim_.misread_scale : 1.0f;
            for (const auto& [type, index] : ability_index_) {
                const ta::UnitAbilityRecord* rec = ab.record(id, type);
                if (!rec || !ab.has_ability(id, type)) continue;
                SweepAbility& a = r.abilities[index];
                AbilityTrack& tr = tracks_[{id, type}];
                const bool on = ab.is_active(id, type);
                if (on && !tr.active) {
                    tr.on = frame_;
                    tr.off = -1;
                    if (switched == 1 && before != mults_.end() && in_slot(d, type) && type != ta::kLuckyShot)
                        for (uint32_t k = 0; k < tc::kModKindCount; ++k)
                            if (rec->combat.mult[k] != 1.0f && before->second[k] != 0.0f)
                                ability_stat(a, ta::mod_kind_name(static_cast<uint8_t>(k + 1)), now[k] / before->second[k],
                                             static_cast<double>(rec->combat.mult[k]) * scale);
                }
                if (on) {
                    tr.ran_out = ab.countdown_phase(id, type) == 1 && ab.countdown_counter(id, type) + 1 >= ab.countdown_maximum(id, type);
                } else if (tr.active && tr.ran_out) {  // not one switched off early (its recharge is cut short too)
                    tr.off = frame_;
                    ta::Countdown cd;
                    if (cd.start_active(type, rec->expiration_seconds * scale, fps)) keep_frames(a.duration, frame_ - tr.on, cd.maximum[type]);
                }
                if (!on && tr.off >= 0 && ab.countdown_counter(id, type) < 1) {
                    ta::Countdown cd;
                    const tc::ModifierSet* own = c.modifiers_of(id);
                    const float r9 = own ? tc::reduce_list(nullptr, own, tc::ModList::AbilityRecharge) : 0.0f;
                    if (cd.start_recharge(type, rec->recharge_seconds, r9, fps)) keep_frames(a.recharge, frame_ - tr.off, cd.maximum[type]);
                    tr.off = -1;
                }
                tr.active = on;
            }
            mults_[id] = now;
        }
    }

    // Whether an ability of a member that is on (until its countdown ends) or recharging ends within `left` frames.
    bool ability_due(uint32_t left) const {
        const ta::AbilitySystem& ab = battles_.battle()->abilities();
        for (const auto& [key, tr] : tracks_) {
            if (!tr.active && tr.off < 0) continue;
            const int32_t counter = ab.countdown_counter(key.first, key.second);
            const int32_t rest = tr.active ? (ab.countdown_phase(key.first, key.second) == 1 ? ab.countdown_maximum(key.first, key.second) - counter : -1)
                                           : counter;
            if (rest >= 0 && static_cast<uint32_t>(rest) < left) return true;
        }
        return false;
    }

    // Whether `type` is one of the first two Unit_Abilities_Data entries of member desc `d`.
    bool in_slot(uint32_t d, uint8_t type) {
        const auto& objects = battle()->tables().abilities.objects;
        if (d >= objects.size()) return false;
        const auto& list = objects[d].unit_abilities;
        for (size_t s = 0; s < std::min<size_t>(2, list.size()); ++s)
            if (list[s].type == type) return true;
        return false;
    }

    // A measured ability value keeps the sample furthest from its expected one.
    static void keep_frames(SweepMeasure& m, int64_t measured, int32_t expected) {
        const double off = std::abs(static_cast<double>(measured) - expected);
        if (m.measured < 0.0 || off > std::abs(m.measured - m.expected)) m = {static_cast<double>(measured), static_cast<double>(expected)};
    }
    static void ability_stat(SweepAbility& a, const char* stat, double measured, double expected) {
        auto it = std::find_if(a.stats.begin(), a.stats.end(), [&](const SweepAbilityStat& x) { return x.stat == stat; });
        if (it == a.stats.end()) it = a.stats.insert(a.stats.end(), {stat, {}});
        SweepMeasure& m = it->change;
        if (m.measured < 0.0 || std::abs(measured / expected - 1.0) > std::abs(m.measured / m.expected - 1.0)) m = {measured, expected};
    }

    void read_ability_events(SweepResult& r) {
        const std::set<ObjectId> mine(group_.begin(), group_.end());
        for (const ta::AbilityEvent& e : battle()->abilities().events())
            if (mine.contains(e.id) && use_event(e.kind))
                if (const auto it = ability_index_.find(e.type); it != ability_index_.end()) r.abilities[it->second].used = true;
    }

    std::vector<ObjectId> movers() {
        std::vector<ObjectId> out;
        for (const TacticalBattle::Unit& u : battle()->units())
            if (u.alive && u.movable && std::find(group_.begin(), group_.end(), u.id) != group_.end()) out.push_back(u.id);
        return out;
    }

    // Move every mover a short way. Moved: each one left its spot. Stuck: one still has its move goal but has not changed
    // place for SweepLimits::stall_frames (a mover that arrived drops its goal; a slow one keeps changing place).
    void move(SweepResult& r) {
        const std::vector<ObjectId> ids = movers();
        if (ids.empty()) return;
        const float step = space_ ? 600.0f : 120.0f;
        const Vec3 from = centroid(ids);
        const Vec3 goal = place({from.x, from.y + step, from.z});
        std::map<ObjectId, Vec3> start;
        std::map<ObjectId, std::pair<Vec3, uint32_t>> last;  // the last place a mover changed to, and its frame
        std::vector<Vec3> track;  // the movers' centre after each frame while every one still has its goal
        bool tracking = true;
        for (const ObjectId id : ids) {
            start[id] = position(id);
            last[id] = {start[id], 0};
        }
        predict_speed(ids, r);
        battle()->order_move(*mode(), player_, ids, goal.x, goal.y, rng());
        for (uint32_t f = 1; f <= lim_.move_frames && tick(r); ++f) {
            bool going = false;
            tracking = tracking && std::all_of(ids.begin(), ids.end(), [&](ObjectId id) {
                return alive(id) && battle()->movement().has_goal_of(id); });
            if (tracking) track.push_back(centroid(ids));  // not the arrival step (a group's last frame can snap to its slots)
            predict_speed(ids, r);
            for (const ObjectId id : ids) {
                if (!alive(id) || !battle()->movement().has_goal_of(id)) continue;
                going = true;
                const Vec3 p = position(id);
                if (dist2d(p, last[id].first) > 1.0f) last[id] = {p, f};
                else if (f - last[id].second >= lim_.stall_frames) r.stuck = true;
            }
            if (!going || r.stuck) break;
        }
        r.moved = 1;
        for (const ObjectId id : ids)
            if (alive(id) && dist2d(position(id), start[id]) < std::min(20.0f, step / 10.0f)) r.moved = 0;
        battle()->order_stop(*mode(), player_, ids);
        // Measured on the group's centre, where the members' pushes on each other cancel out, over half a second, which a
        // single push or turn-in-place step does not fill. A group still slowing from its arrival (a space unit leaves hyperspace faster
        // than its top speed) is measured from its first frame at or under it.
        constexpr size_t kWindow = 15;
        size_t settled = 1;
        while (settled < track.size() && dist2d(track[settled], track[settled - 1]) > r.speed.expected * (1.0 + kSpeedOver)) ++settled;
        for (size_t i = settled - 1; i + kWindow < track.size(); ++i)
            r.speed.measured = std::max(r.speed.measured, static_cast<double>(dist2d(track[i + kWindow], track[i])) / kWindow);
    }

    // The top speed the data gives the fastest mover this frame: its type's Max_Speed x the mode's speed multiplier x its
    // current speed factor (the locomotor's own chain, MovementSystem::configure; a factor such as an aura's can change on
    // the move), or for a land team member its team's speed (the team's slowest raw Max_Speed x the multiplier x the
    // container's factor: the member's own factor does not enter).
    void predict_speed(const std::vector<ObjectId>& ids, SweepResult& r) {
        const tc::CombatSystem& c = battle()->combat();
        const objects::GameObjectTypes& types = mode()->types();
        const mv::MovementSystem& m = battle()->movement();
        for (const ObjectId id : ids) {
            const uint32_t d = c.desc_index(id);
            const int32_t t = d < c.data().units.size() ? c.data().units[d].object_type : -1;
            if (t < 0 || static_cast<size_t>(t) >= types.size()) continue;
            float raw = types.get(static_cast<uint32_t>(t), objects::tags::Max_Speed);
            if (!lim_.misread_type.empty() && types.name(static_cast<uint32_t>(t)) == lim_.misread_type) raw *= lim_.misread_scale;
            const double v = static_cast<double>(std::max(raw, 0.0f) * m.speed_multiplier() * m.speed_factor(id));
            const float team = m.view(id).team_speed;
            r.speed.expected = std::max({r.speed.expected, v, team < 1.0e30f ? static_cast<double>(team) : 0.0});
        }
    }

    float reach() {
        float range = 0.0f;
        for (const TacticalBattle::Unit& u : battle()->units())
            if (std::find(group_.begin(), group_.end(), u.id) != group_.end()) range = std::max(range, u.range);
        const float fallback = space_ ? 1200.0f : 250.0f;
        return range > 0.0f ? std::clamp(range * 0.7f, 80.0f, 3000.0f) : fallback;
    }

    bool all_fired(const SweepResult& r) const {
        return std::all_of(r.weapons.begin(), r.weapons.end(), [](const SweepWeapon& w) { return w.shots > 0; });
    }

    // The target group in front of the group, then (while a weapon has not fired: a hardpoint whose fire cone faces
    // another way) behind it, on its left and on its right; a new target group when the last one is dead.
    void attack(uint32_t target, bool target_company, SweepResult& r) {
        static constexpr float kSides[][2] = {{1.0f, 0.0f}, {-1.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, -1.0f}};
        for (size_t phase = 0; phase < std::size(kSides); ++phase) {
            std::vector<ObjectId> live;
            for (const ObjectId id : group_)
                if (alive(id)) live.push_back(id);
            if (live.empty() || (phase > 0 && all_fired(r))) return;
            const Vec3 c = centroid(live);
            const float d = reach();
            const Vec3 at = place({c.x + kSides[phase][0] * d, c.y + kSides[phase][1] * d, c.z});
            std::vector<ObjectId> foes;
            for (const ObjectId id : targets_)
                if (alive(id)) foes.push_back(id);
            if (foes.empty()) {
                foes = spawn(target, target_company, at, enemy_);
                targets_.insert(targets_.end(), foes.begin(), foes.end());
            } else {
                const Vec3 from = centroid(foes), face{-kSides[phase][0], -kSides[phase][1], 0.0f};
                for (const ObjectId id : foes) {
                    const Vec3 p = position(id);
                    battle()->teleport(*mode(), id, place({at.x + p.x - from.x, at.y + p.y - from.y, at.z}), face);
                }
            }
            if (foes.empty()) return;
            battle()->order_attack(*mode(), player_, live, foes.front(), rng());
            if (phase == 0) use_abilities(live, r, foes.front());
            const uint32_t frames = phase == 0 ? lim_.attack_frames : lim_.attack_frames / 2;
            for (uint32_t f = 1; f <= frames && tick(r); ++f) {
                const bool used = std::all_of(r.abilities.begin(), r.abilities.end(), [](const SweepAbility& a) { return a.used; });
                const bool done = all_fired(r) && (r.weapons.empty() || r.damage > 0.0);
                // an ability unused for 10 s stays unused; one being measured that ends inside the window is waited for
                if (((f >= 30 && done && used) || (f >= 300 && done)) && !ability_due(frames - f)) return;
                if (std::none_of(group_.begin(), group_.end(), [&](ObjectId id) { return alive(id); })) return;
                if (std::none_of(foes.begin(), foes.end(), [&](ObjectId id) { return alive(id); })) break;
            }
        }
    }

    // Every ability the members have: switched on (command 43); one that cannot be switched on is used on the first
    // target (command 40).
    void use_abilities(const std::vector<ObjectId>& live, SweepResult& r, ObjectId target) {
        for (const auto& [type, index] : ability_index_) {
            commands::EventData on(commands::EventType::SetUnitAbilityMode);
            on.set("ability", type).set("on", 1).set_ids("units", std::vector<uint32_t>(live.begin(), live.end()));
            commands::RejectReason why = battle()->handle_command(*mode(), player_, on, rng());
            if (why != commands::RejectReason::None) {
                const commands::EventData at =
                    commands::ev::ability(std::vector<uint32_t>(live.begin(), live.end()), type, static_cast<uint32_t>(target));
                why = battle()->handle_command(*mode(), player_, at, rng());
            }
            if (why == commands::RejectReason::None) r.abilities[index].used = true;
            read_ability_events(r);
        }
    }

    void kill(SweepResult& r) {
        if (!battle() || !mode()) return;
        std::vector<ObjectId> all = group_;
        all.insert(all.end(), targets_.begin(), targets_.end());
        for (const ObjectId id : all)
            if (alive(id)) battle()->script_damage(*mode(), id, 1.0e9f, false);
        for (uint32_t f = 0; f < lim_.kill_frames && tick(r); ++f) {}
        if (!battle() || !mode()) return;
        for (const ObjectId id : group_)
            if (alive(id)) ++r.survivors;
        for (const ObjectId id : all)  // a member that did not die leaves without effects: the next group starts clean
            if (const objects::ObjectHandle h = mode()->primary().find(id); h && mode()->primary().alive(h))
                battle()->script_despawn(*mode(), h);
        host_.tick_once();
    }

    void judge(SweepResult& r) {
        if (r.fielded == 0) r.failed.push_back("created");
        if (r.moved == 0 && !skipped(r, "moved")) r.failed.push_back("moved");
        if (r.stuck && !skipped(r, "stuck")) r.failed.push_back("stuck");
        if (r.moved == 1 && !skipped(r, "moved") && r.speed.expected >= 0.0 && r.speed.measured > r.speed.expected * (1.0 + kSpeedOver))
            r.failed.push_back("speed");
        for (const SweepWeapon& w : r.weapons)
            if (w.shots == 0) r.failed.push_back("fired:" + w.type + "/" + w.weapon);
        for (const SweepWeapon& w : r.weapons) {
            const std::string name = w.type + "/" + w.weapon;
            if (w.damage.measured >= 0.0 &&
                (w.damage.measured > w.damage.expected * (1.0 + kDamageOver) || w.damage.measured < w.damage.least * kDamageUnder))
                r.failed.push_back("shot_damage:" + name);
            if (w.interval.measured >= 0.0 && w.interval.measured < w.interval.expected - kIntervalFrames)
                r.failed.push_back("fire_rate:" + name);
            if (w.range.measured >= 0.0 && w.range.measured > w.range.expected * (1.0 + kRangeOver)) r.failed.push_back("range:" + name);
        }
        if (r.fielded && !r.weapons.empty() && r.damage <= 0.0) r.failed.push_back("damage");
        if (r.fielded && r.survivors && !skipped(r, "destroyed")) r.failed.push_back("destroyed");
        if (r.non_finite) r.failed.push_back("finite");
        if (r.lua_errors) r.failed.push_back("lua");
        for (const SweepAbility& a : r.abilities)
            if (!a.used) r.failed.push_back("ability:" + a.ability);
        for (const SweepAbility& a : r.abilities) {
            for (const SweepAbilityStat& x : a.stats)
                if (x.change.measured >= 0.0 && std::abs(x.change.measured / x.change.expected - 1.0) > kAbilityStat)
                    r.failed.push_back("ability_effect:" + a.ability + "/" + x.stat);
            if (a.duration.measured >= 0.0 && std::abs(a.duration.measured - a.duration.expected) > kAbilityFrames)
                r.failed.push_back("ability_duration:" + a.ability);
            if (a.recharge.measured >= 0.0 && std::abs(a.recharge.measured - a.recharge.expected) > kAbilityFrames)
                r.failed.push_back("ability_recharge:" + a.ability);
        }
    }

    SimHost& host_;
    CampaignBattles& battles_;
    const SweepLimits& lim_;
    uint8_t player_, enemy_;
    bool space_ = true;
    Vec3 centre_{};
    std::vector<ObjectId> group_, targets_;
    std::map<std::pair<std::string, std::string>, size_t> weapon_index_;
    std::map<uint8_t, size_t> ability_index_;
    struct ShotKind {
        float most = 0.0f, least = 0.0f;  // the damage before multipliers (least 0: no least)
        std::vector<size_t> slots;  // the weapons that fire it
    };
    std::map<std::pair<uint32_t, int32_t>, ShotKind> shot_kinds_;  // (member desc, ProjectileDesc index)
    std::set<uint32_t> single_hardpoint_;                          // HardpointDescs no member type lists twice
    struct LastShot {
        uint32_t frame;  // frame_
        int32_t least;   // the least recharge in frames the formulas gave at it
    };
    std::map<std::pair<ObjectId, int32_t>, LastShot> last_shot_;  // (shooter, HardpointDesc) -> its last shot
    struct Best {
        double damage = 0.0, interval = 0.0, range = 0.0;
    };
    std::map<size_t, Best> best_;  // per weapon slot: the ratio of the sample each SweepMeasure keeps
    uint32_t frame_ = 0;           // ticks since the group spawned
    using Multipliers = std::array<float, tc::kModKindCount>;
    std::map<ObjectId, Multipliers> mults_;  // each member's Mod_Multipliers after the last tick
    struct AbilityTrack {
        bool active = false;
        bool ran_out = false;  // on, and its countdown reached the end this tick
        uint32_t on = 0;       // frame_ it went on
        int64_t off = -1;      // frame_ it went off, while its recharge is measured; -1 none
    };
    std::map<std::pair<ObjectId, uint8_t>, AbilityTrack> tracks_;
    float dim_peak_ = 0.0f;        // diminishing_peak(), once read
};

}  // namespace

bool sweep_clear_sides(SimHost& host, CampaignBattles& battles, uint8_t player, uint8_t enemy) {
    TacticalBattle* b = battles.battle();
    TacticalMode* mode = host.tactical();
    if (!b || !mode) return false;
    objects::ObjectStore& store = mode->primary();
    std::vector<ObjectId> left;
    for (const TacticalBattle::Unit& u : b->units())
        if (const objects::ObjectHandle h = store.find(u.id); u.alive && h && (store.owner(h) == player || store.owner(h) == enemy))
            left.push_back(u.id);
    for (const ObjectId id : left)
        if (const objects::ObjectHandle h = store.find(id)) b->script_despawn(*mode, h);
    if (!left.empty()) host.tick_once();
    return true;
}

bool sweep_prepare_battle(SimHost& host, CampaignBattles& battles, uint8_t player, uint8_t enemy, uint32_t warmup_frames) {
    TacticalBattle* b = battles.battle();
    if (!b || !host.tactical()) return false;
    b->reward_enable_victory(true, 0);
    sweep_clear_sides(host, battles, player, enemy);
    for (uint32_t f = 0; f < warmup_frames; ++f) host.tick_once();
    return true;
}

SweepResult sweep_group(SimHost& host, CampaignBattles& battles, uint32_t type, bool company, uint32_t target, bool target_company,
                        const SweepLimits& limits, uint8_t player, uint8_t enemy) {
    SweepResult r;
    try {
        Step(host, battles, limits, player, enemy).run(type, company, target, target_company, r);
    } catch (const std::exception& e) {
        r.error = e.what();
    } catch (...) {
        r.error = "unknown exception";
    }
    if (!r.error.empty()) r.failed.push_back("exception");
    else sweep_clear_sides(host, battles, player, enemy);
    return r;
}

}  // namespace alamo::sim
