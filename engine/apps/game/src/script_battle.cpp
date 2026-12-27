#include "alamo/core/log.hpp"
#include "script_steps.hpp"

#include <algorithm>
#include <chrono>
#include <optional>

namespace alamo_game_app::script {

constexpr int kNoEnemyFrames = 450;

std::pair<int32_t, int32_t> free_ground_pixel(AppProbe& a);

// Battle: control group 1 = the selection (Ctrl+1), then '1' twice within a second: the recall plus the camera jump to the
// group's centroid (SimHost::control_group through CameraFocus::group).
// [port: Gabriel] fleet groups (--fleet-groups only, #174): N makes a group of the selection, Y locks it; the selected-unit
// bar then shows the group's framed run under its header tab (checked, and shot as <prefix>_fleet_groups.png).

void add_fleet_group_steps(std::vector<ScriptStep>& s, const std::string& prefix) {
    const auto press = [](const char* name, char key) {
        return ScriptStep{name, [key, n = 0](AppProbe&, ui::InputFrame& f) mutable {
                              if (++n == 2) {
                                  f.keys_down.set(ui::vk::key(key));
                                  f.keys_pressed.set(ui::vk::key(key));
                              }
                              return n > 4;
                          },
                          100};
    };
    const auto own_group = [](AppProbe& a) -> const sim::FleetGroup* {
        const auto b = sim::live_battle_view(a.battle());
        if (!b) return nullptr;
        for (const sim::FleetGroup& g : b->fleet_groups())
            if (static_cast<int32_t>(g.owner) == a.local_player()) return &g;
        return nullptr;
    };
    // TR's entry cinematic can still hide the bar after the selection command drains.
    s.push_back(step_wait("selected-unit panel visible", [](AppProbe& a) { return a.ui().tactical_hud.stats().panel_slots > 0; }, 1500));
    s.push_back(press("make a fleet group (N)", 'N'));
    s.push_back(step_wait("fleet group made", [own_group](AppProbe& a) { return own_group(a) != nullptr; }, 300));
    s.push_back(press("lock the fleet group (Y)", 'Y'));
    s.push_back(step_wait("fleet group locked", [own_group](AppProbe& a) {
        const sim::FleetGroup* g = own_group(a);
        return g && g->locked;
    }, 300));
    s.push_back(step_ticks("bar shows the group", 5));
    s.push_back({"fleet group tab drawn", [](AppProbe& a, ui::InputFrame&) {
                     const uint32_t tabs = a.ui().tactical_hud.stats().fleet_tabs;
                     std::printf("script: fleet groups: %u header tab(s) in the selected-unit bar\n", tabs);
                     if (tabs == 0) {
                         alamo::log::errorf("script", "no fleet group tab in the selected-unit bar");
                         a.control().failed = true;
                     }
                     return true;
                 },
                 10});
    s.push_back(step_shot(prefix + "_fleet_groups.png"));
    // #179: hold the order button on free ground and drag (a facing): the locked group's destination slots show as faint
    // circles, checked and shot while held; the release is the group's move.
    struct Aim {
        int phase = 0;
        bool shown = false;
        std::pair<int32_t, int32_t> px{0, 0};
        ScriptStep shot;
    };
    auto st = std::make_shared<Aim>();
    st->shot = step_shot(prefix + "_fleet_preview.png");
    s.push_back({"aim a locked group move (preview)", [st](AppProbe& a, ui::InputFrame& f) {
                     if (!a.battle_active() || a.screen() != Screen::Battle) return false;
                     const uint8_t bit = ui::button_bit(ui::Button::Right);
                     if (st->phase < 0) {  // released last frame: done
                         std::printf("script: fleet groups: move preview shown while aiming %d\n", st->shown ? 1 : 0);
                         if (!st->shown) {
                             alamo::log::errorf("script", "no fleet group move preview while aiming");
                             a.control().failed = true;
                         }
                         return true;
                     }
                     if (st->phase == 0) st->px = free_ground_pixel(a);
                     constexpr int kMove = 10;
                     const int t = std::min(st->phase, kMove);
                     f.mouse_x = st->px.first + 8 * t;
                     f.mouse_y = st->px.second;
                     f.mouse_inside = true;
                     f.buttons_down = bit;
                     if (st->phase == 0) f.buttons_pressed = bit;
                     if (st->phase <= kMove) {
                         ++st->phase;
                         return false;
                     }
                     st->shown = st->shown || a.ui().tactical_hud.stats().fleet_preview > 0;
                     if (!st->shot.run(a, f)) return false;
                     f.buttons_down = 0;
                     f.buttons_released = bit;
                     st->phase = -1;
                     return false;
                 },
                 1400});
    // #1383: U on the still-selected group ungroups it (the group is gone and the bar loses its header tab).
    s.push_back(press("ungroup the fleet group (U)", 'U'));
    s.push_back(step_wait("fleet group ungrouped", [own_group](AppProbe& a) {
        const bool gone = own_group(a) == nullptr;
        if (gone) std::printf("script: fleet groups: ungrouped, %u header tab(s) left\n", a.ui().tactical_hud.stats().fleet_tabs);
        return gone;
    }, 300));
    s.push_back(step_shot(prefix + "_fleet_ungrouped.png"));
}

namespace {
// Ctrl + the group's digit. The counter is per step: a run with a second battle (ALAMO_SMOKE_INVADE) adds the steps again.
ScriptStep step_assign_group(char digit) {
    return {std::string("assign control group ") + digit, [n = std::make_shared<int>(0), digit](AppProbe&, ui::InputFrame& f) {
                if (++*n == 2) {
                    f.keys_down.set(ui::vk::kControl);
                    f.keys_down.set(ui::vk::key(digit));
                    f.keys_pressed.set(ui::vk::key(digit));
                }
                return *n > 4;
            },
            100};
}
}  // namespace

void add_control_group_steps(std::vector<ScriptStep>& s) {
    s.push_back(step_assign_group('1'));
    s.push_back(step_wait("group 1 assigned", [](AppProbe& a) {
        return !a.control_group(1).empty();
    }, 300));
    s.push_back({"recall group 1 twice (camera jump)", [n = std::make_shared<int>(0)](AppProbe& a, ui::InputFrame& f) {
                     ++*n;
                     if (*n == 1) a.battle_camera().jump_to({0.0f, 0.0f, 0.0f});
                     if (*n == 3 || *n == 6) {
                         f.keys_down.set(ui::vk::key('1'));
                         f.keys_pressed.set(ui::vk::key('1'));
                     }
                     if (*n < 20) return false;
                     const std::vector<objects::ObjectId> g = a.control_group(1);
                     double x = 0, y = 0;
                     uint32_t k = 0;
                     for (const DrawnUnit& o : a.drawn_units())
                         if (std::binary_search(g.begin(), g.end(), o.id)) {
                             x += o.position.x;
                             y += o.position.y;
                             ++k;
                         }
                     const ui::CameraParams cp = a.battle_params();
                     const double dx = cp.target.x - (k ? x / k : 0.0), dy = cp.target.y - (k ? y / k : 0.0);
                     std::printf("script: control group 1: %zu units, camera %.0f units from their centroid\n", g.size(), std::sqrt(dx * dx + dy * dy));
                     if (k == 0 || dx * dx + dy * dy > 400.0 * 400.0) {
                         alamo::log::errorf("script", "the camera did not jump to control group 1");
                         a.control().failed = true;
                     }
                     return true;
                 },
                 100});
}

void add_buy_steps(std::vector<ScriptStep>& s, std::string part) {
    s.push_back(step_select_row(ui::dlg::kBuyUnits, "IDC_SKIRMISH_BUY_FORCES_LISTBOX", [part = std::move(part)](AppProbe& a) {
        const std::vector<ui::BuyUnitEntry>& units = a.buy().units;
        const auto row = std::find_if(units.begin(), units.end(), [&](const ui::BuyUnitEntry& u) {
            return u.can_buy && u.cost <= a.buy().credits && ascii_upper(u.type).find(part) != std::string::npos;
        });
        return row == units.end() ? size_t{0} : static_cast<size_t>(row - units.begin());
    }));
    s.push_back(step_click_control(ui::dlg::kBuyUnits, "IDC_BUY_BUTTON"));
}

// #2279: a click on a card leaves that card's unit, or its block when there are several (#2282), for the HUD as for the next order: in a pause,
// where the simulation's own selection stands still, and while it runs. In the pause the control groups and Select All answer at once
// too, also a group assigned in that pause (#2284). Needs group 1 (add_control_group_steps) selected.
void add_card_click_steps(std::vector<ScriptStep>& s) {
    struct State {
        size_t units = 0;
        uint32_t cards = 0;
        int frames = 0;
        size_t clicked = 0;  // units left by the last click
    };
    auto st = std::make_shared<State>();
    auto one_card = std::make_shared<bool>(false);
    const auto cards = [](AppProbe& a) { return a.ui().tactical_hud.stats().panel_slots; };
    const auto click = [&s, st, one_card, cards](const std::string& when) {
        const size_t from = s.size();
        s.push_back(step_click_hud("s_select_00"));
        s.push_back(step_wait("only the clicked card " + when, [st, cards, when](AppProbe& a) {
            if (cards(a) > 0 && cards(a) < st->cards && !a.selection().empty() && a.selection().size() < st->units) {
                std::printf("script: card click %s: %zu of %zu units, %u of %u cards\n", when.c_str(), a.selection().size(), st->units, cards(a),
                            st->cards);
                st->clicked = a.selection().size();
                return true;
            }
            if (++st->frames < 60) return false;
            alamo::log::errorf("script", "card click %s: still %zu of %zu units, %u of %u cards", when.c_str(), a.selection().size(),
                         st->units, cards(a), st->cards);
            return a.control().failed = true;
        }, 300));
        gate_steps(s, from, one_card);
    };
    s.push_back(step_wait("cards of the selection", [st, one_card, cards](AppProbe& a) {
        if (cards(a) == 0 && ++st->frames < 1200) return false;  // a battle's entry shot hides the HUD
        *st = {a.selection().size(), cards(a)};
        *one_card = st->cards < 2;
        if (*one_card) a.control().notes.push_back("card click: the selection has " + std::to_string(st->cards) + " card(s), not checked");
        return true;
    }));
    s.push_back(step_hotkey("pause for the card click", ui::hk::kPause));
    s.push_back(step_wait("paused for the card click", [](AppProbe& a) { return a.sim_paused(); }, 300));
    click("in a pause");
    const auto shown = [&s, st, cards](const std::string& what, std::function<bool(AppProbe&)> want) {
        s.push_back(step_wait(what + " in a pause", [st, cards, what, want = std::move(want), frames = std::make_shared<int>(0)](AppProbe& a) {
            if (a.sim_paused() && want(a)) {
                std::printf("script: %s in a pause: %zu units, %u cards\n", what.c_str(), a.selection().size(), cards(a));
                return true;
            }
            if (++*frames < 60) return false;
            alamo::log::errorf("script", "%s in a pause: still %zu units, %u cards", what.c_str(), a.selection().size(), cards(a));
            return a.control().failed = true;
        }, 300));
    };
    const auto whole = [st, cards](AppProbe& a) { return a.selection().size() == st->units && cards(a) == st->cards; };
    s.push_back(step_assign_group('2'));
    s.push_back(step_key("recall group 1 in a pause", ui::vk::key('1')));
    shown("group 1", whole);
    const size_t second = s.size();
    s.push_back(step_key("recall group 2 in a pause", ui::vk::key('2')));
    shown("the new group 2", [st](AppProbe& a) { return a.selection().size() == st->clicked; });
    gate_steps(s, second, one_card);
    s.push_back(step_hotkey("select all in a pause", ui::hk::kSelectAll));
    shown("select all", [st, cards](AppProbe& a) { return a.selection().size() >= st->units && cards(a) >= st->cards; });
    s.push_back(step_hotkey("resume after the card click", ui::hk::kPause));
    const auto recall = [&s, st, whole](const std::string& when) {
        s.push_back(step_key("recall group 1 " + when, ui::vk::key('1')));
        s.push_back(step_wait("group 1 is back " + when, [st, whole](AppProbe& a) {
            st->frames = 0;
            return !a.sim_paused() && whole(a);
        }, 600));
    };
    recall("after the pause");
    click("while the game runs");
    recall("at the end");
}

ScriptStep step_skirmish_faction() {
    return {"skirmish faction row", [](AppProbe& a, ui::InputFrame&) {
                const std::string want = env_or_empty("ALAMO_SMOKE_SKIRMISH_FACTION");
                if (want.empty()) return true;
                const ui::GuiDialog* d = a.ui().gui.find("IDD_SKIRMISH_STAGING_DIALOG");
                const ui::GuiControl* c = d ? d->get("IDC_PLAYER_FACTION_0") : nullptr;
                if (!c) return false;
                int32_t row = 0;
                for (const char ch : want)
                    if (ch >= '0' && ch <= '9' && row < 100000) row = row * 10 + (ch - '0');
                if (row >= 0 && static_cast<size_t>(row) < c->items.size()) a.set_selected_row("IDD_SKIRMISH_STAGING_DIALOG", "IDC_PLAYER_FACTION_0", row);
                std::printf("script: slot 0 faction row %d of %zu\n", c->selected, c->items.size());
                return true;
            },
            120};
}
ScriptStep step_staging_faction() {
    return {"campaign staging faction row", [](AppProbe& a, ui::InputFrame&) {
                const char* const dialog = "IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG";
                if (!a.ui().gui.find(dialog)) return false;
                const int32_t row = a.ui().front.staging_faction_row();
                return row >= 0 && a.set_selected_row(dialog, "IDC_FACTION_COMBO", row);
            },
            120};
}
// Ctrl+Y (the SelectAll hotkey slot's default). a mod's start forces can arrive later than the base game's (they
// hyperspace in): while the press selected nothing, it is pressed again every 30 frames until a unit is selected.
// with `none`, a press that still selects nothing after 1500 frames sets *none (a mod start without local units,
// Age of Legends' land skirmish in retail too, modc t09 A4) and the step passes.
ScriptStep step_select_all(std::shared_ptr<bool> none) {
    auto st = std::make_shared<int>(0);
    return {"select all", [st, none](AppProbe& a, ui::InputFrame& f) {
                if (*st % 30 == 1) {
                    f.keys_down.set(ui::vk::kControl);
                    f.keys_down.set(ui::vk::key('Y'));
                    f.keys_pressed.set(ui::vk::key('Y'));
                }
                if (++*st <= 3) return false;
                const std::vector<objects::ObjectId> sel = a.sim_selection();
                // a selection of static objects only (Fall of the Republic's start defense stations, its bought
                // ships arriving later) is pressed again until a unit that can move is in it; after 300 frames it is kept.
                bool moves = false;
                for (const objects::ObjectId id : sel) moves = moves || a.unit_moves(id);
                const bool any = !sel.empty() && (moves || *st >= 300);
                // only static objects after 300 frames (Fall of the Republic with free starting units off: the
                // slots hold only the map's pre-built base): the unit steps need units that move and are skipped.
                if (any && !moves && none) {
                    *none = true;
                    a.control().notes.push_back("select all: only static objects after " + std::to_string(*st) + " frames: the unit steps are skipped");
                    std::printf("script: select all - only static objects after %d frames, unit steps skipped\n", *st);
                    return true;
                }
                if (any && *st > 4) a.control().notes.push_back("select all: the first unit was selectable after " + std::to_string(*st) + " frames");
                if (!any && none && *st >= 1500) {
                    *none = true;
                    a.control().notes.push_back("select all: nothing selectable after 1500 frames: the unit steps are skipped");
                    std::printf("script: select all - nothing selectable after %d frames, unit steps skipped\n", *st);
                    return true;
                }
                return any;
            },
            1800};
}

// Battle: aim the camera at the nearest enemy unit, then right-click it (Attack).
// #701: a mod's battle can open with no enemy the local player sees (Age of Legends' _MP_SPACE_GEONOSIS skirmish): after
// kNoEnemyFrames with none, a note, `no_enemy` set and the step done; the steps that need the attack check the flag. The
// shift (queued) click is skipped at once when the first click found none.
ScriptStep step_attack_enemy(const std::shared_ptr<bool>& no_enemy, bool shift) {
    auto waited = std::make_shared<int>(0);
    auto st = std::make_shared<ClickState>();
    auto target = std::make_shared<uint32_t>(0);
    auto px = std::make_shared<std::pair<int32_t, int32_t>>(0, 0);
    auto settle = std::make_shared<int>(0);
    auto probe = std::make_shared<int32_t>(0);
    return {shift ? "shift+right-click an enemy" : "right-click an enemy", [st, target, px, settle, shift, probe, no_enemy, waited](AppProbe& a, ui::InputFrame& f) {
                if (*no_enemy) return true;
                if (!a.battle_active() || a.screen() != Screen::Battle) return false;
                const auto drawn = a.drawn_units();
                const DrawnUnit* t = nullptr;
                // only an enemy the mouse can pick (not Lua-hidden or contained: the EAW-Remake hides helper objects).
                const ui::WorldPickTests* pt = a.world_pick_tests();
                for (const DrawnUnit& o : drawn)
                    if (*target == 0 ? (o.owner >= 0 && o.owner != a.local_player() && !o.dying &&
                                        a.unit_fights(o.id) && a.hostile(a.local_player(), o.owner) &&
                                        (!pt || !pt->skip || !pt->skip(static_cast<uint32_t>(o.id))))
                                     : static_cast<uint32_t>(o.id) == *target) {
                        t = &o;
                        break;
                    }
                if (!t) {
                    if (*target == 0 && ++*waited >= kNoEnemyFrames) {
                        *no_enemy = true;
                        a.control().notes.push_back("enemy click: no enemy the local player sees after " + std::to_string(*waited) +
                                                    " frames: the attack checks are skipped");
                        std::printf("script: enemy click - no visible enemy after %d frames, attack checks skipped\n", *waited);
                        return true;
                    }
                    return false;
                }
                if (*target == 0) {
                    *target = static_cast<uint32_t>(t->id);
                    a.battle_camera().jump_to({t->position.x, t->position.y, 0.0f});
                    a.control().hold_sim = true;  // presentation-only hold: the target stays where the click aims
                    return false;
                }
                if (st->phase == 0 && ++*settle < 10) return false;  // let the camera settle on the target
                if (st->phase == 0) {  // the pixel is fixed for the whole click (the camera may still be moving)
                    const ui::View v = ui::make_view(a.battle_params(), a.width(), a.height());
                    float sx = 0, sy = 0;
                    if (!ui::project(v, {t->position.x, t->position.y, t->position.z}, sx, sy)) return false;
                    // the hull may not cover its own centre (the EAW-Remake's enemy base is a shield-gate ring):
                    // try the centre, then rings around it, one pixel a frame with the sim held, until the hover is the
                    // target; none found: the centre as before. Vanilla hulls are hovered at the centre (one extra frame).
                    constexpr int32_t kRings[] = {0, 16, 32, 56, 88};
                    constexpr int32_t kDirs[8][2] = {{1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}};
                    auto cand = [&](int32_t k) {
                        const int32_t ring = k == 0 ? 0 : 1 + (k - 1) / 8, d = k == 0 ? 0 : (k - 1) % 8;
                        return std::pair<int32_t, int32_t>{static_cast<int32_t>(sx) + kDirs[d][0] * kRings[ring],
                                                           static_cast<int32_t>(sy) + kDirs[d][1] * kRings[ring]};
                    };
                    constexpr int32_t kCands = 1 + 8 * 4;
                    if (*probe > 0 && a.hover_ship() == *target) {
                        *px = cand(*probe - 1);  // the pixel set last frame hovers the target
                    } else if (*probe < kCands) {
                        const auto p = cand(*probe);
                        f.mouse_x = p.first;
                        f.mouse_y = p.second;
                        f.mouse_inside = true;
                        ++*probe;
                        return false;
                    } else {
                        *px = cand(0);
                    }
                }
                const bool done = click_at(*st, f, px->first, px->second, ui::Button::Right, shift);
                if (done) {
                    a.control().hold_sim = false;
                    std::string ty = "?";  // what was clicked (the attack must route; a miss shows here)
                    for (const ui::HudUnit& u : a.hud_units())
                        if (u.id == *target && u.type < a.ui().hud_types.size()) ty = a.ui().hud_types[u.type].name;
                    std::printf("script: enemy click - target %u %s at pixel %d,%d, hovered %u, hud component %d\n", *target, ty.c_str(),
                                px->first, px->second, a.hover_ship(), a.hover_component());
                    if (const ui::WorldPickTests* tests = a.world_pick_tests(); tests && tests->precise && a.hover_ship() != *target) {
                        const ui::View v = ui::make_view(a.battle_params(), a.width(),
                                                         a.height());
                        float hit_t = 0.0f;
                        const ui::PreciseOutcome po = tests->precise(*target, ui::pixel_ray(v, px->first, px->second), hit_t);
                        ui::Vec3 c{};
                        const float r = tests->sphere ? tests->sphere(*target, c) : 0.0f;
                        bool icon = false;
                        for (const ui::HudUnit& u : a.hud_units())
                            if (u.id == *target && u.type < a.ui().hud_types.size()) icon = !a.ui().hud_types[u.type].icon_name.empty();
                        std::printf("script:   target pick: precise %d (t %.1f), override sphere %.1f, icon %d\n", static_cast<int>(po), hit_t,
                                    r, icon ? 1 : 0);
                    }
                }
                return done;
            },
            600};
}

// Battle: jump the camera to the centroid of the local player's units (presentation only).
void camera_on_local_units(AppProbe& a) {
    double x = 0, y = 0;
    uint32_t n = 0;
    for (const DrawnUnit& o : a.drawn_units())
        if (o.owner == a.local_player() && a.unit_moves(o.id)) {
            x += o.position.x;
            y += o.position.y;
            ++n;
        }
    if (n) a.battle_camera().jump_to({static_cast<float>(x / n), static_cast<float>(y / n), 0.0f});
}

// a buy row the smoke can move: not a SpaceStructure (the category the mods' own scripts test with Is_Category;
// Fall of the Republic's static defense stations carry a Max_Speed).
bool smoke_unit_moves(AppProbe& a, const std::string& type) {
    const objects::TypeIndex t = a.data().types.resolve_name(type);
    if (t == objects::kNone) return true;
    for (const std::string_view c : a.data().types.get_list(t, "CategoryMask"))
        if (ascii_iequals(c, "SpaceStructure")) return false;
    return true;
}

// steps [from, end) of the script pass at once while *skip is set (a mod whose start leaves nothing for them to do).
void gate_steps(std::vector<ScriptStep>& s, size_t from, const std::shared_ptr<bool>& skip) {
    for (size_t k = from; k < s.size(); ++k) {
        auto run = std::move(s[k].run);
        s[k].run = [skip, run](AppProbe& a, ui::InputFrame& f) { return *skip || run(a, f); };
    }
}

// #701: the unit steps from `from` on are skipped once the battle-end screen is up (a mod's tiny opening battle, Age of
// Legends' 1 X-wing against 2 Viragos, can end before them); one note when that happens.
void gate_battle_over(std::vector<ScriptStep>& s, size_t from) {
    auto noted = std::make_shared<bool>(false);
    for (size_t k = from; k < s.size(); ++k) {
        auto run = std::move(s[k].run);
        std::string name = s[k].name;
        s[k].run = [noted, run, name](AppProbe& a, ui::InputFrame& f) {
            if (!a.battle_end_open()) return run(a, f);
            if (!*noted) {
                *noted = true;
                a.control().notes.push_back("the battle ended before '" + name + "': the remaining unit steps are skipped");
                std::printf("script: battle ended before '%s', remaining unit steps skipped\n", name.c_str());
            }
            return true;
        };
    }
}

// Battle: right-click the ground next to the local units (MoveToPosition). The pixel is (w / 2, h / 3) unless the world
// pick (HUD_GAPS §2.2, precise model test, then the override sphere) finds an object there, which would turn
// the click into an Attack or a MoveToObject: then the camera goes back to the local units and the click takes the first
// pixel of a fixed spiral around (w / 2, h / 3), inside the middle of the screen, that picks nothing. Fixed for the whole
// click. refixf t08 check: with the model pick the plain ground click finds that pixel free in the default smoke runs, but
// the queued (shift) click still needs the fallback in the space runs: the enemy click before it aims the camera at the
// enemy and (w / 2, h / 3) then lies on a real hull (skirmish: an Orbital_Construction_Pod mesh hit). #258: when the
// spiral finds nothing free either (a hull larger than the view: the Empire smoke's Executor with the camera on it), the
// camera steps across the view from where it looked, half its distance more each time and on alternate sides, and the
// search runs again (step_move_ground, at most kGroundShifts steps; a note when they run out).
bool ground_pixel_free(AppProbe& a, int32_t x, int32_t y) {
    const sim::TacticalMode* tm = a.session() ? a.session()->host().modes().top_tactical() : nullptr;
    if (!tm) return true;
    const ui::View v = ui::make_view(a.battle_params(), a.width(), a.height());
    tactical::QueryContext qc;
    return !ui::pick_world(tm->trees().all(), v, ui::pixel_ray(v, x, y), tactical::kSkipDead, qc, a.world_pick_tests()).has_value();
}
// click_at spans three frames (move, press, release), so a pixel barely beside a walking unit at phase 0 can sit under
// that unit by release (turning a ground move into a unit click / ability palette). Require a small clear cross first.
bool ground_pixel_clear(AppProbe& a, int32_t x, int32_t y) {
    static constexpr int32_t kPad = 16;
    return ground_pixel_free(a, x, y) && ground_pixel_free(a, x - kPad, y) && ground_pixel_free(a, x + kPad, y) &&
           ground_pixel_free(a, x, y - kPad) && ground_pixel_free(a, x, y + kPad);
}
std::pair<int32_t, int32_t> free_ground_pixel(AppProbe& a) {
    const int32_t w = static_cast<int32_t>(a.width()), h = static_cast<int32_t>(a.height());
    const std::pair<int32_t, int32_t> base{w / 2, h / 3};
    static constexpr int32_t kDir[8][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}, {1, -1}, {1, 1}, {-1, 1}, {-1, -1}};
    const int32_t step = std::max(h / 24, 1);
    auto search = [&](auto pred) -> std::optional<std::pair<int32_t, int32_t>> {
        if (pred(base.first, base.second)) return base;
        for (int32_t r = 1; r <= 12; ++r)
            for (const auto& d : kDir) {
                const int32_t x = base.first + d[0] * r * step, y = base.second + d[1] * r * step;
                if (x < w / 5 || x > w - w / 5 || y < h / 8 || y > (h * 3) / 5) continue;  // no edge scroll, no HUD
                if (pred(x, y)) return std::make_pair(x, y);
            }
        return std::nullopt;
    };
    if (const auto clear = search([&](int32_t x, int32_t y) { return ground_pixel_clear(a, x, y); })) return *clear;
    if (const auto free = search([&](int32_t x, int32_t y) { return ground_pixel_free(a, x, y); })) return *free;
    return base;
}
ScriptStep step_move_ground(bool shift) {
    static constexpr int kGroundShifts = 6;  // +-1, +-2, +-3 half distances: 10 + 6 x 9 settle frames fit the 100-frame step
    auto st = std::make_shared<ClickState>();
    auto px = std::make_shared<std::pair<int32_t, int32_t>>(0, 0);
    auto settle = std::make_shared<int>(0);
    auto shifts = std::make_shared<int>(0);
    auto origin = std::make_shared<ui::Vec3>();
    return {shift ? "shift+right-click the ground" : "right-click the ground",
            [st, px, settle, shifts, origin, shift](AppProbe& a, ui::InputFrame& f) {
                if (!a.battle_active() || a.screen() != Screen::Battle) return false;
                if (st->phase == 0) {
                    const int32_t bx = static_cast<int32_t>(a.width() / 2), by = static_cast<int32_t>(a.height() / 3);
                    if (*settle == 0 && !ground_pixel_free(a, bx, by)) {
                        camera_on_local_units(a);
                        *settle = 1;
                        return false;
                    }
                    if (*settle > 0 && ++*settle < 10) return false;  // let the camera settle
                    *px = free_ground_pixel(a);
                    if (!ground_pixel_free(a, px->first, px->second)) {
                        ui::TacticalCameraController& cam = a.battle_camera();
                        if (*shifts < kGroundShifts) {
                            if (*shifts == 0) *origin = cam.look_at();
                            ++*shifts;
                            // across the view (perpendicular to the yaw heading), alternate sides, growing: +1, -1, +2, -2 ...
                            const float yaw = cam.yaw_deg() * 3.14159265f / 180.0f;
                            const float d = cam.distance() * 0.5f * static_cast<float>((*shifts + 1) / 2) * ((*shifts % 2) != 0 ? 1.0f : -1.0f);
                            cam.jump_to({origin->x - std::sin(yaw) * d, origin->y + std::cos(yaw) * d, origin->z});
                            *settle = 1;
                            return false;
                        }
                        if (*shifts == kGroundShifts) {
                            ++*shifts;
                            a.control().notes.push_back("ground move: no free ground pixel after the camera steps (the click lands on an object)");
                        }
                    }
                }
                return click_at(*st, f, px->first, px->second, ui::Button::Right, shift);
            },
            100};
}

