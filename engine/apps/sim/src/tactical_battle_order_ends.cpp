#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "tactical_battle_internal.hpp"

namespace alamo::sim {

namespace {

// What a unit can be doing, in the order it is ended.
enum Activity : uint32_t {
    kModes = 1u << 0,          // BARRAGE, LUCKY_SHOT, ION_CANNON_SHOT and HUNT (order cancel 0x38f5d0)
    kMoveEffects = 1u << 1,    // specials with Terminate_Effect_On_Move_Command (MCX4_T10_RE_ANSWERS §13)
    kQueue = 1u << 2,          // [port] the shift queue (DECISIONS "Queueable unit actions")
    kSignal = 1u << 3,         // tell the order-replaced listeners (signal 0xb, A1_READINGS §33.3)
    kFollow = 1u << 4,         // the AI's object follow (A1_READINGS §33.4)
    kGarrisonEntry = 1u << 5,  // the approach to a garrison, for the whole squad: any order that takes its
                               // place ends it (FIGHTER_FLYING §7.4)
    kObjectAttack = 1u << 6,   // the attack on a TEAM container, and the land attack block
    kCombatOrder = 1u << 7,    // the ordered target
    kSquadTargets = 1u << 8,   // every target of a fighter squadron's member (0x39f800, FIGHTER_FLYING §4.10 B writer 3)
    kAttackGoal = 1u << 9,     // the formation's attack goal (TACTICAL_COMBAT §2.8)
    kFormation = 1u << 10,     // the formation record
};

}  // namespace

struct TacticalBattle::OrderEnds {
    uint32_t given = 0, taken = 0, started = 0;
};

// The rows are what each order path did on its own before #2308 (alamo_sim_order_ends_tests). "Unexplained" marks a
// difference with no reading and no recorded decision behind it.
TacticalBattle::OrderEnds TacticalBattle::order_ends(NewOrder order, bool space) {
    switch (order) {
        case NewOrder::Move:  // the group move 0x4f6b60. A position block has no attack goal (TACTICAL_COMBAT §2.8)
            return {.given = kModes | kMoveEffects,
                    .taken = kQueue | kSignal,
                    .started = kFollow | kGarrisonEntry | kObjectAttack | kCombatOrder | kSquadTargets | kAttackGoal};
        case NewOrder::AttackMove:  // Unexplained: the ordered target and the squadron's targets stay
            return {.given = kModes | kMoveEffects,
                    .taken = kQueue | kSignal,
                    .started = kFollow | kGarrisonEntry | kObjectAttack | kAttackGoal};
        case NewOrder::Attack:  // then sets its own target, goal and formation
            return {.given = kModes, .taken = kQueue | kSignal, .started = kFollow | kGarrisonEntry | kObjectAttack};
        case NewOrder::QueuedMoveToObject:  // starts as Move or AttackMove. Unexplained: modes and move effects stay
            return {.taken = kQueue | kSignal};
        case NewOrder::QueuedAttack:  // the queue starts it. Unexplained: the attack on a TEAM container stays
            return {.started = kFollow | kGarrisonEntry};
        case NewOrder::Face:  // [port] a move on the spot that keeps attack orders and queue (orders.inl). Unexplained: the
                              // attack goal goes in space only, and move effects stay
            return {.given = kModes, .taken = kSignal, .started = kFollow | kGarrisonEntry | kObjectAttack | (space ? kAttackGoal : 0u)};
        case NewOrder::Stop:  // [port] Stop clears the queue. Not one of the orders of 0x38f5d0, so modes stay.
                              // Unexplained: no signal 0xb, and a squadron's targets stay
            return {.taken = kQueue, .started = kFollow | kGarrisonEntry | kObjectAttack | kCombatOrder | kAttackGoal | kFormation};
        case NewOrder::EnterGarrison:  // the approach then starts as Move. Unexplained: modes and move effects stay
            return {.taken = kQueue | kSignal};
        case NewOrder::LeaveGarrison:
            return {.taken = kSignal};
        case NewOrder::AbilityCommand:  // [port] a plain ability command runs in place of the queue. The abilities
                                        // raise signal 0xb themselves (ability_raises_order_replaced)
            return {.taken = kQueue};
        case NewOrder::AbilityStop:  // the unit leaves its coordinator (MOVEMENT §4.7.2), so no attack block moves it.
                                     // Not an order. Unexplained: a pending garrison entry stays
            return {.started = kObjectAttack};
        // The AI's orders have no queue, and BattleAi::order_signals raises signal 0xb. Unexplained in all of them: ability
        // modes and a squadron's targets stay.
        case NewOrder::AiMove:
            return {.given = kMoveEffects, .taken = kFollow | kObjectAttack, .started = kGarrisonEntry | kCombatOrder | kAttackGoal};
        case NewOrder::AiAttack:  // then sets its own target, goal and formation
            return {.taken = kFollow | kObjectAttack, .started = kGarrisonEntry};
        case NewOrder::AiStop:
            return {.taken = kFollow | kObjectAttack, .started = kGarrisonEntry | kCombatOrder | kAttackGoal | kFormation};
        // The Lua group orders set the attack goal themselves: the attacked object or none.
        case NewOrder::LuaMove:  // Move_To, and Guard_Target without a land guard block
            return {.given = kMoveEffects, .taken = kFollow | kObjectAttack, .started = kGarrisonEntry | kCombatOrder};
        case NewOrder::LuaAttackMove:
            return {.given = kMoveEffects, .taken = kFollow | kObjectAttack, .started = kGarrisonEntry};
        case NewOrder::LuaLandGuard:  // a guard block on an object (MOVEMENT §4.3.2). Unexplained: move effects stay
            return {.taken = kFollow | kObjectAttack, .started = kGarrisonEntry | kCombatOrder};
        case NewOrder::LuaLandAttack:  // an attack block on an object (MOVEMENT §4.3.2). Unexplained: move effects stay
            return {.taken = kFollow | kObjectAttack, .started = kGarrisonEntry};
        case NewOrder::ScriptMove:  // an object script's Move_To, Attack_Move or Guard_Target, before its Lua row: Move_Internal
                                    // 0x57da90 calls 0x38f5d0 on each object. [port] the player's queue goes too
            return {.given = kModes, .taken = kQueue};
    }
    return {};
}

void TacticalBattle::end_for_order(NewOrder order, OrderStage stage, std::span<const objects::ObjectId> ids, AiOrderIssuer* ai) {
    const OrderEnds row = order_ends(order, space_);
    const uint32_t ends = stage == OrderStage::Given ? row.given : stage == OrderStage::Taken ? row.taken : row.started;
    if (abilities_ && (ends & (kModes | kMoveEffects)))
        for (const objects::ObjectId id : ids) {
            if (ends & kModes) abilities_->order_cancel(id, frame_);
            if (ends & kMoveEffects) abilities_->move_ordered(id, frame_);
        }
    if (ends & kQueue) fleet_state_.clear_queues(ids);
    if (ends & kSignal) raise_order_replaced(ids);
    if (ends & kFollow) {
        // A script can make the AI host follow an object with any unit, so an order without the issuer ends that as well.
        // No AI host: no follows.
        if (ai) ai->follow_drop({ids.begin(), ids.end()});
        else if (callbacks_.formation_leave)
            for (const objects::ObjectId id : ids) callbacks_.formation_leave(id);
    }
    if (ends & kGarrisonEntry) s4_cancel(ids);
    if (ends & kObjectAttack) team_attack_drop(ids);
    if (combat_ && (ends & (kCombatOrder | kSquadTargets | kAttackGoal)))
        for (const objects::ObjectId id : ids) {
            if (ends & kCombatOrder) combat_->clear_order(id);
            if (const Unit* u = (ends & kSquadTargets) && space_ ? unit_by_id(id) : nullptr;
                u && u->container < teams_.containers.size() && movement_->fighter_squad(teams_.containers[u->container].id))
                combat_->clear_targets(id);
            if (ends & kAttackGoal) combat_->set_attack_goal(id, tc::kNoObject);
        }
    if (ends & kFormation) fighter_order_clear(ids);
}

void TacticalBattle::end_for_order(NewOrder order, std::span<const objects::ObjectId> ids, AiOrderIssuer* ai) {
    for (const OrderStage stage : {OrderStage::Given, OrderStage::Taken, OrderStage::Started}) end_for_order(order, stage, ids, ai);
}

}  // namespace alamo::sim
