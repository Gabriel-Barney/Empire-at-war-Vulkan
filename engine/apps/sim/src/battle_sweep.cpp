// #1668: one step of alamo_headless --sweep (battle_sweep.hpp).
#include "alamo/sim/battle_sweep.hpp"

#include <algorithm>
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
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/object_scripts.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/tactical/abilities/ability_host.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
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
                if (hp < data.hardpoints.size() && data.hardpoints[hp].projectile >= 0)
                    weapon_slot(u.name, data.hardpoints[hp].name, r);
            if (u.weapon_projectile >= 0 || !u.weapon_projectiles.empty()) weapon_slot(u.name, kUnitWeapon, r);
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
        for (const tc::ShotEvent& s : b->combat().shot_events()) {
            if (!mine.contains(s.shooter)) continue;
            const uint32_t d = b->combat().desc_index(s.shooter);
            const std::string_view type = d < data.units.size() ? std::string_view(data.units[d].name) : std::string_view("<none>");
            const std::string_view weapon = s.hardpoint >= 0 && static_cast<size_t>(s.hardpoint) < data.hardpoints.size()
                                                ? std::string_view(data.hardpoints[static_cast<size_t>(s.hardpoint)].name)
                                                : kUnitWeapon;
            ++r.weapons[weapon_slot(type, weapon, r)].shots;
        }
        for (const tc::DamageEvent& e : b->combat().damage_events())
            if (mine.contains(e.source) && !mine.contains(e.victim)) r.damage += e.after_multipliers;
        read_ability_events(r);
        for (const ObjectId id : group_)
            if (alive(id) && !finite(position(id))) r.non_finite = true;
        return true;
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
        for (const ObjectId id : ids) {
            start[id] = position(id);
            last[id] = {start[id], 0};
        }
        battle()->order_move(*mode(), player_, ids, goal.x, goal.y, rng());
        for (uint32_t f = 1; f <= lim_.move_frames && tick(r); ++f) {
            bool going = false;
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
                if ((f >= 30 && done && used) || (f >= 300 && done)) return;  // an ability unused for 10 s stays unused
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
        for (const SweepWeapon& w : r.weapons)
            if (w.shots == 0) r.failed.push_back("fired:" + w.type + "/" + w.weapon);
        if (r.fielded && !r.weapons.empty() && r.damage <= 0.0) r.failed.push_back("damage");
        if (r.fielded && r.survivors && !skipped(r, "destroyed")) r.failed.push_back("destroyed");
        if (r.non_finite) r.failed.push_back("finite");
        if (r.lua_errors) r.failed.push_back("lua");
        for (const SweepAbility& a : r.abilities)
            if (!a.used) r.failed.push_back("ability:" + a.ability);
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
};

}  // namespace

namespace {

// Removes every live unit of the two sides: the map's own before the first group, and after each group whatever it left
// behind (spawned squadrons, deployed troopers, destruction survivors), so the next group meets an empty field.
bool clear_sides(SimHost& host, CampaignBattles& battles, uint8_t player, uint8_t enemy) {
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

}  // namespace

bool sweep_prepare_battle(SimHost& host, CampaignBattles& battles, uint8_t player, uint8_t enemy, uint32_t warmup_frames) {
    TacticalBattle* b = battles.battle();
    if (!b || !host.tactical()) return false;
    b->reward_enable_victory(true, 0);
    clear_sides(host, battles, player, enemy);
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
    else clear_sides(host, battles, player, enemy);
    return r;
}

}  // namespace alamo::sim