// Drag-select box (Playtest 3, opt-in: ALAMO_SMOKE_DRAG_BOX=1, so the default smoke command stream is unchanged): press the
// left button at 30 % / 25 % of the screen, drag to 70 % / 60 % over 10 frames, take `file` with the button still held (the
// box drawn mid-drag), then release (the box selection).
ScriptStep step_drag_box(std::string file) {
    struct State {
        int phase = 0;
        bool drawn = false;
        ScriptStep shot;
    };
    auto st = std::make_shared<State>();
    st->shot = step_shot(std::move(file));
    return {"drag-select box", [st](AppProbe& a, ui::InputFrame& f) {
                if (!a.battle_active() || a.screen() != Screen::Battle) return false;
                const auto w = static_cast<float>(a.width()), h = static_cast<float>(a.height());
                const int kMove = 10;
                const float t = static_cast<float>(std::clamp(st->phase, 0, kMove)) / static_cast<float>(kMove);
                f.mouse_x = static_cast<int32_t>(w * (0.30f + 0.40f * t));
                f.mouse_y = static_cast<int32_t>(h * (0.25f + 0.35f * t));
                f.mouse_inside = true;
                const uint8_t bit = ui::button_bit(ui::Button::Left);
                if (st->phase < 0) {  // released last frame: done
                    std::printf("script: drag box drawn while held %d\n", st->drawn ? 1 : 0);
                    if (!st->drawn) a.control().notes.push_back("drag-select box not drawn while dragging");
                    return true;
                }
                f.buttons_down = bit;
                if (st->phase == 0) f.buttons_pressed = bit;
                if (st->phase <= kMove) {
                    ++st->phase;
                    return false;
                }
                st->drawn = st->drawn || a.ui().tactical_hud.stats().drag_box;
                if (!st->shot.run(a, f)) return false;
                f.buttons_down = 0;
                f.buttons_released = bit;
                st->phase = -1;
                return false;
            },
            1400};
}

