// #2308: what each order ends of what its unit was doing. Every row is one order given to a unit that does all of it at
// once, and the marks are the activities that ended. The rows are the port's behaviour as it was when the order paths each
// held their own list; a changed mark is a changed behaviour.
#include "alamo/ai/tactical/group_order.hpp"
#include "alamo/ai/tactical/tactical_ai.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "battle_test_fixture.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/test/runner.hpp"

namespace {

using TA = TacticalBattleTestAccess;
using Id = objects::ObjectId;
using R = commands::RejectReason;
using Queued = TacticalBattle::QueuedOrder;
namespace mv = tactical::movement;
namespace ev = commands::ev;
constexpr uint8_t kHunt = 6;

const char* const kActorAbilities =
    "<Abilities SubObjectList=\"Yes\"><Combat_Bonus_Ability Name=\"EndsOnMove\"><Activation_Style>MODE_Automatic</Activation_Style>"
    "<Damage_Bonus_Percentage>0.1</Damage_Bonus_Percentage><Stacking_Category>0</Stacking_Category>"
    "<Terminate_Effect_On_Move_Command>Yes</Terminate_Effect_On_Move_Command></Combat_Bonus_Ability></Abilities>";

std::string actor_abilities(const char* mode) {
    std::string a = kActorAbilities;
    return a.replace(a.find("MODE"), 4, mode);
}

std::string land_types(std::string types) {
    types.insert(types.find("</S10>"), R"(
 <GroundInfantry Name="Actor"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type>
  <LandBehavior>WALK_LOCOMOTOR, GARRISON_UNIT</LandBehavior><Garrison_Category>Infantry</Garrison_Category>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>HUNT</Type></Unit_Ability></Unit_Abilities_Data>)" +
                                           actor_abilities("Ground") + R"(</GroundInfantry>
 <GroundCompany Name="Actors"><Company_Units>Actor, Actor</Company_Units><Population_Value>1</Population_Value></GroundCompany>
 <GroundInfantry Name="Foe"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type><Create_Team>Yes</Create_Team></GroundInfantry>
 <GroundCompany Name="Foes"><Company_Units>Foe</Company_Units><Population_Value>1</Population_Value></GroundCompany>
 <Team Name="Team"><Behavior>TEAM</Behavior></Team>
 <SpecialStructure Name="Bunker"><Tactical_Health>500</Tactical_Health><CategoryMask>Structure</CategoryMask>
  <Behavior>SELECTABLE</Behavior><LandBehavior>GARRISON_STRUCTURE</LandBehavior><Garrison_Category>Infantry</Garrison_Category>
  <Num_Garrison_Slots>4</Num_Garrison_Slots></SpecialStructure>
)");
    return types;
}

std::string space_types(std::string types) {
    const std::string tie = "<SpaceUnit Name=\"S10_TIE\">", frigate = "<SpaceUnit Name=\"S10_Frigate\">";
    types.insert(types.find(tie) + tie.size(),
                 "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>HUNT</Type></Unit_Ability></Unit_Abilities_Data>" +
                     actor_abilities("Space"));
    types.insert(types.find(frigate) + frigate.size(), actor_abilities("Space"));
    const std::string power = "<Unit_Ability><Type>POWER_TO_WEAPONS</Type>";
    types.insert(types.find(power), "<Unit_Ability><Type>HUNT</Type></Unit_Ability>");
    return types;
}

struct Issuer final : AiOrderIssuer {
    std::vector<Id> dropped;
    void follow_drop(const std::vector<Id>& units) override {
        dropped.insert(dropped.end(), units.begin(), units.end());
    }
    void follow_add(const std::vector<Id>&, Id, float, float, float, FollowKind) override {}
    void follow_retry_at(Id, uint32_t) override {}
    float population_cap(int32_t) override { return 0.0f; }
    float population_used(int32_t) override { return 0.0f; }
    void stale_target() override {}
    void order_refused(Id) override {}
};

// One battle: `actors` (player 0) do everything at once, `foe` (a member of a TEAM container) is what they attack, `other`
// is an enemy on its own that only the queue and the new attack orders name.
struct World {
    const Data& d;
    GameRandom random;
    GameModeManager modes;
    std::unique_ptr<galactic::GalacticSim> gs;
    TacticalMode* mode = nullptr;
    std::unique_ptr<TacticalBattle> b;
    std::vector<Id> actors;
    Id foe = objects::kNoObjectId, foe_team = objects::kNoObjectId, other = objects::kNoObjectId, bunker = objects::kNoObjectId;
    std::vector<Id> replaced;  // signal 0xb
    Issuer ai;
    bool locked = false;

