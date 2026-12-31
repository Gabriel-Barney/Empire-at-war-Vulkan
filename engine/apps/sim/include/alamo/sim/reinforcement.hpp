#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "alamo/commands/events.hpp"
#include "alamo/core/galaxy.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/tactical/geometry.hpp"

namespace alamo::sim {

// #1168 (AI_GALACTIC_3 §3.3 [H], room test 0x2b03e0): room for a type of population `pop` = no cap (< 0) or
// (int)(pop + 0.5) <= cap - max(used, 0), `used` the rounded count (population_used). The one room rule of the HUD
// read, the Reinforce command, the stand-in deploy and BattleAi's Reinforce validation.
inline bool reinforce_room(float pop, float used, float cap) {
    if (cap < 0.0f) return true;
    return static_cast<float>(static_cast<int32_t>(pop + 0.5f)) <= cap - std::max(used, 0.0f);
}

struct ReinforcementCapacity {
    float used;
    float cap;
};

struct BattleParticipant {
    objects::ObjectHandle galactic;
    objects::ObjectId galactic_id = objects::kNoObjectId;
    int32_t owner = -1;
    uint32_t type = 0;
    uint8_t side = 0;  // 0 defender, 1 attacker
    bool reserve = false, starbase = false, structure = false, deployed = false;
    bool built = false;  // battle host: a pad UC / constructed object (no galactic counterpart)
    uint32_t script_block = 0;  // #1174: the Reinforce_Unit block (ObjectBridge reinforcement id) that brought it in; 0 none
    float pop = 0.0f, power = 0.0f;
    uint32_t spawned = 0, alive = 0;
    // --- map placement (REMAINING_GAPS §3; tactical_battle_map_load.cpp / tactical_battle_placement.cpp) ---
    bool map = false;    // a map-placed object (no galactic counterpart)
    bool third = false;  // owned by neither the attacker nor the defender: not counted for victory / side power
    bool unplaced = false;  // §3.2 step 4: a structure with no free marker is not spawned
    int32_t other_type = -1;  // §3.2 step 3: Place_Other_Type_At_Every_Specific_Marker_Position (one per spot)
    bool escort = false;  // a Space_Escort_Unit_Types object of a start unit (built, deployed with its side) [not saved: setup only]
    bool released = false;  // #755: a dead flagship's contents, which appear as themselves and not in a transport (#2147)
    std::vector<std::pair<Vec3, Vec3>> spots;  // marker positions / facings (starbase, structures, step 3 types)

    bool in_reserve() const { return reserve && !deployed; }
    bool available_to(int32_t player) const { return owner == player && in_reserve(); }

    // A timed landing takes the reserve immediately. Later unload steps may
    // deploy a range of members even though the participant has left the pool.
    bool begin_deploy(bool member_range) {
        if (deployed && !member_range) return false;
        deployed = true;
        return true;
    }
};

struct ReinforcementGate {
    bool disabled = false;
    bool finished = false;
    bool retreating = false;
    bool has_movement = true;
    bool has_player = true;

