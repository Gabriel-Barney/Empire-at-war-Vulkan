#pragma once

#include <cstdint>

#include "alamo/tactical/movement/fighter.hpp"
#include "alamo/tactical/movement/locomotor.hpp"
#include "alamo/tactical/movement/special_locomotors.hpp"

namespace alamo::tactical::movement {

struct UnitView {
    ObjectId id = 0;
    V2 pos;
    float z = 0.0f;
    float yaw = 0.0f;
    float speed = 0.0f;
    float max_speed = 0.0f;  // S10-int: effective max speed (mode multiplier and speed factor applied)
    bool has_goal = false;   // moving or waiting to move
    bool arrived = false;    // reached its last ordered destination
    bool failed = false;     // the last order could not be pathed
    bool steered = false;    // [port] space: makes for a later waypoint of a steered route (diagnostics)
    bool pushed = false;     // walking a collision-owned path on top of its order path (A1_READINGS §40.3)
    // the top record's kind - 0 none, 1 a push (0x6859a0), 2 a Path Around detour, 3 a StoppedVsStopped move, 4 a form-up
    // lead-in (#715, MovementSystem::kFormupRecord; not collision-owned);
    // push_flee: it is a crush-flee path (kind 7); form_id: the unit's formation of its last land order (0 none)
    uint8_t push_kind = 0;
    bool push_flee = false;
    uint32_t form_id = 0;
    // s78n t25.2 (MOVEMENT §4.3.2 item 4): the attack slot of the unit's formation (theta radians from the ring axis, rho
    // the ring radius; 0 / 0 none), the formation of its last attack order (atk_form, 0 none) and that order's target
    float atk_theta = 0.0f, atk_rho = 0.0f;
    uint32_t atk_form = 0;
    ObjectId atk_target = -1;
    V2 goal;
    V2 order_goal;  // what its order asked for: a ship whose place there is taken makes for another one (`goal`)
    uint32_t start_frame = 0;     // OI tactical: frame the current order starts moving (stagger / queue delay)
    V2 jiggle;                    // OI tactical: formation jiggle offset
    float formation_speed = 3.0e38f;     // land: slowest member's max speed of its formation (3e38 = alone)
    float cohesion_speed = 3.0e38f;      // [port] space fleet cohesion cap of the current move (3e38 = none; MoveOrder::cohesion_tight)
    uint32_t cohesion_group = 0;         // [port] #157: the tight order's ships that keep pace together (0 = none)
    float air_fit = 3.0e38f;             // #649: the type-2 re-plan's speed fit, the next air plan's cap (3e38 = none)
    // land team locomotor cap of the last tick (set_team; 3e38 = none): the team's minimum raw Max_Speed x the
    // mode multiplier x the container's speed factor
    float team_speed = 3.0e38f;
    // s78l t02 (MOVEMENT §3.5.1): the Walk arrival turn runs (states 0x0F / 0x10 / 0x11; the path is still on the
    // locomotor's stack in retail, so the IDLE moving gate counts the unit as moving).
    bool arrival_turn = false;
    // the arrival turn ended during the last tick - it popped (0x10 -> 0x11 -> pop, possibly in one frame), or a
    // stop / new order / teleport / locomotor swap dropped a running turn since the tick before (reported on the next
    // tick). False otherwise. The host treats arrival_turn || arrival_turn_ended as "the turn owns the clip".
    bool arrival_turn_ended = false;
    // #94: the Walk's secondary yaw Y2 (LandMotion::yaw2, degrees): stepped only for a UseSecondaryFacing type, which the
    // land formation Pop turns to it (pop_facing); every other unit keeps the value copied at the Walk's attach
    float yaw2 = 0.0f;
    // s78n t20 (FIGHTER_FLYING §4.11 E "stopping"): the land Walk state (LandMotion::state; WalkEndMove = braking for the end)
    LocoState walk_state = LocoState::None;
    // mov1 t05 (BKR1_RE_ANSWERS Q3 [H]): the rank of its formation (FormationClass +0x23c from 0x439360: 0 = the front-most
    // destination; 0 when the destination check did not rank) and the coordinator of its last land order (0x426140; 0 none)
    int32_t form_rank = 0;
    uint32_t coord_id = 0;
    bool near_end = false;  // pack +0x28c as of its last rebuild (BKR1 Q5)
    float end_z = 0.0f;     // the order path's stored last-waypoint height (LandMotion::end_z)
    bool trk_static = false;  // the tracker's Static flag taken before the last walk (the next plans read it)
    // REMAINING_GAPS §4.3-4.7: special locomotors
    LocomotorKind locomotor = LocomotorKind::Default;  // the active locomotor
    bool secondary_locomotor = false;                  // the Uses_Multiple_Locomotors secondary is active
    LocoState loco_state = LocoState::None;  // special kinds only
    int32_t anim = kAnimNone;                // requested animation (special kinds)
    bool airborne = false;
    float roll = 0.0f;                       // bike lean / flying / fighter roll (degrees, wrap180) - attitude()
    float pitch = 0.0f;                      // flying / fighter pitch (degrees, wrap180; positive = nose down) - attitude()
    FighterPhase fighter_phase = FighterPhase::None;  // fighter: last combat steering phase (diagnostics)
    LocoState deploy_state = LocoState::None;  // Walk deploy state (None / 0x18 / 0x19 / 0x1A)
    // S8 t11 follow-up: the deploy clip the locomotor is timing (0x19 Deploy / 0x1A Undeploy; -1 none, also while 0x18 /
    // 0x1A wait for the turret). The host draws it (SimAnimation::deploy) when it is not the current animation.
    int32_t deploy_clip = -1;
    // s78n t26.1 (MOVEMENT §3.2.1): walking while deployed (pack +0x2b3). deploy_state stays WalkDeployed meanwhile (every
    // 0x39a390 reader sees it deployed); the walk runs with the Deployed_Walk_Speed cap and the host plays clip 115.
    bool walk_deployed = false;
    // bkx1 t04 (BKX1_RENDER_RE §2): a Walk_Transition unit's clip as the locomotor tracks it (LandMotion::wt_clip /
    // wt_pos / wt_rate: -1 none, 2 MOVE, 16 MOVESTART, 17..20 the end clips, 0 the 0x14 idle; its frame and play rate).
    // The host plays it.
    int32_t wt_clip = -1;
    float wt_pos = 0.0f, wt_rate = 0.0f;
    // the TURRET's current elevation / yaw (degrees, relative to the body; UnitDesc::turret units only).
    float turret_elevation = 0.0f, turret_yaw = 0.0f;
    // s78f t03 (TACTICAL_COMBAT §3.1.1 "Targeting states"): the TURRET's aim toward the host's aim point - 1 the current
    // angles equal the target angles (0x386170), 0 still slewing, -2 the aim yaw is beyond the (deployed) rotate extent
    // (the can-aim test 0x631cc0 fails), -1 no turret model or not aiming. Derived from the turret state.
    int8_t turret_aim = -1;
    // s78n t18 review (FIGHTER_FLYING §7.7 items 5 - 6; squad containers only): team_coast - a new order arrived while
    // it moved and it still brakes straight on before that order's path starts; team_final_turn - it turns in place to
    // the order's final facing before it arrives.
    bool team_coast = false, team_final_turn = false;
};

}  // namespace alamo::tactical::movement
