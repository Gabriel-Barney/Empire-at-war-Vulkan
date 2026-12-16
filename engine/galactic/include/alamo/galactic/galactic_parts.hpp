// #829 (architecture roadmap #794, ARCH5): the domain parts of GalacticSim's state. Design: the #829 design comment.
// GalacticSim stays the one mutation owner; each part is one of its members and groups the state of one domain:
//
//   GalacticObjectRecords  records_   the per-object side tables keyed by ObjectId (company survivors, paid costs,
//                                     galactic stealth, Prefer_Ground_Over_Space, names, structure slots, fleet leads)
//   GalacticVictory        victory_   the galactic victory monitor: event-driven claims, the story hold and its deferred
//                                     tests (saved), and the records built from the campaign's rules (rebuilt)
//   GalacticReveal         reveal_    the local player and the reveal switches (GRC 1). The per-planet revealed bytes,
//                                     delays and visibility lists stay in PlanetState.
//   GalacticStoryRules     story_     the story's campaign rules (StoryGates, owned and saved by the story session) and the
//                                     campaign's auto-resolve rules
//   GalacticSim::Hooks     hooks_     the host's listeners and callbacks (campaign.hpp; not saved, not hashed)
//
// Save and CRC: GalacticSim::write / read (galactic_save.cpp) and hash_state with its hash_* tails name every field
// themselves, in the order they always had; grouping the fields into parts moves no byte. Per field: [saved, hashed],
// [saved, unhashed] or [rebuilt] (set again by start() / the host with the same setup before read()). The ledger
// (src/galactic_ledger.hpp) lists the parts; the field kinds are the comments below.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "alamo/core/galaxy.hpp"
#include "alamo/galactic/victory_rules.hpp"
#include "alamo/objects/object_store.hpp"

