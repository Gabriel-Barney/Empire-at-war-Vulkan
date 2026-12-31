// #2315: the one exchange of unit facts between the movement, combat and ability systems (battle/unit_facts.inl).
//
// The facts, their moments, and how a loaded battle has each one before its first tick. #931, #974 and #976 each repaired a
// load that lacked one, so a new fact needs a row here and one in alamo_sim_unit_facts_tests.
//
//   fact (from -> to)                              derived at                     Load
//   speed factor, override, team speed,            MovementSpeeds                 saved with the movement units (a command
//     squad spread / has-a-target                                                 before the first tick reads them)
//     (combat, abilities, script -> movement)
//   pair gate, "hidden"                            MovementSpeeds, TickEnd,       AfterLoad (#952)
//     (garrison -> movement)                       GarrisonChange, ScriptRemoval
//   contact info: target, range, hero clash        MovementContacts               not derived: the collision pass of the
//     (combat -> movement)                                                        movement tick is its only reader
//   flying / fighter attack target                 MovementTargets                saved with the movement units and squads
//     (combat -> movement)
//   position, facing, script and locomotor flags,  CombatTick                     saved with the combat units
//     out-of-combat defence
//     (store, movement, abilities, script -> combat)
//   weapons suspended by a jetpack                 CombatTick, TickEndSwaps       saved with the combat units
//     (movement -> combat)
//   squadron share group                           TickStart, CombatTick,         AfterLoad (#915)
//     (movement -> combat)                         SquadronAdopted
//   hero clash pairs                               HeroClashChange                AfterLoad (#952)
//     (clash manager -> combat)
//
// What a moment leaves stale:
//   - TickEnd: speeds, contact info, targets and the combat mirrors describe the units as they were before the movement or
//     combat tick. Every reader but a command runs after the next derivation, and a save holds the same values, so a
//     loaded battle meets them too.
//   - TickEnd, share group: a squadron launched after CombatTick has its group from SquadronAdopted. Only one whose TEAM
//     container has no TEAM_LOCOMOTOR (the shipped Team type has it) is not adopted: fighter_sync registers it in the next
//     tick, and until then a loaded battle has no group for it either.
//   - ScriptRemoval: a squad is hidden when its last member outside goes. Only the gates follow, as a load derives them;
//     the deaths of a tick wait for its TickEnd.
//   - GarrisonChange: only who is inside or walking in changed, so only the gates follow.
//
// The main writes elsewhere, each part of a service's own sequence: the fleet regulator (it scales the speed factors of a
// group after MovementSpeeds), a garrison event's own unit (s4_apply: position, flags, garrison counts), the walk out of a
// host (MovementSystem::set_garrison_exit), the gate of a squad that leaves its host (s4_squad_leave: the walk-out order of
// the same batch needs it), the garrisoned units' positions (s4_positions), the land scan flags (land_engage_service:
// between dropping the dead formation records and changing the live ones), the deploy state (oi_deploy_sync drains events),
// the land teams' positions (combat_team_positions: set and cleared around the combat tick), and the base shields
// (bt_shield_stamps: the combat shield state into the movement grid).
#include "alamo/tactical/combat/combat_system.hpp"
#include "tactical_battle_internal.hpp"

namespace alamo::sim {

void TacticalBattle::refresh_unit_facts(FactMoment moment) {
    switch (moment) {
        case FactMoment::TickStart:
        case FactMoment::SquadronAdopted: share_groups_sync(); break;
        case FactMoment::MovementSpeeds:
            apply_speed_factors();
            feed_pair_gates();
            break;
        case FactMoment::MovementContacts: feed_collision_info(services_.tick.mode->primary()); break;
        case FactMoment::MovementTargets: feed_attack_targets(services_.tick.mode->primary()); break;
        case FactMoment::CombatTick: combat_sync(services_.tick.mode->primary()); break;  // the share groups too
        case FactMoment::TickEndSwaps: late_swap_back_signals(); break;
        case FactMoment::TickEnd:
        case FactMoment::GarrisonChange:
        case FactMoment::ScriptRemoval: feed_pair_gates(); break;
        case FactMoment::HeroClashChange: hero_clash_sync(); break;
        case FactMoment::AfterLoad:
            share_groups_sync();
            feed_pair_gates();
            hero_clash_sync();
            break;
    }
}

objects::ObjectId TacticalBattle::share_group_of(const Unit& u) const {
    if (u.container >= teams_.containers.size()) return tc::kNoObject;
    const objects::ObjectId squad = teams_.containers[u.container].id;
    return movement_->fighter_squad(squad) ? squad : tc::kNoObject;
}

// S8 t17 (FIGHTER_FLYING §4.10 B): each combat unit's squadron for the shared team target. Derived state (not saved):
// a command applied before the first tick after a load must see the same groups as in an uninterrupted run.
void TacticalBattle::share_groups_sync() {
    if (!space_ || !movement_ || !combat_) return;
    for (const Unit& u : units_)
        if (combat_->has_unit(u.id)) combat_->set_share_group(u.id, share_group_of(u));
}

void TacticalBattle::hero_clash_sync() {
    if (combat_) combat_->set_hero_clashes(clash_.manager.pairs());
}

}  // namespace alamo::sim
