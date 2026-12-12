#include "alamo/game/battle_transition.hpp"

#include <utility>

#include "alamo/ui/load_screen.hpp"

namespace alamo::game {

bool BattleTransition::vote_due(double now) const {
    return choosing_ && !prompt.linked && prompt.vote_deadline > 0.0 && now >= prompt.vote_deadline;
}

BattleTransition::Choice BattleTransition::answer(bool automatic) {
    if (!std::exchange(choosing_, false)) return Choice::None;
    if (prompt.linked) return Choice::Linked;
    return automatic && !prompt.story_pending ? Choice::AutoResolve : Choice::Fight;
}

void BattleTransition::auto_started(PlanetIndex planet) {
    auto_planet_ = planet;
    auto_units.clear();
}

bool BattleTransition::auto_result(PlanetIndex planet, bool involved) {
    if (!involved || auto_planet_ != planet) return false;
    auto_planet_.reset();
    return true;
}

void BattleTransition::fight(Dolly& camera, View& view, PlanetIndex planet, bool space) {
    if (!camera.start_battle_dolly(planet)) {
        view.open_battle_load(planet, space, false);
        return;
    }
    dolly_ = Destination{planet, space};
    step(camera, view);  // #1250 already looking at the target
}

void BattleTransition::step(Dolly& camera, View& view) {
    if (!dolly_ || !camera.dolly_done()) return;
    const Destination dest = *dolly_;
    dolly_.reset();
    camera.end_battle_dolly();
    view.open_battle_load(dest.planet, dest.space, false);
}

void BattleTransition::load_opened(uint64_t tick) {
    opened_ = tick;
    remaining_ = 30;
    shown_ = 0;
}

uint32_t BattleTransition::present(bool textures_pending) {
    if (!intro()) return 0;
    ++shown_;
    if (--remaining_ && (shown_ < 2 || textures_pending)) return 0;
    remaining_ = 0;
    return shown_;
}

bool BattleTransition::begin(View& view, PlanetIndex planet, bool space, const Start& start, bool already_open) {
    const bool mission = ui::mission_load_screen(start.story_map, start.from_save, start.map);
    if (already_open) remaining_ = 1;
    pending_ = already_open || view.open_battle_load(planet, space, mission);
    if (!pending_) view.start_battle_view();  // missing dialog
    return pending_;
}

void BattleTransition::start_pending(View& view) {
    if (!pending_ || intro()) return;
    pending_ = false;
    view.start_battle_view();
}

bool BattleTransition::load_begin(View& view) {
    return !pending_ && !intro() && view.reveal_battle();
}

void BattleTransition::cancel(Dolly& camera) {
    pending_ = false;
    remaining_ = 0;
    story_.reset();
    dolly_.reset();
    camera.end_battle_dolly();
}

BattleTransition::End BattleTransition::finish(View& view, Mode mode, bool skip) {
    story_.reset();
    pending_ = false;
    view.stop_battle_view();
    if (mode == Mode::Demo) return End::Demo;
    if (mode == Mode::Skirmish) return End::Skirmish;
    return skip ? End::Skip : End::Campaign;
}

void BattleTransition::summary(bool opened, bool automatic) {
    if (opened) end_ = automatic ? Choice::AutoResolve : Choice::Fight;
    else end_.reset();
}

bool BattleTransition::continue_game() {
    return std::exchange(end_, std::nullopt) == Choice::AutoResolve;
}

BattleStartOverlay BattleTransition::story_start(const Start& start, uint64_t battle) {
    const auto kind = !start.from_save ? BattleStartKind::New :
                      start.autosave ? BattleStartKind::AutoSaveLoad : BattleStartKind::SaveLoad;
    story_ = battle_start_overlay(start.linked, start.presentation_a, start.presentation_b, kind);
    story_battle_ = battle;
    return *story_;
}

std::optional<BattleStartOverlay> BattleTransition::take_story(uint64_t battle, bool visible) {
    if (story_battle_ != battle) story_.reset();
    return visible ? std::exchange(story_, std::nullopt) : std::nullopt;
}

}  // namespace alamo::game
