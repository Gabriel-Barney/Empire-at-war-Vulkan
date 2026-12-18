// game-made benchmark saves and the map listing (benchmark_save.hpp).
#include "alamo/game/benchmark_save.hpp"
#include "alamo/game/host_text.hpp"
#include "benchmark_save_detail.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <map>

#include "alamo/game/game_session.hpp"
#include "alamo/game/save_games.hpp"
#include "alamo/game/skirmish_rules.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/bench_scenario.hpp"
#include "alamo/sim/map_spawn.hpp"
#include "alamo/terrain/terrain.hpp"

namespace alamo::game {

namespace {

// limit: guard --bench-scale option bound (benchmark only)
constexpr uint32_t kMaxScale = 16;
// limit: guard --bench-ships option bound (benchmark only; ships a side)
constexpr uint32_t kMaxShips = 2000;
constexpr uint64_t kBattleWaitTicks = 6000;  // the battle must be on the mode stack within 200 s of game time

void fail(std::string* err, std::string msg) {
    if (err) *err = std::move(msg);
}

bool parse_u64(const std::string& v, uint64_t& out) {
    const auto [p, ec] = std::from_chars(v.data(), v.data() + v.size(), out);
    return ec == std::errc() && p == v.data() + v.size() && !v.empty();
}

std::string upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

// A type's CategoryMask by name (a mod may give the categories other bits): Capital / Super first, then Frigate, then
// Corvette; Fighter / Bomber are craft, not ships.
enum class ShipClass : uint8_t { None, Capital, Frigate, Corvette, Fighter };
ShipClass ship_class(const objects::GameObjectTypes& types, objects::TypeIndex t) {
    bool cap = false, fri = false, cor = false, fig = false;
    for (const std::string_view c : types.get_list(t, objects::tags::CategoryMask)) {
        const std::string u = upper(std::string(c));
        cap |= u == "CAPITAL" || u == "SUPER";
        fri |= u == "FRIGATE";
        cor |= u == "CORVETTE";
        fig |= u == "FIGHTER" || u == "BOMBER";
    }
    return cap ? ShipClass::Capital : fri ? ShipClass::Frigate : cor ? ShipClass::Corvette : fig ? ShipClass::Fighter : ShipClass::None;
}

// The battle's ships on the field per owner, by category (a fighter / bomber squadron's craft counted apart, never as a
// ship): ", owner 0: 12 capital 40 frigate 80 corvette (132 ships), 210 fighters".
std::string battle_census(const GameSession& session) {
    const sim::TacticalMode* tm = session.host().modes().top_tactical();
    if (!tm) return {};
    const objects::ObjectStore& st = tm->primary();
    const objects::GameObjectTypes& types = tm->types();
    struct Count {
        uint32_t capital = 0, frigate = 0, corvette = 0, fighter = 0;
    };
    std::map<int32_t, Count> by_owner;
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.active(h) || st.owner(h) < 0) continue;
        const auto t = st.type(h);
        if (t >= types.size()) continue;
        const ShipClass k = ship_class(types, t);
        Count& c = by_owner[st.owner(h)];
        if (k == ShipClass::Capital) ++c.capital;
        else if (k == ShipClass::Frigate) ++c.frigate;
        else if (k == ShipClass::Corvette) ++c.corvette;
        else if (k == ShipClass::Fighter) ++c.fighter;
    }
    std::string out;
    for (const auto& [owner, c] : by_owner) {
        const uint32_t ships = c.capital + c.frigate + c.corvette;
        if (ships == 0 && c.fighter == 0) continue;
        out += ", owner " + std::to_string(owner) + ": " + std::to_string(c.capital) + " capital " + std::to_string(c.frigate) + " frigate " +
               std::to_string(c.corvette) + " corvette (" + std::to_string(ships) + " ships), " + std::to_string(c.fighter) + " fighters";
    }
    return out;
}

}  // namespace