// Battle combat (land and space skirmish): scripted attack orders through the command stream (recorded like any order) -
// every 150 frames the local combat units attack the enemy unit nearest to their centroid; the camera follows them. Done
// 60 frames after the first death (shots fired); the corpse / decal / animation counts are printed. A battle that ends
// first times the step out (the smoke fails): the space skirmish smoke had no combat for a day without failing.
ScriptStep step_combat(bool land) {
    struct State {
        uint32_t n = 0, first_death = 0;
    };
    auto st = std::make_shared<State>();
    return {land ? "land forces engage" : "space forces engage", [st, land](AppProbe& a, ui::InputFrame&) {
                const std::optional<sim::BattleStats> stats = a.battle_stats();
                if (!stats || !a.battle_active() || a.screen() != Screen::Battle) return false;
                // Sim reads only (the battle's movable units, ascending id, store positions): the orders do not depend
                // on the render interpolation.
                const int32_t me = a.local_player();
                const std::vector<ProbeUnit> units = a.battle_units();
                std::vector<uint32_t> mine;
                double cx = 0, cy = 0;
                for (const ProbeUnit& u : units) {
                    if (u.owner != me || !u.fights) continue;
                    mine.push_back(static_cast<uint32_t>(u.id));
                    cx += u.position.x;
                    cy += u.position.y;
                }
                uint32_t target = 0;  // the enemy unit nearest to the local units' centroid
                double tx = 0, ty = 0;
                if (!mine.empty()) {
                    cx /= static_cast<double>(mine.size());
                    cy /= static_cast<double>(mine.size());
                    double best = 0;
                    for (const ProbeUnit& u : units) {
                        if (u.owner < 0 || !u.fights || !a.hostile(me, u.owner)) continue;
                        const double dx = u.position.x - cx, dy = u.position.y - cy, d = dx * dx + dy * dy;
                        if (target == 0 || d < best) {
                            target = static_cast<uint32_t>(u.id);
                            best = d;
                            tx = u.position.x;
                            ty = u.position.y;
                        }
                    }
                    // The camera between the local units and that enemy, so the shot shows the engagement (presentation only).
                    if (target != 0) a.battle_camera().jump_to({static_cast<float>((cx + tx) / 2), static_cast<float>((cy + ty) / 2), 0.0f});
                    else a.battle_camera().jump_to({static_cast<float>(cx), static_cast<float>(cy), 0.0f});
                }
                if (st->n++ % 150 == 0 && target != 0) a.submit_command(commands::ev::attack(target, mine));
                const sim::BattleStats& bs = *stats;
                if (bs.deaths > 0 && st->first_death == 0) st->first_death = st->n;
                // Sim-only end condition (frame counts, no render state): the run's ticks stay machine independent.
                if (bs.shots == 0 || bs.deaths == 0 || st->n < st->first_death + 60) return false;
                if (land && a.battle_draw_stats().corpses == 0) a.control().notes.push_back("land combat: no corpse drawn yet");
#ifdef ALAMO_SIM_HAVE_ANIM
                // Animation feed: land infantry / vehicles walk, idle and attack (anim plays); every battle's shots flash
                // muzzles. FoC's space capital ships ship no idle / move / attack clips (only _D_DIE_00), so space
                // skirmishes legitimately log 0 anim plays.
                if (const sim::SimAnimation* an = a.session() ? a.session()->animation() : nullptr) {
                    if (land && bs.anim_plays == 0) a.control().notes.push_back("land combat: no animation played");
                    if (an->stats().muzzle_flashes == 0) a.control().notes.push_back("combat: no muzzle flash");
                }
#endif
                // a mod may draw its bolts as projectile models (Thrawn's Revenge: Proj_Space_Laser_*.alo) instead of
                // procedural lasers; only a battle with neither is noted. Vanilla lines unchanged.
                if (!land && a.battle_draw_stats().lasers_peak == 0)
                    a.control().notes.push_back(a.battle_draw_stats().model_projectiles_peak > 0
                                           ? "space combat: no procedural laser bolt drawn (" + std::to_string(a.battle_draw_stats().model_projectiles_peak) +
                                                 " model projectiles peak)"
                                           : std::string("space combat: no laser bolt drawn"));
                std::printf("script: %s combat - %" PRIu64 " shots, %" PRIu64 " hits, %u deaths, %u corpse draws, %" PRIu64 " scorch decals, %u anim plays, %u peak laser bolts, %u impact / death effects\n",
                            land ? "land" : "space", bs.shots, bs.hits, bs.deaths, a.battle_draw_stats().corpses, a.battle_draw_stats().decals, bs.anim_plays,
                            a.battle_draw_stats().lasers_peak, bs.particles);
                return true;
            },
            6000};
}

