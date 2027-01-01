#include "tactical_battle_host_internal.hpp"

namespace alamo::sim {

using namespace bo3split;

void TacticalBattle::bt_landing_points(TacticalMode& mode) {
    // §3.3: reinforcement / capture points keep their map owner (mini 02); nothing reassigns them at battle start. The
    // attacker's landing points are the REINFORCEMENT_POINT objects it owns from the map (store order, sorted by id).
    if (space_) return;
    static const objects::BehaviorTypeId kPoint = objects::behavior_type_id("REINFORCEMENT_POINT");
    if (kPoint == objects::kNoBehavior) return;
    const int32_t attacker = req_.info.attacker;
    if (attacker < 0) return;
    const objects::ObjectStore& st = mode.primary();
    std::vector<objects::ObjectId> mine;
    for (const objects::ObjectHandle h : st.all_objects())
        if (st.active(h) && st.has_behavior(h, kPoint) && st.owner(h) == attacker) mine.push_back(st.id(h));
    if (mine.empty()) {
        // [probe 2026-10-29] the attacker lands on a Neutral (map owner 3) reinforcement point - 3 / 17 units from its
        // start centroid - that it owns at the first frame; every other point stays Neutral. [inferred] the point = the
        // Is_Neutral-owned REINFORCEMENT_POINT nearest the attacker's anchor (Attacker Entry marker, else the fallback),
        // 2-D squared distance, ties -> lower id. [port] also for the port's skirmish invasions.
        objects::ObjectId best = objects::kNoObjectId;
        double best_d = 0.0;
        for (const objects::ObjectHandle h : st.all_objects()) {
            if (!st.active(h) || !st.has_behavior(h, kPoint) || !bt_owner_neutral(st.owner(h))) continue;
            const Vec3 p = st.position(h);
            const double dx = static_cast<double>(p.x) - static_cast<double>(deployment_.anchor[1].x);
            const double dy = static_cast<double>(p.y) - static_cast<double>(deployment_.anchor[1].y);
            const double dd = dx * dx + dy * dy;
            const objects::ObjectId id = st.id(h);
            if (best == objects::kNoObjectId || dd < best_d || (dd == best_d && id < best)) {
                best = id;
                best_d = dd;
            }
        }
        if (best != objects::kNoObjectId) {
            const objects::ObjectHandle h = mode.primary().find(best);
            if (script_change_owner(mode, h, attacker)) {
                s4_capture_grant(mode, best, attacker);
                mine.push_back(best);
            }
        }
    }
    std::sort(mine.begin(), mine.end());
    bt_.landing = mine;
    if (!mine.empty()) bt_.used = true;
}

uint32_t TacticalBattle::bt_ground_special_weapons(TacticalMode& mode) {
    // Retail creates every qualifying structure's weapon and the registration 0x35c520 silently removes a second one of the
    // same (player, Special_Weapon_Index), adding 1 to the first one's pack counter (+0x20). #487 [H]: the counter divides
    // the first weapon's recharge at each fire (0x373630, SpecialWeaponSystem::add_duplicate). [port] The duplicate is
    // not created (no object id used). The weapon has no galactic link, no
    // population share and no battle participant (not victory relevant, never a valid target); #87: it dies at its owner's
    // space retreat end (vf11 0x5335f0, complete_retreat).
    if (!space_ || cfg_.skirmish || !galaxy_ || !catalog_) return 0;
    const uint32_t pi = req_.info.planet;
    if (pi >= galaxy_->planets().size()) return 0;
    const int32_t owner = galaxy_->planets()[pi].owner;
    if (owner < 0) return 0;
    const objects::ObjectStore& gs = galaxy_->store();
    const objects::GameObjectTypes& types = catalog_->types();
    static const objects::BehaviorTypeId kOrbital = objects::behavior_type_id("DUMMY_ORBITAL_STRUCTURE");
    static const objects::BehaviorTypeId kSource = objects::behavior_type_id("DUMMY_SPECIAL_WEAPON_SOURCE");
    // Position: the first DUMMY_SPECIAL_WEAPON_SOURCE object of the mode (store order), else the origin.
    Vec3 pos{0.0f, 0.0f, 0.0f}, face{1.0f, 0.0f, 0.0f};
    {
        const objects::ObjectStore& st = mode.primary();
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && kSource != objects::kNoBehavior && st.has_behavior(h, kSource)) {
                pos = st.position(h);
                face = st.facing(h);
                break;
            }
    }
    struct Placed {
        int32_t index;              // Special_Weapon_Index
        objects::ObjectId weapon;   // its weapon (kNoObjectId: the spawn failed)
    };
    std::vector<Placed> placed;  // the owner's placed slots
    uint32_t n = 0;
    for (const objects::ObjectHandle g : galaxy_->planets()[pi].structures) {
        if (!gs.alive(g)) continue;
        const objects::TypeIndex t = gs.type(g);
        if (t >= types.size() || !types.get(t, objects::tags::Is_Special_Weapon_In_Space)) continue;
        if (kOrbital != objects::kNoBehavior && types.has_behavior(t, objects::BehaviorSet::Union, kOrbital)) continue;
        const int32_t idx = types.get(t, objects::tags::Special_Weapon_Index);
        // limit: retail TRL2_A_RE_ANSWERS Q1.2 (0x35c520, three special-weapon slots per player [H])
        constexpr int32_t kWeaponSlots = 3;
        const bool slot = idx >= 0 && idx < kWeaponSlots;
        if (slot) {
            const auto it = std::find_if(placed.begin(), placed.end(), [idx](const Placed& e) { return e.index == idx; });
            if (it != placed.end()) {  // #487: a duplicate of a placed weapon adds to its counter
                if (it->weapon != objects::kNoObjectId) l1_.add_duplicate(it->weapon);
                continue;
            }
        }
        objects::SpawnParams sp;
        sp.type = t;
        sp.owner = owner;
        sp.position = pos;
        sp.facing = face;
        const objects::ObjectHandle h = script_spawn_effect(mode, sp);
        if (slot) placed.push_back({idx, h ? mode.primary().id(h) : objects::kNoObjectId});
        if (h) {
            ++n;
            bt_.used = true;
        }
    }
    return n;
}

