// --- battle host (BT pass): battle setup / transition rules of legacy docs/re/TACTICAL_GAPS.md §4 (BATTLE_TRANSITIONS §7 items
// 2, 6, 8, 9) and the build-pad combat units / TacticalBuild / TacticalSell of L1_S4_REMAINING §3.6 (tactical_battle.hpp
// "battle host (BT pass)" blocks). Serial code; synced draws: retreat attrition (one inline draw per eligible unit) and the
// hard-point draws of AbilitySystem::add_unit for pad objects.
#include "alamo/tactical/combat/combat_system.hpp"
#include "tactical_battle_host_internal.hpp"

namespace alamo::sim {

using namespace bo3split;

bool TacticalBattle::bt_is_super_weapon(uint32_t type) const {
    const objects::GameObjectTypes& types = catalog_->types();
    return type < types.size() && types.has_behavior(type, objects::BehaviorSet::Space, objects::beh::TacticalSuperWeapon);
}

// ---- force split (constructor) ----------------------------------------------------------------------------------

void TacticalBattle::bt_force_split() {
    if (space_) {
        // §4.6: bit 0x2c of the space bitset = TACTICAL_SUPER_WEAPON -> split rule 1: a super-weapon always starts.
        for (Participant& p : parts_)
            if (p.reserve && !p.starbase && !p.structure && bt_is_super_weapon(p.type)) p.reserve = false;
        return;
    }
    // §4.2 land split 0x2bc6a0: the defender's surface units all start (no cap); the attacker = lead unit or raid force.
    if (skirmish_map()) return;  // skai: a skirmish has no invasion: both slots' starting units start
    std::vector<uint32_t> att;  // attacker participants, request order (start list first, then reserve)
    for (uint32_t pass = 0; pass < 2; ++pass)
        for (uint32_t i = 0; i < parts_.size(); ++i) {
            const Participant& p = parts_[i];
            if (p.side == 1 && !p.starbase && !p.structure && p.reserve == (pass == 1)) att.push_back(i);
        }
    if (att.size() <= 1) return;
    const BattleCatalog::TransitionConstants& k = catalog_->transition_constants();
    // Raid test 0x432e20: required faction, every member free or limited, 1 <= limited <= max, heroes <= max.
    {
        bool raid = k.raid_limited_mask != 0 || k.raid_free_mask != 0;
        if (raid && !k.raid_required_faction.empty()) {
            const int32_t pl = req_.info.attacker;
            std::string faction;
            if (pl >= 0 && static_cast<size_t>(pl) < galaxy_->players().size()) {
                const uint32_t f = galaxy_->players()[static_cast<size_t>(pl)].faction;
                if (f < galaxy_->rules().factions.size()) faction = galaxy_->rules().factions[f].name;
            }
            raid = iequal_trim(faction, k.raid_required_faction);
        }
        int32_t limited = 0, heroes = 0;
        for (const uint32_t i : att) {
            if (!raid) break;
            const galactic::ConflictTypeInfo& ti = rules_->type(parts_[i].type);
            if (ti.hero) ++heroes;
            if ((ti.categories & k.raid_free_mask) != 0) continue;  // [M] free mask tested first
            if ((ti.categories & k.raid_limited_mask) != 0) ++limited;
            else raid = false;
        }
        raid = raid && limited >= 1 && limited <= k.raid_max_limited && heroes <= k.raid_max_heroes;
        if (raid) {
            bt_.raid = true;
            for (const uint32_t i : att) parts_[i].reserve = false;
            return;
        }
    }
    // Lead unit 0x29c0c0: (a) the first fleet lead (galactic UI record +0x32, #515; [port] the forced type of a linked
    // battle is the ConflictManager's split), (b) Preferred_Pathfinder_Types in order, non-heroes first, then heroes;
    // (c) first non-hero, else first hero.
    const auto& gtypes = galaxy_->rules().types;
    auto name_of = [&](uint32_t t) -> std::string_view { return t < gtypes.size() ? std::string_view(gtypes[t].name) : std::string_view(); };
    uint32_t lead = 0xFFFFFFFFu;
    for (const uint32_t i : att)
        if (galaxy_->pathfinder(parts_[i].galactic)) {
            lead = i;
            break;
        }
    for (const std::string& want : k.preferred_pathfinder_types) {
        if (lead != 0xFFFFFFFFu) break;
        for (int hero = 0; hero < 2 && lead == 0xFFFFFFFFu; ++hero)
            for (const uint32_t i : att)
                if (rules_->type(parts_[i].type).hero == (hero == 1) && iequal_trim(name_of(parts_[i].type), want)) {
                    lead = i;
                    break;
                }
        if (lead != 0xFFFFFFFFu) break;
    }
    for (int hero = 0; hero < 2 && lead == 0xFFFFFFFFu; ++hero)
        for (const uint32_t i : att)
            if (rules_->type(parts_[i].type).hero == (hero == 1)) {
                lead = i;
                break;
            }
    for (const uint32_t i : att) parts_[i].reserve = i != lead;
}

// ---- retreat attrition (§4.9) ------------------------------------------------------------------------------------

void TacticalBattle::bt_retreat_attrition(uint8_t side, SimRng& rng) {
    const BattleCatalog::TransitionConstants& k = catalog_->transition_constants();
    const int32_t player = side_player(side);
    float p = space_ ? k.space_retreat_attrition : k.land_retreat_attrition;
    if (!space_) {
        // + Blockade_Run_Attrition_Factor when a fleet of another player orbits the planet with a non-transport member
        // [M: SpaceUnit / Squadron members], unless a retreating unit's type has Prevents_Blockade_Run_Attrition.
        bool blockade = false;
        for (int32_t o = 0; o < static_cast<int32_t>(galaxy_->players().size()) && !blockade; ++o) {
            if (o == player) continue;
            for (const uint32_t fi : galaxy_->fleets_at(req_.info.planet, o)) {
                const galactic::FleetState& f = galaxy_->fleets()[fi];
                for (const objects::ObjectHandle m : f.contents) {
                    const auto t = galaxy_->store().alive(m) ? static_cast<uint32_t>(galaxy_->store().type(m)) : galactic::kNoIndex;
                    if (t < galaxy_->rules().types.size() && (galaxy_->rules().types[t].kind == galactic::UnitKind::SpaceUnit ||
                                                              galaxy_->rules().types[t].kind == galactic::UnitKind::Squadron))
                        blockade = true;
                }
            }
        }
        if (blockade)
            for (const Unit& u : units_)
                if (retreat_side_unit(u, side) && u.alive && !u.retreated && catalog_->types().get(u.type, objects::tags::Prevents_Blockade_Run_Attrition))
                    blockade = false;
        if (blockade) p = std::min(1.0f, p + k.blockade_run_attrition);
    }
    const float r = 0.0f;  // [M] the retreating player's tactical list +0x160 (attrition reduction): no port source -> 0
    bt_.attrition_ids.clear();
    // Retreating units walked last to first; not a team container (containers are not units here), not a named hero,
    // with a galactic counterpart: one inline synced draw each, also at p = 0.
    for (size_t i = units_.size(); i-- > 0;) {
        const Unit& u = units_[i];
        if (!retreat_side_unit(u, side) || !u.alive || u.retreated || parts_[u.participant].built) continue;
        if (rules_->type(u.type).hero) continue;
        const float draw = rng.inline_unit_float();
        if (draw < p - r) bt_.attrition_ids.push_back(u.id);
    }
    if (!bt_.attrition_ids.empty()) bt_.used = true;
}

void TacticalBattle::bt_apply_attrition(uint32_t frame) {
    // Killed through Take_Damage kind 1 (source CRC 0x5d5e0b6b) [port: CombatSystem::kill_unit, kind 1]: reported as deaths
    // of this tick's combat (consume_events), so the galactic write-back sees them like any death.
    for (const objects::ObjectId id : bt_.attrition_ids)
        if (combat_->has_unit(id) && combat_->alive(id)) {
            combat_->kill_unit(id, tc::kNoObject, 1, frame);
            ++bt_.attrition_kills;
        }
    bt_.attrition_ids.clear();
}

// ---- battle end: lead object (§4.8 step 4) -------------------------------------------------------------------------

void TacticalBattle::bt_battle_end() {
    if (bt_.lead == objects::kNoObjectId || result_.winner < 0) return;
    const Unit* lead = nullptr;
    for (const Unit& u : units_)
        if (u.id == bt_.lead) lead = &u;
    if (!lead || !lead->alive || lead->retreated) return;
    const int32_t owner = parts_[lead->participant].owner;
    if (owner == result_.winner) return;
    bool killer = false;
    for (const Unit& u : units_)
        if (u.alive && !u.retreated && parts_[u.participant].owner == result_.winner && rules_->type(u.type).super_killer) killer = true;
    if (killer) {
        bt_.sw_killed = true;
        const Participant& lp = parts_[lead->participant];
        if (!lp.built && std::find(result_.destroyed.begin(), result_.destroyed.end(), lp.galactic) == result_.destroyed.end())
            result_.destroyed.push_back(lp.galactic);
    } else {
        result_.retreated = result_.winner;  // the winner without a killer is the side that retreats
    }
}

void TacticalBattle::bt_hash(StateHasher& h) const {
    h.boolean(bt_.raid);
    h.i32(bt_.lead);
    h.boolean(bt_.sw_killed);
    h.u32(bt_.attrition_kills);
    h.u32(static_cast<uint32_t>(bt_.ramps.size()));
    for (const UcRamp& r : bt_.ramps) {
        h.i32(r.id);
        h.f32(r.rate);
    }
    h.u32(static_cast<uint32_t>(parts_.size()));
    for (const Participant& p : parts_) {
        h.boolean(p.built);
        h.boolean(p.reserve);
        h.boolean(p.map);       // REMAINING_GAPS §3
        h.boolean(p.unplaced);
    }
}

}  // namespace alamo::sim
