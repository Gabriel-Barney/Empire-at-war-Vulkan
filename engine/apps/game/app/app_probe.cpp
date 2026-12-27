// alamo_game host, the App's AppProbe answers (app_probe.hpp) for the smoke script.
#include "game_app.hpp"

#include <windows.h>
// after windows.h
#include <psapi.h>

namespace alamo_game_app {

std::string App::memory_report() const {
    const auto mib = [](uint64_t bytes) { return static_cast<unsigned long long>(bytes >> 20); };
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    (void)GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof pmc);
    HEAP_SUMMARY heap{};
    heap.cb = sizeof heap;
    (void)HeapSummary(GetProcessHeap(), 0, &heap);
    const rhi::MemoryStats gpu = gpu_.alloc.stats();
    char text[200];
    std::snprintf(text, sizeof text, "private %llu MiB, heap %llu of %llu, gpu %llu of %llu", mib(pmc.PrivateUsage),
                  mib(heap.cbAllocated), mib(heap.cbCommitted), mib(gpu.allocation_bytes), mib(gpu.block_bytes));
    return text;
}

const terrain::Terrain* App::land_terrain() const {
    const auto* scene = bview_.scene();
    return scene && !bview_.space() ? &scene->map().terrain : nullptr;
}

ProbeBattleStats App::battle_draw_stats() const {
    const auto& stats = bview_.stats();
    return {stats.corpses, stats.lasers_peak, stats.model_projectiles_peak, stats.decals};
}

std::vector<DrawnUnit> App::drawn_units() const {
    std::vector<DrawnUnit> units;
    units.reserve(bview_.frame().objects.size());
    for (const auto& o : bview_.frame().objects)
        units.push_back({o.id, o.type, o.owner, o.position, o.facing, (o.flags & render::kSnapDying) != 0});
    return units;
}

std::vector<DrawnPlanet> App::drawn_planets() const {
    std::vector<DrawnPlanet> planets;
    for (const auto& p : gview_.frame().planets)
        planets.push_back({p.id, p.type, p.position, (p.flags & render::kGalFogged) != 0});
    return planets;
}

std::optional<Vec3> App::moving_fleet() const {
    for (const auto& fleet : gview_.frame().fleets)
        if (fleet.flags & render::kGalFleetMoving) return fleet.position;
    return std::nullopt;
}

bool App::in_battle() const {
    if (const auto* live = game::live_session_host_ptr(session_ui_.live_sim)) return live->in_battle();  // #2071
    return battle() != nullptr;
}

bool App::unit_moves(objects::ObjectId id) const {
    const auto scene = battle_scene();
    const auto* u = scene ? scene->unit(id) : nullptr;
    return u && u->moves;
}

bool App::unit_fights(objects::ObjectId id) const {
    const auto scene = battle_scene();
    const auto* u = scene ? scene->unit(id) : nullptr;
    return u && u->fights;
}

bool App::hostile(int32_t a, int32_t b) const {
    const auto scene = battle_scene();
    return scene && scene->hostile(a, b);
}

std::vector<ProbeUnit> App::battle_units() const {
    std::vector<ProbeUnit> out;
    if (const auto scene = battle_scene())
        for (const auto& u : scene->units)
            if (u.moves) out.push_back({u.id, u.owner, u.position, u.fights});
    return out;
}

std::optional<sim::BattleStats> App::battle_stats() const {
    const auto scene = battle_scene();
    return scene ? std::optional(scene->stats) : std::nullopt;
}

game::BattleOrderStats App::order_stats() const {
    if (session_) return session_->order_stats();  // an order routes at once, before the next publication
    const auto scene = battle_scene();
    return scene ? scene->orders : game::BattleOrderStats{};
}

std::vector<objects::ObjectId> App::sim_selection() const {
    const auto scene = battle_scene();
    return scene ? scene->selection : std::vector<objects::ObjectId>{};
}

std::vector<objects::ObjectId> App::control_group(uint8_t group) const {
#ifdef ALAMO_GAME_HAVE_UI
    if (const auto pub = bview_.latest_publication())
        if (const auto pv = published_pick_view(*pub); pv && group < pv->control_groups.size())
            return {pv->control_groups[group].begin(), pv->control_groups[group].end()};
#endif
    return {};
}

void App::menu_action(const ui::MenuAction& action) { handle_menu_actions({action}); }

bool App::scroll_list_to(const std::string& dialog, const std::string& control, int32_t row) {
    ui::GuiDialog* d = ui_.gui.find(dialog);
    if (!d) return false;
    ui_.gui.scroll_list_to(*d, control, row);
    return true;
}

bool App::set_selected_row(const std::string& dialog, const std::string& control, int32_t row) {
    ui::GuiDialog* d = ui_.gui.find(dialog);
    ui::GuiControl* c = d ? d->get(control) : nullptr;
    if (!c) return false;
    c->selected = row;
    ui::GuiEvent picked;  // as a player's pick
    picked.kind = ui::GuiEvent::Kind::SelectionChanged;
    picked.dialog = dialog;
    picked.control = control;
    picked.value = row;
    ui::InputFrame raw;
    raw.time = now_s_;
    std::vector<ui::MenuAction> acts;
    ui_.front.update(std::span<const ui::GuiEvent>(&picked, 1), raw, acts);
    handle_menu_actions(acts);
    return true;
}

}  // namespace alamo_game_app
