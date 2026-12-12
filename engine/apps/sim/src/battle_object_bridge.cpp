// the battle lifecycle hooks of a Lua ObjectBridge (battle_object_bridge.hpp).
#include "alamo/sim/battle_object_bridge.hpp"

#include <memory>
#include <string_view>
#include <utility>

#include "alamo/sim/game_modes.hpp"
#include "alamo/sim/tactical_battle.hpp"

#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/lua/object_bridge.hpp"
#endif

namespace alamo::sim {

#ifdef ALAMO_SIM_HAVE_STORY
void make_object_bridge(TacticalBattle& battle, std::function<TacticalMode*()> mode, lua::ObjectBridge& out,
                        std::function<bool()> allowed) {
    TacticalBattle* bt = &battle;
    battle.bind_script_abilities(out);  // ref3 t06
    // The mode the call may act on: null when refused (no mode yet, or the gate says no).
    auto ctx = std::make_shared<std::pair<std::function<TacticalMode*()>, std::function<bool()>>>(std::move(mode), std::move(allowed));
    auto mode_for = [ctx]() -> TacticalMode* {
        if (ctx->second && !ctx->second()) return nullptr;
        return ctx->first ? ctx->first() : nullptr;
    };
    out.battle_lifecycle = true;
    // #825: the one spawn hook. Unit / Company / Effect behind the lifecycle gate; Script (Spawn_Special_Weapon, Build's
    // under-construction object) only needs the mode (the AI lane refuses it in BattleAi::wrap_lane_hooks).
    out.spawn = [bt, ctx, mode_for](const objects::SpawnParams& p, lua::ScriptSpawn kind) {
        if (kind == lua::ScriptSpawn::Script) {
            TacticalMode* tm = ctx->first ? ctx->first() : nullptr;
            return tm ? bt->script_spawn_effect(*tm, p) : objects::ObjectHandle{};
        }
        TacticalMode* tm = mode_for();
        if (!tm) return objects::ObjectHandle{};
        switch (kind) {
            case lua::ScriptSpawn::Unit: return bt->script_spawn(*tm, p);
            case lua::ScriptSpawn::PlacedUnit: return bt->script_spawn(*tm, p, true);
            case lua::ScriptSpawn::Company: return bt->script_spawn_company(*tm, p);
            default: return bt->script_spawn_effect(*tm, p);
        }
    };
    // A combat unit through combat; any other live object of the mode (a prop with health) by the battle's store damage.
    out.take_damage = [bt, mode_for](objects::ObjectHandle u, float amount, bool cannot_die) {
        TacticalMode* tm = mode_for();
        if (!tm || !tm->primary().alive(u)) return false;
        return bt->script_damage(*tm, tm->primary().id(u), amount, cannot_die) || bt->script_object_damage(*tm, u, amount, cannot_die);
    };
    out.take_hardpoint_damage = [bt, mode_for](objects::ObjectHandle u, float amount, bool cannot_die, std::string_view hp) {  // r1b t01
        TacticalMode* tm = mode_for();
        return tm && tm->primary().alive(u) && bt->script_hardpoint_damage(*tm, tm->primary().id(u), amount, cannot_die, hp);
    };
    // OI host (L1/S4 wave 1 integrator ask 2): store + TreeSet::set_owner + the battle systems, for every tactical VM.
    out.change_owner = [bt, mode_for](objects::ObjectHandle o, int32_t owner) {
        TacticalMode* tm = mode_for();
        return tm && bt->script_change_owner(*tm, o, owner);
    };
    out.destroy_object = [bt, mode_for](objects::ObjectHandle o) {
        TacticalMode* tm = mode_for();
        return tm && bt->script_despawn(*tm, o);
    };
}

void TacticalBattle::bind_script_abilities(lua::ObjectBridge& out) {
    out.abilities = &*abilities_;
    TacticalBattle* bt = this;
    out.ability_frame = [bt] { return bt->frame(); };
}
#else
void make_object_bridge(TacticalBattle&, std::function<TacticalMode*()>, lua::ObjectBridge&, std::function<bool()>) {}
void TacticalBattle::bind_script_abilities(lua::ObjectBridge&) {}
#endif

}  // namespace alamo::sim