// #379 playtest by log (opt-in: ALAMO_SMOKE_VOICE=1, run with ALAMO_AUDIO_LOG=<file>): after the engagement, `frames`
// more battle frames with one local order every 90 frames, so the log holds enough unit responses to count. The orders
// cycle: the whole force attacks the enemy nearest its centroid (a group line), the whole force moves to the enemy's
// centroid (a group line), one unit moves (a plain line), one unit attacks. A select goes out 10 frames before each
// order, as a player's click would. Ends early when either side has no fighting unit left.
ScriptStep step_voice_playtest(uint32_t frames) {
    struct State {
        uint32_t n = 0, orders = 0;
    };
    auto st = std::make_shared<State>();
    return {"voice playtest orders", [st, frames](AppProbe& a, ui::InputFrame&) {
                if (!a.session() || !a.battle_active() || a.screen() != Screen::Battle) return true;  // the battle ended
                const int32_t me = a.local_player();
                const std::vector<ProbeUnit> units = a.battle_units();
                std::vector<uint32_t> mine, theirs;
                double cx = 0, cy = 0, ex = 0, ey = 0;
                for (const ProbeUnit& u : units) {
                    if (u.owner < 0 || !u.fights) continue;
                    if (u.owner == me) {
                        mine.push_back(static_cast<uint32_t>(u.id));
                        cx += u.position.x;
                        cy += u.position.y;
                    } else if (a.hostile(me, u.owner)) {
                        theirs.push_back(static_cast<uint32_t>(u.id));
                        ex += u.position.x;
                        ey += u.position.y;
                    }
                }
                const uint32_t n = st->n++;
                if (mine.empty() || theirs.empty() || n >= frames) {
                    std::printf("script: voice playtest - %u orders over %u frames, %zu local and %zu enemy fighting units left\n", st->orders, n,
                                mine.size(), theirs.size());
                    return true;
                }
                cx /= static_cast<double>(mine.size());
                cy /= static_cast<double>(mine.size());
                ex /= static_cast<double>(theirs.size());
                ey /= static_cast<double>(theirs.size());
                uint32_t target = theirs.front();
                double best = -1;
                for (const ProbeUnit& u : units)
                    if (u.owner >= 0 && u.fights && u.owner != me && a.hostile(me, u.owner)) {
                        const double dx = u.position.x - cx, dy = u.position.y - cy, d = dx * dx + dy * dy;
                        if (best < 0 || d < best) {
                            best = d;
                            target = static_cast<uint32_t>(u.id);
                        }
                    }
                a.battle_camera().jump_to({static_cast<float>(cx), static_cast<float>(cy), 0.0f});
                const uint32_t phase = n % 90, kind = (n / 90) % 4;
                const bool group = kind < 2;
                const std::vector<uint32_t> who = group ? mine : std::vector<uint32_t>{mine[(n / 360) % mine.size()]};
                if (phase == 0) a.submit_command(commands::ev::select(who));
                if (phase != 10) return false;
                ++st->orders;
                if (kind == 0 || kind == 3) a.submit_command(commands::ev::attack(target, who));
                else if (kind == 1) a.submit_command(commands::ev::move_to_position(static_cast<float>(ex), static_cast<float>(ey), 0.0f));
                else a.submit_command(commands::ev::move_to_position(static_cast<float>((cx + ex) / 2), static_cast<float>((cy + ey) / 2), 0.0f));
                return false;
            },
            frames + 600};
}

