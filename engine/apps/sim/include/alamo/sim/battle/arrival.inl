    enum class ArrivalCause : uint8_t { Start, Reserve, Map, Pad, Squadron, Wingman, Spawn, GarrisonExit };
    struct ArrivalPolicy;
    static ArrivalPolicy arrival_policy(ArrivalCause cause, bool member = false);
    // A map placement, building or launch creates a new, battle-only participant. A single script or ability
    // spawn supplies its requested pose too, which can differ from the store's pose.
    struct NewArrival {
        ArrivalCause cause;
        int32_t owner;
        float health = 1.0f;
        uint32_t container = 0xFFFFFFFFu;
        Vec3 pos{}, facing{};
        bool l1_props = false;  // a single script spawn outside the tables still joins the L1 systems
    };
    // Returns the participant index or 0xFFFFFFFFu if the object did not become a battle unit.
    uint32_t adopt_unit(TacticalMode& mode, objects::ObjectHandle h, SimRng* rng, const NewArrival& a);
    // deploy has an id-order barrier: create all members and movers, then the teams, then register the members.
    void place_member(TacticalMode& mode, ArrivalCause cause, uint32_t participant, const objects::SpawnParams& sp,
                      objects::ObjectHandle h, tactical::movement::UnitDesc& md);
    void register_members(TacticalMode& mode, ArrivalCause cause, size_t first, SimRng& rng);
    Unit& register_arrival(TacticalMode& mode, Unit& u, const ArrivalPolicy& p, SimRng& rng, bool leader, float health);

    // #2307: deployment needs the movement class and layer before spawning. Other paths know the pose already.
    tactical::movement::UnitDesc arrival_mover(uint32_t type) const;
    void add_arrival_mover(const Unit& u, const ArrivalPolicy& p, Vec3 pos, Vec3 facing, tactical::movement::UnitDesc& md);
    void add_arrival_mover(const Unit& u, const ArrivalPolicy& p, Vec3 pos, Vec3 facing);
    void restore_garrison_mover(TacticalMode& mode, const Unit& u, Vec3 at, objects::ObjectId holder);
