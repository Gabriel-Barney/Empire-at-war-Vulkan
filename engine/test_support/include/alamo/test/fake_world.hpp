#pragma once
// the one fake battle of the tactical unit tests: every WorldQueries / EngagementQueries question answered from a lambda
// the test sets (an unset one keeps the interface default; has_* is true once its lambda is set). Engine code implements the interface
// itself (TacticalBattle); this adapter is for tests only. The object must outlive the system it is handed to.
#include <cstdint>
#include <deque>
#include <functional>
#include <string_view>

#include "alamo/tactical/engagement.hpp"

namespace alamo::test {

struct FakeWorld final : tactical::EngagementQueries {
    std::function<bool(int32_t, int32_t)> hostile_fn, allied_fn;
    std::function<bool(int32_t player)> neutral_player_fn;
    std::function<bool(int32_t id)> pad_occupied_fn;
    std::function<int32_t(int32_t unit)> garrison_holder_fn;
    std::function<float(float x, float y)> ground_height_fn;
    std::function<bool(int32_t id, int32_t type, std::string_view name, uint32_t variant, uint32_t& frames, float& fps)> clip_fn;
    std::function<uint32_t(int32_t id, int32_t type)> clip_variants_fn;
    std::function<float(int32_t)> attack_range_fn, min_attack_distance_fn;
    std::function<bool(int32_t mover, float px, float py, int32_t target, bool los_only, float gx, float gy, float gz)> fire_fn;
    std::function<bool(int32_t id, tactical::Vec3& at)> turret_aim_fn;
    std::function<bool(int32_t id)> asteroid_damage_fn;
    std::function<bool(int32_t key)> locked_fn;
    std::function<uint8_t(int32_t unit, int32_t candidate, float range, float& rr)> scan_range_fn;
    std::function<bool(tactical::Vec3 from, tactical::Vec3 to, bool shield_damage)> shield_sides_fn;

    bool hostile(int32_t a, int32_t b) const override { return hostile_fn ? hostile_fn(a, b) : EngagementQueries::hostile(a, b); }
    bool allied(int32_t a, int32_t b) const override { return allied_fn ? allied_fn(a, b) : EngagementQueries::allied(a, b); }
    bool neutral_player(int32_t player) const override { return neutral_player_fn && neutral_player_fn(player); }
    bool pad_occupied(int32_t id) const override { return pad_occupied_fn && pad_occupied_fn(id); }
    int32_t garrison_holder(int32_t unit) const override {
        return garrison_holder_fn ? garrison_holder_fn(unit) : EngagementQueries::garrison_holder(unit);
    }
    float ground_height(float x, float y) const override { return ground_height_fn ? ground_height_fn(x, y) : EngagementQueries::ground_height(x, y); }
    bool has_clips() const override { return static_cast<bool>(clip_fn); }
    bool clip(int32_t id, int32_t type, std::string_view name, uint32_t variant, uint32_t& frames, float& fps) const override {
        return clip_fn && clip_fn(id, type, name, variant, frames, fps);
    }
    uint32_t clip_variants(int32_t id, int32_t type) const override {
        return clip_variants_fn ? clip_variants_fn(id, type) : EngagementQueries::clip_variants(id, type);
    }
    float attack_range(int32_t id) const override { return attack_range_fn ? attack_range_fn(id) : 0.0f; }
    float min_attack_distance(int32_t id) const override { return min_attack_distance_fn ? min_attack_distance_fn(id) : 0.0f; }
    bool has_fire_test() const override { return static_cast<bool>(fire_fn); }
    bool can_fire_from(int32_t mover, float px, float py, int32_t target, bool los_only, float gx, float gy, float gz) const override {
        return fire_fn ? fire_fn(mover, px, py, target, los_only, gx, gy, gz) : true;
    }
    bool turret_aim(int32_t id, tactical::Vec3& at) const override { return turret_aim_fn && turret_aim_fn(id, at); }
    bool takes_asteroid_damage(int32_t id) const override { return !asteroid_damage_fn || asteroid_damage_fn(id); }
    bool movement_locked(int32_t key) const override { return locked_fn && locked_fn(key); }
    bool has_scan_range() const override { return static_cast<bool>(scan_range_fn); }
    uint8_t scan_range(int32_t unit, int32_t candidate, float range, float& rr) const override {
        if (!scan_range_fn) return EngagementQueries::scan_range(unit, candidate, range, rr);
        return scan_range_fn(unit, candidate, range, rr);
    }
    bool has_shield_sides() const override { return static_cast<bool>(shield_sides_fn); }
    bool opposite_shield_sides(tactical::Vec3 from, tactical::Vec3 to, bool shield_damage) const override {
        return shield_sides_fn && shield_sides_fn(from, to, shield_damage);
    }
};

// The FakeWorld of a tactical system: the one already handed to it, else a new one (kept for the whole test run, so a
// system never points at a destroyed object). A test sets the lambdas it needs on it; the other queries keep their
// defaults. Movement and combat take it as their EngagementQueries, the other systems as their WorldQueries.
template <class System>
FakeWorld& fake_world(System& sys) {
    constexpr bool engages = requires { sys.engagement(); };
    const tactical::WorldQueries* now;
    if constexpr (engages) now = &sys.engagement();
    else now = &sys.world();
    if (const auto* e = dynamic_cast<const FakeWorld*>(now)) return const_cast<FakeWorld&>(*e);
    static std::deque<FakeWorld> pool;
    FakeWorld& e = pool.emplace_back();
    if constexpr (engages) sys.set_engagement(&e);
    else sys.set_world(&e);
    return e;
}

// The movement tests' fire test in movement's own types (V2 = tactical::movement::V2).
template <class V2, class F>
void set_fire_test(FakeWorld& e, F f) {
    e.fire_fn = [f](int32_t mover, float px, float py, int32_t target, bool los_only, float gx, float gy, float gz) {
        return f(mover, V2{px, py}, target, los_only, V2{gx, gy}, gz);
    };
}

}  // namespace alamo::test