uint32_t TacticalBattle::bt_standalone_space_weapons(TacticalMode& mode) {
    if (!space_ || !skirmish_map() || !galaxy_ || !catalog_) return 0;
    const objects::GameObjectTypes& types = catalog_->types();
    static const objects::BehaviorTypeId kSource = objects::behavior_type_id("DUMMY_SPECIAL_WEAPON_SOURCE");
    Vec3 pos{0.0f, 0.0f, 0.0f}, face{1.0f, 0.0f, 0.0f};  // "Map Origin" without a source object
    {
        const objects::ObjectStore& st = mode.primary();
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && kSource != objects::kNoBehavior && st.has_behavior(h, kSource)) {
                pos = st.position(h);
                face = st.facing(h);
                break;
            }
    }
    const auto& ps = galaxy_->players();
    const auto& fs = galaxy_->rules().factions;
    uint32_t n = 0;
    // [port] the slot players; retail walks every player whose faction Is_Playable (a skirmish has no others [M]).
    for (int32_t s = 0; s < skirmish_slot_count(); ++s) {
        const int32_t p = skirmish_slot_player(s);
        if (p < 0 || static_cast<size_t>(p) >= ps.size() || !vm_player_playable(p)) continue;
        const uint32_t f = ps[static_cast<size_t>(p)].faction;
        if (f >= fs.size()) continue;
        // ledger: consumes Faction.Standalone_Space_Maps_Special_Weapon_A
        // ledger: consumes Faction.Standalone_Space_Maps_Special_Weapon_B
        for (const char* tag : {"Standalone_Space_Maps_Special_Weapon_A", "Standalone_Space_Maps_Special_Weapon_B"}) {
            const std::string_view name = data::trim(fs[f].xml_text(tag));
            if (name.empty()) continue;
            const objects::TypeIndex t = types.resolve_name(name);
            if (t >= types.size() || types.get(t, objects::tags::Special_Weapon_Index) < 0) continue;
            objects::SpawnParams sp;
            sp.type = t;
            sp.owner = p;
            sp.position = pos;
            sp.facing = face;
            if (script_spawn_effect(mode, sp)) {
                ++n;
                bt_.used = true;
            }
        }
    }
    return n;
}

bool TacticalBattle::bt_attacker_entry(Vec3& pos, Vec3& facing) const {
    for (const MapMarker& m : bt_.markers)
        if (m.kind == kMkAttack) {
            pos = m.pos;
            facing = m.facing;
            return true;
        }
    return false;
}

bool TacticalBattle::bt_retreat_marker_facing(Vec3& facing) const {
    // 0x533220 (TRL2_A_RE_ANSWERS Q4.1 [H]): the first ATTACKER ENTRY POSITION marker, else the last marker the query examined.
    if (bt_.markers.empty()) return false;
    facing = bt_.markers.back().facing;
    for (const MapMarker& m : bt_.markers)
        if (m.kind == kMkAttack) {
            facing = m.facing;
            break;
        }
    return true;
}

