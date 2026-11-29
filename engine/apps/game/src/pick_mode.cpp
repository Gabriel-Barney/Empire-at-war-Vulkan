// #804 the tactical world picks (pick_mode.hpp).
#include "alamo/game/pick_mode.hpp"

namespace alamo::game {

PickClick pick_click(bool left_click, bool right_click, bool right_in_double_press) {
    if (right_click && !right_in_double_press) return PickClick::Cancel;
    if (left_click) return PickClick::Confirm;
    return PickClick::None;
}

void WorldPicks::start(WorldPick p) {
    ability_.cancel();
    kind_ = p;
    unit_ = 0;
    weapon_ = objects::kNoObjectId;
    pointer_ = 0;
    station_ = false;
}

WorldPick WorldPicks::begin(WorldPick p) {
    const WorldPick was = active();
    start(p == WorldPick::Beacon || p == WorldPick::BombingRun || p == WorldPick::Bombardment ? p : WorldPick::None);
    return was;
}

WorldPick WorldPicks::begin_reinforcement(uint32_t unit) {
    const WorldPick was = active();
    start(unit != 0 ? WorldPick::Reinforcement : WorldPick::None);
    unit_ = unit;
    return was;
}

WorldPick WorldPicks::begin_special_weapon(objects::ObjectId weapon, int32_t pointer, bool station) {
    const WorldPick was = active();
    start(weapon != objects::kNoObjectId ? WorldPick::SpecialWeapon : WorldPick::None);
    weapon_ = weapon;
    pointer_ = pointer;
    station_ = station;
    return was;
}

bool WorldPicks::begin_ability(const ui::HudAction& a) {
    if (a.kind() != ui::HudAction::Kind::BeginAbilityTargeting) return false;
    start(WorldPick::Ability);
    return ability_.begin(a);
}

bool WorldPicks::end(WorldPick p) {
    if (p == WorldPick::None || !is(p)) return false;
    start(WorldPick::None);
    return true;
}

WorldPick WorldPicks::end() {
    const WorldPick was = active();
    start(WorldPick::None);
    return was;
}

WorldPick WorldPicks::escape() {
    const WorldPick p = active();
    if (p == WorldPick::Ability || p == WorldPick::SpecialWeapon) return WorldPick::None;
    return end();
}

bool WorldPicks::escape_goes_to_pick() const {
    const WorldPick p = active();
    return p != WorldPick::None && p != WorldPick::SpecialWeapon;
}

bool WorldPicks::holds_orders() const {
    const WorldPick p = active();
    return p == WorldPick::BombingRun || p == WorldPick::Bombardment || p == WorldPick::SpecialWeapon;
}

PickResult WorldPicks::click(WorldPick p, PickClick c, bool valid) {
    if (p == WorldPick::Ability || !is(p) || c == PickClick::None) return PickResult::None;
    if (c == PickClick::Cancel) {
        end();
        return PickResult::Cancelled;
    }
    if (valid) {
        end();
        return PickResult::Confirmed;
    }
    if (p == WorldPick::Beacon) {
        end();
        return PickResult::Dropped;
    }
    return PickResult::Refused;
}

bool WorldPicks::update_ability(const ui::InputState& in, const ui::Bindings& keys, const ui::OrderContext& ctx,
                                std::vector<ui::UiOrder>& out) {
    if (!is(WorldPick::Ability)) return false;
    return ability_.update(in, keys, ctx, out);
}

}  // namespace alamo::game