namespace alamo::galactic {

// OI galactic: an event-driven galactic victory (STRATEGIC_GAPS 1.4: 0x343b90 "VICTORY - Victory type %d"), recorded
// by the sim whatever the campaign's conditions; victory.hpp grants it to players whose side lists the type once the
// countdown (mode frames) ran out. Types: 3 Super_Weapon_Destruction, 6 Super_Weapon_Destroys_Last_Enemy_Planet,
// 7 Super_Weapon_Kills_Enemy_Leader.
struct VictoryClaim {
    int32_t player = -1;
    uint8_t type = 0;
    int32_t frame = 0;      // mode frame of the declaration
    int32_t countdown = 0;  // frames
};

// STY1 lane B: the campaign rules the story rewards switch (legacy docs/re/STORY_REWARDS_GALACTIC.md). Plain data owned,
// saved and hashed by the story session (sim::StorySession), handed to the sim with GalacticSim::set_story_gates; every
// default leaves the game as it was without a story. `planet` holds one bit set per planet row (sized on first write).
struct StoryGates {
    static constexpr uint8_t kRestricted = 1;    // SET_PLANET_RESTRICTED
    static constexpr uint8_t kNoInvasion = 2;    // ENABLE_INVASION planet 0
    static constexpr uint8_t kNoSabotage = 4;    // RESTRICT_SABOTAGE planet 1
    static constexpr uint8_t kNoCorruption = 8;  // RESTRICT_CORRUPTION planet 1
    // mcx6 (STORY_REWARDS_GALACTIC §1.21): the manager's black-market list (+0x2d0, RESTRICT_BLACK_MARKET) and its
    // all-abilities list (+0x2a0, RESTRICT_ALL_ABILITIES and SET_PLANET_RESTRICTED P3). Retail reads both only in the
    // human's galactic planet-ability slot (0x3d2020); the sim has no reader, the game host reads story_gates().
    static constexpr uint8_t kNoBlackMarket = 16;
    static constexpr uint8_t kNoAbilities = 32;
    std::vector<uint8_t> planet;
    bool direct_invasion_disabled = false;  // DISABLE_DIRECT_INVASION
    bool fleet_combine = true;              // ENABLE_FLEET_COMBINE
    bool bounty_collection = true;          // ENABLE / DISABLE_BOUNTY_COLLECTION
    bool campaign_victory_movie = false;    // ENABLE_CAMPAIGN_VICTORY_MOVIE
    // mcx6 (§1.21): ENABLE_SABOTAGE (+0x29a, ctor 1): off = a human player's sabotage is refused (the AI's path reads
    // neither this nor the lists). ENABLE_COMBAT_CINEMATIC (+0x29c, ctor 1): off = the game host's cinematic-view key
    // does nothing (no sim reader).
    bool sabotage_enabled = true;
    bool combat_cinematic = true;
    // mcx6 SET_PLANET_SPAWN (§1.8): the planet block's spawn map (+0x2d0), one entry per (planet, key); `key` = Reward_Param2
    // as written (retail keys the map by its CRC: crc = alamo::crc32 of it), chance = atof(Reward_Param3). An existing key is
    // overwritten; nothing removes one. Read at every tactical battle start at that planet (0x4b71c0, map order = ascending
    // crc): TacticalBattle::apply_planet_spawn.
    struct PlanetSpawn {
        PlanetIndex planet = kInvalidPlanet;
        uint32_t crc = 0;
        std::string key;
        float chance = 0.0f;
        friend bool operator==(const PlanetSpawn&, const PlanetSpawn&) = default;
    };
    std::vector<PlanetSpawn> planet_spawn;  // sorted by (planet, crc)
    // mcx6 STATISTIC_CHANGE (§1.17): per planet row, the planet block's political control (+0x22c, read instead of the
    // planet type's Political_Control) and max starbase level (+0x238, the AI's MaxStarbaseLevel); kUnsetStat = not
    // written (the type's / map's value). The income base (+0x228) is PlanetState::base_value.
    static constexpr int32_t kUnsetStat = INT32_MIN;
    std::vector<int32_t> political_control, max_starbase;
    int32_t stat(const std::vector<int32_t>& v, PlanetIndex row) const { return row < v.size() ? v[row] : kUnsetStat; }
    void set_stat(std::vector<int32_t>& v, PlanetIndex row, int32_t value) {
        if (row >= v.size()) v.resize(static_cast<size_t>(row) + 1, kUnsetStat);
        v[row] = value;
    }
    // The mcx6 fields above at their defaults (the story hash adds them only when not).
    bool mcx6_default() const {
        for (const uint8_t b : planet)
            if ((b & (kNoBlackMarket | kNoAbilities)) != 0) return false;
        for (const std::vector<int32_t>* v : {&political_control, &max_starbase})
            for (const int32_t x : *v)
                if (x != kUnsetStat) return false;
        return sabotage_enabled && combat_cinematic && planet_spawn.empty();
    }
    // NEW_POWER_FOR_ALL / REMOVE_POWER_FROM_ALL: the plot player's (type, ability name CRC) table, newest value wins.
    struct Power {
        int32_t player = -1;
        uint32_t type = 0;
        uint32_t name_crc = 0;  // special_name_crc(ability name)
        bool revoked = false;
        friend bool operator==(const Power&, const Power&) = default;
    };
    std::vector<Power> powers;
    // The story's own INVADE_PLANET reward is issued through the Invade command: not refused by the invasion gates. Transient.
    bool script_invade = false;
    uint8_t bits(PlanetIndex row) const { return row < planet.size() ? planet[row] : uint8_t{0}; }
    bool has(PlanetIndex row, uint8_t bit) const { return (bits(row) & bit) != 0; }
    void set(PlanetIndex row, uint8_t bit, bool on) {
        if (row >= planet.size()) {
            if (!on) return;
            planet.resize(static_cast<size_t>(row) + 1, uint8_t{0});
        }
        planet[row] = on ? static_cast<uint8_t>(planet[row] | bit) : static_cast<uint8_t>(planet[row] & ~bit);
    }
    bool is_default() const {
        for (const uint8_t b : planet)
            if (b != 0) return false;
        return !direct_invasion_disabled && fleet_combine && bounty_collection && !campaign_victory_movie && powers.empty() &&
               mcx6_default();
    }
};

// map1 t06 (REMAINING_GAPS 3.2 step 4): a galactic structure's tactical placement memory, written by the battle host when
// it places the structure on a map marker: obj +0x3ac (the slot index) and +0x3b0 (the marker's map object id). The next
// battle on that planet reuses the remembered marker before the normal placement (pass 1). The original keeps both on the
// object; the port keeps one record per galactic object id (id-ascending). Also GalacticSim::StructureSlot.
struct StructureSlot {
    int32_t object = objects::kNoObjectId;
    int32_t slot = -1;
    int32_t marker = -1;
};

// The per-object side tables (the original keeps each on the object). ObjectId-ascending unless noted.
struct GalacticObjectRecords {
    // #1616: one admission per attached particle in creation order, including duplicates. [saved v19, hashed]
    struct Particle {
        objects::ObjectId parent;
        int32_t owner;
        int32_t expires;
    };
    std::vector<Particle> particles;
    // mcx4 t22: a surviving company's member types (ObjectId, members). [saved v12, hashed]
    std::vector<std::pair<int32_t, std::vector<uint32_t>>> company_survivors;
    // #191: the credits paid for an object (ObjectId, credits); non-zero only. [saved v16, hashed]
    std::vector<std::pair<int32_t, float>> paid_costs;
    // OI galactic (SG 2.2): ObjectIds with the galactic stealth byte set. [saved, hashed in the "OIG1" tail]
    std::vector<int32_t> stealthed;
    // cu8f t04b: ObjectIds with Prefer_Ground_Over_Space false. [saved v5, hashed in the "OIG1" tail]
    std::vector<int32_t> ground_shy;
    // [port] fleet / ship names {ObjectId, name} (docs/DECISIONS.md "Fleet and ship names"). [saved v7, unhashed]
    std::vector<std::pair<int32_t, std::string>> names;
    // map1 t06 structure marker memory. [saved v9, hashed in the "MSL1" tail]
    std::vector<StructureSlot> structure_slots;
    // #515 fleet-lead units (UI record +0x32). [saved v17, hashed in the "PFL1" tail]
    std::vector<int32_t> pathfinders;
    // [port] Self-validating O(1) containment hints indexed by ObjectHandle::slot() [not saved, not hashed].
    mutable std::vector<uint32_t> unit_fleet_hint;
    mutable std::vector<PlanetIndex> unit_planet_hint;
};

// The galactic victory monitor (victory.cpp; claims in strategic.cpp).
struct GalacticVictory {
    std::vector<VictoryClaim> claims;                    // declaration order [saved, hashed in the "OIG1" tail]
    int32_t hold = 0;                                    // monitor hold (+0x5c) [saved, hashed once non-zero]
    std::vector<std::pair<int32_t, uint8_t>> deferred;   // {player, type}, monitor +0x60 [saved v6, hashed once non-empty]
    // From set_victory_rules (definition-derived) [rebuilt]
    VictoryRules rules;
    std::vector<VictoryRecord> records;  // player order, then the side's list order, implicit last
    std::vector<uint8_t> side;           // per player: 0 none, 1 human, 2 AI
};

// A new campaign's first GalacticReveal::meta_gen. No two campaigns of the process share a generation, so a cache keyed by
// (sim address, generation) cannot match a later campaign built at a freed one's address.
inline uint64_t first_meta_gen() {
    static std::atomic<uint64_t> campaigns{0};
    return (campaigns.fetch_add(1, std::memory_order_relaxed) + 1) << 32;
}

// GRC reveal (reveal.cpp; hashed in the "RVC1" tail once non-default).
struct GalacticReveal {
    int32_t local_player = -1;  // the first human player, pinned at start [saved, hashed]
    bool auto_reveal = true;    // galactic mode +0x340 [saved, hashed]
    bool sfx = false;           // presentation latch [saved, unhashed]
    uint64_t meta_gen = first_meta_gen();  // bumped on planet/player meta changes read by AI galaxy_fingerprint [not saved/hashed]
    uint64_t force_gen = 1;     // bumped on fleet/surface moves & orbit changes [not saved/hashed]
};

// The story's campaign rules and the campaign's auto-resolve rules (story_ops.cpp and the command gates).
struct GalacticStoryRules {
    StoryGates gates;                                              // set by the story session, which saves them [rebuilt]
    bool autoresolve_disabled = false;                             // !Is_Autoresolve_Allowed (story manager +0x41 at L14) [saved v10, unhashed]
    bool story_campaign = false;                                   // Is_Story_Campaign (0x140b303c2) [saved v10, unhashed]
    std::vector<std::pair<uint32_t, bool>> autoresolve_exclusions;  // story manager +0x268, (planet type, land) [saved v10, unhashed]
};

}  // namespace alamo::galactic
