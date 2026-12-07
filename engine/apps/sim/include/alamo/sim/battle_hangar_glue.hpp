// #822 (architecture roadmap #794, phase A4): the battle's hangar and production rules behind an interface of their own.
//
//   BattleHangarHost  what the rules read from a battle (players and factions, the battle tables, units, participants,
//                     the production queues, the station-upgrade tech bonus). Const queries only.
//   BattleHangarGlue  the rules over one host: the tactical build check and its parts (legacy check 0x497140), the AI's
//                     builder lists, the production queue of a type and its human cap, the battle tech level, and the
//                     ring spot of a launched single ship (0x595650). Nothing here writes battle state or draws from an
//                     RNG; the hangar, production and upgrade state stays in TacticalBattle (saved and hashed there).
//
// TacticalBattle is the live host (tactical_battle_hangar.cpp; TacticalBattle::hangar_rules()); tests use a fake one
// (engine/apps/sim/tests/test_hangar_glue.cpp), so the rules need no campaign, session or battle.
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "alamo/core/galaxy.hpp"  // Vec3
#include "alamo/objects/game_object_types_fwd.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/objects/type_tags.hpp"

namespace alamo::tactical::hangar {
class TacticalProduction;
}

namespace alamo::sim {

// The skirmish gates of the build check (BattleConfig::skirmish / skirmish_options).
struct HangarSkirmishOptions {
    bool skirmish = false;       // a skirmish battle (the _Multiplayer lists and the options below)
    bool set = false;            // the options were given (BattleConfig::SkirmishOptions::set)
    bool heroes = true;          // bit 0x1: named heroes buildable
    bool super_weapons = true;   // bit 0x4: skirmish super weapons buildable
};

class BattleHangarHost {
public:
    virtual ~BattleHangarHost() = default;

    // --- data ---
    virtual const objects::GameObjectTypes& types() const = 0;
    // Tactical_Buildable_Objects_Multiplayer in a skirmish, else _Campaign (#660).
    virtual const objects::ListTag& buildable_list_tag() const = 0;
    virtual bool in_battle_tables(uint32_t type) const = 0;  // the type is one of the battle's (types_used)
    virtual HangarSkirmishOptions skirmish_options() const = 0;
    virtual int32_t tactical_price(objects::TypeIndex type) const = 0;  // TacticalBattle::tactical_price
    virtual float build_time_multiplier() const = 0;    // GameConstants Tactical_Build_Time_Multiplier
    virtual int32_t max_build_queue() const = 0;        // GameConstants Max_Build_Queue
    virtual std::string_view type_name(objects::TypeIndex type) const = 0;  // the galactic type's name ("" none)

    // --- players (the galactic player list) ---
    virtual size_t player_count() const = 0;
    virtual uint32_t faction(int32_t player) const = 0;  // 0 <= player < player_count()
    virtual std::string_view faction_name(uint32_t faction) const = 0;  // "" for an unknown faction
    virtual bool human(int32_t player) const = 0;        // 0 <= player < player_count()
    virtual int32_t galactic_tech_level(int32_t player) const = 0;  // 0 <= player < player_count()
    // the galactic campaign's built count of the type (GalacticSim player `built`); 0 <= player < player_count()
    virtual int64_t galactic_built(int32_t player, uint32_t type) const = 0;
    virtual int32_t tech_bonus(int32_t player) const = 0;  // this battle's station-upgrade levels; 0 out of range

    // --- the battle ---
    virtual uint32_t battle_players() const = 0;          // the host's player count (valid map owner ids)
    virtual bool allied(int32_t a, int32_t b) const = 0;  // relation 0 (0x39a2c0)
    virtual bool friendly(int32_t a, int32_t b) const = 0;  // the battle's combat diplomacy says not enemies (false without one)
    // every battle unit in record order, with alive && !retreated
    virtual void units(std::vector<std::pair<objects::ObjectId, bool>>& out) const = 0;
    virtual bool unit_live(objects::ObjectId id) const = 0;  // the last unit record of the id is alive and not retreated
    // `player`'s participants of `type` that wait in the reinforcement pool or are on the field with a live unit
    virtual uint32_t participants(int32_t player, uint32_t type) const = 0;
    virtual bool production_enabled() const = 0;
    virtual const tactical::hangar::TacticalProduction* production() const = 0;  // null when not enabled
};

class BattleHangarGlue {
public:
    explicit BattleHangarGlue(const BattleHangarHost& host) : host_(&host) {}