// Battle (P4 host): drag the first available portrait to the screen centre, retrying every 90 frames.
ScriptStep step_reinforce() {
    struct State {
        int phase = 0;
        uint32_t n = 0, next = 0;
        uint64_t rejected0 = 0;
    };
    auto st = std::make_shared<State>();
    return {"reinforcement drop", [st](AppProbe& a, ui::InputFrame& f) {
                const auto b = sim::live_battle_view(a.session() ? a.session()->battle() : nullptr);
                if (!b || a.screen() != Screen::Battle || !a.battle_active()) {
                    if (st->n > 0) a.control().notes.push_back("reinforcement: the battle ended before a drop deployed");
                    return st->n > 0;
                }
                if (st->n++ == 0) st->rejected0 = a.order_stats().rejected;
                const uint64_t refused = a.order_stats().rejected - st->rejected0;
                if (a.order_stats().reinforcements > 0 || (a.reinforce_drops() > 0 && refused > 0 && st->n >= st->next)) {
                    // Deployed, or answered QueueFull (the cap is full until a unit dies; deployment after a loss is covered
                    // by alamo_game_session_tests).
                    std::printf("script: reinforcement drop answered: %s after %" PRIu64 " drop(s), %" PRIu64 " refused\n",
                                a.order_stats().reinforcements > 0 ? "deployed" : "refused (cap full)", a.reinforce_drops(), refused);
                    return true;
                }
                if (st->n > 900) {
                    a.control().notes.push_back("reinforcement: no drop deployed within 900 frames");
                    return true;
                }
                if (st->phase == 0) {
                    const auto pool = b->reserves(a.local_player());
                    if (pool.empty()) {
                        if (st->n > 60 && a.reinforce_drops() == 0) {
                            a.control().notes.push_back("reinforcement: no reserves in this battle");
                            return true;
                        }
                        return false;
                    }
                    if (st->n < st->next) return false;
                    // [port: Gabriel, 2026-11-13] with 12-fighter squadrons the starting fleet can fill the space cap, so
                    // the pad refuses the pick itself (reinforce_available: QueueFull) and no drop is ever clicked: the
                    // same answer as a refused drop.
                    if (st->n > 60 && a.reinforce_drops() == 0 && std::none_of(pool.begin(), pool.end(), [&](const auto& r) {
                            return a.reinforce_available(r.galactic_id);
                        })) {
                        std::printf("script: reinforcement drop answered: pick refused (cap full)\n");
                        return true;
                    }
                    auto& hud = a.ui().tactical_hud;
                    if (!hud.reinforce_list_open()) {
                        a.hud_actions({ui::HudAction(ui::hud_act::ButtonPress{ui::CommandButton::Reinforcement})});
                        return false;
                    }
                    for (const auto& hit : hud.hit_boxes()) {
                        if (!hud.draggable_reinforcement(hit.component)) continue;
                        const auto px = hud.canvas().canvas_to_pixel(0.5f * (hit.min.x + hit.max.x), 0.5f * (hit.min.y + hit.max.y));
                        f.mouse_inside = true;
                        f.mouse_x = static_cast<int32_t>(px.x);
                        f.mouse_y = static_cast<int32_t>(px.y);
                        f.buttons_pressed = f.buttons_down = ui::button_bit(ui::Button::Left);
                        st->phase = 1;
                        break;
                    }
                    return false;
                }
                f.mouse_inside = true;
                f.mouse_x = static_cast<int32_t>(a.width() / 2);
                f.mouse_y = static_cast<int32_t>(a.height() / 2);
                if (st->phase == 1) {
                    f.buttons_down = ui::button_bit(ui::Button::Left);
                    st->phase = 2;
                } else {
                    f.buttons_released = ui::button_bit(ui::Button::Left);
                    st->phase = 0;
                    st->next = st->n + 90;
                }
                return false;
            },
            2400};
}