// --bench-ships: the human side's ships attack-move onto the AI fleet's centre (as a player's select + right-click with the
// attack-move toggle, 127 ships a selection), so the two fleets fight instead of the human one idling. False when the battle
// holds no ships of either side or an order was refused.
bool bench_order_engage(GameSession& session, std::string* err) {
    const sim::TacticalMode* tm = session.host().modes().top_tactical();
    if (!tm) return false;
    const objects::ObjectStore& st = tm->primary();
    const objects::GameObjectTypes& types = tm->types();
    const bool land = tm->kind() == objects::ModeKind::Land;
    const auto view = sim::live_battle_view(session.battle());
    std::vector<uint32_t> mine;  // command wire ids
    double cx = 0.0, cy = 0.0;
    uint32_t theirs = 0;
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.active(h) || st.owner(h) < 0 || st.type(h) >= types.size()) continue;
        if (land) {
            const objects::ObjectId oid = st.id(h);
            const int32_t owner = st.owner(h);
            if (owner == 0) {
                if (st.has_behavior(h, objects::beh::Selectable) &&
                    (st.has_behavior(h, objects::beh::Locomotor) || (view && view->has_movement(oid)))) {
                    mine.push_back(static_cast<uint32_t>(oid));
                }
            } else if (view ? view->is_enemy(0, owner) : (owner > 0)) {
                if (st.has_behavior(h, objects::beh::Selectable) || (view && view->has_combat_unit(oid))) {
                    const Vec3 p = st.position(h);
                    cx += p.x;
                    cy += p.y;
                    ++theirs;
                }
            }
            continue;
        }
        const ShipClass k = ship_class(types, st.type(h));
        if (k == ShipClass::None || k == ShipClass::Fighter) continue;
        if (st.owner(h) == 0) {  // human slot
            mine.push_back(static_cast<uint32_t>(st.id(h)));
        } else {
            const Vec3 p = st.position(h);
            cx += p.x;
            cy += p.y;
            ++theirs;
        }
    }
    if (mine.empty() || theirs == 0) {
        fail(err, std::string(land ? "live_land" : "--bench-ships") + ": no units to order (" + std::to_string(mine.size()) +
                      " human, " + std::to_string(theirs) + " enemy)");
        return false;
    }
    const auto x = static_cast<float>(cx / theirs), y = static_cast<float>(cy / theirs);
    const float z = (land && view) ? view->map().terrain.sample_height(x, y) : 0.0f;
    // limit: guard commands::ev::select takes at most 127 ids a command
    constexpr size_t kSelectMax = 127;
    for (size_t at = 0; at < mine.size(); at += kSelectMax) {
        const std::vector<uint32_t> chunk(mine.begin() + static_cast<std::ptrdiff_t>(at),
                                          mine.begin() + static_cast<std::ptrdiff_t>(std::min(mine.size(), at + kSelectMax)));
        constexpr uint8_t kAttackMove = 0x01, kPlayerOrder = 0x04;  // ui/orders.hpp move flags
        if (!session.submit(commands::ev::select(chunk)).ok() ||
            !session.submit(commands::ev::move_to_position(x, y, z, kAttackMove | kPlayerOrder)).ok()) {
            fail(err, std::string(land ? "live_land" : "--bench-ships") + ": the engage order was refused");
            return false;
        }
    }
    return true;
}

namespace {
std::vector<std::string> repeated(const std::vector<std::string>& names, uint32_t times) {
    std::vector<std::string> out;
    for (uint32_t i = 0; i < times; ++i) out.insert(out.end(), names.begin(), names.end());
    return out;
}

}  // namespace

bool detail::write_bench_save(GameSession& session, const std::string& out, std::string* err) {
    // The game-data folder is informational (never compared on load) but would make the bytes depend on where this machine
    // installed the game; the file carries no wall-clock time either (saved_at 0).
    sim::SessionDescriptor d = session.host().session();
    d.data_root.clear();
    session.host().set_session(std::move(d));
    SaveFile file;
    const SaveMeta meta = session.save_meta(sanitize_save_name(host_utf8(host_path(out).stem())), 0);
    std::string e;
    if (!session.save(file, meta, &e) || !write_save_file(file, out, &e)) {
        fail(err, "cannot save: " + e);
        return false;
    }
    session.save_written();
    return true;
}

// #148: parse_bench_new_arg's flags, the table it dispatches through and alamo_game --list-flags prints.
constexpr BenchFlag kBenchNewFlags[] = {
    {"--bench-new-save", true, "", false},
    {"--bench-map", true, "", false},
    {"--bench-campaign", true, "", false},
    {"--bench-faction", true, "", false},
    {"--bench-difficulty", true, "", false},
    {"--bench-human", true, "", false},
    {"--bench-ai", true, "", false},
    {"--bench-scale", true, "", true},  // 1..kMaxScale
    {"--bench-ships", true, "", true},  // 1..kMaxShips
    {"--bench-save-after", true, "", false},
    {"--bench-seed", true, "", false},
    {"--bench-maps", false, "", false},
};

std::span<const BenchFlag> bench_new_flags() { return kBenchNewFlags; }

