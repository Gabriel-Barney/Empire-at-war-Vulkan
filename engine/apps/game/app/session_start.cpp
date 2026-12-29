#include "game_render.hpp"
#include "battle_overlays.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "alamo/core/ascii.hpp"
#include "alamo/core/log.hpp"
#include "alamo/galactic/economy.hpp"  // #314 kFramesPerSecond
#include "alamo/core/host_fs.hpp"
#include "alamo/data/values.hpp"
#include "alamo/data/xml.hpp"
#include "alamo/game/mod_check.hpp"  // prebuild_mod_effects
#include "alamo/game/hud_feeds.hpp"
#include "alamo/render/galactic/galactic_view_options.hpp"
#include "alamo/render/pipelines.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/ui/render_bridge.hpp"

namespace alamo::game {

bool BattleView::capture_start_info(const GameSession& session, StartInfo& out, std::string* err) {
    const sim::TacticalBattle* b = session.battle();
    const sim::TacticalMode* tm = session.host().modes().top_tactical();
    if (!b || !tm) {
        if (err) *err = "no battle running";
        return false;
    }
    const sim::LiveBattleReadView view(*b);
    out = {};
    out.local_player = session.local_player();
    out.space = tm->kind() == objects::ModeKind::Space;
    out.standalone = session.spec().kind == SessionKind::Skirmish;
    const sim::StorySession* story = session.host().story();
    out.skirmish_rules = !out.standalone && story && story->tutorial().skirmish_rules;
    out.fleet_groups_option = session.spec().fleet_groups;
    out.terrain_env_count = view.map().info.counts[4];
    out.terrain_type = view.terrain_type();
    out.env_wanted = view.environment_index();
    out.skirmish_map = session.spec().skirmish_map;
    out.skirmish_colors = out.standalone ? session.spec().skirmish.colors : std::vector<uint8_t>{};
    if (const auto* galaxy = session.galaxy()) {
        const auto& rules = galaxy->rules();
        out.neutral_faction = rules.neutral_faction();
        const auto parse_rgba = [](std::string_view text, ui::Rgba8 fallback) {
            ui::Rgba8 c = fallback;
            (void)ui::parse_rgba8(text, c);
            return c;
        };
        if (out.neutral_faction < rules.factions.size()) {
            out.radar_neutral_color = parse_rgba(rules.factions[out.neutral_faction].xml_text("Color"), out.radar_neutral_color);
        }
        const auto& players = galaxy->players();
        out.owner_factions.reserve(players.size());
        out.player_factions.reserve(players.size());
        out.selection_colors.reserve(players.size());
        out.space_selection_blobs.reserve(players.size());
        out.land_selection_blobs.reserve(players.size());
        out.land_garrison_selection_blobs.reserve(players.size());
        for (size_t pi = 0; pi < players.size(); ++pi) {
            const uint32_t fi = players[pi].faction;
            out.owner_factions.push_back(fi);
            if (fi < rules.factions.size()) {
                const galactic::FactionRules& fr = rules.factions[fi];
                out.player_factions.push_back(fr.name);
                out.selection_colors.push_back(parse_rgba(fr.xml_text("Selection_Blob_RGBA"), {255, 255, 255, 255}));
                out.space_selection_blobs.push_back(fr.space_selection_blob);
                out.land_selection_blobs.push_back(fr.land_selection_blob);
                out.land_garrison_selection_blobs.push_back(fr.land_garrison_selection_blob);
                if (static_cast<int32_t>(pi) == out.local_player) {
                    out.local_faction = fr.name;
                    out.faction_icon = space_weapon_faction_icon(fr.name);
                    out.local_drag_color = parse_rgba(fr.xml_text("Color"), out.local_drag_color);
                }
            } else {
                out.player_factions.emplace_back();
                out.selection_colors.push_back({255, 255, 255, 255});
                out.space_selection_blobs.emplace_back();
                out.land_selection_blobs.emplace_back();
                out.land_garrison_selection_blobs.emplace_back();
            }
        }
        if (const auto* req = view.battle_request(); req && req->info.planet < galaxy->planets().size()) {
            out.battle_planet_type = galaxy->planets()[req->info.planet].type;
            if (req->info.planet < galaxy->map().planets.name.size())
                out.battle_planet_map_name = galaxy->map().planets.name[req->info.planet];
        }
    }
    if (out.space) {
        const auto fields = view.space_fields();
        out.space_fields.assign(fields.begin(), fields.end());
        const objects::ObjectStore& st = tm->primary();
        out.space_field_objects.reserve(fields.size());
        for (const tactical::abilities::SpaceField& f : fields) {
            const objects::ObjectHandle h = st.find(static_cast<objects::ObjectId>(f.id));
            if (!st.exists(h)) continue;
            const auto pos = st.position(h);
            out.space_field_objects.push_back({static_cast<int32_t>(f.id), st.type(h), pos.x, pos.y});
        }
    } else {
        out.land_terrain_material = view.map().terrain.material;
        const tactical::movement::PassabilityGrid& grid = view.passability();
        out.land_passability.width = grid.width();
        out.land_passability.height = grid.height();
        const auto eff = grid.effective_values();
        out.land_passability.effective.assign(eff.begin(), eff.end());
    }
    out.map = out.standalone ? session.spec().skirmish_map : view.battle_request()->map;
    out.bounds = tm->bounds();
    out.start_look_at = view.start_look_at(*tm, out.local_player);
    return true;
}

}  // namespace alamo::game
