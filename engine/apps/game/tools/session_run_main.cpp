// alamo_session_run - q6 t02: starts a GameSession (render-free, as alamo_game does after the menus) on any data set and
// ticks it, printing the players, their AI types, the starting forces and how far the session got. For trying mods
// without the menus.
//
//   alamo_session_run [--game DIR] [MODPATH=..] (--campaign NAME [--faction F] | --skirmish MAP --human F --ai F
//                     [--units-human T[*N],..] [--units-ai T[*N],..])
//                     [--ticks N] [--seed S] [--difficulty 0..2] [--workers N] [--no-galactic-ai] [--no-tactical-ai] [--trace-galactic]
//   --game defaults to ALAMO_FOC_DATA. Exit 0: started and ticked, 1: load / start failed, 2: usage.
//   Example (Thrawn's Revenge): alamo_session_run --game "...\corruption" MODPATH="...\32470\1125571106"
//                               --campaign Thrawn_Empire --ticks 3000
#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "alamo/game/game_session.hpp"
#include "alamo/jobs/job_system.hpp"

using namespace alamo;

namespace {

int usage() {
    std::fprintf(stderr,
                 "usage: alamo_session_run [--game DIR] [MODPATH=..] (--campaign NAME [--faction F] | --skirmish MAP --human F --ai F [--units-human T[*N],..] [--units-ai T[*N],..])\n"
                 "                         [--ticks N] [--seed S] [--difficulty 0..2] [--workers N] [--no-galactic-ai] [--no-tactical-ai] [--trace-galactic] [--structures]\n");
    return 2;
}

std::string faction_name(const game::GameData& d, uint32_t f) { return f < d.rules.factions.size() ? d.rules.factions[f].name : "?"; }

void print_galaxy(const game::GameData& d, const game::GameSession& s, bool list_units) {
    const galactic::GalacticSim* g = s.galaxy();
    if (!g) return;
    const std::vector<std::string>& types = s.ai_types();
    for (size_t p = 0; p < g->players().size(); ++p) {
        const galactic::PlayerState& ps = g->players()[p];
        size_t fleets = 0, units = 0, planets = 0;
        for (const galactic::FleetState& f : g->fleets())
            if (f.alive && f.owner == static_cast<int32_t>(p)) {
                ++fleets;
                units += f.contents.size();
            }
        for (const galactic::PlanetState& pl : g->planets())
            if (pl.owner == static_cast<int32_t>(p)) ++planets;
        std::printf("  player %zu %-20s %s ai_type=%-24s credits %.0f planets %zu fleets %zu (%zu units)\n", p, faction_name(d, ps.faction).c_str(),
                    ps.human ? "human" : ps.ai ? "AI   " : "-    ", p < types.size() && !types[p].empty() ? types[p].c_str() : "(none)",
                    static_cast<double>(ps.account.credits), planets, fleets, units);
        if (!list_units) continue;
        std::string names;
        for (const galactic::FleetState& f : g->fleets())
            if (f.alive && f.owner == static_cast<int32_t>(p))
                for (const objects::ObjectHandle h : f.contents) names += " " + d.rules.types[g->store().type(h)].name;
        for (const galactic::PlanetState& pl : g->planets())
            for (const objects::ObjectHandle h : pl.surface)
                if (g->store().alive(h) && g->store().owner(h) == static_cast<int32_t>(p)) names += " [" + d.rules.types[g->store().type(h)].name + "]";
        if (!names.empty()) std::printf("    units:%s\n", names.c_str());
    }
}

// One line per owned planet: structures|planet|faction|human|max starbase level|ground slots|starbase|orbital structures|ground structures.
void print_structures(const game::GameData& d, const game::GameSession& s) {
    const galactic::GalacticSim* g = s.galaxy();
    if (!g) return;
    const auto type_name = [&](uint32_t t) { return t < d.rules.types.size() ? d.rules.types[t].name : std::string(); };
    std::printf("day %d\n", g->galactic_day());
    for (PlanetIndex p = 0; p < g->planets().size(); ++p) {
        const galactic::PlanetState& ps = g->planets()[p];
        if (!ps.is_planet || ps.owner < 0) continue;
        const galactic::PlayerState& owner = g->players()[static_cast<size_t>(ps.owner)];
        const galactic::TypeInfo& type = d.rules.types[g->store().type(ps.object)];
        std::string orbit, ground;
        for (const objects::ObjectHandle h : ps.structures) {
            if (!g->store().alive(h)) continue;
            std::string& list = g->is_live_ground_structure(h) ? ground : orbit;
            list += (list.empty() ? "" : ",") + type_name(g->store().type(h));
        }
        std::printf("structures|%s|%s|%d|%d|%d|%s|%s|%s\n", g->map().planets.name[p].c_str(), faction_name(d, owner.faction).c_str(), owner.human ? 1 : 0,
                    type.max_space_base, type.ground_structure_slots, type_name(g->starbase_type(p)).c_str(), orbit.c_str(), ground.c_str());
    }
}

// Observe the post-tick galaxy without submitting any commands. Count a multi-hop route once,
// and distinguish the final target from an intermediate planet along the route.
struct CampaignTrace {
    struct Trip {
        int32_t departure, player;
        uint32_t destination;
    };
    std::map<objects::ObjectId, Trip> trips;
    size_t decisions = 0;
    int32_t last_frame = -1;