    // The build manager queue of a type (Tactical_Production_Queue - 2: 0 units, 1 upgrades; -1 not buildable in a battle).
    int32_t queue_of(objects::TypeIndex type) const;
    // A human player already holds Max_Build_Queue entries in the type's queue (an AI player is not limited).
    bool queue_full(int32_t player, objects::TypeIndex type) const;
    // galactic tech + this battle's station-upgrade bonus (tech_bonus: that bonus alone)
    int32_t tech(int32_t player) const;
    int32_t tech_bonus(int32_t player) const { return host_->tech_bonus(player); }

    // 0 ok, 1 not buildable here, 4 prerequisite missing, 5 build limit reached (BuildOptionInfo::block values).
    uint8_t build_check(const objects::ObjectStore& st, int32_t player, objects::ObjectId builder, objects::TypeIndex type) const;
    bool buildable(const objects::ObjectStore& st, int32_t player, objects::ObjectId builder, objects::TypeIndex type) const {
        return build_check(st, player, builder, type) == 0;
    }
    // #646: build_check in parts. type_buildable: its tests before the builder (false: 1); type_priced: the type-only tests
    // after the buildable list (false: 1); build_limits: the tests after those (0, 4 or 5; they never read the builder).
    bool type_buildable(int32_t player, objects::TypeIndex type) const;
    bool type_priced(objects::TypeIndex type) const;  // #663: a price and a build time (after the list; type only)
    // The store's active objects per (type, owner), counted once for many build_limits calls (`counts`: what its object
    // scans count; null: it scans the store).
    struct TypeCounts {
        std::vector<std::pair<uint64_t, uint32_t>> n;  // ((type << 32) | uint32(owner), count), ascending
        uint32_t get(objects::TypeIndex type, int32_t owner) const;
    };
    static TypeCounts type_counts(const objects::ObjectStore& st);
    // queued false: the current limits count live objects only, without the queued orders (the listing test 0x288b80).
    uint8_t build_limits(const objects::ObjectStore& st, int32_t player, objects::TypeIndex type, const TypeCounts* counts = nullptr,
                         bool queued = true) const;
    // #697 (0x288b80, the tactical build bar's listing test [H]): a type the bar lists at all. Its prerequisites are owned,
    // its limits not reached by the lifetime and live counts (queued orders do not count: a limit reached only through
    // the queue leaves the button listed and disabled, 0x288d70), and the player owns no object of a later upgrade level
    // (the Next_Upgrade_Level_Type chain, type +0xa70). A type failing it is left off the bar, not shown disabled.
    bool bar_listed(const objects::ObjectStore& st, int32_t player, objects::TypeIndex type) const;
    // #646: for each of `types`, the player's active objects (ascending id) for which build_check is not 1 (the AI's
    // tactical_builders), in one pass over the battle's live units. `rows` (optional, kept by the caller across calls): the
    // builder types' faction-row tokens (their match keys: trimmed, upper case), per (builder type, faction) - type data,
    // never stale within a battle.
    using RowCache = std::unordered_map<uint64_t, std::vector<std::string>>;
    void builders(const objects::ObjectStore& st, int32_t player, std::span<const objects::TypeIndex> types,
                  std::vector<std::vector<objects::ObjectId>>& out, RowCache* rows = nullptr) const;

    // A launched single ship's spot (STATION_HANGARS_SOUND §2.5, #327 t05 0x595650 [H]): the first free spot on the rings
    // r = 0, 200, ..., 800 around `center`, 45 degree steps [port: "free" = none of `occupied` (the live battle units'
    // positions) within 100 units in the plane]. False (at = center) when no spot is free.
    static bool ring_spot(Vec3 center, std::span<const Vec3> occupied, Vec3& at);

private:
    const BattleHangarHost* host_;
};

}  // namespace alamo::sim
