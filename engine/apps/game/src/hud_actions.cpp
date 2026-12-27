#include "alamo/game/hud_actions.hpp"
#ifdef ALAMO_GAME_HAVE_CONTROLS
#include <algorithm>

#include "alamo/galactic/campaign.hpp"
#include "alamo/render/galactic/galactic_panel_snapshot.hpp"

namespace alamo::game {
namespace {

using namespace ui::hud_act;
namespace hr = host_req;

PlanetIndex planet_row(const galactic::GalacticSim& g, uint32_t planet_id) {
    for (size_t i = 0; i < g.planets().size(); ++i)
        if (g.store().exists(g.planets()[i].object) && static_cast<uint32_t>(g.store().id(g.planets()[i].object)) == planet_id)
            return static_cast<PlanetIndex>(i);
    return kInvalidPlanet;
}

struct Planner {
    const HudActionContext& c;
    HudActionPlan& out;

    void send(commands::EventData e, bool voice = true) { out.commands.push_back({std::move(e), voice}); }
    void ask(HostRequest r) { out.requests.push_back(std::move(r)); }

    void operator()(const ButtonPress& b) {
        using CB = ui::CommandButton;
        const bool left = b.button == ui::Button::Left;
        switch (b.id) {
            case CB::OptionsMenu: ask(hr::OpenPauseMenu{}); return;  // the in-game menu, which pauses the sim
            // #430: c_button00 (0x347360) / 02 (0x347420) flip Attack / Move, arming clears the other four; 01 / 03 / 05
            // flip their toggles (fc3 / fc4 / fc0).
            case CB::AttackToggle: if (c.battle) ask(hr::MoveToggle{ui::MoveToggle::Attack, true}); return;
            case CB::MoveToggle: if (c.battle) ask(hr::MoveToggle{ui::MoveToggle::Move, true}); return;
            case CB::AttackMoveToggle: if (c.battle) ask(hr::MoveToggle{ui::MoveToggle::AttackMove, false}); return;
            case CB::WaypointToggle: if (c.battle) ask(hr::MoveToggle{ui::MoveToggle::Waypoint, false}); return;
            case CB::GuardToggle: if (c.battle) ask(hr::MoveToggle{ui::MoveToggle::GuardMove, false}); return;
            case CB::Stop: if (c.battle && !c.selection.empty()) send(commands::ev::stop()); return;  // as the Stop key
            case CB::Reinforcement: if (c.battle) ask(hr::ToggleReinforcementList{}); return;  // #463: as the Reinforce key
            case CB::MovieMode: if (c.battle) ask(hr::MovieModeButton{}); return;               // TEXT_MOVIE_MODE (#462)
            case CB::Beacon: if (c.battle) ask(hr::BeaconButton{}); return;                     // TEXT_PLACE_BEACON
            case CB::DroidHelp: if (c.battle) ask(hr::OpenDroidLog{}); return;  // the advisor dome, as the Droid Advisor key
            // cu9g t03 (HUD_GAPS §9.4): land = the bombing run (0x346a80 -> 0x2e7950); ui1 t04: space = the special weapon.
            // A disabled button never reaches here (HudButtons swallows the click).
            case CB::SpecialWeapon:
                if (c.battle && left) ask(c.space ? HostRequest{hr::SpaceWeaponToggle{}} : HostRequest{hr::BombingToggle{}});
                return;
            case CB::Bombard: if (c.battle && !c.space && left) ask(hr::BombardToggle{}); return;  // #717 pb_switch (0x2e7bc0)
            case CB::DeathStar: if (c.battle && c.space && left) ask(hr::TswPress{}); return;     // #718 (0x2f4e90)
            case CB::AdvancedPlanetary: ask(hr::TogglePlanetMap{}); return;  // GALACTIC_DIALOGS §4 "Base Layout"
            // ui4 t04 (GALACTIC_PLANET_MAP §1.3): back_button closes the map; b_zoom_adv_map at the close-up zooms out.
            case CB::BackButton: ask(hr::BackOrZoomOut{false}); return;
            case CB::ZoomAdvMap: ask(hr::BackOrZoomOut{true}); return;
            case CB::StoryArc: ask(hr::OpenStorySummary{}); return;  // GALACTIC_DIALOGS §2.1
            case CB::Objectives: if (c.battle) ask(hr::ToggleObjectives{}); return;  // 0x347600 [H], as the Holocron key
            // legacy docs/re/UI.md §2.3: single-player fast mode (wall-clock pacing only).
            case CB::FastForward: if (c.session) ask(hr::ToggleFastForward{}); return;
            case CB::Other: return;
        }
    }
    void operator()(const BeginAbilityTargeting& t) {
        if (c.battle) ask(hr::BeginTargeting{t});
    }
    void operator()(const BeginReinforcement& r) { ask(hr::BeginReinforcement{r.reserve}); }
    void operator()(const RadarCameraJump& j) {
        // ui4 t07 (HUD_GAPS §10.1): the galactic radar jumps the galaxy camera (instant, no planet selection); ignored
        // under the story's SCROLL_LOCK.
        if (c.galactic) {
            if (c.galactic_camera_locked) return;
            // #1048 (g_radar_blip 0x346a10 [H]): a blip click first selects its planet when revealed (0x3de970); the story's
            // LOCK_PLANET_SELECTION is applied by the host after the input (it restores the selection).
            if (j.planet != 0 && c.galactic_panels) {
                if (const auto* pe = c.galactic_panels->planets.find_planet(j.planet); pe && pe->revealed_raw) {
                    ask(hr::SelectPlanet{j.planet});
                    ask(hr::SetSelection{});
                }
            } else if (j.planet != 0 && c.galaxy)
                for (size_t i = 0; i < c.galaxy->planets().size(); ++i) {
                    const galactic::PlanetState& ps = c.galaxy->planets()[i];
                    if (!c.galaxy->store().alive(ps.object) || static_cast<uint32_t>(c.galaxy->store().id(ps.object)) != j.planet) continue;
                    if (c.galaxy->planet_revealed_raw(static_cast<PlanetIndex>(i))) {
                        ask(hr::SelectPlanet{j.planet});
                        ask(hr::SetSelection{});
                    }
                    break;
                }
            ask(hr::CameraLook{true, j.x, j.y});
            ask(hr::RadarClickDone{});  // GALACTIC_PLANET_MAP §8: with the map open, left and entered again
        } else {
            ask(hr::CameraLook{false, j.x, j.y});
        }
    }
    void operator()(const GalacticSelect& s) {
        // A planet fleet button selects its fleet; the land-forces button names the planet: select the planet (no fleet
        // selection).
        if (c.galactic_panels && s.ids.size() == 1) {
            if (c.galactic_panels->planets.find_planet(s.ids.front())) {
                ask(hr::SelectPlanet{s.ids.front()});
                ask(hr::SetSelection{});
                return;
            }
        } else if (c.galaxy && s.ids.size() == 1)
            for (const galactic::PlanetState& ps : c.galaxy->planets())
                if (c.galaxy->store().alive(ps.object) && static_cast<uint32_t>(c.galaxy->store().id(ps.object)) == s.ids.front()) {
                    ask(hr::SelectPlanet{s.ids.front()});
                    ask(hr::SetSelection{});
                    return;
                }
        ask(hr::SetSelection{s.ids});
    }
    void operator()(const PlanetInfo& p) { ask(hr::OpenPlanetInfo{p.planet}); }
    void operator()(const HeroSelect& h) {  // FIXPASS_GALACTIC §2.3 tactical single click: replace the selection
        if (h.hero && c.battle) send(commands::ev::select({h.hero}));
    }
    void operator()(const SabotageTarget& s) {
        if (c.session && !c.panel_preview) ask(hr::Sabotage{s.target});
    }
    void operator()(const CorruptionChoice& k) {
        if (c.session && !c.panel_preview && k.type >= 0 && k.type < 8) ask(hr::Corrupt{static_cast<int8_t>(k.type)});
    }
    void operator()(const PanelClose& p) { ask(hr::ClosePanel{p.shell}); }
    void operator()(const HackConfirm&) {
        if (c.session && !c.panel_preview) ask(hr::Hack{});
    }
    void operator()(const BlackMarketBuy& b) {
        if (c.session && !c.panel_preview) ask(hr::BuyBlackMarket{b.item});
    }
    void operator()(const ResumeGame&) {  // the Game Paused banner's Resume Game (pause_event(false))
        if (c.session && c.pause_requested) ask(hr::TogglePause{});
    }
    void operator()(const BattleBegin&) { ask(hr::AnswerBattle{false}); }  // GALACTIC_DIALOGS §1.5
    void operator()(const BattleAutoResolve&) { ask(hr::AnswerBattle{true}); }
    // §2.2 galactic single click: centre on the hero's planet and select it (the hero's fleet is not selected, no panel
    // opens); double click: zoom in (state 0 / 2) / out (1 / 3).
    void operator()(const HeroFocusPlanet& h) {
        if (!c.galactic || h.planet == 0 || c.controls_locked) return;
        if (c.galactic_panels) {
            const auto* pe = c.galactic_panels->planets.find_planet(h.planet);
            if (!pe) return;
            ask(hr::CameraLook{true, pe->position.x, pe->position.y});
            ask(hr::SelectPlanet{h.planet});
            return;
        }
        if (!c.galaxy) return;
        const PlanetIndex pi = planet_row(*c.galaxy, h.planet);
        if (pi == kInvalidPlanet) return;
        const Vec3 p = c.galaxy->planets()[pi].position;
        ask(hr::CameraLook{true, p.x, p.y});
        ask(hr::SelectPlanet{h.planet});
    }
    void operator()(const HeroZoomPlanet& h) {
        if (!c.galactic || h.planet == 0 || c.controls_locked) return;
        if (c.galactic_panels) {
            if (c.galactic_panels->planets.find_planet(h.planet)) ask(hr::ZoomPlanet{});
            return;
        }
        if (c.galaxy && planet_row(*c.galaxy, h.planet) != kInvalidPlanet) ask(hr::ZoomPlanet{});
    }
    // §2.3 tactical double click: the container, else every own object of the hero's type; then centre on the hero.
    void operator()(const HeroSelectGroup& h) {
        if (!c.battle || !c.view_active || h.hero == 0) return;
        const HudObject* hero = nullptr;
        for (const HudObject& o : c.objects)
            if (o.id == h.hero) hero = &o;
        if (!hero) return;
        std::vector<uint32_t> ids;
        if (h.container != 0 && h.container != commands::kNoObject) {
            ids.push_back(h.container);
        } else {
            for (const HudObject& o : c.objects)
                if (o.type == hero->type && o.owner == c.local_player) ids.push_back(o.id);
        }
        if (!ids.empty()) send(commands::ev::select(ids));
        ask(hr::CameraJump{hero->position});
    }
    void operator()(const TacticalBuy& b) {  // Build_NN: Production {type_index, location = builder}
        if (c.battle && b.builder != 0) send(commands::ev::production(b.type_index, b.builder));
    }
    void operator()(const TacticalCancel& q) {  // tqueueNN: Production {type_index, location, cancel, queue, index}
        if (c.battle) send(commands::ev::production(q.type_index, q.location, true, q.queue, q.index));
    }
    // ui4 t11 (P4_SIM_SYSTEMS §2.7.3): no announcer here - a refused build plays nothing of its own in retail.
    void operator()(const BuildRefused&) { ask(hr::BuildRefused{}); }
    void operator()(const Rename& r) {  // [port: Gabriel] double click on an own organiser pad: the rename prompt
        if ((c.galactic_panels || c.galaxy) && r.object != 0) ask(hr::OpenRename{r.object, r.fleet});
    }
    void operator()(const WingSelect& w) {  // [port: Gabriel] squadron wing button: shift adds, ctrl centres only
        if (w.wing >= 0) ask(hr::SelectWing{static_cast<size_t>(w.wing), w.shift, w.ctrl});
    }
    void operator()(const FleetGroupRename& f) {  // [port: Gabriel] right click on a fleet group tab (#176)
        if (f.group > 0 && c.battle) ask(hr::OpenFleetGroupRename{f.group, f.name});
    }
    // #455: a fleet dropped on its own planet's g_special_ability row -> SpecialAbility kind 1 there; the sim's
    // SpecialDialog then opens the panel.
    void operator()(const FleetAbilityDrop& d) { ask(hr::ActivateSpecialFleet{d.fleet, d.planet}); }
    // [port: Gabriel] #157: the fleet cohesion line, as the O hotkey (space battles only)
    void operator()(const FleetCohesionToggle&) {
        if (c.battle && c.space) ask(hr::ToggleFleetCohesion{});
    }
};

}  // namespace

HudActionPlan plan_hud_action(const ui::HudAction& a, const HudActionContext& c) {
    HudActionPlan out;
    std::visit(Planner{c, out}, a.data);
    return out;
}

}  // namespace alamo::game
#endif
