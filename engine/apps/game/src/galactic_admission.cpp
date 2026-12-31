#include "alamo/game/galactic_admission.hpp"
#ifdef ALAMO_GAME_HAVE_CONTROLS

#include <cmath>
#include <utility>

#include "alamo/galactic/special_systems.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/campaign_missions.hpp"

namespace alamo::game {

namespace {

bool valid_obj(uint32_t id) noexcept { return id != 0 && id != commands::kNoObject; }

}  // namespace

std::optional<GalacticObjectInfo> galactic_find_object(const render::GalacticPanelSnapshot& snap,
                                                       uint32_t object_id) noexcept {
    if (!valid_obj(object_id)) return std::nullopt;
    for (const auto& fl : snap.fleets.fleets) {
        if (fl.id == object_id)
            return GalacticObjectInfo{fl.id, fl.handle_slot, fl.handle_gen, fl.type, fl.owner, fl.name};
        for (const auto& m : fl.members) {
            if (m.id == object_id)
                return GalacticObjectInfo{m.id, m.handle_slot, m.handle_gen, m.type, m.owner, m.name};
        }
    }
    for (const auto& p : snap.planets.planets) {
        if (p.id == object_id)
            return GalacticObjectInfo{p.id, p.handle_slot, p.handle_gen, p.type, p.owner, p.row_name};
        for (const auto& s : p.structures) {
            if (s.id == object_id)
                return GalacticObjectInfo{s.id, s.handle_slot, s.handle_gen, s.type, s.owner, {}};
        }
        for (const auto& u : p.surface) {
            if (u.id == object_id)
                return GalacticObjectInfo{u.id, u.handle_slot, u.handle_gen, u.type, u.owner, {}};
        }
    }
    return std::nullopt;
}

bool galactic_move_target_revealed(const render::GalacticPanelSnapshot& snap, uint32_t planet_id) noexcept {
    if (snap.local_player == galactic::kNoPlayer) return true;
    if (const auto* pe = snap.planets.find_planet(planet_id); pe && pe->is_planet) return pe->revealed_raw;
    return true;
}

std::vector<PlanetIndex> galactic_drag_route_preview(const render::GalacticPanelSnapshot& snap, uint32_t fleet_id,
                                                     uint32_t target_planet_id) {
    const PlanetIndex target = snap.planets.find_row(target_planet_id);
    if (target == kInvalidPlanet) return {};
    return render::galactic_panel_drag_route(snap, fleet_id, target);
}

std::vector<commands::EventData> galactic_slot0_consolidation(const render::GalacticPanelSnapshot& snap,
                                                              int32_t player, uint32_t planet_id) {
    std::vector<commands::EventData> out;
    if (player < 0) return out;
    const auto* pe = snap.planets.find_planet(planet_id);
    if (!pe) return out;
    uint32_t first = commands::kNoObject;
    for (const uint32_t fid : pe->orbit_fleet_ids) {
        const auto* fl = snap.fleets.find_fleet(fid);
        if (!fl || fl->moving || fl->slot != 0 || fl->owner != player) continue;
        if (first == commands::kNoObject) first = fl->id;
        else out.push_back(commands::fleet_management_event(commands::kFleetMerge, first, fl->id, commands::kNoObject));
    }
    return out;
}

std::span<const std::string_view> garrison_story_events(const commands::EventData& ev) {
    static constexpr std::string_view kEvents[] = {"land_to_space", "merge_fleets"};
    if (ev.type() != commands::EventType::FleetManagement || valid_obj(ev.u("unit")) || valid_obj(ev.u("fleet"))) return {};
    if (ev.u("op") == commands::kFleetLaunch) return kEvents;
    if (ev.u("op") == commands::kFleetMoveNew) return std::span(kEvents).first(1);
    return {};
}

std::vector<uint32_t> galactic_authoritative_selection(const render::GalacticPanelSnapshot& snap,
                                                       std::span<const uint32_t> current) {
    std::vector<uint32_t> out;
    out.reserve(current.size());
    for (const uint32_t id : current) {
        const auto info = galactic_find_object(snap, id);
        if (!info) continue;
        if (snap.local_player >= 0 && info->owner != snap.local_player) continue;
        out.push_back(id);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::optional<StableObjectRef> galactic_stable_ref(const render::GalacticPanelSnapshot& snap, uint32_t object_id,
                                                   bool check_owner) noexcept {
    const auto info = galactic_find_object(snap, object_id);
    if (!info) return std::nullopt;
    StableObjectRef ref;
    ref.id = static_cast<objects::ObjectId>(info->id);
    ref.slot = info->handle_slot;
    ref.creation_gen = info->handle_gen;
    ref.type = info->type == galactic::kNoIndex ? objects::kNone : static_cast<objects::TypeIndex>(info->type);
    ref.expected_owner = check_owner ? info->owner : StableObjectRef::kOwnerUnchecked;
    return ref;
}

GalacticStableRefs galactic_stable_refs_for(const render::GalacticPanelSnapshot& snap,
                                            const commands::EventData& ev) noexcept {
    GalacticStableRefs out;
    using T = commands::EventType;
    switch (ev.type()) {
        case T::MoveObjectToObject: {
            const uint32_t obj = ev.u("object");
            const uint32_t tgt = ev.u("target");
            if (valid_obj(obj)) out.actor = galactic_stable_ref(snap, obj, true);
            if (valid_obj(tgt)) out.target = galactic_stable_ref(snap, tgt, true);
            break;
        }
        case T::MoveToObject: {
            const uint32_t tgt = ev.u("target");
            if (valid_obj(tgt)) out.target = galactic_stable_ref(snap, tgt, true);
            break;
        }
        case T::Production: {
            const uint32_t loc = ev.u("location");
            if (valid_obj(loc)) out.target = galactic_stable_ref(snap, loc, true);
            break;
        }
        case T::Invade: {
            const uint32_t planet = ev.u("planet");
            if (valid_obj(planet)) out.target = galactic_stable_ref(snap, planet, true);
            const auto& units = ev.ids("units");
            if (!units.empty() && valid_obj(units.front())) out.actor = galactic_stable_ref(snap, units.front(), true);
            break;
        }
        case T::FleetManagement: {
            const uint32_t fleet = ev.u("fleet");
            const uint32_t unit = ev.u("unit");
            const uint32_t target = ev.u("target");
            if (valid_obj(fleet)) out.actor = galactic_stable_ref(snap, fleet, true);
            else if (valid_obj(unit)) out.actor = galactic_stable_ref(snap, unit, true);
            if (valid_obj(target)) out.target = galactic_stable_ref(snap, target, true);
            break;
        }
        case T::GalacticSell:
        case T::SetGUIIndex:
        case T::SetMarkerID: {
            const uint32_t obj = ev.u("object");
            if (valid_obj(obj)) out.actor = galactic_stable_ref(snap, obj, true);
            break;
        }
        case T::Select: {
            const auto& ids = ev.ids("ids");
            if (ids.size() == 1 && valid_obj(ids[0])) out.actor = galactic_stable_ref(snap, ids[0], true);
            break;
        }
        case T::PortExtension: {
            if (ev.u("subtype") == commands::kRenameSubtype) {
                commands::ObjectId id = commands::kNoObject;
                std::string name;
                if (commands::read_rename_event(ev, id, name) && valid_obj(id))
                    out.actor = galactic_stable_ref(snap, id, true);
            }
            break;
        }
        default: break;
    }
    return out;
}

AdmissionRequest build_galactic_order_request(const render::GalacticPanelSnapshot* snap, uint64_t session_gen,
                                              uint64_t mode_instance, commands::EventData ev,
                                              std::optional<StableObjectRef> explicit_target,
                                              uint32_t rename_object, std::string rename_name) {
    AdmissionRequest req;
    req.session_generation = session_gen;
    req.mode_instance = mode_instance;
    req.is_control = false;
    if (ev.type() == commands::EventType::Select) req.predicted_selection = ev.ids("ids");
    if (snap) {
        const GalacticStableRefs refs = galactic_stable_refs_for(*snap, ev);
        req.actor_ref = refs.actor;
        req.target_ref = explicit_target ? explicit_target : refs.target;
    } else {
        req.target_ref = explicit_target;
    }
    req.event = std::move(ev);
    req.rename_object = rename_object;
    req.rename_name = std::move(rename_name);
    return req;
}

std::optional<AdmissionRequest> build_galactic_special_request(const render::GalacticPanelSnapshot& snap,
                                                               const GalacticSpecialAction& action,
                                                               uint64_t session_gen, uint64_t mode_instance) {
    const auto& sd = snap.actions.special_dialog;
    AdmissionRequest req;
    req.session_generation = session_gen;
    req.mode_instance = mode_instance;
    req.is_control = false;

    using K = GalacticSpecialActionKind;
    switch (action.kind) {
        case K::ActivateFleet: {
            if (!valid_obj(action.unit_or_fleet_id) || !valid_obj(action.planet_id)) return std::nullopt;
            req.event = galactic::special_activate_event(action.planet_id, action.unit_or_fleet_id);
            req.actor_ref = galactic_stable_ref(snap, action.unit_or_fleet_id, true);
            req.target_ref = galactic_stable_ref(snap, action.planet_id, true);
            return req;
        }
        case K::BlackMarket: {
            if (!sd.open || sd.kind != galactic::kSpecialBlackMarket) return std::nullopt;
            for (const auto& o : sd.black_market) {
                if (o.item != action.item_or_type) continue;
                const galactic::BlackMarketOffer raw{o.item, o.price, o.purchased};
                if (!black_market_row_enabled(raw, snap.economy.local_credits)) return std::nullopt;
                req.event = galactic::black_market_purchase_event(sd.planet_id, sd.hero_id, o.name_crc, o.price,
                                                                  sd.respawn_seconds);
                req.story_buy_black_market_item = o.name;
                req.expected_special_dialog_kind = galactic::kSpecialBlackMarket;
                req.expected_special_dialog_frame = sd.frame;
                req.close_special_dialog_on_schedule = true;
                if (valid_obj(sd.hero_id)) req.actor_ref = galactic_stable_ref(snap, sd.hero_id, true);
                if (valid_obj(sd.planet_id)) req.target_ref = galactic_stable_ref(snap, sd.planet_id, true);
                return req;
            }
            return std::nullopt;
        }
        case K::Sabotage: {
            if (!sd.open || sd.kind != galactic::kSpecialSabotage) return std::nullopt;
            for (const auto& t : sd.sabotage) {
                if (t.object != action.target_id || t.cost < 1) continue;
                req.event = galactic::sabotage_structure_event(sd.planet_id, sd.hero_id, action.target_id,
                                                               static_cast<float>(t.cost), 0.0f);
                req.expected_special_dialog_kind = galactic::kSpecialSabotage;
                req.expected_special_dialog_frame = sd.frame;
                req.close_special_dialog_on_schedule = true;
                if (valid_obj(sd.hero_id)) req.actor_ref = galactic_stable_ref(snap, sd.hero_id, true);
                if (valid_obj(action.target_id)) req.target_ref = galactic_stable_ref(snap, action.target_id, true);
                return req;
            }
            return std::nullopt;
        }
        case K::Hack: {
            if (!sd.open || sd.kind != galactic::kSpecialHack) return std::nullopt;
            req.event = galactic::hack_super_weapon_event(sd.planet_id, sd.hero_id, sd.hack_cost);
            req.expected_special_dialog_kind = galactic::kSpecialHack;
            req.expected_special_dialog_frame = sd.frame;
            req.close_special_dialog_on_schedule = true;
            if (valid_obj(sd.hero_id)) req.actor_ref = galactic_stable_ref(snap, sd.hero_id, true);
            if (valid_obj(sd.planet_id)) req.target_ref = galactic_stable_ref(snap, sd.planet_id, true);
            return req;
        }
        case K::Corrupt: {
            if (!sd.open || sd.kind != galactic::kSpecialCorruption || action.corruption_type < 0 ||
                action.corruption_type >= 8)
                return std::nullopt;
            req.event = sim::corruption_command(sd.hero_id, sd.planet_id, action.corruption_type);
            req.expected_special_dialog_kind = galactic::kSpecialCorruption;
            req.expected_special_dialog_frame = sd.frame;
            req.close_special_dialog_on_schedule = true;
            if (valid_obj(sd.hero_id)) req.actor_ref = galactic_stable_ref(snap, sd.hero_id, true);
            if (valid_obj(sd.planet_id)) req.target_ref = galactic_stable_ref(snap, sd.planet_id, true);
            return req;
        }
        case K::Slice: {
            if (!sd.open || sd.kind != galactic::kSpecialSlice) return std::nullopt;
            for (const galactic::SliceEntry& e : sd.slice) {
                if (e.type != action.item_or_type) continue;
                req.event = galactic::slice_event(sd.planet_id, sd.hero_id, e.type, e.price, e.chance,
                                                  sd.respawn_seconds, sd.slice.size() == 1);
                req.expected_special_dialog_kind = galactic::kSpecialSlice;
                req.expected_special_dialog_frame = sd.frame;
                req.close_special_dialog_on_schedule = true;
                if (valid_obj(sd.hero_id)) req.actor_ref = galactic_stable_ref(snap, sd.hero_id, true);
                if (valid_obj(sd.planet_id)) req.target_ref = galactic_stable_ref(snap, sd.planet_id, true);
                return req;
            }
            return std::nullopt;
        }
        case K::Neutralize: {
            if (!sd.open || sd.kind != galactic::kSpecialNeutralize || action.row >= sd.neutralize.size())
                return std::nullopt;
            const galactic::NeutralizeCandidate& cand = sd.neutralize[action.row];
            if (!neutralize_row_enabled(cand, snap.economy.local_credits)) return std::nullopt;
            req.event = galactic::neutralize_hero_event(sd.planet_id, sd.hero_id, cand);
            req.expected_special_dialog_kind = galactic::kSpecialNeutralize;
            req.expected_special_dialog_frame = sd.frame;
            req.close_special_dialog_on_schedule = true;
            if (valid_obj(sd.hero_id)) req.actor_ref = galactic_stable_ref(snap, sd.hero_id, true);
            if (valid_obj(sd.planet_id)) req.target_ref = galactic_stable_ref(snap, sd.planet_id, true);
            return req;
        }
        case K::BattleChoice: {
            if (!snap.advisor.prompt.pending || snap.advisor.prompt.linked) return std::nullopt;
            req.event = battle_choice_event(action.battle_choice);
            req.require_battle_choice_pending = true;
            req.battle_choice_value = static_cast<uint8_t>(action.battle_choice);
            if (const auto* pe = snap.planets.at(snap.advisor.prompt.planet); pe && valid_obj(pe->id))
                req.target_ref = galactic_stable_ref(snap, pe->id, true);
            return req;
        }
        case K::BeginLinked: {
            if (!snap.advisor.prompt.pending || !snap.advisor.prompt.linked) return std::nullopt;
            commands::EventData ev(commands::EventType::ResumeGame);
            ev.set("flag", 0u);
            req.event = std::move(ev);
            req.is_begin_linked = true;
            return req;
        }
    }
    return std::nullopt;
}

}  // namespace alamo::game
#endif