    void sample(const game::GameSession& session) {
        const auto* g = session.galaxy();
        if (!g || g->frame() == last_frame) return;
        last_frame = g->frame();
#ifdef ALAMO_GAME_HAVE_GALACTIC_AI
        const auto log = session.galactic_decisions();
        for (; decisions < log.size(); ++decisions) {
            const auto& d = log[decisions];
            std::printf("decision %" PRId64 " p%d %s\n", d.frame, d.player, d.text.c_str());
        }
#endif
        const auto& names = g->map().planets.name;
        for (const auto& fleet : g->fleets()) {
            if (!fleet.alive || !g->store().alive(fleet.object)) continue;
            const auto id = g->store().id(fleet.object);
            if (!fleet.moving || fleet.path.empty()) {
                const auto it = trips.find(id);
                if (it != trips.end() && fleet.planet < names.size()) {
                    std::printf("stop %d p%d fleet=%u at=%s elapsed=%d reached=%d\n", last_frame, it->second.player,
                                static_cast<uint32_t>(id), names[fleet.planet].c_str(), last_frame - it->second.departure,
                                it->second.destination == fleet.planet ? 1 : 0);
                    trips.erase(it);
                }
                continue;
            }
            const auto dest = fleet.path.back();
            if (dest >= names.size() || fleet.from >= names.size() || trips.contains(id)) continue;
            trips.emplace(id, Trip{last_frame, fleet.owner, dest});
            size_t ground = 0;
            for (const auto unit : fleet.contents)
                if (g->rules().types[g->store().type(unit)].kind == galactic::UnitKind::GroundUnit) ++ground;
            std::printf("depart %d day=%d p%d fleet=%u from=%s to=%s owner=%d units=%zu ground=%zu\n",
                        last_frame, g->galactic_day(), fleet.owner, static_cast<uint32_t>(id), names[fleet.from].c_str(),
                        names[dest].c_str(), g->planets()[dest].owner, fleet.contents.size(), ground);
        }
    }
};

}  // namespace

