#include "alamo/sim/battle_ai.hpp"

#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
#include <algorithm>
#include <utility>

#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/game_modes.hpp"
#include "alamo/sim/sim_host.hpp"

namespace alamo::sim {

void LaneHostWrites::bind_movement(lua::ScriptHooks& k, Store store) {
    const auto unit = [store](Handle h) {
        const auto& st = store();
        const auto id = st.exists(h) ? st.id(h) : objects::kNoObjectId;
        const Handle found = st.find(id);
        return Write{.owner = st.exists(found) ? st.owner(found) : -1, .ids = {id}};
    };
    bind(HostOp::Teleport, k.teleport, [unit](auto queue, Handle h, Vec3 p, Vec3 facing) {
        auto w = unit(h);
        w.p = p;
        w.q = facing;
        queue(std::move(w));
    }, [](auto& live, const Write& w, Handle h, const auto&) { live(h, w.p, w.q); });
    bind(HostOp::FirstLock, k.movement_first_lock, [unit](auto queue, Handle h) { queue(unit(h)); },
         [](auto& live, const Write&, Handle h, const auto&) { live(h); });
    bind(HostOp::FaceImmediate, k.face_immediate, [unit](auto queue, Handle h, Vec3 facing) {
        auto w = unit(h);
        w.p = facing;
        queue(std::move(w));
    }, [](auto& live, const Write& w, Handle h, const auto&) { live(h, w.p); });
}

void LaneHostWrites::bind_strikes(lua::ScriptHooks& k) {
    bomb_avail_.set_rule(std::move(k.bombing_run_available));
    bombard_avail_.set_rule(std::move(k.bombardment_available));
    k.bombing_run_available = [this](int32_t p) { return bomb_avail_.get(thinking_(), p) != 0; };
    k.bombardment_available = [this](int32_t p) { return bombard_avail_.get(thinking_(), p) != 0; };
    bind(HostOp::Bombard, k.orbital_bombardment, [this](auto queue, int32_t player, Vec3 p) {
        queue({.owner = player, .p = p});
        return bombard_avail_.get(true, player) != 0;
    }, [](auto& live, const lua::LaneWrite& w, objects::ObjectHandle, const objects::ObjectStore&) {
        live(w.owner, w.p);
    });
    bind(HostOp::BombingRun, k.bombing_run, [this](auto queue, int32_t player, Vec3 p) {
        queue({.owner = player, .p = p});
        return bomb_avail_.get(true, player) != 0;
    }, [](auto& live, const lua::LaneWrite& w, objects::ObjectHandle, const objects::ObjectStore&) {
        live(w.owner, w.p);
    });
    const auto toggle = [](auto queue, int32_t player, bool on) { queue({.on = on, .owner = player}); };
    const auto apply_toggle = [](auto& live, const Write& w, Handle, const auto&) { live(w.owner, w.on != 0); };
    bind(HostOp::BombingDisabled, k.set_bombing_run_disabled, toggle, apply_toggle);
    bind(HostOp::BombardDisabled, k.set_bombardment_disabled, toggle, apply_toggle);
    bind(HostOp::RemoveBombard, k.remove_bombardment, toggle, apply_toggle);
}

void LaneHostWrites::capture_strikes(const std::vector<int32_t>& players) {
    bomb_avail_.capture(players);
    bombard_avail_.capture(players);
}

void LaneHostWrites::bind_environment(lua::ScriptHooks& k) {
    bind(HostOp::ForceWeather, k.force_weather, [](auto queue) {
        queue({});
        return true;
    }, [](auto& live, const lua::LaneWrite&, objects::ObjectHandle, const objects::ObjectStore&) {
        live();
    });
    bind(HostOp::SetEnvironment, k.set_new_environment, [](auto queue, int32_t index) {
        queue({.value = index});
    }, [](auto& live, const lua::LaneWrite& w, objects::ObjectHandle, const objects::ObjectStore&) {
        live(w.value);
    });
    bind(HostOp::SetCinematicEnvironment, k.set_cinematic_environment, [](auto queue, bool on) {
        queue({.on = on, .value = 0});
    }, [](auto& live, const lua::LaneWrite& w, objects::ObjectHandle, const objects::ObjectStore&) {
        live(w.on != 0);
    });
}

LaneHostWrites::FogWriter LaneHostWrites::bind_fog(Store store, Handler reveal, Handler temporary, Handler disable) {
    // The Lua fog bridge uses 1, 2, 3. Keep that mapping beside the saved op and its live handler.
    const auto route = [this](HostOp op, Handler handler) {
        effect(op, std::move(handler));
        return op;
    };
    const HostOp all = route(HostOp::FogRevealAll, std::move(reveal));
    const HostOp temp = route(HostOp::FogTempReveal, std::move(temporary));
    const HostOp rendering = route(HostOp::FogDisableRendering, std::move(disable));
    return [this, store, all, temp, rendering](uint8_t op, int32_t player, Handle h, float value) {
        if (!thinking_()) return;
        Write w;
        w.owner = player;
        if (op == 2) {
            const auto& st = store();
            w.ids = {st.exists(h) ? st.id(h) : objects::kNoObjectId};
        }
        w.seconds = value;
        send(op == 1 ? all : op == 2 ? temp : rendering, std::move(w));
    };
}

void LaneHostWrites::bind_switch(HostOp op, Switch* hook, Store store, Handler apply_live) {
    effect(op, std::move(apply_live));
    if (!hook) return;  // Restored batches can arrive even without a worker.
    *hook = [this, store, op, live = std::move(*hook)](Handle h, bool on) {
        if (!thinking_()) return live ? live(h, on) : void();
        const auto& st = store();
        const auto id = st.exists(h) ? st.id(h) : objects::kNoObjectId;
        send(op, {.on = on, .owner = st.exists(h) ? st.owner(h) : -1, .ids = {id}});
    };
}

}  // namespace alamo::sim
#endif
