#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "alamo/core/galaxy.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/tactical/movement/fighter.hpp"
#include "alamo/tactical/movement/movement_system.hpp"

namespace alamo::sim {

using objects::kNoObjectId;

// the space fighter locomotor's formation attack target (FIGHTER_FLYING §2 step 6 / §4.3 / §4.9,
// Formation_Attack_Target(F, &hp, -1) 0x41a2e0, TACTICAL_COMBAT §2.8) for a squadron leader or a fighter without a
// squadron, from its combat state and its formation record (rules: TacticalBattle::feed_fighter_target). Pure;
// kNoObjectId = no target. No fog test: a fogged goal is still the goal (§4.9 step 3, the Idle <-> Directed_Combat toggle).
struct FighterTargetInputs {
    objects::ObjectId ordered = kNoObjectId;  // live ordered combat target [port: the order's object block / team target]
    objects::ObjectId pushed = kNoObjectId;   // the newest live, hostile auto attack block of the formation (§4.9 step 2)
    objects::ObjectId goal = kNoObjectId;     // live attack goal (the order's object block: Attack_Move(object))
    bool goal_hostile = false;                // goal owner is an enemy of the fighter's owner
};
objects::ObjectId fighter_formation_target(const FighterTargetInputs& in);

// the formation response-range test 0x4160a0(F, u, c) (FIGHTER_FLYING §4.10 A, TACTICAL_COMBAT §2.8
// "Targets of opportunity") for an auto target c of a squadron u (or a fighter without one). Pure. Returns 0 (no chase),
// else 1 / 2 (chase).
//   1. 0 without a formation, or when c is the object of the formation's first or last block (the goal: path B);
//   2. Rr from the first block's flags: 0x02 Guard_Chase_Range, else 0x01 Attack_Move_Response_Range, else
//      Idle_Chase_Range (the squadron type's; FoC X-wing squadron 1000 / 300 / 200); Rr < 0 -> 0;
//   3. c attacks the guarded object or the squadron [port: its combat target is one of them; retail: c is in their
//      damage-tracking attacker lists]: Rr += Autonomous_Move_Extension_Vs_Attacker, base 1. While a guarded object is
//      moving, any other c -> 0 (a moving escort answers only the carrier's attackers);
//   4. the formation still moving on an attack-move block: 2 [M: within Rr of its own path point, always true here];
//   5. otherwise the last block must be a guard, or the formation arrived at the end of its only block, a position
//      (F +0x240): else 0 - a squadron on a plain position move, or one already chasing a pushed auto block, gets no
//      response (§4.10 A corrects §4.9's "Idle_Chase_Range from the destination while moving");
//   6. not arrived: u (the leader) must lie within Rr (XY) of the slot goal, else 0;
//   7. c within Rr of the slot goal -> 1; within Rr + the attack range -> base + 1 [M: 0x5672b0 "attackable from the point
//      Rr toward c"]; else 0.
// [port] not modelled: the deployed / order-locked / space-layer refusals (fighters and squadrons have no Space_Layer in
// FoC), the last-block flag 0x40 / byte +0x5e, the guarded block's flag 0x10.
struct FighterChaseInputs {
    bool formation = false;          // F (locomotor pack +0x1f0) exists
    uint8_t flags = 0;               // first block flags: 0x01 attack-move, 0x02 guard
    bool last_guard = false;         // the last block is a guard (no live pushed auto block after a guard order)
    bool single_position = false;    // arrived at the end of its only block, a position (F +0x240 = 1)
    bool moving = false;             // the formation's move is under way (not arrived)
    bool candidate_is_goal = false;  // c is the object of the first or last block
    bool candidate_attacker = false; // c attacks the guarded object or the squadron
    bool guarded_moving = false;     // the guard block's object is moving
    float guard_range = 0.0f, idle_range = 0.0f, attack_move_range = 0.0f;
    float extension = 0.0f;          // Autonomous_Move_Extension_Vs_Attacker of the squadron type
    float attack_range = 0.0f;       // Get_Max_Attack_Range of the squadron leader (or the fighter)
    Vec3 goal;                       // the formation's slot goal
    Vec3 unit;                       // u's position (the squadron leader)
    Vec3 candidate;                  // c's position
};
uint8_t fighter_chase_test(const FighterChaseInputs& in);

// a squadron's (or a fighter's without one) formation as the host keeps it (FIGHTER_FLYING §4.9) [port: the
// retail coordinator / formation objects are not modelled]. Created by every move / attack order of the squadron (all
// order paths: human, Lua / AI, hangar launch (a carrier escort is a guard of the carrier: flags 0x02, goal object
// = the carrier, followed by the movement layer's formation, mv::FighterFormation, whose guard
// block's recorded goal and object loss the record mirrors; a station launch a move to the flyout point), stand-in
// orders); replaced by the next
// order; removed by Stop and when the squadron is gone. [M, §11 open item "lifetime of a squadron's formation after its
// move ends"] It survives the end of the move and enter_idle (the retail formation goal survives enter_idle, §4.7, and Idle_Chase_Range is measured
// from an arrived formation's slot goal, TACTICAL_COMBAT §2.8 rule 5), so an idle squadron that was ever ordered still
// chases auto targets in its idle chase range. A squadron that never had an order holds one too: the adopt 0x39bcb0 of a
// new squadron (map start, reinforcement, hangar) issues a degenerate move to its own position (0x4f7360, #1823), so it
// chases from where it was put. Stop leaves none, except for a type with MoveAttackWhileStopped, which is adopted again.
struct FighterFormationRecord {
    objects::ObjectId key = kNoObjectId;          // the squadron container's id, or the fighter's own
    uint8_t flags = 0;                            // the order's block flags (0x01 attack-move, 0x02 guard)
    Vec3 goal{};                                  // slot goal: the order's destination (an object order: its position then)
    objects::ObjectId goal_object = kNoObjectId;  // object block (Attack / Attack_Move / Guard of an object): the goal follows it
    // the auto attack blocks (0x41cf70) live in the movement layer's block stack (MovementSystem::fighter_push,
    // FighterBlock::pushed); TacticalBattle::fighter_pushed reads them (the S7 t22 `pushed` list is gone).
    // s78f review: while the movement formation exists, flags / goal / goal_object follow its CURRENT block that is not an
    // auto block (TacticalBattle::fighter_order_view, refreshed by fighter_sync): the order's own block keeps the order's
    // values (a guard stays a guard of its object while it is on top), a queued waypoint (0x08) below it takes over once
    // the order's block is popped.
};

// s78f review (FIGHTER_FLYING §4.11 B, 0x4160a0): the order block the host's chase tests read. `first_flags` = blocks[0]'s
// flags (0x4160a0 rule 2 and 0x4165f0 pick Rr from the FIRST block: Guard_Chase_Range only when the bottom block is a
// guard, so a guard with a shift waypoint queued below it reads the waypoint's range, as the movement leash does); `flags`,
// `goal`, `goal_object` = the current order block (guard status, the guarded object, the slot goal). 0x01 / 0x02 bits only.
struct FighterOrderView {
    uint8_t first_flags = 0;
    uint8_t flags = 0;
    Vec3 goal;
    objects::ObjectId goal_object = kNoObjectId;
};

// cmb1 t01 / t03 (BKR1_RE_ANSWERS Q2 / Q8 [H], FIGHTER_FLYING §4.10 A / §4.11 B): a land mover's formation as the host keeps
// it (pack +0x1f0) [port: the retail coordinator / formation objects are not modelled on land]. One record per mover (a
// steering squad's container, else the unit), written by every land move / attack / guard order (the host's fighter_order
// call sites, TacticalBattle::land_order), replaced by the next order, removed by Stop and when the mover is gone. A
// mover that never had an order has none: it scans with R and never chases (Get_Scan_Range step 2, 0x42d0f0's F test).
// Like the fighter record it survives the end of the move, so an arrived formation answers Idle_Chase_Range around its
// slot goal. The order's block is blocks[0]; `pushed` is the auto attack block LocomotorCommon 0x42d0f0 pushed on top
// (0x41cf70 -> Push 0x41fd30: {kind 3, t, flags 0, +0x5d = 1}), at most one ([port] the pre-pop replaces an earlier auto
// block of the same class, a guard is never popped by it). Saved (battle state 18), hashed while any exists.
// #488: the record holds the formation's move-block stack (tactical::movement::FighterBlock, edited only through the shared
// rules of formation_stack.hpp: Set_Move 0x423c10 at the order, Push 0x41fd30, Pop 0x4105a0). Saved (battle state 26).
struct LandFormationRecord {
    objects::ObjectId mover = kNoObjectId;               // ascending
    std::vector<tactical::movement::FighterBlock> blocks{};  // bottom first: blocks[0] the order's block, back() the top
    float goal_z = 0.0f;                                 // the order's goal height (the blocks keep x / y)
    uint32_t next = 0;                                   // the auto block's 30-frame check (F +0x1d8: 0x4192b0 / 0x410a60)
    // cmb1 t04 / t06 (BKR2 Q6 [H], 0x584750): blocks[0]'s last-observed point when it names an object (the guarded object
    // of a land guard): rewritten every formation step (land_engage_service) - seen: the object's position; hidden for the
    // lead's owner: frozen; stealthed against the lead's type: the lead's position
    Vec3 seen{};
    bool locked = false;  // derived each tick by land_engage_service (0x39ad40 / 0x41fd30: a member order-locked)
    // #510 (0x4105a0 -> state 5 0x422e50, state 6 in the formation update 0x422b70 [H]): after the Pop of an object block
    // (an auto attack block) the formation re-plans at once only when every member has a target and no member's locomotor
    // moves. Else it waits (`wait`) until no member's locomotor moves and the frame is past `deadline` (the Pop frame + 2,
    // raised to every member's next target scan). Saved (battle state 28).
    bool wait = false;
    uint32_t deadline = 0;
    // blocks[0]'s flags (0x01 attack-move, 0x02 guard), goal point (an object block: the object's position at the order)
    // and object (Attack, Attack_Move / Guard of an object; none for a position block)
    // the order flags a land block keeps (0x01 attack-move, 0x02 guard), and the stack's own (0x04 player order, 0x08 queued)
    static constexpr uint8_t kOrderFlags = tactical::movement::kMoveFlagAttackMove | tactical::movement::kMoveFlagGuardMove;
    static constexpr uint8_t kStackFlags = tactical::movement::kMoveFlagPlayerOrder | tactical::movement::kMoveFlagQueue;
    uint8_t flags() const { return blocks.empty() ? uint8_t{0} : static_cast<uint8_t>(blocks.front().flags & kOrderFlags); }
    Vec3 goal() const { return blocks.empty() ? Vec3{0.0f, 0.0f, goal_z} : Vec3{blocks.front().point.x, blocks.front().point.y, goal_z}; }
    objects::ObjectId goal_object() const {
        return blocks.empty() || blocks.front().kind != tactical::movement::kFighterBlockObject ? kNoObjectId : blocks.front().object;
    }
    // the auto attack block on top (n >= 2, the push class), none
    objects::ObjectId pushed() const { return blocks.size() > 1 && blocks.back().pushed ? blocks.back().object : kNoObjectId; }
    // #489: the blocks up to the running one (the top below any auto block): blocks[running_end() - 1] runs; 0 none
    size_t running_end() const { return running_end(blocks); }
    static size_t running_end(std::span<const tactical::movement::FighterBlock> blocks) {
        size_t n = blocks.size();
        while (n > 0 && blocks[n - 1].pushed) --n;
        return n;
    }
};

}  // namespace alamo::sim
