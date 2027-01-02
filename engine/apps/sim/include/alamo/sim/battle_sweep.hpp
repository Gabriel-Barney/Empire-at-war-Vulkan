// #1668 (docs/MODS.md "Directed sweep"): one step of alamo_headless --sweep. It fields a group of one unit type in a
// running battle against a target group, orders a move and an attack, uses every unit ability the type has, then destroys
// both groups and records what happened against the sweep's invariants. Every step goes through the battle's own
// script-spawn, order, command and damage paths. The step reads the battle after each tick and keeps nothing in it, so
// a sweep step never changes how other code runs: the sweep is the only thing in its battle.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace alamo::sim {

class SimHost;
class CampaignBattles;

struct SweepTarget {
    uint32_t type = 0;
    bool company = false;
    uint64_t category = 0;
    float health = 0.0f;
};

struct SweepLimits {
    uint32_t group = 3;             // members fielded for a type that is not a company or squadron (one of those is the group)
    uint32_t move_frames = 450;     // the move order's time limit; four times it while a member has not left its spot yet
    uint32_t stall_frames = 150;    // a mover short of its goal that makes no progress this long is stuck
    uint32_t attack_frames = 900;   // the attack window (left early once every weapon fired, damage was dealt and every
                                    // ability was used, or after 300 frames once only abilities are missing)
    uint32_t arrival_frames = 300;  // the hyperspace arrival an object script gives its ship at spawn
    uint32_t immune_frames = 1800;  // how long the kill waits for a member's TAKE_DAMAGE x0 ability to run out
    uint32_t kill_frames = 60;      // after the kill, for the deaths to be processed
    // One target per category mask, toughest first. No heroes or abilities.
    std::vector<SweepTarget> plain_targets;
    // Test only (the synthetic sweep's planted misreads): the step reads `misread_type`'s Max_Speed, and the
    // Expiration_Seconds and Mod_Multiplier bonuses of `misread_ability_type`'s abilities, times `misread_scale`, as a
    // port that misread the tag would. For slow_type scale recharge and inversely scale speed. Empty: none.
    std::string misread_type, misread_ability_type, slow_type;
    float misread_scale = 1.0f;
};

// A measured value and what the data predicts for it through the port's formula code (docs/MODS.md "Directed sweep",
// its measured values table). measured < 0: not measured. expected is the most the data allows; least, where the data allows a
// range, the least the measurement should reach (< 0: none).
struct SweepMeasure {
    double measured = -1.0, expected = -1.0, least = -1.0;
};