    SimRng& rng() { return random.synced(); }

    World(const Data& data, bool land, bool squadron) : d(data), modes(data.types, 4) {
        random.seed_session(2026);
        GameMode& gm = modes.push(ModeKind::Galactic);
        gm.primary().bind_sync_rng(&rng());
        gs = std::make_unique<galactic::GalacticSim>(d.rules, gm.primary(), rng());
        auto setup = make_setup(d, land);
        if (land)
            setup.forces = {{0, 1, type_of(d, "Actors")}, {1, 2, type_of(d, "Foes")}, {1, 2, type_of(d, "S10_Squad")}};
        else
            setup.forces = {{0, 1, type_of(d, "S10_Frigate")}, {1, 2, type_of(d, "S10_TIE_Squadron")}, {1, 2, type_of(d, "S10_Frigate")}};
        CHECK(gs->start(setup));
        galactic::BattleRequest req;
        req.info.kind = land ? galactic::ConflictKind::Land : galactic::ConflictKind::Space;
        req.info.planet = 1;
        req.info.attacker = 1;
        req.info.defender = 0;
        req.map = land ? "S10_Land_B" : "S10_Space_B";
        req.forces.resize(2);
        req.forces[0].player = 0;
        req.forces[1].player = 1;
        if (land) req.forces[0].start = gs->planets()[1].surface;
        // a battle knows the types of its forces only: the enemies launched below stand in reserve
        if (land) req.forces[1].reserve = gs->planets()[2].surface;
        else
            for (const uint32_t f : gs->fleets_at(2, 1)) req.forces[1].reserve.insert(req.forces[1].reserve.end(), gs->fleets()[f].contents.begin(), gs->fleets()[f].contents.end());
        terrain::MapData map = land ? land_map() : terrain::MapData{};
        if (land) {
            terrain::ObjectPlacement p;
            p.type_crc = name_crc("Bunker");
            p.owner = d.rules.find_faction("Empire");
            p.position[0] = 1100.0f;
            p.position[1] = 600.0f;
            map.objects.push_back(p);
        }
        mode = &static_cast<TacticalMode&>(modes.push(land ? ModeKind::Land : ModeKind::Space));
        objects::ObjectStore& st = mode->primary();
        st.bind_sync_rng(&rng());
        BattleConfig cfg;
        cfg.fog = false;
        cfg.skip_human_units = true;
        cfg.order_interval = 0;  // no stand-in orders
        b = std::make_unique<TacticalBattle>(*d.catalog, *gs, d.crules, req, cfg, serial_for);
        b->setup(*mode, std::move(map), rng(), 4, serial_for);

        const auto launch = [&](const char* company, const char* type, int count, int32_t owner, Vec3 at) {
            const std::vector<int32_t> members(static_cast<size_t>(count), static_cast<int32_t>(type_of(d, type)));
            return TA::launch(*b, *mode, type_of(d, company), members, owner, at, rng());
        };
        std::vector<Id> foes, others;
        if (land) {
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (st.type(h) == type_of(d, "Actor")) actors.push_back(st.id(h));
                if (st.type(h) == type_of(d, "Bunker")) bunker = st.id(h);
            }
            foes = launch("Foes", "Foe", 1, 1, {1700, 1700, 0});
            others = launch("Actors", "S10_Trooper", 1, 1, {1700, 600, 0});
        } else {
            actors = squadron ? launch("S10_TIE_Squadron", "S10_TIE", 3, 0, {0, 0, 0}) : launch("S10_Frigate", "S10_Frigate", 1, 0, {0, 0, 0});
            if (!squadron) actors.push_back(launch("S10_Frigate", "S10_Frigate", 1, 0, {0, 400, 0}).at(0));
            foes = launch("S10_TIE_Squadron", "S10_TIE", 1, 1, {600, 0, 0});
            others = launch("S10_Frigate", "S10_Frigate", 1, 1, {900, 900, 0});
        }
        std::sort(actors.begin(), actors.end());
        CHECK(actors.size() >= 2 && foes.size() == 1 && others.size() == 1);
        foe = foes.at(0);
        foe_team = TA::container_of(*b, foe);
        other = others.at(0);
        CHECK(foe_team != objects::kNoObjectId && foe_team != foe);
        b->set_script_movement_lock(this, [this](Id) { return locked; });
        (void)b->add_order_replaced_listener([this](Id id) { replaced.push_back(id); });
        b->set_formation_leave([this](Id id) { ai.follow_drop({id}); });  // as BattleAi does
        for (int i = 0; i < 12; ++i) b->tick(*mode, rng(), serial_for, 0.0);
    }

    // `idle`: without the attack, which keeps a unit busy, and without a queue
    void occupy(bool idle) {
        if (!idle) CHECK(b->order_attack(*mode, 0, actors, foe_team, rng()) == R::None);
        for (const Id id : actors) {
            if (!idle) {
                Queued q;
                q.kind = Queued::Kind::Attack;
                q.target = other;
                TA::queue_order(*b, id, q);
            }
            if (bunker != objects::kNoObjectId) CHECK(TA::approach_garrison(*b, id, bunker));
        }
        CHECK(TA::abilities(*b).set_unit_ability_mode(actors, kHunt, true, b->frame()) == actors.size());
        replaced.clear();
        ai.dropped.clear();
    }

    // one letter per activity that `id` still does, '-' for one that is gone:
    // Hunt mode, effect ending on Move, Queue, Garrison entry, Team attack, land attack Block, combat Order,
    // automatic tArget, attack goaL, Formation
    std::string doing(Id id) const {
        const auto& combat = b->combat();
        bool queued = false;
        for (const auto& q : b->queued_orders(id)) queued = queued || (q.kind == Queued::Kind::Attack && q.target == other);
        const std::pair<char, bool> all[] = {
            {'H', b->abilities().is_active(id, kHunt)},
            {'M', b->abilities().special_applied(id, name_crc("EndsOnMove"))},
            {'Q', queued},
            {'G', bunker != objects::kNoObjectId && b->garrison().pending_holder(id) == bunker},
            {'T', TA::attacks_team(*b, id, foe_team)},
            {'B', TA::has_attack_block(*b, id, foe_team)},
            {'O', combat.ordered_target(id) == foe},
            {'A', combat.auto_target(id) != objects::kNoObjectId},
            {'L', combat.attack_goal(id) == foe},
            {'F', TA::formation_names(*b, id, foe) || TA::formation_names(*b, id, foe_team)},
        };
        std::string s;
        for (const auto& [c, on] : all) s += on ? c : '-';
        return s;
    }
};