// Battle (QA D11, opt-in: ALAMO_SMOKE_REINFORCE_HOVER=1, so the default smoke command stream is unchanged): the cursor over
// the first reinforcement button r_0000 with the sim held; the shot shows its hover frame over the unit's icon.
ScriptStep step_reinforce_hover(std::string file) {
    auto n = std::make_shared<uint32_t>(0);
    auto opened = std::make_shared<bool>(false);
    return {"reinforcement button hover", [n, opened, file](AppProbe& a, ui::InputFrame& f) {
                if (!a.session() || a.screen() != Screen::Battle || !a.battle_active()) return false;
                const int32_t ci = a.ui().components.find("r_0000");
                if (!*opened && !a.ui().tactical_hud.reinforce_list_open()) {  // #463: the pad shows on the opened list
                    // (one b_reinforcement click)
                    a.hud_actions({ui::HudAction(ui::hud_act::ButtonPress{ui::CommandButton::Reinforcement})});
                    *opened = true;
                }
                if (ci < 0 || a.ui().tactical_hud.stats().reinforcements == 0) {
                    if (++*n > 600) {
                        a.control().notes.push_back(a.ui().tactical_hud.reinforce_list_open()
                                                        ? "reinforcement hover: no reinforcement button shown"
                                                        : "reinforcement hover: the reinforcement list did not open");
                        return true;
                    }
                    return false;
                }
                const ui::ComponentPlacement& p = a.ui().tactical_hud.layout().placement(static_cast<uint32_t>(ci));
                const auto px = a.ui().tactical_hud.canvas().canvas_to_pixel(p.center.x, p.center.y);
                f.mouse_x = static_cast<int32_t>(px.x);
                f.mouse_y = static_cast<int32_t>(px.y);
                f.mouse_inside = true;
                a.control().hold_sim = true;
                if (*n < 1000) {  // a few held frames: the button takes the hover before the shot
                    *n = 1000;
                    a.control().shot_done = false;
                    return false;
                }
                if (++*n == 1005 && !a.options().png_dir.empty()) a.control().shot_path = a.options().png_dir + "/" + file;
                if (*n < 1005 || (!a.options().png_dir.empty() && !a.control().shot_done)) return false;
                a.control().hold_sim = false;
                return true;
            },
            1200};
}

