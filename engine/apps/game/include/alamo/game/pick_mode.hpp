// #804 the tactical world picks (alamo_game): a HUD button, a hotkey or a pad entry starts a pick, and the next world
// click places it. At most one pick runs; starting one ends the running one silently.
//   Ability         a targeted ability (BeginAbilityTargeting; ui::TargetingController, legacy docs/re/UI.md §4.1)
//   Reinforcement   the drop point of a reinforcement pad entry (BeginReinforcement; TACTICAL_GAPS §4.2.1)
//   Beacon          the place-beacon pick (b_special_weapon2 / b_beacon_t / PlaceBeacon; ui3 t03 [port])
//   BombingRun      the land bombing run (b_special_weapon / hotkey 22; HUD_GAPS §9.4 - §9.6, HUD +0x20b2)
//   Bombardment     the land orbital bombardment (pb_switch, #717, HUD +0x2ae6)
//   SpecialWeapon   the space special weapon's aim (b_special_weapon / hotkey 22 in space; ui1 t04, #431)
//
// The rules (WorldPicks):
//   begin       ends the running pick silently, then starts the new one (an ability action that is no
//               BeginAbilityTargeting changes nothing).
//   click       a right click cancels, except the release after a right double press, which does nothing
//               (legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §1.1); a left click on a valid point or target confirms and
//               ends the pick, on an invalid one keeps the pick (the beacon's left click always ends it). The ability
//               pick's clicks are TargetingController::update's (update_ability).
//   escape      Esc ends a reinforcement, beacon, bombing-run or bombardment pick. The ability pick reads Esc in its own
//               update; the special-weapon aim ignores Esc, which then opens the pause menu [port, as before #804].
//   pause       the pause menu or a modal dialog ends the ability pick; the others survive it.
//   orders      while a bombing-run, bombardment or special-weapon pick is on, the order translator waits.
//
// Presentation and command submission only: the host turns a confirmed pick into its command (28 BombingRun, 54
// PlanetaryBombard, 25 SpecialWeaponFire, Reinforce, the ability's 40 / 43 / 57 / 25) and plays the sounds; nothing
// here reads or writes sim state.
#pragma once
#ifdef ALAMO_GAME_HAVE_CONTROLS
#include <cstdint>
#include <vector>

#include "alamo/objects/object_store.hpp"
#include "alamo/ui/targeting.hpp"

namespace alamo::game {

enum class WorldPick : uint8_t { None, Ability, Reinforcement, Beacon, BombingRun, Bombardment, SpecialWeapon };

// One frame's world click for a running pick: Cancel = a right click that is not the release after a right double
// press, else Confirm = a left click, else None.
enum class PickClick : uint8_t { None, Confirm, Cancel };
PickClick pick_click(bool left_click, bool right_click, bool right_in_double_press);

enum class PickResult : uint8_t {
    None,       // no click, or `pick` is not the running pick
    Confirmed,  // a valid point / target: the host sends the pick's command; the pick has ended
    Refused,    // an invalid point / target: the pick stays on
    Dropped,    // the beacon's left click with no ground point: the pick has ended, nothing is placed
    Cancelled,  // a right click: the pick has ended
};

class WorldPicks {
public:
    WorldPick active() const { return kind_ == WorldPick::Ability && !ability_.active() ? WorldPick::None : kind_; }
    bool is(WorldPick p) const { return active() == p; }
    bool any() const { return active() != WorldPick::None; }
    bool strike() const { return is(WorldPick::BombingRun) || is(WorldPick::Bombardment); }  // a land strike pick (one blob)

    // Starts `p` (Beacon, BombingRun or Bombardment; the others carry data and have their own begin), ending the running
    // pick silently. Returns the pick that was ended (None when none ran).
    WorldPick begin(WorldPick p);
    WorldPick begin_reinforcement(uint32_t unit);  // the pad entry's galactic id
    // the weapon object, its aim pointer (POINTER_ATTACK_WITH_SPECIAL_WEAPON_<n>) and whether it is a station
    WorldPick begin_special_weapon(objects::ObjectId weapon, int32_t pointer, bool station);
    // A BeginAbilityTargeting action: starts (or replaces) the ability pick and ends any other; false and no change for
    // any other action.
    bool begin_ability(const ui::HudAction& a);

    bool end(WorldPick p);  // ends `p` if it is the running pick (true then)
    WorldPick end();        // ends the running pick; returns it

    WorldPick escape();            // Esc (see the header); returns the pick it ended
    bool escape_goes_to_pick() const;  // Esc belongs to the running pick (no pause menu): any pick but the special weapon
    void pause() { end(WorldPick::Ability); }
    bool holds_orders() const;

    // One world click for the running pick `p` (not Ability): `valid` = the point / target under the cursor takes it.
    PickResult click(WorldPick p, PickClick c, bool valid);
    // The ability pick's frame of world input (TargetingController::update); false when no ability pick runs.
    bool update_ability(const ui::InputState& in, const ui::Bindings& keys, const ui::OrderContext& ctx,
                        std::vector<ui::UiOrder>& out);

    uint32_t reinforcement_unit() const { return is(WorldPick::Reinforcement) ? unit_ : 0; }
    objects::ObjectId special_weapon() const { return is(WorldPick::SpecialWeapon) ? weapon_ : objects::kNoObjectId; }
    int32_t special_weapon_pointer() const { return is(WorldPick::SpecialWeapon) ? pointer_ : 0; }
    bool special_weapon_station() const { return is(WorldPick::SpecialWeapon) && station_; }
    const ui::TargetingController& ability() const { return ability_; }

private:
    void start(WorldPick p);

    WorldPick kind_ = WorldPick::None;
    uint32_t unit_ = 0;
    objects::ObjectId weapon_ = objects::kNoObjectId;
    int32_t pointer_ = 0;
    bool station_ = false;
    ui::TargetingController ability_;
};

}  // namespace alamo::game
#endif
