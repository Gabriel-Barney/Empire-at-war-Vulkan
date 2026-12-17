// #1858: one step of alamo_headless --sweep KIND --sweep-scripts (battle_script_sweep.hpp).
#include "alamo/sim/battle_script_sweep.hpp"

#include <exception>
#include <map>

#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/battle_sweep.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/object_scripts.hpp"
#include "alamo/sim/sim_host.hpp"
#include "tactical_battle_common.hpp"

namespace alamo::sim {

namespace {

void field(SimHost& host, CampaignBattles& battles, uint32_t type, bool company, uint32_t frames, uint8_t player,
           ScriptSweepResult& r) {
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
    const objects::ObjectHandle h = company ? b.script_spawn_company(mode, p) : b.script_spawn(mode, p, true);
    r.created = static_cast<bool>(h);
    r.attached = h && host.object_scripts()->has_script(mode.primary(), h);
    for (uint32_t f = 0; f < frames && battles.battle() && host.tactical(); ++f) host.tick_once();
    if (h && battles.battle() && host.tactical() && host.tactical()->primary().alive(h)) battles.battle()->script_despawn(*host.tactical(), h);
}

}  // namespace

ScriptSweepResult sweep_script(SimHost& host, CampaignBattles& battles, uint32_t type, bool company, uint32_t frames,
                               uint8_t player, uint8_t enemy) {
    ScriptSweepResult r;
    const ObjectScriptHost* scripts = host.object_scripts();
    if (!battles.battle() || !host.tactical() || !scripts) {
        r.error = "no running battle with object scripts";
        r.failed.push_back("exception");
        return r;
    }
    const std::map<std::string, uint64_t> before = scripts->error_counts();
    try {
        field(host, battles, type, company, frames, player, r);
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