    // Population can require a map scan and is only defined for a valid player.
    commands::RejectReason check(int32_t player, const BattleParticipant& unit, auto capacity) const {
        using R = commands::RejectReason;
        if (!unit.available_to(player)) return R::InvalidUnit;
        if (disabled || finished || retreating || !has_movement || !has_player) return R::NotAllowed;
        const auto [used, cap] = capacity();
        return reinforce_room(unit.pop, used, cap) ? R::None : R::QueueFull;
    }
};

// ---- a1g t04 follow-up: land company drop layout and validity (TACTICAL_GAPS §4.2.1: 0x3b6170, 0x5abc00, 0x40f970) ----
// One layout serves the AI drop check (BattleAi::land_drop_ok) and the reserve deploy (order_reinforce), so they agree.
struct LandDropShape {
    std::vector<uint32_t> members;  // Company_Units member types in list order, one per spawned member; a member without a land
                                    // model that names a Unique_Ground_Unit (+0x1b60) is replaced by it (§4.2.2 item 2)
    std::vector<float> hx, hy;      // each member's half extents (0x371be0)
    bool create_team = false;       // the FIRST ORIGINAL member's Create_Team (+0x67): infantry teams, else one vehicle grid
    uint32_t squad = 10;            // the company's Max_Squad_Size (+0x1e44)
    bool container_locomotor = false;  // Create_Team_Type has LAND_TEAM_CONTAINER_LOCOMOTOR in its LandBehavior (+0x718)
    float formation_spacing = 0.0f;    // the first (substituted) member's FormationSpacing (+0x16d4)
};
struct LandDropSlot {
    uint32_t type = 0;
    float x = 0.0f, y = 0.0f;    // world position
    float hx = 0.0f, hy = 0.0f;  // the member's half extents
    float yaw_deg = 0.0f;        // the slot box's axis: yaw of the drop point -> slot (0x20acd0)
};
struct LandDropLayout {
    std::vector<LandDropSlot> slots;
    // the unload exit targets (0x643130, world): per team its grid offset (Create_Team companies), else per member
    // its slot. One entry per unload step.
    std::vector<float> group_x, group_y;
    float half_x = 0.0f, half_y = 0.0f;  // broad-phase formation box half extents (world, along the drop yaw)
    bool ok = false;                     // false: no member, or a degenerate grid (b = 0)
};
// The slots of `shape` dropped at (px, py) with the layout turned by `yaw_deg` (the player's entry facing): the member
// grid (0x40f970) for vehicles; for Create_Team companies teams of min(Max_Squad_Size, n) laid out by 0x5abc00 (or
// 0x40f970), the teams on a 0x40f970 grid from `team_factor` x the team bounds, each team turned to face its offset. All
// float. The drop validity (0x3b6170) uses 2.5; the landing object's unload offsets (0x643130, A1_READINGS §35.2) 3.0.
LandDropLayout land_drop_layout(const LandDropShape& shape, float px, float py, float yaw_deg, float team_factor = 2.5f);
// 2-D oriented boxes (centre, half extents, yaw in degrees); true when they overlap (separating-axis test, touching
// boxes do not overlap).
struct DropBox {
    float cx = 0.0f, cy = 0.0f, hx = 0.0f, hy = 0.0f, yaw_deg = 0.0f;
};
bool drop_boxes_overlap(const DropBox& a, const DropBox& b);
// The reinforcement radii of one slot (TACTICAL_GAPS §4.2.1 test 4, check-radius drops): with Use_Reinforcement_Points
// some allied object with Reinforcement_Enabling_Radius R > 0 lies within d <= R; no non-allied object with
// Reinforcement_Prevention_Radius P > 0 lies within d < P, except a POWERED one whose owner has no base power.
struct LandDropRadiusObject {
    float x = 0.0f, y = 0.0f;
    bool allied = false;
    float enabling = 0.0f, prevention = 0.0f;
    bool powered = false;           // the object has the POWERED behaviour
    bool owner_base_power = false;  // its owner's base-power list is non-empty (TACTICAL_GAPS §7.3)
};
bool land_drop_radius_ok(float x, float y, std::span<const LandDropRadiusObject> objects, bool use_reinforcement_points);

// Both the snapshot and the live map check every slot. Only the live map can finish
// the footprint and reinforcement radius tests.
inline bool land_slots_valid(const LandDropLayout& layout, bool box, const float (&mn)[2], const float (&mx)[2],
                             size_t type_count, auto clear) {
    if (!layout.ok) return false;
    for (const LandDropSlot& s : layout.slots) {
        if (box && (s.x < mn[0] || s.x > mx[0] || s.y < mn[1] || s.y > mx[1])) return false;
        if (s.type >= type_count || !clear(s)) return false;
    }
    return true;
}

inline bool space_drop_inside(const tactical::Aabb& bb, float x, float y) {
    return x >= bb.min.x && x <= bb.max.x && y >= bb.min.y && y <= bb.max.y;
}

// The snapshot uses captured relations and cached type facts. Preserve object order
// and the strict radius comparison (a drop exactly on the edge is legal).
inline bool space_drop_prevented(const objects::ObjectStore& st, size_t type_count, int32_t player, float x, float y,
                                 auto radius, auto enemy) {
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.active(h)) continue;
        const objects::TypeIndex t = st.type(h);
        if (t >= type_count) continue;
        const float r = radius(t);
        if (!(r > 0.0f)) continue;
        const int32_t o = st.owner(h);
        if (o >= 0 && (o == player || !enemy(player, o))) continue;  // allied (0x39a230)
        const auto q = st.position(h);
        const float dx = x - q.x, dy = y - q.y;
        if (dx * dx + dy * dy < r * r) return true;
    }
    return false;
}

struct ReinforcementDrop {
    std::span<const BattleParticipant> participants;
    int32_t player;
    objects::ObjectId key;
    float x, y;

    const BattleParticipant* reserve() const {
        for (const BattleParticipant& part : participants)
            if (part.galactic_id == key && part.available_to(player)) return &part;
        return nullptr;
    }

    bool space_valid(const tactical::Aabb& bounds, auto prevented, auto visible, auto unoccupied) const {
        if (!space_drop_inside(bounds, x, y) || prevented() || !visible()) return false;
        const BattleParticipant* part = reserve();
        return part && unoccupied(*part);
    }

    // Live checks after land_slots_valid. Blockers are visited in object order.
    bool land_clear(const LandDropLayout& lay, float yaw, std::span<const objects::ObjectHandle> objects_in_order,
                    std::span<const LandDropRadiusObject> radius, bool use_reinforcement_points, auto blocker) const {
        // 3. footprints: the formation box (broad phase), then each slot's own box against each blocking object's box.
        const DropBox formation{x, y, lay.half_x, lay.half_y, yaw};
        for (const objects::ObjectHandle h : objects_in_order) {  // GOM order
            DropBox xb;
            if (!blocker(h, xb)) continue;
            if (!drop_boxes_overlap(formation, xb)) continue;
            for (const LandDropSlot& s : lay.slots)
                if (drop_boxes_overlap(DropBox{s.x, s.y, s.hx, s.hy, s.yaw_deg}, xb)) return false;  // footprint taken
        }
        // 4. reinforcement radii (check-radius: AI and human drops are not forced).
        for (const LandDropSlot& s : lay.slots)
            if (!land_drop_radius_ok(s.x, s.y, radius, use_reinforcement_points)) return false;
        return true;
    }
};

