#include "unit_inspector.hpp"

#include <algorithm>
#include <format>
#include <utility>

#include "alamo/game/world_pick.hpp"
#include "alamo/render/sim_snapshot.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/ui/hud_components.hpp"
#include "alamo/ui/hud_draw.hpp"
#include "alamo/ui/hud_font.hpp"

namespace alamo::game {
namespace {

std::string order_text(const sim::BattleReadView::QueuedOrder& order) {
    using Kind = sim::BattleReadView::QueuedOrder::Kind;
    switch (order.kind) {
        case Kind::Move:
            return std::format("{} to {:.0f}, {:.0f}", order.attack_move ? "Attack move" : "Move", order.x, order.y);
        case Kind::Attack: return std::format("Attack #{}", order.target);
        case Kind::MoveToObject: return std::format("{} to #{}", order.attack_move ? "Attack move" : "Move", order.target);
        case Kind::Ability:
            return order.target != objects::kNoObjectId ? std::format("Ability on #{}", order.target)
                                                        : std::format("Ability at {:.0f}, {:.0f}", order.x, order.y);
    }
    return {};
}

void show_orders(InspectorPanel& panel, const sim::BattleReadView& view, objects::ObjectId leader) {
    const auto id = panel.id;
    const auto own = view.active_orders(id);
    const auto team = leader != id ? view.active_orders(leader) : own;
    const auto& attack = own.attack_target != objects::kNoObjectId ? own : team;
    if (attack.attack_target != objects::kNoObjectId) {
        auto row = std::format("Order  Attack #{}", attack.attack_target);
        if (attack.hardpoint >= 0) row += std::format(" hardpoint {}", attack.hardpoint);
        panel.rows.push_back(std::move(row));
    }
    const auto& pending = own.pending_ability >= 0 ? own : team;
    if (pending.pending_ability >= 0) {
        const auto type = static_cast<uint32_t>(pending.pending_ability);
        auto row = std::format("Pending  {}", tactical::abilities::ability_type_info(type).name);
        if (pending.ability_target != objects::kNoObjectId) row += std::format(" on #{}", pending.ability_target);
        panel.rows.push_back(std::move(row));
    }
    const auto target = view.has_combat_unit(id) ? view.current_target(id) : objects::kNoObjectId;
    if (target == objects::kNoObjectId) panel.rows.push_back("Target  none");
    else panel.rows.push_back(std::format("Target  #{}{}", target, target == attack.attack_target ? "" : " (auto)"));
}

}  // namespace

InspectorPanel capture_inspector(const sim::BattleReadView& view, const render::SimSnapshot& snap,
                                 const render::SnapshotTypeTable& types, objects::ObjectId id, const InspectorDetails& details) {
    InspectorPanel panel;
    panel.id = id;
    if (!id) return panel;
    auto& rows = panel.rows;
    // Render snapshots omit model-less objects, including squad containers.
    const auto* picks = details.picks;
    const auto* pick = picks ? picks->find(static_cast<uint32_t>(id)) : nullptr;
    const auto* obj = snap.find(id);
    if ((!pick && !obj) || (pick && (!pick->alive || pick->is_corpse || pick->is_death_clone)) ||
        (obj && (obj->flags & (render::kSnapDying | render::kSnapDeathClone | render::kSnapCorpse)))) {
        rows.push_back(std::format("Unit #{} is gone", id));
        return panel;
    }
    const auto name = [&](objects::TypeIndex type) {
        return types.valid(type) ? types[type].name : std::format("type {}", type);
    };
    const auto& pos = obj ? obj->position : pick->position;
    rows.push_back(std::format("#{}  {}", id, name(obj ? obj->type : pick->type)));
    rows.push_back(std::format("{}   player {}   frame {}", view.is_space() ? "Space" : "Land",
                               obj ? obj->owner : pick->owner, view.frame()));
    rows.push_back(std::format("Position  {:.0f}, {:.0f}, {:.0f}", pos.x, pos.y, pos.z));
    if (view.has_combat_unit(id)) {
        std::string hp = std::format("Health  {:.0f} / {:.0f}", view.health(id), view.max_health(id));
        if (obj && obj->shield_fraction >= 0) hp += std::format("   Shield  {:.0f}%", obj->shield_fraction * 100);
        rows.push_back(std::move(hp));
    } else if (obj) {
        rows.push_back(std::format("Health  {:.0f}", obj->health));
    }
    const auto team = view.container_of(id);
    const auto leader = team == objects::kNoObjectId ? id : team;
    const auto members = view.members_of(leader);
    if (!members.empty()) {
        const auto* group = snap.find(leader);
        const auto* team_pick = picks ? picks->find(static_cast<uint32_t>(leader)) : nullptr;
        const auto label = group ? name(group->type) : team_pick ? name(team_pick->type) : "";
        rows.push_back(std::format("Team #{}  {}  ({} members)", leader, label, members.size()));
    }
    if (const auto move = view.movement(id)) {
        if (move->has_goal)
            rows.push_back(std::format("Move to {:.0f}, {:.0f}   speed {:.1f}", move->goal.x, move->goal.y, move->speed));
        else
            rows.push_back(move->failed ? "Move failed" : "No move order");
    }
    show_orders(panel, view, leader);
    rows.push_back("AI  " + details.ai);
    rows.push_back("Lua  " + details.script);
    for (uint8_t type = 1; type <= tactical::abilities::kMaxAbilityType; ++type) {
        auto a = view.ability_display(id, type);
        if (!a && leader != id) a = view.ability_display(leader, type);
        if (!a) continue;
        std::string status = a->active ? "active" : a->enabled ? "ready" : "disabled";
        if (a->recharge < 1) status = std::format("{:.0f}% recharged", a->recharge * 100);
        rows.push_back(std::format("{}  {}", tactical::abilities::ability_type_info(type).name, status));
    }
    auto queue = view.queued_orders(id);
    if (queue.empty() && leader != id) queue = view.queued_orders(leader);
    for (size_t i = 0; i < queue.size(); ++i)
        rows.push_back(std::format("Queued {}  {}", i + 1, order_text(queue[i])));
    return panel;
}

void draw_inspector(ui::HudDrawList& dl, const ui::HudCanvas& canvas, ui::FontCache& fonts, const InspectorPanel& panel, bool left) {
    ui::HudTextStyle style;
    style.font = fonts.font("Consolas", 10, canvas.font_height());
    if (style.font < 0) return;
    const float line = static_cast<float>(std::max(12, fonts.metrics(style.font).line_height));
    const float pad = line * 0.6f;
    const float width = static_cast<float>(canvas.screen_width);
    const float height = static_cast<float>(canvas.screen_height);
    const float x = left ? pad : width * 0.55f;
    const float y = height * 0.09f;
    const float right = left ? width * 0.45f : width - pad;
    const float bottom = height * 0.84f;
    const int glyph = std::max(1, fonts.measure(style.font, U"0"));
    const auto columns = static_cast<size_t>(std::max(1.0f, (right - x - 2 * pad) / static_cast<float>(glyph)));
    std::vector<std::u32string> lines;
    for (const auto& row : panel.rows) {
        auto text = ui::utf8_to_utf32(row);
        for (size_t pos = 0; pos < text.size(); pos += columns) {
            if (y + 2 * pad + static_cast<float>(lines.size() + 1) * line > bottom) {
                if (!lines.empty()) lines.back() = U"...";
                break;
            }
            lines.push_back(text.substr(pos, columns));
        }
    }
    if (lines.empty()) lines.push_back(U"Inspector  |  Click a unit");
    ui::HudQuad bg;
    bg.min = canvas.pixel_to_canvas(x, y + 2 * pad + static_cast<float>(lines.size()) * line);
    bg.max = canvas.pixel_to_canvas(right, y);
    bg.color = {8, 14, 23, 230};
    dl.add(ui::kHudLayers - 1, ui::HudList::Alpha, bg);
    for (size_t i = 0; i < lines.size(); ++i) {
        style.color = i == 0 ? ui::Rgba8{115, 240, 214, 255} : ui::Rgba8{211, 225, 242, 255};
        const auto pos = canvas.pixel_to_canvas(x + pad, y + pad + static_cast<float>(i) * line);
        ui::add_text(dl, ui::kHudLayers - 1, ui::HudList::Text, fonts, canvas, lines[i], pos, style);
    }
}

}  // namespace alamo::game
