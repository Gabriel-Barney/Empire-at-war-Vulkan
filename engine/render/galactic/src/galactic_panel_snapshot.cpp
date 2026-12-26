#include "alamo/render/galactic/galactic_panel_snapshot.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "alamo/core/ascii.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/galactic/economy.hpp"
#include "alamo/galactic/victory.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/type_fields.hpp"

namespace alamo::render {

namespace {

using objects::ObjectHandle;
using objects::ObjectId;
using objects::TypeIndex;

bool is_named_hero_type(const galactic::GalacticRules& rules, uint32_t type) {
    return type < rules.types.size() && (rules.types[type].named_hero || rules.special.type(type).named_hero);
}

uint32_t hero_bar_type_of(const galactic::GalacticRules& rules, uint32_t type) {
    if (type >= rules.types.size()) return type;
    const auto named = [&rules](uint32_t t) { return t < rules.types.size() && rules.types[t].named_hero; };
    const auto& company = rules.types[type];
    if (named(company.company_transport)) return company.company_transport;
    if (!company.company_units.empty() && named(company.company_units.front())) return company.company_units.front();
    return type;
}

uint32_t travel_type_of(const galactic::GalacticRules& rules, uint32_t type) {
    if (type >= rules.types.size()) return type;
    const galactic::TypeInfo& ti = rules.types[type];
    if (ti.company_transport < rules.types.size() &&
        (ti.dummy == galactic::kDummyGroundCompany || ti.kind == galactic::UnitKind::GroundUnit))
        return ti.company_transport;
    return type;
}

int32_t ranking_of(const GalacticPanelCaptureContext& ctx, uint32_t type) {
    if (ctx.type_ranking) return ctx.type_ranking(type);
    if (ctx.object_types && type < ctx.object_types->size())
        return ctx.object_types->get_int(static_cast<TypeIndex>(type), "Ranking_In_Category");
    return 0;
}

float tactical_health_of(const GalacticPanelCaptureContext& ctx, uint32_t type) {
    if (ctx.type_tactical_health) return ctx.type_tactical_health(type);
    if (ctx.object_types && type < ctx.object_types->size())
        return ctx.object_types->get_float(static_cast<TypeIndex>(type), "Tactical_Health");
    return 0.0f;
}

int32_t fleet_emblem_of(const objects::GameObjectTypes* otypes, std::span<const uint32_t> members, int32_t faction_emblem) {
    if (otypes) {
        for (const uint32_t t : members) {
            if (t >= otypes->size()) continue;
            if (const int32_t idx = otypes->get(static_cast<TypeIndex>(t), objects::tags::Galactic_Fleet_Override_Icon_Index); idx != -1)
                return idx;
        }
    }
    return faction_emblem;
}

uint32_t planet_object_id(const galactic::GalacticSim& sim, PlanetIndex pi) {
    if (pi >= sim.planets().size()) return 0u;
    const ObjectHandle h = sim.planets()[pi].object;
    return sim.store().exists(h) ? static_cast<uint32_t>(sim.store().id(h)) : 0u;
}

void hash_rgba(StateHasher& h, const GalacticRgba8& c) {
    h.u8(c.r);
    h.u8(c.g);
    h.u8(c.b);
    h.u8(c.a);
}

void hash_string(StateHasher& h, std::string_view s) {
    h.u32(static_cast<uint32_t>(s.size()));
    for (const char c : s) h.u8(static_cast<uint8_t>(c));
}

void capture_diplomacy(const galactic::GalacticSim& sim, const GalacticPanelCaptureContext& ctx,
                       GalacticDiplomacySnap& out) {
    out = {};
    out.local_player = ctx.local_player;
    out.neutral_faction = sim.rules().neutral_faction();
    out.simplified_colors = ctx.simplified_colors;
    if (ctx.faction_color) {
        out.has_neutral_map_color = ctx.faction_color(-1, false, out.neutral_map_color);
        out.has_neutral_text_color = ctx.faction_color(-1, true, out.neutral_text_color);
    }
    if (ctx.corrupt_side_color) {
        (void)ctx.corrupt_side_color(out.corrupt_side_color);
    }
    const size_t n = sim.players().size();
    out.players.resize(n);
    for (size_t p = 0; p < n; ++p) {
        const galactic::PlayerState& ps = sim.players()[p];
        GalacticDiplomacySnap::PlayerEntry& pe = out.players[p];
        pe.player = static_cast<int32_t>(p);
        pe.faction = ps.faction;
        pe.tech_level = ps.tech_level;
        pe.human = ps.human;
        pe.sabotage_tutorial = ps.sabotage_tutorial;
        if (ps.faction < sim.rules().factions.size()) {
            const galactic::FactionRules& fr = sim.rules().factions[ps.faction];
            pe.faction_name = fr.name;
            pe.faction_text_id = fr.text_id;
            pe.faction_icon = galactic_panel_faction_emblem(fr.name, sim.rules().constants);
            pe.neutral = fr.is_neutral;
            pe.playable = fr.is_playable;
            pe.benefits_from_corruption = fr.benefits_from_corruption;
        }
        if (ctx.faction_color) {
            pe.has_map_color = ctx.faction_color(static_cast<int32_t>(p), false, pe.map_color);
            pe.has_text_color = ctx.faction_color(static_cast<int32_t>(p), true, pe.text_color);
        }
    }
    out.relations.resize(n * n, static_cast<uint8_t>(galactic::Relation::Neutral));
    for (size_t a = 0; a < n; ++a)
        for (size_t b = 0; b < n; ++b)
            out.relations[a * n + b] = static_cast<uint8_t>(sim.relation(static_cast<int32_t>(a), static_cast<int32_t>(b)));
}

void capture_economy(const galactic::GalacticSim& sim, const GalacticPanelCaptureContext& ctx,
                     GalacticEconomySnap& out) {
    out = {};
    out.galactic_day = sim.galactic_day();
    out.max_build_queue = sim.rules().constants.max_build_queue;
    out.max_ground_forces_on_planet = sim.rules().constants.max_ground_forces_on_planet;
    const int32_t cycle_frames = galactic::econ::fiscal_period_frames(sim.rules().constants.fiscal_cycle_seconds);
    if (cycle_frames > 0) {
        const float frac = static_cast<float>(sim.frame() - sim.last_cycle_frame()) / static_cast<float>(cycle_frames);
        out.fiscal_cycle_fraction = std::clamp(frac, 0.0f, 1.0f);
    }
    const int32_t me = ctx.local_player;
    if (me >= 0 && static_cast<size_t>(me) < sim.players().size()) {
        out.local_credits = sim.credits(me);
        out.net_income_preview = static_cast<int64_t>(std::lround(sim.player_income_preview(me)));
        out.mining_income = sim.mining_income(me);
        out.pop_used = sim.population_used(me);
        out.pop_cap = sim.population_capacity(me);
        out.pop_capped = sim.population_capped(me);
        out.pop_room = out.pop_capped ? sim.population_room(me) : -1;
        out.pays_as_you_go = sim.pays_as_you_go(me);
        out.local_human = sim.players()[static_cast<size_t>(me)].human;
        out.tech_level = sim.players()[static_cast<size_t>(me)].tech_level;
    }
    const objects::ObjectStore& st = sim.store();
    const size_t n = sim.players().size();
    out.chart_stats.resize(n);
    for (size_t p = 0; p < n; ++p) {
        out.chart_stats[p].player = static_cast<int32_t>(p);
        out.chart_stats[p].credits = sim.credits(static_cast<int32_t>(p));
        out.chart_stats[p].planets_owned = sim.planets_owned(static_cast<int32_t>(p));
    }
    auto add_power = [&](ObjectHandle h, int32_t owner) {
        if (owner < 0 || static_cast<size_t>(owner) >= n || !st.alive(h)) return;
        const size_t t = static_cast<size_t>(st.type(h));
        if (t < sim.rules().types.size()) out.chart_stats[static_cast<size_t>(owner)].combat_power += sim.rules().types[t].ai_combat_power;
    };
    for (const galactic::FleetState& fl : sim.fleets())
        if (fl.alive)
            for (const ObjectHandle h : fl.contents) add_power(h, fl.owner);
    for (const galactic::PlanetState& pl : sim.planets())
        for (const ObjectHandle h : pl.surface)
            if (st.alive(h)) add_power(h, st.owner(h));
}

void capture_planets(const galactic::GalacticSim& sim, const GalacticPanelCaptureContext& ctx,
                     GalacticPlanetPanelSnap& out, GalacticEconomySnap& economy) {
    const objects::ObjectStore& st = sim.store();
    const int32_t me = ctx.local_player;
    const size_t np = sim.planets().size();
    out.planets.assign(np, {});
    std::vector<uint32_t> vis_masks;
    sim.all_visibility_masks(me, vis_masks);
    const uint32_t mining_tag = galactic::economy_mining_tag();
    const galactic::StoryGates& gates = sim.story_gates();
    const bool show_choices = me >= 0 && static_cast<size_t>(me) < sim.players().size();

    static constexpr galactic::GalacticSim::PlanetInfo kAllInfo[] = {
        galactic::GalacticSim::PlanetInfo::StarbaseLevel,
        galactic::GalacticSim::PlanetInfo::GroundBaseLevel,
        galactic::GalacticSim::PlanetInfo::FleetContents,
        galactic::GalacticSim::PlanetInfo::FleetPresence,
        galactic::GalacticSim::PlanetInfo::NumFleets,
        galactic::GalacticSim::PlanetInfo::GroundCompanyContents,
        galactic::GalacticSim::PlanetInfo::NumGroundCompanies,
        galactic::GalacticSim::PlanetInfo::MostPowerfulShip,
        galactic::GalacticSim::PlanetInfo::SpecialStructures,
        galactic::GalacticSim::PlanetInfo::PoliticalControl,
        galactic::GalacticSim::PlanetInfo::CreditIncome,
        galactic::GalacticSim::PlanetInfo::CreditIncomeBreakdown,
        galactic::GalacticSim::PlanetInfo::MinorStealthHeroes,
        galactic::GalacticSim::PlanetInfo::MajorStealthHeroes,
        galactic::GalacticSim::PlanetInfo::ForceSensitiveHeroes,
    };

    for (size_t i = 0; i < np; ++i) {
        const auto row = static_cast<PlanetIndex>(i);
        const galactic::PlanetState& ps = sim.planets()[i];
        GalacticPlanetPanelSnap::PlanetEntry& pe = out.planets[i];
        pe.row = row;
        if (st.exists(ps.object)) {
            pe.id = static_cast<uint32_t>(st.id(ps.object));
            pe.handle_slot = ps.object.slot();
            pe.handle_gen = ps.object.generation();
        }
        pe.type = ps.type;
        pe.position = ps.position;
        if (i < sim.map().planets.name.size()) pe.row_name = sim.map().planets.name[i];
        pe.is_planet = ps.is_planet;
        pe.hidden = ps.hidden;
        pe.destroyed = ps.destroyed;
        pe.in_battle = ps.in_battle;
        pe.owner = ps.owner;
        if (!ps.is_planet) continue;

        const uint32_t vm = i < vis_masks.size() ? vis_masks[i] : 0u;
        pe.revealed_raw = sim.planet_revealed_raw(row);
        pe.surface_accessible = sim.surface_accessible(row);
        pe.no_abilities_gate = i < gates.planet.size() && (gates.planet[i] & galactic::StoryGates::kNoAbilities) != 0;
        pe.map_owner = sim.map_owner_masked(me, row, vm);
        pe.orbit_controller = sim.orbit_controller(row);
        uint32_t mask = 0;
        for (const auto info : kAllInfo)
            if (sim.can_see_planet_info_masked(me, row, info, vm)) mask |= planet_info_bit(info);
        pe.info_mask = mask;
        pe.starbase_level = ps.starbase_level;
        pe.ground_base_level = sim.ground_base_level(row);
        if (ps.type < sim.rules().types.size()) {
            const galactic::TypeInfo& pt = sim.rules().types[ps.type];
            pe.space_max = std::min(pt.max_space_base, 5);
            pe.ground_max = std::min(pt.ground_structure_slots, 9);
            pe.ground_structure_slots = pt.ground_structure_slots;
            pe.orbital_structure_slots = pt.orbital_structure_slots;
            pe.income.destroyed_credit_value = pt.destroyed_credit_value;
        }
        pe.surface_forces = sim.surface_forces(row);
        pe.siphon_player = ps.siphon_player;
        pe.siphon_until = ps.siphon_until;

        pe.income.base_value = ps.base_value;
        pe.income.net_preview = static_cast<int64_t>(std::lround(sim.planet_income_net_preview(row)));
        for (const galactic::IncomeEntry& ie : ps.income) {
            if (ie.kind == galactic::kIncomeTrade) pe.income.trade += ie.value;
            else pe.income.other += ie.value;
            if (ie.kind == galactic::kIncomeAbility && ie.tag == mining_tag) pe.income.mining += ie.value;
        }
        if (ps.owner == me) {
            economy.base_income += static_cast<double>(ps.base_value);
            economy.trade_income += pe.income.trade;
        }

        pe.corruption.type = ps.corruption;
        pe.corruption.corrupted = sim.corrupted(row);
        pe.corruption.removing = ps.corruption_removing;
        pe.corruption.transition_active = sim.corruption_transition_active(row);
        pe.corruption.transition_fraction = sim.corruption_transition_fraction(row);
        pe.corruption.sabotage_count = sim.sabotage_count(row);
        if (show_choices) {
            for (const galactic::CorruptionChoiceDef& c : sim.corruption_choices(row)) {
                const galactic::CorruptionRequirements r = sim.corruption_requirements(me, row, c);
                GalacticPlanetPanelSnap::CorruptionChoiceSnap cs;
                cs.type = c.type;
                cs.credit_cost = c.credit_cost;
                cs.required_mission = c.required_mission;
                cs.required_unit_type = c.required_unit_types.empty() ? galactic::kNoIndex : c.required_unit_types.front();
                cs.mission_have = r.mission_have;
                cs.mission_need = r.mission_need;
                cs.units_have = r.units_have;
                cs.units_need = r.units_need;
                cs.planets_have = r.planets_have;
                cs.planets_need = r.planets_need;
                cs.tactical = c.tactical;
                cs.tactical_space = c.tactical_space;
                cs.all_met = r.all();
                cs.tactical_map = c.tactical_map;
                cs.mission_briefing = c.mission_briefing;
                pe.corruption.choices.push_back(std::move(cs));
            }
        }

        for (const ObjectHandle sh : ps.structures) {
            if (!st.alive(sh)) continue;
            const ObjectId oid = st.id(sh);
            const galactic::GalacticSim::StructureSlot* sl = sim.structure_slot(oid);
            pe.structures.push_back({static_cast<uint32_t>(oid), sh.slot(), sh.generation(),
                                     static_cast<uint32_t>(st.type(sh)), st.owner(sh), sl ? sl->marker : -1,
                                     sim.is_live_ground_structure(sh)});
        }
        for (const ObjectHandle uh : ps.surface) {
            if (!st.alive(uh)) continue;
            const ObjectId oid = st.id(uh);
            const uint32_t t = static_cast<uint32_t>(st.type(uh));
            const galactic::GalacticSim::StructureSlot* sl = sim.structure_slot(oid);
            GalacticPlanetPanelSnap::SurfaceUnitEntry su;
            su.id = static_cast<uint32_t>(oid);
            su.handle_slot = uh.slot();
            su.handle_gen = uh.generation();
            su.type = t;
            su.owner = st.owner(uh);
            su.marker = sl ? sl->marker : -1;
            su.hidden = sim.hidden(uh);
            su.named_hero = is_named_hero_type(sim.rules(), t);
            su.ai_combat_power = t < sim.rules().types.size() ? sim.rules().types[t].ai_combat_power : 0.0f;
            su.tactical_health = tactical_health_of(ctx, t);
            su.ranking = ranking_of(ctx, t);
            pe.surface.push_back(su);
        }
        pe.upgrade_types.reserve(ps.upgrade_objects.size());
        for (const galactic::PersistedUpgradeObject& uo : ps.upgrade_objects) pe.upgrade_types.push_back(uo.type);
        pe.orbit_fleet_ids.reserve(ps.orbit.size());
        const auto all_fleets = sim.fleets();
        for (const uint32_t fi : ps.orbit) {
            if (fi >= all_fleets.size()) continue;
            const galactic::FleetState& fl = all_fleets[fi];
            if (fl.alive && st.exists(fl.object)) pe.orbit_fleet_ids.push_back(static_cast<uint32_t>(st.id(fl.object)));
        }
    }
}

void capture_fleets(const galactic::GalacticSim& sim, const GalacticPanelCaptureContext& ctx,
                    const GalacticDiplomacySnap& diplomacy, GalacticFleetPanelSnap& out) {
    out.fleets.clear();
    const objects::ObjectStore& st = sim.store();
    const auto fleets = sim.fleets();
    const int32_t me = ctx.local_player;
    for (uint32_t fi = 0; fi < fleets.size(); ++fi) {
        const galactic::FleetState& fl = fleets[fi];
        if (!fl.alive || !st.exists(fl.object)) continue;
        GalacticFleetPanelSnap::FleetEntry fe;
        fe.id = static_cast<uint32_t>(st.id(fl.object));
        fe.index = fi;
        fe.handle_slot = fl.object.slot();
        fe.handle_gen = fl.object.generation();
        fe.type = static_cast<uint32_t>(st.type(fl.object));
        fe.owner = fl.owner;
        fe.planet = fl.planet;
        fe.slot = fl.slot;
        fe.moving = fl.moving;
        fe.name = std::string(sim.object_name(fl.object));
        fe.fleet_hidden = sim.hidden(fl.object);

        std::vector<ObjectHandle> live_handles;
        std::vector<uint32_t> member_types;
        bool all_stealth = true;
        for (const ObjectHandle mh : fl.contents) {
            if (!st.alive(mh)) continue;
            live_handles.push_back(mh);
            const uint32_t t = static_cast<uint32_t>(st.type(mh));
            member_types.push_back(t);
            const bool mh_hidden = sim.hidden(mh);
            all_stealth = all_stealth && mh_hidden;
            GalacticFleetPanelSnap::MemberEntry me_entry;
            me_entry.id = static_cast<uint32_t>(st.id(mh));
            me_entry.handle_slot = mh.slot();
            me_entry.handle_gen = mh.generation();
            me_entry.type = t;
            me_entry.owner = st.owner(mh);
            me_entry.name = std::string(sim.object_name(mh));
            me_entry.hidden = mh_hidden;
            me_entry.pathfinder = sim.pathfinder(mh);
            me_entry.ground_unit = t < sim.rules().types.size() && sim.rules().types[t].kind == galactic::UnitKind::GroundUnit;
            me_entry.named_hero = is_named_hero_type(sim.rules(), t);
            me_entry.tactical_super_weapon = ctx.object_types && t < ctx.object_types->size() &&
                                             ctx.object_types->has_behavior(static_cast<TypeIndex>(t), objects::BehaviorSet::Space,
                                                                            objects::beh::TacticalSuperWeapon);
            me_entry.tactical_health = tactical_health_of(ctx, t);
            me_entry.ranking = ranking_of(ctx, t);
            const galactic::ActivatedAbilitySlot ab = galactic::activated_ability_slot_of(sim.rules().special, t);
            me_entry.activated_ability_kind = ab.kind;
            if (ab.label) me_entry.activated_ability_label = ab.label;
            fe.members.push_back(std::move(me_entry));
        }
        fe.all_stealth = !live_handles.empty() && all_stealth;
        fe.emblem = fleet_emblem_of(ctx.object_types, member_types, diplomacy.faction_icon(fl.owner));
        fe.can_jump = !live_handles.empty() && sim.can_jump(live_handles);
        if (ctx.conflicts && !live_handles.empty()) {
            fe.raid = ctx.conflicts->raid_force(fl.owner, live_handles);
            // Merged slot-0 raid test for local idle slot-0 fleets (planet_icons / fleet_summary_entry).
            if (fl.owner == me && fl.slot == 0 && !fl.moving && fl.planet != kInvalidPlanet) {
                std::vector<ObjectHandle> merged;
                for (const galactic::FleetState& other : fleets) {
                    if (!other.alive || other.owner != me || other.planet != fl.planet || other.moving || other.slot != 0) continue;
                    for (const ObjectHandle h : other.contents)
                        if (st.alive(h)) merged.push_back(h);
                }
                fe.merged_slot0_raid = ctx.conflicts->raid_force(fl.owner, merged);
            } else {
                fe.merged_slot0_raid = fe.raid;
            }
        }
        out.fleets.push_back(std::move(fe));
    }
}

void capture_queues(const galactic::GalacticSim& sim, const GalacticPanelCaptureContext& ctx,
                    GalacticQueuePanelSnap& out) {
    const size_t np = sim.planets().size();
    const int32_t me = ctx.local_player;
    out.planets.assign(np, {});
    for (size_t i = 0; i < np; ++i) {
        const auto row = static_cast<PlanetIndex>(i);
        const galactic::PlanetState& ps = sim.planets()[i];
        GalacticQueuePanelSnap::PlanetQueueSnap& pq = out.planets[i];
        pq.row = row;
        if (!ps.is_planet) continue;
        pq.ground_family_count = sim.structure_family_count(row, false);
        pq.orbital_family_count = sim.structure_family_count(row, true);
        auto copy_queue = [&](uint32_t q, std::vector<GalacticQueuePanelSnap::QueueItemSnap>& dst) {
            for (const galactic::BuildEntry& b : sim.queue_of(row, q))
                dst.push_back({b.type, b.player, b.start, b.duration, b.remaining, b.build_time, b.cost});
        };
        copy_queue(static_cast<uint32_t>(galactic::kGroundQueue), pq.ground_queue);
        copy_queue(static_cast<uint32_t>(galactic::kSpaceQueue), pq.space_queue);
        if (me >= 0 && static_cast<size_t>(me) < sim.players().size() && ps.owner == me) {
            for (const uint32_t t : sim.buildable(row, me)) {
                if (t >= sim.rules().types.size() || t > 0xFFFFu) continue;
                const galactic::TypeInfo& ti = sim.rules().types[t];
                GalacticQueuePanelSnap::BuildOptionSnap bo;
                bo.type = t;
                bo.cost = sim.build_cost_for(me, row, t);
                bo.base_cost = ti.build_cost;
                bo.reject = sim.can_enqueue(me, row, t);
                bo.queue_kind = static_cast<int8_t>(sim.queue_kind(t));
                for (uint32_t q = 0; q < 2; ++q)
                    for (const galactic::BuildEntry& b : sim.queue_of(row, q))
                        if (b.player == me && b.type == t) ++bo.queued;
                bo.structure = galactic::is_ground_structure_type(ti) || galactic::is_orbital_structure_type(ti) ||
                               galactic::is_star_base_type(ti);
                bo.production_disabled = sim.production_disabled(me, t);
                bo.space = !(ti.build_cost > 0 && (ti.required_ground_base != 0 || galactic::is_ground_structure_type(ti)));
                pq.options.push_back(bo);
            }
        }
    }
}

void capture_heroes(const galactic::GalacticSim& sim, const GalacticPanelCaptureContext& ctx,
                    GalacticHeroPanelSnap& out) {
    out = {};
    const int32_t me = ctx.local_player;
    if (me < 0 || static_cast<size_t>(me) >= sim.players().size()) return;
    out.home_planet_row = sim.home_planet(me);
    out.home_planet_id = planet_object_id(sim, out.home_planet_row);

    const objects::ObjectStore& st = sim.store();
    std::vector<uint32_t> seen;
    auto push_entry = [&](uint32_t object_id, uint32_t type, uint32_t planet_id, uint32_t container_id, float respawn, bool on_map) {
        if (!is_named_hero_type(sim.rules(), type)) return;
        if (on_map) {
            if (std::find(seen.begin(), seen.end(), type) != seen.end()) return;
            seen.push_back(type);
        }
        GalacticHeroPanelSnap::HeroEntrySnap he;
        he.object = object_id;
        he.type = type;
        he.bar_type = hero_bar_type_of(sim.rules(), type);
        if (he.bar_type < sim.rules().types.size()) he.bar_type_name = sim.rules().types[he.bar_type].name;
        he.planet = planet_id;
        he.container = container_id;
        he.respawn = respawn;
        he.ranking = ranking_of(ctx, he.bar_type);
        he.on_map = on_map;
        out.heroes.push_back(std::move(he));
    };

    for (const galactic::FleetState& fl : sim.fleets()) {
        if (!fl.alive || fl.owner != me) continue;
        const uint32_t fid = st.exists(fl.object) ? static_cast<uint32_t>(st.id(fl.object)) : 0u;
        const uint32_t pid = fl.moving ? commands::kNoObject : planet_object_id(sim, fl.planet);
        for (const ObjectHandle mh : fl.contents) {
            if (!st.alive(mh) || st.owner(mh) != me) continue;
            push_entry(static_cast<uint32_t>(st.id(mh)), static_cast<uint32_t>(st.type(mh)), pid,
                       fid != 0 ? fid : commands::kNoObject, 1.0f, true);
        }
    }
    for (PlanetIndex pi = 0; pi < sim.planets().size(); ++pi) {
        const uint32_t pid = planet_object_id(sim, pi);
        for (const ObjectHandle mh : sim.planets()[pi].surface) {
            if (!st.alive(mh) || st.owner(mh) != me) continue;
            push_entry(static_cast<uint32_t>(st.id(mh)), static_cast<uint32_t>(st.type(mh)), pid,
                       commands::kNoObject, 1.0f, true);
        }
    }
    const int32_t now = sim.frame();
    const float respawn_frames = 30.0f * sim.rules().special.default_hero_respawn_time;
    for (PlanetIndex pi = 0; pi < sim.planets().size(); ++pi) {
        for (uint32_t q = 0; q < 2; ++q) {
            const auto queue = sim.queue_of(pi, q);
            for (size_t i = 0; i < queue.size(); ++i) {
                const galactic::BuildEntry& b = queue[i];
                if (b.player != me) continue;
                const float prog = (i == 0 && b.duration > 0)
                                       ? std::clamp(static_cast<float>(now - b.start) / static_cast<float>(b.duration), 0.0f, 1.0f)
                                       : 0.0f;
                push_entry(0u, b.type, commands::kNoObject, commands::kNoObject, prog, false);
            }
        }
        for (const galactic::RespawnEntry& r : sim.respawns_pending(pi)) {
            if (r.owner != me) continue;
            const float prog = respawn_frames > 0.0f
                                   ? std::clamp(1.0f - static_cast<float>(r.due - now) / respawn_frames, 0.0f, 1.0f)
                                   : 0.0f;
            push_entry(0u, r.type, commands::kNoObject, commands::kNoObject, prog, false);
        }
    }
}

GalacticAdvisorPromptSnap::BattleForceSnap summarize_conflict_side(const galactic::GalacticSim& sim,
                                                                   const galactic::ConflictInfo& c, int32_t player,
                                                                   const GalacticPanelCaptureContext& ctx) {
    GalacticAdvisorPromptSnap::BattleForceSnap out;
    const objects::ObjectStore& st = sim.store();
    if (c.planet >= sim.planets().size() || player < 0) return out;
    const galactic::PlanetState& p = sim.planets()[c.planet];
    std::vector<ObjectHandle> units;
    if (c.kind == galactic::ConflictKind::Space) {
        for (const uint32_t fi : sim.fleets_at(c.planet, player))
            for (const ObjectHandle m : sim.fleets()[fi].contents)
                if (st.alive(m)) units.push_back(m);
        if (p.starbase_owner == player && st.alive(p.starbase)) units.push_back(p.starbase);
    } else if (player == c.attacker) {
        for (const ObjectHandle m : c.units)
            if (st.alive(m)) units.push_back(m);
    } else {
        for (const ObjectHandle m : p.surface)
            if (st.alive(m) && st.owner(m) == player) units.push_back(m);
    }
    std::string lead;
    for (const ObjectHandle h : units) {
        if (!st.alive(h)) continue;
        ++out.units;
        const uint32_t t = static_cast<uint32_t>(st.type(h));
        out.members.push_back({static_cast<int32_t>(t), static_cast<uint32_t>(st.id(h))});
        if (out.hero) continue;
        std::string ic = ctx.type_icon ? ctx.type_icon(t) : std::string();
        if (ic.empty()) continue;
        if (is_named_hero_type(sim.rules(), t)) {
            out.icon = std::move(ic);
            out.hero = true;
        } else if (lead.empty()) {
            lead = std::move(ic);
        }
    }
    if (!out.hero) out.icon = std::move(lead);
    const uint32_t per = ctx.ships_per_stack ? ctx.ships_per_stack : 1u;
    out.stacks = std::min(5u, (out.units + per - 1u) / per);
    if (static_cast<size_t>(player) < sim.players().size()) {
        const uint32_t fi = sim.players()[static_cast<size_t>(player)].faction;
        if (fi < sim.rules().factions.size()) {
            const char* tag = c.kind == galactic::ConflictKind::Land ? "Infantry_Icon_Name" : "Fighter_Icon_Name";
            out.faction_commander_icon = std::string(sim.rules().factions[fi].xml_text(tag));
        }
    }
    return out;
}

void capture_advisor(const galactic::GalacticSim& sim, const GalacticPanelCaptureContext& ctx,
                     GalacticAdvisorPromptSnap& out) {
    out = {};
    const galactic::StoryGates& g = sim.story_gates();
    out.story_gates.fleet_combine = g.fleet_combine;
    out.story_gates.combat_cinematic = g.combat_cinematic;
    out.story_gates.sim_paused = sim.paused();
    out.story_gates.campaign_victory_movie = g.campaign_victory_movie;
    out.story_gates.planet_flags = g.planet;

    out.victory_outcome = galactic::victory_outcome(sim, ctx.local_player);
    const galactic::VictoryResult vr = galactic::check_victory(sim);
    out.victory_winner = vr.winner;
    out.victory_how = static_cast<uint8_t>(vr.how);
    out.linked_banner_up = ctx.linked_banner.up;

    if (ctx.conflicts) {
        out.conflict_log = ctx.conflicts->log();
        if (ctx.battle_choice_pending) {
            const galactic::ConflictInfo* head =
                !ctx.conflicts->space_queue().empty()
                    ? &ctx.conflicts->space_queue().front()
                    : (!ctx.conflicts->land_queue().empty() ? &ctx.conflicts->land_queue().front() : nullptr);
            if (head) {
                out.prompt.pending = true;
                out.prompt.linked = false;
                out.prompt.land = head->kind == galactic::ConflictKind::Land;
                out.prompt.planet = head->planet;
                out.prompt.attacker = head->attacker;
                out.prompt.defender = head->defender;
                out.prompt.story_locked = ctx.autoresolve_locked ? ctx.autoresolve_locked(head->planet, out.prompt.land) : false;
                const int32_t me = ctx.local_player;
                const int32_t enemy = head->attacker == me ? head->defender : head->attacker;
                out.prompt.left = summarize_conflict_side(sim, *head, me, ctx);
                out.prompt.right = summarize_conflict_side(sim, *head, enemy, ctx);
            }
        }
    }
    if (!out.prompt.pending && ctx.linked_banner.pending) {
        out.prompt.pending = true;
        out.prompt.linked = true;
        out.prompt.land = ctx.linked_banner.land;
        out.prompt.story_locked = true;
        out.prompt.planet = ctx.linked_banner.planet;
        out.prompt.linked_map = ctx.linked_banner.map;
    }
}

void capture_actions(const galactic::GalacticSim& sim, const GalacticPanelCaptureContext& ctx,
                     GalacticActionAvailabilitySnap& out) {
    out = {};
    out.graph = sim.graph();
    const int32_t me = ctx.local_player;
    if (me >= 0 && static_cast<size_t>(me) < sim.players().size()) {
        out.player_view = sim.player_view(me, false);
        out.drag_player_view = sim.player_view(me, true);
    }

    const objects::ObjectStore& st = sim.store();
    uint32_t kind = 0;
    PlanetIndex planet = kInvalidPlanet;
    uint32_t planet_id = 0;
    uint32_t hero_id = 0;
    uint64_t dlg_frame = 0;
    bool open = false;
    if (ctx.special_dialog.open && ctx.special_dialog.kind != 0) {
        open = true;
        kind = ctx.special_dialog.kind;
        planet = ctx.special_dialog.planet;
        planet_id = ctx.special_dialog.planet_id;
        hero_id = ctx.special_dialog.hero_id;
        dlg_frame = ctx.special_dialog.frame;
    } else if (ctx.preview_kind != 0 && ctx.preview_planet_id != 0) {
        open = true;
        kind = ctx.preview_kind;
        planet_id = ctx.preview_planet_id;
        for (size_t i = 0; i < sim.planets().size(); ++i)
            if (st.exists(sim.planets()[i].object) && static_cast<uint32_t>(st.id(sim.planets()[i].object)) == planet_id) {
                planet = static_cast<PlanetIndex>(i);
                break;
            }
    }
    if (!open || planet == kInvalidPlanet || planet >= sim.planets().size() || me < 0 ||
        static_cast<size_t>(me) >= sim.players().size())
        return;

    auto& sd = out.special_dialog;
    sd.open = true;
    sd.kind = kind;
    sd.frame = dlg_frame;
    sd.planet = planet;
    sd.planet_id = planet_id;
    sd.hero_id = hero_id;
    sd.respawn_seconds = ctx.special_dialog.open ? ctx.special_dialog.respawn_seconds : 0.0f;
    const ObjectHandle hero = hero_id ? st.find(static_cast<ObjectId>(hero_id)) : ObjectHandle{};
    if (st.alive(hero)) sd.hero_type = static_cast<uint32_t>(st.type(hero));

    const galactic::SpecialRules& sp = sim.rules().special;
    switch (kind) {
        case galactic::kSpecialBlackMarket:
            for (const galactic::BlackMarketOffer& o : sim.bm_offers(me, planet, hero)) {
                if (o.item >= sp.items.size() || sd.black_market.size() >= 5) continue;
                const auto& item = sp.items[o.item];
                sd.black_market.push_back({o.item, o.price, o.purchased, item.faction, item.name_crc, item.name});
            }
            break;
        case galactic::kSpecialSabotage:
            for (const galactic::SabotageTarget& t : sim.sabotage_targets(me, planet, hero))
                sd.sabotage.push_back({static_cast<uint32_t>(st.id(t.structure)), t.type, t.cost});
            break;
        case galactic::kSpecialHack: {
            sd.hack_cost = sim.hack_cost();
            const ObjectHandle w = sim.hack_find_super_weapon(planet);
            if (st.alive(w)) {
                sd.hack_target = static_cast<uint32_t>(st.id(w));
                sd.hack_target_type = static_cast<uint32_t>(st.type(w));
            }
            break;
        }
        case galactic::kSpecialSlice:
            sd.slice.assign(ctx.special_dialog.slice_rows.begin(), ctx.special_dialog.slice_rows.end());
            break;
        case galactic::kSpecialNeutralize:
            sd.neutralize.assign(ctx.special_dialog.neutralize_rows.begin(), ctx.special_dialog.neutralize_rows.end());
            break;
        default: break;
    }
}

}  // namespace

// ------------------------------------------------------------------------------- Diplomacy helpers
galactic::Relation GalacticDiplomacySnap::relation(int32_t a, int32_t b) const {
    if (a < 0 || b < 0 || static_cast<size_t>(a) >= players.size() || static_cast<size_t>(b) >= players.size())
        return galactic::Relation::Neutral;
    if (a == b) return galactic::Relation::Ally;
    const size_t idx = static_cast<size_t>(a) * players.size() + static_cast<size_t>(b);
    return idx < relations.size() ? static_cast<galactic::Relation>(relations[idx]) : galactic::Relation::Neutral;
}

GalacticRgba8 GalacticDiplomacySnap::map_color_of(int32_t owner, GalacticRgba8 fallback) const {
    if (const PlayerEntry* pe = find_player(owner)) return pe->has_map_color ? pe->map_color : fallback;
    return has_neutral_map_color ? neutral_map_color : fallback;
}

GalacticRgba8 GalacticDiplomacySnap::text_color_of(int32_t owner, GalacticRgba8 fallback) const {
    if (const PlayerEntry* pe = find_player(owner)) return pe->has_text_color ? pe->text_color : fallback;
    return has_neutral_text_color ? neutral_text_color : fallback;
}

// ------------------------------------------------------------------------------- Planet & fleet lookup helpers
PlanetIndex GalacticPlanetPanelSnap::find_row(uint32_t planet_id) const {
    if (planet_id == 0) return kInvalidPlanet;
    for (const PlanetEntry& p : planets)
        if (p.id == planet_id) return p.row;
    return kInvalidPlanet;
}

const GalacticPlanetPanelSnap::PlanetEntry* GalacticPlanetPanelSnap::find_planet(uint32_t planet_id) const {
    const PlanetIndex row = find_row(planet_id);
    return row < planets.size() ? &planets[row] : nullptr;
}

int32_t GalacticPlanetPanelSnap::marker_of(PlanetIndex row, uint32_t object_id) const {
    if (row >= planets.size() || object_id == 0) return -1;
    const PlanetEntry& p = planets[row];
    for (const StructureEntry& s : p.structures)
        if (s.id == object_id) return s.marker;
    for (const SurfaceUnitEntry& u : p.surface)
        if (u.id == object_id) return u.marker;
    return -1;
}

const GalacticFleetPanelSnap::FleetEntry* GalacticFleetPanelSnap::find_fleet(uint32_t fleet_id) const {
    if (fleet_id == 0) return nullptr;
    for (const FleetEntry& fl : fleets)
        if (fl.id == fleet_id) return &fl;
    return nullptr;
}

const GalacticFleetPanelSnap::FleetEntry* GalacticFleetPanelSnap::find_fleet_containing(uint32_t member_id) const {
    if (member_id == 0) return nullptr;
    for (const FleetEntry& fl : fleets)
        for (const MemberEntry& m : fl.members)
            if (m.id == member_id) return &fl;
    return nullptr;
}

uint32_t GalacticPanelSnapshot::find_object_type(uint32_t object_id) const {
    if (object_id == 0) return galactic::kNoIndex;
    for (const auto& fl : fleets.fleets)
        for (const auto& m : fl.members)
            if (m.id == object_id) return m.type;
    for (const auto& p : planets.planets) {
        if (p.id == object_id) return p.type;
        for (const auto& s : p.structures)
            if (s.id == object_id) return s.type;
        for (const auto& u : p.surface)
            if (u.id == object_id) return u.type;
    }
    return galactic::kNoIndex;
}

// ------------------------------------------------------------------------------- Pure panel helpers
int32_t galactic_panel_faction_emblem(std::string_view faction, const galactic::EconomyConstants& constants) {
    if (!constants.good_side_name.empty() && ascii_iequals(faction, constants.good_side_name)) return 0;
    if (!constants.evil_side_name.empty() && ascii_iequals(faction, constants.evil_side_name)) return 1;
    // [name-ok-begin: retail hard-code, docs/re/stored_gameobject_rows.md 0x3d18f0]
    if (ascii_iequals(faction, "Pirate") || ascii_iequals(faction, "Pirates")) return 2;
    // [name-ok-end]
    if (!constants.corrupt_side_name.empty() && ascii_iequals(faction, constants.corrupt_side_name)) return 3;
    return 4;
}

bool galactic_can_jump(std::span<const uint32_t> unit_types, const galactic::GalacticRules& rules) {
    if (unit_types.empty()) return false;
    std::vector<uint8_t> carried(unit_types.size(), 0);
    int32_t holds = 0;
    std::vector<uint32_t> nonhs, hs;
    for (uint32_t i = 0; i < unit_types.size(); ++i) {
        if (unit_types[i] >= rules.types.size()) continue;
        const galactic::TypeInfo& t = rules.types[unit_types[i]];
        holds += t.squadron_capacity;
        if (t.kind == galactic::UnitKind::Squadron) (t.hyperspace ? hs : nonhs).push_back(i);
    }
    auto ti = [&](uint32_t i) -> const galactic::TypeInfo& { return rules.types[unit_types[i]]; };
    std::stable_sort(nonhs.begin(), nonhs.end(), [&](uint32_t a, uint32_t b) { return ti(a).build_cost > ti(b).build_cost; });
    std::stable_sort(hs.begin(), hs.end(), [&](uint32_t a, uint32_t b) { return ti(a).hyperspace_speed < ti(b).hyperspace_speed; });
    for (uint32_t i : nonhs)
        if (holds > 0) {
            carried[i] = 1;
            --holds;
        }
    for (uint32_t i : hs)
        if (holds > 0) {
            carried[i] = 1;
            --holds;
        }
    float slowest = 0.0f;
    bool any = false;
    for (size_t i = 0; i < unit_types.size(); ++i) {
        const uint32_t tt = travel_type_of(rules, unit_types[i]);
        if (tt >= rules.types.size()) continue;
        const galactic::TypeInfo& t = rules.types[tt];
        if (!t.hyperspace || carried[i]) continue;
        slowest = any ? std::min(slowest, t.hyperspace_speed) : t.hyperspace_speed;
        any = true;
    }
    return any && slowest > 0.0f;
}

std::vector<PlanetIndex> galactic_panel_drag_route(const GalacticPanelSnapshot& snap, uint32_t fleet_id,
                                                   PlanetIndex target) {
    std::vector<PlanetIndex> path;
    if (snap.local_player < 0 || target >= snap.planets.planets.size()) return path;
    const GalacticFleetPanelSnap::FleetEntry* fl = snap.fleets.find_fleet(fleet_id);
    if (!fl || fl->moving || fl->planet == kInvalidPlanet || fl->planet == target) return path;
    galactic::PathRequest req;
    req.source = fl->planet;
    req.destination = target;
    req.allow_unknown_or_neutral = req.allow_enemy_owned = req.skip_danger_check = fl->fleet_hidden;
    req.always_accept_destination = true;
    galactic::PathScratch scratch;
    if (!galactic::find_fleet_path(snap.actions.graph, snap.actions.player_view, req, scratch, path)) path.clear();
    return path;
}

// ------------------------------------------------------------------------------- Capture entry point
static void capture_sales(const galactic::GalacticSim& sim, int32_t me, std::vector<GalacticSaleSnap>& out) {
    if (me < 0) return;
    const auto offer = [&](ObjectHandle h, PlanetIndex planet) {
        if (const auto o = sim.sell_offer(me, h, planet))
            out.push_back({static_cast<uint32_t>(sim.store().id(h)), static_cast<uint32_t>(sim.store().type(h)), o->refund, o->in_production});
    };
    for (size_t i = 0; i < sim.planets().size(); ++i) {
        for (const ObjectHandle h : sim.planets()[i].structures) offer(h, static_cast<PlanetIndex>(i));
        for (const ObjectHandle h : sim.planets()[i].surface) offer(h, static_cast<PlanetIndex>(i));
    }
    for (const galactic::FleetState& f : sim.fleets())
        if (f.alive && f.owner == me)
            for (const ObjectHandle h : f.contents) offer(h, f.planet);
}

const GalacticSaleSnap* GalacticPanelSnapshot::find_sale(uint32_t object_id) const {
    const auto it = std::ranges::find(sales, object_id, &GalacticSaleSnap::id);
    return it != sales.end() ? &*it : nullptr;
}

void build_galactic_panel_snapshot(const galactic::GalacticSim& sim, const GalacticPanelCaptureContext& ctx,
                                   GalacticPanelSnapshot& out) {
    out = {};
    out.tick = ctx.tick;
    out.mode_frame = sim.frame();
    out.local_player = ctx.local_player;
    const galactic::GalacticSim::QueryScan scan(sim);
    capture_diplomacy(sim, ctx, out.diplomacy);
    capture_economy(sim, ctx, out.economy);
    capture_planets(sim, ctx, out.planets, out.economy);
    capture_fleets(sim, ctx, out.diplomacy, out.fleets);
    capture_queues(sim, ctx, out.queues);
    capture_heroes(sim, ctx, out.heroes);
    capture_advisor(sim, ctx, out.advisor);
    capture_actions(sim, ctx, out.actions);
    capture_sales(sim, ctx.local_player, out.sales);
}

// ------------------------------------------------------------------------------- Deterministic digest
uint64_t GalacticPanelSnapshot::digest() const {
    StateHasher h;
    h.u64(tick);
    h.i32(mode_frame);
    h.i32(local_player);
    h.u32(static_cast<uint32_t>(sales.size()));
    for (const GalacticSaleSnap& s : sales) {
        h.u32(s.id);
        h.u32(s.type);
        h.i32(s.refund);
        h.u8(s.in_production ? 1u : 0u);
    }

    // 1. Diplomacy
    h.i32(diplomacy.local_player);
    h.u32(diplomacy.neutral_faction);
    h.u8(diplomacy.simplified_colors ? 1u : 0u);
    h.u8(diplomacy.has_neutral_map_color ? 1u : 0u);
    h.u8(diplomacy.has_neutral_text_color ? 1u : 0u);
    hash_rgba(h, diplomacy.neutral_map_color);
    hash_rgba(h, diplomacy.neutral_text_color);
    hash_rgba(h, diplomacy.corrupt_side_color);
    h.u32(static_cast<uint32_t>(diplomacy.players.size()));
    for (const auto& p : diplomacy.players) {
        h.i32(p.player);
        h.u32(p.faction);
        hash_string(h, p.faction_name);
        hash_string(h, p.faction_text_id);
        h.i32(p.faction_icon);
        h.i32(p.tech_level);
        h.u8(static_cast<uint8_t>((p.human ? 1u : 0u) | (p.neutral ? 2u : 0u) | (p.playable ? 4u : 0u) |
                                  (p.benefits_from_corruption ? 8u : 0u) | (p.sabotage_tutorial ? 16u : 0u) |
                                  (p.has_map_color ? 32u : 0u) | (p.has_text_color ? 64u : 0u)));
        hash_rgba(h, p.map_color);
        hash_rgba(h, p.text_color);
    }
    h.u32(static_cast<uint32_t>(diplomacy.relations.size()));
    for (const uint8_t r : diplomacy.relations) h.u8(r);

    // 2. Economy
    h.i32(economy.galactic_day);
    h.f32(economy.local_credits);
    h.i64(economy.net_income_preview);
    h.f32(static_cast<float>(economy.base_income));
    h.f32(static_cast<float>(economy.trade_income));
    h.f32(static_cast<float>(economy.mining_income));
    h.i32(economy.pop_used);
    h.i32(economy.pop_cap);
    h.i32(economy.pop_room);
    h.u8(static_cast<uint8_t>((economy.pop_capped ? 1u : 0u) | (economy.pays_as_you_go ? 2u : 0u) |
                              (economy.local_human ? 4u : 0u)));
    h.i32(economy.max_build_queue);
    h.i32(economy.max_ground_forces_on_planet);
    h.i32(economy.tech_level);
    h.f32(economy.fiscal_cycle_fraction);
    h.u32(static_cast<uint32_t>(economy.chart_stats.size()));
    for (const auto& cs : economy.chart_stats) {
        h.i32(cs.player);
        h.f32(cs.credits);
        h.f32(cs.combat_power);
        h.i32(cs.planets_owned);
    }

    // 3. Planets
    h.u32(static_cast<uint32_t>(planets.planets.size()));
    for (const auto& p : planets.planets) {
        h.u32(p.row);
        h.u32(p.id);
        h.u32(p.type);
        hash_string(h, p.row_name);
        h.u8(static_cast<uint8_t>((p.is_planet ? 1u : 0u) | (p.revealed_raw ? 2u : 0u) | (p.hidden ? 4u : 0u) |
                                  (p.destroyed ? 8u : 0u) | (p.in_battle ? 16u : 0u) | (p.surface_accessible ? 32u : 0u) |
                                  (p.no_abilities_gate ? 64u : 0u)));
        h.i32(p.owner);
        h.i32(p.map_owner);
        h.i32(p.orbit_controller);
        h.u32(p.info_mask);
        h.i32(p.starbase_level);
        h.i32(p.ground_base_level);
        h.i32(p.space_max);
        h.i32(p.ground_max);
        h.i32(p.ground_structure_slots);
        h.i32(p.orbital_structure_slots);
        h.i32(p.surface_forces);
        h.i32(p.siphon_player);
        h.i32(p.siphon_until);
        h.i32(p.income.base_value);
        h.i32(p.income.destroyed_credit_value);
        h.i64(p.income.net_preview);
        h.f32(static_cast<float>(p.income.trade));
        h.f32(static_cast<float>(p.income.mining));
        h.f32(static_cast<float>(p.income.other));
        h.i32(p.corruption.type);
        h.u8(static_cast<uint8_t>((p.corruption.corrupted ? 1u : 0u) | (p.corruption.removing ? 2u : 0u) |
                                  (p.corruption.transition_active ? 4u : 0u)));
        h.f32(p.corruption.transition_fraction);
        h.i32(p.corruption.sabotage_count);
        h.u32(static_cast<uint32_t>(p.corruption.choices.size()));
        for (const auto& c : p.corruption.choices) {
            h.i32(c.type);
            h.f32(c.credit_cost);
            h.i32(c.required_mission);
            h.u32(c.required_unit_type);
            h.i32(c.mission_have);
            h.i32(c.mission_need);
            h.i32(c.units_have);
            h.i32(c.units_need);
            h.i32(c.planets_have);
            h.i32(c.planets_need);
            h.u8(static_cast<uint8_t>((c.tactical ? 1u : 0u) | (c.tactical_space ? 2u : 0u) | (c.all_met ? 4u : 0u)));
            hash_string(h, c.tactical_map);
            hash_string(h, c.mission_briefing);
        }
        h.u32(static_cast<uint32_t>(p.structures.size()));
        for (const auto& s : p.structures) {
            h.u32(s.id);
            h.u32(s.type);
            h.i32(s.marker);
        }
        h.u32(static_cast<uint32_t>(p.surface.size()));
        for (const auto& u : p.surface) {
            h.u32(u.id);
            h.u32(u.type);
            h.i32(u.owner);
            h.i32(u.marker);
            h.u8(static_cast<uint8_t>((u.hidden ? 1u : 0u) | (u.named_hero ? 2u : 0u)));
            h.f32(u.ai_combat_power);
            h.f32(u.tactical_health);
            h.i32(u.ranking);
        }
        h.u32(static_cast<uint32_t>(p.upgrade_types.size()));
        for (const uint32_t ut : p.upgrade_types) h.u32(ut);
    }

    // 4. Fleets
    h.u32(static_cast<uint32_t>(fleets.fleets.size()));
    for (const auto& fl : fleets.fleets) {
        h.u32(fl.id);
        h.u32(fl.index);
        h.u32(fl.handle_slot);
        h.u32(fl.handle_gen);
        h.i32(fl.owner);
        h.u32(fl.planet);
        h.i32(fl.slot);
        h.u8(static_cast<uint8_t>((fl.moving ? 1u : 0u) | (fl.all_stealth ? 2u : 0u) | (fl.fleet_hidden ? 4u : 0u) |
                                  (fl.raid ? 8u : 0u) | (fl.merged_slot0_raid ? 16u : 0u) | (fl.can_jump ? 32u : 0u)));
        hash_string(h, fl.name);
        h.i32(fl.emblem);
        h.u32(static_cast<uint32_t>(fl.members.size()));
        for (const auto& m : fl.members) {
            h.u32(m.id);
            h.u32(m.handle_slot);
            h.u32(m.handle_gen);
            h.u32(m.type);
            h.i32(m.owner);
            hash_string(h, m.name);
            h.u8(static_cast<uint8_t>((m.hidden ? 1u : 0u) | (m.pathfinder ? 2u : 0u) | (m.ground_unit ? 4u : 0u) |
                                      (m.named_hero ? 8u : 0u) | (m.tactical_super_weapon ? 16u : 0u)));
            h.f32(m.tactical_health);
            h.i32(m.ranking);
            h.i32(m.activated_ability_kind);
            hash_string(h, m.activated_ability_label);
        }
    }

    // 5. Queues
    h.u32(static_cast<uint32_t>(queues.planets.size()));
    for (const auto& pq : queues.planets) {
        h.u32(pq.row);
        h.i32(pq.ground_family_count);
        h.i32(pq.orbital_family_count);
        auto hash_q = [&](const std::vector<GalacticQueuePanelSnap::QueueItemSnap>& q) {
            h.u32(static_cast<uint32_t>(q.size()));
            for (const auto& it : q) {
                h.u32(it.type);
                h.i32(it.player);
                h.i32(it.start);
                h.i32(it.duration);
                h.f32(it.remaining);
                h.f32(it.build_time);
                h.f32(it.cost);
            }
        };
        hash_q(pq.ground_queue);
        hash_q(pq.space_queue);
        h.u32(static_cast<uint32_t>(pq.options.size()));
        for (const auto& bo : pq.options) {
            h.u32(bo.type);
            h.i32(bo.cost);
            h.i32(bo.base_cost);
            h.u8(static_cast<uint8_t>(bo.reject));
            h.u32(bo.queued);
            h.i32(bo.queue_kind);
            h.u8(static_cast<uint8_t>((bo.structure ? 1u : 0u) | (bo.space ? 2u : 0u) | (bo.production_disabled ? 4u : 0u)));
        }
    }

    // 6. Heroes
    h.u32(heroes.home_planet_id);
    h.u32(heroes.home_planet_row);
    h.u32(static_cast<uint32_t>(heroes.heroes.size()));
    for (const auto& he : heroes.heroes) {
        h.u32(he.object);
        h.u32(he.type);
        h.u32(he.bar_type);
        hash_string(h, he.bar_type_name);
        h.u32(he.planet);
        h.u32(he.container);
        h.f32(he.respawn);
        h.i32(he.ranking);
        h.u8(he.on_map ? 1u : 0u);
    }

    // 7. Advisor & prompts
    auto hash_force = [&](const GalacticAdvisorPromptSnap::BattleForceSnap& bf) {
        hash_string(h, bf.icon);
        hash_string(h, bf.faction_commander_icon);
        h.u8(bf.hero ? 1u : 0u);
        h.u32(bf.units);
        h.u32(bf.stacks);
    };
    h.u8(static_cast<uint8_t>((advisor.prompt.pending ? 1u : 0u) | (advisor.prompt.linked ? 2u : 0u) |
                              (advisor.prompt.land ? 4u : 0u) | (advisor.prompt.story_locked ? 8u : 0u)));
    h.u32(advisor.prompt.planet);
    h.i32(advisor.prompt.attacker);
    h.i32(advisor.prompt.defender);
    hash_string(h, advisor.prompt.linked_map);
    hash_force(advisor.prompt.left);
    hash_force(advisor.prompt.right);
    h.i32(advisor.victory_outcome);
    h.i32(advisor.victory_winner);
    h.u8(advisor.victory_how);
    h.u8(advisor.linked_banner_up ? 1u : 0u);
    h.u32(static_cast<uint32_t>(advisor.conflict_log.size()));
    for (const auto& ce : advisor.conflict_log) {
        h.u32(ce.planet);
        h.u8(static_cast<uint8_t>(ce.kind));
        h.i32(ce.attacker);
        h.i32(ce.defender);
        h.i32(ce.winner);
        h.i32(ce.loser);
        h.u32(ce.attacker_losses);
        h.u32(ce.defender_losses);
        h.u8(ce.how);
    }
    h.u8(static_cast<uint8_t>((advisor.story_gates.fleet_combine ? 1u : 0u) |
                              (advisor.story_gates.combat_cinematic ? 2u : 0u) |
                              (advisor.story_gates.sim_paused ? 4u : 0u) |
                              (advisor.story_gates.campaign_victory_movie ? 8u : 0u)));
    h.u32(static_cast<uint32_t>(advisor.story_gates.planet_flags.size()));
    for (const uint8_t pf : advisor.story_gates.planet_flags) h.u8(pf);

    // 8. Actions & special dialog
    h.u32(actions.graph.size());
    const auto& sd = actions.special_dialog;
    h.u8(sd.open ? 1u : 0u);
    h.u32(sd.kind);
    h.u64(sd.frame);
    h.u32(sd.planet);
    h.u32(sd.planet_id);
    h.u32(sd.hero_id);
    h.u32(sd.hero_type);
    h.u32(static_cast<uint32_t>(sd.black_market.size()));
    for (const auto& bm : sd.black_market) {
        h.u32(bm.item);
        h.f32(bm.price);
        h.u8(bm.purchased ? 1u : 0u);
        h.u32(bm.faction);
    }
    h.u32(static_cast<uint32_t>(sd.sabotage.size()));
    for (const auto& sb : sd.sabotage) {
        h.u32(sb.object);
        h.u32(sb.type);
        h.i32(sb.cost);
    }
    h.u32(sd.hack_target);
    h.u32(sd.hack_target_type);
    h.f32(sd.hack_cost);
    h.u32(static_cast<uint32_t>(sd.slice.size()));
    for (const auto& sl : sd.slice) {
        h.u32(sl.type);
        h.f32(sl.price);
        h.f32(sl.chance);
    }
    h.u32(static_cast<uint32_t>(sd.neutralize.size()));
    for (const auto& nc : sd.neutralize) {
        h.u32(nc.type);
        h.f32(nc.price());
    }
    return h.digest();
}

}  // namespace alamo::render
