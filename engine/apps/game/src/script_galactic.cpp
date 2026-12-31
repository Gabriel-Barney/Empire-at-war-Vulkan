#include "alamo/core/log.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "script_steps.hpp"

namespace alamo_game_app::script {

// R2 t03 (ALAMO_SMOKE_ZOOM_LIGHT=1, campaign): zoom onto the first planet and shoot it with the camera settled (the galactic
// light record at its zoomed-in angles / intensity: GalacticView::use_scene blends with camera().zoom_blend()), then zoom
// back out. Presentation only (camera + selection), no command. ALAMO_SMOKE_ZOOM_PLANET=<planet type> (#1027: the
// Coruscant close-up) zooms onto that planet instead when the local player sees it, else notes it and takes the first.
ScriptStep step_zoom_light(std::string file) {
    struct State {
        int phase = 0, wait = 0;
        ScriptStep shot;
    };
    auto st = std::make_shared<State>();
    st->shot = step_shot(std::move(file));
    return {"zoom light", [st](AppProbe& a, ui::InputFrame& f) {
                if (a.screen() != Screen::Galactic) return false;
                if (st->phase == 0) {
                    const std::string want = env_or_empty("ALAMO_SMOKE_ZOOM_PLANET");
                    // The seen planet's type name ("" = fogged or not a planet): a fogged one is a flat wireframe globe.
                    const auto planets = a.drawn_planets();
                    const auto items = a.pick_items();
                    auto seen_type = [&a, &planets](const ui::PickSphere& p) -> std::string {
                        if (p.kind != ui::PickKind::Planet) return {};
                        for (const DrawnPlanet& ps : planets)
                            if (static_cast<uint32_t>(ps.id) == p.id && !ps.fogged)
                                return ps.type < a.data().types.size() ? std::string(a.data().types.name(ps.type)) : std::string("?");
                        return {};
                    };
                    bool any_wanted = false;
                    for (const ui::PickSphere& p : items)
                        any_wanted = any_wanted || (!want.empty() && ascii_iequals(seen_type(p), want));
                    if (!want.empty() && !any_wanted) a.control().notes.push_back("zoom light: " + want + " not seen by the local player, zoomed the first seen planet");
                    for (const ui::PickSphere& p : items) {
                        const std::string type = seen_type(p);
                        if (!type.empty() && (!any_wanted || ascii_iequals(type, want))) {
                            std::printf("script: zoom light onto %s\n", type.c_str());
                            a.select_planet(p.id);
                            a.galactic_camera().set_look_at({p.center.x, p.center.y, 0.0f});
                            a.galactic_camera().zoom_to_planet(p.center, p.radius);
                            st->phase = 1;
                            break;
                        }
                    }
                    return false;
                }
                if (st->phase == 1) {  // settled zoomed in (zoom state 3)
                    if (a.galactic_camera().zoom_state() == 3 && ++st->wait > 5) st->phase = 2;
                    return false;
                }
                if (st->phase == 2) {
                    if (!st->shot.run(a, f)) return false;
                    std::printf("script: zoomed light blend %.2f (planet %u)\n", static_cast<double>(a.galactic_camera().zoom_blend()), a.selected_planet());
                    a.galactic_camera().zoom_out();
                    st->phase = 3;
                    return false;
                }
                if (a.galactic_camera().zoom_state() != 0) return false;
                a.select_planet(0);
                return true;
            }, 3000};
}

// Playtest 3 fleet slots (ALAMO_SMOKE_FLEET_SLOTS=1, campaign): select an own orbiting fleet (shot: every planet's free
// slots as ovals), then drag its map button over a neighbour's slot (shot: the dragged stack, the hovered oval) and
// release it back over its own planet (no order).
ScriptStep step_fleet_slots(std::string sel_file, std::string drag_file) {
    struct State {
        int phase = 0;
        uint32_t fleet = 0;
        PlanetIndex at = kInvalidPlanet, to = kInvalidPlanet;
        ui::Vec2f from{}, dest{};
        ScriptStep shot_sel, shot_drag;
    };
    auto st = std::make_shared<State>();
    st->shot_sel = step_shot(std::move(sel_file));
    st->shot_drag = step_shot(std::move(drag_file));
    return {"fleet slots", [st](AppProbe& a, ui::InputFrame& f) {
                if (st->phase < 0) return true;  // released last frame
                const galactic::GalacticSim* g = a.session() ? a.session()->galaxy() : nullptr;
                if (!g || a.screen() != Screen::Galactic) return false;
                const objects::ObjectStore& store = g->store();
                if (st->phase == 0) {
                    for (const galactic::FleetState& fl : g->fleets()) {
                        if (!fl.alive || fl.owner != a.local_player() || fl.moving || fl.planet == kInvalidPlanet || fl.contents.empty()) continue;
                        for (uint32_t e = g->graph().edge_begin(fl.planet); e < g->graph().edge_end(fl.planet) && st->to == kInvalidPlanet; ++e)
                            if (g->planets()[g->graph().neighbour(e)].is_planet) st->to = g->graph().neighbour(e);
                        if (st->to == kInvalidPlanet) continue;
                        st->fleet = static_cast<uint32_t>(store.id(fl.object));
                        st->at = fl.planet;
                        break;
                    }
                    if (st->fleet == 0) return false;
                    const Vec3 c0 = g->planets()[st->at].position, c1 = g->planets()[st->to].position;
                    a.galactic_camera().set_look_at({0.5f * (c0.x + c1.x), 0.5f * (c0.y + c1.y), 0.0f});
                    ui::HudAction act(ui::hud_act::GalacticSelect{{st->fleet}});
                    a.hud_actions({act});
                    st->phase = 1;
                    return false;
                }
                if (st->phase < 4) {  // camera and HUD catch up
                    ++st->phase;
                    return false;
                }
                if (st->phase == 4) {
                    if (!st->shot_sel.run(a, f)) return false;
                    std::printf("script: fleet %u selected, slots shown %d, empty ovals %u\n", st->fleet,
                                a.ui().galactic_hud.stats().fleet_slots_shown ? 1 : 0, a.ui().galactic_hud.stats().empty_slots);
                    a.clear_selection();
                    st->phase = 5;
                    return false;
                }
                const ui::HudCanvas& cv = a.ui().galactic_hud.canvas();
                if (st->phase == 5) {  // the fleet's map button: the g_planet_fleet hit nearest above its planet
                    const int32_t gpf = a.ui().components.find("g_planet_fleet");
                    const ui::View v = ui::make_view(a.galactic_params(), a.width(), a.height());
                    float px = 0, py = 0, qx = 0, qy = 0;
                    const Vec3 p0 = g->planets()[st->at].position, p1 = g->planets()[st->to].position;
                    if (!ui::project(v, {p0.x, p0.y, p0.z}, px, py) || !ui::project(v, {p1.x, p1.y, p1.z}, qx, qy)) return false;
                    float best = 1e30f;
                    for (const ui::HudHitBox& h : a.ui().galactic_hud.hit_boxes()) {
                        if (h.component != gpf) continue;
                        const ui::Vec2f c = cv.canvas_to_pixel(0.5f * (h.min.x + h.max.x), 0.5f * (h.min.y + h.max.y));
                        const float d = std::hypot(c.x - px, c.y - py);
                        if (d < best) {
                            best = d;
                            st->from = c;
                        }
                    }
                    if (best > 1e29f) return false;
                    const ui::Vec2f at = cv.pixel_to_canvas(qx, qy);  // the neighbour's middle slot (0, Offset.y 47)
                    st->dest = cv.canvas_to_pixel(at.x, at.y + 47.0f);
                    st->phase = 6;
                }
                const uint8_t bit = ui::button_bit(ui::Button::Left);
                const int kMove = 12;
                f.mouse_inside = true;
                const float t = static_cast<float>(std::clamp(st->phase - 6, 0, kMove)) / static_cast<float>(kMove);
                f.mouse_x = static_cast<int32_t>(st->from.x + (st->dest.x - st->from.x) * t);
                f.mouse_y = static_cast<int32_t>(st->from.y + (st->dest.y - st->from.y) * t);
                f.buttons_down = bit;
                if (st->phase == 6) f.buttons_pressed = bit;
                if (st->phase < 6 + kMove + 2) {
                    ++st->phase;
                    return false;
                }
                if (!st->shot_drag.run(a, f)) return false;
                std::printf("script: fleet drag active %d, over slot %d of planet %u, valid %d, empty ovals %u, highlights %u\n",
                            a.ui().galactic_hud.drag().active ? 1 : 0, a.ui().galactic_hud.drag().over_slot,
                            a.ui().galactic_hud.drag().over_slot_planet, a.ui().galactic_hud.drag().valid ? 1 : 0,
                            a.ui().galactic_hud.stats().empty_slots, a.ui().galactic_hud.stats().slot_highlights);
                f.mouse_x = static_cast<int32_t>(st->from.x);  // back over its own planet: no order
                f.mouse_y = static_cast<int32_t>(st->from.y);
                f.buttons_down = 0;
                f.buttons_released = bit;
                st->phase = -1;
                return false;
            },
            3000};
}

// ALAMO_SMOKE_INVADE=1 (opt-in): a land invasion by the local player, as a player's orders. Pick an own planet P with own
// ground units on its surface and an own idle combat fleet in its orbit, next to a hostile planet T with hostile ground
// forces. Launch the units into that fleet (FleetManagement op launch, the orbit fleet), move it to T, answer a space
// conflict there with Auto-Resolve, and once the fleet holds T's orbit order the Invade. `skip` is set when there is no
// such pair or the orbit is not won (the battle steps after it then log done without running).
ScriptStep step_galactic_invade(std::shared_ptr<bool> skip) {
    struct State {
        int phase = 0;
        PlanetIndex from = kInvalidPlanet, target = kInvalidPlanet;
        std::vector<PlanetIndex> tried;  // targets whose orbit was not won (up to 4 tries)
        std::vector<objects::ObjectHandle> units;
        uint32_t fleet = 0xFFFFFFFFu;
        bool departed = false;  // the fleet was seen in flight to T
        int wait = 0;
        int resolving = 0;  // 1 waiting for the result screen, 2 clicking its Continue
        ScriptStep cont;
    };
    auto st = std::make_shared<State>();
    return {"galactic land invasion order", [st, skip](AppProbe& a, ui::InputFrame& f) {
                const galactic::GalacticSim* g = a.session() ? a.session()->galaxy() : nullptr;
                if (!g) return false;
                const objects::ObjectStore& store = g->store();
                const int32_t me = a.local_player();
                const auto id_of = [&store](objects::ObjectHandle h) { return static_cast<uint32_t>(store.id(h)); };
                const auto give_up = [&](const char* why) {
                    std::printf("script: land invasion - %s: skipped\n", why);
                    *skip = true;
                    return true;
                };
                const auto retry = [&](const char* why) {  // another target, while tries are left
                    st->tried.push_back(st->target);
                    if (st->tried.size() >= 4) return give_up(why);
                    std::printf("script: land invasion - %s: another target\n", why);
                    st->phase = 0;
                    st->target = st->from = kInvalidPlanet;
                    st->units.clear();
                    st->departed = false;
                    st->wait = 0;
                    return false;
                };
                // A battle prompt: ours at T (the orbit) or an AI attack elsewhere - both auto-resolved; then the result
                // screen's Continue.
                if (st->resolving == 1) {
                    if (a.battle_end_open() && a.ui().gui.find(ui::dlg::kBattleEnd) && a.screen_text().empty()) st->resolving = 2;
                    else if (++st->wait > 600) st->resolving = 0;  // no result screen came
                    return false;
                }
                if (st->resolving == 2) {
                    if (st->cont.run(a, f)) st->resolving = 0;
                    return false;
                }
                if (a.choice_open()) {
                    const galactic::ConflictInfo* c = a.session()->conflict_head();
                    const bool ours = c && c->attacker == me && c->kind == galactic::ConflictKind::Land && c->planet == st->target;
                    if (ours && st->phase == 3) return true;  // the invasion's own prompt: the next steps take it
                    std::printf("script: land invasion - battle prompt (attacker %d, planet %u): auto-resolved\n", c ? c->attacker : -1,
                                c ? c->planet : 0u);
                    const ui::HudAction act(ui::hud_act::BattleAutoResolve{});
                    a.hud_actions({act});
                    st->resolving = 1;
                    st->wait = 0;
                    st->cont = step_click_control(ui::dlg::kBattleEnd, "IDC_CONTINUE_BUTTON");
                    return false;
                }
                if (a.screen() != Screen::Galactic) return false;
                const auto hostile_ground = [&](PlanetIndex t) {
                    const galactic::PlanetState& p = g->planets()[t];
                    for (const objects::ObjectHandle u : p.surface)
                        if (store.alive(u) && g->is_hostile(store.owner(u), me)) return true;
                    for (const objects::ObjectHandle u : p.structures)
                        if (store.alive(u) && g->is_hostile(store.owner(u), me)) return true;
                    return false;
                };
                const auto orbit_held = [&](PlanetIndex t) {
                    const galactic::PlanetState& p = g->planets()[t];
                    if (p.starbase_level > 0 && store.alive(p.starbase) && g->is_hostile(p.starbase_owner, me)) return false;
                    for (size_t pl = 0; pl < g->players().size(); ++pl)
                        if (g->is_hostile(static_cast<int32_t>(pl), me) && !g->fleets_at(t, static_cast<int32_t>(pl)).empty()) return false;
                    return true;
                };
                const auto combat_fleet_at = [&](PlanetIndex pi) {
                    for (const uint32_t fi : g->fleets_at(pi, me)) {
                        const galactic::FleetState& fl = g->fleets()[fi];
                        if (fl.moving) continue;
                        for (const objects::ObjectHandle m : fl.contents)
                            if (store.alive(m) && g->rules().types[store.type(m)].ai_combat_power > 0.0f && g->rules().types[store.type(m)].hyperspace)
                                return fi;
                    }
                    return galactic::kNoFleet;
                };
                const auto power = [&](objects::ObjectHandle h) {
                    return store.alive(h) ? static_cast<double>(g->rules().types[store.type(h)].ai_combat_power) : 0.0;
                };
                if (st->phase == 0) {
                    // the pair with the largest margin of own orbit power at P over T's hostile orbit power (fleets and
                    // starbase), so the Auto-Resolve that opens the orbit is likely won
                    double best = -1e30;
                    for (PlanetIndex pi = 0; pi < g->planets().size(); ++pi) {
                        const galactic::PlanetState& p = g->planets()[pi];
                        if (!p.is_planet || p.owner != me || combat_fleet_at(pi) == galactic::kNoFleet) continue;
                        std::vector<objects::ObjectHandle> mine;
                        for (const objects::ObjectHandle u : p.surface)
                            if (store.alive(u) && store.owner(u) == me) mine.push_back(u);
                        if (mine.empty()) continue;
                        double own = 0.0;
                        for (const uint32_t fi : g->fleets_at(pi, me))
                            if (!g->fleets()[fi].moving)
                                for (const objects::ObjectHandle m : g->fleets()[fi].contents) own += power(m);
                        for (uint32_t e = g->graph().edge_begin(pi); e < g->graph().edge_end(pi); ++e) {
                            const PlanetIndex t = g->graph().neighbour(e);
                            const galactic::PlanetState& tp = g->planets()[t];
                            if (!tp.is_planet || tp.owner < 0 || !g->is_hostile(tp.owner, me) || !hostile_ground(t) || !g->surface_accessible(t) ||
                                std::find(st->tried.begin(), st->tried.end(), t) != st->tried.end())
                                continue;
                            double enemy = tp.starbase_level > 0 && g->is_hostile(tp.starbase_owner, me) ? power(tp.starbase) : 0.0;
                            for (size_t pl = 0; pl < g->players().size(); ++pl)
                                if (g->is_hostile(static_cast<int32_t>(pl), me))
                                    for (const uint32_t fi : g->fleets_at(t, static_cast<int32_t>(pl)))
                                        for (const objects::ObjectHandle m : g->fleets()[fi].contents) enemy += power(m);
                            if (own - enemy <= best) continue;
                            best = own - enemy;
                            st->from = pi;
                            st->target = t;
                            st->units = mine;
                        }
                    }
                    if (st->target == kInvalidPlanet) return give_up("no own planet with ground units and a combat fleet next to a hostile planet");
                    std::printf("script: land invasion - %zu units from planet %u to planet %u (margin %.0f)\n", st->units.size(), st->from,
                                st->target, best);
                    // every idle fleet at P joins its combat fleet, and the troops launch into it: the whole stack goes
                    const uint32_t main = combat_fleet_at(st->from);
                    const uint32_t main_id = id_of(g->fleets()[main].object);
                    for (const uint32_t fi : g->fleets_at(st->from, me))
                        if (fi != main && !g->fleets()[fi].moving)
                            a.submit_command(galactic::fleet_management_event(galactic::kFleetMerge, main_id, id_of(g->fleets()[fi].object),
                                                                              commands::kNoObject));
                    for (const objects::ObjectHandle u : st->units)
                        a.submit_command(galactic::fleet_management_event(galactic::kFleetLaunch, main_id, commands::kNoObject, id_of(u)));
                    st->phase = 1;
                    st->wait = 0;
                    return false;
                }
                if (st->phase == 1) {  // the launched units in a stationary fleet at P: it moves to T
                    uint32_t fleet = galactic::kNoFleet;
                    for (const objects::ObjectHandle u : st->units)
                        if (store.alive(u) && fleet == galactic::kNoFleet) fleet = g->fleet_containing(u);
                    if (fleet == galactic::kNoFleet || g->fleets()[fleet].moving || g->fleets()[fleet].planet != st->from)
                        return ++st->wait > 600 ? give_up("the units did not launch") : false;
                    commands::EventData ev(commands::EventType::MoveObjectToObject);
                    ev.set("object", id_of(g->fleets()[fleet].object));
                    ev.set("target", id_of(g->planets()[st->target].object));
                    a.submit_command(std::move(ev));
                    st->fleet = fleet;
                    st->phase = 2;
                    st->wait = 0;
                    return false;
                }
                const galactic::FleetState& fl = g->fleets()[st->fleet];
                if (!fl.alive) return retry("the fleet was lost");
                if (st->phase == 2) {  // arrived and holding the orbit: Invade
                    if (fl.moving) st->departed = true;
                    if (fl.moving || fl.planet != st->target) {
                        // stopped somewhere else after leaving (home included): the orbit fight was lost
                        if (!fl.moving && st->departed) return retry("the fleet retreated");
                        return ++st->wait > 6000 ? give_up("the fleet did not arrive") : false;
                    }
                    if (!orbit_held(st->target)) return ++st->wait > 1200 ? retry("the orbit was not won") : false;
                    if (!hostile_ground(st->target)) return give_up("no hostile ground force left");
                    commands::EventData ev(commands::EventType::Invade);
                    ev.set("planet", id_of(g->planets()[st->target].object));
                    a.submit_command(std::move(ev));
                    std::printf("script: land invasion - invade ordered at planet %u (galaxy paused %d)\n", st->target, g->paused() ? 1 : 0);
                    st->phase = 3;
                    st->wait = 0;
                    return false;
                }
                // phase 3: waiting for the prompt. An order refused while the galaxy was held (the battle-pending pause
                // after the orbit fight) is given again, as a player clicks Invade again.
                if (st->wait == 1 && a.session()->battles()) {
                    size_t queued = 0;
                    for (const galactic::ConflictInfo& c : a.session()->battles()->conflicts().land_queue())
                        queued += c.attacker == me && c.planet == st->target ? 1 : 0;
                    std::printf("script: land invasion - land conflicts queued at the target: %zu\n", queued);
                }
                if (++st->wait % 120 == 0 && st->wait <= 600 && !fl.moving && fl.planet == st->target && orbit_held(st->target)) {
                    commands::EventData ev(commands::EventType::Invade);
                    ev.set("planet", id_of(g->planets()[st->target].object));
                    a.submit_command(std::move(ev));
                    std::printf("script: land invasion - invade ordered again (galaxy paused %d)\n", g->paused() ? 1 : 0);
                }
                return st->wait > 600 ? give_up("no invasion prompt") : false;
            },
            30000};
}

// Galactic: pick (human combat fleet, hostile planet with defenders in orbit or a starbase) by BFS hops, select the fleet,
// then right-click the planet.
ScriptStep step_galactic_attack(std::string unit, std::string planet) {
    struct State {
        int phase = 0;
        uint32_t planet = 0;
        std::vector<uint32_t> fleets;
        PlanetIndex fleet_at = kInvalidPlanet, target = kInvalidPlanet;
        ClickState click;
    };
    auto st = std::make_shared<State>();
    return {"galactic attack order", [st, unit = std::move(unit), planet = std::move(planet)](AppProbe& a, ui::InputFrame& f) {
                const galactic::GalacticSim* g = a.session() ? a.session()->galaxy() : nullptr;
                if (!g || a.screen() != Screen::Galactic) return false;
                const objects::ObjectStore& store = g->store();
                const int32_t me = a.local_player();
                if (st->phase == 0) {
                    uint32_t best_hops = 0xFFFFFFFFu;
                    for (const galactic::FleetState& fl : g->fleets()) {
                        if (!fl.alive || fl.owner != me || fl.moving || fl.planet == kInvalidPlanet) continue;
                        bool combat = false, wanted = unit.empty();
                        for (const objects::ObjectHandle m : fl.contents) {
                            if (!store.alive(m)) continue;
                            const galactic::TypeInfo& type = g->rules().types[store.type(m)];
                            combat = combat || (type.ai_combat_power > 0.0f && type.hyperspace);
                            wanted = wanted || ascii_iequals(a.data().types.name(store.type(m)), unit);
                        }
                        if (!combat || !wanted) continue;
                        std::vector<uint32_t> hops(g->planets().size(), 0xFFFFFFFFu);
                        std::deque<PlanetIndex> q{fl.planet};
                        hops[fl.planet] = 0;
                        while (!q.empty()) {
                            const PlanetIndex at = q.front();
                            q.pop_front();
                            const galactic::PlanetState& p = g->planets()[at];
                            const bool defended = p.starbase_level > 0 || !g->fleets_at(at, p.owner).empty();
                            if (at != fl.planet && p.is_planet && p.owner >= 0 && g->is_hostile(p.owner, me) && defended && hops[at] < best_hops &&
                                (planet.empty() || ascii_iequals(g->map().planets.name[at], planet))) {
                                best_hops = hops[at];
                                st->fleets = {static_cast<uint32_t>(store.id(fl.object))};
                                st->fleet_at = fl.planet;
                                st->target = at;
                                st->planet = static_cast<uint32_t>(store.id(p.object));
                            }
                            for (uint32_t e = g->graph().edge_begin(at); e < g->graph().edge_end(at); ++e) {
                                const PlanetIndex nb = g->graph().neighbour(e);
                                if (nb < hops.size() && hops[nb] == 0xFFFFFFFFu) {
                                    hops[nb] = hops[at] + 1;
                                    q.push_back(nb);
                                }
                            }
                        }
                    }
                    if (st->target == kInvalidPlanet) return false;  // nothing to attack yet: wait (the AI moves too)
                    if (!unit.empty()) {
                        st->fleets.clear();
                        for (const size_t at : g->fleets_at(st->fleet_at, me))
                            st->fleets.push_back(static_cast<uint32_t>(store.id(g->fleets()[at].object)));
                    }
                    std::printf("script: fleet %u of %zu at %s attacks %s (%u hops)\n", st->fleets.front(), st->fleets.size(), g->map().planets.name[st->fleet_at].c_str(),
                                g->map().planets.name[st->target].c_str(), best_hops);
                    const Vec3 c = g->planets()[st->fleet_at].position;
                    a.galactic_camera().set_look_at({c.x, c.y, 0.0f});
                    st->phase = 1;
                    return false;
                }
                const ui::View v = ui::make_view(a.galactic_params(), a.width(), a.height());
                if (st->phase == 1 || st->phase == 3) {  // let the camera / frame catch up one frame
                    ++st->phase;
                    if (st->phase == 4) {
                        const Vec3 c = g->planets()[st->target].position;
                        a.galactic_camera().set_look_at({c.x, c.y, 0.0f});
                    }
                    return false;
                }
                if (st->phase == 2) {  // select the fleet: an orbiting fleet is picked through its HUD planet fleet button
                    ui::HudAction act(ui::hud_act::GalacticSelect{st->fleets});  // (GalacticSelect {fleet}); the map picks transit fleets only
                    a.hud_actions({act});
                    st->phase = 3;
                    return false;
                }
                if (st->phase == 4 || st->phase == 5) {  // two frames for the camera move, then right-click the planet
                    ++st->phase;
                    return false;
                }
                const Vec3 p = g->planets()[st->target].position;
                float sx = 0, sy = 0;
                if (!ui::project(v, {p.x, p.y, p.z}, sx, sy)) return false;
                return click_at(st->click, f, static_cast<int32_t>(sx), static_cast<int32_t>(sy), ui::Button::Right);
            },
            30000};
}

// `inner`, except that a battle prompt for a conflict the local player did not start (an AI attack; a pending
// battle holds the galaxy, so a fleet in flight never arrives) is answered Auto-Resolve first and its result screen
// closed with Continue. Thrawn's Revenge's Thrawn_Empire AI attacks within the first galactic minutes; in the vanilla
// smoke no such prompt is open during these steps, so the step runs exactly as `inner` there.
ScriptStep answer_ai_attacks(ScriptStep inner) {
    struct State {
        int phase = 0, wait = 0;
        ScriptStep cont;
    };
    auto st = std::make_shared<State>();
    return {inner.name, [st, run = std::move(inner.run)](AppProbe& a, ui::InputFrame& f) {
                if (st->phase == 0) {
                    const galactic::ConflictInfo* c = a.choice_open() && a.session() ? a.session()->conflict_head() : nullptr;
                    if (!c || c->attacker == a.local_player()) return run(a, f);
                    std::printf("script: battle prompt for an attack by player %d: auto-resolved\n", c->attacker);
                    const ui::HudAction act(ui::hud_act::BattleAutoResolve{});
                    a.hud_actions({act});
                    st->phase = 1;
                    st->wait = 0;
                    st->cont = step_click_control(ui::dlg::kBattleEnd, "IDC_CONTINUE_BUTTON");
                    return false;
                }
                if (st->phase == 1) {
                    if (a.battle_end_open() && a.ui().gui.find(ui::dlg::kBattleEnd) && a.screen_text().empty()) st->phase = 2;
                    else if (++st->wait > 600) st->phase = 0;  // no result screen came: back to the step
                    return false;
                }
                if (st->cont.run(a, f)) st->phase = 0;
                return false;
            },
            inner.timeout_frames + 2400};
}

// Galactic: a plain fleet hop by input, all the way to arrival (playtest "units can't move planet to planet"). An own
// idle fleet and an adjacent planet that is not hostile (no battle); `drag`: left-drag the fleet onto the planet, else
// left-click the fleet and right-click the planet. Fails the run when the order is refused or the fleet never arrives.
ScriptStep step_galactic_move(bool drag) {
    struct State {
        int phase = 0;
        uint32_t fleet = 0, planet = 0;
        PlanetIndex from = kInvalidPlanet, to = kInvalidPlanet;
        objects::ObjectHandle member;  // the fleet may merge into another one on arrival: followed by its first member
        uint64_t refused0 = 0;
        int drag_frame = 0;
        ClickState click;
        int retries = 0;  // #701: fleets lost to an enemy attack before they arrived
    };
    auto st = std::make_shared<State>();
    return {drag ? "galactic move by drag" : "galactic move by click", [st, drag](AppProbe& a, ui::InputFrame& f) {
                const galactic::GalacticSim* g = a.session() ? a.session()->galaxy() : nullptr;
                if (!g || a.screen() != Screen::Galactic) return false;
                const objects::ObjectStore& store = g->store();
                const int32_t me = a.local_player();
                if (st->phase == 0) {
                    for (const galactic::FleetState& fl : g->fleets()) {
                        if (!fl.alive || fl.owner != me || fl.moving || fl.planet == kInvalidPlanet || fl.contents.empty()) continue;
                        bool hyper = true;
                        for (const objects::ObjectHandle m : fl.contents) hyper = hyper && store.alive(m) && g->rules().types[store.type(m)].hyperspace;
                        if (!hyper) continue;
                        for (uint32_t e = g->graph().edge_begin(fl.planet); e < g->graph().edge_end(fl.planet); ++e) {
                            const PlanetIndex nb = g->graph().neighbour(e);
                            const galactic::PlanetState& p = g->planets()[nb];
                            if (!p.is_planet || (p.owner >= 0 && g->is_hostile(p.owner, me))) continue;
                            if (!g->planet_revealed_raw(nb)) continue;  // GRC 1.1: the hop gate (revealed after a pre-step)
                            bool enemies = false;
                            for (const galactic::FleetState& o : g->fleets())
                                enemies = enemies || (o.alive && o.owner >= 0 && o.owner != me && g->is_hostile(o.owner, me) && (o.planet == nb || o.to == nb));
                            if (enemies) continue;
                            st->fleet = static_cast<uint32_t>(store.id(fl.object));
                            st->member = fl.contents.front();
                            st->from = fl.planet;
                            st->to = nb;
                            st->planet = static_cast<uint32_t>(store.id(p.object));
                            break;
                        }
                        if (st->to != kInvalidPlanet) break;
                    }
                    if (st->to == kInvalidPlanet) return false;  // none idle yet: wait
                    std::printf("script: fleet %u moves %s -> %s by %s\n", st->fleet, g->map().planets.name[st->from].c_str(),
                                g->map().planets.name[st->to].c_str(), drag ? "drag" : "click");
                    // Both planets on screen: the camera looks at their midpoint.
                    const Vec3 c0 = g->planets()[st->from].position, c1 = g->planets()[st->to].position;
                    a.galactic_camera().set_look_at({0.5f * (c0.x + c1.x), 0.5f * (c0.y + c1.y), 0.0f});
                    a.clear_selection();
                    st->refused0 = a.refused();
                    st->phase = 1;
                    return false;
                }
                if (st->phase < 3) {  // camera and frame catch up
                    ++st->phase;
                    return false;
                }
                const ui::View v = ui::make_view(a.galactic_params(), a.width(), a.height());
                float px = 0, py = 0;
                if (st->phase == 3 || st->phase == 4) {
                    // The orbiting fleet has no map snapshot (only fleets in transit are drawn): only the target planet
                    // needs a screen position.
                    const Vec3 pp = g->planets()[st->to].position;
                    if (!ui::project(v, {pp.x, pp.y, pp.z}, px, py)) return false;
                    // GALAXY_MAP_PRESENTATION §2: an orbiting fleet is no longer a pick target (only fleets in transit are
                    // drawn); it is selected through its HUD planet fleet button = HudAction GalacticSelect {fleet}.
                    // The smoke issues the button's action directly (no screen position for the button), so the drag
                    // variant ends with the same right-click order as the click variant.
                    if (st->phase == 3) {
                        ui::HudAction act(ui::hud_act::GalacticSelect{{st->fleet}});
                        a.hud_actions({act});
                        st->phase = 4;
                        return false;
                    }
                    if (click_at(st->click, f, static_cast<int32_t>(px), static_cast<int32_t>(py), ui::Button::Right)) st->phase = 5;
                    return false;
                }
                // Order sent: refused -> fail; else wait for the fleet to leave and to orbit the target.
                if (a.refused() != st->refused0) {
                    alamo::log::errorf("script", "galactic move refused (see the submit line)");
                    a.control().notes.push_back("galactic move: order refused");
                    a.control().smoke_ok = false;
                    return true;
                }
                if (!store.alive(st->member)) {
                    // #701: an aggressive mod AI (Age of Legends) can destroy the fleet before it arrives: the step picks
                    // another fleet, up to 3 times, with a note; then it fails.
                    if (st->retries < 3) {
                        const int retries = st->retries + 1;
                        std::printf("script: the moving fleet's unit died: another fleet (retry %d)\n", retries);
                        a.control().notes.push_back("galactic move: fleet " + std::to_string(st->fleet) +
                                                    " was destroyed before it arrived, another fleet moved");
                        *st = State{};
                        st->retries = retries;
                        return false;
                    }
                    alamo::log::errorf("script", "the moving fleet's unit died");
                    a.control().failed = true;
                    return true;
                }
                for (const galactic::FleetState& fl : g->fleets())
                    if (fl.alive && std::find(fl.contents.begin(), fl.contents.end(), st->member) != fl.contents.end()) {
                        if (st->phase == 5 && fl.moving) {
                            std::printf("script: fleet %u left %s\n", st->fleet, g->map().planets.name[st->from].c_str());
                            st->phase = 6;
                        }
                        if (st->phase == 6 && !fl.moving && fl.planet == st->to) {
                            std::printf("script: fleet %u arrived at %s\n", st->fleet, g->map().planets.name[st->to].c_str());
                            return true;
                        }
                    }
                return false;
            },
            6000};
}

}  // namespace alamo_game_app::script
