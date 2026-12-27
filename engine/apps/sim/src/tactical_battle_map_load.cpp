#include "tactical_battle_host_internal.hpp"

namespace alamo::sim {

using namespace bo3split;

// ---- map load (REMAINING_GAPS §3.1) ---------------------------------------------------------------------------------

namespace {

uint8_t marker_kind(uint32_t crc) {
    static const uint32_t station = name_crc("Space Station Position"), orbital = name_crc("Orbital Special Structure Position"),
                          in_base = name_crc("In Base Special Structure Position"),
                          out_base = name_crc("Out Base Special Structure Position"), defend = name_crc("Defending Forces Position"),
                          attack = name_crc("Attacker Entry Position"), death_star = name_crc("DEATH_STAR_POSITION");
    if (crc == station) return kMkStation;
    if (crc == orbital) return kMkOrbital;
    if (crc == in_base) return kMkInBase;
    if (crc == out_base) return kMkOutBase;
    if (crc == defend) return kMkDefend;
    if (crc == attack) return kMkAttack;
    if (crc == death_star) return kMkDeathStar;
    return kMkOther;
}

// Mini 0x0B of the placement (0x459 object chunk): the base level byte (obj +0x39c); absent = 0.
int32_t placement_base_level(const terrain::ObjectPlacement& pl) {
    const terrain::RawMini* m = terrain::find_mini(pl.placement_raw, 0x0B);
    return (m && !m->data.empty()) ? static_cast<int32_t>(m->data[0]) : 0;
}

// #334 t03 (the pad data pack's load 0x5612d0 [H]): mini 2 of the placement's 0x476/1 pad data, the pre-placed type's name
// CRC (type +0x11c, resolved by 0x407db0); 0 when absent.
uint32_t placement_preplaced_crc(const terrain::ObjectPlacement& pl) {
    uint32_t crc = 0;
    return terrain::raw_u32(pl.pad_raw, 0x02, crc) ? crc : 0u;
}

// bkg3 b0028: mini 0x29 of the placement, the garrison / hangar spawn byte (obj +0x3CB, map load 0x39ce40); -1 when absent.
int32_t placement_garrison_spawn(const terrain::ObjectPlacement& pl) {
    const terrain::RawMini* m = terrain::find_mini(pl.placement_raw, 0x29);
    return (m && !m->data.empty()) ? static_cast<int32_t>(m->data[0]) : -1;
}

// t50: the slot of a skirmish team marker "Team_NN_<what>" (MultiplayerStructureMarker / Marker types of the MP maps): NN as a
// number, -1 when the name has another shape. [M] team NN = skirmish slot NN.
int32_t team_marker_slot(std::string_view name) {
    if (name.size() < 9) return -1;
    static constexpr std::string_view kTeam = "TEAM_";
    if (!ascii_istarts_with(name, kTeam)) return -1;
    if (name[5] < '0' || name[5] > '9' || name[6] < '0' || name[6] > '9' || name[7] != '_') return -1;
    return (name[5] - '0') * 10 + (name[6] - '0');
}

// Facing of a map placement: its yaw rotates the model as authored, whose nose is model -Y (ALO convention), so the
// facing is Rz(yaw) x (0, -1, 0) (render::object_transform of it equals the placement transform).
Vec3 yaw_facing(float yaw_deg) {
    float s = 0.0f, c = 1.0f;
    dmath::sincos(yaw_deg * (dmath::kPiF / 180.0f), s, c);
    return {s, -c, 0.0f};
}

// Map_Load_Spawn_Table: {type, weight} pairs -> {type, cumulative weight} (24-byte entries, type +0x20b0). Unresolved
// names are skipped [M].
std::vector<std::pair<objects::TypeIndex, float>> spawn_table(const objects::GameObjectTypes& types, objects::TypeIndex t) {
    std::vector<std::pair<objects::TypeIndex, float>> out;
    const std::span<const std::string_view> list = types.get(t, objects::tags::Map_Load_Spawn_Table);
    float cum = 0.0f;
    for (size_t i = 0; i + 1 < list.size(); i += 2) {
        const objects::TypeIndex x = types.resolve_name(ascii_trim(list[i]));
        const float w = std::strtof(std::string(ascii_trim(list[i + 1])).c_str(), nullptr);
        if (x == objects::kNone || x >= types.size()) continue;
        cum = cum + w;
        out.emplace_back(x, cum);
    }
    return out;
}

}  // namespace

std::vector<std::pair<bool, Vec3>> TacticalBattle::bt_start_markers() const {
    std::vector<std::pair<bool, Vec3>> out;
    for (const MapMarker& m : bt_.markers)
        if (m.kind == kMkDefend || m.kind == kMkAttack) out.emplace_back(m.kind == kMkDefend, m.pos);
    return out;
}

std::optional<TacticalBattle::MapUnitAiStamps> TacticalBattle::take_unit_ai_stamps(objects::ObjectId id) {
    const auto it = std::lower_bound(map_state_.map_unit_ai_stamps.begin(), map_state_.map_unit_ai_stamps.end(), id,
                                     [](const MapUnitAiStamps& e, objects::ObjectId v) { return e.id < v; });
    if (it == map_state_.map_unit_ai_stamps.end() || it->id != id) return std::nullopt;
    const MapUnitAiStamps out = *it;
    map_state_.map_unit_ai_stamps.erase(it);
    return out;
}

bool TacticalBattle::bt_owner_valid(int32_t owner) const {
    return owner >= 0 && static_cast<size_t>(owner) < galaxy_->players().size() && static_cast<uint32_t>(owner) < bt_.players;
}

bool TacticalBattle::bt_owner_neutral(int32_t owner) const {
    if (owner < 0 || static_cast<size_t>(owner) >= galaxy_->players().size()) return false;
    const uint32_t f = galaxy_->players()[static_cast<size_t>(owner)].faction;
    return f < galaxy_->rules().factions.size() && galaxy_->rules().factions[f].is_neutral;
}

int32_t TacticalBattle::bt_relation(int32_t p, int32_t q) const {
    const int32_t r = combat_->relation(p, q);
    return r >= 0 ? r : p == q ? 0 : 1;
}

void TacticalBattle::set_relation(int32_t p, int32_t q, galactic::Relation r) {
    const uint8_t relation = r == galactic::Relation::Enemy ? 1 : r == galactic::Relation::Neutral ? 2 : 0;
    combat_->set_relation(p, q, relation);
    if (fog_state_.enabled) fog_state_.system.set_relation(p, q, relation == 0 ? 0 : 1);
}

uint8_t TacticalBattle::bt_start_relation(int32_t p, int32_t q) const {
    // S7 t30 (TACTICAL_COMBAT §2.10) [H]. Players without a galactic player: enemies of everyone else (the old default).
    const auto& ps = galaxy_->players();
    if (p < 0 || q < 0 || static_cast<size_t>(p) >= ps.size() || static_cast<size_t>(q) >= ps.size()) return p == q ? 0 : 1;
    const auto& fs = galaxy_->rules().factions;
    const uint32_t fp = ps[static_cast<size_t>(p)].faction, fq = ps[static_cast<size_t>(q)].faction;
    const bool np = bt_owner_neutral(p), nq = bt_owner_neutral(q);
    if (cfg_.skirmish) {  // 0x297300: every pair overwritten, the XML lists ignored
        if (np) return 2;  // its own entry too
        if (p == q) return 0;
        if (nq) return 2;
        // skm2 t02 (TACTICAL_COMBAT §2.10, 0x295cf0 -> 0x297470 [M]): in a team game (BattleConfig::skirmish_team_game) allies
        // are the same team id (-1 = no team); the faction is not used. Players without a slot (Hostile, Pirates, ...) have no team.
        if (!cfg_.skirmish_slots.empty() && cfg_.skirmish_team_game) {
            const int32_t tp = skirmish_team(p), tq = skirmish_team(q);
            return tp >= 0 && tp == tq ? 0 : 1;
        }
        return fp == fq ? 0 : 1;
    }
    // Campaign (Create_Default_Players 0x294360). [port] once a script wrote the galactic table (Make_Ally / Make_Enemy),
    // it is the source: enemy there = enemy here, anything else 0 / 2.
    if (p == q) return 0;
    if (!galaxy_->diplomacy_state_default()) {
        const galactic::Relation r = galaxy_->relation(p, q);
        if (r == galactic::Relation::Enemy) return 1;
        return r == galactic::Relation::Neutral ? 2 : 0;
    }
    if (np || nq) return 2;
    if (fp == fq) return 0;
    if (fp >= fs.size() || fq >= fs.size()) return 1;
    // [port] a faction with neither list stays an enemy of every other non-neutral faction (the old default): only the
    // synthetic test data has such factions; every shipped non-neutral faction lists its Enemies.
    if (fs[fp].allies.empty() && fs[fp].enemies.empty()) return 1;
    const std::string& gname = fs[fq].name;
    uint8_t v = 2;  // the constructor's value ("undefined feelings")
    for (const std::string& n : fs[fp].allies)
        if (ascii_iequals(n, gname)) v = 0;
    for (const std::string& n : fs[fp].enemies)  // Enemies wins over Allies
        if (ascii_iequals(n, gname)) v = 1;
    return v;
}

int32_t TacticalBattle::bt_map_owner(uint32_t raw) const {
    // [probe 2026-10-29] (tools/probe_mod/s10_map_owners): a .ted owner (mini 02) is a faction index (FactionFiles order)
    // resolved to that faction's player; a native faction without a player belongs to the Hostile player (Hutts props
    // -> Hostile in skirmish). [inferred] "native" = a faction neither Is_Playable nor Is_Neutral; the Hostile player =
    // the first player of GalacticRules::native_owner_faction (by data; FoC: Hostile). Anything else without a
    // player: -1 (dropped as an unknown id).
    // #685 row 3: the skirmish list now holds a player per Create_Player_In_Multiplayer_Games faction (Pirates, Sarlacc,
    // Hutts too), but the same probe shows the raw-7 (Hutts) PYNGANI_SPAWN_HOUSE owned by the Hostile player (id 6, Find_Player
    // ("Hostile")) with a Hutts player present (id 8 on its 4-entry lobby) [M]. [port] So a native faction's object goes to
    // the Hostile player first in a skirmish (cfg_.skirmish), its own player only when there is no Hostile player: the
    // owners are those before #685. A campaign keeps the faction's own player first.
    const auto& ps = galaxy_->players();
    const auto& fs = galaxy_->rules().factions;
    const bool native_raw = cfg_.skirmish && raw < fs.size() && !fs[raw].is_playable && !fs[raw].is_neutral;
    const uint32_t native = galaxy_->rules().native_owner_faction();
    for (size_t p = 0; native_raw && native != galactic::kNoIndex && p < ps.size(); ++p)
        if (ps[p].faction == native) return static_cast<int32_t>(p);
    for (size_t p = 0; p < ps.size(); ++p)
        if (ps[p].faction == raw) return static_cast<int32_t>(p);
    if (raw >= fs.size() || fs[raw].is_playable || fs[raw].is_neutral) return -1;
    for (size_t p = 0; native != galactic::kNoIndex && p < ps.size(); ++p)
        if (ps[p].faction == native) return static_cast<int32_t>(p);
    return -1;
}

void TacticalBattle::bt_map_prepass() {
    // §3.1 items 2-4, in map object order (no draws): an object whose base level (mini 0x0B) exceeds the battle's base
    // level (D +0x130 land / +0x148 space) is destroyed; an unknown owner id is destroyed ("An object was saved with a
    // Player ID that no longer exists!"); the branched-map discard (single player, defender given, type
    // Is_Branched_Map_Discardable) keeps only owner = defender, Loads_When_Faction_Present and owner = attacker, an owner
    // faction without Can_Control_Planets, an Is_Marker type, or a type with MARKER in <Behavior> (#70 t02 [H]: 0x2b0a20
    // calls 0x370320(type, 0x11, -1) at 0x2b0c85 / 0x2b0ceb; set -1 -> 4, BehaviorSet::Generic); a linked battle (the [M]
    // global 0x140b155d8 != -1, [port] = BattleRequest::linked) also keeps owner = attacker (Kessel UM01's jailed
    // UMP_TYBER_ZANN). The dropped placements leave map_state_.map (no grid stamp, no spawn). The kept placements' selectable / mobile
    // types and every Map_Load_Spawn_Table entry join the battle tables.
    const objects::GameObjectTypes& types = catalog_->types();
    const TypeCrcIndex& index = catalog_->type_crc_index();
    const int32_t base = req_.base_level, def = req_.info.defender, att = req_.info.attacker;
    auto can_control = [this](int32_t o) {
        const uint32_t f = galaxy_->players()[static_cast<size_t>(o)].faction;
        return f < galaxy_->rules().factions.size() && galaxy_->rules().factions[f].can_control_planets;
    };
    map_state_.map_stats = {};
    map_state_.map_stats.placements = static_cast<uint32_t>(map_state_.map.objects.size());
    std::vector<terrain::ObjectPlacement> kept;
    kept.reserve(map_state_.map.objects.size());
    std::vector<uint8_t> swapped;  // bkg3 b0028: parallel to kept, 1 = made by the team-marker swap
    swapped.reserve(map_state_.map.objects.size());
    const size_t before = tables_state_.types_used.size();
    auto use = [this](uint32_t t) {
        if (std::find(tables_state_.types_used.begin(), tables_state_.types_used.end(), t) == tables_state_.types_used.end()) tables_state_.types_used.push_back(t);
    };
    auto combat_candidate = [&types, this](objects::TypeIndex t) {
        return (types.has_behavior(t, objects::BehaviorSet::Union, objects::beh::Locomotor) ||
                types.has_behavior(t, objects::BehaviorSet::Union, objects::beh::Selectable)) &&
               rules_->type(static_cast<uint32_t>(t)).members.empty();
    };
    // a company placed on the map (or picked by its spawn table) is expanded by bt_map_load: its members, the company
    // type and its TEAM types join the tables.
    std::vector<uint32_t> company_types;
    auto use_type = [&](objects::TypeIndex t) {
        if (t == objects::kNone || t >= types.size()) return;
        if (static_cast<uint32_t>(t) < rules_->types.size() && !rules_->type(static_cast<uint32_t>(t)).members.empty()) {
            company_types.clear();
            bt_company_types(static_cast<uint32_t>(t), company_types);
            for (const uint32_t x : company_types) use(x);
        } else if (combat_candidate(t)) {
            use(static_cast<uint32_t>(t));
        }
    };
    // t50: land skirmish team markers ("Team_NN_Command Center", "_Barracks", "_BuildPads_Position", "_Reinforcement_Point_Plus2_Cap",
    // ...): the marker stands for the pad (or point) of slot NN's faction, i.e. the Marker_For_Specific_Object_Type entry whose
    // Affiliation names that faction. [M] the retail skirmish setup creates these at game start; the rule is read from the
    // marker data (MULTIPLAYER_STRUCTURE_MARKERS.XML), the slot -> player map is skirmish_slot_player. The pad takes the marker's place.
    const auto& type_crcs = types.raw().types().name_crc;
    auto team_pad = [&](const terrain::ObjectPlacement& marker, objects::TypeIndex mt, terrain::ObjectPlacement& out) -> bool {
        const int32_t slot = team_marker_slot(types.name(mt));
        // skm2 t02 (BKG3_RE_ANSWERS Q3.1, 0x295cf0): with slot teams, the marker's number is a team: the first slot player of
        // that team takes it (a team's other slots get none).
        int32_t player = -1;
        if (slot >= 0 && !cfg_.skirmish_slots.empty()) {
            for (int32_t s = 0; s < skirmish_slot_count() && player < 0; ++s)
                if (const int32_t ps = skirmish_slot_player(s); ps >= 0 && skirmish_team(ps) == slot) player = ps;
        } else if (slot >= 0) {
            player = skirmish_slot_player(slot);
        }
        if (player < 0 || static_cast<size_t>(player) >= galaxy_->players().size()) return false;
        const uint32_t f = galaxy_->players()[static_cast<size_t>(player)].faction;
        if (f >= galaxy_->rules().factions.size()) return false;
        const std::string& faction = galaxy_->rules().factions[f].name;
        for (const std::string_view tok : types.get(mt, objects::tags::Marker_For_Specific_Object_Type)) {
            const objects::TypeIndex x = types.resolve_name(ascii_trim(tok));
            if (x == objects::kNone || x >= types.size() || x >= type_crcs.size()) continue;
            for (const std::string_view a : types.get(x, objects::tags::Affiliation))
                if (iequal_trim(a, faction)) {
                    out = marker;
                    out.type_crc = type_crcs[x];
                    out.owner = static_cast<uint32_t>(player);
                    return true;
                }
        }
        return false;
    };
    for (terrain::ObjectPlacement& pl : map_state_.map.objects) {
        if (placement_base_level(pl) > base) {
            ++map_state_.map_stats.base_level_drops;
            continue;
        }
        if (skirmish_land() || skirmish_map()) {  // t50: the team marker is replaced by its pad (the marker is not kept: it would block the pad)
            const objects::TypeIndex mt = index.find(pl.type_crc);
            terrain::ObjectPlacement pad;
            if (mt != objects::kNone && mt < types.size() && team_pad(pl, mt, pad)) {
                const objects::TypeIndex et = index.find(pad.type_crc);
                if (et != objects::kNone && et < types.size()) {
                    use_type(et);
                    for (const auto& [x, w] : spawn_table(types, et)) use_type(x);
                }
                kept.push_back(std::move(pad));
                swapped.push_back(1);
                continue;
            }
        }
        const int32_t o = bt_map_owner(pl.owner);  // [probe 2026-10-29] faction index -> player
        if (!bt_owner_valid(o)) {
            ++map_state_.map_stats.owner_drops;
            continue;
        }
        pl.owner = static_cast<uint32_t>(o);  // map_state_.map owners are player ids from here on (bt_map_load, markers)
        const objects::TypeIndex t = index.find(pl.type_crc);
        if (t != objects::kNone && t < types.size()) {
            if (def >= 0 && !cfg_.map_battle && types.get(t, objects::tags::Is_Branched_Map_Discardable)) {
                const bool keep = o == def || ((req_.linked || types.get(t, objects::tags::Loads_When_Faction_Present)) && o == att) ||
                                  !can_control(o) || types.get(t, objects::tags::Is_Marker) ||
                                  types.has_behavior(t, objects::BehaviorSet::Generic, objects::beh::Marker);
                if (!keep) {
                    ++map_state_.map_stats.discards;
                    continue;
                }
            }
            use_type(t);
            for (const auto& [x, w] : spawn_table(types, t)) use_type(x);
            // #334 t03: a campaign pad's pre-placed type (bt_pad_restore builds it) and its finished type
            if (const uint32_t pc = placement_preplaced_crc(pl); pc != 0 && !cfg_.skirmish) {
                const objects::TypeIndex u = index.find(pc);
                if (u != objects::kNone && u < types.size())
                    use_type(uc_behavior() != objects::kNoBehavior && types.has_behavior(u, objects::BehaviorSet::Union, uc_behavior())
                                 ? types.resolve_name(types.get(u, objects::tags::Tactical_Buildable_Constructed))
                                 : u);
            }
        }
        kept.push_back(std::move(pl));
        swapped.push_back(0);
    }
    map_state_.map.objects = std::move(kept);
    bt_.team_swap = std::move(swapped);
    // map1 t07 (REMAINING_GAPS §3.2 steps 1 / 6 / 7): the picked starbase type and the start units' Space_Escort_Unit_Types.
    bt_pick_starbase();
    if (space_)
        for (const Participant& p : parts_) {
            if (p.reserve || p.starbase || p.structure || p.built || p.type >= types.size()) continue;
            for (const objects::TypeIndex x : types.get_type_refs(static_cast<objects::TypeIndex>(p.type), objects::tags::Space_Escort_Unit_Types)) {
                company_types.clear();
                if (x != objects::kNone && x < types.size()) bt_company_types(static_cast<uint32_t>(x), company_types);
                for (const uint32_t y : company_types) use(y);
            }
        }
    if (tables_state_.types_used.size() != before) tables_extend();
}

void TacticalBattle::bt_map_load(TacticalMode& mode, SimRng& rng) {
    map_state_.map_preplaced.clear();
    map_state_.map_hints.clear();
    map_state_.map_marker_names.clear();
    map_state_.map_poses.clear();
    map_state_.map_unit_ai_stamps.clear();
    bt_spawn_map_placements(mode, rng, false);
}

SimAnimation* TacticalBattle::bt_map_models() {
#ifdef ALAMO_SIM_HAVE_ANIM
    if (anim_) return anim_;
    if (visuals_.clone_models) return visuals_.clone_models;
    if (!catalog_->files()) return nullptr;
    if (!own_clone_models_) own_clone_models_ = std::make_unique<SimAnimation>(catalog_->types(), *catalog_->files());
    return own_clone_models_.get();
#else
    return nullptr;
#endif
}

std::vector<objects::TypeIndex> TacticalBattle::bt_map_model_types() const {
    const objects::GameObjectTypes& types = catalog_->types();
    const TypeCrcIndex& index = catalog_->type_crc_index();
    std::vector<objects::TypeIndex> out;
    // bit 1: pushed to `out`; bit 2: spawn_table(types, t) expanded (a type seen first as a spawn target may also
    // appear as a direct placement later).
    std::vector<uint8_t> seen(types.size(), 0);
    for (const terrain::ObjectPlacement& pl : map_state_.map.objects) {
        const objects::TypeIndex t = index.find(pl.type_crc);
        if (t == objects::kNone || t >= types.size() || (seen[t] & 2u)) continue;
        if (!(seen[t] & 1u)) out.push_back(t);
        seen[t] |= 3u;
        for (const auto& [x, w] : spawn_table(types, t)) {
            if (x < types.size() && !(seen[x] & 1u)) {
                seen[x] |= 1u;
                out.push_back(x);
            }
        }
    }
    return out;
}

void TacticalBattle::bt_spawn_team_swaps(TacticalMode& mode, SimRng& rng) {
    if (!(skirmish_land() || skirmish_map())) return;
    bt_spawn_map_placements(mode, rng, true);
}

void TacticalBattle::bt_spawn_map_placements(TacticalMode& mode, SimRng& rng, bool team_swaps) {
    // §3.1 in map object order. Map_Load_Spawn_Table (skipped when 0x140b15490 is set [port: never]): one synced float(0, 1)
    // r1; a spawn only when r1 >= 1 - W (W = the last cumulative weight); then r2 = synced float(0, W) [M upper bound], the
    // first cumulative >= r2; owner = the first player whose faction is in the chosen type's Affiliation, else the
    // marker's owner; the placeholder is removed. Spawned objects:
    //   * CAPTURE_POINT / garrison structures without a locomotor: S4 placement with the map owner (§3.3); the selectable
    //     ones are also third-party battle combat units of that owner (any owner, Is_Neutral included);
    //   * selectable / mobile objects (map units, turrets, base layouts): battle combat units (map participants; a third
    //     party when owned by neither side). #334 t01: an Is_Neutral owner's too [M: the map load's spawn has no owner
    //     test]; the relation table (TACTICAL_COMBAT §2.10 [H]: an Is_Neutral player is 2 towards everyone; every combat
    //     path reads 1) keeps them out of combat until a script's Make_Enemy;
    //   * map1 t03 (company expansion 0x2ab060, after the record loop [H]): a company / squadron type (Company_Units /
    //     Squadron_Units) is not an object of its own: each one, in map order, becomes its members through the company
    //     spawn 0x29e960 (every member created at the placement's position and facing for its owner, then the TEAM helper of
    //     REMAINING_GAPS §3.4) and the company object is removed; with a hint (0x482) every member gets HINT and the hint;
    //   * everything else (props, markers): inert store objects.
    // MARKER objects with an owner are remembered for §3.2 (bt_.markers); the start markers are also recognised by name
    // when the type is missing from the data [port: synthetic maps].
    const objects::GameObjectTypes& types = catalog_->types();
    const TypeCrcIndex& index = catalog_->type_crc_index();
    static const objects::BehaviorTypeId kMarker = objects::behavior_type_id("MARKER");
    static const objects::BehaviorTypeId kUnitAi = objects::behavior_type_id("UNIT_AI");
    const auto& names = types.raw().types().name_crc;
    // a placement's LAND_OBSTACLE stamp / SPACE_OBSTACLE static entry (id mv::map_stamp_id) moves to the
    // object spawned for it, so combat's per-object cell query (PassabilityGrid::occupies, the slot-43 aim walk) finds it and
    // the entry leaves with the object (land_obstacles_sync / space_obstacles_sync). A Map_Load_Spawn_Table pick drops the
    // placeholder's footprint and gets the spawned type's (MOVEMENT §1.3 / §2.2: the behaviours stamp on attach, the
    // placeholder is removed); a placement that spawns nothing (no pick, a skipped map company, a failed spawn) loses it.
    auto own_obstacles = [&](const terrain::ObjectPlacement& p, objects::TypeIndex spawned, objects::ObjectHandle h) {
        if (!movement_) return;
        const mv::ObjectId from = mv::map_stamp_id(static_cast<size_t>(&p - map_state_.map.objects.data()));
        const bool live = mode.primary().alive(h);
        const bool same = live && spawned == index.find(p.type_crc);
        if (space_) {
            mv::SpaceOccupancy& occ = movement_->space();
            if (same && occ.rekey_static(from, mode.primary().id(h))) return;
            occ.remove_static(from);
            if (live) space_obstacle_attach(mode, h);
        } else {
            mv::PassabilityGrid& grid = movement_->grid();
            if (same && grid.rekey(from, mode.primary().id(h))) return;
            grid.unstamp(from);
            if (live && mode.primary().has_behavior(h, objects::beh::LandObstacle)) land_obstacle_attach(mode, h);
        }
    };
    // AI_GALACTIC_TOKENS §9.4: a pad's base level byte +0x39C (mini 0x0B) for the persistence add (non-zero ones only).
    auto note_pad = [&](const terrain::ObjectPlacement& p, objects::ObjectHandle h) {
        if (!mode.primary().alive(h) || pad_behavior() == objects::kNoBehavior || !mode.primary().has_behavior(h, pad_behavior())) return;
        const objects::ObjectId id = mode.primary().id(h);
        // #334 t03: the pad's pre-placed type (pad data 0x476/1 mini 2), for setup's pre-build (ascending pad)
        const uint32_t pc = placement_preplaced_crc(p);
        if (const objects::TypeIndex u = pc != 0 ? index.find(pc) : objects::kNone; u != objects::kNone && u < types.size()) {
            const auto it = std::lower_bound(map_state_.map_preplaced.begin(), map_state_.map_preplaced.end(), id,
                                             [](const PreplacedPad& e, objects::ObjectId v) { return e.pad < v; });
            if (it == map_state_.map_preplaced.end() || it->pad != id) map_state_.map_preplaced.insert(it, PreplacedPad{id, u});
        }
        const int32_t level = placement_base_level(p);
        if (level == 0) return;
        pads_.record_level(id, level);
    };
    // q6 t28 (TERRAIN_WATER_POST 1.6): the placement's 0x482 hint name goes on the object created for it (the GOM loader
    // loads it into the object's hint holder). [port] A Map_Load_Spawn_Table pick does not inherit it (the placeholder that
    // held it is removed; whether the original copies it over is not read).
    auto note_hint = [&](const terrain::ObjectPlacement& p, objects::ObjectHandle h) {
        bt_note_record(mode, p, h);  // 0x4B7 behaviours, 0x46E marker name
        if (p.hint.empty() || !mode.primary().exists(h)) return;
        // q6 t32 (Q6_T30 §3 [H]): the reader skips chunk 0x482 when the object has no hint pack, that is no HINT from its
        // type or the record's 0x4B7 list: such an object gets no hint (FoC _SPACE_PLANET_AETENII_PIRACY has two).
        static const objects::BehaviorTypeId kHintBeh = objects::behavior_type_id("HINT");
        if (!mode.primary().has_behavior(h, kHintBeh)) {
            ++map_state_.map_stats.hints_skipped;
            return;
        }
        const objects::ObjectId id = mode.primary().id(h);
        const auto it = std::lower_bound(map_state_.map_hints.begin(), map_state_.map_hints.end(), id,
                                         [](const std::pair<objects::ObjectId, std::string>& e, objects::ObjectId v) { return e.first < v; });
        if (it == map_state_.map_hints.end() || it->first != id) map_state_.map_hints.insert(it, {id, p.hint});
    };
    const bool skirmish = skirmish_land() || skirmish_map();
    // skai t22 (SKAI_T22_SPACE_AI_RE Q1.1, Part 3 [H]): in a space skirmish the team-marker swap (0x295cf0) creates the
    // start station before the skirmish start (0xeed80) deletes and rebuilds the threat grid, so it never joins the new
    // grid's owner lists (its cells and threat come back at the first re-projection): the same store flag as skai t15's
    // pre-built land structures (objects::kFlagNoAiOwnerList, set there in bt_skirmish_base).
    auto note_stale = [&](const terrain::ObjectPlacement& p, objects::ObjectHandle h) {
        const size_t pi = static_cast<size_t>(&p - map_state_.map.objects.data());
        if (!space_ || !skirmish_map() || pi >= bt_.team_swap.size() || bt_.team_swap[pi] == 0 || !mode.primary().alive(h))
            return;
        mode.primary().set_flag(h, objects::kFlagNoAiOwnerList);
    };
    // storyb t16 (STORY_T04 §7.1 [H]): an Is_Decoration map object goes to retail's secondary store (objects::kFlagMapDecoration).
    auto note_decoration = [&](objects::TypeIndex t, objects::ObjectHandle h) {
        if (mode.primary().alive(h) && t < types.size() && types.get(t, objects::tags::Is_Decoration)) {
            mode.primary().set_flag(h, objects::kFlagMapDecoration);
            ++map_state_.map_stats.decorations;
        }
    };
    // #335 (MapPlacementPose): the placement's tilt (non-movers) and mini 0x2B, kept by object id with the spawn health.
    auto note_pose = [&](const terrain::ObjectPlacement& p, objects::TypeIndex t, objects::ObjectHandle h) {
        if (!mode.primary().alive(h)) return;
        MapPose r;
        r.id = mode.primary().id(h);
        uint32_t alt = 0;
        if (terrain::raw_u32(p.placement_raw, 0x2B, alt)) r.alt = static_cast<int32_t>(alt);
        float rot[3] = {p.rotation_deg[0], p.rotation_deg[1], p.rotation_deg[2]};
        (void)terrain::raw_f32x3(p.placement_raw, 0x12, rot);  // 0x39ce40: mini 0x12 overwrites +0x90 after mini 05
        const bool mover = t < types.size() && types.has_behavior(t, objects::BehaviorSet::Union, objects::beh::Locomotor);
        constexpr float kDegToRad = 0.017453292f;
        if (!mover && std::isfinite(rot[0]) && std::isfinite(rot[1])) {
            r.tilt_x = rot[0] * kDegToRad;
            r.tilt_y = rot[1] * kDegToRad;
        }
        if (r.alt < 0 && r.tilt_x == 0.0f && r.tilt_y == 0.0f) return;
        r.spawn_health = mode.primary().health(h);
        const auto it = std::lower_bound(map_state_.map_poses.begin(), map_state_.map_poses.end(), r.id,
                                         [](const MapPose& e, objects::ObjectId v) { return e.id < v; });
        if (it == map_state_.map_poses.end() || it->id != r.id) map_state_.map_poses.insert(it, r);
    };
    struct CompanyPlacement {
        const terrain::ObjectPlacement* pl;
        objects::TypeIndex type;
        int32_t owner;
        bool record;  // false: a Map_Load_Spawn_Table pick (the placeholder's record data is not carried over)
    };
    std::vector<CompanyPlacement> companies;  // expanded after the record loop, map order
    // #498 / #414: during map load (!team_swaps), objects run retail's object-parse order (0x3a4820 model start frame,
    // vf7 Attach for UNIT_AI 0x550ed0 and IDLE 0x62dd40) followed by map-load finish vf10 (0x3a0930: serviced behaviours
    // in reverse attach order, then non-serviced overrides including TERRAIN_TEXTURE_MODIFICATION's stamp draws on land).
    // Skirmish team-marker pads (team_swaps == true) run outside the map-init window through vf9, with no TTM stamps.
    objects::ObjectStore& map_store = mode.primary();
    if (!team_swaps) {
        map_store.on_model_create = [this, &mode, &rng](objects::ObjectStore& st, objects::ObjectHandle h) {
#ifdef ALAMO_SIM_HAVE_ANIM
            const objects::TypeIndex mt = st.type(h);
            if (mt == objects::kNone || mt >= catalog_->types().size()) return;
            if (anim_) {
                anim_->create_on_load(mode, st.id(h), mt, rng, events_.oi_global_frame);
            } else if (SimAnimation* src = bt_map_models()) {
                src->draw_start_frame_on_load(mode, mt, rng);
            }
#else
            (void)st, (void)h;
#endif
        };
        map_store.on_behavior_attach = [this, &mode, &rng](objects::ObjectStore& st, objects::ObjectHandle h, objects::BehaviorTypeId id) {
            if (id == kUnitAi && kUnitAi != objects::kNoBehavior) {
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
                const ai::tactical::UnitAiStamps s = ai::tactical::draw_unit_ai_stamps(rng, frame_);
                const int32_t reproj = s.reprojection_check, second = s.second;
#else
                const auto f = static_cast<int32_t>(frame_);
                const int32_t reproj = f + rng.range_int(0, 300) - 300;
                const int32_t second = f + rng.range_int(0, 150) - 150;
#endif
                const objects::ObjectId oid = st.id(h);
                const auto it = std::lower_bound(map_state_.map_unit_ai_stamps.begin(), map_state_.map_unit_ai_stamps.end(), oid,
                                                 [](const MapUnitAiStamps& e, objects::ObjectId v) { return e.id < v; });
                if (it == map_state_.map_unit_ai_stamps.end() || it->id != oid) map_state_.map_unit_ai_stamps.insert(it, {oid, reproj, second});
            } else if (id == objects::beh::Idle) {
#ifdef ALAMO_SIM_HAVE_ANIM
                if (anim_) anim_->attach_idle_on_load(mode, st.id(h), rng, events_.oi_global_frame);
                else (void)SimAnimation::draw_idle_timer(rng, events_.oi_global_frame);
#else
                (void)mode, (void)st, (void)h;
                (void)rng.range_int(210, 450);
#endif
            }
        };
        if (!space_) {
            map_store.on_map_init = [this, &rng](objects::ObjectStore& st, objects::ObjectHandle h, objects::BehaviorTypeId id) {
                bt_ttm_stamp(st, h, id, rng);
            };
        }
        map_store.set_map_init(true);
    }
    for (const terrain::ObjectPlacement& pl : map_state_.map.objects) {
        // bkg3 b0028 / map1 t05 (BKG3_RE_ANSWERS Q3.2 [H]): the object reader 0x39ce40 sets +0x3CB from mini 0x29 for every
        // map placement (campaign, story and skirmish maps alike), so a placement with byte 0 spawns nothing from its hangar
        // lists; a skirmish's team-marker structures get 0 from the swap. Absent mini: the creation value (on).
        const size_t pi_map = static_cast<size_t>(&pl - map_state_.map.objects.data());
        const bool is_swap = skirmish && pi_map < bt_.team_swap.size() && bt_.team_swap[pi_map] != 0;
        if (is_swap != team_swaps) continue;
        const bool byte_off = placement_garrison_spawn(pl) == 0;
        hangar_runtime_.hg_spawn_off = byte_off || is_swap;
        objects::TypeIndex t = index.find(pl.type_crc);
        static const objects::BehaviorTypeId kSpawnSquadron = objects::behavior_type_id("SPAWN_SQUADRON");
        if (byte_off && t != objects::kNone && t < types.size() && kSpawnSquadron != objects::kNoBehavior &&
            types.has_behavior(t, objects::BehaviorSet::Union, kSpawnSquadron))
            ++map_state_.map_stats.hangar_off;
        int32_t owner = static_cast<int32_t>(pl.owner);
        const Vec3 pos{pl.position[0], pl.position[1], pl.position[2]};
        const Vec3 face = yaw_facing(pl.rotation_deg[2]);
        if (t == objects::kNone || t >= types.size()) {
            const uint8_t k = marker_kind(pl.type_crc);
            if (k == kMkDeathStar && !bt_.have_ds) {
                bt_.ds_pos = {pos.x, pos.y, space_ ? 0.0f : pos.z};
                bt_.have_ds = true;
            } else if (k != kMkOther) {
                MapMarker m;
                m.kind = k;
                m.owner = owner;
                m.pos = pos;
                m.facing = face;
                m.map_id = static_cast<int32_t>(pl.object_id);
                bt_.markers.push_back(m);
            } else {
                ++map_state_.map_stats.unknown_types;
            }
            continue;
        }
        bool picked = false;  // a Map_Load_Spawn_Table pick (no hint)
        if (const auto table = spawn_table(types, t); !table.empty()) {
            ++map_state_.map_stats.spawn_tables;
            const float w = table.back().second;
            const float r1 = rng.range_float(0.0f, 1.0f);
            if (!(r1 >= 1.0f - w)) {  // no spawn: the placeholder goes
                own_obstacles(pl, objects::kNone, objects::ObjectHandle{});
                continue;
            }
            const float r2 = rng.range_float(0.0f, w);
            objects::TypeIndex pick = table.back().first;
            for (const auto& [x, cum] : table)
                if (cum >= r2) {
                    pick = x;
                    break;
                }
            t = pick;
            picked = true;
            bt_.secondary_type = t;  // #1239: retail keeps the last deferred pick (DAT_140b30570, 0x2b0a20 [H])
            hangar_runtime_.hg_spawn_off = false;  // map1 (Q6_T30 1): the pick is a new object from the generic create, +0x3CB its creation value
            ++map_state_.map_stats.spawn_table_picks;
            bt_.used = true;
            int32_t aff = -1;
            const std::span<const std::string_view> af = types.get(t, objects::tags::Affiliation);
            for (size_t p = 0; p < galaxy_->players().size() && aff < 0; ++p) {
                const uint32_t f = galaxy_->players()[p].faction;
                if (f >= galaxy_->rules().factions.size()) continue;
                for (const std::string_view a : af)
                    if (iequal_trim(a, galaxy_->rules().factions[f].name)) {
                        aff = static_cast<int32_t>(p);
                        break;
                    }
            }
            if (aff >= 0 && bt_owner_valid(aff)) owner = aff;
        }
        objects::SpawnParams sp;
        sp.type = t;
        sp.owner = owner;
        sp.position = pos;
        sp.facing = face;
        // [port] #1605 tier 1: TR's space-demo hint markers use both the model nose
        // (-Y, Orinda) and the editor arrow (+X, Hapan Assault). Teleport_And_Face
        // copies the marker's axis. Pick the one facing into the engagement, without
        // rotating placed models or changing an already inward-facing formation.
        if (space_demo() && !pl.hint.empty() && kMarker != objects::kNoBehavior &&
            types.has_behavior(t, objects::BehaviorSet::Union, kMarker)) {
            const Vec3 arrow{-face.y, face.x, 0.0f};
            const float inward = -(face.x * pos.x + face.y * pos.y);
            const float lateral = -(arrow.x * pos.x + arrow.y * pos.y);
            // Require a clear broadside. A diagonal approach (Orinda's flank) keeps its authored yaw.
            if (lateral > 2.0f * std::fabs(inward)) sp.facing = arrow;
        }
        const uint8_t kind = marker_kind(names[t]);
        if (kind == kMkDeathStar && !bt_.have_ds) {  // battle host: super-weapon spawner 0x2a00b0 (TACTICAL_GAPS §4.8)
            bt_.ds_pos = {pos.x, pos.y, space_ ? 0.0f : pos.z};
            bt_.have_ds = true;
        }
        if (static_cast<uint32_t>(t) < rules_->types.size() && !rules_->type(static_cast<uint32_t>(t)).members.empty()) {
            own_obstacles(pl, objects::kNone, objects::ObjectHandle{});  // the company object goes; its members stamp
            companies.push_back({&pl, t, owner, !picked});
            continue;
        }
        const bool mobile = types.has_behavior(t, objects::BehaviorSet::Union, objects::beh::Locomotor);
        const bool selectable = types.has_behavior(t, objects::BehaviorSet::Union, objects::beh::Selectable);
        objects::ObjectHandle placed{};
        if (!mobile && s4_placement(mode, t, sp, pl.health_fraction, &placed)) {  // S4: capture points / garrison structures
            own_obstacles(pl, t, placed);
            note_pad(pl, placed);
            if (!picked) note_hint(pl, placed);
            note_stale(pl, placed);
            note_decoration(t, placed);
            // a SELECTABLE one (Secondary_Abandoned_Sensor: Tactical_Health 700, Structure, Neutral at start) is a
            // combat object too, so Destroy_Structure / attack orders can kill it; whatever its map owner (the Is_Neutral
            // player's objects are skipped by the target scan, TACTICAL_COMBAT §2.2). [port] a third party: never decides
            // victory nor counts in a side's power (the shipped ones are Victory_Relevant No).
            if (selectable && placed && rules_->type(static_cast<uint32_t>(t)).members.empty()) {
                const uint32_t pi = bt_adopt_built(mode, placed, owner, pl.health_fraction, &rng, true);
                if (pi < parts_.size()) parts_[pi].third = true;
            }
            note_pose(pl, t, placed);
            continue;
        }
        if (mobile || selectable) {
            const objects::ObjectHandle h = mode.spawn(sp, pl.health_fraction);
            own_obstacles(pl, t, h);
            note_pad(pl, h);
            if (!picked) note_hint(pl, h);
            note_stale(pl, h);
            note_decoration(t, h);
            bt_adopt_built(mode, h, owner, pl.health_fraction, &rng, true);  // #334 t01: any owner
            note_pose(pl, t, h);
            continue;
        }
        const objects::ObjectHandle h = mode.spawn(sp, pl.health_fraction);
        own_obstacles(pl, t, h);
        note_pad(pl, h);
        if (!picked) note_hint(pl, h);
        note_stale(pl, h);
        note_decoration(t, h);
        note_pose(pl, t, h);
        if (kMarker != objects::kNoBehavior && types.has_behavior(t, objects::BehaviorSet::Union, kMarker) && owner >= 0) {
            MapMarker m;
            m.id = mode.primary().exists(h) ? mode.primary().id(h) : objects::kNoObjectId;
            m.type = t;
            m.kind = kind;
            m.owner = owner;
            m.pos = pos;
            m.facing = sp.facing;
            m.map_id = static_cast<int32_t>(pl.object_id);
            for (const std::string_view s : types.get(t, objects::tags::Marker_For_Specific_Object_Type)) {
                const objects::TypeIndex x = types.resolve_name(ascii_trim(s));
                if (x != objects::kNone && x < types.size()) m.specific.push_back(x);
            }
            bt_.markers.push_back(std::move(m));
        } else if (kind != kMkOther && kind != kMkDeathStar) {  // a start marker type without MARKER behaviour [port]
            MapMarker m;
            m.type = t;
            m.kind = kind;
            m.owner = owner;
            m.pos = pos;
            m.facing = face;
            m.map_id = static_cast<int32_t>(pl.object_id);
            bt_.markers.push_back(std::move(m));
        }
    }
    hangar_runtime_.hg_spawn_off = false;
    map_store.set_map_init(false);
    map_store.on_map_init = nullptr;
    map_store.on_model_create = nullptr;
    map_store.on_behavior_attach = nullptr;
    // company expansion (0x2ab060), after every record, in map order.
    for (const CompanyPlacement& c : companies) bt_expand_company(mode, *c.pl, c.type, c.owner, c.record);
}

// ---- map1: map record data, company expansion, starbase pick, escorts ---------------------------------------------------

std::string_view TacticalBattle::map_marker_name(objects::ObjectId id) const {
    const auto it = std::lower_bound(map_state_.map_marker_names.begin(), map_state_.map_marker_names.end(), id,
                                     [](const std::pair<objects::ObjectId, std::string>& e, objects::ObjectId v) { return e.first < v; });
    return it != map_state_.map_marker_names.end() && it->first == id ? std::string_view(it->second) : std::string_view();
}

bool TacticalBattle::start_camera_focus(int32_t player, Vec3& out) const {
    const BattleMapState::StartLook* s = player < 0 ? nullptr : map_state_.start_look(player);
    if (s) out = s->at;
    return s != nullptr;
}

Vec3 TacticalBattle::start_look_at(const TacticalMode& mode, int32_t player) const {
    Vec3 f{};
    if (start_camera_focus(player, f)) return {f.x, f.y, 0.0f};
    if (const BattleMapState::StartLook* own = map_state_.start_look(-1)) return {own->at.x, own->at.y, 0.0f};
    const objects::ObjectStore& st = mode.primary();
    double sx = 0, sy = 0;
    uint32_t n = 0;
    if (movement_)
        for (const objects::ObjectId id : movement_->unit_ids()) {
            const objects::ObjectHandle h = st.find(id);
            if (!st.alive(h) || st.owner(h) != player) continue;
            sx += st.position(h).x;
            sy += st.position(h).y;
            ++n;
        }
    if (n) return {static_cast<float>(sx / n), static_cast<float>(sy / n), 0.0f};
    const tactical::Aabb& bb = mode.bounds();
    return {0.5f * (bb.min.x + bb.max.x), 0.5f * (bb.min.y + bb.max.y), 0.0f};
}

void TacticalBattle::bt_note_record(TacticalMode& mode, const terrain::ObjectPlacement& pl, objects::ObjectHandle h) {
    // map1 t04 (Q6_T30 3 [H]): the base record reader 0x39c3a0 -> 0x39cca0 reads chunk 0x4B7 and attaches each listed
    // behaviour to the object (every shipped entry is HINT: how types without HINT in XML carry one); chunk 0x46E goes into
    // the object's marker data pack when it has one (MARKER, #70 t08 below). A behaviour the object already has is not
    // attached twice [port: ObjectStore::add_behavior].
    objects::ObjectStore& st = mode.primary();
    if (!st.exists(h)) return;
    for (const terrain::ObjectPlacement::ExtraBehavior& e : pl.extra_behaviors) {
        const objects::BehaviorTypeId b = objects::behavior_type_id_from_crc(e.name_crc);
        if (b != objects::kNoBehavior && st.add_behavior(h, b)) ++map_state_.map_stats.extra_behaviors;
    }
    if (pl.marker_name.empty()) return;
    // #70 t08 (legacy docs/re/Q6_T30_FIND_HINT_ORDER.md §3 [H]): the marker data pack (obj +0x1b8) exists only when MARKER is
    // attached, and the reader skips chunk 0x46E without it: an object without MARKER (type or 0x4B7) keeps no name.
    if (!st.has_behavior(h, objects::beh::Marker)) {
        ++map_state_.map_stats.marker_names_skipped;
        return;
    }
    ++map_state_.map_stats.marker_names;
    const objects::ObjectId id = st.id(h);
    const auto it = std::lower_bound(map_state_.map_marker_names.begin(), map_state_.map_marker_names.end(), id,
                                     [](const std::pair<objects::ObjectId, std::string>& e, objects::ObjectId v) { return e.first < v; });
    if (it == map_state_.map_marker_names.end() || it->first != id) map_state_.map_marker_names.insert(it, {id, pl.marker_name});
}

void TacticalBattle::bt_company_types(uint32_t company, std::vector<uint32_t>& out) const {
    // The types a spawned company needs in the battle tables (as script_spawn_company): its members, itself and its TEAM
    // object / behaviour types; a plain type: itself.
    auto add = [&out](uint32_t t) {
        if (std::find(out.begin(), out.end(), t) == out.end()) out.push_back(t);
    };
    if (company >= catalog_->types().size()) return;
    if (company >= rules_->types.size() || rules_->type(company).members.empty()) {
        add(company);
        return;
    }
    Participant P;
    P.type = company;
    const std::vector<uint32_t> members = spawn_types(P);
    for (const uint32_t m : members) add(m);
    add(company);
    uint32_t ot = 0xFFFFFFFFu, bt = 0xFFFFFFFFu, squad = 0;
    if (!members.empty() && bt_team(company, members.front(), ot, bt, squad)) {
        add(ot);
        add(bt);
    }
}

void TacticalBattle::bt_sky_domes(TacticalMode& mode) {
    // storyb t16 (legacy docs/re/STORYB_T16_SKY_DOME.md [H]; land 0x3bc1c0, space 0x4d98c0, from the post-load start): one object
    // per non-empty sky dome name (TEE minis 0x19 / 0x1A) of the picked environment that names a type, made with the plain
    // create in the PRIMARY store (Is_Decoration only matters to the map object reader), owner = the first Is_Neutral
    // faction's player, facing (roll A, pitch 0, yaw B) from the dome's two angles. Land position: half the terrain box
    // per axis (x = width x spacing / 2, y = height x spacing / 2, z = (max(0, top) - min(0, bottom)) / 2); space: the
    // origin. [port] the roll is not kept (the store facing is a direction); not saved separately (a store object).
    if (weather_.environment() >= map_state_.map.environments.environments.size()) return;
    const terrain::Environment& env = map_state_.map.environments.environments[weather_.environment()];
    const objects::GameObjectTypes& types = catalog_->types();
    const int32_t owner = galaxy_->neutral_player();
    Vec3 pos{0.0f, 0.0f, 0.0f};
    if (!space_ && map_state_.map.terrain.present) {
        float lo = 0.0f, hi = 0.0f;
        for (const int16_t h : map_state_.map.terrain.heights) {
            const float z = static_cast<float>(h) * terrain::kHeightScale;
            lo = std::min(lo, z);
            hi = std::max(hi, z);
        }
        pos = Vec3{std::fabs(static_cast<float>(map_state_.map.terrain.width) * terrain::kVertexSpacing) / 2.0f,
                   std::fabs(static_cast<float>(map_state_.map.terrain.height) * terrain::kVertexSpacing) / 2.0f, std::fabs(hi - lo) / 2.0f};
    }
    for (int k = 0; k < 2; ++k) {
        const std::string_view name = ascii_trim(env.skydome[k]);
        if (name.empty()) continue;
        const objects::TypeIndex t = types.resolve_name(name);
        if (t == objects::kNone || t >= types.size()) continue;
        objects::SpawnParams sp;
        sp.type = t;
        sp.owner = owner;
        sp.position = pos;
        sp.facing = yaw_facing(env.skydome_angle_deg[k][1]);
        (void)mode.primary().create(sp);
        ++map_state_.map_stats.sky_domes;
    }
}

void TacticalBattle::bt_expand_company(TacticalMode& mode, const terrain::ObjectPlacement& pl, objects::TypeIndex t, int32_t owner,
                                       bool record) {
    // map1 t03 (company expansion 0x2ab060 [H]): the company spawn 0x29e960 creates every member (Company_Units / Squadron_Units
    // order) at the company's position and facing for its owner, runs the TEAM helper (REMAINING_GAPS §3.4), and the company
    // object is removed. Members of a company with HINT and a hint get HINT (when they lack it) and a copy of the hint; the
    // company object is not findable. [M] 0x29e960 adopts nothing (as Lua Spawn_Unit's company path, deployment_.deploy_script): the
    // load's post-load pass gives each member its coordinator. #334 t01: a company of an Is_Neutral owner is a battle company
    // like any other (inert store objects only without a combat system); [M] obj +0x3C8 (mini 0x28) copied to the members
    // is not modelled.
    const auto ct = static_cast<uint32_t>(t);
    if (ct >= catalog_->types().size() || ct >= rules_->types.size() || rules_->type(ct).members.empty()) return;
    ++map_state_.map_stats.companies;
    objects::ObjectStore& st = mode.primary();
    const Vec3 pos{pl.position[0], pl.position[1], pl.position[2]};
    const Vec3 face = yaw_facing(pl.rotation_deg[2]);
    static const objects::BehaviorTypeId kHint = objects::behavior_type_id("HINT");
    // q6 t31 (Q6_T30 §1 / §3 [H]): only a company object with HINT (its type, or the record's 0x4B7 list) has a hint pack
    // for chunk 0x482, so only then do its members inherit.
    bool company_hint = kHint != objects::kNoBehavior &&
                        catalog_->types().has_behavior(t, objects::BehaviorSet::Union, kHint);
    for (const terrain::ObjectPlacement::ExtraBehavior& e : pl.extra_behaviors)
        company_hint = company_hint || (kHint != objects::kNoBehavior && objects::behavior_type_id_from_crc(e.name_crc) == kHint);
    const bool hinted = record && !pl.hint.empty() && company_hint;
    if (record && !pl.hint.empty() && !company_hint) ++map_state_.map_stats.hints_skipped;
    // storyb t17 (Q6_T30 §1 [H]: "every object created for it"): the TEAM containers the company spawn makes get the hint too
    // (UM01 Find_Hint("URBAN_HUMAN_CIV_TEAM", "first1")).
    auto give_hint = [&](objects::ObjectHandle h) {
        if (!hinted || !st.exists(h)) return;
        if (kHint != objects::kNoBehavior) (void)st.add_behavior(h, kHint);
        const objects::ObjectId id = st.id(h);
        const auto it = std::lower_bound(map_state_.map_hints.begin(), map_state_.map_hints.end(), id,
                                         [](const std::pair<objects::ObjectId, std::string>& e, objects::ObjectId v) { return e.first < v; });
        if (it == map_state_.map_hints.end() || it->first != id) map_state_.map_hints.insert(it, {id, pl.hint});
    };
    auto inherit = [&](objects::ObjectHandle h) {
        ++map_state_.map_stats.company_members;
        give_hint(h);
    };
    Participant P;
    P.galactic_id = objects::kNoObjectId;
    P.owner = owner;
    P.type = ct;
    if (!combat_ || !bt_.rng) {  // #334 t01: an Is_Neutral owner's company is a battle company too
        std::vector<objects::ObjectHandle> made;
        for (const uint32_t m : spawn_types(P)) {
            objects::SpawnParams sp;
            sp.type = static_cast<objects::TypeIndex>(m);
            sp.owner = owner;
            sp.position = pos;
            sp.facing = face;
            made.push_back(mode.spawn(sp, 1.0f));
            inherit(made.back());
        }
        // storyb t16 (STORY_T04 §7.1: retail UM01 has 14 URBAN_HUMAN_CIV_TEAM + 2 WOOKIE_TEAM for its Neutral prisoner
        // companies; battle companies since #334 t01): the company spawn runs the TEAM helper (REMAINING_GAPS §3.4) for an
        // inert company (no combat system) too - one store object of the team type per Max_Squad_Size chunk, at the chunk's
        // centroid, owner / facing of its first member, after every member. [port] The containers are inert like the
        // members (no Container record, no movement unit).
        uint32_t team_obj = 0xFFFFFFFFu, team_beh = 0xFFFFFFFFu, squad = 0;
        if (!made.empty() && st.exists(made.front()) &&
            bt_team(ct, static_cast<uint32_t>(st.type(made.front())), team_obj, team_beh, squad) && squad > 0) {
            for (size_t s0 = 0; s0 < made.size(); s0 += squad) {
                const size_t end = std::min(made.size(), s0 + squad);
                Vec3 c{0.0f, 0.0f, 0.0f};
                for (size_t i = s0; i < end; ++i) {
                    const Vec3 p = st.position(made[i]);
                    c.x = c.x + p.x;
                    c.y = c.y + p.y;
                    c.z = c.z + p.z;
                }
                const float inv = static_cast<float>(end - s0);
                objects::SpawnParams sp;
                sp.type = static_cast<objects::TypeIndex>(team_obj);
                sp.owner = st.owner(made[s0]);
                sp.position = Vec3{c.x / inv, c.y / inv, c.z / inv};
                sp.facing = st.facing(made[s0]);
                give_hint(st.create(sp));
                ++map_state_.map_stats.neutral_teams;
            }
        }
        return;
    }
    P.side = owner_side(owner);
    P.built = true;
    P.map = true;
    P.third = owner != req_.info.defender && owner != req_.info.attacker && owner_side(owner) < 2;  // slots 2.. count
    P.pop = 0.0f;
    const auto& gt = galaxy_->rules().types;
    P.power = ct < gt.size() ? gt[ct].ai_combat_power : 0.0f;
    const size_t n = spawn_types(P).size();
    for (size_t k = 0; k < n; ++k) P.spots.emplace_back(pos, face);
    const auto pi = static_cast<uint32_t>(parts_.size());
    parts_.push_back(std::move(P));
    const size_t u0 = units_.size(), c0 = teams_.containers.size();
    deployment_.deploy_script = true;
    deploy(mode, pi, *bt_.rng);
    deployment_.deploy_script = false;
    for (size_t k = u0; k < units_.size(); ++k) inherit(units_[k].h);
    for (size_t k = c0; k < teams_.containers.size(); ++k) give_hint(teams_.containers[k].h);  // its TEAM containers
    bt_.used = true;
}

}  // namespace alamo::sim