commands::EventData lua_order(lua::LuaOrder order, const std::vector<Id>& units, Id target, float x, float y, uint32_t arg = 0) {
    std::vector<uint32_t> wire(units.begin(), units.end());
    return *ai::tactical::tf_group_order_event(lua::kLuaOrderSubtype + static_cast<uint32_t>(order), wire, target, x, y, 0.0f, arg);
}

std::vector<uint32_t> wire(const std::vector<Id>& ids) { return {ids.begin(), ids.end()}; }

std::vector<Id> first(World& w) { return {w.actors[0]}; }

commands::EventData ai_move(const std::vector<Id>& units) {
    commands::EventData e(commands::EventType::MoveToPositionFacing);
    e.set_ids("units", wire(units));
    e.set_f("x", 900.0f);
    e.set_f("y", 900.0f);
    return e;
}

R by_ai(World& w, const commands::EventData& e) { return w.b->apply_order(*w.mode, 0, e, {}, w.rng(), &w.ai); }

Queued queued(Queued::Kind kind, Id target, bool attack_move = false) {
    Queued q;
    q.kind = kind;
    q.target = target;
    q.x = q.y = 900.0f;
    q.attack_move = attack_move;
    return q;
}

R by_script(World& w, const commands::EventData& e) { return w.b->script_order(*w.mode, 0, e, w.rng(), &w.ai); }

R start(World& w, const Queued& q) {
    TA::start_queued(*w.b, *w.mode, w.actors[0], q, w.rng());
    return R::None;
}

// The orders every kind of unit takes. `left` and `signals` come from the caller's table, in this order.
struct Order {
    const char* name;
    std::function<R(World&)> issue;
    bool idle = false, locked = false, land_only = false;
};