struct ReinforcementLanding {
    objects::ObjectId id = objects::kNoObjectId;
    objects::ObjectHandle h;
    uint32_t participant = 0;
    uint8_t state = 4;               // [+0x50] 4 waiting (hidden), 1 landing, 2 unloading, 3 taking off
    bool timed = false;              // BattleConfig::landing_unload_timed at the order
    uint32_t timer_start = 0, timer_len = 0;  // [+0x60 / +0x64] frames
    uint32_t unloaded = 0;           // [+0x68] members spawned
    uint32_t next_offset = 0;        // [+0x90]
    uint32_t remove_frame = 0;       // untimed: the take-off frame
    // the Land (state 1) / Takeoff (state 3) clip at 1.15: the frame it started, its frame count (0: the
    // model has no such clip - [port] the state passes at once) and its sim rate (fps / 30 x 1.15).
    uint32_t anim_start = 0, anim_count = 0;
    float anim_rate = 0.0f;
    std::vector<Vec3> targets;       // [+0x78] exit targets (world), one per step
    std::vector<objects::ObjectId> units;  // [+0xa8] unloaded units (locked while unloading)

    bool clip_passed(uint32_t frame) const {
        return anim_count == 0 || static_cast<float>(frame - anim_start) * anim_rate / static_cast<float>(anim_count) > 0.98f;
    }

    bool unload_due(uint32_t frame, auto delay, auto blocked, auto start_clip, auto step_frames) {
        if (state == 4) {
            // 0x642ef0, MCX4_T10_RE_ANSWERS §19: wait out the delay before scanning footprints.
            if (frame - timer_start < delay() || blocked()) return false;
            state = 1;  // 0x642c70: shown, landing dust [port: no particle]
            start_clip();  // [port] the attach's play, rewound while blocked, runs from clearance
        }
        if (state == 1 && clip_passed(frame)) {
            state = 2;
            timer_start = frame;
            timer_len = step_frames();
        }
        return state == 2 && frame >= timer_start + timer_len;
    }

    void finish(uint32_t frame) {
        units.clear();  // unlocked
        state = 3;
        remove_frame = frame;
    }
};

struct ReinforcementArrival {
    objects::ObjectId id = objects::kNoObjectId;
    uint32_t container = 0xFFFFFFFFu;  // containers_ index of a container record
    int32_t timer = 0;
    bool composes = false;
    // aitac t05 (AI_TACTICAL §7.4.1): a space reinforcement's arrival (0x2bf2d0 -> vf82(1): state 4 from timer 0, no
    // draw); at its end the participant's units are reported as one LandingUnload (the AI's signal 0x19). -1: the start
    // fleet's arrival.
    int32_t reinforce = -1;  // participants_ index
    // #1171 (0x6251d0 / 0x627590): the spot the ship arrives at (+0x2c) and its unit direction (+0x14); `started`
    // once the ship was moved to its start point. Saved (battle state version 33).
    Vec3 target{};
    Vec3 dir{};
    bool started = false;
    bool hide35 = false;  // a reinforcing ship (vf82(1), +0x2b2): hidden to frame 35, not by the 7000 test

    // Cinematic state 0x2c can have a negative timer, including the ordinary fleet sentinels.
    bool cinematic = false;
    bool reveal_suspended = false;

    static constexpr int32_t kState5 = -2, kState4 = -1;
    enum class Step { Wait, Move, Finish };

    void start(auto position_ship) {
        started = true;
        position_ship();
    }

    Step advance(bool held, auto draw, auto position_ship) {
        if (cinematic) {  // 0x6269f0: no fleet draw or hold, REVEAL only suspends on an update below 25.
            ++timer;
            if (timer < 25) reveal_suspended = true;
            if (timer >= 120) reveal_suspended = false;
            return timer >= 150 ? Step::Finish : Step::Move;
        }
        if (timer == kState5) {  // 0x627590: the start point, then state 4
            start(position_ship);
            timer = kState4;
            return Step::Wait;
        }
        // 0x626c80: draw once on entry to state 4, even under a hold.
        constexpr float kF = 0.5f;
        if (timer == kState4) timer = std::clamp(draw() + 5 * static_cast<int32_t>(4.0f * kF), 0, 24);
        if (!started) start(position_ship);  // a record from an older state: start where it is
        if (!held) ++timer;
        reveal_suspended = timer >= 1 && timer < 120;
        if (held) return Step::Wait;
        return timer >= 150 ? Step::Finish : Step::Move;
    }
};

}  // namespace alamo::sim
