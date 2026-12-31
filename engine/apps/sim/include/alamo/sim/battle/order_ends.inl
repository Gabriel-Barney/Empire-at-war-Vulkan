// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // #2308: what a new order ends of what its units were doing. order_ends (tactical_battle_order_ends.cpp) is the
    // table; an order path only names its order and the moment, and then sets what the order itself brings (an attack goal,
    // a formation). The player's and the AI's orders keep their own rows. `ai`: required for the AI's and Lua's orders.
    enum class NewOrder : uint8_t {
        Move,
        AttackMove,
        Attack,
        QueuedMoveToObject,
        QueuedAttack,
        Face,
        Stop,
        EnterGarrison,
        LeaveGarrison,
        AbilityCommand,
        AbilityStop,
        AiMove,
        AiAttack,
        AiStop,
        LuaMove,
        LuaAttackMove,
        LuaLandGuard,
        LuaLandAttack,
        ScriptMove,
    };
    enum class OrderStage : uint8_t {
        Given,    // the order reaches the unit, which may be locked or may queue it
        Taken,    // the unit takes it in place of the orders it had
        Started,  // the unit carries it out
    };
    struct OrderEnds;
    static OrderEnds order_ends(NewOrder order, bool space);
    void end_for_order(NewOrder order, OrderStage stage, std::span<const objects::ObjectId> ids, AiOrderIssuer* ai = nullptr);
    // all stages, for an order that is given, taken and started at once
    void end_for_order(NewOrder order, std::span<const objects::ObjectId> ids, AiOrderIssuer* ai = nullptr);