std::vector<Order> orders() {
    using K = Queued::Kind;
    using L = lua::LuaOrder;
    const auto move = [](bool attack_move, bool queue) {
        return [=](World& w) { return w.b->order_move(*w.mode, 0, w.actors, 900, 900, w.rng(), mv::kNoFacing, attack_move, queue); };
    };
    const auto move_to = [](bool queue) {
        return [=](World& w) { return w.b->order_move_to_object(*w.mode, 0, w.actors, w.other, w.rng(), false, queue); };
    };
    const auto attack = [](bool queue) {
        return [=](World& w) { return w.b->order_attack(*w.mode, 0, w.actors, w.other, w.rng(), -1, queue); };
    };
    const auto face = [](World& w) { return w.b->order_facing(*w.mode, 0, w.actors, 90.0f, w.rng()); };
    const auto lua_at = [](L order, bool one) {
        return [=](World& w) { return by_ai(w, lua_order(order, one ? first(w) : w.actors, objects::kNoObjectId, 900, 900)); };
    };
    const auto lua_on = [](L order, bool one, uint32_t arg) {
        return [=](World& w) { return by_ai(w, lua_order(order, one ? first(w) : w.actors, w.other, 0, 0, arg)); };
    };
    return {
        {"move", move(false, false)},
        {"move, locked unit", move(false, false), false, true},
        {"move, queued", move(false, true)},
        {"move, queued on an idle unit", move(false, true), true},
        {"attack-move", move(true, false)},
        {"attack-move, queued", move(true, true)},
        {"attack-move, queued on an idle unit", move(true, true), true},
        {"move to object", move_to(false)},
        {"move to object, queued", move_to(true)},
        {"move to object, queued on an idle unit", move_to(true), true},
        {"attack", attack(false)},
        {"attack, locked unit", attack(false), false, true},
        {"attack, queued", attack(true)},
        {"attack, queued on an idle unit", attack(true), true},
        {"face", face},
        {"face, locked unit", face, false, true},
        {"stop", [](World& w) { return w.b->order_stop(*w.mode, 0, w.actors); }},
        {"queue starts a move", [](World& w) { return start(w, queued(K::Move, objects::kNoObjectId)); }},
        {"queue starts an attack-move", [](World& w) { return start(w, queued(K::Move, objects::kNoObjectId, true)); }},
        {"queue starts a move to object", [](World& w) { return start(w, queued(K::MoveToObject, w.other)); }},
        {"queue starts an attack", [](World& w) { return start(w, queued(K::Attack, w.other)); }},
        {"garrison", [](World& w) { return w.b->order_garrison(*w.mode, 0, w.actors, w.bunker, w.rng()); }, false, false, true},
        {"leave garrison", [](World& w) { return w.b->order_leave_garrison(*w.mode, 0, w.actors); }, false, false, true},
        {"ability command",
         [](World& w) {
             commands::EventData e(commands::EventType::SetAbilityAutofire);
             e.set_ids("units", wire(w.actors)).set("ability", kHunt).set("on", 0);
             return w.b->apply_order(*w.mode, 0, e, {}, w.rng());
         }},
        {"stop and hold by an ability", [](World& w) { return TA::stop_hold(*w.b, *w.mode, w.actors[0]) ? R::None : R::NotAllowed; }},
        {"AI move", [](World& w) { return by_ai(w, ai_move(w.actors)); }},
        {"AI move, locked unit", [](World& w) { return by_ai(w, ai_move(w.actors)); }, false, true},
        {"AI move to object", [](World& w) { return by_ai(w, ev::move_to_object(static_cast<uint32_t>(w.other), wire(first(w)))); }},
        {"AI move to object, group", [](World& w) { return by_ai(w, ev::move_to_object(static_cast<uint32_t>(w.other), wire(w.actors))); }},
        {"AI attack", [](World& w) { return by_ai(w, ev::attack(static_cast<uint32_t>(w.other), wire(w.actors))); }},
        {"AI face",
         [](World& w) {
             commands::EventData e(commands::EventType::Facing);
             e.set_ids("units", wire(w.actors)).set_f("angle", 90.0f);
             return by_ai(w, e);
         }},
        {"Lua Stop", lua_at(L::Stop, false)},
        {"Lua Move_To", lua_at(L::MoveTo, true)},
        {"Lua Move_To, group", lua_at(L::MoveTo, false)},
        {"Lua Move_To, locked group", lua_at(L::MoveTo, false), false, true},
        {"Lua Move_To object", lua_on(L::MoveTo, true, 0)},
        {"Lua Attack_Move", lua_at(L::AttackMove, true)},
        {"Lua Attack_Move, group", lua_at(L::AttackMove, false)},
        {"Lua Attack_Move object", lua_on(L::AttackMove, true, 0)},
        {"task force Attack_Move object", lua_on(L::AttackMove, false, ai::tactical::kTfAttackMoveIssueAttack)},
        {"Lua Guard_Target point", lua_at(L::Guard, false)},
        {"Lua Guard_Target object", lua_on(L::Guard, true, 0)},
        {"script Move_To", [](World& w) { return by_script(w, lua_order(L::MoveTo, first(w), objects::kNoObjectId, 900, 900)); }},
        {"script Move_To object",
         [](World& w) { return by_script(w, ev::move_to_object(static_cast<uint32_t>(w.other), wire(first(w)))); }},
        {"script Attack_Move", [](World& w) { return by_script(w, lua_order(L::AttackMove, first(w), objects::kNoObjectId, 900, 900)); }},
        {"script Guard_Target object", [](World& w) { return by_script(w, lua_order(L::Guard, first(w), w.other, 0, 0)); }},
        {"script Stop", [](World& w) { return by_script(w, lua_order(L::Stop, first(w), objects::kNoObjectId, 0, 0)); }},
    };
}