void TacticalBattle::bt_pick_starbase() {
    // map1 t07 (REMAINING_GAPS §3.2 step 1, 0x407b60 [H]): the space starbase is the first DUMMY_STAR_BASE type (type order
    // [M: the list's order]) whose Base_Level equals the battle's starbase level (D +0x148) and that is affiliated with the
    // record defender's faction (0x3751a0); it is spawned for the defender. Any behaviour list counts (retail STARBASES.XML
    // names DUMMY_STAR_BASE under <Behavior>, not <SpaceBehavior>). No such type: the galactic starbase's own type
    // [port].
    if (!space_) return;
    static const objects::BehaviorTypeId kStarBase = objects::behavior_type_id("DUMMY_STAR_BASE");
    const int32_t def = req_.info.defender;
    if (kStarBase == objects::kNoBehavior || def < 0 || static_cast<size_t>(def) >= galaxy_->players().size()) return;
    const uint32_t f = galaxy_->players()[static_cast<size_t>(def)].faction;
    if (f >= galaxy_->rules().factions.size()) return;
    const std::string& faction = galaxy_->rules().factions[f].name;
    const objects::GameObjectTypes& types = catalog_->types();
    for (Participant& p : parts_) {
        if (!p.starbase || p.reserve) continue;
        for (uint32_t t = 0; t < types.size(); ++t) {
            const auto ti = static_cast<objects::TypeIndex>(t);
            if (!types.has_behavior(ti, objects::BehaviorSet::Union, kStarBase) || types.get(ti, objects::tags::Base_Level) != req_.base_level) continue;
            bool aff = false;
            for (const std::string_view a : types.get(ti, objects::tags::Affiliation)) aff = aff || iequal_trim(a, faction);
            if (!aff) continue;
            if (p.type != t) {
                p.type = t;
                const auto& gt = galaxy_->rules().types;
                p.power = t < gt.size() ? gt[t].ai_combat_power : 0.0f;  // side power from the spawned type
                if (std::find(tables_state_.types_used.begin(), tables_state_.types_used.end(), t) == tables_state_.types_used.end()) tables_state_.types_used.push_back(t);
            }
            map_state_.map_stats.starbase_picked = true;
            break;
        }
        break;
    }
}

void TacticalBattle::bt_space_escorts(uint8_t side) {
    // map1 t07 (REMAINING_GAPS §3.2 steps 6 / 7 [H]): in space, every start unit's Space_Escort_Unit_Types (list order, a
    // name listed twice spawns twice) is spawned for the unit's owner and appended to the side's start list (flag +0x3a6 = 1),
    // so the formation placement places the escorts after the listed units. [port] One built participant per escort entry.
    if (!space_) return;
    const objects::GameObjectTypes& types = catalog_->types();
    const size_t n0 = parts_.size();
    for (size_t i = 0; i < n0; ++i) {
        const Participant& u = parts_[i];
        if (u.reserve || u.starbase || u.structure || u.built || u.side != side || u.type >= types.size()) continue;
        const std::vector<objects::TypeIndex> esc = types.get_type_refs(static_cast<objects::TypeIndex>(u.type), objects::tags::Space_Escort_Unit_Types);
        for (const objects::TypeIndex x : esc) {
            if (x == objects::kNone || x >= types.size() || static_cast<uint32_t>(x) >= rules_->types.size()) continue;
            Participant e;
            e.galactic_id = objects::kNoObjectId;
            e.owner = parts_[i].owner;
            e.type = static_cast<uint32_t>(x);
            e.side = side;
            e.built = true;
            e.escort = true;
            const auto& gt = galaxy_->rules().types;
            e.power = e.type < gt.size() ? gt[e.type].ai_combat_power : 0.0f;
            parts_.push_back(std::move(e));
            ++map_state_.map_stats.escorts;
            bt_.used = true;
        }
    }
}

// ---- post-load placement of the galactic forces (REMAINING_GAPS §3.2, 0x2a1eb0) -------------------------------------