int parse_bench_new_arg(std::span<const std::string> args, size_t& i, BenchNewSave& o, std::string* err) {
    const std::string& a = args[i];
    if (std::none_of(std::begin(kBenchNewFlags), std::end(kBenchNewFlags), [&](const BenchFlag& r) { return r.name == a; })) return 0;
    auto value = [&](std::string& out) -> bool {
        if (i + 1 >= args.size()) {
            fail(err, a + " needs a value");
            return false;
        }
        out = args[++i];
        return true;
    };
    auto number = [&](uint64_t lo, uint64_t hi, uint64_t& out) -> bool {
        std::string v;
        if (!value(v)) return false;
        uint64_t n = 0;
        if (!parse_u64(v, n) || n < lo || n > hi) {
            fail(err, a + ": '" + v + "' is not a number from " + std::to_string(lo) + " to " + std::to_string(hi));
            return false;
        }
        out = n;
        return true;
    };
    uint64_t n = 0;
    if (a == "--bench-new-save") return value(o.out) ? 1 : -1;
    if (a == "--bench-map") return value(o.map) ? 1 : -1;
    if (a == "--bench-campaign") return value(o.campaign) ? 1 : -1;
    if (a == "--bench-faction") return value(o.faction) ? 1 : -1;
    if (a == "--bench-difficulty") return number(0, 2, n) ? (o.difficulty = static_cast<int32_t>(n), 1) : -1;
    if (a == "--bench-human") return value(o.human) ? 1 : -1;
    if (a == "--bench-ai") return value(o.ai) ? 1 : -1;
    if (a == "--bench-scale") return number(1, kMaxScale, n) ? (o.scale = static_cast<uint32_t>(n), 1) : -1;
    if (a == "--bench-ships") return number(1, kMaxShips, n) ? (o.ships = static_cast<uint32_t>(n), 1) : -1;
    if (a == "--bench-save-after") return number(0, 100000, n) ? (o.save_after = n, 1) : -1;
    if (a == "--bench-seed") return number(0, 0xFFFFFFFFull, n) ? (o.seed = static_cast<uint32_t>(n), 1) : -1;
    if (a == "--bench-maps") {
        o.maps = true;
        return 1;
    }
    return 0;
}

std::string check_bench_new_save(const BenchNewSave& o) {
    if (!o.out.empty() && o.map.empty() && o.campaign.empty())
        return "--bench-new-save needs --bench-map MAP or --bench-campaign NAME (--bench-maps lists skirmish maps)";
    if (!o.map.empty() && !o.campaign.empty()) return "--bench-map and --bench-campaign do not mix";
    if (!o.out.empty() && o.maps) return "--bench-new-save and --bench-maps do not mix";
    if (o.campaign.empty()) {
        if (o.human.empty() || o.ai.empty()) return "--bench-human / --bench-ai need a faction name";
        if (upper(o.human) == upper(o.ai)) return "--bench-human and --bench-ai must be different factions";
    }
    if (o.ships && !o.campaign.empty()) return "--bench-ships is for a space --bench-map battle";
    if (o.ships && o.scale != 1) return "--bench-ships and --bench-scale do not mix";
    return {};
}

