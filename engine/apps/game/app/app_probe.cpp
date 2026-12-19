// alamo_game host, the App's AppProbe answers (app_probe.hpp) for the smoke script.
#include "game_app.hpp"

namespace alamo_game_app {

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
    const sim::TacticalBattle* b = battle();
    return b && sim::LiveBattleReadView(*b).has_movement(id);
}

bool App::unit_fights(objects::ObjectId id) const {
    const sim::TacticalBattle* b = battle();
    return b && sim::LiveBattleReadView(*b).has_combat_unit(id);
}

bool App::hostile(int32_t a, int32_t b) const {
    const sim::TacticalBattle* tb = battle();
    return tb && sim::LiveBattleReadView(*tb).is_enemy(a, b);
}

std::vector<ProbeUnit> App::battle_units() const {
    std::vector<ProbeUnit> out;
    const sim::TacticalBattle* b = battle();
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    if (!b || !tm) return out;
    const objects::ObjectStore& store = tm->primary();
    const sim::LiveBattleReadView rv(*b);  // #811
    for (const objects::ObjectId id : rv.movement_unit_ids()) {
        const objects::ObjectHandle h = store.find(id);
        if (!store.alive(h)) continue;
        out.push_back({id, store.owner(h), store.position(h), rv.has_combat_unit(id)});
    }
    return out;
}

const sim::BattleStats* App::battle_stats() const {
    const sim::TacticalBattle* b = battle();
    return b ? &sim::LiveBattleReadView(*b).stats() : nullptr;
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
    return true;
}

}  // namespace alamo_game_app
