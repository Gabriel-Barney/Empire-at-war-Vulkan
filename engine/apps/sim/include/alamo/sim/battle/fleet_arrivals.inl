// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // --- the campaign space fleet placement 0x4fbb10 and the start fleet's hyperspace arrival
    // (CU8K_T03_T08_T09_RE §1, §4; tactical_battle_fleet_arrivals.cpp) ---
    struct FleetEntry {      // a registration (object, group) of the campaign spawn 0x2a00b0 (0x4fc7e0)
        uint32_t unit = 0xFFFFFFFFu;       // index into units_ (a unit registered as itself), else
        uint32_t container = 0xFFFFFFFFu;  // index into teams_.containers (the first chunk's TEAM container)
        uint32_t group = 0;                // group k: anchor k mod (marker count)
    };
    void bt_fleet_placement(TacticalMode& mode, SimRng& rng, const std::vector<FleetEntry>& reg, const std::vector<size_t>& markers);
    void bt_fleet_arrival(TacticalMode& mode, SimRng& rng, const std::vector<FleetEntry>& reg);
    tactical::movement::fleet::HalfBox fleet_box(uint32_t type) const;            // cull-box half extents [M: model bounds]
    std::vector<tactical::movement::V2> fleet_offsets(uint32_t type) const;       // Squadron_Offsets (x, y)
    // The start fleet's hyperspace arrival (§1.9, L1_S4_REMAINING §3.4 "Hyperspace in"; #1171 docs/re/HYPERSPACE_IN.md
    // [H]). Unit record (container = none): timer ArrivalRec::kState5 (the vf82 call; the first service 0x627590 sets the start
    // and turns it to state 4), ArrivalRec::kState4 (state 4's first frame: timer := clamp(int(1, 4) + 5 trunc(4 f), 0, 24), one
    // synced draw, then the frame's + 1), then += 1 per frame unless the hyperspace hold is on; > 149: the finish. The start
    // puts the ship at target - D dir (D = hyperspace_in_distance(), dir its facing in xy); each frame from 25 adds
    // dir x hyperspace_in_speed(timer); the finish puts it on the target. arrival_hidden: the model hide switch. `composes`: a ship outside a team (its finish
    // 0x624dc0: lock released, a new coordinator holding its position - one space composition at the next step 10).
    // Container record: the TEAM container's lock (taken by the placement's vf82 0x62f800), released once none of its
    // members' records is left (0x630390: a new coordinator - one composition). Ascending id per kind.
public:  // #817 BattleAi host interface
    using ArrivalRec = ReinforcementArrival;
    // #1171 (docs/re/HYPERSPACE_IN.md, 0x49b680 [H]): the state-4 speed per frame (0 below 25 and past 149) and its sum D,
    // the distance a ship starts behind its spot (10803.76).
    static float hyperspace_in_speed(int32_t timer);
    static float hyperspace_in_distance();
    bool cancel_hyperspace(TacticalMode& mode, objects::ObjectId id);
    bool cinematic_arrival(objects::ObjectId id) const;
    bool cinematic_hyperspace_in(TacticalMode& mode, objects::ObjectId id, int32_t delay);
    // #1171 (0x626c80 / 0x6269f0 [H]): `id` is hidden by its hyperspace arrival (the model hide switch 0x264c80, as Lua
    // Hide): before frame 25, held, a reinforcing ship before 35, any other while 7000 or more from its spot.
    bool arrival_hidden(objects::ObjectId id) const;
    // #1171 (0x626c80 / 0x6269f0, vf 0x10(0x18) vf 0xc0 / 0xb8; the object service loop 0x3a6b80 [H]): state 4 suspends the
    // ship's REVEAL behaviour on its first frame below 25 and resumes it at 120; a suspended behaviour is not serviced, so
    // the ship's fog source stays as it was. [port] with f = 0.5 the first state-4 timer is 11 to 14, so this is
    // 1 <= timer < 120 (a held reinforcement at 0 has not suspended yet).
    bool arrival_reveal_suspended(objects::ObjectId id) const;
private:
    void arrival_service(TacticalMode& mode, SimRng& rng);  // tick: after the L1 motion services, before step 10
    void space_reinforce_arrivals(TacticalMode& mode, size_t first, uint32_t participant);  // units_[first..] start the arrival
    void arrival_start(TacticalMode& mode, ArrivalRec& r);  // #1171: target, dir, the ship moved to its start point
    void space_reinforce_arrived(uint32_t participant);                 // the 0x19 record when none is left
    bool arrival_locked(objects::ObjectId key) const;        // EngagementQueries::movement_locked