bool make_bench_save(const GameData& data, jobs::JobSystem& js, const BenchNewSave& o, std::string* summary, std::string* err) {
    if (summary) summary->clear();
    if (const std::string why = check_bench_new_save(o); !why.empty()) {
        fail(err, why);
        return false;
    }
    if (!o.campaign.empty()) {
        SessionChoice choice;
        choice.kind = GameKind::Campaign;
        choice.campaign = o.campaign;
        choice.faction = o.faction;
        choice.difficulty = o.difficulty;
        SessionOptions options;
        options.seed = o.seed;
        GameSession session(data, js, make_session_spec(choice, options));
        std::vector<std::string> diag;
        if (!session.start(&diag)) {
            std::string why = "the campaign did not start";
            for (const std::string& d : diag) why += "; " + d;
            fail(err, why);
            return false;
        }
        for (uint64_t t = 0; t < o.save_after; ++t) {
            if (!session.tick()) {
                fail(err, "the campaign stopped at tick " + std::to_string(session.host().frame()) + " before --bench-save-after " +
                              std::to_string(o.save_after));
                return false;
            }
        }
        if (!detail::write_bench_save(session, o.out, err)) return false;
        if (summary)
            *summary = "saved tick " + std::to_string(session.host().frame()) + " of campaign " + o.campaign +
                       (o.faction.empty() ? std::string() : " (" + o.faction + ")") + " to " + o.out;
        return true;
    }
    terrain::MapData probe;
    std::string merr;
    if (!data.files || !terrain::load_map(*data.files, o.map, probe, &merr)) {
        fail(err, "map " + o.map + " did not load" + (merr.empty() ? std::string() : ": " + merr));
        return false;
    }
    const bool land = !probe.is_space();
    // a front-end skirmish through the one builder; the options are alamo_game's (27000-frame battle limit,
    // kBattleEndHoldFrames) with the benchmark's seed.
    SessionChoice choice;
    choice.kind = GameKind::Skirmish;
    choice.map = o.map;
    choice.skirmish.human_faction = o.human;
    choice.skirmish.ai_faction = o.ai;
    if (land && o.ships) {
        fail(err, "--bench-ships needs a space map (" + o.map + " is land)");
        return false;
    }
    if (land) {
        choice.skirmish.ground_human = repeated(default_skirmish_ground(data, o.human), o.scale);
        choice.skirmish.ground_ai = repeated(default_skirmish_ground(data, o.ai), o.scale);
    } else if (o.ships) {
        choice.skirmish.units_human = bench_ship_fleet(data.rules, data.types, o.human, o.ships);
        choice.skirmish.units_ai = bench_ship_fleet(data.rules, data.types, o.ai, o.ships);
        if (o.live_space) {
            choice.skirmish.extra_slots.push_back({o.ai, choice.skirmish.units_ai, {}});
            choice.skirmish.teams = {0, 1, 1};
        }
        if (choice.skirmish.units_human.empty() || choice.skirmish.units_ai.empty()) {
            fail(err, "--bench-ships: " + (choice.skirmish.units_human.empty() ? o.human : o.ai) + " has no buildable capital / frigate / corvette");
            return false;
        }
    } else {
        choice.skirmish.units_human = repeated(default_skirmish_fleet(data, o.human), o.scale);
        choice.skirmish.units_ai = repeated(default_skirmish_fleet(data, o.ai), o.scale);
    }
    SessionOptions options;
    options.seed = o.seed;
    GameSession session(data, js, make_session_spec(choice, options));
    std::vector<std::string> diag;
    if (!session.start(&diag)) {
        std::string why = "the skirmish did not start";
        for (const std::string& d : diag) why += "; " + d;
        fail(err, why);
        return false;
    }
    uint64_t battle_tick = 0;
    for (uint64_t t = 0; t < kBattleWaitTicks && battle_tick == 0; ++t) {
        if (!session.tick()) {
            fail(err, "the session stopped at tick " + std::to_string(session.host().frame()) + " before the battle started");
            return false;
        }
        if (session.in_battle()) battle_tick = session.host().frame();
    }
    if (battle_tick == 0) {
        fail(err, "no battle within " + std::to_string(kBattleWaitTicks) + " ticks");
        return false;
    }
    if ((o.ships || o.live_land) && !bench_order_engage(session, err)) return false;
    for (uint64_t t = 0; t < o.save_after; ++t) {
        if (!session.tick() || !session.in_battle()) {
            fail(err, "the battle ended " + std::to_string(t) + " ticks after it started (before --bench-save-after " + std::to_string(o.save_after) +
                          "): use a smaller value or a longer-lived matchup");
            return false;
        }
    }
    if (!detail::write_bench_save(session, o.out, err)) return false;
    if (summary)
        *summary = "saved tick " + std::to_string(session.host().frame()) + " (battle started at tick " + std::to_string(battle_tick) + ") of " + o.map +
                   " (" + (land ? "land" : "space") + "), " + o.human + (o.ships ? " (attack-move) vs " : " (idle) vs ") + o.ai +
                   (o.ships ? ", " + std::to_string(o.ships) + " ships per slot" : ", forces x" + std::to_string(o.scale)) + " to " + o.out +
                   battle_census(session);
    return true;
}

