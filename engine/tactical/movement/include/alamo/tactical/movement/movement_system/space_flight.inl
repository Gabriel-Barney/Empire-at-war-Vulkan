// MovementSystem member declarations. Included inside the class in movement_system.hpp.
    // Space flight: tick_space (movement_system_space.cpp) picks the model of the tick, lets it plan the units whose orders are
    // `due` (ascending index), takes the `next` step of every ship on its way from it, and flies the ships in order.
    struct FlightStep {
        SpacePose pose;
        uint32_t waypoint = 0;  // Unit::make_for
    };
    void idle_drift_pass(uint32_t frame, SimRng& rng);  // #714: after tick_space, serial, ascending index
    void tick_space(uint32_t frame, const ParallelFor& pf);
    Flight choose_flight(uint32_t frame);
    void fly_ship(Unit& u, const FlightStep& step, Flight model, uint32_t frame);
    void finish_flight(Unit& u, uint32_t frame);
    void start_space_turn(Unit& u, float to, uint32_t frame) const;
    static SpacePose space_turn_pose(const Unit& u, uint32_t frame);
    static void bank(Unit& u, float next_yaw);
    // What both models build on.
    V2 order_goal(const Unit& u) const {
        return cfg_.mode == MoveMode::Space && u.d.locomotor == LocomotorKind::Default ? u.space_plan.asked : u.goal;
    }
    float cruise_speed(const Unit& u, float speed) const;
    SpaceRequest space_request(const Unit& u, uint32_t frame, const ThreatFn& threat) const;
    bool take_space_path(Unit& u, SpacePath& path, uint32_t frame);
    // Planned flight (movement_system_planned.cpp).
    void plan_timed_paths(const std::vector<uint32_t>& due, uint32_t frame, const ParallelFor& pf);
    void play_timed_paths(std::vector<FlightStep>& next, uint32_t frame, const ParallelFor& pf);
    SpaceRequest timed_path_request(const Unit& u, uint32_t frame, const ThreatFn& threat) const;
    float playback_rate(const Unit& u) const;
    // Steered flight (movement_system_steered.cpp).
    void plan_steered_routes(const std::vector<uint32_t>& due, uint32_t frame, const ParallelFor& pf);
    void steer_ships(std::vector<FlightStep>& next, uint32_t frame, const ParallelFor& pf);
    void track_steered(const Unit& u, uint32_t frame);  // the occupancy has a steered ship where it is, without its route
    struct SteerField;
    FlightStep steer_ship(uint32_t i, float pace, const SteerField& field, std::vector<SpaceOccupancy::StaticObs>& sobs) const;
    V2 steer_clear(uint32_t i, V2 v_pref, float max_spd, const SteerField& field, std::vector<SpaceOccupancy::StaticObs>& sobs) const;
    void separate_demo_ships(std::vector<FlightStep>& next, const SteerField& field, uint32_t frame);