// Battle: the targeted-ability pick (TargetingController). Begins it as an ability button's HudAction does, then right-clicks
// the middle of the screen: the pick takes the press (the router gives it the click, so the world issues no move / stop
// order) and the right click cancels it. Sends no command, so the smoke CRCs stay put.
ScriptStep step_ability_pick() {
    struct State {
        int phase = 0;
        ClickState click;
        uint64_t routed0 = 0;
    };
    auto st = std::make_shared<State>();
    return {"targeted ability pick", [st](AppProbe& a, ui::InputFrame& f) {
                if (!a.session() || a.screen() != Screen::Battle || !a.battle_active()) return false;
                if (st->phase == 0) {
                    a.control().hold_sim = true;  // presentation-only hold: no tick runs during the step (the later steps keep their ticks)
                    ui::hud_act::BeginAbilityTargeting pick;
                    pick.ability_type = 30;  // TRACTOR_BEAM: an object pick
                    pick.users = a.selection();
                    const ui::HudAction act(std::move(pick));
                    st->routed0 = a.order_stats().routed;
                    a.hud_actions({act});
                    if (!a.targeting().active() || a.targeting().target_kind() != ui::TargetKind::Object) {
                        a.control().notes.push_back("ability pick: the HUD action did not start the pick");
                        a.control().smoke_ok = false;
                        a.control().hold_release = true;
                        return true;
                    }
                    st->phase = 1;
                    return false;
                }
                if (!click_at(st->click, f, static_cast<int32_t>(a.width() / 2), static_cast<int32_t>(a.height() / 2), ui::Button::Right))
                    return false;
                a.control().hold_release = true;  // the next step's first frame runs the ticks the held frames did not
                const bool ok = !a.targeting().active() && a.targeting().cancelled() >= 1 && a.order_stats().routed == st->routed0;
                std::printf("script: ability pick - %s (cancelled %" PRIu64 ", orders routed +%" PRIu64 ")\n", ok ? "right click cancelled it, no order" : "FAILED",
                            a.targeting().cancelled(), a.order_stats().routed - st->routed0);
                if (!ok) {
                    a.control().notes.push_back("ability pick: the right click did not cancel the pick cleanly");
                    a.control().smoke_ok = false;
                }
                return true;
            },
            600};
}

