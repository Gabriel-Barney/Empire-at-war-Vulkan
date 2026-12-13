#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include "alamo/ai/tactical/battle_facts.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "alamo/lua/script_hooks.hpp"
#include "alamo/objects/object_store.hpp"

namespace alamo::sim {

// Host opcodes are bytes in the saved AI batch. Never renumber them.
enum class HostOp : uint8_t {
    Divert = 64,
    Build = 65,
    LockPad = 66,
    Bombard = 67,
    BombingRun = 68,
    BombingDisabled = 69,
    BombardDisabled = 70,
    RemoveBombard = 71,
    ForceWeather = 72,
    SwBegin = 73,
    SwFire = 74,
    SwLob = 75,
    TswFire = 76,
    Teleport = 77,
    FirstLock = 78,
    HyperspaceOut = 79,
    SetEnvironment = 80,
    ReleaseClash = 81,
    FogRevealAll = 82,
    FogTempReveal = 83,
    FogDisableRendering = 84,
    SetCinematicEnvironment = 85,
    GarrisonSpawn = 86,
    OpportunityFire = 87,
    FaceImmediate = 88,
    StationFire = 89,
    End,
};

class LaneHostWrites {
public:
    using Store = std::function<const objects::ObjectStore&()>;
    using Sink = std::function<void(const lua::LaneWrite&)>;
    using Handle = objects::ObjectHandle;
    using Write = lua::LaneWrite;

    void connect(std::function<bool()> thinking, Sink sink) {
        thinking_ = std::move(thinking);
        sink_ = std::move(sink);
    }

    // Bind the two directions together. On the worker the hook writes ids. At
    // apply the live store resolves them again, including missing objects.
    template <class R, class... Args, class Predict, class Apply>
    void bind(HostOp op, std::function<R(Args...)>& hook, Predict predict, Apply apply_live,
              std::function<bool()> available = {}) {
        auto live = std::move(hook);
        effect(op, [live, apply_live](const Write& w, Handle h, const objects::ObjectStore& st) {
            if (live) apply_live(live, w, h, st);
        });
        hook = [this, op, live, predict, available](Args... args) -> R {
            if (!thinking_() || (available && !available())) return live(args...);
            return predict([this, op](Write w) { send(op, std::move(w)); }, args...);
        };
    }

    using Handler = std::function<void(const Write&, Handle, const objects::ObjectStore&)>;

    void bind_strikes(lua::ScriptHooks& k);
    void capture_strikes(const std::vector<int32_t>& players);
    void bind_environment(lua::ScriptHooks& k);
    using FogWriter = std::function<void(uint8_t, int32_t, Handle, float)>;
    using Switch = std::function<void(Handle, bool)>;
    FogWriter bind_fog(Store store, Handler reveal, Handler temporary, Handler disable);
    void bind_switch(HostOp op, Switch* hook, Store store, Handler apply_live);
    void bind_movement(lua::ScriptHooks& k, Store store);

    void apply(const Write& w, const objects::ObjectStore& st) const {
        const auto i = index(static_cast<HostOp>(w.op));
        if (i >= handlers_.size() || !handlers_[i]) return;
        const auto id = w.ids.empty() ? objects::kNoObjectId : w.ids.front();
        handlers_[i](w, id == objects::kNoObjectId ? Handle{} : st.find(id), st);
    }

private:
    void effect(HostOp op, Handler handler) { handlers_.at(index(op)) = std::move(handler); }

    void send(HostOp op, Write w) const {
        w.op = static_cast<lua::LaneWriteOp>(op);
        sink_(w);
    }

    static constexpr size_t index(HostOp op) {
        return static_cast<size_t>(op) - static_cast<size_t>(lua::LaneWriteOp::HostFirst);
    }
    ai::tactical::FactTable<int32_t, uint8_t> bomb_avail_, bombard_avail_;
    std::function<bool()> thinking_;
    Sink sink_;
    std::array<Handler, static_cast<size_t>(HostOp::End) - static_cast<size_t>(lua::LaneWriteOp::HostFirst)> handlers_;
};

}  // namespace alamo::sim