// What one group did. Weapons and abilities are named as alamo.run_coverage names them: the shooter's type, then the
// hardpoint or "<unit weapon>"; the ability type's name.
struct SweepWeapon {
    std::string type{}, weapon{};
    uint64_t shots = 0;
    std::string silence_reason{};  // observed impediment for a weapon with no shots
    SweepMeasure damage{};  // the hit that came closest to (or went furthest over) the most the formulas give it
    SweepMeasure interval{};  // frames: the gap between two shots of one hardpoint that fell furthest under the formula's least
    SweepMeasure sustained_interval{};  // longest excess while the same live target was continuously available
    SweepMeasure range{};   // the shot fired furthest beyond (or closest to) the range test's limit: distance, limit
};
// #1867: what an ability did to a member's Mod_Multiplier of one kind when it went on: the multiplier after over before,
// against the ability's bonus for that kind.
struct SweepAbilityStat {
    std::string stat;  // the kind as the data names it ("SPEED", "CAUSE_DAMAGE", ...)
    SweepMeasure change;
};
struct SweepAbility {
    std::string ability{};
    bool used = false;  // the command was accepted or the ability raised a use event (run_coverage's USED events)
    std::string reject_reason{};  // last command rejection, empty if used
    SweepMeasure duration{};  // frames: on until it ran out, against Expiration_Seconds through the countdown
    SweepMeasure recharge{};  // frames: from running out (or going off) to recharged, against Recharge_Seconds x (1 + list 9)
    std::vector<SweepAbilityStat> stats{};  // in kind order
    std::string failure_key() const { return "ability:" + ability; }
    bool nebula_blocked = false;  // an otherwise eligible member was locked out on the original map
};
struct SweepResult {
    std::string type;
    // What the group's member types are meant to do, from their data (docs/MODS.md "Directed sweep"), in this order:
    // "self_destruct" (no weapon, and SELF_DESTRUCT its only ability: dummies and spawners), "immobile" (structure without
    // a locomotor or zero speed), "unarmed" (no weapon), "untargetable" (Is_Valid_Target No, or immune to damage), "galactic" (no behaviour
    // for this kind of battle and not selectable: a build or hero assignment entry). None: an ordinary unit.
    std::vector<std::string> classes;
    std::vector<std::string> skipped;  // the invariants the classes do not apply, in invariant order
    uint32_t fielded = 0;    // battle units the group's spawn created (company and squadron members)
    int8_t moved = -1;       // -1: no member can move; 0: a mover ordered away did not move, or none was; 1: they moved
    bool stuck = false;      // a mover short of its goal neither moved nor turned for SweepLimits::stall_frames
    // world units per frame: the movers' centre's best 15-frame average on the move, against the fastest mover's top
    // speed from its data
    SweepMeasure speed;
    std::vector<SweepWeapon> weapons;  // every weapon the members have, in member type then weapon order
    std::vector<SweepAbility> abilities;
    double damage = 0;       // damage the group's shots dealt to enemies (after multipliers)
    // The last SweepLimits::plain_targets type that took some, or that a weapon silent until then fired at; else empty.
    std::string plain_target;
    uint32_t survivors = 0;  // members still alive after the kill step
    bool non_finite = false; // a member's position was not finite at the end of a tick
    uint64_t lua_errors = 0; // object script errors raised while the group was fielded
    std::vector<std::string> lua_texts;  // distinct texts (object ids stripped), in text order
    std::string error;       // an exception thrown by the step (the battle may be unusable afterwards)
    std::vector<std::string> failed;  // the invariants that failed: created, moved, stuck, speed, fired:<type>/<weapon>,
                                      // shot_damage: / fire_rate: / range:<type>/<weapon>, damage, destroyed, finite, lua,
                                      // ability:<name>, ability_effect:<name>/<stat>, ability_duration: /
                                      // ability_recharge:<name>, exception (never a skipped one)
};

// Keep the battle open for plot callbacks without removing the map's mission actors.
bool sweep_hold_battle(SimHost& host, CampaignBattles& battles);

// Readies the running battle for a weapon sweep: holds it open (a victory hold: losing every unit does not end it) and removes
// the map's units of `player` and `enemy`, then runs `warmup_frames` frames: a land group ordered to move in the first
// frames of a battle keeps its goal without moving (on Thrawn's Revenge's _MP_LAND_BLOOD_GULCH 68 of 150 types did),
// which would report every first group as stuck. False without a battle.
bool sweep_prepare_battle(SimHost& host, CampaignBattles& battles, uint8_t player = 0, uint8_t enemy = 1,
                          uint32_t warmup_frames = 300);

// #1886: ends a sweep battle with `winner` (triggers StorySession::end_battle and pops the tactical mode). False without a battle.
bool sweep_end_battle(SimHost& host, CampaignBattles& battles, int32_t winner);

// Removes every live unit of `player` and `enemy` (the map's own, or what a group spawned or left behind: squadrons,
// deployed troopers, destruction survivors) and ticks once when there was any, so the next group meets an empty field.
// False without a battle.
bool sweep_clear_sides(SimHost& host, CampaignBattles& battles, uint8_t player = 0, uint8_t enemy = 1);

// One step. `type` is an objects TypeIndex; `company`: spawn it as a company / squadron (its members). The target group
// is `target` (same rules) of player `enemy`. Ticks `host`. Fills `failed`; never throws (an exception is `error`).
// Afterwards every live unit of both sides is removed, including what the group spawned or left behind.
SweepResult sweep_group(SimHost& host, CampaignBattles& battles, uint32_t type, bool company, uint32_t target, bool target_company,
                        const SweepLimits& limits, uint8_t player = 0, uint8_t enemy = 1);

}  // namespace alamo::sim
