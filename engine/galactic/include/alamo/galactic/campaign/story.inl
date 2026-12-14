// GalacticSim member declarations. Included inside the class in campaign.hpp.
    // ---- L1/S4 Lua + story operations (src/story_ops.cpp; owner: L1/S4) -----------------------------------------
    // Change_Owner (Lua GameObjectWrapper.Change_Owner and story; GE 4.2 "Forced transfers" for planets). False
    // when nothing changed: dead object, invalid player, same owner, or a member of a moving fleet [port].
    bool change_owner(ObjectHandle object, int32_t player);
    // STY1 lane B story rewards (src/story_ops.cpp; legacy docs/re/STORY_REWARDS_GALACTIC.md).
    // FORCE_RESPAWN §1.3: every queued respawn record of hero type `type`, on every planet, becomes due now. Returns the count.
    uint32_t force_hero_respawn(uint32_t type);
    // REMOVE_UNIT §1.4: silent removal (no death event, no bounty) of the live objects of `type`, any owner, newest first
    // as ObjectStore::find_all_of_type lists them [port]; `all` false removes only the first. Then, when `all` or nothing
    // was removed, the queued respawn records of `type` (or of a team type whose first Company_Units member is `type`)
    // are deleted (one record when !all). Returns objects removed + records deleted.
    uint32_t story_remove_units(uint32_t type, bool all);
    // MOVE_FLEET §1.6: the stationary fleets orbiting `from` whose owner passes the filter (1 = friend of `plot_player`, 3 =
    // not a friend; any other value selects nothing) are merged per owner into the first of that owner and sent along a
    // found route to `to` as that owner. Returns the number of fleets that began to move.
    uint32_t story_move_fleets(int32_t plot_player, PlanetIndex from, PlanetIndex to, uint32_t filter);
    // NEW_POWER_FOR_ALL / REMOVE_POWER_FROM_ALL: ability-ready test of a ground-activated ability of `owner`'s unit of
    // type `type`: Initially_Enabled, overridden by the story's power table.
    bool ability_ready(const SpecialAbilityDef& a, int32_t owner, uint32_t type) const;
    // Assemble_Fleet(units): the units (members of stationary fleets orbiting one planet, or units landed
    // on that planet's surface, owned by the first valid unit's owner; others skipped) gathered into one fleet. A
    // fleet that holds exactly those units is returned as is; otherwise a new fleet takes them (list order; a landed
    // unit is launched as by launch_units: off the surface, launch reveal; a1g t06, so the shipped scripts'
    // SpawnList + Assemble_Fleet of ground units at a planet flies them, legacy docs/re/COMMANDS.md FleetManagement "AssembleFleet")
    // and emptied fleets die. Returns the fleet index, kNoFleet when no unit qualifies.
    // Confirmed in game (2026-11-05, tools/probe_mod/a1h_assemble_fleet): starting, Lua-spawned and AI-owned
    // surface infantry are launched into the new fleet; a ship (in its own spawn fleet) + surface infantry give one new
    // fleet of exactly the two, not merged into the fleet already orbiting there. The skip rules are still [inferred].
    uint32_t assemble_fleet(std::span<const ObjectHandle> units);
    // Containment as GalacticSim keeps it (legacy docs/re/OBJECT_RUNTIME.md 3; the store holds no container for ships):
    // container_of = the fleet of a fleet member, the planet of a surface unit / structure / starbase /
    // stationary fleet, else the store's container. contents_of = a fleet's members (content order); a
    // planet's orbiting fleets (orbit order), surface units, structures, starbase; else the live objects whose
    // store container it is (insertion order).
    ObjectHandle container_of(ObjectHandle object) const;
    std::vector<ObjectHandle> contents_of(ObjectHandle object) const;
    uint32_t fleet_containing(ObjectHandle unit) const;  // live fleet whose contents hold `unit`, kNoFleet if none
    // The same answer between sim steps, where a unit sits in one fleet at most: the fleets of `owner` (the unit's owner,
    // nearly always its fleet's) are searched first, so most fleets are passed over on their owner.
    uint32_t fleet_containing(ObjectHandle unit, int32_t owner) const;