struct Result {
    const char* order;
    const char* left;     // World::doing after the order
    const char* signals;  // R: signal 0xb raised, F: the AI's object follow dropped
};

// What each order leaves. A row that changes here is a change in behaviour.
// The units hunt, and a unit whose HUNT ends leaves its follow (#539), so an order that only waits can show F as well.
const std::vector<Result> on_land = {
    {"move", "----------", "RF"},
    {"move, locked unit", "--QG--O-LF", "F"},
    {"move, queued", "--QG--O-LF", "F"},
    {"move, queued on an idle unit", "----------", "RF"},
    {"attack-move", "------O---", "RF"},
    {"attack-move, queued", "--QG--O-LF", "F"},
    {"attack-move, queued on an idle unit", "----------", "RF"},
    {"move to object", "----------", "RF"},
    {"move to object, queued", "HMQGTBO-LF", ""},
    {"move to object, queued on an idle unit", "HM--------", "RF"},
    {"attack", "-M----O---", "RF"},
    {"attack, locked unit", "-M----O--F", "RF"},
    {"attack, queued", "-MQG--O-LF", "F"},
    {"attack, queued on an idle unit", "-M--------", "RF"},
    {"face", "-MQ---O-L-", "RF"},
    {"face, locked unit", "-MQG--O-LF", "F"},
    {"stop", "HM--------", "F"},
    {"queue starts a move", "HM--------", "F"},
    {"queue starts an attack-move", "HM----O---", "F"},
    {"queue starts a move to object", "HM--------", "F"},
    {"queue starts an attack", "HM--T-O---", "F"},
    {"garrison", "HM-G------", "RF"},
    {"leave garrison", "HMQ-TBO-LF", "R"},
    {"ability command", "HM-GTBO-LF", ""},
    {"stop and hold by an ability", "HMQG--O-LF", "F"},
    {"AI move", "H-Q-------", "F"},
    {"AI move, locked unit", "HMQGTBO-LF", ""},
    {"AI move to object", "H-Q-------", "F"},
    {"AI move to object, group", "H-Q-------", "F"},
    {"AI attack", "HMQ---O---", "F"},
    {"AI face", "-MQ---O-L-", "RF"},
    {"Lua Stop", "HMQ-------", "F"},
    {"Lua Move_To", "H-Q-------", "F"},
    {"Lua Move_To, group", "H-Q-------", "F"},
    {"Lua Move_To, locked group", "H-QG--O--F", "F"},
    {"Lua Move_To object", "H-Q-------", "F"},
    {"Lua Attack_Move", "H-Q---O---", "F"},
    {"Lua Attack_Move, group", "H-Q---O---", "F"},
    {"Lua Attack_Move object", "HMQ---O---", "F"},
    {"task force Attack_Move object", "HMQ---O---", "F"},
    {"Lua Guard_Target point", "H-Q-------", "F"},
    {"Lua Guard_Target object", "HMQ-------", "F"},
    {"script Move_To", "----------", "RF"},
    {"script Move_To object", "----------", "RF"},
    {"script Attack_Move", "------O---", "RF"},
    {"script Guard_Target object", "-M--------", "RF"},
    {"script Stop", "HMQ-------", "RF"},
};