bool bench_regen_save(GameData& data, jobs::JobSystem& js, const std::string& manifest, std::string* tmp_save, std::string* summary,
                      std::string* err) {
    sim::bench::Scenario sc;
    std::string e;
    if (!sim::bench::Scenario::load_recipe(manifest, sc, &e)) {
        fail(err, manifest + ": " + e);
        return false;
    }
    if (sc.host != sim::bench::Host::Game) {
        fail(err, manifest + " is not a game scenario (alamo_headless --bench-regen remakes headless ones)");
        return false;
    }
    if (sc.make_args.empty()) {
        fail(err, manifest + " has no make line (the --bench-new-save arguments it was made with)");
        return false;
    }
    BenchNewSave o;
    for (size_t i = 0; i < sc.make_args.size(); ++i) {
        const int r = parse_bench_new_arg(sc.make_args, i, o, &e);
        if (r <= 0) {
            fail(err, manifest + ": make line: " + (e.empty() ? "unknown argument " + sc.make_args[i] : e));
            return false;
        }
    }
    if (!o.out.empty() || o.maps) {
        fail(err, manifest + ": the make line must not name --bench-new-save (the output is chosen by --bench-regen)");
        return false;
    }
    const std::filesystem::path dir = host_path(manifest).parent_path();  // #137: UTF-8 paths
    o.out = host_utf8(dir / host_path(sc.name + ".regen.alsv"));
    if (sc.live_space) {
        if (sc.mode != "realtime" || !o.ships || o.map.empty()) {
            fail(err, "live_space requires realtime mode, --bench-map and --bench-ships");
            return false;
        }
        o.live_space = true;
        data.enable_live_play_modes();
    } else if (sc.live_land) {
        if (sc.mode != "realtime" || o.ships || o.map.empty()) {
            fail(err, "live_land requires realtime mode and a land --bench-map");
            return false;
        }
        o.live_land = true;
        data.enable_live_play_modes();
    }
    if (!make_bench_save(data, js, o, summary, err)) return false;
    if (tmp_save) *tmp_save = o.out;
    return true;
}

std::vector<std::string> bench_map_lines(const GameData& data) {
    std::vector<std::string> out;
    if (!data.files) return out;
    const sim::TypeCrcIndex index(data.types);
    std::vector<std::string> maps = skirmish_space_maps(data);
    for (const std::string& m : skirmish_land_maps(data)) maps.push_back(m);
    for (const std::string& name : maps) {
        terrain::MapData md;
        if (!terrain::load_map(*data.files, name, md)) {
            out.push_back(name + ": not loaded");
            continue;
        }
        std::string line = name + ": " + (md.is_space() ? "space" : "land");
        if (!md.is_space()) {
            const terrain::Terrain& t = md.terrain;
            const terrain::TerrainHeader& h = t.header;
            uint64_t under = 0;
            for (uint32_t y = 0; y < t.height; ++y)
                for (uint32_t x = 0; x < t.width; ++x)
                    if (t.height_at(x, y) < h.water_height) ++under;
            const double share = t.width && t.height ? 100.0 * static_cast<double>(under) / (static_cast<double>(t.width) * t.height) : 0.0;
            const char* wt = h.water_type == terrain::WaterType::Water ? "water" : h.water_type == terrain::WaterType::Lava   ? "lava"
                                                                         : h.water_type == terrain::WaterType::Ice            ? "ice"
                                                                                                                              : "none";
            char buf[160];
            std::snprintf(buf, sizeof buf, " grid %ux%u, %s at %.0f, %.1f%% of the vertices under it, reflection %.2f / %.2f, refraction %.2f", t.width,
                          t.height, wt, h.water_height, share, h.reflection_fraction, h.reflection_distortion, h.refraction_distortion);
            line += buf;
        }
        if (const terrain::Environment* env = md.environments.start()) {
            line += ", sky";
            for (const std::string& s : env->skydome)
                if (!s.empty()) line += " " + s;
            if (!env->weather_effect.empty()) line += ", weather " + env->weather_effect;
            if (env->fog_enabled) line += ", fog";
        }
        std::map<std::string, uint32_t> kinds;  // placed objects whose type name says nebula / cloud / field
        std::string nebulae;                    // the nebulae's positions (x y z), the way a camera path finds them
        for (const terrain::ObjectPlacement& pl : md.objects) {
            const objects::TypeIndex t = index.find(pl.type_crc);
            if (t == objects::kNone) continue;
            const std::string tn = upper(std::string(data.types.raw().types().name[t]));
            for (const char* key : {"NEBULA", "CLOUD", "FIELD", "ION_STORM", "STORM"})
                if (tn.find(key) != std::string::npos) {
                    ++kinds[tn];
                    if (tn.find("NEBULA") != std::string::npos) {
                        char at[96];
                        std::snprintf(at, sizeof at, " %s@%.0f,%.0f,%.0f", tn.c_str(), static_cast<double>(pl.position[0]), static_cast<double>(pl.position[1]),
                                      static_cast<double>(pl.position[2]));
                        nebulae += at;
                    }
                    break;
                }
        }
        if (!kinds.empty()) {
            line += ", props";
            for (const auto& [n, c] : kinds) line += " " + n + "x" + std::to_string(c);
            if (!nebulae.empty()) line += "; nebulae at" + nebulae;
        }
        out.push_back(std::move(line));
    }
    return out;
}

}  // namespace alamo::game