int main(int argc, char** argv) {
    std::string root;
    std::vector<std::string> args;
    game::SessionSpec spec;
    uint64_t ticks = 1800;
    int32_t workers = 2;
    bool skirmish = false;
    bool trace_galactic = false, structures = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (a == "--game") root = next();
        else if (a == "--campaign") spec.campaign = next();
        else if (a == "--faction") spec.faction = next();
        else if (a == "--skirmish") skirmish = true, spec.skirmish_map = next();
        else if (a == "--human") spec.skirmish.human_faction = next();
        else if (a == "--ai") spec.skirmish.ai_faction = next();
        else if (a == "--units-human" || a == "--units-ai") {  // comma-separated type names, TYPE*N repeats
            std::vector<std::string>& out = a == "--units-human" ? spec.skirmish.units_human : spec.skirmish.units_ai;
            const std::string list = next();
            for (size_t p = 0; p <= list.size();) {
                const size_t e = std::min(list.find(',', p), list.size());
                std::string item = list.substr(p, e - p);
                uint32_t n = 1;
                if (const size_t star = item.find('*'); star != std::string::npos) {
                    n = static_cast<uint32_t>(std::strtoul(item.c_str() + star + 1, nullptr, 10));
                    item.resize(star);
                }
                for (uint32_t k = 0; k < n && !item.empty(); ++k) out.push_back(item);
                p = e + 1;
            }
        }
        else if (a == "--ticks") ticks = std::strtoull(next().c_str(), nullptr, 10);
        else if (a == "--seed") spec.seed = static_cast<uint32_t>(std::strtoul(next().c_str(), nullptr, 10));
        else if (a == "--difficulty") spec.difficulty = std::atoi(next().c_str());
        else if (a == "--workers") workers = std::atoi(next().c_str());
        else if (a == "--no-galactic-ai") spec.galactic_ai = false;
        else if (a == "--no-tactical-ai") spec.tactical_ai = false;
        else if (a == "--trace-galactic") trace_galactic = spec.ai_decision_log = true;
        else if (a == "--structures") structures = true;
        else if (a.find('=') != std::string::npos) args.push_back(a);
        else return usage();
    }
    if (root.empty())
        if (const char* env = std::getenv("ALAMO_FOC_DATA")) root = env;
    if (root.empty() || (skirmish ? spec.skirmish_map.empty() : spec.campaign.empty())) return usage();
    spec.kind = skirmish ? game::SessionKind::Skirmish : game::SessionKind::Campaign;

    game::GameData data;
    std::string err;
    if (!game::load_game_data(root, args, data, &err)) {
        std::fprintf(stderr, "load failed: %s\n", err.c_str());
        return 1;
    }
    std::printf("data: %zu factions, %zu types, %zu load diagnostics, AI data %s\n", data.rules.factions.size(), data.rules.types.size(),
                data.diagnostics.size(), data.ai ? "loaded" : "missing");
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    game::GameSession s(data, js, spec);
    std::vector<std::string> diag;
    const bool ok = s.start(&diag);
    for (const std::string& m : diag) std::printf("start: %s\n", m.c_str());
    if (!ok) {
        std::printf("session did not start\n");
        return 1;
    }
    std::printf("started: %s, local player %d\n", skirmish ? spec.skirmish_map.c_str() : spec.campaign.c_str(), s.local_player());
    print_galaxy(data, s, skirmish);
    uint64_t battle_ticks = 0, battles = 0;
    bool was_in_battle = false;
    CampaignTrace trace;
    for (uint64_t t = 0; t < ticks; ++t) {
        s.tick();
        if (trace_galactic) trace.sample(s);
        const bool in = s.in_battle();
        if (in && !was_in_battle) {
            ++battles;
            std::printf("tick %" PRIu64 ": battle %" PRIu64 " started\n", s.ticks(), battles);
        }
        if (!in && was_in_battle) std::printf("tick %" PRIu64 ": battle %" PRIu64 " ended\n", s.ticks(), battles);
        battle_ticks += in ? 1u : 0u;
        was_in_battle = in;
        if (s.skirmish_over()) {
            std::printf("tick %" PRIu64 ": skirmish over\n", s.ticks());
            break;
        }
    }
    std::printf("ran %" PRIu64 " ticks (%" PRIu64 " in battle, %" PRIu64 " battles), galactic AI orders %" PRIu64 ", commands applied %" PRIu64
                " rejected %" PRIu64 "\n",
                s.ticks(), battle_ticks, battles, s.galactic_ai_orders(), s.host().commands_applied(), s.host().commands_rejected());
    print_galaxy(data, s, false);
    if (structures) print_structures(data, s);
    if (const sim::ObjectScriptHost* os = s.host().object_scripts()) {  // object-script diagnostics
        const sim::ObjectScriptHost::Stats& st = os->stats();
        std::printf("object scripts: %" PRIu64 " attached, %" PRIu64 " load failures, %" PRIu64 " pumps, %" PRIu64
                    " thread errors, %zu live, %" PRIu64 " errors\n",
                    st.attached, st.load_failures, st.pumps, st.thread_errors, os->live(), os->error_total());
        for (const auto& [text, n] : os->error_counts()) std::printf("object script error x%" PRIu64 ": %s\n", n, text.c_str());
    }
    return 0;
}
