#pragma once

#include <cstdint>
#include <vector>

#include "alamo/sim/battle_settings.hpp"

namespace alamo::sim {

struct BattleConfig {
    uint32_t order_interval = 60;      // [port] stand-in AI re-order cadence (frames)
    uint32_t reinforce_interval = 300; // [port] reserve deployment cadence (frames)
    uint32_t max_frames = 27000;       // [port] time limit (15 min)
    float retreat_ratio = 0.0f;        // [port] stand-in retreat threshold (0 = never retreat)
    // [port] Playtest QA D1: frames the battle keeps running at least between the victory declaration and the result (the mode
    // pop), so the last death's break-up can play. The monitor's own countdown (BT §3.1a: 210 frames, VICTORY 30 /
    // 210) now runs in every battle; this is a minimum on it (0 = the record's countdown only). The time limit never holds.
    uint32_t end_hold_frames = 0;
    float space_spacing = 250.0f;      // [port] formation spacing (world units)
    float land_spacing = 40.0f;
    // S10-int (sim PARTICLE objects are always spawned, R4 B.1 layer 1; the `particles` switch is gone)
    uint32_t particle_default_lifetime = 30;  // [port] frames when Particle_Lifetime_Frames is unset / <= 0
    uint32_t dummy_lifetime = 900;            // [port] a Dummy_Barrage_Target is removed after this many frames at most
    float min_move_anim_ratio = 0.1f;         // [port] move-clip speed floor (current / max speed)
    // s78l t03 (TACTICAL_GAPS 6.2): GameConstants Unit_Presence_Relaxation_Time (GC +0x117a8), seconds an IMPOSING_PRESENCE
    // idle record lasts (int(FPS x value) frames). #366: 5.0, the GameConstants constructor's default (0x2c91c0 writes
    // GC +0x117a8 = 0x40a00000 [H]); the shipped XML does not set it.
    float presence_relaxation_seconds = 5.0f;
    // Fog of war (legacy docs/re/FOG_OF_WAR.md; owner: fog agent). Not in the frame CRC, never draws RNG.
    bool fog = true;
    // The overrun reveal (FOG_OF_WAR §3.3) runs only in the multiplayer game types: not ported (CU7).
    // --- integration fixes (alamo_game): [port] true = the units of human players (GalacticSim::players()[p].human)
    // take orders only from commands (TacticalBattle::order_*): the stand-in orders (issue_orders, BattleAi's
    // stand-in) skip them. Default false: headless sims / goldens let the stand-in drive the "human" side too. ---
    bool skip_human_units = false;
    // legacy docs/re/HARDPOINT_DISABLED.md §4: a skirmish battle (the skirmish session's battle) - SpecialWeaponsAllowed (0x527620) then
    // ANDs the player's special-weapon hard-point flag (CombatSystem::special_weapon_hp_enabled).
    bool skirmish = false;
    // GALAXY_MAP_PRESENTATION §6: a map battle (CampaignBattles::start_map_battle, the attract demo's Load_Map): no
    // conflict behind it, so the branched-map discard (single player with a defender, bt_map_prepass) does not apply.
    bool map_battle = false;
    // False: a map battle that is not the menu's scripted demo (the directed sweep), so TacticalBattle::space_demo() and the
    // demo's own space movement (#1605) stay off.
    bool menu_demo = true;
    // a1i t04 (A1_READINGS §35.2 / §35.3): true (default since a1j t01) = the TransportLanding state machine: hidden until
    // its footprint is clear of the other landings, then one team / vehicle per 2 s x (1 + s) step on a locked exit move,
    // unlocked with the signal 0x19 record after the last (the tactical AI's TF.Reinforce waits for it, A1_READINGS §36);
    // false = [port] a landing object's company appears at the Reinforce order (every unload step at once).
    bool landing_unload_timed = true;
    // skai: a skirmish map battle with the skirmish setup (the headless skirmish host; with skirmish and map_battle):
    // both slots' team markers become their faction's objects, Income_Stream_Ability pays, the skirmish victory rules apply
    // (tactical_battle_skirmish.cpp). The attract demo's map battle leaves it off.
    bool skirmish_map = false;
    // the skirmish game options record (SKIRMISH_SETUP §0: GMM+0xbc, defaults GameConstants MP_Default_*). Read in
    // a skirmish battle (BattleConfig::skirmish) only when `set`; unset = the behaviour of the MP_Default_* values the port
    // used before (alamo_headless, tests).
    struct SkirmishOptions {
        bool set = false;
        int32_t credits = 6000;     // §2 step 3: every player's credits at the start of a skirmish map battle
        uint8_t win_condition = 0;  // §4: 0x12 / 0x13 / 0x14 (land), 0x12 / 0x16 (space); 0 or invalid = the kind's default
        // option flags +0x20: 0x1 heroes (named heroes buildable), 0x2 free starting units (the host places the start
        // forces), 0x4 super weapons (Is_Skirmish_Tactical_Super_Weapon buildable, bombing runs), 0x8 pre-built bases.
        bool heroes = true, starting_units = true, super_weapons = true, prebuilt_base = true;
        // mcx4 t14 (SKIRMISH_SETUP §0, 0x4acf00): GameConstants MP_Default_Land_ / _Space_Tactical_Win_Condition, the
        // condition a land / space game type takes when none is chosen (shipped 0x13 / 0x16); skirmish_win_condition
        // steps an invalid one into the type's set.
        uint8_t land_default_win = 0x13, space_default_win = 0x16;
        friend bool operator==(const SkirmishOptions&, const SkirmishOptions&) = default;
    };
    SkirmishOptions skirmish_options;
    // ccpgt t02 (SKIRMISH_SETUP §4.2): the Capture Control Points game type (4), land only: each player's win condition is 0x15
    // CONTROL_POINT_DOMINATION instead of the map kind's default. Off: unchanged rules.
    bool control_point_domination = false;
    // mcx8 t09 (AI_GALACTIC_TOKENS §4): the tactical AI's Game.InterventionsEnabled (the session's game-settings flags).
    bool interventions_enabled = true;
    // skm2 t02 (SKIRMISH_SETUP §1, §2.2, TACTICAL_COMBAT §2.10 "Skirmish with ... +0xb5"): the skirmish slots of a skirmish
    // map battle in slot order, each its player and team (IDC_PLAYER_TEAM_n, 0-based; -1 none). Set: the slots are these
    // players (up to kMaxSides; the first two must be the request's defender and attacker) and every slot gets its start
    // anchor, victory record, income, garrison and base. Empty: the two-slot rule of skirmish_slot_player (alamo_headless,
    // tests).
    struct SkirmishSlot {
        int32_t player = -1;
        int32_t team = -1;
        friend bool operator==(const SkirmishSlot&, const SkirmishSlot&) = default;
    };
    std::vector<SkirmishSlot> skirmish_slots;
    // skm2 t02 (SKIRMISH_SETUP §2 step 1, TACTICAL_COMBAT §2.10, TACTICAL_GAPS §4.2.2): the team game - the record byte +0xb5
    // (CU8F_T03_T05_RE §1.2: the map's mini 0x12 "has start positions", MapInfo::flag_12) picks the player setup 0x295cf0:
    // relations by slot team (allied = same team; Is_Neutral players 2; players without a slot have no team) and the slot's
    // TEAM_tt spawn marker. False (0x294fa0, or no slot list): relations by faction and PLAYER_<k> markers, k = the slot's
    // index among the slots of its faction, owned by its faction.
    bool skirmish_team_game = false;
    // --- S4 garrisons / structure capture (owner: S4 agent; tactical_battle_garrison.cpp) ---
    // GameConstants Garrisoned_Max_Attack_Distance_Multiplier / Land_ / Space_Capture_Allowed_Countdown_Seconds (vanilla
    // values; used only when the catalog's GameConstants lack them: BattleCatalog::capture_countdown).
    float garrisoned_range_multiplier = 1.5f;
    float land_capture_countdown = 30.0f, space_capture_countdown = 30.0f;
    // garrison holders / occupants / capture points are always registered (the `garrisons` switch is gone).
    // --- end S4 ---
    // the host's session seed (SimHost::session_seed), the first input of the services' counter-based streams.
    uint32_t session_seed = 0;
    BattleSettings settings;  // #1515: the run mode and the opt-in simulation modes (BattleSettings)
    friend bool operator==(const BattleConfig&, const BattleConfig&) = default;
};

}  // namespace alamo::sim
