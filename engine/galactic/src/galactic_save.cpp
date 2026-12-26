// N1 save / load of the galactic simulation (contract: alamo/core/save_file.hpp): GalacticSim ("galactic.state")
// and ConflictManager ("galactic.conflicts").
//
// GalacticSim layout (little-endian, version kGalacticSaveVersion):
//   u32 version
//   definition fingerprint (checked, not restored): u32 planet rows, u32 routes, u32 type count, u32 player count
//   mode: i32 frame, pause, last_cycle_frame, next_cycle_frame, cycle_counter; bool linked_battle_pending;
//         i32 neutral_player, local_player; bool auto_reveal, reveal_sfx, initial_build_locks (cu15: a constant true
//         placeholder, ignored on read; the locks are always on), emit_events, slot_choices
//   u32 live attachments, then {i32 parent, i32 original owner, i32 expiry frame} in creation order
//   players (player order): PlayerState field by field + f32 last_income
//   u32 relation count (0 or P x P) + u8 each
//   planets (row order): bool is_planet + u32 type (checked against the session), then every other PlanetState field
//         except the definition-derived position and links (visibility lists, income breakdown, both build queues,
//         starbase / structures / surface handles, influence ids, orbit fleet indices, respawn list, the persisted
//         tactical built objects {u32 type, f32 x, y, z, i32 base level, i32 owner} in list order, i32 x 2 build
//         queue phases)
//   u32 fleet count + every FleetState (dead ones too: fleet indices are stable references) incl. path and slots
//   u32 + i32 stealthed ids; u32 + victory claims; i32 victory hold; u32 + pending S4 events (GalacticEvent,
//   emission order); u32 + i32 ids with Prefer_Ground_Over_Space false (v5); u32 + {i32 player, u8 type} deferred
//   victory tests (v6); u32 + {i32 id, str name} fleet / ship names, id-ascending, live objects only (v7, [port])
// Object references: a handle whose object exists (live or dead-not-flushed) is written as its ObjectId and resolved
// with ObjectStore::find on read (the store is restored first; an unknown id fails the read). A handle that refers to
// no object any more (stale, or null) is written as kNoObjectId + its raw value, which read keeps as the same stale
// handle when the restored store does not have that slot live (else null), so stale-handle behaviour is unchanged.
//
// Rebuilt on read, not saved: fleet_by_slot_ / planet_by_slot_ (from the restored handles, fleet / row order as at
// creation), derived_ (per-tick scratch, written before it is read), last_spawn_ (set before every read), the path
// scratch. Definitions (map, graph, planet positions and route links, rules) come from start() with the same setup.
// Not saved (the host's): the income / production hooks and their ids, the conflict hook pointer, the ParallelFor.
//
// ConflictManager layout (version kConflictSaveVersion): u32 planet rows (checked); both queues; the state machine
// (state, active kind, tick, timer start, force, retreating, pause held, choice); the auto-resolve in flight (input
// combatants - piece names are rebuilt from the type index -, sides, cargo, and the parallel object lists); the last
// auto-resolve result; the active BattleRequest (v7: with each force's flagship contents); the per-planet random maps;
// the conflict log. Not saved: the config
// and the host callbacks (decide, start_battle, pause, pick_map, on_survival_roll, on_space_decide), re-attached by the host.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "galactic_records.hpp"

