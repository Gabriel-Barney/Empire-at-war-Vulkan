#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

#include "alamo/core/frames.hpp"
#include "alamo/core/galaxy.hpp"
#include "alamo/objects/object_store.hpp"

namespace alamo::sim {

// --- space retreat jump-out flight (TRU1_C_RE §2; tactical_battle_retreat.cpp) ---
// Coordinator states 2 (jump-out) and 4 (waiting for the retreat cinematic) between the countdown end and
// completion (state 3). The cinematic camera's frame counter times the flight; [port] it runs one step per
// tactical frame from the countdown end, active whenever the battle is space and In_Game_Cinematics is set.
struct RetreatFlight {
    uint8_t state = 0;            // 0 none (or done), 2 jump-out, 4 waiting
    int32_t counter = 0;          // cinematic frame counter (+0x154)
    int32_t release = 0;          // release cursor (+0x60): units at or below it fly at the flight increment
    int32_t sound = 0;            // sound cursor (+0x6c)
    int32_t wait = 0;             // frames until the next release (+0x68)
    Vec3 dir{-1.0f, 0.0f, 0.0f};  // flight direction: opposite the ATTACKER ENTRY POSITION marker's facing
    std::vector<objects::ObjectId> list;  // retreat list in flight order (dead units keep their slot)
};

// Slot 9 reports any prevention as 6. The HUD splits that answer into the retail refusal reasons.
enum class RetreatObstacle : int32_t { None = 0, Story = 1, Interdict = 3, Ability = 4, SuperWeapon = 6 };

struct RetreatGate {
    int32_t block, refusal;
};

struct RetreatRules {
    int32_t defender, attacker;
    uint32_t frame, allowed;
    bool finished, declared;

    int32_t side_of(int32_t player) const { return player == defender ? 0 : player == attacker ? 1 : -1; }
    int32_t player_of(int32_t side) const { return side == 0 ? defender : attacker; }

    // The tactical AI world's can_retreat is a timing and prevention hint, even for a nonparticipant.
    bool ready(int32_t side) const { return side < 0 && frame >= allowed; }

    template<class Host>
    RetreatGate gate(const Host& host, int32_t player, int32_t side) const {
        if (side_of(player) < 0 || finished || declared) return {1, 1};
        if (frame < allowed) return {2, 2};
        if (side >= 0) return {5, 5};
        const auto reason = host.retreat_obstacle(player);
        if (reason != RetreatObstacle::None) return {6, static_cast<int32_t>(reason)};
        return {0, 0};
    }

    bool cancellable(int32_t player, int32_t side, bool complete, uint8_t flight) const {
        return side >= 0 && !complete && flight == 0 && !finished && player_of(side) == player;
    }

    float allowed_progress() const {
        return frame >= allowed ? 1.0f : static_cast<float>(frame) / static_cast<float>(allowed);
    }

    float seconds_left(uint32_t deadline) const {
        return frame < deadline ? static_cast<float>(deadline - frame) / 30.0f : 0.0f;
    }

    float progress(uint32_t deadline, float seconds) const {
        const float total = seconds * 30.0f;
        if (!(total > 0.0f) || frame >= deadline) return 1.0f;
        return std::clamp(1.0f - static_cast<float>(deadline - frame) / total, 0.0f, 1.0f);
    }
};

// The battle's state walk interleaves this countdown and the jump-out flight with other topics.
struct RetreatCountdown {
    int32_t side = -1;
    uint32_t deadline = 0;
    bool complete = false;
    RetreatFlight flight;
    std::vector<objects::ObjectId> land;  // taken at the request and consumed on cancel or completion

    template<class Host>
    bool start(const RetreatRules& rules, const Host& host, int32_t player) {
        if (rules.gate(host, player, side).block != 0) return false;
        const float seconds = host.retreat_duration(player);
        side = rules.side_of(player);
        deadline = rules.frame + static_cast<uint32_t>(frames_trunc(seconds * 30.0f));
        return true;
    }

    void clear() {
        side = -1;
        deadline = 0;
        land.clear();
    }

    template<class Host>
    void advance(const RetreatRules& rules, Host& host) {
        if (side < 0 || complete) return;
        const auto retiring = static_cast<uint8_t>(side);
        const int32_t player = rules.player_of(side);
        if (flight.state == 0) {
            // Slot 9 can cancel even on the last countdown frame, but never during flight.
            if (host.retreat_obstacle(player) != RetreatObstacle::None) {
                (void)host.cancel_retreat(player, false);
                return;
            }
            if (rules.frame < deadline) return;
        }
        if (host.retreat_flight(retiring, flight.state == 0)) return;
        host.remove_retreating(retiring);
        finish(host, player);
    }

    template<class Host>
    void finish(Host& host, int32_t player) {
        complete = true;
        land.clear();
        flight.state = 0;
        host.vm_retreat_complete(player);
    }
};

}  // namespace alamo::sim