const std::vector<Result> space_ship = {
    {"move", "----------", "RF"},
    {"move, locked unit", "--Q---O-L-", "F"},
    {"move, queued", "--Q---O-L-", "F"},
    {"move, queued on an idle unit", "-------A--", "RF"},
    {"attack-move", "------O---", "RF"},
    {"attack-move, queued", "--Q---O-L-", "F"},
    {"attack-move, queued on an idle unit", "-------A--", "RF"},
    {"move to object", "----------", "RF"},
    {"move to object, queued", "HMQ-T-O-L-", ""},
    {"move to object, queued on an idle unit", "HM-----A--", "RF"},
    {"attack", "-M--------", "RF"},
    {"attack, locked unit", "-M--------", "RF"},
    {"attack, queued", "-MQ---O-L-", "F"},
    {"attack, queued on an idle unit", "-M--------", "RF"},
    {"face", "-MQ---O---", "RF"},
    {"face, locked unit", "-MQ---O-L-", "F"},
    {"stop", "HM--------", "F"},
    {"queue starts a move", "HM--------", "F"},
    {"queue starts an attack-move", "HM----O---", "F"},
    {"queue starts a move to object", "HM--------", "F"},
    {"queue starts an attack", "HM--T-----", "F"},
    {"ability command", "HM--T-O-L-", ""},
    {"stop and hold by an ability", "HMQ---O-L-", "F"},
    {"AI move", "H-Q-------", "F"},
    {"AI move, locked unit", "HMQ-T-O-L-", ""},
    {"AI move to object", "H-Q-------", "F"},
    {"AI move to object, group", "H-Q-------", "F"},
    {"AI attack", "HMQ-------", "F"},
    {"AI face", "-MQ---O---", "RF"},
    {"Lua Stop", "HMQ-------", "F"},
    {"Lua Move_To", "H-Q-------", "F"},
    {"Lua Move_To, group", "H-Q-------", "F"},
    {"Lua Move_To, locked group", "H-Q---O---", "F"},
    {"Lua Move_To object", "H-Q-------", "F"},
    {"Lua Attack_Move", "H-Q---O---", "F"},
    {"Lua Attack_Move, group", "H-Q---O---", "F"},
    {"Lua Attack_Move object", "H-Q---O---", "F"},
    {"task force Attack_Move object", "H-Q---O---", "F"},
    {"Lua Guard_Target point", "H-Q-------", "F"},
    {"Lua Guard_Target object", "H-Q-------", "F"},
    {"script Move_To", "----------", "RF"},
    {"script Move_To object", "----------", "RF"},
    {"script Attack_Move", "------O---", "RF"},
    {"script Guard_Target object", "----------", "RF"},
    {"script Stop", "HMQ-------", "RF"},
};

const std::vector<Result> space_squadron = {
    {"move", "----------", "RF"},
    {"move, locked unit", "--Q---O-LF", "F"},
    {"move, queued", "--Q---O-LF", "F"},
    {"move, queued on an idle unit", "----------", "RF"},
    {"attack-move", "------O---", "RF"},
    {"attack-move, queued", "--Q---O-LF", "F"},
    {"attack-move, queued on an idle unit", "-------A--", "RF"},
    {"move to object", "----------", "RF"},
    {"move to object, queued", "HMQ-T-O-LF", ""},
    {"move to object, queued on an idle unit", "HM--------", "RF"},
    {"attack", "-M--------", "RF"},
    {"attack, locked unit", "-M-------F", "RF"},
    {"attack, queued", "-MQ---O-LF", "F"},
    {"attack, queued on an idle unit", "-M--------", "RF"},
    {"face", "-MQ---O---", "RF"},
    {"face, locked unit", "-MQ---O-LF", "F"},
    {"stop", "HM--------", "F"},
    {"queue starts a move", "HM--------", "F"},
    {"queue starts an attack-move", "HM----O---", "F"},
    {"queue starts a move to object", "HM--------", "F"},
    {"queue starts an attack", "HM--T-----", "F"},
    {"ability command", "HM--T-O-LF", ""},
    {"stop and hold by an ability", "HMQ---O-LF", "F"},
    {"AI move", "H-Q-------", "F"},
    {"AI move, locked unit", "HMQ-T-O-LF", ""},
    {"AI move to object", "H-Q-------", "F"},
    {"AI move to object, group", "H-Q-------", "F"},
    {"AI attack", "HMQ-------", "F"},
    {"AI face", "-MQ---O---", "RF"},
    {"Lua Stop", "HMQ-------", "F"},
    {"Lua Move_To", "H-Q-------", "F"},
    {"Lua Move_To, group", "H-Q-------", "F"},
    {"Lua Move_To, locked group", "H-Q---O--F", "F"},
    {"Lua Move_To object", "H-Q-------", "F"},
    {"Lua Attack_Move", "H-Q---O---", "F"},
    {"Lua Attack_Move, group", "H-Q---O---", "F"},
    {"Lua Attack_Move object", "H-Q---O---", "F"},
    {"task force Attack_Move object", "H-Q---O---", "F"},
    {"Lua Guard_Target point", "H-Q-------", "F"},
    {"Lua Guard_Target object", "H-Q-------", "F"},
    {"script Move_To", "----------", "RF"},
    {"script Move_To object", "----------", "RF"},
    {"script Attack_Move", "------O---", "RF"},
    {"script Guard_Target object", "----------", "RF"},
    {"script Stop", "HMQ-------", "RF"},
};

