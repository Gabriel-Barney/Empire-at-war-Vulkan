#include "alamo/game/galactic_panel_capture.hpp"
#ifdef ALAMO_GAME_HAVE_CONTROLS

#include <algorithm>
#include <atomic>
#include <vector>

#include "alamo/galactic/campaign.hpp"
#include "alamo/sim/campaign_missions.hpp"

namespace alamo::game {

#ifdef ALAMO_DEV_TOOLS
static std::atomic<uint64_t> panel_captures{0};

uint64_t galactic_panel_capture_count() {
    return panel_captures.load(std::memory_order_relaxed);
}
#endif

bool capture_galactic_session_panels(const GameSession& session, const GalacticSessionCaptureInputs& in,
                                     render::GalacticPanelSnapshot& out) {
    const galactic::GalacticSim* g = session.galaxy();
    if (!g) {
        out = {};
        return false;
    }
    render::GalacticPanelCaptureContext ctx;
    ctx.tick = session.host().frame();
    ctx.local_player = session.local_player();
    ctx.simplified_colors = in.simplified_colors;
    ctx.battle_choice_pending = session.battle_choice_pending();
    ctx.ships_per_stack = in.data ? static_cast<uint32_t>(std::max(1, in.data->db.constants().get_int("Ships_Per_Stack", 5))) : 5u;
    ctx.preview_kind = in.preview_kind;
    ctx.preview_planet_id = in.preview_planet_id;
    ctx.conflicts = session.battles() ? &session.battles()->conflicts() : nullptr;
    ctx.object_types = in.data ? &in.data->types : nullptr;
    if (!in.hud_types.empty()) {
        ctx.type_icon = [ht = in.hud_types](uint32_t t) {
            return t < ht.size() ? ht[t].icon_name : std::string();
        };
    }
    ctx.faction_color = in.faction_color;
    ctx.corrupt_side_color = in.corrupt_side_color;
    ctx.autoresolve_locked = [&session](PlanetIndex planet, bool land) { return session.autoresolve_locked(planet, land); };

    std::vector<galactic::SliceEntry> slice;
    if (const SpecialDialog* dlg = session.special_dialog()) {
        ctx.special_dialog.open = true;
        ctx.special_dialog.kind = dlg->kind;
        ctx.special_dialog.frame = dlg->frame;
        ctx.special_dialog.planet = dlg->planet;
        ctx.special_dialog.planet_id = dlg->planet_id;
        ctx.special_dialog.hero_id = dlg->hero_id;
        ctx.special_dialog.respawn_seconds = dlg->respawn_seconds;
        ctx.special_dialog.neutralize_rows = session.neutralize_rows();
        if (dlg->kind == galactic::kSpecialSlice) {
            slice = slice_rows(*g, ctx.local_player, dlg->planet, dlg->hero_id);
            ctx.special_dialog.slice_rows = slice;
        }
    }
    if (const sim::CampaignMissions::LinkedRecord* lr = session.linked_banner_record()) {
        ctx.linked_banner.up = ctx.linked_banner.pending = true;
        ctx.linked_banner.planet = lr->planet;
        ctx.linked_banner.land = lr->kind == galactic::ConflictKind::Land;
        ctx.linked_banner.map = lr->map;
    } else if (session.battles() && session.battles()->missions().linked_banner_up()) {
        ctx.linked_banner.up = true;
    }
    render::build_galactic_panel_snapshot(*g, ctx, out);
#ifdef ALAMO_DEV_TOOLS
    panel_captures.fetch_add(1, std::memory_order_relaxed);
#endif
    return true;
}

}  // namespace alamo::game
#endif