namespace {
// Holds the cursor on a HUD component until its info card has replaced the one before it, then takes a picture. The simulation
// is held, so a queued item stays.
ScriptStep step_card_over(std::string component, std::string file) {
    struct State {
        uint64_t shown = 0;
        std::optional<std::chrono::steady_clock::time_point> since;
    };
    auto st = std::make_shared<State>();
    return {"the info card over " + component, [st, component, file](AppProbe& a, ui::InputFrame& f) {
                const int32_t ci = a.ui().components.find(component);
                if (ci < 0) return false;
                const ui::Vec2f at = a.ui().tactical_hud.layout().placement(static_cast<uint32_t>(ci)).center;
                const ui::Vec2f px = a.ui().tactical_hud.canvas().canvas_to_pixel(at.x, at.y);
                f.mouse_x = static_cast<int32_t>(px.x);
                f.mouse_y = static_cast<int32_t>(px.y);
                f.mouse_inside = true;
                a.control().hold_sim = true;
                const auto now = std::chrono::steady_clock::now();
                if (!st->since) st->since = now, st->shown = a.encyclopedia_shown();
                if (now - *st->since < std::chrono::seconds(3) || a.encyclopedia_shown() < st->shown + 30) return false;
                a.control().hold_sim = false;
                if (!a.options().png_dir.empty()) a.control().shot_path = a.options().png_dir + "/" + file;
                return true;
            },
            20000};
}
}  // namespace

void add_builder_row_steps(std::vector<ScriptStep>& s, uint32_t options) {
    struct State {
        std::set<objects::ObjectId> tried;
        int waited = 0;
        int32_t x = 0, y = 0;
        ClickState click{4};  // idle: no unit chosen
    };
    auto st = std::make_shared<State>();
    // Every local unit on the screen is tried until one shows options: which of them builds is the mod's business.
    s.push_back({"a builder selected by a click", [st, options](AppProbe& a, ui::InputFrame& f) {
                     if (st->click.phase <= 3) {
                         click_at(st->click, f, st->x, st->y, ui::Button::Left);
                         st->waited = 0;
                         return false;
                     }
                     if (const ui::TacticalHudStats& shown = a.ui().tactical_hud.stats(); shown.build_options >= options) {
                         std::printf("script: builder row - click %zu: %zu selected, %u options, %u portraits\n", st->tried.size(),
                                     a.selection().size(), shown.build_options, shown.panel_slots);
                         return true;
                     }
                     if (++st->waited < 30) return false;
                     const ui::View v = ui::make_view(a.battle_params(), a.width(), a.height());
                     for (const DrawnUnit& o : a.drawn_units()) {
                         float x = 0, y = 0;
                         if (o.owner != a.local_player() || st->tried.contains(o.id) || !ui::project(v, {o.position.x, o.position.y, o.position.z}, x, y))
                             continue;
                         if (x < 40 || y < 10 || x > static_cast<float>(a.width()) - 40 || y > static_cast<float>(a.height()) * 0.7f) continue;
                         st->tried.insert(o.id);
                         st->x = static_cast<int32_t>(x), st->y = static_cast<int32_t>(y);
                         st->click = {};
                         return false;
                     }
                     if (st->waited < 600) return false;  // the campaign's script may still create them
                     std::printf("script: builder row - none of %zu local units on the screen shows %u options\n", st->tried.size(), options);
                     a.control().failed = true;
                     return true;
                 },
                 6000});
    s.push_back(step_shot("game_builder_row.png"));
    for (uint32_t i = 0; i < std::min(options, 5u); ++i) s.push_back(step_click_hud("s_select_0" + std::to_string(i)));
    s.push_back(step_wait("the option is in production", [](AppProbe& a) {
        if (a.ui().tactical_hud.stats().queue_entries == 0) return false;
        for (int i = 0; i < ui::kTacticalQueueSlots; ++i) {
            const std::string place = "tqueue0" + std::to_string(i);
            if (const auto queued = a.ui().tactical_hud.build_subject(a.ui().components.find(place)))
                std::printf("script: builder row - %s: %s\n", place.c_str(), a.ui().hud_types[queued->type_index].name.c_str());
        }
        return true;
    }, 600));
    s.push_back(step_card_over("s_select_00", "game_builder_card.png"));
    s.push_back(step_card_over("tqueue05", "game_builder_queue_card.png"));
}

}  // namespace alamo_game_app::script
