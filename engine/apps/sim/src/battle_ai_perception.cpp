#include "battle_ai_impl.hpp"

#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
#include <algorithm>
#include <map>
#include <ranges>
#include <utility>
#include <vector>

#include "alamo/galactic/campaign.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/game_modes.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/tactical/movement/land_path.hpp"    // line_passable (attack position terrain check)

namespace alamo::sim {

using battle_ai_detail::combat_hard_points;
using battle_ai_detail::kBuildObjects;
using battle_ai_detail::kUnitAi;

namespace {
constexpr objects::BehaviorTypeId kTeam = 0x16, kHideWhenFogged = 0x19, kIndigenous = 0x20, kLobbing = 0x37,
                                  kCashPoint = 0x3C, kCapturePoint = 0x3D, kDamageTracking = 0x3E;
// Free-store admission behaviours (A1_READINGS §6; behaviours.cpp numbering = the original's)
constexpr objects::BehaviorTypeId kTacticalSuperWeapon = 0x2C, kSpecialWeapon = 0x2F, kDummyGroundBase = 0x5B,
                                  kDummyStarBaseBeh = 0x5C, kDummyGroundStructureBeh = 0x5F, kDummyOrbitalStructure = 0x60;
}  // namespace

// ---- perception snapshot ------------------------------------------------------------------------------------------

void BattleAi::ensure_type_facts() {
    const objects::GameObjectTypes& types = mode_->types();
    if (type_facts_.size() == types.size() + 1) return;
    type_facts_.assign(types.size() + 1, TypeFacts{});
    for (size_t t = 0; t <= types.size(); ++t) {
        const auto ti = static_cast<objects::TypeIndex>(t);  // == types.size(): the out-of-range entry (field defaults)
        TypeFacts& f = type_facts_[t];
        f.has_land_evaluator = types.get(ti, objects::tags::Has_Land_Evaluator);
        f.has_space_evaluator = types.get(ti, objects::tags::Has_Space_Evaluator);
        f.last_state_visible_under_fow = types.get(ti, objects::tags::Last_State_Visible_Under_FOW);
        f.initial_state_visible_under_fow = types.get(ti, objects::tags::Initial_State_Visible_Under_FOW);
        f.create_team = types.get(ti, objects::tags::Create_Team);
        f.is_dummy = types.get(ti, objects::tags::Is_Dummy);
        f.builder = !types.get(ti, b_->buildable_list_tag()).empty();
        f.stay_in_transport = types.get(ti, objects::tags::Stay_In_Transport_During_Ground_Battle);
        f.valid_target = types.get(ti, objects::tags::Collidable_By_Projectile_Living) && types.get(ti, objects::tags::Is_Valid_Target);
        f.base_level = types.get(ti, objects::tags::Base_Level);
        f.additional_population_capacity = types.get(ti, objects::tags::Additional_Population_Capacity);
        f.reinforcement_enabling_radius = types.get(ti, objects::tags::Reinforcement_Enabling_Radius);
        f.reinforcement_prevention_radius = types.get(ti, objects::tags::Reinforcement_Prevention_Radius);
        // ledger: consumes GameObjectType.Harass_Enemy_Exclusion_Range (#687; [port] no HARASS service, exclusion.hpp)
        f.harass_exclusion_range = types.get(ti, objects::tags::Harass_Enemy_Exclusion_Range);
        // ledger: consumes GameObjectType.Avoid_Enemy_Exclusion_Range (#687; [port] no AVOID_DANGER service, exclusion.hpp)
        f.avoid_exclusion_range = types.get(ti, objects::tags::Avoid_Enemy_Exclusion_Range);
        if (t == types.size()) break;  // the behaviour bits and member flags have no out-of-range form
        f.influences_capture = types.get(ti, objects::tags::Influences_Capture_Point);
        const auto has = [&](objects::BehaviorTypeId b) { return types.has_behavior(ti, objects::BehaviorSet::Union, b); };
        f.squadron_member = types.squadron_member(ti);
        f.company_member = types.company_member(ti);
        f.indigenous = has(kIndigenous);
        f.dummy_ground_structure = has(kDummyGroundStructureBeh);
        f.dummy_ground_base = has(kDummyGroundBase);
        f.dummy_orbital_structure = has(kDummyOrbitalStructure);
        f.dummy_star_base = has(kDummyStarBaseBeh);
    }
}

// #1841: on every fill, since a script's Make_Ally / Make_Enemy changes the battle's table: retail's perception (0x656400 ->
// 0x2823e0 [H]) and Lua read the players' own. The AI scripts' world follows the changes.
void BattleAi::fill_relations(at::PerceptionWorld& w) {
    const size_t n = host_->players();
    const bool first = w.relation.size() != n * n;
    if (first) w.relation.assign(n * n, 0);
    for (size_t a = 0; a < n; ++a)
        for (size_t q = 0; q < n; ++q) {
            if (a == q) continue;
            const auto p = static_cast<int32_t>(a), other = static_cast<int32_t>(q);
            const auto now = static_cast<uint8_t>(b_->bt_relation(p, other));
            uint8_t& known = w.relation[a * n + q];
            if (known == now) continue;
            known = now;
            if (!first)
                world_->player_world().set_relation(p, other, now == 0   ? lua::PlayerRelation::Ally
                                                              : now == 1 ? lua::PlayerRelation::Enemy
                                                                         : lua::PlayerRelation::Neutral);
        }
}

void BattleAi::fill(at::PerceptionWorld& w, std::vector<at::TacticalAiObject>& out) {
    ensure_type_facts();  // before the parallel build below reads it
    const objects::ObjectStore& st = mode_->primary();
    const objects::GameObjectTypes& types = mode_->types();
    const galactic::GalacticSim& g = *b_->galaxy();
    const tc::CombatSystem& c = *b_->combat_system();
    const uint32_t players = host_->players();
    if (w.types.empty()) {
        // Static parts (types indexed by objects::TypeIndex, players, relations, map, hard points).
        w.mode = b_->is_space() ? at::TacticalMode::Space : at::TacticalMode::Land;
        w.campaign = !b_->config().skirmish;  // as TacticalAiConfig::campaign above
        const tactical::Aabb& bb = mode_->bounds();
        w.map = {bb.min.x, bb.min.y, bb.max.x, bb.max.y};
        // S10 land outcome: the campaign start markers behind IsFriendly / IsEnemyStartLocation (AI_TACTICAL_PERCEPTION
        // §3: Defending Forces / Attacker Entry Position by the "is defender" side). Before, the list stayed empty, every
        // start-location leaf failed and with it Land_Area_Needs_Scouting: the AI never scouted for fogged enemies.
        w.markers.clear();
        if (w.campaign) {
            for (const auto& [defend, pos] : b_->bt_start_markers()) {
                at::StartMarker m;
                m.kind = defend ? at::StartMarker::Kind::DefendingForces : at::StartMarker::Kind::AttackerEntry;
                m.position = {pos.x, pos.y, pos.z};
                w.markers.push_back(m);
            }
        } else {
            // t48: skirmish reads Player_%d_Position_Marker of Self. [port] the port's skirmish deploys both sides at the battle
            // anchors, not at those markers, so each side's start position is its anchor (defender 0, attacker 1).
            // every side of a skirmish map with more than two slots (side k >= 2 = slot k).
            for (uint8_t side = 0; side < b_->side_count(); ++side) {
                at::StartMarker m;
                m.kind = at::StartMarker::Kind::PlayerPosition;
                m.player_id = b_->side_player(side);
                m.position = {b_->side_anchor(side).x, b_->side_anchor(side).y, b_->side_anchor(side).z};
                w.markers.push_back(m);
            }
        }
        // a type without a converted CategoryMask field resolves its names with the types' data-loaded
        // GameObjectCategoryType converter (mod categories), as the tactical AI's perception does.
        const auto mask = at::category_mask_from(types.enums());
        // battle host: type flag +0x29 = listed in some type's Squadron_Units (0x377500), sorted for lookup.
        std::vector<uint32_t> squadron_members;
        for (size_t t = 0; t < types.size(); ++t)
            for (const std::string_view n : types.get(static_cast<objects::TypeIndex>(t), objects::tags::Squadron_Units))
                if (const objects::TypeIndex m = types.resolve_name(n); m != objects::kNone && m < types.size())
                    squadron_members.push_back(static_cast<uint32_t>(m));
        std::sort(squadron_members.begin(), squadron_members.end());
        squadron_members.erase(std::unique(squadron_members.begin(), squadron_members.end()), squadron_members.end());
        w.types.resize(types.size());
        for (size_t t = 0; t < types.size(); ++t) {
            const auto ti = static_cast<objects::TypeIndex>(t);
            at::PerceptionType& pt = w.types[t];
            pt.name = t < types.raw().types().name.size() ? std::string(types.name(ti)) : std::string();
            pt.category = types.get(ti, objects::tags::CategoryMask);
            if (pt.category == 0)
                for (const std::string_view n : types.get_list(ti, objects::tags::CategoryMask)) pt.category |= mask(n);
            pt.combat_power = types.get(ti, objects::tags::AI_Combat_Power);
            // A1_READINGS §29 [H]: in a tactical mode 0x370e60 scales a company / squadron type whose first member has
            // Create_Team by clamp(Max_Squad_Size / member count, 0, 1) (the load-time power is the members' sum).
            {
                auto trimmed = [](std::string_view v) {
                    while (!v.empty() && (v.front() == ' ' || v.front() == '	')) v.remove_prefix(1);
                    while (!v.empty() && (v.back() == ' ' || v.back() == '	')) v.remove_suffix(1);
                    return v;
                };
                std::span<const std::string_view> list = types.get(ti, objects::tags::Company_Units);
                if (list.empty()) list = types.get(ti, objects::tags::Squadron_Units);
                const objects::TypeIndex first = list.empty() ? objects::kNone : types.resolve_name(trimmed(list.front()));
                if (first != objects::kNone && first < types.size() && types.get(first, objects::tags::Create_Team)) {
                    float r = static_cast<float>(types.get(ti, objects::tags::Max_Squad_Size)) / static_cast<float>(list.size());
                    r = r < 0.0f ? 0.0f : (r > 1.0f ? 1.0f : r);
                    pt.combat_power = pt.combat_power * r;
                }
            }
            pt.is_hero = types.get(ti, objects::tags::Is_Named_Hero);
            pt.bombing_run_prevention_radius = types.get(ti, objects::tags::Bombing_Run_Prevention_Radius);  // float field
            pt.community_property = types.get(ti, objects::tags::Is_Community_Property);
            // --- A2 tactical: PotentialPlan inputs (tactical_pp.hpp) ---
            pt.tech_level = types.get(ti, objects::tags::Tech_Level);
            pt.population = type_population(static_cast<int32_t>(t));
            pt.build_cost = static_cast<float>(types.get(ti, objects::tags::Build_Cost_Credits));  // int field
            pt.build_time_seconds = types.get(ti, objects::tags::Build_Time_Seconds);  // int field +0x890 (AllowedTime base)
            for (const std::string_view f : types.get(ti, objects::tags::Affiliation)) pt.affiliation.emplace_back(f);
            // flags +0x67 Create_Team / +0x29 squadron member / +0x21 Cinematic_Object_Only, behaviours 0x5C DUMMY_STAR_BASE /
            // 0x5B DUMMY_GROUND_BASE (AI_GALACTIC_3 §6 table) [battle host: replaces the Is_Dummy stand-in]
            static const objects::BehaviorTypeId kStarBase = objects::behavior_type_id("DUMMY_STAR_BASE");
            static const objects::BehaviorTypeId kGroundBase = objects::behavior_type_id("DUMMY_GROUND_BASE");
            pt.pp_excluded = types.get(ti, objects::tags::Create_Team) || types.get(ti, objects::tags::Cinematic_Object_Only) ||
                             std::binary_search(squadron_members.begin(), squadron_members.end(), static_cast<uint32_t>(t)) ||
                             (kStarBase != objects::kNoBehavior && types.has_behavior(ti, objects::BehaviorSet::Union, kStarBase)) ||
                             (kGroundBase != objects::kNoBehavior && types.has_behavior(ti, objects::BehaviorSet::Union, kGroundBase));
            static const objects::BehaviorTypeId kUc = objects::behavior_type_id("TACTICAL_UNDER_CONSTRUCTION");
            pt.under_construction = kUc != objects::kNoBehavior && types.has_behavior(ti, objects::BehaviorSet::Union, kUc);
            if (pt.under_construction) {  // the finished type, for TacticalBuiltStructureCount
                const objects::TypeIndex ft = types.resolve_name(types.get(ti, objects::tags::Tactical_Buildable_Constructed));
                if (ft != objects::kNone && ft < types.size()) pt.constructed_type = static_cast<int32_t>(ft);
            }
            // The base price 0x3743f0 (TacticalBattle::tactical_price: skirmish _Multiplayer; else _Campaign, _Multiplayer
            // below 1; no planet factor) for pads and for production (#662: 0x727d30 prices through 0x496d80 in every mode
            // [H]). The pad Score / Commit price 0x3744e0 multiplies it by PerceptionPlayerInfo::pad_price_factor (b0147);
            // the escrow draw-down uses it as is. Only TacticalBuild of build plans reads it.
            pt.tactical_cost = static_cast<float>(b_->tactical_price(ti));
            pt.generic_hero = types.get(ti, objects::tags::Is_Generic_Hero);
            pt.special_weapon = types.get(ti, objects::tags::Is_Special_Weapon_In_Space) ||
                                types.has_behavior(ti, objects::BehaviorSet::Union, kLobbing);
            pt.has_ai_script = !types.get(ti, objects::tags::Lua_Script).empty();
            // --- end A2 tactical ---
        }
        w.players.resize(players);
        for (uint32_t a = 0; a < players; ++a) {
            at::PerceptionPlayerInfo& pi = w.players[a];
            pi.id = static_cast<int32_t>(a);
            if (a < g.players().size() && g.players()[a].faction < g.rules().factions.size()) {
                pi.faction = g.rules().factions[g.players()[a].faction].name;
                pi.neutral_faction = g.rules().factions[g.players()[a].faction].is_neutral;
                pi.is_human = g.players()[a].human;
            }
            pi.attacker = static_cast<int32_t>(a) == b_->request().info.attacker;
            // #243: the player's tech level (+0x84: galactic tech + the battle's upgrade bonus) for TechLevel and Timeline.
            pi.tech_level = static_cast<float>(b_->battle_tech_level(static_cast<int32_t>(a)));
            // skm2 t03 (AI_TACTICAL_PERCEPTION IsDifficulty 0x6e0620): the AI player's difficulty (AIPlayer +0x58); none for a
            // human or a player without a tactical AI here.
            static constexpr const char* kLevels[3] = {"Easy", "Normal", "Hard"};
            const int32_t d = pi.is_human ? -1 : world_->difficulty(static_cast<int32_t>(a));
            pi.ai_difficulty = d >= 0 && d <= 2 ? kLevels[d] : "";
        }
        // S9 hard points (AI_TACTICAL_PERCEPTION �sec. 4): kind, weapon range, health; power = the unit's AI_Combat_Power
        // shared by its weapon hard points [port M].
        const tc::CombatSystem* cs = &c;
        TacticalBattle* bt = b_;
        if (world_->ai_lane()) {  // the capture's copy
            w.hard_points = [this](int32_t id, std::vector<at::PerceptionHardPoint>& hps) {
                hps.clear();
                const auto& ix = view_.hp_index;
                const auto it = std::lower_bound(ix.begin(), ix.end(), id, [](const auto& e, int32_t v) { return e.first < v; });
                if (it == ix.end() || it->first != id) return;
                const auto first = view_.hps.begin() + static_cast<std::ptrdiff_t>(it->second.first);
                hps.assign(first, first + static_cast<std::ptrdiff_t>(it->second.second));
            };
        } else {
            w.hard_points = [this, cs, bt](int32_t id, std::vector<at::PerceptionHardPoint>& hps) {
                lane_live_read("hard_points");
                const TacticalBattle::Unit* u = bt->unit_by_id(id);
                combat_hard_points(*cs, id, u ? u->power : 0.0f, hps);
            };
        }
    }
    fill_relations(w);
    for (uint32_t a = 0; a < players && a < w.players.size(); ++a) {
        w.players[a].credits = a < g.players().size() ? g.credits(static_cast<int32_t>(a)) : 0.0f;
        w.players[a].pad_price_factor = b_->pad_price_factor(static_cast<int32_t>(a));  // b0147: the Score / Commit pad price
        w.players[a].pop_used = static_cast<int32_t>(population_used(static_cast<int32_t>(a)));
        const float cap = population_cap(static_cast<int32_t>(a));
        w.players[a].pop_cap = cap < 0.0f ? 0 : static_cast<int32_t>(cap);
        w.players[a].can_retreat = b_->ai_retreat_available(static_cast<int32_t>(a));  // cu8 t01
        // Int-final: IsBombingRunAvailable / IsOrbitalBombardmentAvailable from the battle's land strike managers.
        w.players[a].bombing_run_available = b_->bombing_run_available(static_cast<int32_t>(a));
        w.players[a].orbital_bombardment_available = b_->bombardment_available(static_cast<int32_t>(a));
        w.players[a].reinforcements.clear();
        for (const at::TacticalReinforcement& r : reinforcement_pool(static_cast<int32_t>(a))) w.players[a].reinforcements.push_back(r.type);
    }
    // A1_READINGS §26: TimeLastSeen's cell test - the base passability word (.ted 0x10A, not the effective word with
    // stamped objects) of cell ((int)((x + 10) / 20), (int)((y + 10) / 20)); off the grid counts as blocked. A map
    // without a passability chunk keeps base Clear (MOVEMENT §1.1).
    if (!b_->is_space() && !w.point_blocked) {
        const terrain::MapData* map = &b_->map();
        w.point_blocked = [map](float x, float y) {
            const float fx = (x + 10.0f) / 20.0f, fy = (y + 10.0f) / 20.0f;
            if (!(fx > -1.0f) || !(fy > -1.0f) || !(fx < 65536.0f) || !(fy < 65536.0f)) return true;
            const auto cx = static_cast<uint32_t>(static_cast<int32_t>(fx));
            const auto cy = static_cast<uint32_t>(static_cast<int32_t>(fy));
            if (cx >= map->terrain.width || cy >= map->terrain.height) return true;
            if (!map->passability_present) return false;
            return (map->passability_at(cx, cy) & (terrain::kPassSteep | terrain::kPassWater)) != 0u;
        };
    }
    if (!b_->is_space() && !w.point_explore_blocked) {  // Explore_Area's cell test (0x26)
        const terrain::MapData* map = &b_->map();
        w.point_explore_blocked = [map](float x, float y) {
            const float fx = (x + 10.0f) / 20.0f, fy = (y + 10.0f) / 20.0f;
            if (!(fx > -1.0f) || !(fy > -1.0f) || !(fx < 65536.0f) || !(fy < 65536.0f)) return true;
            const auto cx = static_cast<uint32_t>(static_cast<int32_t>(fx));
            const auto cy = static_cast<uint32_t>(static_cast<int32_t>(fy));
            if (cx >= map->terrain.width || cy >= map->terrain.height) return true;
            if (!map->passability_present) return false;
            return (map->passability_at(cx, cy) & (terrain::kPassSteep | terrain::kPassObstacle | terrain::kPassWater)) != 0u;
        };
    }
    // A1_READINGS §30.3: game type in {1..4} = skirmish / MP. [port] no MP; the port's skirmish battles are game type 3.
    // Set every fill (a load restores it too); the callbacks below are installed whenever missing, so a world read
    // from a save (which keeps only the callbacks its owner copies) gets them back at the next fill.
    w.skirmish_or_mp = b_->config().skirmish;
    // Game.IsLandControlGame (AI_GALACTIC_TOKENS 0x6e2060) = GameModeManager +0x20 == 4, a game-setup value written only
    // when a game starts, so it is fixed for the whole battle. skai t15 [H, measured]: 0 in a conquest land skirmish.
    // Retail run 20261116-171531 (Utapau, won by destroying the base) proposes Hold_Position at 10, then 5 (20 - 15, one
    // activation failure) and 20: 10 * Is_Initial_Skirmish_State_Established (1 with the base, 2 after tech 2), none of
    // it from 20 * IsLandControlGame (SKAI_T15_PLAN_RETEST "IsLandControlGame"). [port] the control-point win condition
    // stands for type 4. It gates Hold_Position, Secure_Victory_Control_Point and May_Lose_Land_Control_Game
    // (which, when 1, holds back the opening unit builds).
    w.land_control = b_->config().skirmish && b_->config().control_point_domination && !b_->is_space();
    w.interventions_enabled = b_->config().interventions_enabled;  // mcx8 t09 Game.InterventionsEnabled (game settings flags)
    if (!w.parent_rep_type) {
        // The parent-mode (galactic) object by id (0x28aa50), not found -> -1; its type [M: 0x3973b0 on the galactic
        // object; the port's galactic units / companies are their own representative type, no TRANSPORT carried type].
        const galactic::GalacticSim* gal = b_->galaxy();
        w.parent_rep_type = [gal](int32_t id) -> int32_t {
            if (!gal || id < 0) return -1;
            const objects::ObjectStore& gs = gal->store();
            const objects::ObjectHandle gh = gs.find(id);
            return gs.exists(gh) ? static_cast<int32_t>(gs.type(gh)) : -1;
        };
    }
    // A1_READINGS §30.4: IsValidBombingTarget's shield step = inside any player's active BASE_SHIELD (3-D), the L1
    // strike validity test. `inside_shield` (IsInside*Shield) stays unset: always 0 in shipped data.
    if (!b_->is_space() && !w.in_active_base_shield) {
        const TacticalBattle* sb = b_;
        if (world_->ai_lane()) {
            // ref5 t06 (TRU1_A_RE_ANSWERS A1): l1_base_shield_covers on the shields the capture found on (combat's
            // shield state); before, the lane counted every live BASE_SHIELD of the snapshot store.
            w.in_active_base_shield = [this](const at::Vec3f& p) {
                for (const LaneView::Shield& s : view_.shields) {
                    const float dx = p.x - s.x, dy = p.y - s.y, dz = p.z - s.z;
                    if (dx * dx + dy * dy + dz * dz < s.r2) return true;
                }
                return false;
            };
        } else {
            w.in_active_base_shield = [this, sb](const at::Vec3f& p) {
                lane_live_read("in_active_base_shield");
                return sb->l1_base_shield_covers({p.x, p.y, p.z});
            };
        }
    }
    // --- fog of war (owner: fog agent): the real fog with force = 1 (the AI target-selection form); the AI gate
    // (non-human players unfogged while AIUsesFogOfWar is False) is applied by the perception's own force-0
    // tests (threat-grid fog memory). fow_active = the battle's FOW-active flag. ---
    if (const tactical::fog::FogOfWar* fog = b_->fog()) {
        w.fow_active = fog->fow_active();
        if (!w.object_fogged && world_->ai_lane()) {  // sp3 slice 4f: the view's bits and grid copies (AI lane)
            w.object_fogged = [this](int32_t player, int32_t id) {
                const auto pk = std::find(view_.fog_players.begin(), view_.fog_players.end(), player);
                if (pk == view_.fog_players.end()) return false;
                const auto& v = view_.fog_hidden;
                const auto it = std::lower_bound(v.begin(), v.end(), id, [](const std::pair<objects::ObjectId, uint32_t>& a, int32_t x) { return a.first < x; });
                return it != v.end() && it->first == id && ((it->second >> static_cast<uint32_t>(pk - view_.fog_players.begin())) & 1u) != 0;
            };
            w.point_fogged = [this](int32_t player, float x, float y) { return view_point_fogged(player, x, y); };
        } else if (!w.object_fogged) {
            const TacticalBattle* fb = b_;
            w.object_fogged = [this, fb](int32_t player, int32_t id) {
                lane_live_read("object_fogged");
                return fb->fog_object_hidden(player, id, true);
            };
            w.point_fogged = [this, fb](int32_t player, float x, float y) {
                lane_live_read("point_fogged");
                return fb->fog_point_fogged(player, x, y, true);
            };
        }
    }
    // --- end fog ---
    // Team containers -> members (battle units, ascending id): (container, member) pairs, each container's in one run.
    std::vector<std::pair<objects::ObjectId, int32_t>> membership;
    for (const TacticalBattle::Unit& u : b_->units())
        if (u.alive && !u.retreated && u.container != 0xFFFFFFFFu) membership.emplace_back(b_->containers()[u.container].id, u.id);
    std::sort(membership.begin(), membership.end());
    const auto members_of = [&membership](objects::ObjectId container) {  // empty: not a container with live members
        return std::ranges::equal_range(membership, container, {}, &std::pair<objects::ObjectId, int32_t>::first) | std::views::values;
    };
    // t48: Variable_Self.BaseLevel in a land campaign battle: the conflict planet's ground structures, whoever asks. [inferred] the
    // spec's "without flag 4" = still alive in the galactic store (the flag's meaning is not recorded).
    w.conflict_ground_structures = 0;
    if (const auto pl = b_->request().info.planet; !b_->is_space() && static_cast<size_t>(pl) < g.planets().size())
        w.conflict_ground_structures = g.ground_structure_count(pl);
    // Objects of a live bombing run (the land mode's +0x38 bombing-run manager set, A1_READINGS §6.2 item 9), ascending.
    std::vector<objects::ObjectId> bombing_run_objects;
    for (const TacticalBattle::L1BombingRun& run : b_->bombing_runs())
        for (const TacticalBattle::L1Bomber& bm : run.bombers) bombing_run_objects.push_back(bm.id);
    std::sort(bombing_run_objects.begin(), bombing_run_objects.end());
    // skai: the structures standing on build pads, ascending (TacticalBuiltStructureCount): finished (PadState::built) and,
    // skai t12, under construction (PadState::uc). Retail counts a refinery from the build start: the Rebel AI buys its
    // first units and early upgrade (both gated by Num_Refineries > 0) at 2295, 386 frames after the Mineral Processor's
    // UC object appears (1909) and 364 before it is finished (2659) [H, trace: SKAI_T06_LAND_RUNS s7].
    std::vector<objects::ObjectId> pad_built;
    for (const TacticalBattle::PadState& ps : b_->pads()) {
        if (ps.built != objects::kNoObjectId) pad_built.push_back(ps.built);
        if (ps.uc != objects::kNoObjectId) pad_built.push_back(ps.uc);
    }
    std::sort(pad_built.begin(), pad_built.end());
    // the listed objects (store order) first; their entries are built on the job system (per-index outputs, every
    // read below is const); the UNIT_AI stamp draws then run serially in store order.
    std::vector<objects::ObjectHandle> listed;
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.active(h) || st.has_behavior(h, objects::beh::Particle)) continue;
        const TacticalBattle::Unit* u = b_->unit_by_id(st.id(h));
        if (u && (!u->alive || u->retreated)) continue;
        listed.push_back(h);
    }
    w.objects.clear();
    out.clear();
    w.objects.resize(listed.size());
    out.resize(listed.size());
    static const objects::BehaviorTypeId kDummyStarBase = objects::behavior_type_id("DUMMY_STAR_BASE");
    static const objects::BehaviorTypeId kDummyGroundStructure = objects::behavior_type_id("DUMMY_GROUND_STRUCTURE");
    const auto build = [&](size_t i) {
        const objects::ObjectHandle h = listed[i];
        const objects::ObjectId id = st.id(h);
        const auto type = static_cast<int32_t>(st.type(h));
        const auto ti = st.type(h);
        const TypeFacts& tf = type_facts(ti);
        const TacticalBattle::Unit* u = b_->unit_by_id(id);
        const auto team = members_of(id);
        at::PerceptionObject o;
        o.id = id;
        o.owner = st.owner(h);
        o.type = type;
        if (u && u->container != 0xFFFFFFFFu) o.rep_type = static_cast<int32_t>(st.type(b_->containers()[u->container].h));
        if (const objects::TypeIndex ct = st.carried_type(h); ct != objects::kNone) o.rep_type = static_cast<int32_t>(ct);  // §35.3
        o.has_unit_ai = st.has_behavior(h, kUnitAi) && c.has_unit(id);
        o.team_or_hide_when_fogged = st.has_behavior(h, kTeam) || st.has_behavior(h, kHideWhenFogged);
        o.mobile = u && u->movable;
        if (!u && st.has_behavior(h, kTeam))  // battle host: a TEAM container moves with its live members
            for (const int32_t m : team)
                if (const TacticalBattle::Unit* mu = b_->unit_by_id(m); mu && mu->movable) o.mobile = true;
        const Vec3 p = st.position(h), f = st.facing(h);
        o.position = {p.x, p.y, p.z};
        o.transform[0] = f.x;
        o.transform[4] = f.y;
        o.transform[3] = p.x;
        o.transform[7] = p.y;
        o.transform[11] = p.z;
        if (c.has_unit(id)) {
            const float mx = c.max_health(id);
            o.health = mx > 0.0f ? c.health(id) / mx : 1.0f;
            o.shield = c.shield_fraction(id);
            o.max_attack_range = u ? u->range : 0.0f;
        }
        if (o.mobile) o.speed = b_->movement_system()->speed_of(id) * 30.0f;  // [M] units per second
        o.combat_power = u ? u->power : (static_cast<size_t>(type) < w.types.size() ? w.types[static_cast<size_t>(type)].combat_power : 0.0f);
        // A1_READINGS §29 [H]: a TEAM container is in the threat grid (UNIT_AI from its own type) as one whole-object entry
        // of its company type (0x396380, team data +0x58), with that type's tactical power, the first member's attack range
        // and the mean of the members' hull fractions; the members (no UNIT_AI) have no entries.
        if (!u && st.has_behavior(h, kTeam))
            for (const TacticalBattle::Container& ct : b_->containers()) {
                if (ct.id != id || !ct.team) continue;
                if (ct.squad_type < w.types.size()) {
                    o.type = static_cast<int32_t>(ct.squad_type);
                    o.rep_type = type;  // 0x3973b0: Create_Team_Type, else the company type
                    o.combat_power = w.types[ct.squad_type].combat_power;
                }
                o.has_unit_ai = st.has_behavior(h, kUnitAi);
                if (!team.empty()) {
                    float hull = 0.0f;
                    for (const int32_t m : team)
                        hull += c.has_unit(m) && c.max_health(m) > 0.0f ? c.health(m) / c.max_health(m) : 1.0f;
                    o.health = hull / static_cast<float>(team.size());
                    if (const TacticalBattle::Unit* mu = b_->unit_by_id(team.front())) o.max_attack_range = mu->range;
                }
                break;
            }
        o.has_damage_tracking = b_->damage_tracking().tracks(id);
        o.is_build_pad = st.has_behavior(h, kBuildObjects);
        o.is_cash_point = st.has_behavior(h, kCashPoint);
        // Variable_Target.IsContestable (AI_TACTICAL_PERCEPTION §3, 0x731400 [M]): behaviour 0x3D (CAPTURE_POINT,
        // OBJECT_RUNTIME §4.3) and the type is affiliated (0x3751a0) with the faction of the special player 0x331cc0 (the
        // first player of an Is_Neutral faction) [port: = the first Is_Neutral faction, GameObjectTypes::default_faction()].
        if (st.has_behavior(h, kCapturePoint)) {
            const std::span<const uint32_t> fs = types.factions(ti);
            o.contestable = std::find(fs.begin(), fs.end(), types.default_faction()) != fs.end();
        }
        // t41: Variable_Self.BaseLevel in space (AI_TACTICAL_PERCEPTION, Player tokens). Unset, every station read as level 0, so a
        // defender holding one passed the "BaseLevel == 0" retreat test of the shipped Want_To_Retreat_From_Space.
        // [inferred] the level (0x397540) = the type's Base_Level: the battle does not lower it while the station lives.
        if (kDummyStarBase != objects::kNoBehavior && st.has_behavior(h, kDummyStarBase)) {
            o.dummy_star_base = true;
            o.starbase_level = tf.base_level;
        }
        // t48: Variable_Self.BaseLevel in land skirmish: the count of P's alive objects with this behaviour.
        o.dummy_ground_structure = kDummyGroundStructure != objects::kNoBehavior && st.has_behavior(h, kDummyGroundStructure);
        // #96 t06: Variable_Target.AdditionalPopulationCapacity = the type's Additional_Population_Capacity (the value the
        // population cap sums, AI_GALACTIC_3 §3.3). It was never filled (always 0), so Should_Hold_Position's
        // (AdditionalPopulationCapacity > UnitSpaceAvailable) never held and the land skirmish AI never proposed
        // Hold_Position; retail run 20261116-171531 proposes it on friendly reinforcement points from 5902 [M: the
        // token's name and the retail proposals on the points that carry the tag].
        o.additional_population_capacity = static_cast<float>(tf.additional_population_capacity);
        o.no_owner_list = (st.flags(h) & objects::kFlagNoAiOwnerList) != 0;  // skai t15 (SKAI_T15_TARGET_CHOICE Q5)
        // skai: TacticalBuiltStructureCount's free-store table of built structures (0x4d3630) [M]: the finished structures on
        // build pads (pre-built skirmish base included). Unset, Num_Refineries stayed 0 and the land skirmish AI never bought units.
        o.built_structure = std::binary_search(pad_built.begin(), pad_built.end(), id);
        o.transport_landing = st.has_behavior(h, objects::beh::TransportLanding);
        // obj +0x54 (A1_READINGS §30.3): the galactic counterpart's id, -1 none
        if (const objects::ObjectId pm = st.parent_mode_id(h); pm != objects::kNoObjectId) o.parent_object = pm;
        o.visible_to = ~0ull;
        // land: the first zone (list order) whose cell set holds the position's cell (A1_READINGS §4, ZoneLocator)
        if (!zones_.empty()) o.zone = zone_locator_.zone_at(p.x, p.y);
        at::TacticalAiObject a;
        a.handle = h;
        const objects::TypeIndex rep = o.rep_type >= 0 ? static_cast<objects::TypeIndex>(o.rep_type) : ti;
        a.target.id = id;
        a.target.rep_has_land_evaluator = type_facts(rep).has_land_evaluator;
        a.target.rep_has_space_evaluator = type_facts(rep).has_space_evaluator;
        a.target.own_has_space_evaluator = tf.has_space_evaluator;
        a.applies.has_locomotor = st.has_behavior(h, objects::beh::Locomotor);
        a.applies.has_build_objects = o.is_build_pad;
        a.applies.has_cash_point = o.is_cash_point;
        a.applies.reinforcement_enabling_radius = tf.reinforcement_enabling_radius;
        a.applies.last_state_visible_under_fow = tf.last_state_visible_under_fow;
        a.applies.initial_state_visible_under_fow = tf.initial_state_visible_under_fow;
        at::FreeStoreObjectInfo& fs = a.free_store;
        fs.is_transport = st.has_behavior(h, objects::beh::Transport);
        fs.type_create_team = tf.create_team;
        fs.type_is_dummy = tf.is_dummy;
        fs.type_stay_in_transport = tf.stay_in_transport;
        fs.has_indigenous_or_explosion = st.has_behavior(h, kIndigenous);
        fs.has_lobbing_superweapon = st.has_behavior(h, kLobbing);
        fs.has_locomotor = a.applies.has_locomotor && o.mobile;
        fs.is_starship_combatant = st.has_behavior(h, objects::beh::StarshipCombatant) || (u != nullptr && o.mobile);  // [port] battle units
        fs.is_team = st.has_behavior(h, kTeam);
        // Behaviour-in-type tests (0x370320) read the type's behaviour union [M: which set]; the rest are object tests.
        fs.type_category_bit_5f = tf.dummy_ground_structure;
        fs.type_bit_5b = tf.dummy_ground_base;
        // TEAM: the representative (container) type or any live member type has INDIGENOUS_UNIT
        if (fs.is_team) {
            fs.team_has_bit_20 = tf.indigenous;
            for (const int32_t m : team)
                if (const objects::ObjectHandle mh = st.find(static_cast<objects::ObjectId>(m)); mh && type_facts(st.type(mh)).indigenous)
                    fs.team_has_bit_20 = true;
        }
        // obj +0x2b0 / +0xf8 (contained or attached): inside a garrison, a hard point / attached child (store attach
        // parent), or a DEPLOY_TROOPERS member pinned to its carrier. [port] a team member's link to its TEAM container
        // (TacticalBattle::Unit::container, store container) is not read as "contained" here.
        fs.subobject_f8_nonempty = b_->garrison_holder_of(id) != objects::kNoObjectId || static_cast<bool>(st.attach_parent(h)) ||
                                   (u != nullptr && u->attached_to != objects::kNoObjectId);
        fs.in_mode_manager_set = !b_->is_space() && std::binary_search(bombing_run_objects.begin(), bombing_run_objects.end(), id);
        fs.dead_or_removing = (u != nullptr && !u->alive) || !st.alive(h);  // dead and dying (refix t01 clone) objects are skipped above: always false here
        fs.in_world = true;  // [M] obj +0x3c8: every listed battle object is in the world (retreated units are skipped above)
        fs.type_squadron_member = tf.squadron_member;
        fs.type_company_member = tf.company_member;
        fs.has_special_weapon = st.has_behavior(h, kSpecialWeapon);
        fs.type_dummy_orbital_structure = tf.dummy_orbital_structure;
        fs.type_dummy_star_base = tf.dummy_star_base;
        fs.has_tactical_super_weapon = st.has_behavior(h, kTacticalSuperWeapon);
        a.team_members.assign(team.begin(), team.end());
        a.moving = o.mobile && b_->movement_system()->has_goal_of(id);
        a.attack_target = c.has_unit(id) && c.current_target(id) != tc::kNoObject ? c.current_target(id) : -1;
        // A1 t06 [port]: a TEAM container has no movement / combat entry of its own (its orders go to the live members,
        // team_units), so its move and attack state is its members': moving while any member has a movement goal, the
        // attack target of the first member (ascending id) that has one. The original's TEAM object moves as one unit, so
        // its blocking move statuses run until the team arrives. Before, the container always read idle: every TF move of
        // an infantry squad (Land_Scout_Area's Attack_Move / Explore_Area, Destroy_Structure's Attack_Move) completed one
        // Planning service after the order, and the order-lock clearing handed the squad back to the free store at once.
        if (!u) {
            for (const int32_t m : team) {
                const auto mid = static_cast<objects::ObjectId>(m);
                const TacticalBattle::Unit* mu = b_->unit_by_id(mid);
                if (mu && mu->movable && b_->movement_system()->has_goal_of(mid)) a.moving = true;
                if (a.attack_target < 0 && c.has_unit(mid) && c.current_target(mid) != tc::kNoObject) a.attack_target = c.current_target(mid);
            }
        }
        // mcx6 t06 (legacy docs/re/LUA_API.md "Task force: Enable_Attack_Positioning", 0x4f6470): the formation attack target (0x41a2e0 =
        // CombatSystem::attack_goal) of the unit, of a TEAM container its first member's that has one (ascending id) [port:
        // the container has no combat entry]; the aimed point = the goal's hard point world position, else the target's
        // position; the 2-D extent of the target, of a TEAM container target its first live member's [port].
        {
            objects::ObjectId holder = c.has_unit(id) ? id : objects::kNoObjectId;
            if (holder == objects::kNoObjectId && !u)
                for (const int32_t m : team)
                    if (c.has_unit(m) && c.attack_goal(m) != tc::kNoObject) {
                        holder = m;
                        break;
                    }
            const tc::ObjectId goal = holder != objects::kNoObjectId ? c.attack_goal(holder) : tc::kNoObject;
            if (goal != tc::kNoObject) {
                a.formation_target = static_cast<int32_t>(goal);
                tactical::Vec3 hv{};
                const int32_t ghp = c.attack_goal_hardpoint(holder);
                if (ghp >= 0 && c.hardpoint_world(goal, ghp, hv)) {
                    a.formation_target_point = {hv.x, hv.y, hv.z};
                } else if (const objects::ObjectHandle gh = st.find(static_cast<objects::ObjectId>(goal)); st.exists(gh)) {
                    const Vec3 gp = st.position(gh);
                    a.formation_target_point = {gp.x, gp.y, gp.z};
                } else {
                    hv = c.position(goal);
                    a.formation_target_point = {hv.x, hv.y, hv.z};
                }
                tc::ObjectId ext = goal;
                if (!c.has_unit(goal))
                    if (const auto gm = members_of(static_cast<objects::ObjectId>(goal)); !gm.empty()) ext = gm.front();
                a.formation_target_extent = c.extent_2d(ext);
            }
        }
        a.damage_tracking = o.has_damage_tracking || st.has_behavior(h, kDamageTracking);
        // 0x5680b0 (A1_READINGS §33.2.1): TEAM container or both type flags; not garrisoned / a hidden landing
        // (+0x3a7); not dead (listed objects are alive); not in a transport [port: battles model no carried units, the
        // garrison holder stands in]; no hero clash (+0x3b4, kUnitHeroClash); SPECIAL_WEAPON only on a
        // DUMMY_STAR_BASE.
        a.hero_clash = c.has_unit(id) && (c.flags(id) & tc::kUnitHeroClash) != 0;
        a.pad_occupied = b_->pad_occupied(id);  // b0416 (Setup A test 11)
        a.valid_target = (fs.is_team || tf.valid_target) &&
                         b_->garrison_holder_of(id) == objects::kNoObjectId && !b_->landing_hidden(id) && !fs.dead_or_removing &&
                         !a.hero_clash && (!fs.has_special_weapon || o.dummy_star_base);
        w.objects[i] = std::move(o);
        out[i] = std::move(a);
    };
    host_->parallel_for()(static_cast<uint32_t>(listed.size()), 64, [&build](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) build(i);
    });
    // UnitAI data pack (A1_READINGS §14): two synced draws per UNIT_AI object, F + Get_Int(0, 300) - 300 then
    // F + Get_Int(0, 150) - 150. [port] drawn when fill() first lists the object (store order, after the battle tick
    // of its creation frame), not inside the object's construction.
    // the second draw (+0x34) is kept too (unit_ai_second_), for the attack-positioning step.
    std::vector<objects::ObjectId> stamped;
    stamped.reserve(listed.size());
    for (size_t i = 0; i < listed.size(); ++i) {
        if (!st.has_behavior(listed[i], kUnitAi)) continue;
        const objects::ObjectId id = w.objects[i].id;
        const auto it = unit_ai_stamps_.find(id);
        at::UnitAiStamps s;
        if (it != unit_ai_stamps_.end()) {
            s.reprojection_check = it->second;
            const auto sit = unit_ai_second_.find(id);
            s.second = sit != unit_ai_second_.end() ? sit->second : it->second;  // [port] a pre-mcx6 save kept only the first
        } else if (const auto ms = b_->take_unit_ai_stamps(id)) {
            // #414: already drawn at UNIT_AI vf7 Attach during bt_map_load
            s.reprojection_check = ms->reprojection_check;
            s.second = ms->second;
        } else {
            s = at::draw_unit_ai_stamps(host_->random().synced(), b_->frame());
        }
        unit_ai_stamps_.emplace(id, s.reprojection_check);
        unit_ai_second_.emplace(id, s.second);
        stamped.push_back(id);
        out[i].reprojection_stamp = s.reprojection_check;
        out[i].attack_position_stamp = s.second;
    }
    if (unit_ai_stamps_.size() != stamped.size() || unit_ai_second_.size() != stamped.size()) {  // some are no longer listed
        std::sort(stamped.begin(), stamped.end());
        const auto unlisted = [&](const auto& kv) { return !std::binary_search(stamped.begin(), stamped.end(), kv.first); };
        std::erase_if(unit_ai_stamps_, unlisted);
        std::erase_if(unit_ai_second_, unlisted);
    }
}

// mcx6 t06 (legacy docs/re/LUA_API.md attack position 0x4f5390, terrain check 0x4f48a0 [M]): the static line test 0x5a4c10 of the land
// passability grid for the unit's movement class (a TEAM container: its first live member's, ascending id); space and units
// without a movement entry: clear.
bool BattleAi::attack_position_line_clear(int32_t object_id, const at::Vec3f& a, const at::Vec3f& b) {
    if (b_->is_space()) return true;
    lane_live_read("attack_position_line_clear");
    auto mover = static_cast<objects::ObjectId>(object_id);
    if (!b_->movement_system()->has_unit(mover)) {
        mover = objects::kNoObjectId;
        for (const TacticalBattle::Unit& u : b_->units())
            if (u.alive && !u.retreated && u.container != 0xFFFFFFFFu && b_->containers()[u.container].id == object_id &&
                b_->movement_system()->has_unit(u.id)) {
                mover = u.id;
                break;
            }
        if (mover == objects::kNoObjectId) return true;
    }
    return mv::line_passable(b_->movement_system()->grid(), mv::V2{a.x, a.y}, mv::V2{b.x, b.y}, b_->movement_system()->mask_of(mover));
}

}  // namespace alamo::sim
#endif