void run(const Data& d, const char* world, bool land, bool squadron, const char* busy, const char* idle, const std::vector<Result>& results) {
    std::printf("%s\n", world);
    size_t checked = 0;
    for (const Order& order : orders()) {
        if (order.land_only && !land) continue;
        World w(d, land, squadron);
        w.occupy(order.idle);
        const std::string before = w.doing(w.actors[0]);
        if (before != (order.idle ? idle : busy)) std::printf("  before \"%s\"\n", before.c_str());
        CHECK(before == (order.idle ? idle : busy));
        w.locked = order.locked;
        CHECK(order.issue(w) == R::None);
        const std::string left = w.doing(w.actors[0]);
        std::string signals;
        const auto has = [&](const std::vector<Id>& v) { return std::find(v.begin(), v.end(), w.actors[0]) != v.end(); };
        if (has(w.replaced)) signals += 'R';
        if (has(w.ai.dropped)) signals += 'F';
        const auto want = std::find_if(results.begin(), results.end(), [&](const Result& r) { return std::string_view(r.order) == order.name; });
        CHECK(want != results.end());
        const bool ok = want != results.end() && left == want->left && signals == want->signals;
        checked += want != results.end();
        std::printf("  {\"%s\", \"%s\", \"%s\"},%s\n", order.name, left.c_str(), signals.c_str(), ok ? "" : "  // DIFFERS");
        CHECK(ok);
    }
    CHECK(checked == results.size());
}

// A unit on its way into a garrison gets another order: it stays out, whoever gave the order.
void garrison_entry(const Data& d) {
    std::printf("garrison entry\n");
    for (const Order& order : orders()) {
        if (order.idle || order.locked || std::string_view(order.name) == "garrison") continue;
        World w(d, true, false);
        CHECK(w.b->order_garrison(*w.mode, 0, w.actors, w.bunker, w.rng()) == R::None);
        CHECK(w.b->garrison().pending_holder(w.actors[0]) == w.bunker);
        CHECK(order.issue(w) == R::None);
        bool inside = false;
        for (int i = 0; i < 900 && !inside; ++i) {
            w.b->tick(*w.mode, w.rng(), serial_for, 0.0);
            inside = w.b->garrison_holder_of(w.actors[0]) != objects::kNoObjectId;
        }
        const std::string_view name = order.name;  // a queued order waits, and what an ability does is not an order
        const bool waits = name.ends_with(", queued") || name == "ability command" || name == "stop and hold by an ability";
        std::printf("  %-32s %s\n", order.name, inside ? "goes in" : "stays out");
        CHECK(inside == waits);
    }
}

}  // namespace

ALAMO_TEST_MAIN("alamo_sim_order_ends_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_temp_prefix = "alamo_sim_order_ends_tests";
    {
        const auto d = make_data({}, {.types = land_types});
        run(*d, "land", true, false, "HMQGTBO-LF", "HM-G------", on_land);
        garrison_entry(*d);
    }
    const auto d = make_data({.fighters = true}, {.types = space_types});
    run(*d, "space ship", false, false, "HMQ-T-O-L-", "HM-----A--", space_ship);
    run(*d, "space squadron", false, true, "HMQ-T-O-LF", "HM-----A--", space_squadron);
    return g_fail ? 1 : 0;
}