void TacticalBattle::bt_place_forces(TacticalMode& mode, SimRng& rng, const ParallelFor& pf) {
    const objects::GameObjectTypes& types = catalog_->types();
    const int32_t def = req_.info.defender, att = req_.info.attacker;
    auto flat = [this](Vec3 p) { return space_ ? Vec3{p.x, p.y, 0.0f} : p; };
    auto of_kind = [this](uint8_t k) {
        std::vector<size_t> out;
        for (size_t i = 0; i < bt_.markers.size(); ++i)
            if (bt_.markers[i].kind == k) out.push_back(i);
        return out;
    };
    auto take = [&](size_t i, Participant& p) {
        bt_.markers[i].used = true;
        p.spots.emplace_back(flat(bt_.markers[i].pos), bt_.markers[i].facing);
    };
    // 1. Starbase (space): one of the Space Station markers, synced int(0, n - 1) when n >= 2. The participant's
    //    type is the defender faction's DUMMY_STAR_BASE of the battle's starbase level (bt_pick_starbase, 0x407b60), spawned
    //    for the record defender; the local camera focus is that marker when the defender is local (start_camera_focus). The
    //    space-station super-weapon registration (0x35c520, Is_Special_Weapon_In_Space) is the deploy's l1_register [port:
    //    no shipped starbase has the flag].
    map_state_.start_looks.clear();
    if (float at[3]; map_state_.map.camera_look_at(at)) map_state_.set_start_look(-1, {at[0], at[1], at[2]});
    for (Participant& p : parts_) {
        if (!p.starbase || p.reserve) continue;
        const std::vector<size_t> st = of_kind(kMkStation);
        if (!st.empty()) {
            const size_t k = st.size() >= 2 ? static_cast<size_t>(rng.range_int(0, static_cast<int32_t>(st.size()) - 1)) : 0u;
            take(st[k], p);
            if (def >= 0) {  // spawned for the record defender, on the defender's side
                p.owner = def;
                p.side = 0;
            }
            map_state_.set_start_look(def, flat(bt_.markers[st[k]].pos));
            bt_.used = true;
        }
        break;
    }
    // Only land uses a formation fallback. An orbital without a marker stays on the campaign map.
    bool require_markers = space_;
    for (const MapMarker& m : bt_.markers)
        require_markers = require_markers || m.kind == kMkOrbital || m.kind == kMkInBase || m.kind == kMkOutBase || !m.specific.empty();
    // 2. Tactical_Additional_Structure_Type (+0x8d0): a temporary structure of that type for the defender when the planet has
    //    none yet (placed by step 4; the galactic temporary is killed after the placement: no galactic counterpart).
    const size_t n0 = parts_.size();
    for (size_t i = 0; i < n0; ++i) {
        if (!parts_[i].structure || parts_[i].built) continue;
        const objects::TypeIndex x = types.resolve_name(ascii_trim(types.get(parts_[i].type, objects::tags::Tactical_Additional_Structure_Type)));
        if (x == objects::kNone || x >= types.size()) continue;
        bool have = false;
        for (const Participant& q : parts_) have = have || (q.structure && q.type == static_cast<uint32_t>(x));
        if (have) continue;
        Participant p;
        p.owner = def;
        p.type = static_cast<uint32_t>(x);
        p.side = 0;
        p.structure = true;
        p.built = true;
        parts_.push_back(p);
        bt_.used = true;
    }
    // 3. Place_Other_Type_At_Every_Specific_Marker_Position (+0x22f0): the other type at every unused specific marker that
    //    lists it, for the structure's owner (the spawned objects carry the structure's galactic id) [M: the land / space
    //    structure behaviour slot filter is not modelled].
    for (Participant& p : parts_) {
        if (!p.structure) continue;
        const objects::TypeIndex o = types.resolve_name(ascii_trim(types.get(p.type, objects::tags::Place_Other_Type_At_Every_Specific_Marker_Position)));
        if (o == objects::kNone || o >= types.size()) continue;
        p.other_type = static_cast<int32_t>(o);
        for (size_t i = 0; i < bt_.markers.size(); ++i) {
            const MapMarker& m = bt_.markers[i];
            if (!m.used && std::find(m.specific.begin(), m.specific.end(), o) != m.specific.end()) take(i, p);
        }
        p.unplaced = p.spots.empty();
        bt_.used = true;
    }
    // 4. Other structures, two passes. Pass 1 places each structure that remembers a marker (+0x3b0, the
    //    galactic memory GalacticSim::structure_slot of its galactic object) on that marker when it is an In_Base or
    //    Out_Base marker, in-base first (#70 t07 [H]: 0x2a1eb0 searches those two lists only, and reads no used flag there:
    //    two structures that remember one marker share it). A memory that matches nothing (another marker kind, or no
    //    marker with that id) takes the structure's group pick still in pass 1, ahead of the structures without a memory
    //    (#70 follow-up, 0x2a1eb0 LAB_1402a3d19 [H]: the search falls through to the group cursor): a specific marker
    //    listing the type, else the Base_Position group (Orbital / In_Base / Out_Base; In_Base falls over to out-base and
    //    vice versa). [M] no group marker -> left to pass 0 (retail: such a structure goes to its unplaced list, placed
    //    after both passes on the next in-base, else out-base marker with +0x3ac 0xff and no memory written; and retail
    //    gates even a matched memory on the group being valid). Pass 0 places the rest: the same group pick, else any
    //    free in-base then out-base marker; none left -> not spawned. Spawned for the record defender. On placement the
    //    structure remembers the slot (+0x3ac: [M] the marker's index among the markers of its kind) and the marker
    //    (+0x3b0: [M] the marker's .ted object id, which the loader keeps
    //    as the object's id) in the galactic memory. [M] the space special-weapon rule.
    auto slot_of = [this](size_t mi) {
        int32_t n = 0;
        for (size_t i = 0; i < mi; ++i) n += bt_.markers[i].kind == bt_.markers[mi].kind ? 1 : 0;
        return n;
    };
    auto place_structure = [&](Participant& p, size_t mi) {
        take(mi, p);
        if (def >= 0) {
            p.owner = def;
            p.side = 0;
        }
        bt_.used = true;
        if (!map_state_.slot_memory || !map_state_.slot_memory_write || p.built || p.galactic_id == objects::kNoObjectId) return;
        map_state_.slot_memory->set_structure_slot(p.galactic_id, slot_of(mi), bt_.markers[mi].map_id);
    };
    auto first_free = [&](uint8_t k) -> int64_t {
        for (size_t i = 0; i < bt_.markers.size(); ++i)
            if (!bt_.markers[i].used && bt_.markers[i].kind == k) return static_cast<int64_t>(i);
        return -1;
    };
    // a specific marker listing the type, else the Base_Position group (with the in-base / out-base fall-over); -1 none
    auto group_pick = [&](const Participant& p) -> int64_t {
        for (size_t i = 0; i < bt_.markers.size(); ++i) {
            const MapMarker& m = bt_.markers[i];
            if (!m.used && std::find(m.specific.begin(), m.specific.end(), static_cast<objects::TypeIndex>(p.type)) != m.specific.end())
                return static_cast<int64_t>(i);
        }
        const std::string_view bp = ascii_trim(types.get(p.type, objects::tags::Base_Position));
        if (iequal_trim(bp, "Orbital")) {
            if (!space_) return first_free(kMkOrbital);
            // #1777: retail walks the orbital markers newest first (Bakura and Eriadu).
            for (size_t i = bt_.markers.size(); i > 0; --i)
                if (!bt_.markers[i - 1].used && bt_.markers[i - 1].kind == kMkOrbital) return static_cast<int64_t>(i - 1);
            return -1;
        }
        if (iequal_trim(bp, "In_Base")) return first_free(kMkInBase) >= 0 ? first_free(kMkInBase) : first_free(kMkOutBase);
        if (iequal_trim(bp, "Out_Base")) return first_free(kMkOutBase) >= 0 ? first_free(kMkOutBase) : first_free(kMkInBase);
        return -1;
    };
    std::vector<uint8_t> pass1(parts_.size(), 0);
    if (require_markers && map_state_.slot_memory)
        for (size_t pi = 0; pi < parts_.size(); ++pi) {
            Participant& p = parts_[pi];
            if (!p.structure || p.starbase || p.other_type >= 0 || p.built || p.galactic_id == objects::kNoObjectId) continue;
            const galactic::GalacticSim::StructureSlot* mem = map_state_.slot_memory->structure_slot(p.galactic_id);
            if (!mem || mem->marker < 0) continue;
            // the in-base list first, then the out-base list (0x2a1eb0 order; it matters only when ids repeat); used or not
            int64_t hit = -1;
            for (const uint8_t k : {uint8_t{kMkInBase}, uint8_t{kMkOutBase}})
                for (size_t i = 0; i < bt_.markers.size() && hit < 0; ++i)
                    if (bt_.markers[i].kind == k && bt_.markers[i].map_id == mem->marker)
                        hit = static_cast<int64_t>(i);
            const bool matched = hit >= 0;
            if (!matched) hit = group_pick(p);  // #70 follow-up: the group cursor, still in pass 1
            if (hit < 0) continue;
            place_structure(p, static_cast<size_t>(hit));
            pass1[pi] = 1;
            if (matched) ++map_state_.map_stats.remembered_markers;
        }
    if (require_markers)
        for (size_t pi = 0; pi < parts_.size(); ++pi) {
            Participant& p = parts_[pi];
            if (!p.structure || p.starbase || p.other_type >= 0 || (pi < pass1.size() && pass1[pi] != 0)) continue;
            int64_t pick = group_pick(p);
            if (pick < 0) pick = first_free(kMkInBase) >= 0 ? first_free(kMkInBase) : first_free(kMkOutBase);
            if (pick < 0) {
                p.unplaced = true;
                continue;
            }
            place_structure(p, static_cast<size_t>(pick));
        }
    // Deploy: the starbase, then the structures (participant order), then the start forces.
    for (uint32_t i = 0; i < parts_.size(); ++i)
        if (parts_[i].starbase && !parts_[i].reserve) deploy(mode, i, rng);
    for (uint32_t i = 0; i < parts_.size(); ++i)
        if (parts_[i].structure && !parts_[i].reserve) {
            if (parts_[i].unplaced) parts_[i].deployed = true;  // not spawned: never deployed later either
            else deploy(mode, i, rng);
        }
    bt_ground_special_weapons(mode);  // step 4 pass 0's space special-weapon branch
    bt_standalone_space_weapons(mode);  // #725: the skirmish space map's faction weapons
    land_obstacles_sync(mode, pf);  // the starbase / structures stamp on attach, before the start forces are placed
    // 6 / 7. Facing slots and anchors: the first Defending Forces marker (position, facing); the attacker's entry marker =
    //    the farthest from the first non-attacker DUMMY_GROUND_STRUCTURE with a non-zero Reinforcement_Prevention_Radius
    //    [M: the 0x2a9ff0 filter], else the nearest to the first Defending Forces marker. Space: the attacker looks at the
    //    last Defending Forces marker. Formation placement 0x2a00b0: a land campaign defender walks the Defending Forces
    //    markers with the door layout (#709, bt_door_layout); [port] other sides = rows of 6 behind the anchor along the facing;
    //    Space_Escort_Unit_Types and the planet-specific upgrades (step 5) are not spawned.
    const bool skirmish_records = skirmish_land() || skirmish_map();
    // s78n t20 (SKIRMISH_SETUP §2.2 [H]): a land skirmish places its start forces at the spawn-point markers only. Before, a map
    // that also carries campaign markers (_MP_LAND_UTAPAU has a Defending Forces Position at (1671, 4620), next to the
    // Rebel spawn) moved side 0's anchor onto it: the Empire's start infantry stood beside the Rebel base, partly snapped
    // into a pocket between a structure footprint and a cliff that no path leaves.
    const MapMarker* markers[kMaxSides]{};
    const uint8_t spawn_marked = skirmish_records ? bt_skirmish_anchors(markers) : uint8_t{0};  // t50; skai: space skirmish map battles too
    const std::vector<size_t> dm = of_kind(kMkDefend), am = of_kind(kMkAttack);
    if (!dm.empty() && !(spawn_marked & 1u)) {
        deployment_.anchor[0] = flat(bt_.markers[dm.front()].pos);
        deployment_.facing[0] = bt_.markers[dm.front()].facing;
        // mode +0x288 record of the defender (TACTICAL_GAPS §4.2.2 item 1). a skirmish writes its
        // records from the spawn-point markers instead (bt_skirmish_anchors; TACTICAL_COMBAT §3.1.1 "other spawns").
        if (!skirmish_records) {
            deployment_.drop_facing[0] = deployment_.facing[0];
            map_state_.set_start_look(def, deployment_.anchor[0]);
        }
    }
    if (!am.empty() && !(spawn_marked & 2u)) {
        static const objects::BehaviorTypeId kDummy = objects::behavior_type_id("DUMMY_GROUND_STRUCTURE");
        const objects::ObjectStore& st = mode.primary();
        bool have_block = false;
        Vec3 block{};
        if (kDummy != objects::kNoBehavior)
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.active(h) || !st.has_behavior(h, kDummy) || st.owner(h) == att) continue;
                if (types.get(st.type(h), objects::tags::Reinforcement_Prevention_Radius) == 0.0f) continue;
                block = st.position(h);
                have_block = true;
                break;
            }
        size_t best = am.front();
        float best_d = 0.0f;
        for (size_t k = 0; k < am.size(); ++k) {
            const Vec3 p = bt_.markers[am[k]].pos;
            const Vec3 ref = have_block ? block : (dm.empty() ? p : bt_.markers[dm.front()].pos);
            const float dx = p.x - ref.x, dy = p.y - ref.y, d = dx * dx + dy * dy;
            if (k == 0 || (have_block ? d > best_d : d < best_d)) {
                best = am[k];
                best_d = d;
            }
        }
        deployment_.anchor[1] = flat(bt_.markers[best].pos);
        deployment_.facing[1] = bt_.markers[best].facing;
        // the attacker's +0x288 record is written only when its start list is non-empty (record +0x28).
        if (!skirmish_records &&
            std::any_of(parts_.begin(), parts_.end(), [](const Participant& q) { return q.side == 1 && !q.reserve && !q.third; })) {
            deployment_.drop_facing[1] = deployment_.facing[1];
            map_state_.set_start_look(att, deployment_.anchor[1]);
        }
        if (space_ && !dm.empty()) {
            const Vec3 to{bt_.markers[dm.back()].pos.x - deployment_.anchor[1].x, bt_.markers[dm.back()].pos.y - deployment_.anchor[1].y, 0.0f};
            const float len = dmath::sqrt(to.x * to.x + to.y * to.y);
            if (len > 0.0f) deployment_.facing[1] = Vec3{to.x / len, to.y / len, 0.0f};
        }
    }
    // [port] a side without its marker faces the other side's anchor.
    for (int s = 0; s < 2; ++s) {
        if (s == 0 ? !dm.empty() : !am.empty()) continue;
        if (spawn_marked & (1u << s)) continue;  // the marker's own facing
        const Vec3 d{deployment_.anchor[1 - s].x - deployment_.anchor[s].x, deployment_.anchor[1 - s].y - deployment_.anchor[s].y, 0.0f};
        const float len = dmath::sqrt(d.x * d.x + d.y * d.y);
        deployment_.facing[s] = len > 0.0f ? Vec3{d.x / len, d.y / len, 0.0f} : Vec3{s == 0 ? -1.0f : 1.0f, 0.0f, 0.0f};
    }
    const std::vector<size_t> no_marks;
    for (uint8_t side = 0; side < side_count(); ++side) {  // a skirmish map's slots 2.. are sides 2..
        // cu8l t03 (CU8K_T03_T08_T09_RE §1.1, §4 item 1; replaces cu8j's count-only second adopt): the campaign spawn
        // 0x2a00b0 (one call per side: the defender, then the attacker) registers, per galactic unit that spawned
        // something (group k, k := k + 1 wrapping at the side's marker count), each unit it creates whose own Ship_Class
        // is 0..6 (the unit made from the galactic object itself: not in the Super category) as itself (before the team
        // helper: placement skips it as a team member), then the first chunk's TEAM container when its first member's
        // Ship_Class is 0..6 (later chunks are neither registered nor placed). In space the fleet placement 0x4fbb10
        // runs at the end: the defender on the DEFENDING FORCES markers, the attacker on the ATTACKER ENTRY markers
        // (map order [M]).
        const bool placement = space_ && !cfg_.skirmish;
        const std::vector<size_t>& marks = side == 0 ? dm : side == 1 ? am : no_marks;
        std::vector<FleetEntry> reg;
        uint32_t group = 0;
        // #709: a land campaign's defender walks the Defending Forces markers (bt_door_layout). [port] Only with at least
        // one marker: a map without one keeps the rows of 6 behind its fallback anchor. The attacker's list is not read.
        const bool door_layout = !space_ && !skirmish_records && side == 0 && !dm.empty();
        size_t door_next = 0;
        bt_space_escorts(side);  // the start units' escorts join the side's start list (appended)
        for (uint32_t i = 0; i < parts_.size(); ++i)
            if (!parts_[i].reserve && !parts_[i].starbase && !parts_[i].structure && (!parts_[i].built || parts_[i].escort) &&
                parts_[i].side == side) {
                const size_t u0 = units_.size(), c0 = teams_.containers.size();
                // skai t21 (retail Geonosis trace, frame 1 [H, trace]): a space skirmish places its start squadrons the same
                // way - both Empire TIE squadrons in rings around their spawn marker (one at the marker, 8 at r ~40, the rest
                // at r ~80), the Rebel X-Wings likewise (r ~71 / ~143) - not in the campaign rows of 6 behind the anchor.
                // [port] the space side keys on the marker being found (stats_.skirmish_marked): bt_skirmish_anchors reports
                // land sides only, since its bit also picks the marker facing and the deploy-record fallback.
                const bool marker_rings = skirmish_land() ? (spawn_marked & (1u << side)) != 0
                                                          : space_ && skirmish_map() && stats_.skirmish_marked[side];
                if (marker_rings && parts_[i].spots.empty()) {
                    // skai t07 (SKAI_T06_LAND_RUNS 2 [H, trace]): every start company stands on its slot's spawn marker (retail
                    // Utapau frame 0: the four STORMTROOPER_TEAMs within 12 of marker 93302, all 36 squads within 41), not in rows
                    // behind it. [port] The members take the free placement ring search around the marker that a script company
                    // spawn uses (script_member_spots: each member avoids every live object, the earlier companies included),
                    // facing the marker's way.
                    const MapMarker* marker = space_ ? markers[side] : nullptr;
                    const Vec3 anchor = marker ? marker->pos : deployment_.anchor[side];
                    const Vec3 facing = marker ? marker->facing : deployment_.facing[side];
                    const auto& terrain = map_state_.map.terrain;
                    const Vec3 at{anchor.x, anchor.y, terrain.present ? terrain.sample_height(anchor.x, anchor.y) : 0.0f};
                    const float yaw = dmath::atan2(facing.y, facing.x) * (180.0f / dmath::kPiF);
                    std::vector<Vec3> spots;
                    script_member_spots(mode, spawn_types(parts_[i]), at, yaw, spots, nullptr, marker);
                    for (const Vec3& sp : spots) parts_[i].spots.emplace_back(sp, facing);
                }
                if (door_layout && parts_[i].spots.empty()) bt_door_layout(mode, i, dm, door_next);  // #709
                deploy(mode, i, rng);
                if (!placement || units_.size() <= u0) continue;
                const uint32_t g = group;
                group = marks.empty() || group + 1 < marks.size() ? group + 1 : 0u;
                const bool team = !rules_->type(parts_[i].type).members.empty();
                for (size_t k = u0; k < units_.size(); ++k) {
                    const uint32_t t = units_[k].type;
                    if (t >= types.size()) continue;
                    const int32_t sc = types.get(t, objects::tags::Ship_Class);
                    if (sc < 0 || sc > 6) continue;
                    if (!team && (types.get(t, objects::tags::CategoryMask) & 0x40u) != 0) continue;  // CategoryMask Super [M]
                    FleetEntry e;
                    e.unit = static_cast<uint32_t>(k);
                    e.group = g;
                    reg.push_back(e);
                }
                if (teams_.containers.size() > c0 && units_[u0].container == c0 && units_[u0].type < types.size()) {
                    const int32_t sc = types.get(units_[u0].type, objects::tags::Ship_Class);  // the head of the member list
                    if (sc >= 0 && sc <= 6) {
                        FleetEntry e;
                        e.container = static_cast<uint32_t>(c0);
                        e.group = g;
                        reg.push_back(e);
                    }
                }
            }
        if (!placement) continue;
        bt_fleet_placement(mode, rng, reg, marks);
        // §1.9: the attacker's call (arrival flag 1 in space), with In_Game_Cinematics and 0x140b27d5e: the vf82 pass.
        // [port] 0x140b27d5e (the story link's arrival option, P9 != 0) is taken as on in every battle: the Kashyyyk run
        // (no linked battle) held it, so its start value is 1 [M], and the one link that clears it (P9 = 0: the
        // _EXEC_DEMO campaign) cannot be told from that start value by the port's LinkedPresentation.
        if (side == 1 && l1_.cinematics_enabled()) bt_fleet_arrival(mode, rng, reg);
    }
}

