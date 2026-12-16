#include "script_steps.hpp"

namespace alamo_game_app::script {

// A click as three frames: move, press, release (InputState: a click without a drag).
bool click_at(ClickState& c, ui::InputFrame& f, int32_t x, int32_t y, ui::Button b, bool shift) {
    if (shift) f.keys_down.set(ui::vk::kShift);  // the queue modifier held through the click
    f.mouse_x = x;
    f.mouse_y = y;
    f.mouse_inside = true;
    const uint8_t bit = ui::button_bit(b);
    if (c.phase == 1) {
        f.buttons_down = bit;
        f.buttons_pressed = bit;
    } else if (c.phase == 2) {
        f.buttons_released = bit;
    }
    return ++c.phase > 3;
}

ScriptStep step_wait(std::string name, std::function<bool(AppProbe&)> cond, uint32_t timeout) {
    return {std::move(name), [cond = std::move(cond)](AppProbe& a, ui::InputFrame&) { return cond(a); }, timeout};
}

// Clicks a control of `dialog` once it is the top dialog: at its centre, or (`first_row`) 6 px above its bottom edge in
// canvas units, the first row of a list (the skirmish staging game type list: row 0 = Land). One body for both.
ScriptStep step_click_in(std::string name, std::string dialog, std::string control, bool first_row) {
    auto st = std::make_shared<ClickState>();
    auto px = std::make_shared<std::pair<int32_t, int32_t>>(0, 0);
    return {std::move(name), [st, px, dialog, control, first_row](AppProbe& a, ui::InputFrame& f) {
                if (st->phase > 0) return click_at(*st, f, px->first, px->second, ui::Button::Left);  // the dialog may close on release
                const ui::GuiDialog* d = a.ui().gui.find(dialog);
                if (!d || d != a.ui().gui.top()) return false;  // wait for the dialog
                const int32_t i = d->find(control);
                if (i < 0) {
                    std::fprintf(stderr, "script: %s has no %s\n", dialog.c_str(), control.c_str());
                    a.control().failed = true;
                    return true;
                }
                const ui::GuiRect r = d->control_rect(static_cast<size_t>(i));
                const float y = first_row ? r.max.y - 6.0f : 0.5f * (r.min.y + r.max.y);
                const ui::Vec2f p = a.ui().gui.canvas().canvas_to_pixel(0.5f * (r.min.x + r.max.x), y);
                *px = {static_cast<int32_t>(p.x), static_cast<int32_t>(p.y)};
                return click_at(*st, f, px->first, px->second, ui::Button::Left);
            },
            600};
}

ScriptStep step_click_control(std::string dialog, std::string control) {
    std::string name = "click " + dialog + "/" + control;
    return step_click_in(std::move(name), std::move(dialog), std::move(control), false);
}

ScriptStep step_click_first_row(std::string dialog, std::string control) {
    std::string name = "click first row of " + dialog + "/" + control;
    return step_click_in(std::move(name), std::move(dialog), std::move(control), true);
}

// Selects list row `row` like a player: click the first row (selects + focuses the list), then Down until it is reached.
ScriptStep step_select_row(std::string dialog, std::string control, std::function<size_t(AppProbe&)> row) {
    auto st = std::make_shared<ClickState>();
    auto px = std::make_shared<std::pair<int32_t, int32_t>>(0, 0);
    auto key_frame = std::make_shared<bool>(false);
    return {"select row of " + dialog + "/" + control, [st, px, key_frame, dialog, control, row](AppProbe& a, ui::InputFrame& f) {
                const ui::GuiDialog* d = a.ui().gui.find(dialog);
                if (!d) return false;
                const ui::GuiControl* c = d->get(control);
                if (!c) return false;
                if (st->phase == 0) {
                    const int32_t i = d->find(control);
                    const ui::GuiRect r = d->control_rect(static_cast<size_t>(i));
                    const float cx = 0.5f * (r.min.x + r.max.x);
                    float cy = r.max.y - 6.0f;
                    // a mod layout can put another control over the list's top row (Thrawn's Revenge: the game type list
                    // covers the staging map list's first row): click lower, on the first point the list itself owns.
                    // Vanilla layouts leave the top row free, so the point is unchanged there.
                    for (int32_t k = 0; k < 64 && cy > r.min.y + 6.0f; ++k) {
                        const int32_t hit = d->control_at({cx, cy});
                        if (hit < 0 || hit == i) break;
                        cy -= 4.0f;
                    }
                    const ui::Vec2f p = a.ui().gui.canvas().canvas_to_pixel(cx, cy);
                    *px = {static_cast<int32_t>(p.x), static_cast<int32_t>(p.y)};
                }
                if (st->phase <= 3) {
                    click_at(*st, f, px->first, px->second, ui::Button::Left);
                    return false;
                }
                const size_t want = row(a);
                if (c->selected >= 0 && static_cast<size_t>(c->selected) >= want) return true;
                *key_frame = !*key_frame;
                if (*key_frame) {
                    f.keys_down.set(ui::vk::kDown);
                    f.keys_pressed.set(ui::vk::kDown);
                }
                return false;
            },
            2000};
}

// a mod's skirmish staging dialog may have no game-type list (Age of Legends' layout): the dialog keeps the type it
// opened on and the run plays that type's first map. These steps note that instead of waiting for a row that cannot exist.
bool staging_has_game_types(AppProbe& a) {
    const ui::GuiDialog* d = a.ui().gui.find("IDD_SKIRMISH_STAGING_DIALOG");
    return !d || d->get("IDC_GAME_TYPE_LIST") != nullptr;
}

ScriptStep step_select_game_type(int32_t type) {
    ScriptStep pick = step_select_row("IDD_SKIRMISH_STAGING_DIALOG", "IDC_GAME_TYPE_LIST", [type](AppProbe& a) {
        return static_cast<size_t>(std::max<int32_t>(a.ui().front.skirmish_game_type_row(type), 0));
    });
    auto inner = pick.run;
    pick.run = [inner](AppProbe& a, ui::InputFrame& f) {
        if (!a.ui().gui.find("IDD_SKIRMISH_STAGING_DIALOG")) return false;
        if (!staging_has_game_types(a)) {
            a.control().notes.push_back("skirmish staging has no IDC_GAME_TYPE_LIST: the dialog's default game type is played");
            return true;
        }
        return inner(a, f);
    };
    return pick;
}

// [port: Gabriel, 2026-11-13] a new campaign opens the mission holocron by itself once its first chapter is added, and
// the open summary holds the ticks: wait until that has happened (or the campaign added no chapter early on), then close
// the summary with its Close button like a player. Nothing to do when it never opened.
// #699: a step that runs `step` only when `dialog` is open at its first frame (else it is skipped).
ScriptStep step_if_open(std::string dialog, ScriptStep step) {
    auto skip = std::make_shared<bool>(false);
    auto checked = std::make_shared<bool>(false);
    return {step.name + " (if open)", [dialog, skip, checked, run = std::move(step.run)](AppProbe& a, ui::InputFrame& f) {
                if (!*checked) {
                    *checked = true;
                    *skip = a.ui().gui.find(dialog) == nullptr;
                }
                return *skip || run(a, f);
            },
            step.timeout_frames};
}

// As step_if_open, and skipped too when the open dialog has no `control` (a mod's own GUIDIALOGS.RC may drop it).
ScriptStep step_if_control(std::string dialog, std::string control, ScriptStep step) {
    auto skip = std::make_shared<bool>(false);
    auto checked = std::make_shared<bool>(false);
    return {step.name + " (if present)", [dialog, control, skip, checked, run = std::move(step.run)](AppProbe& a, ui::InputFrame& f) {
                if (!*checked) {
                    *checked = true;
                    const ui::GuiDialog* d = a.ui().gui.find(dialog);
                    *skip = d == nullptr || d->get(control) == nullptr;
                }
                return *skip || run(a, f);
            },
            step.timeout_frames};
}

// #699 / #1536: some mods open a pick of their own at campaign start through the Neutralize_Hero dialog (a dummy
// structure's Neutralize_Hero_Ability is its era / GC choice popup, and the GC script waits for the answer).
// Answer it like a player: select the first row, click Neutralize when present or double-click the row when the mod's
// GUIDIALOGS.RC omits the button; fall back to Cancel / Esc if that left the dialog open.
void answer_campaign_start_pick(std::vector<ScriptStep>& s) {
    const char* d = ui::dlg::kNeutralizeHero;
    s.push_back(step_if_control(d, "IDC_NEUTRALIZE_HERO_LISTBOX", step_select_row(d, "IDC_NEUTRALIZE_HERO_LISTBOX", [](AppProbe& a) {
        const ui::GuiDialog* dlg = a.ui().gui.find(ui::dlg::kNeutralizeHero);
        const ui::GuiControl* lb = dlg ? dlg->get("IDC_NEUTRALIZE_HERO_LISTBOX") : nullptr;
        if (dlg && dlg->get("IDC_NEUTRALIZE_HERO_BUTTON") == nullptr && lb && lb->items.size() > 2)
            return size_t{1};
        return size_t{0};
    })));
    s.push_back(step_if_control(d, "IDC_NEUTRALIZE_HERO_BUTTON", step_click_control(d, "IDC_NEUTRALIZE_HERO_BUTTON")));
    for (int click = 0; click < 2; ++click) {
        ScriptStep c = step_click_row(d, "IDC_NEUTRALIZE_HERO_LISTBOX", [](AppProbe& a) {
            const ui::GuiDialog* dlg = a.ui().gui.find(ui::dlg::kNeutralizeHero);
            const ui::GuiControl* lb = dlg ? dlg->get("IDC_NEUTRALIZE_HERO_LISTBOX") : nullptr;
            return lb && lb->selected >= 0 ? lb->selected : int32_t{0};
        });
        auto skip = std::make_shared<bool>(false);
        auto checked = std::make_shared<bool>(false);
        s.push_back({c.name + " (if no pick button)", [skip, checked, d, run = std::move(c.run)](AppProbe& a, ui::InputFrame& f) {
                         if (!*checked) {
                             *checked = true;
                             const ui::GuiDialog* dlg = a.ui().gui.find(d);
                             *skip = dlg == nullptr || dlg->get("IDC_NEUTRALIZE_HERO_LISTBOX") == nullptr ||
                                     dlg->get("IDC_NEUTRALIZE_HERO_BUTTON") != nullptr;
                         }
                         return *skip || run(a, f);
                     },
                     c.timeout_frames});
    }
    s.push_back(step_wait("campaign-start pick answered", [d, n = std::make_shared<uint32_t>(0)](AppProbe& a) {
                              return a.ui().gui.find(d) == nullptr || ++*n > 30;
                          }, 60));
    s.push_back(step_if_control(d, "IDC_NEUTRALIZE_HERO_CANCEL_BUTTON", step_click_control(d, "IDC_NEUTRALIZE_HERO_CANCEL_BUTTON")));
    s.push_back(step_if_open(d, step_key("close the campaign-start pick (Esc)", ui::vk::kEscape)));
    // FotR's story pauses the galaxy around its start pick (PAUSE_GALACTIC_GAME); a player resumes with the Pause key.
    ScriptStep key = step_key("resume a story-paused galaxy (Pause)", ui::vk::kPause);
    auto checked = std::make_shared<int>(0);  // 0 unchecked, 1 paused (press), 2 not paused (skip)
    s.push_back({key.name, [checked, run = std::move(key.run)](AppProbe& a, ui::InputFrame& f) {
                     if (*checked == 0) *checked = a.session() && a.session()->pause_requested() ? 1 : 2;
                     return *checked == 2 || run(a, f);
                 },
                 key.timeout_frames});
    s.push_back(step_wait("galaxy running", [](AppProbe& a) { return a.session() && !a.session()->pause_requested(); }, 120));
}

void close_auto_holocron(std::vector<ScriptStep>& s) {
    // #699: a mod's campaign-start pick (IDD_NEUTRALIZE_HERO_DIALOG) holds the holocron; answer it first.
    s.push_back(step_wait("campaign-start holocron or pick", [](AppProbe& a) {
                              return !a.summary_auto_open() || a.ui().gui.find(ui::dlg::kNeutralizeHero) != nullptr;
                          }, 600));
    answer_campaign_start_pick(s);
    s.push_back(step_wait("campaign-start holocron settled", [](AppProbe& a) { return !a.summary_auto_open(); }, 600));
    ScriptStep click = step_click_control(ui::dlg::kStorySummary, "IDC_SUMMARY_DIALOG_CLOSE_BUTTON");
    auto skip = std::make_shared<bool>(false);
    auto checked = std::make_shared<bool>(false);
    s.push_back({"close the campaign-start holocron", [skip, checked, run = std::move(click.run)](AppProbe& a, ui::InputFrame& f) {
                     if (!*checked) {
                         *checked = true;
                         *skip = !a.story_summary_open();
                     }
                     return *skip || run(a, f);
                 },
                 click.timeout_frames});
    s.push_back(step_wait("campaign-start holocron closed", [](AppProbe& a) { return !a.story_summary_open(); }, 300));
}

// ALAMO_SMOKE_HOLOCRON_DAY=<day>: the galaxy runs on to that galactic day (battle prompts auto-resolved, battle-end
// screens continued); every story popup on the way (a Story_Dialog_Popup chapter opens the summary: Thrawn's Revenge's
// intervention missions) is shot as game_campaign_popup_<n>.png and closed. The story summary shot then shows the goals
// those chapters left (the mod's missions arrive every few weeks, after the default shot's day).
void add_holocron_day_steps(std::vector<ScriptStep>& s) {
    const std::string v = env_or_empty("ALAMO_SMOKE_HOLOCRON_DAY");
    const int day = v.empty() ? 0 : std::atoi(v.c_str());
    if (day <= 0) return;
    for (int k = 0; k < 10; ++k) {
        auto popup = std::make_shared<bool>(false);
        // a click step finishes once: each battle-end screen gets a fresh one.
        auto cont = std::make_shared<ScriptStep>(step_click_control(ui::dlg::kBattleEnd, "IDC_CONTINUE_BUTTON"));
        s.push_back({"run to day " + std::to_string(day), [popup, day, frames = std::make_shared<uint64_t>(0), cont](AppProbe& a, ui::InputFrame& f) {
                         const galactic::GalacticSim* g = a.session() ? a.session()->galaxy() : nullptr;
                         if (a.session() && ++*frames % 600 == 0) {
                             const ui::GuiDialog* top = a.ui().gui.top();
                             std::printf("script: day %d of %d, tick %llu, paused %d, top dialog %s\n", g ? static_cast<int>(g->galactic_day()) : -1, day,
                                         static_cast<unsigned long long>(a.session()->ticks()), a.session()->paused() ? 1 : 0,
                                         top ? std::string(top->name()).c_str() : "-");
                             std::fflush(stdout);
                         }
                         if (a.story_summary_open() && a.ui().gui.find(ui::dlg::kStorySummary)) {
                             *popup = true;
                             return true;
                         }
                         if (a.choice_open()) {
                             a.hud_actions({ui::HudAction(ui::hud_act::BattleAutoResolve{})});
                             return false;
                         }
                         if (a.battle_end_open() && a.ui().gui.find(ui::dlg::kBattleEnd)) {
                             if (cont->run(a, f)) *cont = step_click_control(ui::dlg::kBattleEnd, "IDC_CONTINUE_BUTTON");
                             return false;
                         }
                         return g && static_cast<int>(g->galactic_day()) >= day;
                     },
                     400000});
        ScriptStep shot = step_shot("game_campaign_popup_" + std::to_string(k) + ".png");
        s.push_back({shot.name, [popup, run = std::move(shot.run)](AppProbe& a, ui::InputFrame& f) { return !*popup || run(a, f); },
                     shot.timeout_frames});
        ScriptStep close = step_click_control(ui::dlg::kStorySummary, "IDC_SUMMARY_DIALOG_CLOSE_BUTTON");
        s.push_back({"close the popup", [popup, run = std::move(close.run)](AppProbe& a, ui::InputFrame& f) {
                         return !*popup || !a.story_summary_open() || run(a, f);
                     },
                     close.timeout_frames});
        s.push_back(step_wait("popup closed", [](AppProbe& a) { return !a.story_summary_open(); }, 300));
    }
}

// Clicks list row `row` itself like a player (scrolled into view first). Unlike step_select_row it never clicks another
// row on the way: in the saved games tree a click on a group row opens / closes that group.
ScriptStep step_click_row(std::string dialog, std::string control, std::function<int32_t(AppProbe&)> row) {
    auto st = std::make_shared<ClickState>();
    auto px = std::make_shared<std::pair<int32_t, int32_t>>(0, 0);
    return {"click row of " + dialog + "/" + control, [st, px, dialog, control, row](AppProbe& a, ui::InputFrame& f) {
                if (st->phase > 0) return click_at(*st, f, px->first, px->second, ui::Button::Left);
                const ui::GuiDialog* d = a.ui().gui.find(dialog);
                if (!d || d != a.ui().gui.top()) return false;  // wait for the dialog
                const int32_t want = row(a);
                ui::Vec2f p{};
                if (!a.ui().gui.list_row_point(*d, control, want, p)) {
                    a.scroll_list_to(dialog, control, want);
                    if (!a.ui().gui.list_row_point(*d, control, want, p)) {
                        std::fprintf(stderr, "script: %s/%s has no visible row %d\n", dialog.c_str(), control.c_str(), static_cast<int>(want));
                        a.control().failed = true;
                        return true;
                    }
                }
                const ui::Vec2f q = a.ui().gui.canvas().canvas_to_pixel(p.x, p.y);
                *px = {static_cast<int32_t>(q.x), static_cast<int32_t>(q.y)};
                return click_at(*st, f, px->first, px->second, ui::Button::Left);
            },
            600};
}

ScriptStep step_shot(std::string file) {
    auto st = std::make_shared<int>(0);
    return {"shot " + file, [st, file](AppProbe& a, ui::InputFrame&) {
                if (a.options().png_dir.empty()) return true;
                if (*st == 0) {  // hold the sim while models stream and pipelines compile (presentation-only pause)
                    a.control().hold_sim = true;
                    a.control().shot_done = false;
                    *st = 1;
                    return false;
                }
                if (*st < 1000 && !(a.present_settled() && *st > 3)) {
                    ++*st;
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    return false;
                }
                if (a.control().shot_path.empty() && !a.control().shot_done) {
                    if (!a.present_settled()) a.control().notes.push_back(file + ": taken before everything settled" + std::string(a.galactic_settled() ? " (models ok" : " (models pending") + ", pipelines " + std::to_string(a.draw_stats().pending_pipeline) + ", translation " + std::to_string(a.draw_stats().translation_pending) + ")");
                    a.control().shot_path = a.options().png_dir + "/" + file;
                    return false;
                }
                if (!a.control().shot_done) return false;
                a.control().hold_sim = false;
                return true;
            },
            1200};
}

ScriptStep step_ticks(std::string name, uint64_t n) {
    auto start = std::make_shared<uint64_t>(~uint64_t{0});
    return {std::move(name), [start, n](AppProbe& a, ui::InputFrame&) {
                if (!a.session()) return false;
                if (*start == ~uint64_t{0}) *start = a.session()->ticks();
                return a.session()->ticks() >= *start + n;
            },
            20000};
}

// One key press (a frame with the key down and pressed, then idle frames).
ScriptStep step_key(std::string name, uint16_t key) {
    auto st = std::make_shared<int>(0);
    return {std::move(name), [st, key](AppProbe&, ui::InputFrame& f) {
                if (*st == 1) {
                    f.keys_down.set(key);
                    f.keys_pressed.set(key);
                }
                return ++*st > 3;
            },
            100};
}

// Pause (the Pause hotkey, slot 153 -> pause_event in the command stream): once the entry drained no tick runs while
// rendering continues; then resume. Checks the sim frame stands still for 20 frames. `shot` (not empty): a PNG of the
// paused frame (the pause banner / shell, #319 t04).
void add_pause_steps(std::vector<ScriptStep>& s, std::string shot) {
    s.push_back(step_key("pause key", ui::vk::kPause));
    s.push_back(step_wait("paused", [](AppProbe& a) { return a.session() && a.session()->paused(); }, 300));
    if (!shot.empty()) s.push_back(step_shot(std::move(shot)));
    auto frame0 = std::make_shared<uint64_t>(0);
    auto n = std::make_shared<int>(0);
    s.push_back({"sim stands still while paused", [frame0, n](AppProbe& a, ui::InputFrame&) {
                     if (*n == 0) *frame0 = a.session()->host().frame();
                     if (++*n < 20) return false;
                     if (a.session()->host().frame() != *frame0) {
                         std::fprintf(stderr, "script: the sim ticked while paused (%" PRIu64 " -> %" PRIu64 ")\n", *frame0, a.session()->host().frame());
                         a.control().failed = true;
                     }
                     return true;
                 },
                 100});
    s.push_back(step_key("resume key", ui::vk::kPause));
    s.push_back(step_wait("resumed", [](AppProbe& a) { return a.session() && !a.session()->paused() && !a.session()->pause_requested(); }, 300));
}

// A hotkey slot pressed with its current binding (key + modifier from the HotkeyTable).
ScriptStep step_hotkey(std::string name, uint16_t slot) {
    auto st = std::make_shared<int>(0);
    return {std::move(name), [st, slot](AppProbe& a, ui::InputFrame& f) {
                const ui::HotkeyBinding b = a.ui().hotkeys.binding(slot);
                if (b.key < 0) {
                    std::fprintf(stderr, "script: hotkey slot %u is unbound\n", slot);
                    a.control().failed = true;
                    return true;
                }
                if (*st == 1) {
                    if (b.mod == ui::HotkeyMod::Ctrl) f.keys_down.set(ui::vk::kControl);
                    if (b.mod == ui::HotkeyMod::Shift) f.keys_down.set(ui::vk::kShift);
                    if (b.mod == ui::HotkeyMod::Alt) f.keys_down.set(ui::vk::kAlt);
                    f.keys_down.set(static_cast<uint16_t>(b.key));
                    f.keys_pressed.set(static_cast<uint16_t>(b.key));
                }
                return ++*st > 3;
            },
            100};
}


// Encyclopedia: the camera looks at a world object (battle: a local unit, galactic: a planet) so it sits under the
// cursor at the screen centre (where the idle script frames keep it, through the following shot too); done once the
// pop-up was drawn for a few frames.
// #695 the galactic pick at a pixel: the planet under it, 0 = none (the hover's own test, app_screens.cpp).
uint32_t galactic_planet_at(AppProbe& a, int32_t x, int32_t y) {
    const ui::View v = ui::make_view(a.galactic_params(), a.width(), a.height());
    const std::vector<ui::PickSphere> items = a.pick_items();
    const auto hit = ui::pick_spheres(items, ui::pixel_ray(v, x, y));
    return hit && items[*hit].kind == ui::PickKind::Planet ? items[*hit].id : 0u;
}

ScriptStep step_encyclopedia(std::string name) {
    auto aimed = std::make_shared<bool>(false);
    auto shown0 = std::make_shared<uint64_t>(~uint64_t{0});
    auto waited = std::make_shared<uint32_t>(0);
    auto aims = std::make_shared<uint32_t>(0);
    auto since_aim = std::make_shared<uint32_t>(0);
    auto target = std::make_shared<ui::Vec3>();
    auto target_id = std::make_shared<uint32_t>(0);
    return {std::move(name), [aimed, shown0, waited, aims, since_aim, target, target_id](AppProbe& a, ui::InputFrame& f) {
                // The pop-up's delay is wall time: the sim is held meanwhile (presentation-only) so the ticks of the
                // run stay independent of the machine's speed (the CRC log compares across compilers).
                a.control().hold_sim = true;
                if (*shown0 == ~uint64_t{0}) *shown0 = a.encyclopedia_shown();
                // in a battle, while nothing is under the cursor 60 frames after an aim, aim at the next local unit
                // (a mod's first local unit can be one the pick cannot hit: the Remake's and FotR's start fighters sit in the
                // station's hangar). The camera only; the sim stays held.
                if (*aimed && a.screen() == Screen::Battle && a.hover_ship() == 0 && a.encyclopedia_shown() <= *shown0 && ++*since_aim >= 60) *aimed = false;
                // #695 on the galactic map the cursor goes to the aimed planet's pixel: the look-at sits on the
                // Galactic_Scroll_Plane, so under the pitched camera a planet off that plane is not at the screen's centre
                // (EAW-Remake's Web Way planets). Still no planet under it 60 frames after an aim: the next planet.
                // mouse_inside stays as the idle frame has it (false: no edge scrolling), and the pixel stays on screen.
                if (*aimed && a.screen() == Screen::Galactic) {
                    const ui::View v = ui::make_view(a.galactic_params(), a.width(), a.height());
                    float sx = 0.0f, sy = 0.0f;
                    if (ui::project(v, *target, sx, sy)) {
                        f.mouse_x = std::clamp(static_cast<int32_t>(sx), 0, static_cast<int32_t>(a.width()) - 1);
                        f.mouse_y = std::clamp(static_cast<int32_t>(sy), 0, static_cast<int32_t>(a.height()) - 1);
                    }
                }
                if (*aimed && a.screen() == Screen::Galactic && a.encyclopedia_shown() <= *shown0 && ++*since_aim >= 60) {
                    if (galactic_planet_at(a, a.mouse_x(), a.mouse_y()) == 0) *aimed = false;
                    *since_aim = 0;
                }
                if (!*aimed) {
                    if (a.screen() == Screen::Battle && a.battle_active()) {
                        // The local units: the selection the control-group steps left, else the owner test.
                        const auto drawn = a.drawn_units();
                        std::vector<const DrawnUnit*> local;
                        const std::vector<objects::ObjectId>* sel =
                            a.session() ? &a.session()->host().selection(static_cast<uint8_t>(a.local_player())) : nullptr;
                        // Only units the mouse can pick (not Lua-hidden or contained: the EAW-Remake's Z-layer scripts hide
                        // selectable helper objects, OBJECT_SCRIPTS §10.3).
                        const ui::WorldPickTests* pt = a.world_pick_tests();
                        auto pickable = [pt](uint32_t id) { return !pt || !pt->skip || !pt->skip(id); };
                        for (const DrawnUnit& o : drawn)
                            if (sel && std::find(sel->begin(), sel->end(), o.id) != sel->end() && pickable(static_cast<uint32_t>(o.id)))
                                local.push_back(&o);
                        if (local.empty())
                            for (const DrawnUnit& o : drawn)
                                if (o.owner == a.local_player() && a.unit_moves(o.id))
                                    local.push_back(&o);
                        if (!local.empty()) {
                            const DrawnUnit& o = *local[*aims % local.size()];
                            a.battle_camera().jump_to({o.position.x, o.position.y, o.position.z});
                            *target = {o.position.x, o.position.y, o.position.z};
                            *target_id = static_cast<uint32_t>(o.id);
                            ++*aims;
                            *since_aim = 0;
                            *aimed = true;
                        }
                    } else if (a.screen() == Screen::Galactic) {
                        // #700: only revealed planets: an unrevealed one shows no pop-up (#1030, 0x2e2910 [H]), and
                        // EAW-Remake's Web Way opens with its first planets unrevealed.
                        const galactic::GalacticSim* g = a.session() ? a.session()->galaxy() : nullptr;
                        auto revealed = [g](uint32_t id) {
                            if (!g) return true;
                            for (size_t i = 0; i < g->planets().size(); ++i)
                                if (static_cast<uint32_t>(g->store().id(g->planets()[i].object)) == id)
                                    return g->planet_revealed_raw(static_cast<PlanetIndex>(i));
                            return true;
                        };
                        std::vector<ui::PickSphere> planets;
                        for (const ui::PickSphere& s : a.pick_items())
                            if (s.kind == ui::PickKind::Planet && revealed(s.id)) planets.push_back(s);
                        if (!planets.empty()) {
                            const ui::PickSphere& s = planets[*aims % planets.size()];
                            a.galactic_camera().set_look_at(s.center);
                            *target = s.center;
                            *target_id = s.id;
                            ++*aims;
                            *since_aim = 0;
                            *aimed = true;
                        }
                    }
                    return false;
                }
                if (a.encyclopedia_shown() <= *shown0 + 2) {
                    if (++*waited == 600) {  // what the hover sees when the pop-up does not come
                        uint32_t hover_type = ~0u;
                        for (const ui::HudUnit& u : a.hud_units())
                            if (u.id == a.hover_ship()) hover_type = u.type;
                        uint32_t with_icon = 0;
                        for (const ui::HudUnit& u : a.hud_units())
                            if (u.owner >= 0 && u.type < a.ui().hud_types.size() && !a.ui().hud_types[u.type].icon_name.empty()) ++with_icon;
                        const int32_t mx = a.mouse_x(), my = a.mouse_y();
                        std::printf("script: encyclopedia wait - hover %u (type %u), %zu hud units (%u with an icon), panel %s, shown "
                                    "object %u, %zu pop-up frames, %u aims, mouse %d,%d, hud component %d, dialog hit %d\n",
                                    a.hover_ship(), hover_type, a.hud_units().size(), with_icon,
                                    a.encyclopedia().stage() == ui::EncyclopediaPanel::Stage::Shown ? "shown" : "hidden", a.encyclopedia().shown_object(),
                                    static_cast<size_t>(a.encyclopedia_shown() - *shown0), *aims, mx, my, a.hover_component(),
                                    a.ui().gui.hit(mx, my) ? 1 : 0);
                        const ui::Vec3 la = a.screen() == Screen::Galactic ? a.galactic_camera().look_at() : a.battle_camera().look_at();
                        std::printf("script:   last aim %.0f,%.0f,%.0f, camera look-at %.0f,%.0f,%.0f\n", target->x, target->y,
                                    target->z, la.x, la.y, la.z);
                        if (a.screen() == Screen::Galactic) {  // the aimed planet, its type and the planet under the mouse
                            const uint32_t under = galactic_planet_at(a, mx, my);
                            int64_t type = -1;
                            for (const DrawnPlanet& p : a.drawn_planets())
                                if (static_cast<uint32_t>(p.id) == *target_id) type = static_cast<int64_t>(p.type);
                            const std::string tname = type >= 0 && static_cast<size_t>(type) < a.data().types.size()
                                                          ? std::string(a.data().types.name(static_cast<objects::TypeIndex>(type)))
                                                          : std::string("-");
                            std::printf("script:   galactic aim planet %u type %s, planet under the mouse %u\n", *target_id, tname.c_str(), under);
                        }
                        if (const ui::WorldPickTests* pt = a.world_pick_tests(); pt && pt->precise) {
                            const uint32_t w = a.width(), h = a.height();
                            const ui::View v = ui::make_view(a.battle_params(), w, h);
                            const tactical::Ray ray = ui::pixel_ray(v, mx, my);
                            float t = 0.0f;
                            const ui::PreciseOutcome po = pt->precise(*target_id, ray, t);
                            ui::Vec3 c{};
                            const float r = pt->sphere ? pt->sphere(*target_id, c) : 0.0f;
                            std::printf("script:   aimed object %u: precise %d (t %.1f), override sphere %.1f, skipped %d\n",
                                        *target_id, static_cast<int>(po), t, r, pt->skip && pt->skip(*target_id) ? 1 : 0);
                            if (const auto b = sim::live_battle_view(a.session() ? a.session()->battle() : nullptr)) {
                                const objects::ObjectId box = b->contained_by(static_cast<objects::ObjectId>(*target_id));
                                std::string box_type = "-";
                                for (const ui::HudUnit& u : a.hud_units())
                                    if (u.id == static_cast<uint32_t>(box) && u.type < a.ui().hud_types.size()) box_type = a.ui().hud_types[u.type].name;
                                std::printf("script:   contained by %u (%s, a hud unit: %s)\n", static_cast<uint32_t>(box), box_type.c_str(),
                                            box_type == "-" ? "no" : "yes");
                            }
                        }
                        uint32_t shown_units = 0;
                        for (const ui::HudUnit& u : a.hud_units())
                            if (u.owner == a.local_player() && u.type < a.ui().hud_types.size() && shown_units++ < 6)
                                std::printf("script:   local hud unit %u %s icon '%s'\n", u.id, a.ui().hud_types[u.type].name.c_str(),
                                            a.ui().hud_types[u.type].icon_name.c_str());
                    }
                    return false;
                }
                a.control().hold_sim = false;
                return true;
            },
            1200};
}

// Screen smokes (opt-in: ALAMO_SMOKE_SCREENS=1, so the default smoke stays as it is; with ALAMO_PSEUDO_LOC=1 they show
// overflow, QA U2 / U4). None sends a command or moves a tick: the CRC log matches the default run's.
// Unit tooltip: the visible unit with the most tooltip text under the cursor with the sim held, `file` when the pop-up is up;
// the camera goes back where it was.
ScriptStep step_unit_tooltip(std::string file) {
    struct State {
        int phase = 0;
        uint32_t target = 0, n = 0;
        ui::Vec3 look{};
        ScriptStep shot;
    };
    auto st = std::make_shared<State>();
    st->shot = step_shot(std::move(file));
    return {"unit tooltip", [st](AppProbe& a, ui::InputFrame& f) {
                if (a.screen() != Screen::Battle || !a.battle_active()) return false;
                a.control().hold_sim = true;
                if (st->phase == 0) {  // aim: the cursor stays in the middle of the screen
                    size_t most = 0;
                    ui::Vec3 at{};
                    for (const ui::HudUnit& u : a.hud_units()) {
                        if (u.type >= a.data().types.size()) continue;
                        const ui::EncyclopediaEntry e = encyclopedia_entry(a.data(), a.ui().text, a.ui().hud_types, u.type);
                        size_t len = e.header.size() + e.description.size();
                        for (const ui::EncyclopediaRow& r : e.rows) len += r.left.size() + r.right.size() + r.center.size();
                        if (len > most) {
                            most = len;
                            st->target = u.id;
                            at = u.position;
                        }
                    }
                    if (st->target == 0) {
                        a.control().notes.push_back("unit tooltip: no unit on the HUD");
                        a.control().hold_release = true;
                        return true;
                    }
                    st->look = a.battle_camera().look_at();
                    a.battle_camera().jump_to(at);
                    st->phase = 1;
                    return false;
                }
                if (st->phase == 1) {
                    if (a.encyclopedia().shown_object() != st->target && ++st->n <= 150) return false;
                    if (a.encyclopedia().shown_object() != st->target) a.control().notes.push_back("unit tooltip: another object under the cursor");
                    st->phase = 2;
                    return false;
                }
                if (!st->shot.run(a, f)) return false;
                a.battle_camera().jump_to(st->look);
                a.control().hold_sim = true;
                a.control().hold_release = true;  // no ticks on this frame: the next step runs when it would have without this one
                return true;
            },
            3000};
}

// Victory screen: over the open battle-end screen, the real type names with the longest labels and large counts (a smoke
// battle loses few units, QA U2 needs "Skipray Blastboat x12"), 14 rows on your side so its scrollbar shows too. Continue closes
// it as usual: the screen's data is display only.
ScriptStep step_victory_screen(std::string file) {
    struct State {
        bool shown = false;
        ScriptStep shot;
    };
    auto st = std::make_shared<State>();
    st->shot = step_shot(std::move(file));
    return {"victory screen", [st](AppProbe& a, ui::InputFrame& f) {
                if (st->shown) return st->shot.run(a, f);
                std::vector<std::pair<std::u32string, objects::TypeIndex>> names;
                for (objects::TypeIndex t = 0; t < a.data().types.size() && t < a.ui().hud_types.size(); ++t)
                    if (const std::string_view id = a.data().types.get_string(t, "Text_ID");
                        !id.empty() && a.ui().text.find(id) && !a.ui().hud_types[t].icon_name.empty())
                        names.emplace_back(type_label(a.data(), a.ui().text, t), t);
                std::stable_sort(names.begin(), names.end(), [](const auto& x, const auto& y) { return x.first.size() > y.first.size(); });
                ui::BattleEndInfo info;
                info.victory = true;
                info.planet = a.battle_place();
                info.battle_seconds = 3599;
                info.bounty = 123456;
                info.your_loss_value = 1234567;
                info.enemy_loss_value = 7654321;
                info.your_efficiency = 100;
                info.enemy_efficiency = 100;
                info.can_save_replay = false;
                for (size_t i = 0; i < names.size() && i < 20; ++i) {
                    ui::BattleEndUnit u;
                    u.name = names[i].first;
                    u.icon = a.ui().hud_types[names[i].second].icon_name;
                    u.count = i % 2 != 0 ? 12 : 1;
                    (i < 14 ? info.your_losses : info.enemy_losses).push_back(std::move(u));
                }
                if (!a.show_battle_end(info)) a.control().notes.push_back("victory screen: dialog missing");
                st->shown = true;
                return false;
            },
            1400};
}
// ALAMO_SMOKE_SKIRMISH_FACTION=<row> plays that row of slot 0's faction combo (default: the dialog's own
// choice, row 0 on a fresh profile as in retail, SKIRMISH_SETUP 2.8). A mod whose row 0 is a list header with nothing to
// field (Age of Legends) names a real faction row; retail kept the faction picked last in the player profile.

}  // namespace alamo_game_app::script
