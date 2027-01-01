// #1668: one step of alamo_headless --sweep (battle_sweep.hpp).
#include "alamo/sim/battle_sweep.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <string_view>
#include <utility>

#include "alamo/commands/command.hpp"
#include "alamo/commands/events.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/core/dmath.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/objects/ability_element.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/battle_tables.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/object_scripts.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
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
constexpr double kSpeedOver = 0.05;
constexpr double kCruiseFraction = 0.65;
constexpr double kDamageOver = 0.02;  // a hit above its shot's damage x multipliers
constexpr double kDamageUnder = 0.5;  // no hit reached half of it
constexpr double kIntervalFrames = 1; // two shots closer than the recharge formulas allow, beyond one frame of rounding
constexpr double kRangeOver = 0.02;   // a shot beyond the range test's limit
constexpr double kAbilityFrames = 1;  // an ability's duration or recharge off its countdown's by more than a frame
constexpr double kAbilityStat = 0.001;  // a member's multiplier changed by other than the ability's bonus (float rounding)

bool despawn_sides(TacticalBattle& battle, TacticalMode& mode, uint8_t player, uint8_t enemy) {
    objects::ObjectStore& store = mode.primary();
    std::vector<ObjectId> left;
    for (const TacticalBattle::Unit& u : battle.units())
        if (const objects::ObjectHandle h = store.find(u.id); u.alive && h && (store.owner(h) == player || store.owner(h) == enemy))
            left.push_back(u.id);
    for (const ObjectId id : left)
        if (const objects::ObjectHandle h = store.find(id)) battle.script_despawn(mode, h);
    return !left.empty();
}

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
        arrive(group_, r);
        measure_auras(r);
        if (!group_.empty()) {
            move(r);
            attack(target, target_company, r);
            if (!dealt_with(r)) attack_plain(type, company, r);
        }
        kill(r);
        r.lua_errors = lua_errors() - errors_before;
        if (scripts)
            for (const auto& [text, n] : scripts->error_counts()) {
                const auto it = texts_before.find(text);
                if (n > (it == texts_before.end() ? 0 : it->second)) r.lua_texts.push_back(text);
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
                    weapons_[slot] = {d, hp};
                    // Charged BLAST shots are measured on their projectile, before hit modifiers.
                    if (hd.kind != tc::HardpointKind::WeaponSpecial) shot_kind(d, hd.projectile, slot, hd.projectile_damage);
                    if (std::count(u.hardpoints.begin(), u.hardpoints.end(), hp) == 1) single_hardpoint_.insert(hp);
                }
            if (u.weapon_projectile >= 0 || !u.weapon_projectiles.empty()) {
                const size_t slot = weapon_slot(u.name, kUnitWeapon, r);
                weapons_[slot] = {d};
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
        const objects::GameObjectTypes& types = mode()->types();
        const bool immobile = ids.empty() ? std::all_of(group_.begin(), group_.end(), [&](ObjectId id) {
            const uint32_t d = b.combat().desc_index(id);
            if (d >= data.units.size() || data.units[d].object_type < 0) return false;
            const auto t = static_cast<uint32_t>(data.units[d].object_type);
            const auto kind = galactic::unit_kind_from_dummy(galactic::galactic_dummy(types, t));
            return kind == galactic::UnitKind::StarBase || kind == galactic::UnitKind::GroundStructure;
        }) : std::all_of(ids.begin(), ids.end(), [&](ObjectId id) { return !(b.movement().view(id).max_speed > 0.0f); });
        const bool untargetable = std::all_of(group_.begin(), group_.end(), [&](ObjectId id) {
            const uint32_t d = b.combat().desc_index(id);
            if (d >= data.units.size()) return false;
            const int32_t t = data.units[d].object_type;
            return data.units[d].immune_to_damage ||
                   (t >= 0 && static_cast<size_t>(t) < types.size() && !types.get(static_cast<uint32_t>(t), objects::tags::Is_Valid_Target));
        });
        const objects::ListTag& behavior = space_ ? objects::tags::SpaceBehavior : objects::tags::LandBehavior;
        const bool galactic = std::all_of(group_.begin(), group_.end(), [&](ObjectId id) {
            const uint32_t d = b.combat().desc_index(id);
            const int32_t t = d < data.units.size() ? data.units[d].object_type : -1;
            return t >= 0 && static_cast<size_t>(t) < types.size() && types.get(static_cast<uint32_t>(t), behavior).empty() &&
                   !types.has_behavior(static_cast<uint32_t>(t), objects::BehaviorSet::Union, objects::beh::Selectable);
        });
        if (unarmed && self_destruct_only) r.classes.push_back("self_destruct");
        if (immobile) r.classes.push_back("immobile");
        if (unarmed) r.classes.push_back("unarmed");
        if (untargetable) r.classes.push_back("untargetable");
        if (galactic) r.classes.push_back("galactic");
        if ((unarmed && self_destruct_only) || immobile) r.skipped = {"moved", "stuck"};
        if (unarmed) r.skipped.insert(r.skipped.end(), {"fired", "damage"});
        if (untargetable) r.skipped.push_back("destroyed");
        if (galactic) r.skipped.push_back("ability");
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

    // The first tick after a spawn, in which an object script can send its ship in from hyperspace, then the frames until
    // every one of `ids` is in.
    void arrive(const std::vector<ObjectId>& ids, SweepResult& r) {
        for (uint32_t f = 0; tick(r) && f < lim_.arrival_frames; ++f)
            if (std::none_of(ids.begin(), ids.end(), [&](ObjectId id) { return battle()->cinematic_arrival(id); })) return;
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
            r.weapons[slot].silence_reason.clear();
            measure_shot(s, d, slot, r, flights);
        }
        for (const tc::DamageEvent& e : b->combat().damage_events())
            if (mine.contains(e.source) && !mine.contains(e.victim)) {
                r.damage += e.after_multipliers;
                measure_damage(e, r);
            }
        ++frame_;
        read_ability_events(r);
        measure_abilities(r);
        hit_mods_.clear();
        for (const TacticalBattle::Unit& u : b->units())  // every unit: a shot also hits the fighters a target launched
            if (alive(u.id)) hit_mods_[u.id] = hit_mods(u.id);
        recharge_.clear();
        for (const ObjectId id : group_) {
            if (!alive(id)) continue;
            if (!finite(position(id))) r.non_finite = true;
            for (const uint32_t hp : data.units[b->combat().desc_index(id)].hardpoints)
                if (single_hardpoint_.contains(hp)) recharge_[{id, static_cast<int32_t>(hp)}] = recharge_bounds(id, hp);
        }
        observe_targeting(r);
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
    // pulse delay inside a burst, Fire_Min_Recharge_Seconds between bursts, at its W and F: the smaller of those before
    // and after the tick, since they can change in it once the shot is off). A unit weapon has no range test
    // at fire time (LOB_SOLVER section 8 item 22) and a random recharge, so neither is measured for it.
    void measure_shot(const tc::ShotEvent& s, uint32_t d, size_t slot, SweepResult& r, const std::map<uint32_t, size_t>& flights) {
        auto& w = r.weapons[slot];
        const tc::CombatSystem& c = battle()->combat();
        const tc::CombatData& data = c.data();
        if (d >= data.units.size() || s.hardpoint < 0 || static_cast<size_t>(s.hardpoint) >= data.hardpoints.size()) return;
        const tc::HardpointDesc* hd = &data.hardpoints[static_cast<size_t>(s.hardpoint)];
        const uint32_t td = c.desc_index(s.target);
        if (const auto f = flights.find(s.serial); f != flights.end() && td < data.units.size()) {
            const tc::ProjectileView p = c.projectile(f->second);
            if (hd->kind == tc::HardpointKind::WeaponSpecial && data.units[d].object_type >= 0 && p.desc < data.projectiles.size() &&
                hd->blast_projectile >= 0 && hd->projectile != hd->blast_projectile &&
                p.desc == static_cast<uint32_t>(hd->blast_projectile) && ability_index_.contains(ta::kBlast)) {
                const float base = hd->projectile_damage > 0.0f ? hd->projectile_damage : data.projectiles[p.desc].damage;
                const auto& types = mode()->types();
                for (const auto field : types.sub_objects(static_cast<uint32_t>(data.units[d].object_type), objects::tags::Abilities)) {
                    const objects::AbilityElement e(types.raw(), field);
                    if (!ascii_iequals(e.tag(), "Blast_Ability")) continue;
                    const float factor = e.float_or("Damage_Multiplier", 1.0f);
                    if (base > 0.0f && factor > 0.0f)
                        ability_stat(r.abilities[ability_index_.at(ta::kBlast)], "DAMAGE_MULTIPLIER", p.damage / base, factor);
                    break;
                }
            }
            const Vec3 from{p.pos.x - p.dir.x * p.travelled, p.pos.y - p.dir.y * p.travelled, p.pos.z - p.dir.z * p.travelled};
            const float step = p.desc < data.projectiles.size() ? data.projectiles[p.desc].max_speed : 0.0f;
            const double limit = tc::fire_range(hd->fire_range, c.modifier_cached(s.shooter, tc::ModList::FireRange)) +
                                 2.0 * data.units[td].radius + step;
            const double dist = dist2d(from, position(s.target));
            if (limit > 0.0) keep(w.range, dist, limit, best_[slot].range, dist / limit);
        }
        if (!single_hardpoint_.contains(static_cast<uint32_t>(s.hardpoint))) return;
        auto bounds = recharge_bounds(s.shooter, static_cast<uint32_t>(s.hardpoint));
        if (const auto before = recharge_.find({s.shooter, s.hardpoint}); before != recharge_.end()) {
            bounds.least = std::min(bounds.least, before->second.least);
            bounds.most = std::max(bounds.most, before->second.most);
        }
        // the recharge runs from the shot at the W and F of that shot: the gap to the next is held against those
        const auto [last, first] = last_shot_.try_emplace(std::make_pair(s.shooter, s.hardpoint));
        const LastShot before = last->second;
        // Only an unrestricted arc can be certified without reconstructing bone poses or lead.
        const bool open = hd->fire_cone_width >= 360.0f && hd->fire_cone_height >= 180.0f && !hd->turret &&
                          hd->kind != tc::HardpointKind::WeaponSpecial && bounds.most > 0 && weapons_.contains(slot);
        last->second = {frame_, bounds, s.target, slot, open};
        if (first) return;
        const double gap = static_cast<double>(frame_ - before.frame);
        keep(w.interval, gap, before.bounds.least, best_[slot].interval, static_cast<double>(before.bounds.least) - gap);
        if (before.continuous && before.target == s.target) {
            keep(w.sustained_interval, gap, before.bounds.most, best_[slot].slow, gap / before.bounds.most);
            last->second.gaps = before.gaps + 1;
        }
    }

    struct RechargeBounds { int32_t least = 0, most = 0; };

    RechargeBounds recharge_bounds(ObjectId id, uint32_t hp) {
        const tc::CombatSystem& c = battle()->combat();
        const tc::HardpointDesc& hd = c.data().hardpoints[hp];
        const std::vector<uint32_t>& hps = c.data().units[c.desc_index(id)].hardpoints;
        const float W = c.weapon_delay_factor(id, static_cast<uint32_t>(std::find(hps.begin(), hps.end(), hp) - hps.begin()));
        const float F = c.fire_rate_of(id);
        SimRng fixed;  // min == max: the formula's draw has one value
        const auto full = [&](float seconds) {
            return tc::hp_full_recharge(seconds, seconds, hd.pulse_count, W, F, c.config().fps, fixed).frames;
        };
        const float scale = !lim_.slow_type.empty() && c.data().units[c.desc_index(id)].name == lim_.slow_type ? lim_.misread_scale : 1.0f;
        RechargeBounds bounds{full(hd.min_recharge * scale), full(hd.max_recharge * scale)};
        if (hd.pulse_count > 1) {
            const int32_t pulse = tc::hp_pulse_recharge(hd.pulse_delay, 1, W, F, c.config().fps).frames;
            bounds = {std::min(bounds.least, pulse), std::max(bounds.most, pulse)};
        }
        return bounds;
    }

    static bool slow(double gap, double recharge) {
        return recharge > 0.0 && gap > 1.5 * recharge + kIntervalFrames;
    }

    // An interruption invalidates the entire gap. A gun stuck forever after the first shot
    // also fails once the wait alone is enough evidence.
    void observe_targeting(SweepResult& r) {
        const auto& c = battle()->combat();
        awaiting_shot_ = false;
        for (auto& [key, last] : last_shot_) {
            if (!last.continuous) continue;
            const auto id = key.first;
            if (!alive(id) || !alive(last.target)) {
                last.continuous = false;
                continue;
            }
            const auto& weapon = weapons_.at(last.slot);
            const auto& hp = c.data().hardpoints[weapon.hp];
            const int32_t slot = c.hardpoint_by_name(id, hp.name);
            if (slot < 0 || battle()->abilities().blast_counter(id) != 0 || (c.flags(id) & tc::kUnitDeployTransition) ||
                c.hardpoint_target(id, static_cast<uint32_t>(slot)) != last.target ||
                silence(id, last.target, weapon) != "no_shot_observed") {
                last.continuous = false;
                continue;
            }
            auto& w = r.weapons[last.slot];
            const double wait = frame_ - last.frame - 1;
            if (slow(wait, last.bounds.most))
                keep(w.sustained_interval, wait, last.bounds.most, best_[last.slot].slow, wait / last.bounds.most);
            // Include a full recharge, not just the short gaps between shots inside a burst.
            if (last.gaps < std::max(1, hp.pulse_count) && !slow(w.sustained_interval.measured, w.sustained_interval.expected))
                awaiting_shot_ = true;
        }
    }

    // What a hit takes from the shooter (cause, damage) and the victim (take, defense).
    struct HitMods {
        float cause = 1.0f, take = 1.0f, damage = 0.0f, defense = 0.0f;
    };
    HitMods hit_mods(ObjectId id) {
        const tc::CombatSystem& c = battle()->combat();
        return {c.mod_multiplier(id, tc::ModKind::CauseDamage), c.mod_multiplier(id, tc::ModKind::TakeDamage),
                c.modifier_cached(id, tc::ModList::Damage), c.modifier_cached(id, tc::ModList::Defense)};
    }

    // A hit of the group's projectile: after_multipliers against the shot's damage times Take_Damage's multipliers of the
    // shooter and the victim (CAUSE_DAMAGE, TAKE_DAMAGE, Get_Damage_Multiplier without the AI and cover terms, which only
    // lower a hit) and the largest diminishing-firepower factor. The hit fell inside the tick, so the multipliers are
    // those before it or those after it (a hit that kills or ends an ability changes them): the most takes the larger
    // product, the least the smaller.
    void measure_damage(const tc::DamageEvent& e, SweepResult& r) {
        if (!e.source_is_projectile || e.kind != tc::kKindNormal || e.projectile_desc < 0) return;
        if (ability_index_.contains(ta::kLuckyShot)) return;  // a lucky hit is x the ability's CAUSE_DAMAGE (#1867's to measure)
        const tc::CombatSystem& c = battle()->combat();
        const auto it = shot_kinds_.find({c.desc_index(e.source), e.projectile_desc});
        if (it == shot_kinds_.end() || !(it->second.most > 0.0f)) return;
        const auto both = [&](ObjectId id) {
            const HitMods now = hit_mods(id);
            const auto before = hit_mods_.find(id);
            return std::array<HitMods, 2>{before == hit_mods_.end() ? now : before->second, now};
        };
        double low = std::numeric_limits<double>::max(), high = 0.0;
        for (const HitMods& s : both(e.source))
            for (const HitMods& v : both(e.victim)) {
                const double scale = static_cast<double>(s.cause) * v.take * tc::damage_multiplier(s.damage, v.defense, 1.0f, 1.0f);
                low = std::min(low, scale);
                high = std::max(high, scale);
            }
        const double most = it->second.most * high * diminishing_peak();
        if (!(most > 0.0)) return;
        for (const size_t slot : it->second.slots) {
            SweepMeasure& w = r.weapons[slot].damage;
            if (keep(w, e.after_multipliers, most, best_[slot].damage, e.after_multipliers / most) && it->second.least > 0.0f)
                w.least = it->second.least * low * c.diminishing_at(kNeverHit);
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
                    if (cd.start_recharge(type, rec->recharge_seconds, r9, fps)) {
                        const int64_t measured = frame_ - tr.off;
                        int32_t frames = cd.maximum[type];
                        // The squadron's first member to run out switches the ability off for the others a tick before
                        // their own end (0x42f460), so they get the recharge of an early end (0x42f320).
                        if (container_of(id) != kNoContainer && cd.start_active(type, rec->expiration_seconds, fps)) {
                            cd.counter[type] = cd.maximum[type] - 1;
                            cd.deactivate_early(type, rec->recharge_seconds, r9, fps);
                            if (std::abs(measured - cd.counter[type]) < std::abs(measured - frames)) frames = cd.counter[type];
                        }
                        keep_frames(a.recharge, measured, frames);
                    }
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

    // Match a passive damage bonus to its own modifier entry, excluding other sources and stacked bonuses.
    // An aura with no recipient in this group has no measurement.
    void measure_auras(SweepResult& r) {
        if (!battle() || !mode()) return;
        const auto& types = mode()->types();
        const auto& c = battle()->combat();
        std::map<uint32_t, size_t> auras;
        for (const auto source : group_) {
            if (!alive(source)) continue;
            const auto t = c.data().units[c.desc_index(source)].object_type;
            if (t < 0) continue;
            for (const auto field : types.sub_objects(static_cast<uint32_t>(t), objects::tags::Abilities)) {
                const objects::AbilityElement e(types.raw(), field);
                if (!ascii_iequals(e.tag(), "Combat_Bonus_Ability")) continue;
                const float bonus = e.float_or("Damage_Bonus_Percentage", 0.0f);
                if (bonus == 0.0f || bonus <= -1.0f) continue;
                const auto crc = name_crc(e.name());
                for (const auto target : group_) {
                    const auto* mods = c.modifiers_of(target);
                    if (!mods) continue;
                    for (const auto& m : mods->entries()) {
                        if (m.source_id != static_cast<int32_t>(source) || m.source_crc != crc ||
                            m.list != static_cast<uint8_t>(tc::ModList::Damage)) continue;
                        auto [it, first] = auras.try_emplace(crc, r.abilities.size());
                        if (first) r.abilities.push_back({std::string(e.name()), true});
                        ability_stat(r.abilities[it->second], "DAMAGE", 1.0 + m.value, 1.0 + bonus);
                    }
                }
            }
        }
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

    // Move every mover a short way: to the first side whose order sends one of them at least half the way off. The movement
    // system can resolve an order to where a member already stands (its slot of the group's goal, or the nearest place a
    // large walker fits), which asks nothing of it. Moved: each member sent off left its spot. Stuck: one still has its
    // move goal but has neither changed place nor turned towards it for SweepLimits::stall_frames (a mover that arrived
    // drops its goal; a slow one keeps changing place; a walker turns in place first, one full turn at most).
    void move(SweepResult& r) {
        const std::vector<ObjectId> ids = movers();
        if (ids.empty()) return;
        const float step = space_ ? 600.0f : 120.0f;
        std::map<ObjectId, Vec3> start;
        struct Progress {
            Vec3 at;             // the last place the mover changed to
            float yaw;           // the last heading it turned to
            float turned = 0.0f;  // degrees turned since it changed place
            uint32_t frame = 0;  // of its last progress
        };
        std::map<ObjectId, Progress> last;
        const std::vector<ObjectId> pace = paced(ids);
        std::vector<Vec3> track;  // the paced movers' centre after each frame while every one still has its goal
        bool tracking = true;
        const mv::MovementSystem& movement = battle()->movement();
        const auto going_to = [&](ObjectId id) { return alive(id) && movement.has_goal_of(id); };
        std::vector<ObjectId> sent;  // the members the order sends off
        static constexpr float kSides[][2] = {{0.0f, 1.0f}, {0.0f, -1.0f}, {1.0f, 0.0f}, {-1.0f, 0.0f}};
        for (const auto& side : kSides) {
            const Vec3 from = centroid(ids);
            const Vec3 goal = place({from.x + side[0] * step, from.y + side[1] * step, from.z});
            track.clear();
            tracking = true;
            for (const ObjectId id : ids) {
                start[id] = position(id);
                last[id] = {start[id], movement.view(id).yaw};
            }
            predict_speed(ids, r);
            battle()->order_move(*mode(), player_, ids, goal.x, goal.y, rng());
            for (const ObjectId id : ids)
                if (going_to(id)) {
                    const mv::V2 to = movement.view(id).goal;
                    if (dist2d({to.x, to.y, 0.0f}, start[id]) >= step / 2.0f) sent.push_back(id);
                }
            if (!sent.empty()) break;
            battle()->order_stop(*mode(), player_, ids);
            if (!tick(r)) return;
        }
        // A capital ship that turns first needs longer than move_frames to leave its spot.
        const auto left_spot = [&](ObjectId id) { return !alive(id) || dist2d(position(id), start[id]) >= std::min(20.0f, step / 10.0f); };
        for (uint32_t f = 1; !sent.empty() && tick(r); ++f) {
            if (f > lim_.move_frames && (f > 4 * lim_.move_frames || std::all_of(sent.begin(), sent.end(), left_spot))) break;
            bool going = false;
            tracking = tracking && std::all_of(ids.begin(), ids.end(), going_to);
            if (tracking) track.push_back(centroid(pace));  // not the arrival step (a group's last frame can snap to its slots)
            predict_speed(ids, r);
            for (const ObjectId id : ids) {
                if (!going_to(id)) continue;
                going = true;
                const Vec3 p = position(id);
                const float yaw = movement.view(id).yaw;
                Progress& at = last[id];
                const float turn = std::fabs(mv::wrap_deg(yaw - at.yaw));
                if (dist2d(p, at.at) > 1.0f) {
                    at = {p, yaw, 0.0f, f};
                } else if (turn > 1.0f && at.turned + turn <= 360.0f) {
                    at = {at.at, yaw, at.turned + turn, f};
                } else if (f - at.frame >= lim_.stall_frames) {
                    r.stuck = true;
                }
            }
            if (!going || r.stuck) break;
        }
        r.moved = sent.empty() ? 0 : 1;
        if (!std::all_of(sent.begin(), sent.end(), left_spot)) r.moved = 0;
        battle()->order_stop(*mode(), player_, ids);
        // Measured on the group's centre, where the members' pushes on each other cancel out, over half a second, which a
        // single push or turn-in-place step does not fill. A group still slowing from its arrival (a space unit leaves hyperspace faster
        // than its top speed) is measured from its first frame at or under it.
        constexpr size_t kWindow = 15;
        size_t settled = 1;
        while (settled < track.size() && dist2d(track[settled], track[settled - 1]) > r.speed.expected * (1.0 + kSpeedOver)) ++settled;
        for (size_t i = settled - 1; i + kWindow < track.size(); ++i)
            r.speed.measured = std::max(r.speed.measured, static_cast<double>(dist2d(track[i + kWindow], track[i])) / kWindow);
        // Require a steady straight cruise after the acceleration allowance. Ignore formations,
        // where keeping station and the slowest member can cap a mover below its own speed.
        if (r.speed.expected <= 0.0) return;
        const auto& c = battle()->combat();
        const auto d0 = c.desc_index(ids.front());
        if (d0 >= c.data().units.size() || std::any_of(ids.begin(), ids.end(), [&](ObjectId id) {
                return !alive(id) || c.desc_index(id) != d0 || container_of(id) != kNoContainer;
            })) return;
        const auto t = c.data().units[d0].object_type;
        if (t < 0) return;
        const auto& types = mode()->types();
        const float accel = types.get(static_cast<uint32_t>(t), objects::tags::OverrideAcceleration);
        const float top = types.get(static_cast<uint32_t>(t), objects::tags::Max_Speed);
        const double ramp = accel > 0.0f ? top / accel : 1.0;
        if (r.speed.expected * (ramp + 3 * kWindow) > step) return;
        for (size_t i = settled; i + 3 * kWindow < track.size(); ++i) {
            if (static_cast<double>(i - settled) < ramp) continue;
            const float a = dist2d(track[i], track[i + kWindow]);
            const float b = dist2d(track[i + kWindow], track[i + 2 * kWindow]);
            const float d = dist2d(track[i + 2 * kWindow], track[i + 3 * kWindow]);
            if (a > 0.0f && std::min({a, b, d}) >= 0.95f * std::max({a, b, d}) &&
                dist2d(track[i], track[i + 3 * kWindow]) >= 0.98f * (a + b + d)) {
                r.speed.least = kCruiseFraction * r.speed.expected;
                break;
            }
        }
    }

    static constexpr uint32_t kNoContainer = 0xFFFFFFFFu;
    // The squadron or team a unit is in.
    uint32_t container_of(ObjectId id) {
        for (const TacticalBattle::Unit& u : battle()->units())
            if (u.id == id) return u.container;
        return kNoContainer;
    }

    // The movers whose speed the data bounds: in space the first member of each squadron. The others fly back to their
    // station as fast as their lag asks, with no upper limit (0x5ca4c0).
    std::vector<ObjectId> paced(const std::vector<ObjectId>& ids) {
        if (!space_) return ids;
        std::set<uint32_t> squadrons;
        std::vector<ObjectId> out;
        for (const ObjectId id : ids)
            if (const uint32_t c = container_of(id); c == kNoContainer || squadrons.insert(c).second) out.push_back(id);
        return out;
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
            if (!lim_.slow_type.empty() && types.name(static_cast<uint32_t>(t)) == lim_.slow_type) raw /= lim_.misread_scale;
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

    struct Weapon {
        uint32_t desc;
        uint32_t hp = std::numeric_limits<uint32_t>::max();

        const tc::HardpointDesc* hardpoint(const tc::CombatData& data) const {
            return hp < data.hardpoints.size() ? &data.hardpoints[hp] : nullptr;
        }
    };

    // Use observations before the kill phase: that phase destroys even functioning hardpoints.
    std::string_view silence(ObjectId id, ObjectId target, const Weapon& weapon) {
        const auto& c = battle()->combat();
        const auto* hp = weapon.hardpoint(c.data());
        const auto& u = c.data().units[weapon.desc];
        const auto& victim = c.data().units[c.desc_index(target)];
        if ((c.flags(target) & tc::kUnitStealthed) && !u.target_stealth_units) return "target_stealthed";
        if ((u.attack_category_restrictions | (hp ? hp->fire_category_restrictions : 0)) & victim.category_mask)
            return "no_target_in_category";
        const bool deployed = (c.flags(id) & tc::kUnitDeploying) != 0;
        const bool enabled = hp ? (deployed ? hp->fire_when_deployed : hp->fire_when_undeployed)
                                : (deployed ? u.fire_weapon_when_deployed : u.fire_weapon_when_undeployed);
        if (!enabled || (c.flags(id) & tc::kUnitWeaponsSuspended)) return "disabled_or_undeployed";
        if (!hp) return "no_shot_observed";
        if (u.energy_capacity > 0.0f && hp->projectile >= 0 && static_cast<size_t>(hp->projectile) < c.data().projectiles.size() &&
            c.energy(id) < c.data().projectiles[static_cast<size_t>(hp->projectile)].energy_per_shot) return "insufficient_energy";
        const auto& abilities = battle()->abilities();
        if (!(abilities.is_active(id, ta::kRocketAttack) ? hp->fire_when_rocket_attack : hp->fire_when_normal_attack))
            return "disabled_or_undeployed";
        const int32_t slot = c.hardpoint_by_name(id, hp->name);
        if (slot < 0) return "hardpoint_missing";
        if (c.hardpoint_destroyed(id, static_cast<uint32_t>(slot))) return "hardpoint_destroyed";
        if (c.hardpoint_disabled(id, static_cast<uint32_t>(slot))) return "disabled_or_undeployed";
        Vec3 from = position(id);
        if (tactical::Vec3 p; c.hardpoint_world(id, slot, p)) from = {p.x, p.y, p.z};
        const Vec3 at = position(target);
        const float distance = dist2d(from, at);
        if (distance < hp->fire_min_range) return "below_min_range";
        if (distance > tc::fire_range(hp->fire_range, c.modifier_cached(id, tc::ModList::FireRange)) + victim.radius)
            return "out_of_range";
        if (!hp->turret && !hp->has_fire_frame && hp->fire_cone_width < 360.0f) {
            const Vec3 f = mode()->primary().facing(mode()->primary().find(id));
            const float x = at.x - from.x, y = at.y - from.y;
            const float angle = mv::heading_deg({x, y}) - mv::heading_deg({f.x, f.y});
            if (std::abs(mv::wrap_deg(angle - hp->fire_yaw_deg)) > hp->fire_cone_width * 0.5f) return "out_of_arc";
        }
        return "no_shot_observed";
    }

    static auto silent(const SweepResult& r) {
        return std::count_if(r.weapons.begin(), r.weapons.end(), [](const SweepWeapon& w) { return w.shots == 0; });
    }
    bool all_fired(const SweepResult& r) const { return silent(r) == 0; }

    // The target group in front of the group, then (while a weapon has not fired: a hardpoint whose fire cone faces
    // another way) behind it, on its left and on its right; a new target group when the last one is dead.
    void attack(uint32_t target, bool target_company, SweepResult& r) {
        static constexpr float kSides[][2] = {{1.0f, 0.0f}, {-1.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, -1.0f}};
        for (size_t phase = 0; phase < std::size(kSides); ++phase) {
            const std::vector<ObjectId> live = living(group_);
            if (live.empty() || (phase > 0 && all_fired(r))) return;
            const Vec3 c = centroid(live);
            const float d = reach();
            const Vec3 at = place({c.x + kSides[phase][0] * d, c.y + kSides[phase][1] * d, c.z});
            std::vector<ObjectId> foes = living(targets_);
            if (foes.empty()) {
                foes = spawn(target, target_company, at, enemy_);
                targets_.insert(targets_.end(), foes.begin(), foes.end());
                arrive(foes, r);
                if (!battle() || !mode()) return;
            } else {
                const Vec3 from = centroid(foes), face{-kSides[phase][0], -kSides[phase][1], 0.0f};
                for (const ObjectId id : foes) {
                    const Vec3 p = position(id);
                    battle()->teleport(*mode(), id, place({at.x + p.x - from.x, at.y + p.y - from.y, at.z}), face);
                }
            }
            if (foes.empty()) return;
            for (const auto& [slot, weapon] : weapons_) {
                auto& w = r.weapons[slot];
                if (w.shots) continue;
                for (const ObjectId id : live)
                    if (alive(id) && battle()->combat().desc_index(id) == weapon.desc && alive(foes.front())) {
                        w.silence_reason = silence(id, foes.front(), weapon);
                        break;
                    }
            }
            battle()->order_attack(*mode(), player_, live, foes.front(), rng());
            if (phase == 0 && !use_abilities(r)) return;
            const uint32_t frames = phase == 0 ? lim_.attack_frames : lim_.attack_frames / 2;
            for (uint32_t f = 1; f <= frames && tick(r); ++f) {
                const bool used = std::all_of(r.abilities.begin(), r.abilities.end(), [](const SweepAbility& a) { return a.used; });
                const bool done = dealt_with(r);
                // an ability unused for 10 s stays unused; one being measured that ends inside the window is waited for
                if (((f >= 30 && done && used) || (f >= 300 && done)) && !ability_due(frames - f) && !awaiting_shot_) return;
                if (living(group_).empty()) return;
                if (living(foes).empty()) break;
            }
        }
    }

    // Whether every weapon fired and the group, when armed, dealt damage.
    bool dealt_with(const SweepResult& r) const { return r.weapons.empty() || (all_fired(r) && r.damage > 0.0); }

    // Retry each missing weapon on a target its exclusions allow. Use a fresh shooter each
    // round so a disabled hardpoint or a previous ability does not poison later attempts.
    void attack_plain(uint32_t type, bool company, SweepResult& r) {
        if (!battle() || !mode()) return;
        const auto& combat = battle()->combat();
        for (const auto& [slot, weapon] : weapons_) {
            if (r.weapons[slot].shots && r.damage > 0.0) continue;
            const auto* initial = weapon.hardpoint(combat.data());
            const auto& u = combat.data().units[weapon.desc];
            const uint64_t excluded = u.attack_category_restrictions | (initial ? initial->fire_category_restrictions : 0);
            const auto target = std::find_if(lim_.plain_targets.begin(), lim_.plain_targets.end(),
                                             [&](const SweepTarget& t) { return !(t.category & excluded); });
            if (target == lim_.plain_targets.end()) continue;
            // A side or nose pass can miss the entire cone of an offset rear gun. On land also
            // try the ground projection of the fire bone's bind-pose axis, starting at the muzzle.
            struct Approach {
                float ahead, left, fraction;
                bool use_modes = false;
                float offset_x = 0, offset_y = 0;
            };
            std::vector<Approach> approaches = {{0, 1, 0.6f}, {0, -1, 0.6f}, {1, 0, 0.9f, true}, {0.96f, 0.28f, 0.95f, true}};
            if (!space_ && initial && !initial->turret && initial->has_fire_frame && initial->fire_cone_width < 360.0f)
                approaches.push_back({initial->fire_x.x, initial->fire_x.y, 0.5f, false, initial->bone_a.x, initial->bone_a.y});
            for (const auto& [ahead, left, fraction, use_modes, offset_x, offset_y] : approaches) {
                // Clear both sides, including squadrons and deployed troops from the previous attempt.
                // Keep the same tick boundary between despawning the old group and spawning the next.
                despawn_sides(*battle(), *mode(), player_, enemy_);
                targets_.clear();
                group_ = spawn(type, company, base(), player_);
                arrive(group_, r);
                if (!battle() || !mode()) return;
                const auto shooter = std::find_if(group_.begin(), group_.end(), [&](ObjectId id) {
                    return alive(id) && combat.desc_index(id) == weapon.desc;
                });
                if (shooter == group_.end()) break;
                const auto* hp = weapon.hardpoint(combat.data());
                const float min = hp ? std::max(0.0f, hp->fire_min_range) : 0.0f;
                const float max = hp ? tc::fire_range(hp->fire_range, combat.modifier_cached(*shooter, tc::ModList::FireRange)) : reach();
                if (max < min || !std::isfinite(max)) {
                    if (!r.weapons[slot].shots) r.weapons[slot].silence_reason = "invalid_range";
                    break;
                }
                const float distance = min + (max - min) * fraction;
                const Vec3 c = position(*shooter), f = mode()->primary().facing(mode()->primary().find(*shooter));
                const Vec3 origin{c.x + (f.x * offset_x - f.y * offset_y), c.y + (f.y * offset_x + f.x * offset_y), c.z};
                const Vec3 at{origin.x + (f.x * ahead - f.y * left) * distance, origin.y + (f.y * ahead + f.x * left) * distance, c.z};
                const double damage = r.damage;
                const auto unfired = silent(r);
                targets_ = spawn(target->type, target->company, place(at), enemy_);
                arrive(targets_, r);
                if (!battle() || !mode()) return;
                const auto foe = std::find_if(targets_.begin(), targets_.end(), [&](ObjectId id) {
                    return alive(id) && combat.data().units[combat.desc_index(id)].category_mask == target->category;
                });
                if (foe != targets_.end() && alive(*shooter) && !dealt_with(r)) {
                    battle()->order_attack(*mode(), player_, group_, *foe, rng());
                    if (use_modes && !use_abilities(r, true)) return;
                    for (uint32_t n = 0; n < lim_.attack_frames && alive(*shooter) && alive(*foe); ++n) {
                        if (r.weapons[slot].shots && r.damage > 0.0) break;
                        if (!r.weapons[slot].shots) r.weapons[slot].silence_reason = silence(*shooter, *foe, weapon);
                        if (!tick(r)) return;
                    }
                }
                if (r.damage > damage || silent(r) < unfired) r.plain_target = std::string(mode()->types().name(target->type));
                if (dealt_with(r)) return;
                if (r.weapons[slot].shots && r.damage > 0.0) break;
            }
        }
    }

    std::vector<ObjectId> living(const std::vector<ObjectId>& ids) {
        std::vector<ObjectId> out;
        for (const ObjectId id : ids)
            if (alive(id)) out.push_back(id);
        return out;
    }

    // Takes the objects out of the battle without effects.
    void remove(const std::vector<ObjectId>& ids) {
        for (const ObjectId id : ids)
            if (const objects::ObjectHandle h = mode()->primary().find(id); h && mode()->primary().alive(h))
                battle()->script_despawn(*mode(), h);
    }

    // Whether a member takes no damage for now: an ability that is on gives it TAKE_DAMAGE x0 (0x3a9e30 scales every hit).
    bool group_immune() {
        return std::any_of(group_.begin(), group_.end(), [&](ObjectId id) {
            return alive(id) && !(battle()->combat().mod_multiplier(id, tc::ModKind::TakeDamage) > 0.0f);
        });
    }

    // Give measure_abilities a separate tick for each multiplier change. A previous ability may have
    // killed a member or target, so refresh both before the next command.
    bool use_abilities(SweepResult& r, bool gates_only = false) {
        bool first = true;
        for (const auto& [type, index] : ability_index_) {
            if (gates_only && type != ta::kDeploy && type != ta::kRocketAttack && type != ta::kBlast) continue;
            if (!first && !tick(r)) return false;
            first = false;
            const auto live = living(group_);
            if (live.empty()) return false;
            commands::EventData on(commands::EventType::SetUnitAbilityMode);
            on.set("ability", type).set("on", 1).set_ids("units", std::vector<uint32_t>(live.begin(), live.end()));
            commands::RejectReason why = battle()->handle_command(*mode(), player_, on, rng());
            if (why != commands::RejectReason::None) {
                const auto foes = living(targets_);
                commands::record_rejection(on, why);
                const commands::EventData at =
                    commands::ev::ability(std::vector<uint32_t>(live.begin(), live.end()), type,
                                          foes.empty() ? commands::kNoObject : static_cast<uint32_t>(foes.front()));
                why = battle()->handle_command(*mode(), player_, at, rng());
                if (why != commands::RejectReason::None) commands::record_rejection(at, why);
            }
            if (why == commands::RejectReason::None) r.abilities[index].used = true;
            else r.abilities[index].reject_reason = commands::reject_reason_name(why);
            read_ability_events(r);
        }
        return true;
    }

    void kill(SweepResult& r) {
        if (!battle() || !mode()) return;
        const auto hit = [&](const std::vector<ObjectId>& ids) {
            for (const ObjectId id : ids)
                if (alive(id)) battle()->script_damage(*mode(), id, 1.0e9f, false);
        };
        hit(targets_);
        // use_abilities switched the members' abilities on: an invulnerable one is hit once its ability has run out
        for (uint32_t f = 0; f < lim_.immune_frames && group_immune(); ++f)
            if (!tick(r) || !battle() || !mode()) return;
        hit(group_);
        for (uint32_t f = 0; f < lim_.kill_frames && tick(r); ++f) {}
        if (!battle() || !mode()) return;
        // A member with Redirect_Damage_To_Teammates passed that hit on while it had teammates: it is hit once more.
        std::vector<ObjectId> passed_on = living(group_);
        std::erase_if(passed_on, [&](ObjectId id) {
            const uint32_t d = battle()->combat().desc_index(id);
            const auto& units = battle()->combat().data().units;
            return d >= units.size() || !units[d].redirect_damage_to_teammates;
        });
        if (!passed_on.empty()) {
            hit(passed_on);
            for (uint32_t f = 0; f < lim_.kill_frames && tick(r); ++f) {}
            if (!battle() || !mode()) return;
        }
        for (const ObjectId id : group_)
            if (alive(id)) ++r.survivors;
        remove(group_);  // a member that did not die leaves without effects: the next group starts clean
        remove(targets_);
        host_.tick_once();
    }

    void judge(SweepResult& r) {
        if (r.fielded == 0) r.failed.push_back("created");
        if (r.moved == 0 && !skipped(r, "moved")) r.failed.push_back("moved");
        if (r.stuck && !skipped(r, "stuck")) r.failed.push_back("stuck");
        if (r.moved == 1 && !skipped(r, "moved") && r.speed.expected >= 0.0 &&
            (r.speed.measured > r.speed.expected * (1.0 + kSpeedOver) || r.speed.measured < r.speed.least))
            r.failed.push_back("speed");
        for (SweepWeapon& w : r.weapons)
            if (w.shots == 0) {
                if (w.silence_reason.empty()) w.silence_reason = "no_live_target";
                r.failed.push_back("fired:" + w.type + "/" + w.weapon);
            }
        for (const SweepWeapon& w : r.weapons) {
            const std::string name = w.type + "/" + w.weapon;
            if (w.damage.measured >= 0.0 &&
                (w.damage.measured > w.damage.expected * (1.0 + kDamageOver) || w.damage.measured < w.damage.least * kDamageUnder))
                r.failed.push_back("shot_damage:" + name);
            if ((w.interval.measured >= 0.0 && w.interval.measured < w.interval.expected - kIntervalFrames) ||
                slow(w.sustained_interval.measured, w.sustained_interval.expected))
                r.failed.push_back("fire_rate:" + name);
            if (w.range.measured >= 0.0 && w.range.measured > w.range.expected * (1.0 + kRangeOver)) r.failed.push_back("range:" + name);
        }
        if (r.fielded && !r.weapons.empty() && r.damage <= 0.0) r.failed.push_back("damage");
        if (r.fielded && r.survivors && !skipped(r, "destroyed")) r.failed.push_back("destroyed");
        if (r.non_finite) r.failed.push_back("finite");
        if (r.lua_errors) r.failed.push_back("lua");
        for (SweepAbility& a : r.abilities) {
            if (a.used) a.reject_reason.clear();
            else if (!skipped(r, "ability")) r.failed.push_back("ability:" + a.ability);
        }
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
    std::map<size_t, Weapon> weapons_;
    std::map<uint8_t, size_t> ability_index_;
    struct ShotKind {
        float most = 0.0f, least = 0.0f;  // the damage before multipliers (least 0: no least)
        std::vector<size_t> slots;  // the weapons that fire it
    };
    std::map<std::pair<uint32_t, int32_t>, ShotKind> shot_kinds_;  // (member desc, ProjectileDesc index)
    std::set<uint32_t> single_hardpoint_;                          // HardpointDescs no member type lists twice
    struct LastShot {
        uint32_t frame = 0;
        RechargeBounds bounds;
        ObjectId target = objects::kNoObjectId;
        size_t slot = 0;
        bool continuous = false;
        int32_t gaps = 0;
    };
    bool awaiting_shot_ = false;
    std::map<std::pair<ObjectId, int32_t>, LastShot> last_shot_;  // (shooter, HardpointDesc) -> its last shot
    struct Best {
        double damage = 0.0, interval = 0.0, slow = 0.0, range = 0.0;
    };
    std::map<size_t, Best> best_;  // per weapon slot: the ratio of the sample each SweepMeasure keeps
    uint32_t frame_ = 0;           // ticks since the group spawned
    using Multipliers = std::array<float, tc::kModKindCount>;
    std::map<ObjectId, HitMods> hit_mods_;   // every live unit's after the last tick
    std::map<std::pair<ObjectId, int32_t>, RechargeBounds> recharge_;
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
    if (despawn_sides(*b, *mode, player, enemy)) host.tick_once();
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

bool sweep_end_battle(SimHost& host, CampaignBattles& battles, int32_t winner) {
    TacticalBattle* b = battles.battle();
    if (!b) return false;
    if (!b->reward_victory(winner, true)) return false;
    for (uint32_t f = 0; f < 60 && battles.battle(); ++f) host.tick_once();
    return !battles.battle();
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
