// #812: fill_snapshot, the one fill of a SimSnapshot (the order is in snapshot_fill.hpp).
#include "alamo/render/snapshot_fill.hpp"

#ifdef ALAMO_SIM_HAVE_BATTLES
#include "alamo/render/ability_fx.hpp"
#include "alamo/sim/battle_read_view.hpp"

namespace alamo::render {

bool fill_snapshot(const sim::SimHost& host, const sim::BattleReadView* battle, const SnapshotFill& in, SimSnapshot& out,
                   const ParallelFor& pf) {
    if (!capture_snapshot(host, *in.table, out, pf, in.options)) return false;
    if (battle) {
        const sim::BattleReadView& b = *battle;
        apply_battle_state(b, out, in.table, in.beam_styles, pf);
        apply_battle_projectiles(b, out, *in.table);
        apply_battle_zaps(b, out, in.prev, in.beam_styles);
        apply_battle_jamming(b, in.local_player, out, in.table);
        append_snapshot_effects(out, in.host_effects);
        apply_contained(out, [&b](const SnapshotObject& o) { return b.contained_by(o.id) != objects::kNoObjectId; });
        if (in.script_hidden)
            apply_script_hidden(out, [&in](const SnapshotObject& o) { return in.script_hidden(o.id); });
        else
            apply_script_hidden(out, nullptr);
        if (in.draw_fog) apply_battle_fog(b, in.local_player, out);
        if (in.fog_reinforce) apply_battle_fog_reinforce(b, in.local_player, out);
        append_snapshot_effects(out, in.lua_effects);
    }
    add_snapshot_corpses(out, *in.table, in.corpses);
    set_snapshot_muzzles(out, in.muzzles);
    set_snapshot_foot_plants(out, in.foot_plants);
    if (battle && in.ability_fx) apply_battle_ability_fx(*battle, *in.ability_fx, in.status_bones, in.types, out, in.table);
    if (battle && in.target_poses) apply_battle_target_poses(*battle, *in.target_poses, out);
    set_snapshot_ability_events(out, in.prev);
    return true;
}

}  // namespace alamo::render
#endif