// #709 (0x2a1eb0 / 0x2a00b0 [H], decompile 462824-464033, 465855-465962): the land start placement of one start-list entry.
// The entry takes the next marker of the Defending Forces list (its position and yaw), and the anchor once the list
// runs out. The carrier (the entry's own object) takes the free-placement ring search 0x2a9670 at that point (radius
// 2500, marker yaw - 45). Its contents then each search from the door: the carrier's position + Exit_Door_Distance
// along marker yaw + Exit_Door_Angle_Degrees, at the door angle - 45, every member placed before the next one searches.
// [port] a TEAM company is the carrier: the container has no object of its own, so it stands on the marker point and
// only its members search (from the door). Everything faces the marker's way.
void TacticalBattle::bt_door_layout(const TacticalMode& mode, uint32_t pi, std::span<const size_t> markers, size_t& next) {
    Participant& P = parts_[pi];
    const objects::GameObjectTypes& types = catalog_->types();
    Vec3 at = deployment_.anchor[P.side], face = deployment_.facing[P.side];
    if (next < markers.size()) {
        at = bt_.markers[markers[next]].pos;
        face = bt_.markers[markers[next]].facing;
        ++next;
    }
    at.z = map_state_.map.terrain.present ? map_state_.map.terrain.sample_height(at.x, at.y) : 0.0f;
    const float yaw = dmath::atan2(face.y, face.x) * (180.0f / dmath::kPiF);
    const std::vector<uint32_t> members = spawn_types(P);
    std::vector<Vec3> spots;
    if (rules_->type(P.type).members.empty()) {
        script_member_spots(mode, members, at, yaw, spots);  // the carrier itself (no contents at a battle start)
    } else {
        float door_deg = yaw, dist = 0.0f;
        if (P.type < types.size()) {
            door_deg += types.get(P.type, objects::tags::Exit_Door_Angle_Degrees);  // ledger: consumes GameObjectType.Exit_Door_Angle_Degrees
            dist = types.get(P.type, objects::tags::Exit_Door_Distance);  // ledger: consumes GameObjectType.Exit_Door_Distance
        }
        // [M] the angle turns the marker's facing (the port's facing frame, as the ring-search yaw above).
        float sn = 0.0f, cs = 1.0f;
        dmath::sincos((door_deg - yaw) * (dmath::kPiF / 180.0f), sn, cs);
        const Vec3 dir{face.x * cs - face.y * sn, face.x * sn + face.y * cs, 0.0f};
        Vec3 door{at.x + dir.x * dist, at.y + dir.y * dist, at.z};
        if (map_state_.map.terrain.present) door.z = map_state_.map.terrain.sample_height(door.x, door.y);
        script_member_spots(mode, members, door, door_deg, spots);
    }
    for (const Vec3& sp : spots) P.spots.emplace_back(sp, face);
}

}  // namespace alamo::sim
