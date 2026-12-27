#include "alamo/game/galactic_panels.hpp"

#include <algorithm>
#include <utility>

namespace alamo::game {

GalacticPanels::DragCue GalacticPanels::drag_cue(bool active, bool issued_order) {
    if (active == dragging_) return DragCue::None;
    dragging_ = active;
    if (active) return DragCue::Start;
    return issued_order ? DragCue::Drop : DragCue::None;
}

// #926: the drop selects the fleet locally before the organiser follows it.
// The synced selection and move follow the translator's orders in this frame.
std::vector<commands::EventData> GalacticPanels::world_orders(ui::OrderTranslator& orders, const GalacticPick& pick) {
    std::vector<commands::EventData> out;
    for (ui::UiOrder& order : orders.take_orders()) out.push_back(std::move(order.event));
    if (pick.drag_move) {
        const auto [fleet, planet] = *pick.drag_move;
        orders.set_selection({fleet});
        out.push_back(commands::ev::select({fleet}));
        out.push_back(commands::ev::move_object_to_object(fleet, planet));
    }
    return out;
}

// 0x3da30: keep the preview while the fleet and target planet stay the same.
std::span<const PlanetIndex> GalacticPanels::drag_route(const galactic::GalacticSim& galaxy, int32_t player, uint32_t fleet,
                                                       uint32_t target, PlanetIndex row) {
    if (fleet != route_fleet_ || target != route_target_) {
        route_fleet_ = fleet;
        route_target_ = target;
        route_ = fleet_drag_route(galaxy, player, fleet, row);
    }
    return route_;
}

std::span<const PlanetIndex> GalacticPanels::drag_route(const render::GalacticPanelSnapshot& snap, uint32_t fleet,
                                                       uint32_t target, PlanetIndex row) {
    if (fleet != route_fleet_ || target != route_target_) {
        route_fleet_ = fleet;
        route_target_ = target;
        route_ = render::galactic_panel_drag_route(snap, fleet, row);
    }
    return route_;
}

void GalacticPanels::pending_rename(uint32_t id, uint64_t tick, std::string name) {
    pending_renames_[id] = {kNoRequestId, true, tick, std::move(name)};
}

void GalacticPanels::pending_rename_request(RequestId req_id, uint32_t id, std::string name) {
    if (req_id == kNoRequestId) return;
    pending_renames_[id] = {req_id, false, 0, std::move(name)};
}

void GalacticPanels::on_rename_ack(const AdmissionAck& ack) {
    if (ack.id == kNoRequestId || ack.rename_object == 0) return;
    const auto it = pending_renames_.find(ack.rename_object);
    if (it == pending_renames_.end() || it->second.request_id != ack.id) return;
    if (ack.stage == AckStage::Scheduled) {
        it->second.scheduled = true;
        it->second.tick = ack.effect_tick;
    } else if (ack.stage == AckStage::Refused) {
        pending_renames_.erase(it);
    }
}

void GalacticPanels::expire_renames(uint64_t frame) {
    std::erase_if(pending_renames_, [frame](const auto& entry) { return entry.second.scheduled && entry.second.tick <= frame; });
}

std::optional<std::string_view> GalacticPanels::pending_name(uint32_t object_id) const {
    if (object_id != 0)
        if (auto pending = pending_renames_.find(object_id); pending != pending_renames_.end()) return pending->second.name;
    return std::nullopt;
}

std::string_view GalacticPanels::displayed_object_name(const galactic::GalacticSim& g, objects::ObjectHandle object) const {
    if (g.store().alive(object))
        if (const auto name = pending_name(static_cast<uint32_t>(g.store().id(object)))) return *name;
    return g.object_name(object);
}

std::string_view GalacticPanels::displayed_object_name(uint32_t object_id, std::string_view fallback_name) const {
    return pending_name(object_id).value_or(fallback_name);
}

void GalacticPanels::build_special(const ui::PanelFrame& frame, uint32_t kind, uint32_t planet_id, const SpecialPanelData& pd) {
    const auto frame_of = [&](ui::PanelFrame& dst, uint32_t panel) {
        dst = frame;
        dst.open = kind == panel;
    };
    ui::BlackMarketFrame mf;
    frame_of(mf, galactic::kSpecialBlackMarket);
    mf.planet = planet_id;
    mf.title = pd.title;
    mf.subtitle = pd.subtitle;
    mf.tech_label = pd.market_tech;
    mf.slots_label = pd.market_slots;
    mf.purchased_label = pd.market_purchased;
    mf.items = pd.market;
    market.build(mf);
    ui::SabotageFrame sf;
    frame_of(sf, galactic::kSpecialSabotage);
    sf.planet = planet_id;
    sf.subtitle = pd.sabotage_building;  // #318: bm_title stays empty
    sf.steal_text = pd.sabotage_description;
    sf.targets = pd.sabotage;
    sabotage.build(sf);
    ui::CorruptionFrame cf;
    frame_of(cf, galactic::kSpecialCorruption);
    cf.planet = planet_id;
    cf.planet_title = pd.title;        // #318 (0x1403c6eb0 [H]): TEXT_CORRUPTION_TITLE, then the planet's name
    cf.planet_subtitle = pd.subtitle;  // the defiler lines stay empty in choice mode
    cf.requirement_label = pd.corruption_requirement;
    cf.options = pd.corruption;  // P4 host: requirement n/m rows, enabled by corruption_requirements (all four checks)
    corrupt_tips.clear();
    for (const ui::CorruptionOption& o : pd.corruption) corrupt_tips.push_back(o.tooltip);
    corruption.build(cf);
    ui::HackFrame kf;
    frame_of(kf, galactic::kSpecialHack);
    kf.planet = planet_id;
    kf.target = pd.hack_target;
    kf.title = pd.title;
    kf.cost = pd.hack_cost;
    kf.lines = pd.hack_lines;
    kf.enabled = pd.hack_enabled;
    hack.build(kf);
}

}  // namespace alamo::game
