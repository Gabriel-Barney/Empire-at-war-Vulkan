// alamo_render - #812 (architecture roadmap #794, phase A2): filling a SimSnapshot from a finished tick is one call,
// fill_snapshot, with the order of its readers inside it. The battle is read through the battle read view
// (alamo/sim/battle_read_view.hpp): LiveBattleReadView in the game, StubBattleView in tests.
//
//   fill_snapshot
//     capture_snapshot                 the top tactical mode's store (false: no tactical mode, nothing else runs)
//     battle (view given)
//       apply_battle_state             attached effects, ability bits / stealth, shields, engine glow, R4 ability
//                                      particles, combat hardpoints + this tick's events, attitude, apply_battle_beams
//       apply_battle_projectiles
//       apply_battle_zaps              after the projectiles (gone projectiles against `prev`)
//       apply_battle_jamming           after the state (its effects join the state's)
//       host effects                   appended (the game's lobbing charge-ups)
//       apply_contained, apply_script_hidden
//       apply_battle_fog               when draw_fog; apply_battle_fog_reinforce after it, when fog_reinforce
//       Lua effects                    appended
//     corpses, muzzles, foot plants    after the Lua effects (an effect on a detached corpse is dropped, as before)
//     ability visuals                  battle only; after the corpses (a one-shot on a unit the ability killed stays on
//                                      its corpse)
//     set_snapshot_ability_events      last: the changes of the finished ability bits / stealth meshes against `prev`
//
// The readers take the view's const queries only. Combat and ability state are reached through the view's two narrow
// pointers (combat_system(), ability_system()): the readers query them per object, per projectile and per special, which
// the view does not copy into values. A view whose pointers are null (a hand-built one) fills everything else.
#pragma once
#ifdef ALAMO_SIM_HAVE_BATTLES
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

#include "alamo/core/parallel.hpp"
#include "alamo/render/sim_snapshot.hpp"

namespace alamo::sim {
class BattleReadView;
class SimHost;
}  // namespace alamo::sim
namespace alamo::objects {
class GameObjectTypes;
}

namespace alamo::render {

class AbilityFxTracker;  // ability_fx.hpp
struct TargetPoseConstants;  // ability_fx.hpp
class BeamStyleTable;    // sim_beams.hpp

// What a fill reads besides the host and the battle. Plain data and host predicates; nothing here is written except
// `ability_fx` (the presentation tracker of ability one-shots).
struct SnapshotFill {
    const SnapshotTypeTable* table = nullptr;  // required: built for the host's types
    SnapshotOptions options{};
    const BeamStyleTable* beam_styles = nullptr;  // null: the GameConstants-only beam defaults
    const SimSnapshot* prev = nullptr;            // the previously published snapshot of this mode (zaps, ability events)
    int32_t local_player = -1;                    // fog, jamming allies, radar stealth filter
    bool draw_fog = true;                         // apply_battle_fog (the attract demo draws none)
    bool fog_reinforce = false;                   // apply_battle_fog_reinforce (a space reinforcement is being placed)
    std::function<bool(objects::ObjectId)> script_hidden;  // Lua Hide(true); null: none hidden
    std::span<const SnapshotEffect> host_effects;          // the host's own attached effects (lobbing charge-ups)
    std::span<const SnapshotEffect> lua_effects;           // snapshot_lua_effects of this battle's requests
    std::span<const SnapshotCorpse> corpses;               // snapshot_corpses (detached corpses)
    std::span<const SnapshotMuzzle> muzzles;               // snapshot_muzzles
    std::span<const SnapshotFootPlant> foot_plants;        // snapshot_foot_plants
    AbilityFxTracker* ability_fx = nullptr;                // null: no ability visuals
    std::string_view status_bones;                         // Object_Visual_Status_Particle_Attach_Bone_Names
    const TargetPoseConstants* target_poses = nullptr;     // #734 Earthquake / Telekinesis target poses; null: none
    const objects::GameObjectTypes* types = nullptr;       // Particle_Lifetime_Frames, penetration particles
};

// Fills `out` from the host's top tactical mode and, with `battle`, from the battle (the order above). False, with
// `out` emptied as capture_snapshot leaves it, when the host has no tactical mode. Const reads between ticks only.
bool fill_snapshot(const sim::SimHost& host, const sim::BattleReadView* battle, const SnapshotFill& in, SimSnapshot& out,
                   const ParallelFor& pf = serial_for);

}  // namespace alamo::render
#endif
