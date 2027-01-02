// #1858: one step of alamo_headless --sweep KIND --sweep-scripts (battle_script_sweep.hpp).
#include "alamo/sim/battle_script_sweep.hpp"

#include <algorithm>
#include <exception>
#include <map>

#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/battle_sweep.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/object_scripts.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "tactical_battle_common.hpp"

namespace alamo::sim {

namespace {

void field(SimHost& host, CampaignBattles& battles, uint32_t type, bool company, uint32_t frames, uint8_t player,
           uint8_t enemy, const SweepTarget& opponent, ScriptSweepResult& r) {
    TacticalBattle& b = *battles.battle();
    TacticalMode& mode = *host.tactical();
    float mn[2], mx[2];
    Vec3 at{};
    if (LiveBattleReadView(b).map().playable_box(mn, mx)) at = {(mn[0] + mx[0]) / 2.0f, (mn[1] + mx[1]) / 2.0f, 0.0f};
    if (!b.is_space_battle()) at.z = b.ground_height(at.x, at.y);
    objects::SpawnParams p;
    p.type = type;
    p.owner = player;
    p.position = at;
    p.facing = {1.0f, 0.0f, 0.0f};
    const size_t first = b.units().size();
    const objects::ObjectHandle h = company ? b.script_spawn_company(mode, p) : b.script_spawn(mode, p, true);
    std::vector<objects::ObjectId> group;
    for (size_t i = first; i < b.units().size(); ++i) group.push_back(b.units()[i].id);
    r.created = static_cast<bool>(h);
    r.attached = h && host.object_scripts()->has_script(mode.primary(), h);
    if (!h) return;
    // Combat can kill the subject before our lethal hit. Probe immediately after that
    // tick, before the next object-script service releases its VM.
    const auto observe_death = [&] {
        if (r.killed) return;
        r.killed = group.empty() ? !mode.primary().alive(h) || mode.primary().dying(h)
                                 : std::none_of(group.begin(), group.end(), [&](auto id) { return b.combat().alive(id); });
        if (r.killed) r.on_death = host.object_scripts()->sweep_death(mode.primary(), h);
    };
    const auto advance = [&] {
        for (uint32_t f = 0; f < frames; ++f) {
            host.tick_once();
            if (battles.battle() != &b || host.tactical() != &mode) return false;
            observe_death();
        }
        return true;
    };
    if (!advance() || r.killed) return;
    if (opponent.type != objects::kNone) {
        p.type = opponent.type;
        p.owner = enemy;
        p.position.x += b.is_space_battle() ? 300.0f : 60.0f;
        if (!b.is_space_battle()) p.position.z = b.ground_height(p.position.x, p.position.y);
        p.facing = {-1.0f, 0.0f, 0.0f};
        const size_t before = b.units().size();
        if (opponent.company) b.script_spawn_company(mode, p);
        else b.script_spawn(mode, p, true);
        if (!group.empty() && b.units().size() > before) {
            const auto target = b.units()[before].id;
            b.order_attack(mode, player, group, target, host.random().synced());
            r.combat = true;
        }
    }
    if (group.empty()) r.damaged = b.script_object_damage(mode, h, 1.0f, true);
    for (const auto id : group)
        if (b.combat().alive(id)) r.damaged |= b.script_damage(mode, id, 1.0f, true);
    if (!advance()) return;
    for (const auto id : group)
        if (b.combat().alive(id)) b.script_damage(mode, id, 1.0e9f, false);
    if (group.empty() && !r.killed) b.script_object_damage(mode, h, 1.0e9f, false);
    observe_death();
    if (advance() && mode.primary().alive(h)) b.script_despawn(mode, h);
}

}  // namespace

ScriptSweepResult sweep_script(SimHost& host, CampaignBattles& battles, uint32_t type, bool company, uint32_t frames,
                               const SweepTarget& opponent, std::span<const uint32_t> markers, uint8_t player, uint8_t enemy) {
    ScriptSweepResult r;
    const ObjectScriptHost* scripts = host.object_scripts();
    if (!battles.battle() || !host.tactical() || !scripts) {
        r.error = "no running battle with object scripts";
        r.failed.push_back("exception");
        return r;
    }
    const std::map<std::string, uint64_t> before = scripts->error_counts();
    try {
        auto* battle = battles.battle();
        auto* mode = host.tactical();
        std::vector<objects::ObjectHandle> placed;
        for (const auto type_index : markers) {
            objects::SpawnParams p;
            p.type = type_index;
            p.owner = player;
            p.position.x = static_cast<float>(placed.size()) * 40.0f;
            if (!battle->is_space_battle()) p.position.z = battle->ground_height(p.position.x, p.position.y);
            if (auto h = battle->script_spawn(*mode, p, true)) placed.push_back(h);
        }
        field(host, battles, type, company, frames, player, enemy, opponent, r);
        if (battles.battle() == battle && host.tactical() == mode)
            for (const auto h : placed) battle->script_despawn(*mode, h);
        sweep_clear_sides(host, battles, player, enemy);
        host.tick_once();  // the removed object's script is released at this service
    } catch (const std::exception& e) {
        r.error = e.what();
    } catch (...) {
        r.error = "unknown exception";
    }
    for (const auto& [text, n] : scripts->error_counts()) {
        const auto it = before.find(text);
        if (n > (it == before.end() ? 0 : it->second)) r.errors.push_back(text);
    }
    if (!r.created) r.failed.push_back("created");
    if (!r.errors.empty()) r.failed.push_back("lua");
    if (!r.error.empty()) r.failed.push_back("exception");
    return r;
}

}  // namespace alamo::sim
