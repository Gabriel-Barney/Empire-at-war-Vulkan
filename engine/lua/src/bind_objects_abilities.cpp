#include "bind_objects_internal.hpp"

namespace alamo::lua {

using namespace object_bindings;

namespace object_bindings {

// ---------------------------------------------------------------- abilities

// UnitAbilityType (legacy docs/re/OBJECT_TYPES.md §9.1.4), id = index.
constexpr std::string_view kAbilityNames[] = {
    "",                        "DEFEND",          "DEPLOY",          "INTERDICT",
    "HARASS",                  "BARRAGE",         "HUNT",            "SPREAD_OUT",
    "AFTERBURNER",             "TURBO",           "LURE",            "ROCKET_ATTACK",
    "AVOID_DANGER",            "FORCE_TELEKINESIS", "FORCE_WHIRLWIND", "FORCE_LIGHTNING",
    "FLAME_THROWER",           "JET_PACK",        "CAPTURE_VEHICLE", "TARGETED_INVULNERABILITY",
    "TARGETED_HACK",           "TARGETED_REPAIR", "STICKY_BOMB",     "AREA_EFFECT_STUN",
    "AREA_EFFECT_HEAL",        "AREA_EFFECT_CONVERT", "DISTRACT",    "CABLE_ATTACK",
    "FOW_REVEAL_PING",         "POWER_TO_WEAPONS", "TRACTOR_BEAM",   "ENERGY_WEAPON",
    "MISSILE_SHIELD",          "INVULNERABILITY", "LUCKY_SHOT",      "HARMONIC_BOMB",
    "UNTARGETED_STICKY_BOMB",  "CONCENTRATE_FIRE", "DEPLOY_TROOPERS", "SELF_DESTRUCT",
    "SPRINT",                  "ION_CANNON_SHOT", "WEAKEN_ENEMY",    "SPOILER_LOCK",
    "REPLENISH_WINGMEN",       "MAXIMUM_FIREPOWER", "EJECT_VEHICLE_THIEF", "FIRE_LOBBING_SUPERWEAPON",
    "STEALTH",                 "STUN",            "RADIOACTIVE_CONTAMINATE", "BERSERKER",
    "FORCE_SIGHT",             "SABER_THROW",     "FORCE_CLOAK",     "SUPER_LASER",
    "LASER_DEFENSE",           "FORCE_CONFUSE",   "LEECH_SHIELDS",   "TACTICAL_BRIBE",
    "SWAP_WEAPONS",            "CLUSTER_BOMB",    "FULL_SALVO",      "SENSOR_JAMMING",
    "PLACE_REMOTE_BOMB",       "DETONATE_REMOTE_BOMB", "INFECTION",  "PROXIMITY_MINES",
    "STIM_PACK",               "DRAIN_LIFE",      "BLAST",           "BUZZ_DROIDS",
    "SHIELD_FLARE",            "SUMMON",          "CORRUPT_SYSTEMS", "DEPLOY_SQUAD",
};
static_assert(std::size(kAbilityNames) == 76);

uint8_t ability_id(std::string_view name) { return unit_ability_id(name); }

// Unit ability ids of a type: the <Type> of every <Unit_Ability> in its Unit_Abilities_Data
// sub-object list, in list order.
std::vector<uint8_t> type_abilities(Call& c, TypeIndex t) {
    std::vector<uint8_t> out;
    const objects::GameObjectTypes* ty = types(c);
    if (!ty || t >= ty->raw().type_count()) return out;
    const objects::ObjectTypeDatabase& raw = ty->raw();
    const objects::FieldColumns& fc = raw.fields();
    for (const objects::FieldIndex sub : ty->sub_objects(t, objects::tags::Unit_Abilities_Data)) {
        for (objects::FieldIndex f = sub + 1; f < fc.size() && fc.depth[f] > fc.depth[sub]; ++f) {
            if (fc.parent[f] != sub || !ascii_iequals(raw.tag_name(f), "Type")) continue;
            const uint8_t id = ability_id(fc.text[f]);
            if (id != 0) out.push_back(id);
        }
    }
    return out;
}
bool has_ability(Call& c, ObjectHandle h, uint8_t id) {
    for (const uint8_t a : type_abilities(c, store(c)->type(h)))
        if (a == id) return true;
    return false;
}

// P4 lua: the campaign Black Market gate (ABILITIES_HARDPOINTS 2.4, Black_Market_Allows_Ability 0x39bbd0) on the
// stage-2 path (no S9 ability system for the object; with one, AbilitySystem::is_ready / the commands apply it): the
// type's first <Unit_Ability> of that Type with Must_Be_Bought_On_Black_Market = yes is blocked unless the owner bought
// an item listing its GUI_Activated_Ability_Name (GalacticSim::bm_allows_unit_ability, P4_SIM_SYSTEMS 1.5). Campaign
// scripts only (skirmish always passes); team containers are checked on their own type [port].
bool black_market_ok(Call& c, ObjectHandle h, uint8_t id) {
    if (!c.vm->host.campaign) return true;
    const objects::GameObjectTypes* ty = types(c);
    const TypeIndex t = store(c)->type(h);
    if (!ty || t >= ty->raw().type_count()) return true;
    const objects::ObjectTypeDatabase& raw = ty->raw();
    const objects::FieldColumns& fc = raw.fields();
    for (const objects::FieldIndex sub : ty->sub_objects(t, objects::tags::Unit_Abilities_Data)) {
        bool match = false, must = false;
        std::string_view name;
        for (objects::FieldIndex f = sub + 1; f < fc.size() && fc.depth[f] > fc.depth[sub]; ++f) {
            if (fc.parent[f] != sub) continue;
            const std::string_view tag = raw.tag_name(f);
            if (ascii_iequals(tag, "Type")) match = ability_id(fc.text[f]) == id;
            else if (ascii_iequals(tag, "Must_Be_Bought_On_Black_Market")) {
                const std::string_view v = ascii_trim(fc.text[f]);
                must = ascii_iequals(v, "yes") || ascii_iequals(v, "true") || v == "1";
            } else if (ascii_iequals(tag, "GUI_Activated_Ability_Name")) {
                name = ascii_trim(fc.text[f]);
            }
        }
        if (match) return detail::black_market_allows(c, store(c)->owner(h), name, must);
    }
    return true;
}

// L1/S4 wave 2a: the S9 AbilitySystem of a tactical host (object_bridge.hpp), when it knows the object.

#if ALAMO_LUA_HAVE_ABILITIES
AbilityAccess ability_system(Call& c, ObjectId id) {
    ObjectBridge* b = bridge(c);
    if (!b) return {};
    if (b->lane_abilities) {
        const LaneObject* o = b->lane_abilities->find(id);
        return o && o->abilities ? AbilityAccess(b, store(c)) : AbilityAccess();
    }
    return (b->abilities && b->abilities->has_object(id)) ? AbilityAccess(b->abilities, b) : AbilityAccess();
}
uint32_t ability_frame(Call& c) {
    const ObjectBridge* b = bridge(c);
    if (b && b->lane_abilities) return b->lane_abilities->frame;
    return (b && b->ability_frame) ? b->ability_frame() : c.vm->frame;
}
// Get_Hull / Get_Shield of a unit the battle's CombatSystem has: true and the value (the lane: its record).
bool combat_value(Call& c, ObjectId id, bool shield, float& out) {
    const ObjectBridge* b = bridge(c);
    if (!b) return false;
    if (b->lane_abilities) {
        const LaneObject* o = b->lane_abilities->find(id);
        if (!o || !o->combat) return false;
        out = shield ? o->shield : o->hull;
        return true;
    }
    if (!b->abilities) return false;
    const tactical::combat::CombatSystem& cs = b->abilities->combat();
    if (!cs.has_unit(id)) return false;
    out = shield ? cs.shield_fraction(id) : cs.script_hull(id);
    return true;
}
// Lane mode: true and the record's combat flag (Set_Targeting_Priorities); false: live.
bool lane_combat_unit(Call& c, ObjectId id, bool& unit) {
    const ObjectBridge* b = bridge(c);
    if (!b || !b->lane_abilities) return false;
    const LaneObject* o = b->lane_abilities->find(id);
    unit = o && o->combat;
    return true;
}
#endif

// ---------------------------------------------------------------- abilities

uint8_t ability_param(Call& c, int i) { return c.is_string(i) ? ability_id(c.string(i)) : uint8_t{0}; }

int m_has_ability(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Has_Ability -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("GameObjectWrapper::Has_Ability -- invalid type for ability 1. Expected string.");
    const uint8_t id = ability_param(c, 1);
#if ALAMO_LUA_HAVE_ABILITIES
    if (const AbilityAccess a = ability_system(c, c.self->id)) return push_bool(c, id != 0 && a->has_ability(c.self->id, id));
#endif
    return push_bool(c, id != 0 && has_ability(c, self_object(c), id));
}

const AbilityState* ability_state(Call& c, uint8_t id) {
    const ScriptObjectState& s = state_of(c, c.self->id);
    const auto it = s.abilities.find(id);
    return it == s.abilities.end() ? nullptr : &it->second;
}

// Is_Ability_Ready(name) (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Is_Ability_Ready) [H]: the argument count before the dead
// wrapper (nothing), then the type and the UnitAbilityType name (unknown: a script error); an object without the ability
// warns and answers false. S9: Can_Activate(obj, t, 1) or pending as a targeted ability (legacy docs/re/ABILITIES_HARDPOINTS.md §5,
// AbilitySystem::is_ready); without an ability system [port]: the Black Market gate, then not running.
int m_is_ability_ready(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Is_Ability_Ready -- invalid number of parameters.  Expected 1, got %d.", c.nargs);
    if (!detail::object_alive(*c.vm, *c.self)) return 0;
    if (!c.is_string(1)) return c.script_error_stop("GameObjectWrapper::Is_Ability_Ready -- invalid type for ability 1.  Expected string.");
    const uint8_t id = ability_param(c, 1);
    if (id == 0)
        return c.script_error_stop("GameObjectWrapper::Is_Ability_Ready -- unknown ability %s.", std::string(c.string(1)).c_str());
    auto lacks = [&c] {
        const std::string type = ascii_upper(object_type_name(c, self_object(c)));
        c.script_warning("GameObjectWrapper::Is_Ability_Ready -- Object %s does not have ability %s.", type.c_str(),
                         std::string(c.string(1)).c_str());
        return push_bool(c, false);
    };
#if ALAMO_LUA_HAVE_ABILITIES
    if (const AbilityAccess a = ability_system(c, c.self->id)) {
        if (!a->has_ability(c.self->id, id)) return lacks();
        return push_bool(c, a->is_ready(c.self->id, id, ability_frame(c)));
    }
#endif
    if (!has_ability(c, self_object(c), id)) return lacks();
    if (!black_market_ok(c, self_object(c), id)) return push_bool(c, false);  // P4 lua (0x57b580)
    const AbilityState* a = ability_state(c, id);
    return push_bool(c, !(a && a->active));
}

int m_is_ability_active(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Is_Ability_Active -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("GameObjectWrapper::Is_Ability_Active -- invalid type for parameter 1. Expected string.");
#if ALAMO_LUA_HAVE_ABILITIES
    if (const AbilityAccess a = ability_system(c, c.self->id)) {
        const uint8_t id = ability_param(c, 1);
        return push_bool(c, id != 0 && a->is_active(c.self->id, id));
    }
#endif
    const AbilityState* a = ability_state(c, ability_param(c, 1));
    return push_bool(c, a && a->active);
}

int m_is_ability_autofire(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Is_Ability_Autofire -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    if (!c.is_string(1))
        return c.script_error_stop("GameObjectWrapper::Set_Single_Ability_Autofire -- invalid type for parameter 1. Expected string.");
#if ALAMO_LUA_HAVE_ABILITIES
    if (const AbilityAccess a = ability_system(c, c.self->id)) {
        const uint8_t id = ability_param(c, 1);
        return push_bool(c, id != 0 && a->is_autofire(c.self->id, id));
    }
#endif
    const AbilityState* a = ability_state(c, ability_param(c, 1));
    return push_bool(c, a && a->autofire);
}

// Autofire setters write the slot byte directly (§5, 0x3a78b0); without an ability system: script state +
// the SetAbilityAutofire event on the direct path.
void set_autofire(Call& c, uint8_t id, bool on) {
#if ALAMO_LUA_HAVE_ABILITIES
    if (const AbilityAccess a = ability_system(c, c.self->id)) {
        const ObjectId self[] = {c.self->id};
        a->set_autofire(self, id, on);
        return;
    }
#endif
    if (ScriptObjectState* s = edit_self(c)) s->abilities[id].autofire = on;
    issue(c, self_object(c), ev_autofire(c.self->id, id, on));
}

int m_set_single_ability_autofire(Call& c) {
    if (c.nargs != 2)
        return c.script_error_stop("GameObjectWrapper::Set_Single_Ability_Autofire -- invalid number of parameters. Expected 2, got %d.", c.nargs);
    if (!c.is_string(1))
        return c.script_error_stop("GameObjectWrapper::Set_Single_Ability_Autofire -- invalid type for ability 1. Expected string.");
    if (!is_bool(c, 2))
        return c.script_error_stop("GameObjectWrapper::Set_Single_Ability_Autofire -- invalid type for parameter 2. Expected bool.");
    const uint8_t id = ability_param(c, 1);
    if (id == 0) return 0;
    set_autofire(c, id, to_bool(c, 2));
    return 0;
}

// Activate_Ability argument families: the second switch of 0x570a50 (AI_TACTICAL §7.3.3 part 6; the
// argument kinds per id, CU8K_T04_COORDINATOR_TRACES "Which check ends the script", table "Per ability") [H].
//   Toggle         1 3 7 9 11 29 32 33 39 40 43 48 52 54 56 60 62 63 65 68 69 70, 2 DEPLOY (and ids the table does not
//                  list [inferred]): a bool, its value = mode on / off;
//   ModeOnTeam     6 HUNT, 10 LURE, 12 AVOID_DANGER: a bool, value ignored (mode on), to the unit's team container;
//   ModeOn         14 23 24 25 35 36 38 44 46 49 57 61 72: anything (not read);
//   ModePosition   5 26 28 42, JetPack 17, DummyPosition 50 67 71 73 74: a position source (live object, AI target with a
//                  target, task force, PositionWrapper);
//   Object         13 15 ... 66, TargetedInvulnerability 19: a GameObjectWrapper or AITargetLocationWrapper;
//   Unsupported    4 HARASS, 8 AFTERBURNER, 47 FIRE_LOBBING_SUPERWEAPON, 75 DEPLOY_SQUAD, 76: always an error.
// Used by both the S9 path and the stage-2 path of Activate_Ability.
enum class AbilityArg : uint8_t { Toggle, Object, DummyPosition, ModeOn, ModePosition, JetPack, TargetedInvulnerability, ModeOnTeam, Unsupported };
AbilityArg ability_arg_family(uint8_t t) {
    static constexpr uint8_t kObject[] = {13, 15, 16, 18, 20, 21, 22, 27, 30, 31, 34, 37, 41, 45, 51, 53, 55, 58, 59, 64, 66};
    static constexpr uint8_t kDummy[] = {50, 67, 71, 73, 74};
    static constexpr uint8_t kModeOn[] = {14, 23, 24, 25, 35, 36, 38, 44, 46, 49, 57, 61, 72};
    static constexpr uint8_t kModePosition[] = {5, 26, 28, 42};
    static constexpr uint8_t kModeOnTeam[] = {6, 10, 12};
    static constexpr uint8_t kUnsupported[] = {4, 8, 47, 75, 76};
    if (t == 17) return AbilityArg::JetPack;
    if (t == 19) return AbilityArg::TargetedInvulnerability;
    for (const uint8_t x : kObject)
        if (x == t) return AbilityArg::Object;
    for (const uint8_t x : kDummy)
        if (x == t) return AbilityArg::DummyPosition;
    for (const uint8_t x : kModeOn)
        if (x == t) return AbilityArg::ModeOn;
    for (const uint8_t x : kModePosition)
        if (x == t) return AbilityArg::ModePosition;
    for (const uint8_t x : kModeOnTeam)
        if (x == t) return AbilityArg::ModeOnTeam;
    for (const uint8_t x : kUnsupported)
        if (x == t) return AbilityArg::Unsupported;
    return AbilityArg::Toggle;  // the bool list, DEPLOY, and types the table does not list [inferred]
}
// argument 2 read for `family`. Wrong = the kind the ability does not take (a script error once the gates have
// passed); DeadTarget = an object-target id given a dead object or an AI target without an object (a warning, nil).
enum class AbilityArgCheck : uint8_t { Ok, Wrong, DeadTarget };
struct AbilityArgValue {
    bool on = true;                           // Toggle: the bool; every other family: mode on
    ObjectId target = objects::kNoObjectId;   // the object argument (object ids, 19; a position family given an object)
    Vec3 p{};
    bool has_point = false;
};
AbilityArgCheck ability_argument(Call& c, AbilityArg family, AbilityArgValue& out) {
    switch (family) {
        case AbilityArg::Toggle:
        case AbilityArg::ModeOnTeam:
            if (!is_bool(c, 2)) return AbilityArgCheck::Wrong;
            out.on = family == AbilityArg::Toggle ? to_bool(c, 2) : true;  // 6 / 10 / 12: the value is ignored
            return AbilityArgCheck::Ok;
        case AbilityArg::ModeOn:
            return AbilityArgCheck::Ok;
        case AbilityArg::Object:
        case AbilityArg::TargetedInvulnerability: {
            if (const Ud* o = c.userdata(2, detail::cls_game_object())) {
                if (!detail::object_alive(*c.vm, *o)) return AbilityArgCheck::DeadTarget;
                const ObjectHandle h = detail::object_handle(*o);
                out.target = store(c)->id(h);
                out.p = store(c)->position(h);
                out.has_point = true;
                return AbilityArgCheck::Ok;
            }
            const detail::AiTargetArg t = detail::ai_target_arg(c, 2);
            if (!t.is_target) return AbilityArgCheck::Wrong;  // a position, a task force, a bool, nil, ...
            if (t.dead || !t.object) return AbilityArgCheck::DeadTarget;
            out.target = store(c)->id(t.object);
            out.p = t.position;
            out.has_point = true;
            return AbilityArgCheck::Ok;
        }
        case AbilityArg::DummyPosition:
        case AbilityArg::JetPack:
        case AbilityArg::ModePosition: {
            ObjectHandle th{};
            if (position_arg(c, 2, out.p, &th) != PosArg::Ok) return AbilityArgCheck::Wrong;  // a dead object too
            if (th) out.target = store(c)->id(th);
            out.has_point = true;
            return AbilityArgCheck::Ok;
        }
        case AbilityArg::Unsupported:
            break;
    }
    return AbilityArgCheck::Wrong;
}
// The script error for a wrong argument kind / an unsupported id (0x248190: the script ends; no value).
int ability_argument_error(Call& c, AbilityArg family, const std::string& name) {
    if (family == AbilityArg::Unsupported)
        return c.script_error_stop("GameObjectWrapper::Activate_Ability -- unsupported unit ability %s.", name.c_str());
    const char* want = (family == AbilityArg::Toggle || family == AbilityArg::ModeOnTeam) ? "a bool"
                       : (family == AbilityArg::Object || family == AbilityArg::TargetedInvulnerability) ? "a target object"
                                                                                                         : "a target position";
    return c.script_error_stop("GameObjectWrapper::Activate_Ability -- invalid type for parameter 2.  Ability %s expects %s.",
                               name.c_str(), want);
}
int ability_dead_target(Call& c) {
    c.script_warning("GameObjectWrapper::Activate_Ability -- target object is already dead.");
    return push_nil(c);
}
#if ALAMO_LUA_HAVE_ABILITIES
// S7 t31 (§7.3.3 item 1): the ids whose Activate_Ability raises signal 0xb on the unit and each TEAM member before executing.
bool ability_raises_order_replaced(uint8_t t) {
    static constexpr uint8_t kIds[] = {2,  3,  5,  6,  13, 15, 16, 17, 18, 20, 21, 22, 27, 31, 32, 34, 37, 38,
                                       39, 41, 45, 46, 50, 51, 52, 53, 55, 58, 59, 64, 66, 67, 69, 71, 73, 74};
    for (const uint8_t x : kIds)
        if (x == t) return true;
    return false;
}
// S7 t26 (AI_TACTICAL §7.3.3 item 1, second switch of 0x570a50 [H]): when Activate_Ability returns a block.
enum class AbilityBlockRule : uint8_t { Never, Accepted, Always, JumpStarted };
AbilityBlockRule ability_block_rule(uint8_t t) {
    static constexpr uint8_t kAccepted[] = {13, 15, 16, 18, 20, 21, 22, 27, 30, 31, 34, 37, 41, 45, 51, 53, 55, 58, 59, 64, 66};
    static constexpr uint8_t kAlways[] = {2, 50, 67, 71, 73, 74};
    if (t == 17) return AbilityBlockRule::JumpStarted;
    for (const uint8_t x : kAccepted)
        if (x == t) return AbilityBlockRule::Accepted;
    for (const uint8_t x : kAlways)
        if (x == t) return AbilityBlockRule::Always;
    return AbilityBlockRule::Never;
}
#endif

// Activate_Ability(name, on | target object | target position) -> BlockingStatus.
// cu8l t04 (CU8K_T04_COORDINATOR_TRACES "Which check ends the script", LUA_API Activate_Ability row) [H], the checks of
// 0x570a50 in order: argument count != 2 (a Lua nil counts as present) -> script error; argument 1 not a string or an
// unknown name -> script error; the unit lacks the ability -> warning "Object %s does not have ability %s", nil; not ready
// / Can_Activate false -> nil without reading the argument; then argument 2 by family (ability_arg_family): a wrong kind,
// or an unsupported id (4 8 47 75 76), is a script error (the script ends at the end of the service pass; no value);
// a dead target object of an object id is a warning, nil. Script errors use Call::script_error_stop.
// With the S9 ability system (executed at once, §2.9; S7 t32 dispatch, AI_TACTICAL §7.3.3 part 6): toggle family ->
// SetUnitAbilityMode(t, on); object family -> command 40 (targeted_ability); 50 67 71 73 74 -> a Dummy_Barrage_Target at
// the position (spawn_ability_target; an object argument gives its position [M]), then the command-40 path on it [without
// the hook: the event below]; 14 23 ... 72 -> 43 mode on, the argument ignored; 5 26 28 42 -> 43 mode on (target object
// if any); 6 10 12 -> 43 mode on for the team container (or the unit); 17 JET_PACK -> 43 with the position [port: the
// AbilitySystem takes the point as a Dummy_Barrage_Target object, h_jet_pack reads its position]; 19
// TARGETED_INVULNERABILITY -> 43 mode on with the target object (not command 40).
// Otherwise: SetUnitAbilityMode on the direct path (legacy docs/re/COMMANDS.md §2.2 / §5).
// S7 t15 A1 (MOVEMENT §3.1.1 step 6, ABILITIES_HARDPOINTS §2.6): on the S9 path the BlockingStatus is an AbilityBlockStatus
// (pending count 1, push_ability_block) that finishes on the unit's next signal 0x29 ("unit ability finished"), 0xb (a new
// order replaces its order, ObjectBridge::order_replaced) or its death / removal (0x10); no timeout. S7 t26 (AI_TACTICAL
// §7.3.3 items 1-2): the block exists only when 0x570a50 answers true (ability_block_rule); a gate refusal (not the
// unit's, not ready, dead target argument, DEPLOY already in the requested state) and the "never" families answer nil;
// the script errors answer nothing.
// *activated (task-force Activate_Ability, bind_ai.cpp): that true result (the task force counts the unit; the others get
// Unit_Ability_Finished queued at once).
int push_ability_block(Call& c, ObjectId object) {
    ObjectBridge* b = bridge(c);
    if (!b) return push_block(c, object, 0);  // no bridge: nothing reports the signal -> finished
    Ud u;
    u.cls = cls_blocking();
    u.id = object;
    u.value = b->watch_ability(object);
    u.reserved = detail::kBlockAbility;
    detail::push_engine_userdata(c.L, u);
    return 1;
}
int activate_ability(Call& c, bool* activated) {
    if (activated) *activated = false;
    // P4 lua: in a galactic script the Ground_Activated hero trigger (Activate_Ability_Galactic 0x570670,
    // P4_SIM_SYSTEMS 6.1) through the players family; returns nothing (L1P4_LUA_GAPS 1.2 item 4).
    if (detail::galactic_activate_ability(c)) return 0;
    // the count and name checks (errors; the port's earlier no-name / one-argument forms are gone).
    if (c.nargs != 2)
        return c.script_error_stop("GameObjectWrapper::Activate_Ability -- invalid number of parameters.  Expected 2, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("GameObjectWrapper::Activate_Ability -- invalid type for ability 1.  Expected string.");
    const std::string name(c.string(1));
    const uint8_t id = ability_param(c, 1);
    if (id == 0) return c.script_error_stop("GameObjectWrapper::Activate_Ability -- unknown ability %s.", name.c_str());
    const ObjectHandle self = self_object(c);
    auto lacks_ability = [&c, &self, &name] {
        const std::string type(object_type_name(c, self));
        c.script_warning("GameObjectWrapper::Activate_Ability -- Object %s does not have ability %s.", type.c_str(), name.c_str());
    };
    const AbilityArg family = ability_arg_family(id);
    AbilityArgValue arg;
#if ALAMO_LUA_HAVE_ABILITIES
    if (const AbilityAccess a = ability_system(c, c.self->id)) {
        if (!a->has_ability(c.self->id, id)) {  // 0x3986b0: a warning, nil
            lacks_ability();
            return push_nil(c);
        }
        const uint32_t frame = ability_frame(c);
        const ObjectId users[] = {c.self->id};
        const bool gates = a->is_ready(c.self->id, id, frame) && a->can_activate(c.self->id, id, true, true, frame);
        // the argument is read only after the readiness gates (0x39bbd0, 0x39b480): a gate refusal answers nil
        // whatever the argument. [port] DEPLOY keeps the S7 t26 exception (it executes past the gates), so its argument
        // is always checked. An argument that passes is executed as before even when the gates refuse (the S9 command
        // refuses it itself).
        const bool checked = gates || id == ab::kDeploy;
        const AbilityArgCheck kind = ability_argument(c, family, arg);
        if (kind != AbilityArgCheck::Ok) {
            if (!checked) return push_nil(c);
            if (kind == AbilityArgCheck::DeadTarget) return ability_dead_target(c);
            return ability_argument_error(c, family, name);
        }
        // S7 t26 (§7.3.3 item 1): DEPLOY executes only when the requested state differs from the current one; equal -> nil.
        if (id == ab::kDeploy && a->is_active(c.self->id, id) == arg.on) return push_nil(c);
        // S7 t31 (§7.3.3 item 1): after the gates, before executing, the listed ids raise signal 0xb on the unit and on each
        // member of its TEAM (0x220ed0); the block subscribes afterwards, so it never sees this one.
        if (ability_raises_order_replaced(id) && (id == ab::kDeploy || gates)) {
            ObjectBridge* b = bridge(c);
            std::vector<ObjectId> raised{c.self->id};
            for (const ObjectHandle m : contents_of(c, self))
                if (store(c)->exists(m)) raised.push_back(store(c)->id(m));
            if (a.lane()) {  // raised on the battle when the write is applied
                LaneWrite w;
                w.op = LaneWriteOp::OrderReplaced;
                w.owner = store(c)->owner(self);
                w.ids = raised;
                if (b->lane_write) b->lane_write(w);
                raised.clear();
            }
            for (const ObjectId r : raised) {
                if (b && b->raise_order_replaced) {
                    b->raise_order_replaced(r);
                } else if (b) {
                    b->order_replaced(r);
                    const ObjectHandle team = container_of(c, store(c)->find(r));
                    if (team && store(c)->id(team) != r) b->order_replaced(store(c)->id(team));
                }
            }
        }
        const bool jump_ready = family == AbilityArg::JetPack && a->is_ready(c.self->id, id, frame);
        uint32_t accepted = 0;
        switch (family) {
            case AbilityArg::Object:
                accepted = a->targeted_ability(users, id, arg.target, -1, frame);
                break;
            case AbilityArg::DummyPosition:
            case AbilityArg::JetPack: {
                const ObjectBridge* b = bridge(c);
                if (b && (b->spawn_ability_target || a.lane())) {
                    bool spawned = true;
                    accepted = a->dummy_ability(users, id, family == AbilityArg::JetPack, arg.p, store(c)->owner(self), frame, spawned);
                    break;
                }
                if (activated) *activated = true;  // [port] the event path: accepted by the pipeline
                return issue_and_block(c, ev_ability_mode(c.self->id, id, true, arg.target, arg.p));
            }
            case AbilityArg::ModeOn:  // the argument ignored: mode on, no position, no target
                accepted = a->set_unit_ability_mode(users, id, true, frame);
                break;
            case AbilityArg::ModeOnTeam: {
                // 6 / 10 / 12 always switch the mode on, on the unit's team container when it is a team member
                // (obj +0x348 != -1), else on the unit; no target.
                const ObjectId team = a->container_of(c.self->id);
                const ObjectId to[] = {team != objects::kNoObjectId ? team : c.self->id};
                accepted = a->set_unit_ability_mode(to, id, true, frame);
                break;
            }
            case AbilityArg::ModePosition:
            case AbilityArg::TargetedInvulnerability:  // 43 mode on with the object (its position + id)
                accepted = a->set_unit_ability_mode(users, id, true, frame, arg.target);
                break;
            case AbilityArg::Toggle:
                accepted = a->set_unit_ability_mode(users, id, arg.on, frame);
                break;
            case AbilityArg::Unsupported:  // refused by ability_argument above
                break;
        }
        // S7 t26 (§7.3.3 item 1): whether 0x570a50 answers true (a block; the task force counts the unit) depends on the
        // family: DEPLOY always once executed; the object-target ids when the pending ability was stored (accepted);
        // JET_PACK when the jump started [port: the ability went from ready to its countdown in this call - h_jet_pack
        // starts it only once the jump's move orders are out]; the Dummy_Barrage_Target ids 50 67 71 73 74 always once the
        // gates passed; every other ability nil, even on success.
        bool block = false;
        switch (ability_block_rule(id)) {
            case AbilityBlockRule::Always: block = id == ab::kDeploy || gates; break;
            case AbilityBlockRule::Accepted: block = accepted > 0; break;
            case AbilityBlockRule::JumpStarted:  // the lane predicts the jump started
                block = jump_ready && accepted > 0 && (a.lane() || !a->is_ready(c.self->id, id, frame));
                break;
            case AbilityBlockRule::Never: break;
        }
        if (activated) *activated = block;
        return block ? push_ability_block(c, c.self->id) : push_nil(c);
    }
#endif
    // Stage-2 path (no S9 system for the unit): ownership is the type's list (warning; the port keeps its finished
    // block), no readiness gate, then the cu8l t04 argument checks. [port] 6 / 10 / 12 go to the unit itself here (no TEAM
    // membership without the S9 system).
    if (!has_ability(c, self, id)) {
        lacks_ability();
        return push_block(c, c.self->id, 0);
    }
    if (!black_market_ok(c, self, id)) return push_block(c, c.self->id, 0);  // P4 lua: BM gate (0x570a50)
    const AbilityArgCheck kind = ability_argument(c, family, arg);
    if (kind == AbilityArgCheck::DeadTarget) return ability_dead_target(c);
    if (kind != AbilityArgCheck::Ok) return ability_argument_error(c, family, name);
    if (ScriptObjectState* s = edit_self(c)) s->abilities[id].active = arg.on;
    if (activated) *activated = true;
    return issue_and_block(c, ev_ability_mode(c.self->id, id, arg.on, arg.target, arg.p));
}
int m_activate_ability(Call& c) { return activate_ability(c, nullptr); }

// Force_Ability_Recharge(name [, seconds]): without seconds the recharge starts (§2.6); with seconds
// counter = maximum = int(FPS x s), phase unchanged (§5). No ability system: nothing to recharge.
int m_force_ability_recharge(Call& c) {
    if (c.nargs < 1 || c.nargs > 2)
        return c.script_error_stop("GameObjectWrapper::Force_Ability_Recharge -- invalid number of parameters. Expected 1 or 2, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("GameObjectWrapper::Force_Ability_Recharge -- invalid type for parameter 1. Expected string.");
    if (c.nargs == 2 && !c.is_number(2))
        return c.script_error_stop("GameObjectWrapper::Force_Ability_Recharge -- invalid type for parameter 2. Expected number.");
#if ALAMO_LUA_HAVE_ABILITIES
    if (const AbilityAccess a = ability_system(c, c.self->id)) {
        const uint8_t id = ability_param(c, 1);
        if (id != 0 && a->has_ability(c.self->id, id))
            a->force_recharge(c.self->id, id, c.nargs == 2 ? static_cast<float>(c.number(2)) : -1.0f);
    }
#endif
    return 0;
}

// Reset_Ability_Counter() (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Reset_Ability_Counter) [H]: the arguments are never read; for
// every ability id whose counter is not zero, counter = maximum = 1 frame (AbilitySystem::reset_counters), so every
// running recharge ends on the next frame. Without an ability system: nothing.
int m_reset_ability_counter(Call& c) {
#if ALAMO_LUA_HAVE_ABILITIES
    if (const AbilityAccess a = ability_system(c, c.self->id)) a->reset_counters(c.self->id);
#else
    (void)c;
#endif
    return 0;
}

// Is_Under_Effects_Of_Ability(name) (L1/S4 wave 2b, legacy docs/re/SCRIPT_GAPS.md §2.1 [H]; replaces the wave-2a [inferred]
// mapping): only two abilities are supported - TRACTOR_BEAM (30): the victim's tractor flag (CD +0x132, S9
// tractored); ION_CANNON_SHOT (41): the ION_STUN_EFFECT behaviour is active (S9 / combat ion_stunned; without the
// effect false). Any other UnitAbilityType name, or an unknown one, is a script error (logged, no value).
constexpr uint8_t kTractorBeamId = 30, kIonCannonShotId = 41;
int m_is_under_effects_of_ability(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Is_Under_Effects_Of_Ability -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    if (!c.is_string(1))
        return c.script_error_stop("GameObjectWrapper::Is_Under_Effects_Of_Ability -- invalid type for parameter 1. Expected string.");
    const uint8_t id = ability_param(c, 1);
    if (id == 0) {
        c.vm->message("SCRIPT ERROR: GameObjectWrapper::Is_Under_Effects_Of_Ability -- unknown ability type " + std::string(c.string(1)));
        return 0;
    }
    if (id != kTractorBeamId && id != kIonCannonShotId) {
        c.vm->message("SCRIPT ERROR: GameObjectWrapper::Is_Under_Effects_Of_Ability -- ability " + std::string(c.string(1)) +
                      " is not yet supported");
        return 0;
    }
#if ALAMO_LUA_HAVE_ABILITIES
    static_assert(ab::kTractorBeam == kTractorBeamId && ab::kIonCannonShot == kIonCannonShotId);
    if (const AbilityAccess a = ability_system(c, c.self->id)) {
        const ObjectId self = c.self->id;
        if (id == kTractorBeamId) return push_bool(c, a->tractored(self));
        return push_bool(c, a->ion_stunned(self, ability_frame(c)));
    }
#endif
    return push_bool(c, false);  // no ability system: never tractored, no ion-stun effect
}

// Cancel_Ability(name, x): SetUnitAbilityMode(t, off) executed directly (§5): the S9 ability system when it
// has the object, else the event on the direct path. The second parameter is required by the original's
// count check; its meaning is not documented (ignored).
int m_cancel_ability(Call& c) {
    if (c.nargs != 2)
        return c.script_error_stop("GameObjectWrapper::Cancel_Ability -- invalid number of parameters. Expected 2, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("GameObjectWrapper::Cancel_Ability -- invalid type for ability 1. Expected string.");
    const uint8_t id = ability_param(c, 1);
#if ALAMO_LUA_HAVE_ABILITIES
    if (const AbilityAccess a = ability_system(c, c.self->id)) {
        const ObjectId self[] = {c.self->id};
        if (id != 0) a->set_unit_ability_mode(self, id, false, ability_frame(c));
        return 0;
    }
#endif
    if (id == 0 || !has_ability(c, self_object(c), id)) return 0;
    if (ScriptObjectState* s = edit_self(c)) s->abilities[id].active = false;
    issue(c, self_object(c), ev_ability_mode(c.self->id, id, false, objects::kNoObjectId, {}));
    return 0;
}

// Set_All_Abilities_Autofire(bool): every unit ability of the type, list order.
int m_set_all_abilities_autofire(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Set_All_Abilities_Autofire -- invalid number of parameters. Expected 1, got %d.",
                      c.nargs);
    if (!is_bool(c, 1)) return c.script_error_stop("GameObjectWrapper::Set_All_Abilities_Autofire -- invalid type for parameter 1. Expected bool.");
    const bool on = to_bool(c, 1);
    for (const uint8_t id : type_abilities(c, store(c)->type(self_object(c)))) set_autofire(c, id, on);
    return 0;
}

}  // namespace object_bindings

uint8_t unit_ability_id(std::string_view name) {
#if ALAMO_LUA_HAVE_ABILITIES
    return tactical::abilities::ability_type_from_name(name);  // S9's table: one name table for the engine
#else
    for (size_t i = 1; i < std::size(kAbilityNames); ++i)
        if (ascii_iequals(kAbilityNames[i], name)) return static_cast<uint8_t>(i);
    return 0;
#endif
}

std::string_view unit_ability_name(uint8_t id) { return id < std::size(kAbilityNames) ? kAbilityNames[id] : std::string_view(); }

// u8 op | u8 type | u8 on | i32 owner | i32 value | f32 seconds | i32 target | f32 x y z | u32 n | n x i32 id | f32 qx qy qz.
std::vector<uint8_t> encode_lane_write(const LaneWrite& lw) {
    ByteWriter w;
    w.u8(static_cast<uint8_t>(lw.op)).u8(lw.type).u8(lw.on).i32(lw.owner).i32(lw.value).f32(lw.seconds).i32(lw.target);
    w.f32(lw.p.x).f32(lw.p.y).f32(lw.p.z).u32(static_cast<uint32_t>(lw.ids.size()));
    for (const ObjectId id : lw.ids) w.i32(id);
    w.f32(lw.q.x).f32(lw.q.y).f32(lw.q.z);
    return w.bytes();
}
#if ALAMO_LUA_HAVE_ABILITIES
void capture_lane_abilities(const ab::AbilitySystem& a, uint32_t frame, LaneAbilityView& v, const ParallelFor& pf) {
    namespace tc = tactical::combat;
    const tc::CombatSystem& cs = a.combat();
    v.frame = frame;
    v.types.clear();
    std::vector<ObjectId> ids;
    a.object_ids(ids);
    for (size_t i = 0; i < cs.unit_count(); ++i) ids.push_back(cs.unit_id_at(i));
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    const auto n = static_cast<uint32_t>(ids.size());
    v.objects.assign(n, {});
    std::vector<std::vector<LaneAbility>> types(n);  // per object, flattened below in id order
    pf(n, 16, [&](uint32_t begin, uint32_t end) {
        std::vector<std::pair<uint8_t, uint8_t>> lt;
        for (uint32_t i = begin; i < end; ++i) {
            const ObjectId id = ids[i];
            LaneObject& o = v.objects[i];
            o.id = id;
            if (a.has_object(id)) {
                o.abilities = 1;
                o.container = a.container_of(id);
                o.tractored = a.tractored(id) ? 1 : 0;
                o.ion_stunned = cs.ion_stunned(id, frame) ? 1 : 0;
                o.immobilize = a.immobilize_count(id);
                a.lane_types(id, frame, lt);
                for (const auto& [t, bits] : lt) {
                    const auto on = [b = bits](uint8_t f) { return static_cast<uint8_t>((b & f) != 0 ? 1 : 0); };
                    LaneAbility r;
                    r.type = t;
                    r.has = on(ab::AbilitySystem::kLaneHas);
                    r.ready = on(ab::AbilitySystem::kLaneReady);
                    r.can = on(ab::AbilitySystem::kLaneCan);
                    r.active = on(ab::AbilitySystem::kLaneActive);
                    r.autofire = on(ab::AbilitySystem::kLaneAutofire);
                    r.mode_on = on(ab::AbilitySystem::kLaneModeOn);
                    r.mode_off = on(ab::AbilitySystem::kLaneModeOff);
                    r.targeted = on(ab::AbilitySystem::kLaneTargeted);
                    types[i].push_back(r);
                }
            }
            if (cs.has_unit(id)) {
                o.combat = 1;
                o.hull = cs.script_hull(id);
                o.shield = cs.shield_fraction(id);
                for (uint32_t h = 0; h < cs.hardpoint_count(id); ++h)
                    if (cs.hardpoint_kind(id, h) == tc::HardpointKind::Engine) o.engine_hardpoints = 1;
                o.engines_live = cs.live_hardpoints(id, tc::HardpointKind::Engine) > 0 ? 1 : 0;
            }
        }
    });
    for (uint32_t i = 0; i < n; ++i) {
        v.objects[i].first = static_cast<uint32_t>(v.types.size());
        v.objects[i].count = static_cast<uint32_t>(types[i].size());
        v.types.insert(v.types.end(), types[i].begin(), types[i].end());
    }
}

int32_t apply_lane_write(ab::AbilitySystem& a, uint32_t frame, const LaneWrite& w, const ObjectBridge& host) {
    tactical::combat::CombatSystem& cs = a.combat();
    const ObjectId first = w.ids.empty() ? objects::kNoObjectId : w.ids.front();
    switch (w.op) {
        case LaneWriteOp::SetAutofire: a.set_autofire(w.ids, w.type, w.on != 0); return -1;
        case LaneWriteOp::AbilityMode: return static_cast<int32_t>(a.set_unit_ability_mode(w.ids, w.type, w.on != 0, frame, w.target));
        case LaneWriteOp::Targeted: return static_cast<int32_t>(a.targeted_ability(w.ids, w.type, w.target, -1, frame));
        case LaneWriteOp::DummyAbility: {
            const ObjectId dummy = host.spawn_ability_target ? host.spawn_ability_target(w.p, w.owner) : objects::kNoObjectId;
            if (dummy == objects::kNoObjectId) return 0;
            return static_cast<int32_t>(w.on ? a.set_unit_ability_mode(w.ids, w.type, true, frame, dummy)
                                             : a.targeted_ability(w.ids, w.type, dummy, -1, frame));
        }
        case LaneWriteOp::ForceRecharge: a.force_recharge(first, w.type, w.seconds); return -1;
        case LaneWriteOp::ResetCounter: a.reset_counters(first); return -1;  // every ability id
        case LaneWriteOp::UnlockMovement: a.lock_movement(first, false, frame); return -1;
        case LaneWriteOp::PriorityOverride:
            if (cs.has_unit(first)) cs.set_priority_override(first, w.value);
            return -1;
        case LaneWriteOp::Stickiness:
            for (const ObjectId id : w.ids)
                if (cs.has_unit(id)) cs.set_stickiness_override(id, w.seconds);
            return -1;
        case LaneWriteOp::OrderReplaced:
            for (const ObjectId id : w.ids)
                if (host.raise_order_replaced) host.raise_order_replaced(id);
            return -1;
        default: return -1;  // a host write (HostFirst..)
    }
}
#else
void capture_lane_abilities(const tactical::abilities::AbilitySystem&, uint32_t frame, LaneAbilityView& v, const ParallelFor&) {
    v = LaneAbilityView{};
    v.frame = frame;
}
int32_t apply_lane_write(tactical::abilities::AbilitySystem&, uint32_t, const LaneWrite&, const ObjectBridge&) { return -1; }
#endif

bool decode_lane_write(std::span<const uint8_t> bytes, LaneWrite& out) {
    ByteReader r(bytes);
    LaneWrite lw;
    const uint8_t op = r.u8();
    if (op < static_cast<uint8_t>(LaneWriteOp::SetAutofire) ||
        (op > static_cast<uint8_t>(LaneWriteOp::OrderReplaced) && op < static_cast<uint8_t>(LaneWriteOp::HostFirst)))
        return false;
    lw.op = static_cast<LaneWriteOp>(op);
    lw.type = r.u8();
    lw.on = r.u8();
    lw.owner = r.i32();
    lw.value = r.i32();
    lw.seconds = r.f32();
    lw.target = r.i32();
    lw.p.x = r.f32();
    lw.p.y = r.f32();
    lw.p.z = r.f32();
    uint32_t n = 0;
    if (!r.count(n, 4)) return false;
    lw.ids.resize(n);
    for (ObjectId& id : lw.ids) id = r.i32();
    lw.q.x = r.f32();
    lw.q.y = r.f32();
    lw.q.z = r.f32();
    if (!r.ok() || !r.done()) return false;
    out = std::move(lw);
    return true;
}

bool detail::object_activate_ability(Call& c, ObjectHandle unit, int first, int nargs) {
    const int top = lua_gettop(c.L);
    detail::push_object(c.L, *c.vm, unit);
    const auto* ud = static_cast<const Ud*>(lua_touserdata(c.L, -1));
    bool activated = false;
    if (ud && detail::object_alive(*c.vm, *ud)) {
        Call sub{c.L, c.vm, ud, first, nargs};
        activate_ability(sub, &activated);
    }
    lua_settop(c.L, top);
    return activated;
}

}  // namespace alamo::lua