namespace alamo::galactic {

namespace {

// GalacticSim versions: v2: + i32 victory hold; v3 (q6, AI_GALACTIC_TOKENS §9.4): + PlanetState::built_objects; v4 (A2k
// t04 / t01): + i32 x 2 build queue phases per planet, - the two PlanetState build bonus floats (the production modifiers
// are derived, GalacticSim::production_bonus); v5: + the Prefer_Ground_Over_Space false ids; v6: + the deferred victory
// tests; v7 (2026-11-13, [port: Gabriel]): + the fleet / ship names; v8 (galab): + per player the home planet, per planet
// the siphon source type / object and the bonus holder, then the neutralized counts {player, type, count}; v9: + the
// structure marker memory {i32 object, i32 slot, i32 marker}, object-id-ascending, live objects only; v10: + per planet
// the initial-placement list {u32 count, u32 type...} (Special_Case_Production), then the campaign's auto-resolve rules
// {bool disabled, bool story campaign, u32 count, {u32 planet type, bool land}...}; v11: + the fleets holding the sticky
// story auto-resolve lock {u32 count, u32 fleet index...} ascending; v12: + the company survivor records; v13 (#68): + per
// player (player order) the planet_upgrades list {u32 count, {u32 planet, u32 type}...}; v14 (#459): + the planets'
// persistent upgrade objects {u32 planets with records, {u32 planet, u32 n, {u32 type, i32 owner, i32 frame}...}...}
// planet-ascending; v15 (#456): + the fleets whose counts_for_starbase (fleet data +0x94) is clear {u32 count, u32 fleet
// index...} ascending; v16 (#191): + the objects' paid costs {u32 count, {i32 ObjectId, f32 credits}...} id-ascending;
// v17 (#515): + last, the fleet-lead units {u32 count, i32 ObjectId...} ascending, live objects only; v18 (#1239): + last,
// per player (player order) the capture-bonus planet types {u32 count, u32 type...} in list order.
// v19 (#1616): + live particle attachments before the player records.
// Only the current version is read (docs/DECISIONS.md "Save versions: only the current one until 1.0").
constexpr uint32_t kGalacticSaveVersion = 19;
// ConflictManager versions: v2: BattleRequest::linked; v3: BattleRequest::sandbox (q6); v4: ArCombatant::strength_bonus;
// v5: ArCombatant::spawned / shot (#193); v6: ArCombatant::planet (#558); v7: BattleForces::flagship_contents (#758: per
// force, the units then their flagships); v8: AutoResolveInput::Cargo::stand_in / ground_shot (#2151). Only the current version is read.
constexpr uint32_t kConflictSaveVersion = 8;

using records::get_handle;
using records::put_handle;

void put_handles(ByteWriter& w, const objects::ObjectStore& s, const std::vector<ObjectHandle>& v) {
    w.u32(static_cast<uint32_t>(v.size()));
    for (ObjectHandle h : v) put_handle(w, s, h);
}

bool get_handles(ByteReader& r, const objects::ObjectStore& s, std::vector<ObjectHandle>& v) {
    uint32_t n = 0;
    if (!r.count(n, 4)) return false;
    v.assign(n, ObjectHandle{});
    for (ObjectHandle& h : v)
        if (!get_handle(r, s, h)) return false;
    return true;
}

void put_u32s(ByteWriter& w, const std::vector<uint32_t>& v) {
    w.u32(static_cast<uint32_t>(v.size()));
    for (uint32_t x : v) w.u32(x);
}

// a list of type indices (#144: through the active TypeRemapScope)
bool get_types(ByteReader& r, std::vector<uint32_t>& v) {
    uint32_t n = 0;
    if (!r.count(n, 4)) return false;
    v.assign(n, 0u);
    for (uint32_t& x : v) x = objects::read_type_index(r);
    return r.ok();
}

bool get_str(ByteReader& r, std::string& s) {
    s = r.str();
    return r.ok();
}

}  // namespace

// ---- GalacticSim --------------------------------------------------------------------------------------------------------

void GalacticSim::write(ByteWriter& w) const {
    const objects::ObjectStore& st = *store_;
    w.u32(kGalacticSaveVersion);
    w.u32(static_cast<uint32_t>(planets_.size()));
    w.u32(static_cast<uint32_t>(map_.routes.size()));
    w.u32(static_cast<uint32_t>(rules_->types.size()));
    w.u32(static_cast<uint32_t>(players_.size()));

    w.i32(frame_).i32(pause_).i32(last_cycle_frame_).i32(next_cycle_frame_).i32(cycle_counter_);
    w.boolean(linked_battle_pending_);
    w.i32(neutral_player_).i32(reveal_.local_player);
    w.boolean(reveal_.auto_reveal).boolean(reveal_.sfx).boolean(true).boolean(emit_events_).boolean(slot_choices_);
    records::Writer rec(w, st);
    uint32_t particles = 0;
    for (const auto& p : records_.particles)
        if (st.alive(st.find(p.parent))) ++particles;
    w.u32(particles);
    for (const auto& p : records_.particles)
        if (st.alive(st.find(p.parent))) records::visit(rec, p);

    for (size_t i = 0; i < players_.size(); ++i) {
        records::visit(rec, players_[i]);
        w.f32(i < last_income_.size() ? last_income_[i] : 0.0f);
    }
    w.u32(static_cast<uint32_t>(relations_.size()));
    for (uint8_t rel : relations_) w.u8(rel);

    for (const PlanetState& p : planets_) records::visit(rec, p);

    w.u32(static_cast<uint32_t>(fleets_.size()));
    for (const FleetState& f : fleets_) records::visit(rec, f);

    w.u32(static_cast<uint32_t>(records_.stealthed.size()));
    for (int32_t id : records_.stealthed) w.i32(id);
    w.u32(static_cast<uint32_t>(victory_.claims.size()));
    for (const VictoryClaim& c : victory_.claims) w.i32(c.player).u8(c.type).i32(c.frame).i32(c.countdown);
    w.i32(victory_.hold);
    w.u32(static_cast<uint32_t>(events_.size()));
    for (const GalacticEvent& e : events_) {
        w.i32(e.frame).u8(static_cast<uint8_t>(e.kind)).i32(e.player).i32(e.other_player);
        w.u32(e.planet).u32(e.other_planet).u32(e.fleet).u32(e.type).i32(e.object).i32(e.value);
    }
    w.u32(static_cast<uint32_t>(records_.ground_shy.size()));  // cu8f t04b (v5)
    for (int32_t id : records_.ground_shy) w.i32(id);
    w.u32(static_cast<uint32_t>(victory_.deferred.size()));  // q6 t21 (v6)
    for (const auto& e : victory_.deferred) w.i32(e.first).u8(e.second);
    uint32_t live_names = 0;  // v7: names of live objects only (a dead object's name is dropped)
    for (const auto& e : records_.names) live_names += st.alive(st.find(e.first)) ? 1u : 0u;
    w.u32(live_names);
    for (const auto& e : records_.names)
        if (st.alive(st.find(e.first))) w.i32(e.first).str(e.second);
    for (const PlayerState& p : players_) w.u32(p.home);  // v8 (galab)
    for (const PlanetState& p : planets_) w.u32(p.siphon_type).i32(p.siphon_source).i32(p.bonus_holder);
    w.u32(static_cast<uint32_t>(neutralized_.size()));  // GA §7 neutralized counts, (player, type)-ascending
    for (const NeutralizedEntry& e : neutralized_) w.i32(e.player).u32(e.type).i32(e.count);
    uint32_t live_slots = 0;  // map1 t06 (v9): structure marker memory of live objects only
    for (const StructureSlot& e : records_.structure_slots) live_slots += st.alive(st.find(e.object)) ? 1u : 0u;
    w.u32(live_slots);
    for (const StructureSlot& e : records_.structure_slots)
        if (st.alive(st.find(e.object))) w.i32(e.object).i32(e.slot).i32(e.marker);
    for (const PlanetState& p : planets_) {  // mcx4 t01 (v10)
        w.u32(static_cast<uint32_t>(p.initial_placement.size()));
        for (uint32_t t : p.initial_placement) w.u32(t);
    }
    w.boolean(story_.autoresolve_disabled).boolean(story_.story_campaign);  // mcx4 t07 (v10)
    w.u32(static_cast<uint32_t>(story_.autoresolve_exclusions.size()));
    for (const auto& [t, land] : story_.autoresolve_exclusions) w.u32(t).boolean(land);
    uint32_t locked = 0;  // mcx4 t20 (v11)
    for (const FleetState& f : fleets_) locked += f.story_autoresolve_lock ? 1u : 0u;
    w.u32(locked);
    for (uint32_t i = 0; i < fleets_.size(); ++i)
        if (fleets_[i].story_autoresolve_lock) w.u32(i);
    w.u32(static_cast<uint32_t>(records_.company_survivors.size()));  // mcx4 t22 (v12), ascending ObjectId
    for (const auto& [id, members] : records_.company_survivors) {
        w.i32(id).u32(static_cast<uint32_t>(members.size()));
        for (const uint32_t m : members) w.u32(m);
    }
    for (const PlayerState& p : players_) {  // #68 (v13), list order
        w.u32(static_cast<uint32_t>(p.planet_upgrades.size()));
        for (const auto& [planet, t] : p.planet_upgrades) w.u32(planet).u32(t);
    }
    uint32_t with_upgrades = 0;  // #459 (v14)
    for (const PlanetState& p : planets_) with_upgrades += p.upgrade_objects.empty() ? 0u : 1u;
    w.u32(with_upgrades);
    for (uint32_t pl = 0; pl < planets_.size(); ++pl) {
        const std::vector<PersistedUpgradeObject>& v = planets_[pl].upgrade_objects;
        if (v.empty()) continue;
        w.u32(pl).u32(static_cast<uint32_t>(v.size()));
        for (const PersistedUpgradeObject& r : v) w.u32(r.type).i32(r.owner).i32(r.frame);
    }
    uint32_t cleared = 0;  // #456 (v15)
    for (const FleetState& f : fleets_) cleared += f.counts_for_starbase ? 0u : 1u;
    w.u32(cleared);
    for (uint32_t i = 0; i < fleets_.size(); ++i)
        if (!fleets_[i].counts_for_starbase) w.u32(i);
    w.u32(static_cast<uint32_t>(records_.paid_costs.size()));  // #191 (v16), ascending ObjectId
    for (const auto& [id, credits] : records_.paid_costs) w.i32(id).f32(credits);
    uint32_t live_leads = 0;  // #515 (v17): the fleet-lead units, live objects only, ascending ObjectId
    for (const int32_t id : records_.pathfinders) live_leads += st.alive(st.find(static_cast<objects::ObjectId>(id))) ? 1u : 0u;
    w.u32(live_leads);
    for (const int32_t id : records_.pathfinders)
        if (st.alive(st.find(static_cast<objects::ObjectId>(id)))) w.i32(id);
    for (const PlayerState& p : players_) {  // #1239 (v18), list order
        w.u32(static_cast<uint32_t>(p.capture_bonus_types.size()));
        for (const uint32_t t : p.capture_bonus_types) w.u32(t);
    }
}

bool GalacticSim::read(ByteReader& r) {
    const objects::ObjectStore& st = *store_;
    const uint32_t version = r.u32();
    if (!r.ok() || !save_version_current("galactic.state (GalacticSim)", version, {kGalacticSaveVersion})) return false;
    // #144: under a TypeRemapScope the save's type list is the map's (its indices read through it, as current indices);
    // without one it is ours.
    const std::span<const uint32_t>* remap = objects::active_type_remap();
    const uint32_t rows = r.u32(), routes = r.u32(), saved_types = r.u32(), np = r.u32();
    const uint32_t types = static_cast<uint32_t>(rules_->types.size());
    if (!r.ok() || rows != planets_.size() || routes != map_.routes.size() ||
        saved_types != (remap ? static_cast<uint32_t>(remap->size()) : types) || np != players_.size())
        return false;
    const int32_t P = static_cast<int32_t>(np);
    const auto player_ok = [P](int32_t p) { return p >= kNoPlayer && p < P; };
    const auto planet_ok = [rows](PlanetIndex p) { return p == kInvalidPlanet || p < rows; };
    const auto types_ok = [types](const std::vector<uint32_t>& v) {
        for (uint32_t t : v)
            if (t >= types) return false;
        return true;
    };

    const int32_t frame = r.i32(), pause = r.i32(), last_cycle = r.i32(), next_cycle = r.i32(), cycle = r.i32();
    const bool linked = r.boolean();
    const int32_t neutral = r.i32(), local = r.i32();
    const bool auto_reveal = r.boolean(), reveal_sfx = r.boolean();
    r.boolean();  // initial_build_locks placeholder (cu15: always on)
    const bool emit = r.boolean(), slot_choices = r.boolean();
    if (!r.ok() || pause < 0 || !player_ok(neutral) || !player_ok(local)) return false;

    records::Reader rec(r, st);
    uint32_t n_particles = 0;
    if (!r.count(n_particles, 12)) return false;
    std::vector<GalacticObjectRecords::Particle> particles(n_particles);
    for (auto& p : particles) {
        records::visit(rec, p);
        if (!r.ok() || !st.alive(st.find(p.parent)) || p.owner < 0 || p.owner >= P || p.expires <= frame) return false;
    }
    std::vector<PlayerState> players(np);
    std::vector<float> last_income(np, 0.0f);
    for (uint32_t i = 0; i < np; ++i) {
        PlayerState& p = players[i];
        records::visit(rec, p);
        last_income[i] = r.f32();
        if (!r.ok() || !types_ok(p.locked_types) || !types_ok(p.unlocked_types) || !types_ok(p.production_disabled)) return false;
        for (const auto& [type, count] : p.built)
            if (type >= types) return false;
    }
    uint32_t nrel = 0;
    if (!r.count(nrel, 1) || (nrel != 0 && nrel != np * np)) return false;
    std::vector<uint8_t> relations(nrel);
    for (uint8_t& rel : relations) {
        rel = r.u8();
        if (rel > static_cast<uint8_t>(Relation::Enemy)) return false;
    }

    std::vector<PlanetState> planets = planets_;  // keeps the definition-derived position / links of start()
    for (uint32_t i = 0; i < rows; ++i) {
        PlanetState& p = planets[i];
        records::visit(rec, p);  // is_planet and type are checked against the session's galaxy
        if (!r.ok()) return false;
        if (!player_ok(p.owner) || !player_ok(p.leaning) || !player_ok(p.corrupting_player) ||
            !player_ok(p.corruption_pending_player) || !player_ok(p.siphon_player) || !player_ok(p.starbase_owner) ||
            p.visibility.size() > np)
            return false;
        for (const IncomeEntry& e : p.income)
            if (e.def != 0xFFFFFFFFu && e.def >= rules_->special.abilities.size()) return false;
        for (const std::vector<BuildEntry>& q : p.queue)
            for (const BuildEntry& e : q)
                if (e.type >= types || e.player < 0 || e.player >= P) return false;
        for (const RespawnEntry& e : p.respawns)
            if (e.type >= types || !player_ok(e.owner)) return false;
        for (const PersistedBuiltObject& b : p.built_objects)
            if (b.type >= types || !player_ok(b.owner)) return false;
        for (const int32_t phase : p.queue_phase)
            if (p.is_planet ? phase < 1 || phase > econ::kFramesPerSecond : phase != 0) return false;
    }

    uint32_t nf = 0;
    if (!r.count(nf, 1)) return false;
    std::vector<FleetState> fleets(nf);
    for (FleetState& f : fleets) {
        records::visit(rec, f);
        if (!r.ok() || !player_ok(f.owner) || !planet_ok(f.planet) || !planet_ok(f.from) || !planet_ok(f.to) ||
            !planet_ok(f.want_planet) || f.path_index > f.path.size() || f.slot < -1 || f.slot >= kOrbitSlots ||
            f.want_slot < -1 || f.want_slot >= kOrbitSlots)
            return false;
        for (PlanetIndex hop : f.path)
            if (hop >= rows) return false;
        if (f.alive && f.owner == kNoPlayer) return false;
    }
    for (const PlanetState& p : planets)
        for (uint32_t fi : p.orbit)
            if (fi >= nf) return false;

    uint32_t ns = 0;
    if (!r.count(ns, 4)) return false;
    std::vector<int32_t> stealthed(ns);
    for (int32_t& id : stealthed) id = r.i32();
    uint32_t ncl = 0;
    if (!r.count(ncl, 13)) return false;
    std::vector<VictoryClaim> claims(ncl);
    for (VictoryClaim& c : claims) {
        c.player = r.i32();
        c.type = r.u8();
        c.frame = r.i32();
        c.countdown = r.i32();
        if (!r.ok() || !player_ok(c.player)) return false;
    }
    const int32_t hold = r.i32();
    if (hold < 0) return false;
    uint32_t ne = 0;
    if (!r.count(ne, 37)) return false;
    std::vector<GalacticEvent> events(ne);
    for (GalacticEvent& e : events) {
        e.frame = r.i32();
        const uint8_t kind = r.u8();
        if (kind >= static_cast<uint8_t>(GalacticEventKind::Count)) return false;
        e.kind = static_cast<GalacticEventKind>(kind);
        e.player = r.i32();
        e.other_player = r.i32();
        e.planet = r.u32();
        e.other_planet = r.u32();
        e.fleet = r.u32();
        e.type = objects::read_type_index(r);
        e.object = r.i32();
        e.value = r.i32();
        if (e.type == objects::kRemapGone) return false;  // #144: a type the current data lacks
    }
    std::vector<int32_t> ground_shy;  // cu8f t04b (v5)
    uint32_t ng = 0;
    if (!r.count(ng, 4)) return false;
    ground_shy.resize(ng);
    for (int32_t& id : ground_shy) id = r.i32();
    for (size_t i = 1; i < ground_shy.size(); ++i)
        if (ground_shy[i] <= ground_shy[i - 1]) return false;  // ascending, unique
    std::vector<std::pair<int32_t, uint8_t>> deferred;  // q6 t21 (v6)
    {
        uint32_t nd = 0;
        if (!r.count(nd, 5)) return false;
        deferred.resize(nd);
        for (auto& e : deferred) {
            e.first = r.i32();
            e.second = r.u8();
            if (!r.ok() || !player_ok(e.first)) return false;
        }
    }
    std::vector<std::pair<int32_t, std::string>> names;  // [port] fleet / ship names
    {
        uint32_t nn = 0;
        if (!r.count(nn, 8)) return false;
        names.resize(nn);
        for (size_t i = 0; i < names.size(); ++i) {
            names[i].first = r.i32();
            names[i].second = r.str();
            std::string normalized;
            if (!r.ok() || !st.alive(st.find(names[i].first))) return false;  // a live object of the restored store
            if (!commands::normalize_object_name(names[i].second, normalized) || normalized != names[i].second ||
                normalized.empty())
                return false;
            if (i > 0 && names[i].first <= names[i - 1].first) return false;  // ascending, unique
        }
    }
    std::vector<NeutralizedEntry> neutralized;  // galab
    for (PlayerState& p : players) {
        p.home = r.u32();
        if (!r.ok() || (p.home != kInvalidPlanet && p.home >= rows)) return false;
    }
    for (PlanetState& p : planets) {
        p.siphon_type = objects::read_type_index(r);
        p.siphon_source = r.i32();
        p.bonus_holder = r.i32();
        if (!r.ok() || (p.siphon_type != kNoIndex && p.siphon_type >= types) || !player_ok(p.bonus_holder)) return false;
    }
    {
        const uint32_t nn = r.u32();
        if (!r.ok() || nn > saved_types * np) return false;
        neutralized.resize(nn);
        for (uint32_t i = 0; i < nn; ++i) {
            NeutralizedEntry& e = neutralized[i];
            e.player = r.i32();
            e.type = objects::read_type_index(r);
            e.count = r.i32();
            if (!r.ok() || !valid_player(e.player) || e.type >= types || e.count < 1) return false;
            if (!remap && i > 0 &&
                (neutralized[i - 1].player > e.player ||
                 (neutralized[i - 1].player == e.player && neutralized[i - 1].type >= e.type)))
                return false;  // ascending, unique
        }
        if (remap) {  // #144: the saved order is by the saved indices; the list is kept by the current ones
            const auto before = [](const NeutralizedEntry& a, const NeutralizedEntry& b) {
                return a.player != b.player ? a.player < b.player : a.type < b.type;
            };
            std::sort(neutralized.begin(), neutralized.end(), before);
            for (size_t i = 1; i < neutralized.size(); ++i)
                if (!before(neutralized[i - 1], neutralized[i])) return false;  // unique
        }
    }
    std::vector<StructureSlot> slots;  // map1 t06
    {
        uint32_t nslots = 0;
        if (!r.count(nslots, 12)) return false;
        slots.resize(nslots);
        for (size_t i = 0; i < slots.size(); ++i) {
            slots[i].object = r.i32();
            slots[i].slot = r.i32();
            slots[i].marker = r.i32();
            if (!r.ok() || !st.alive(st.find(slots[i].object))) return false;  // a live object of the restored store
            if (i > 0 && slots[i].object <= slots[i - 1].object) return false;  // ascending, unique
        }
    }
    for (PlanetState& p : planets) {  // mcx4 t01
        uint32_t nt = 0;
        if (!r.count(nt, 4)) return false;
        p.initial_placement.resize(nt);
        for (uint32_t& t : p.initial_placement) {
            t = objects::read_type_index(r);
            if (!r.ok() || t >= types) return false;
        }
    }
    const bool ar_disabled = r.boolean(), ar_story = r.boolean();  // mcx4 t07
    std::vector<std::pair<uint32_t, bool>> ar_excl;
    {
        uint32_t n_excl = 0;
        if (!r.count(n_excl, 5)) return false;
        ar_excl.resize(n_excl);
        for (auto& [t, land] : ar_excl) {
            t = objects::read_type_index(r);
            land = r.boolean();
            if (!r.ok() || t >= types) return false;
        }
    }
    {  // the locked fleets, ascending
        uint32_t n_locked = 0;
        if (!r.count(n_locked, 4)) return false;
        uint32_t prev = 0;
        for (uint32_t k = 0; k < n_locked; ++k) {
            const uint32_t i = r.u32();
            if (!r.ok() || i >= fleets.size() || (k > 0 && i <= prev)) return false;
            fleets[i].story_autoresolve_lock = true;
            prev = i;
        }
    }
    std::vector<std::pair<int32_t, std::vector<uint32_t>>> survivors;  // mcx4 t22
    {
        uint32_t n_surv = 0;
        if (!r.count(n_surv, 8)) return false;
        survivors.resize(n_surv);
        for (uint32_t k = 0; k < n_surv; ++k) {
            survivors[k].first = r.i32();
            uint32_t n_m = 0;
            if (!r.count(n_m, 4) || (k > 0 && survivors[k].first <= survivors[k - 1].first)) return false;
            survivors[k].second.resize(n_m);
            for (uint32_t& m : survivors[k].second) {
                m = objects::read_type_index(r);
                if (!r.ok() || m >= rules_->types.size()) return false;
            }
        }
    }
    for (PlayerState& p : players) {  // #68: per player the per-planet tactical upgrade list
        uint32_t n_up = 0;
        if (!r.count(n_up, 8)) return false;
        p.planet_upgrades.resize(n_up);
        for (auto& [planet, t] : p.planet_upgrades) {
            planet = r.u32();
            t = objects::read_type_index(r);
            if (!r.ok() || planet >= rows || t >= types) return false;
        }
    }
    for (PlanetState& p : planets) p.upgrade_objects.clear();
    {  // #459: the planets' persistent upgrade objects, one record per owner + type
        uint32_t n_pl = 0;
        if (!r.count(n_pl, 8)) return false;
        uint32_t prev = 0;
        for (uint32_t k = 0; k < n_pl; ++k) {
            const uint32_t pl = r.u32();
            uint32_t n = 0;
            if (!r.ok() || pl >= planets.size() || (k > 0 && pl <= prev) || !r.count(n, 12) || n == 0) return false;
            std::vector<PersistedUpgradeObject>& v = planets[pl].upgrade_objects;
            v.resize(n);
            for (PersistedUpgradeObject& u : v) {
                u.type = objects::read_type_index(r);
                u.owner = r.i32();
                u.frame = r.i32();
                if (!r.ok() || u.type >= types || !player_ok(u.owner)) return false;
                for (const PersistedUpgradeObject* q = v.data(); q != &u; ++q)
                    if (q->owner == u.owner && q->type == u.type) return false;  // add_upgrade_object never writes a duplicate
            }
            prev = pl;
        }
    }
    {  // #456: the fleets cleared by an AI magic spawn, ascending
        uint32_t n_cleared = 0;
        if (!r.count(n_cleared, 4)) return false;
        uint32_t prev = 0;
        for (uint32_t k = 0; k < n_cleared; ++k) {
            const uint32_t i = r.u32();
            if (!r.ok() || i >= fleets.size() || (k > 0 && i <= prev)) return false;
            fleets[i].counts_for_starbase = false;
            prev = i;
        }
    }
    std::vector<std::pair<int32_t, float>> paid;  // #191
    {
        uint32_t n_paid = 0;
        if (!r.count(n_paid, 8)) return false;
        paid.resize(n_paid);
        for (uint32_t k = 0; k < n_paid; ++k) {
            paid[k].first = r.i32();
            paid[k].second = r.f32();
            if (!r.ok() || paid[k].second == 0.0f || (k > 0 && paid[k].first <= paid[k - 1].first)) return false;
        }
    }
    std::vector<int32_t> leads;  // #515
    {
        uint32_t n_leads = 0;
        if (!r.count(n_leads, 4)) return false;
        leads.resize(n_leads);
        for (uint32_t k = 0; k < n_leads; ++k) {
            leads[k] = r.i32();
            if (!r.ok() || (k > 0 && leads[k] <= leads[k - 1]) || !st.alive(st.find(static_cast<objects::ObjectId>(leads[k])))) return false;
        }
    }
    for (PlayerState& p : players) {  // #1239: per player the capture-bonus planet types
        uint32_t n_cb = 0;
        if (!r.count(n_cb, 4)) return false;
        p.capture_bonus_types.resize(n_cb);
        for (uint32_t& t : p.capture_bonus_types) {
            t = objects::read_type_index(r);
            if (!r.ok() || t >= types) return false;
        }
    }
    if (!r.ok() || !r.done()) return false;

    // ---- commit ----
    frame_ = frame;
    pause_ = pause;
    last_cycle_frame_ = last_cycle;
    next_cycle_frame_ = next_cycle;
    cycle_counter_ = cycle;
    linked_battle_pending_ = linked;
    neutral_player_ = neutral;
    reveal_.local_player = local;
    reveal_.auto_reveal = auto_reveal;
    story_.autoresolve_disabled = ar_disabled;
    story_.story_campaign = ar_story;
    story_.autoresolve_exclusions = std::move(ar_excl);
    reveal_.sfx = reveal_sfx;
    emit_events_ = emit;
    slot_choices_ = slot_choices;
    players_ = std::move(players);
    last_income_ = std::move(last_income);
    relations_ = std::move(relations);
    planets_ = std::move(planets);
    fleets_ = std::move(fleets);
    records_.company_survivors = std::move(survivors);
    records_.paid_costs = std::move(paid);
    records_.particles = std::move(particles);
    records_.pathfinders = std::move(leads);
    records_.unit_fleet_hint.clear();
    records_.unit_planet_hint.clear();
    records_.stealthed = std::move(stealthed);
    records_.ground_shy = std::move(ground_shy);
    victory_.claims = std::move(claims);
    victory_.hold = hold;
    victory_.deferred = std::move(deferred);
    records_.names = std::move(names);
    neutralized_ = std::move(neutralized);
    records_.structure_slots = std::move(slots);
    neutralize_offer_.clear();
    events_ = std::move(events);
    ++reveal_.meta_gen;
    ++reveal_.force_gen;
    // Rebuilt caches: store slot -> fleet / planet (creation order, so a reused slot maps to the newest fleet as
    // create_fleet left it), the per-tick owner derivation scratch, the spawn payload latch.
    live_fleets_.clear();
    for (uint32_t i = 0; i < fleets_.size(); ++i)
        if (fleets_[i].alive) live_fleets_.push_back(i);
    fleet_by_slot_.clear();
    for (uint32_t i = 0; i < fleets_.size(); ++i) {
        const ObjectHandle h = fleets_[i].object;
        if (!h) continue;
        if (fleet_by_slot_.size() <= h.slot()) fleet_by_slot_.resize(static_cast<size_t>(h.slot()) + 1, kNoFleet);
        fleet_by_slot_[h.slot()] = i;
    }
    planet_by_slot_.clear();
    for (PlanetIndex i = 0; i < planets_.size(); ++i) {
        const ObjectHandle h = planets_[i].object;
        if (!planets_[i].is_planet || !h) continue;
        if (planet_by_slot_.size() <= h.slot()) planet_by_slot_.resize(static_cast<size_t>(h.slot()) + 1, kInvalidPlanet);
        planet_by_slot_[h.slot()] = i;
    }
    derived_.assign(planets_.size(), Derived{});
    last_spawn_ = {};
    ++reveal_.meta_gen;
    return true;
}

// ---- ConflictManager ----------------------------------------------------------------------------------------------------

namespace {

bool valid_kind(ConflictKind k) { return k == ConflictKind::Land || k == ConflictKind::Space; }
bool get_info(ByteReader& r, const objects::ObjectStore& st, ConflictInfo& c) {
    records::Reader rec(r, st);
    records::visit(rec, c);
    return r.ok() && valid_kind(c.kind);
}

void put_f64s(ByteWriter& w, const std::vector<double>& v) {
    w.u32(static_cast<uint32_t>(v.size()));
    for (double x : v) w.f64(x);
}

bool get_f64s(ByteReader& r, std::vector<double>& v) {
    uint32_t n = 0;
    if (!r.count(n, 8)) return false;
    v.assign(n, 0.0);
    for (double& x : v) x = r.f64();
    return r.ok();
}

void put_u8s(ByteWriter& w, const std::vector<uint8_t>& v) {
    w.u32(static_cast<uint32_t>(v.size()));
    for (uint8_t x : v) w.u8(x);
}

bool get_u8s(ByteReader& r, std::vector<uint8_t>& v) {
    uint32_t n = 0;
    if (!r.count(n, 1)) return false;
    v.assign(n, 0);
    for (uint8_t& x : v) x = r.u8();
    return r.ok();
}

bool valid_state(int8_t s) {
    switch (static_cast<ConflictState>(s)) {
        case ConflictState::Idle:
        case ConflictState::Vote:
        case ConflictState::StartBattle:
        case ConflictState::Decide:
        case ConflictState::Dialog:
        case ConflictState::AutoSetup:
        case ConflictState::AutoRunning:
        case ConflictState::InBattle: return true;
    }
    return false;
}

}  // namespace

void ConflictManager::write(ByteWriter& w) const {
    const objects::ObjectStore& st = sim_->store();
    records::Writer rec(w, st);  // ConflictInfo / ConflictLogEntry from one list (galactic_records.hpp)
    w.u32(kConflictSaveVersion);
    w.u32(static_cast<uint32_t>(sim_->planets().size()));
    for (const std::vector<ConflictInfo>* q : {&space_q_, &land_q_}) {
        w.u32(static_cast<uint32_t>(q->size()));
        for (const ConflictInfo& c : *q) records::visit(rec, c);
    }
    w.u8(static_cast<uint8_t>(state_)).u8(static_cast<uint8_t>(active_)).u64(tick_).u64(timer_start_);
    w.boolean(force_).i32(retreating_).i32(pause_held_).boolean(has_choice_).u8(static_cast<uint8_t>(choice_));

    // Auto-resolve in flight.
    w.boolean(ar_in_.space).i32(ar_in_.attacker).i32(ar_in_.retreating).boolean(ar_in_.from_tactical);
    w.u32(static_cast<uint32_t>(ar_in_.combatants.size()));
    const auto put_combatant = [&w](const ArCombatant& c) {
        w.i32(c.owner);
        w.u32(static_cast<uint32_t>(c.pieces.size()));
        for (const ArPiece& p : c.pieces) w.u32(p.type).u64(p.categories).f32(p.power);
        w.f32(c.own_power).boolean(c.hero).boolean(c.always_dies).boolean(c.super).boolean(c.super_killer);
        w.u32(static_cast<uint32_t>(c.starbase.size()));
        for (const ArStarbaseLevel& l : c.starbase) w.u32(l.type).f32(l.power);
        w.u32(static_cast<uint32_t>(c.strength_bonus.size()));  // v4
        for (const auto& [bit, factor] : c.strength_bonus) w.u8(bit).f32(factor);
        w.u32(static_cast<uint32_t>(c.spawned.size()));  // v5 (#193)
        for (const ArPiece& p : c.spawned) w.u32(p.type).u64(p.categories).f32(p.power);
        w.u32(c.shot.type).u64(c.shot.categories).f32(c.shot.power);
        w.boolean(c.planet);  // v6 (#558)
    };
    for (const ArCombatant& c : ar_in_.combatants) put_combatant(c);
    w.u32(static_cast<uint32_t>(ar_in_.players.size()));
    for (const ArSideInfo& s : ar_in_.players) w.i32(s.player).boolean(s.ai).boolean(s.playable);
    w.u32(static_cast<uint32_t>(ar_in_.cargo.size()));
    for (const AutoResolveInput::Cargo& c : ar_in_.cargo) {
        w.i32(c.owner).boolean(c.hero);
        put_combatant(c.stand_in);  // v8 (#2151)
        w.boolean(c.ground_shot);
    }
    put_handles(w, st, ar_objects_);
    put_handles(w, st, ar_cargo_);

    // Last result.
    const AutoResolveResult& a = last_ar_;
    w.boolean(a.valid).boolean(a.degenerate).i32(a.winner).i32(a.loser).i32(a.retreating);
    put_u8s(w, a.survives);
    put_u32s(w, a.starbase_type);
    put_u8s(w, a.cargo_survives);
    for (int s = 0; s < 2; ++s) put_f64s(w, a.vec[s]);
    for (int s = 0; s < 2; ++s) put_f64s(w, a.rem[s]);
    for (int s = 0; s < 2; ++s) w.f64(a.strength[s]).f64(a.budget[s]).i32(a.side_player[s]).u32(a.losses[s]);
    w.u32(a.draws);

    // Active battle request.
    records::visit(rec, request_.info);
    w.str(request_.map).i32(request_.base_level);
    w.u32(static_cast<uint32_t>(request_.forces.size()));
    for (const BattleForces& f : request_.forces) {
        w.i32(f.player);
        put_handles(w, st, f.start);
        put_handles(w, st, f.reserve);
    }
    put_handle(w, st, request_.starbase);
    put_handles(w, st, request_.structures);
    w.boolean(request_.land_base_destruction_forces_retreat).boolean(request_.space_station_destruction_forces_retreat);
    w.boolean(request_.linked);
    w.boolean(request_.sandbox);  // v3
    for (const BattleForces& f : request_.forces) {  // v7 (#758)
        std::vector<ObjectHandle> units, flagships;
        for (const BattleForces::FlagshipContent& c : f.flagship_contents) {
            units.push_back(c.unit);
            flagships.push_back(c.flagship);
        }
        put_handles(w, st, units);
        put_handles(w, st, flagships);
    }

    w.u32(static_cast<uint32_t>(planet_map_.size()));
    for (const std::string& m : planet_map_) w.str(m);
    w.u32(static_cast<uint32_t>(log_.size()));
    for (const ConflictLogEntry& e : log_) records::visit(rec, e);
}

bool ConflictManager::read(ByteReader& r) {
    const objects::ObjectStore& st = sim_->store();
    const uint32_t version = r.u32();
    if (!r.ok() || !save_version_current("galactic.conflicts", version, {kConflictSaveVersion})) return false;
    const uint32_t rows = r.u32();
    if (!r.ok() || rows != sim_->planets().size()) return false;
    const int32_t P = static_cast<int32_t>(sim_->players().size());
    const auto player_ok = [P](int32_t p) { return p >= kNoPlayer && p < P; };

    std::vector<ConflictInfo> qs[2];
    for (std::vector<ConflictInfo>& q : qs) {
        uint32_t n = 0;
        if (!r.count(n, 21)) return false;
        q.resize(n);
        for (ConflictInfo& c : q)
            if (!get_info(r, st, c) || c.planet >= rows || !player_ok(c.attacker) || !player_ok(c.defender)) return false;
    }
    const int8_t state = static_cast<int8_t>(r.u8());
    const uint8_t active = r.u8();
    const uint64_t tick = r.u64(), timer_start = r.u64();
    const bool force = r.boolean();
    const int32_t retreating = r.i32(), pause_held = r.i32();
    const bool has_choice = r.boolean();
    const uint8_t choice = r.u8();
    if (!r.ok() || !valid_state(state) ||
        (active != static_cast<uint8_t>(ConflictKind::Land) && active != static_cast<uint8_t>(ConflictKind::Space)) ||
        !player_ok(retreating) || pause_held < 0 || choice > static_cast<uint8_t>(BattleChoice::Retreat))
        return false;

    AutoResolveInput in;
    in.space = r.boolean();
    in.attacker = r.i32();
    in.retreating = r.i32();
    in.from_tactical = r.boolean();
    uint32_t nc = 0;
    if (!r.ok() || !r.count(nc, 17)) return false;
    in.combatants.resize(nc);
    const auto& types = sim_->rules().types;
    const auto get_combatant = [&r, &types](ArCombatant& c) {
        c.owner = r.i32();
        uint32_t np = 0;
        if (!r.count(np, 16)) return false;
        c.pieces.resize(np);
        for (ArPiece& p : c.pieces) {
            p.type = objects::read_type_index(r);
            p.categories = r.u64();
            p.power = r.f32();
            p.name = p.type < types.size() ? std::string_view(types[p.type].name) : std::string_view();  // as combatant_of
        }
        c.own_power = r.f32();
        c.hero = r.boolean();
        c.always_dies = r.boolean();
        c.super = r.boolean();
        c.super_killer = r.boolean();
        uint32_t nsb = 0;
        if (!r.count(nsb, 8)) return false;
        c.starbase.resize(nsb);
        for (ArStarbaseLevel& l : c.starbase) {
            l.type = objects::read_type_index(r);
            l.power = r.f32();
        }
        {
            uint32_t nb = 0;
            if (!r.count(nb, 5)) return false;
            c.strength_bonus.resize(nb);
            for (auto& [bit, factor] : c.strength_bonus) {
                bit = r.u8();
                factor = r.f32();
            }
        }
        const auto get_piece = [&r, &types](ArPiece& p) {
            p.type = objects::read_type_index(r);
            p.categories = r.u64();
            p.power = r.f32();
            p.name = p.type < types.size() ? std::string_view(types[p.type].name) : std::string_view();
        };
        {  // #193: the spawned pieces and the one shot
            uint32_t ns = 0;
            if (!r.count(ns, 16)) return false;
            c.spawned.resize(ns);
            for (ArPiece& p : c.spawned) get_piece(p);
            get_piece(c.shot);
        }
        c.planet = r.boolean();  // #558
        if (!r.ok()) return false;
        // #144: a piece whose type the current data lacks (the remap's kRemapGone) refuses the save; these fields have no
        // range check of their own.
        const auto gone = [](uint32_t t) { return t == objects::kRemapGone; };
        for (const ArPiece& p : c.pieces)
            if (gone(p.type)) return false;
        for (const ArPiece& p : c.spawned)
            if (gone(p.type)) return false;
        for (const ArStarbaseLevel& l : c.starbase)
            if (gone(l.type)) return false;
        return !gone(c.shot.type);
    };
    for (ArCombatant& c : in.combatants)
        if (!get_combatant(c)) return false;
    uint32_t nsides = 0;
    if (!r.count(nsides, 6)) return false;
    in.players.resize(nsides);
    for (ArSideInfo& s : in.players) {
        s.player = r.i32();
        s.ai = r.boolean();
        s.playable = r.boolean();
    }
    uint32_t ncargo = 0;
    if (!r.count(ncargo, 23)) return false;
    in.cargo.resize(ncargo);
    for (AutoResolveInput::Cargo& c : in.cargo) {
        c.owner = r.i32();
        c.hero = r.boolean();
        if (!get_combatant(c.stand_in)) return false;
        c.ground_shot = r.boolean();
    }
    std::vector<ObjectHandle> ar_objects, ar_cargo;
    if (!r.ok() || !get_handles(r, st, ar_objects) || !get_handles(r, st, ar_cargo)) return false;
    // auto_finish walks the object lists in parallel with the combatant / cargo lists.
    if (ar_objects.size() != in.combatants.size() || ar_cargo.size() != in.cargo.size()) return false;

    AutoResolveResult a;
    a.valid = r.boolean();
    a.degenerate = r.boolean();
    a.winner = r.i32();
    a.loser = r.i32();
    a.retreating = r.i32();
    if (!r.ok() || !get_u8s(r, a.survives) || !get_types(r, a.starbase_type) || !get_u8s(r, a.cargo_survives)) return false;
    for (const uint32_t t : a.starbase_type)
        if (t == objects::kRemapGone) return false;  // #144
    for (int s = 0; s < 2; ++s)
        if (!get_f64s(r, a.vec[s])) return false;
    for (int s = 0; s < 2; ++s)
        if (!get_f64s(r, a.rem[s])) return false;
    for (int s = 0; s < 2; ++s) {
        a.strength[s] = r.f64();
        a.budget[s] = r.f64();
        a.side_player[s] = r.i32();
        a.losses[s] = r.u32();
    }
    a.draws = r.u32();
    if (!r.ok()) return false;

    BattleRequest req;
    if (!get_info(r, st, req.info) || !get_str(r, req.map)) return false;
    req.base_level = r.i32();
    uint32_t nforces = 0;
    if (!r.ok() || !r.count(nforces, 12)) return false;
    req.forces.resize(nforces);
    for (BattleForces& f : req.forces) {
        f.player = r.i32();
        if (!r.ok() || !get_handles(r, st, f.start) || !get_handles(r, st, f.reserve)) return false;
    }
    if (!get_handle(r, st, req.starbase) || !get_handles(r, st, req.structures)) return false;
    req.land_base_destruction_forces_retreat = r.boolean();
    req.space_station_destruction_forces_retreat = r.boolean();
    req.linked = r.boolean();
    req.sandbox = r.boolean();
    for (BattleForces& f : req.forces) {  // #758
        std::vector<ObjectHandle> units, flagships;
        if (!get_handles(r, st, units) || !get_handles(r, st, flagships) || units.size() != flagships.size()) return false;
        for (size_t i = 0; i < units.size(); ++i) f.flagship_contents.push_back({units[i], flagships[i]});
    }

    uint32_t nmaps = 0;
    if (!r.ok() || !r.count(nmaps, 4)) return false;
    std::vector<std::string> maps(nmaps);
    for (std::string& m : maps)
        if (!get_str(r, m)) return false;
    uint32_t nlog = 0;
    if (!r.count(nlog, 54)) return false;
    std::vector<ConflictLogEntry> log(nlog);
    records::Reader rec(r, st);
    for (ConflictLogEntry& e : log) {
        records::visit(rec, e);
        if (!r.ok() || !valid_kind(e.kind)) return false;
    }
    if (!r.ok() || !r.done()) return false;

    // ---- commit ----
    space_q_ = std::move(qs[0]);
    land_q_ = std::move(qs[1]);
    state_ = static_cast<ConflictState>(state);
    active_ = static_cast<ConflictKind>(active);
    tick_ = tick;
    timer_start_ = timer_start;
    force_ = force;
    retreating_ = retreating;
    pause_held_ = pause_held;
    has_choice_ = has_choice;
    choice_ = static_cast<BattleChoice>(choice);
    ar_in_ = std::move(in);
    ar_objects_ = std::move(ar_objects);
    ar_cargo_ = std::move(ar_cargo);
    last_ar_ = std::move(a);
    request_ = std::move(req);
    planet_map_ = std::move(maps);
    log_ = std::move(log);
    return true;
}

}  // namespace alamo::galactic
