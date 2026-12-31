#pragma once

#include "alamo/sim/story_session.hpp"

#include "alamo/core/ascii.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "alamo/lua/presentation.hpp"
#include "alamo/lua/story_events.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/lua/players.hpp"

namespace alamo::sim {

inline constexpr double kDefaultServiceRate = 0.2;  // PGStateMachine Base_Definitions: ServiceRate = 0.2

// Event / reward parameter i as text ("" when absent).
inline std::string param_text(const std::vector<lua::StoryParam>& v, size_t i) {
    return i < v.size() ? std::string(ascii_trim(v[i].text)) : std::string();
}

// Wave 2b: player -> faction index (StoryModel::faction_of; FILTER_* compare factions, legacy docs/re/SCRIPT_GAPS.md §4.5).
inline std::function<int32_t(int32_t)> faction_resolver(const galactic::GalacticSim& sim) {
    const galactic::GalacticSim* s = &sim;
    return [s](int32_t p) -> int32_t {
        if (p < 0 || static_cast<size_t>(p) >= s->players().size()) return -1;
        const uint32_t f = s->players()[static_cast<size_t>(p)].faction;
        return f < s->rules().factions.size() ? static_cast<int32_t>(f) : -1;
    };
}

// ------------------------------------------------------------------------------------------------ data
struct StorySession::Script {
    uint32_t plot = 0;
    std::string name;
    std::unique_ptr<lua::LuaVm> vm;
    double rate = kDefaultServiceRate;
    double last_service = 0.0;
    bool serviced = false;
    size_t errors_seen = 0;
    bool from_save = false;  // #954: made by name for a load, nothing run; read_scripts fills it (ScriptLoad::FromSave)
};

struct StorySession::Families {
    lua::LuaPlayerWorld players;
    lua::ObjectBridge bridge;
    lua::PresentationLog presentation;
    // the galactic mode's plot table over the galactic sets' models in load order (legacy docs/re/STORY.md §2.4: Get_Story_Plot,
    // STORY_ELEMENT, TRIGGER_EVENT and Lua Story_Event reach every player's plots). Outlives the sets' VMs.
    lua::StoryTable table;
    // #1930 / 09g: session-scoped GlobalValue fallback store forwarded to tactical plot VMs in load_tactical().
    lua::GlobalValueStore* fallback_values = nullptr;
    // #1886: entries dropped when StorySession::log_ rolls over (observational; not saved or hashed).
    uint64_t log_dropped = 0;
};

struct StorySession::Set {
    int32_t player = -1;
    uint32_t number = 0;  // plot set number in the log (galactic: index; tactical: after the galactic ones)
    std::string file;                  // galactic: the plots file
    std::vector<TacticalPlots> files;  // tactical: the plots files, load order
    std::string sandbox_plot;  // #1214: the sandbox plot this tactical set holds after `files`' plots ("" = none)
    lua::StoryModel model;
    std::vector<Script> scripts;
    size_t fired_seen = 0;
    bool credits_seen = false;  // ACCUMULATE stand-in: credits at the last poll
    float last_credits = 0.0f;
};

// Wave 2a: the last battle begun (begin_battle), for the INVASION_BOUNCED routing. (WIN/LOSE_BATTLES read the
// orbit record instead; the snapshot's CategoryMask list and base flag went, a version 6 save still carries them.)
struct StorySession::Battle {
    PlanetIndex planet = kInvalidPlanet;
    int32_t kind = 0;  // 1 land, 2 space (the S10 battle events' value)
    int32_t attacker = -1, defender = -1;
    std::vector<std::pair<int32_t, std::string>> names;  // (owner, type name) per unit and team member, request order
};

// Wave 2a: the attached tactical story of a running battle.
struct StorySession::Tactical {
    struct Pending {
        StoryTrigger trigger;
        TacticalStoryEvent kind = TacticalStoryEvent::Count;
        int32_t owner = -1;
        std::string target;
        double distance = -1.0;
        std::vector<std::string> heroes;  // Destroyed: hero type names (DEFEAT_HERO)
        bool has_position = false;        // wave 2b: UnitCommanded destination
        double x = 0.0, y = 0.0, z = 0.0;
    };
    std::vector<lua::StoryEvent> events(const Pending& p, const StorySession& session) const;  // what `p` raises, in order
    std::unique_ptr<Set> set;  // nullptr: no tactical plots for this battle
    objects::ObjectStore* store = nullptr;
    lua::ObjectBridge* bridge = nullptr;
    std::unique_ptr<lua::ObjectBridge> own_bridge;
    uint64_t start_frame = 0;
    uint32_t start_particle_seq = 0;  // #2401: PresentationLog::next_seq() when the battle attached
    double spf = 1.0 / 30.0;
    std::function<bool(int32_t, bool)> side_destroyed;
    std::function<bool(int32_t, double, double, double)> fog_point_visible;  // wave 2b hooks (fog agent)
    std::function<bool(int32_t, int32_t)> fog_object_visible;
    std::vector<Pending> pending;
    // mcx4 t09 (MCX4_GAL2_RE_ANSWERS Q5): the sandbox plot's spawner objectives (SET_SANDBOX_OBJECTIVES builder 0x32bd10)
    // of a campaign land battle, run here without the sandbox plot files: armed by begin_battle, built at story time
    // 2 s, one entry per hostile spawner type. Saved with the tactical story (v9).
    bool sandbox = false, sandbox_built = false;
    int32_t sandbox_player = -1;
    std::vector<objects::TypeIndex> sandbox_types;
    std::vector<uint8_t> sandbox_paid;
};

}  // namespace alamo::sim
