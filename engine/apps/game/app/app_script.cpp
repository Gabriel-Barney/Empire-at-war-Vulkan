// alamo_game App: the scripted smoke steps (split from game_main.cpp). The step helpers shared with the save / load smoke
// (app_script_saveload.cpp) are declared in app_script.hpp.
#include "app_script.hpp"
#include "game_app.hpp"  // the types the steps use (Options, the UI and game headers); App itself is private


namespace alamo_game_app {

namespace script {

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

// #699: some mods open a pick of their own at campaign start through the Neutralize_Hero dialog (Fall of the Republic:
// a dummy structure's Neutralize_Hero_Ability is its era / GC choice popup, and the GC script waits for the answer).
// Answer it like a player: the first row, then Neutralize; the dialog's Cancel if that left it open.
void answer_campaign_start_pick(std::vector<ScriptStep>& s) {
    const char* d = ui::dlg::kNeutralizeHero;
    s.push_back(step_if_control(d, "IDC_NEUTRALIZE_HERO_LISTBOX", step_select_row(d, "IDC_NEUTRALIZE_HERO_LISTBOX", [](AppProbe&) { return size_t{0}; })));
    s.push_back(step_if_control(d, "IDC_NEUTRALIZE_HERO_BUTTON", step_click_control(d, "IDC_NEUTRALIZE_HERO_BUTTON")));
    s.push_back(step_wait("campaign-start pick answered", [d, n = std::make_shared<uint32_t>(0)](AppProbe& a) {
                              return a.ui().gui.find(d) == nullptr || ++*n > 30;
                          }, 60));
    s.push_back(step_if_control(d, "IDC_NEUTRALIZE_HERO_CANCEL_BUTTON", step_click_control(d, "IDC_NEUTRALIZE_HERO_CANCEL_BUTTON")));
    // A mod's own GUIDIALOGS.RC may give the dialog no buttons (FotR: the list only). Retail's handler 0xd2250 picks only
    // on IDC_NEUTRALIZE_HERO_BUTTON and closes on its other event kind [M: Esc]; the port's Esc is the dialog's Cancel.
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
                         if (a.story_summary_open() && a.ui().gui.find(ui::dlg::kStorySummary)) return *popup = true;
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
                    if (!a.present_settled()) a.control().notes.push_back(file + ": taken before everything settled" + std::string(a.galactic_view().settled() ? " (models ok" : " (models pending") + ", pipelines " + std::to_string(a.draw_stats().pending_pipeline) + ", translation " + std::to_string(a.draw_stats().translation_pending) + ")");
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
void add_pause_steps(std::vector<ScriptStep>& s, std::string shot = {}) {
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


// Battle: control group 1 = the selection (Ctrl+1), then '1' twice within a second: the recall plus the camera jump to the
// group's centroid (SimHost::control_group through CameraFocus::group).
// [port: Gabriel] fleet groups (--fleet-groups only, #174): N makes a group of the selection, Y locks it; the selected-unit
// bar then shows the group's framed run under its header tab (checked, and shot as <prefix>_fleet_groups.png).
std::pair<int32_t, int32_t> free_ground_pixel(AppProbe& a);  // below: a ground pixel with no object under it

void add_fleet_group_steps(std::vector<ScriptStep>& s, const std::string& prefix) {
    const auto press = [](const char* name, char key) {
        return ScriptStep{name, [key](AppProbe&, ui::InputFrame& f) {
                              static int n = 0;
                              if (++n == 2) {
                                  f.keys_down.set(ui::vk::key(key));
                                  f.keys_pressed.set(ui::vk::key(key));
                              }
                              const bool done = n > 4;
                              if (done) n = 0;
                              return done;
                          },
                          100};
    };
    const auto own_group = [](AppProbe& a) -> const sim::FleetGroup* {
        const sim::TacticalBattle* b = a.battle();
        if (!b) return nullptr;
        for (const sim::FleetGroup& g : sim::LiveBattleReadView(*b).fleet_groups())
            if (static_cast<int32_t>(g.owner) == a.local_player()) return &g;
        return nullptr;
    };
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
                         std::fprintf(stderr, "script: no fleet group tab in the selected-unit bar\n");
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
                     if (!a.battle_view().active() || a.screen() != Screen::Battle) return false;
                     const uint8_t bit = ui::button_bit(ui::Button::Right);
                     if (st->phase < 0) {  // released last frame: done
                         std::printf("script: fleet groups: move preview shown while aiming %d\n", st->shown ? 1 : 0);
                         if (!st->shown) {
                             std::fprintf(stderr, "script: no fleet group move preview while aiming\n");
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

void add_control_group_steps(std::vector<ScriptStep>& s) {
    // per-step counters: a run with a second battle (ALAMO_SMOKE_INVADE) adds these steps again
    s.push_back({"assign control group 1 (Ctrl+1)", [n = std::make_shared<int>(0)](AppProbe&, ui::InputFrame& f) {
                     if (++*n == 2) {
                         f.keys_down.set(ui::vk::kControl);
                         f.keys_down.set(ui::vk::key('1'));
                         f.keys_pressed.set(ui::vk::key('1'));
                     }
                     return *n > 4;
                 },
                 100});
    s.push_back(step_wait("group 1 assigned", [](AppProbe& a) {
        return a.session() && !a.session()->host().control_group(static_cast<uint8_t>(a.local_player()), 1).empty();
    }, 300));
    s.push_back({"recall group 1 twice (camera jump)", [n = std::make_shared<int>(0)](AppProbe& a, ui::InputFrame& f) {
                     ++*n;
                     if (*n == 1) a.battle_camera().jump_to({0.0f, 0.0f, 0.0f});
                     if (*n == 3 || *n == 6) {
                         f.keys_down.set(ui::vk::key('1'));
                         f.keys_pressed.set(ui::vk::key('1'));
                     }
                     if (*n < 20) return false;
                     const std::vector<objects::ObjectId>& g = a.session()->host().control_group(static_cast<uint8_t>(a.local_player()), 1);
                     double x = 0, y = 0;
                     uint32_t k = 0;
                     for (const render::SnapshotObject& o : a.battle_view().frame().objects)
                         if (std::binary_search(g.begin(), g.end(), o.id)) {
                             x += o.position.x;
                             y += o.position.y;
                             ++k;
                         }
                     const ui::CameraParams cp = a.battle_view().camera_params(a.width(), a.height());
                     const double dx = cp.target.x - (k ? x / k : 0.0), dy = cp.target.y - (k ? y / k : 0.0);
                     std::printf("script: control group 1: %zu units, camera %.0f units from their centroid\n", g.size(), std::sqrt(dx * dx + dy * dy));
                     if (k == 0 || dx * dx + dy * dy > 400.0 * 400.0) {
                         std::fprintf(stderr, "script: the camera did not jump to control group 1\n");
                         a.control().failed = true;
                     }
                     return true;
                 },
                 100});
}

// Encyclopedia: the camera looks at a world object (battle: a local unit, galactic: a planet) so it sits under the
// cursor at the screen centre (where the idle script frames keep it, through the following shot too); done once the
// pop-up was drawn for a few frames.
// #695 the galactic pick at a pixel: the planet under it, 0 = none (the hover's own test, app_screens.cpp).
uint32_t galactic_planet_at(AppProbe& a, int32_t x, int32_t y) {
    const ui::View v = ui::make_view(a.galactic_view().camera_params(a.width(), a.height()), a.width(), a.height());
    const std::vector<ui::PickSphere> items = a.galactic_view().pick_items();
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
                    const ui::View v = ui::make_view(a.galactic_view().camera_params(a.width(), a.height()), a.width(), a.height());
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
                    if (a.screen() == Screen::Battle && a.battle_view().active()) {
                        // The local units: the selection the control-group steps left, else the owner test.
                        std::vector<const render::SnapshotObject*> local;
                        const std::vector<objects::ObjectId>* sel =
                            a.session() ? &a.session()->host().selection(static_cast<uint8_t>(a.local_player())) : nullptr;
                        // Only units the mouse can pick (not Lua-hidden or contained: the EAW-Remake's Z-layer scripts hide
                        // selectable helper objects, OBJECT_SCRIPTS §10.3).
                        const ui::WorldPickTests* pt = a.world_pick_tests();
                        auto pickable = [pt](uint32_t id) { return !pt || !pt->skip || !pt->skip(id); };
                        for (const render::SnapshotObject& o : a.battle_view().frame().objects)
                            if (sel && std::find(sel->begin(), sel->end(), o.id) != sel->end() && pickable(static_cast<uint32_t>(o.id)))
                                local.push_back(&o);
                        if (local.empty())
                            for (const render::SnapshotObject& o : a.battle_view().frame().objects)
                                if (o.owner == a.local_player() && a.unit_moves(o.id))
                                    local.push_back(&o);
                        if (!local.empty()) {
                            const render::SnapshotObject& o = *local[*aims % local.size()];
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
                        for (const ui::PickSphere& s : a.galactic_view().pick_items())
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
                            for (const render::GalacticPlanetSnap& p : a.galactic_view().frame().planets)
                                if (static_cast<uint32_t>(p.id) == *target_id) type = static_cast<int64_t>(p.type);
                            const std::string tname = type >= 0 && static_cast<size_t>(type) < a.data().types.size()
                                                          ? std::string(a.data().types.name(static_cast<objects::TypeIndex>(type)))
                                                          : std::string("-");
                            std::printf("script:   galactic aim planet %u type %s, planet under the mouse %u\n", *target_id, tname.c_str(), under);
                        }
                        if (const ui::WorldPickTests* pt = a.world_pick_tests(); pt && pt->precise) {
                            const uint32_t w = a.width(), h = a.height();
                            const ui::View v = ui::make_view(a.battle_view().camera_params(w, h), w, h);
                            const tactical::Ray ray = ui::pixel_ray(v, mx, my);
                            float t = 0.0f;
                            const ui::PreciseOutcome po = pt->precise(*target_id, ray, t);
                            ui::Vec3 c{};
                            const float r = pt->sphere ? pt->sphere(*target_id, c) : 0.0f;
                            std::printf("script:   aimed object %u: precise %d (t %.1f), override sphere %.1f, skipped %d\n",
                                        *target_id, static_cast<int>(po), t, r, pt->skip && pt->skip(*target_id) ? 1 : 0);
                            if (const sim::TacticalBattle* b = a.session() ? a.session()->battle() : nullptr) {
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
                if (a.screen() != Screen::Battle || !a.battle_view().active()) return false;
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
                    u.count = i % 2 ? 12 : 1;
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
// Ctrl+Y (the SelectAll hotkey slot's default). a mod's start forces can arrive later than the base game's (they
// hyperspace in): while the press selected nothing, it is pressed again every 30 frames until a unit is selected.
// with `none`, a press that still selects nothing after 1500 frames sets *none (a mod start without local units,
// Age of Legends' land skirmish in retail too, modc t09 A4) and the step passes.
ScriptStep step_select_all(std::shared_ptr<bool> none = nullptr) {
    auto st = std::make_shared<int>(0);
    return {"select all", [st, none](AppProbe& a, ui::InputFrame& f) {
                if (*st % 30 == 1) {
                    f.keys_down.set(ui::vk::kControl);
                    f.keys_down.set(ui::vk::key('Y'));
                    f.keys_pressed.set(ui::vk::key('Y'));
                }
                if (++*st <= 3) return false;
                const std::vector<objects::ObjectId>* sel =
                    a.session() ? &a.session()->host().selection(static_cast<uint8_t>(a.local_player())) : nullptr;
                // a selection of static objects only (Fall of the Republic's start defense stations, its bought
                // ships arriving later) is pressed again until a unit that can move is in it; after 300 frames it is kept.
                bool moves = !sel;
                if (sel)
                    for (const objects::ObjectId id : *sel) moves = moves || a.unit_moves(id);
                const bool any = !sel || (!sel->empty() && (moves || *st >= 300));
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
constexpr int kNoEnemyFrames = 450;
ScriptStep step_attack_enemy(const std::shared_ptr<bool>& no_enemy, bool shift = false) {
    auto waited = std::make_shared<int>(0);
    auto st = std::make_shared<ClickState>();
    auto target = std::make_shared<uint32_t>(0);
    auto px = std::make_shared<std::pair<int32_t, int32_t>>(0, 0);
    auto settle = std::make_shared<int>(0);
    auto probe = std::make_shared<int32_t>(0);
    return {shift ? "shift+right-click an enemy" : "right-click an enemy", [st, target, px, settle, shift, probe, no_enemy, waited](AppProbe& a, ui::InputFrame& f) {
                if (*no_enemy) return true;
                if (!a.session() || !a.battle_view().active() || a.screen() != Screen::Battle) return false;
                const render::InterpolatedFrame& fr = a.battle_view().frame();
                const render::SnapshotObject* t = nullptr;
                // only an enemy the mouse can pick (not Lua-hidden or contained: the EAW-Remake hides helper objects).
                const ui::WorldPickTests* pt = a.world_pick_tests();
                for (const render::SnapshotObject& o : fr.objects)
                    if (*target == 0 ? (o.owner >= 0 && o.owner != a.local_player() && (o.flags & render::kSnapDying) == 0 &&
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
                    const ui::View v = ui::make_view(a.battle_view().camera_params(a.width(), a.height()), a.width(), a.height());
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
                        const ui::View v = ui::make_view(a.battle_view().camera_params(a.width(), a.height()), a.width(),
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
    for (const render::SnapshotObject& o : a.battle_view().frame().objects)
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
    const ui::View v = ui::make_view(a.battle_view().camera_params(a.width(), a.height()), a.width(), a.height());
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
ScriptStep step_move_ground(bool shift = false) {
    static constexpr int kGroundShifts = 6;  // +-1, +-2, +-3 half distances: 10 + 6 x 9 settle frames fit the 100-frame step
    auto st = std::make_shared<ClickState>();
    auto px = std::make_shared<std::pair<int32_t, int32_t>>(0, 0);
    auto settle = std::make_shared<int>(0);
    auto shifts = std::make_shared<int>(0);
    auto origin = std::make_shared<ui::Vec3>();
    return {shift ? "shift+right-click the ground" : "right-click the ground",
            [st, px, settle, shifts, origin, shift](AppProbe& a, ui::InputFrame& f) {
                if (!a.battle_view().active() || a.screen() != Screen::Battle) return false;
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
                if (!a.battle_view().active() || a.screen() != Screen::Battle) return false;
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
                    auto seen_type = [&a](const ui::PickSphere& p) -> std::string {
                        if (p.kind != ui::PickKind::Planet) return {};
                        for (const render::GalacticPlanetSnap& ps : a.galactic_view().frame().planets)
                            if (static_cast<uint32_t>(ps.id) == p.id && !(ps.flags & render::kGalFogged))
                                return ps.type < a.data().types.size() ? std::string(a.data().types.name(ps.type)) : std::string("?");
                        return {};
                    };
                    bool any_wanted = false;
                    for (const ui::PickSphere& p : a.galactic_view().pick_items())
                        any_wanted = any_wanted || (!want.empty() && ascii_iequals(seen_type(p), want));
                    if (!want.empty() && !any_wanted) a.control().notes.push_back("zoom light: " + want + " not seen by the local player, zoomed the first seen planet");
                    for (const ui::PickSphere& p : a.galactic_view().pick_items()) {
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
                    const ui::View v = ui::make_view(a.galactic_view().camera_params(a.width(), a.height()), a.width(), a.height());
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
                const sim::BattleStats* stats = a.battle_stats();
                if (!stats || !a.battle_view().active() || a.screen() != Screen::Battle) return false;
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
                if (land && a.battle_view().stats().corpses == 0) a.control().notes.push_back("land combat: no corpse drawn yet");
#ifdef ALAMO_SIM_HAVE_ANIM
                // Animation feed: land infantry / vehicles walk, idle and attack (anim plays); every battle's shots flash
                // muzzles. FoC's space capital ships ship no idle / move / attack clips (only _D_DIE_00), so space
                // skirmishes legitimately log 0 anim plays.
                if (const sim::SimAnimation* an = a.session()->animation()) {
                    if (land && bs.anim_plays == 0) a.control().notes.push_back("land combat: no animation played");
                    if (an->stats().muzzle_flashes == 0) a.control().notes.push_back("combat: no muzzle flash");
                }
#endif
                // a mod may draw its bolts as projectile models (Thrawn's Revenge: Proj_Space_Laser_*.alo) instead of
                // procedural lasers; only a battle with neither is noted. Vanilla lines unchanged.
                if (!land && a.battle_view().stats().lasers_peak == 0)
                    a.control().notes.push_back(a.battle_view().stats().model_projectiles_peak > 0
                                           ? "space combat: no procedural laser bolt drawn (" + std::to_string(a.battle_view().stats().model_projectiles_peak) +
                                                 " model projectiles peak)"
                                           : std::string("space combat: no laser bolt drawn"));
                std::printf("script: %s combat - %" PRIu64 " shots, %" PRIu64 " hits, %u deaths, %u corpse draws, %" PRIu64 " scorch decals, %u anim plays, %u peak laser bolts, %u impact / death effects\n",
                            land ? "land" : "space", bs.shots, bs.hits, bs.deaths, a.battle_view().stats().corpses, a.battle_view().stats().decals, bs.anim_plays,
                            a.battle_view().stats().lasers_peak, bs.particles);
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
                if (!a.session() || !a.battle_view().active() || a.screen() != Screen::Battle) return true;  // the battle ended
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

// Battle (P4 host): a reinforcement from the pad - the pad's BeginReinforcement action for the first reserve, then a left
// click in the world at the screen centre (the camera is on the local units) = the drop point -> Reinforce in the command
// stream. A drop the cap refuses (QueueFull) is repeated every 90 frames until one deployed or 900 frames passed (the
// battle may end first). Without reserves: a note after 60 frames.
constexpr int kSmokeSkirmishBuys = 14;  // units bought in the space skirmish smoke (more than the space unit cap holds)
constexpr const char* kSmokeSkirmishBuyType = "Corellian_Corvette";
ScriptStep step_reinforce() {
    struct State {
        int phase = 0;
        uint32_t n = 0, next = 0;
        uint64_t rejected0 = 0;
        ClickState click;
    };
    auto st = std::make_shared<State>();
    return {"reinforcement drop", [st](AppProbe& a, ui::InputFrame& f) {
                const sim::TacticalBattle* b = a.session() ? a.session()->battle() : nullptr;
                if (!b || a.screen() != Screen::Battle || !a.battle_view().active()) {
                    if (st->n > 0) a.control().notes.push_back("reinforcement: the battle ended before a drop deployed");
                    return st->n > 0;
                }
                if (st->n++ == 0) st->rejected0 = a.session()->order_stats().rejected;
                const uint64_t refused = a.session()->order_stats().rejected - st->rejected0;
                if (a.session()->order_stats().reinforcements > 0 || (a.reinforce_drops() > 0 && refused > 0 && st->n >= st->next)) {
                    // Deployed, or answered QueueFull (the cap is full until a unit dies; deployment after a loss is covered
                    // by alamo_game_session_tests).
                    std::printf("script: reinforcement drop answered: %s after %" PRIu64 " drop(s), %" PRIu64 " refused\n",
                                a.session()->order_stats().reinforcements > 0 ? "deployed" : "refused (cap full)", a.reinforce_drops(), refused);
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
                    if (st->n > 60 && a.reinforce_drops() == 0 && !a.reinforce_available(pool[0].galactic_id)) {
                        std::printf("script: reinforcement drop answered: pick refused (cap full)\n");
                        return true;
                    }
                    ui::HudAction act(ui::hud_act::BeginReinforcement{static_cast<uint32_t>(pool[0].galactic_id)});
                    a.hud_actions({act});
                    st->phase = 1;
                    return false;
                }
                if (click_at(st->click, f, static_cast<int32_t>(a.width() / 2), static_cast<int32_t>(a.height() / 2), ui::Button::Left)) {
                    st->click = {};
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
                if (!a.session() || a.screen() != Screen::Battle || !a.battle_view().active()) return false;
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
                if (!a.session() || a.screen() != Screen::Battle || !a.battle_view().active()) return false;
                if (st->phase == 0) {
                    a.control().hold_sim = true;  // presentation-only hold: no tick runs during the step (the later steps keep their ticks)
                    ui::hud_act::BeginAbilityTargeting pick;
                    pick.ability_type = 30;  // TRACTOR_BEAM: an object pick
                    pick.users = a.selection();
                    const ui::HudAction act(std::move(pick));
                    st->routed0 = a.session()->order_stats().routed;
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
                const bool ok = !a.targeting().active() && a.targeting().cancelled() >= 1 && a.session()->order_stats().routed == st->routed0;
                std::printf("script: ability pick - %s (cancelled %" PRIu64 ", orders routed +%" PRIu64 ")\n", ok ? "right click cancelled it, no order" : "FAILED",
                            a.targeting().cancelled(), a.session()->order_stats().routed - st->routed0);
                if (!ok) {
                    a.control().notes.push_back("ability pick: the right click did not cancel the pick cleanly");
                    a.control().smoke_ok = false;
                }
                return true;
            },
            600};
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
ScriptStep step_galactic_attack() {
    struct State {
        int phase = 0;
        uint32_t fleet = 0, planet = 0;
        PlanetIndex fleet_at = kInvalidPlanet, target = kInvalidPlanet;
        ClickState click;
    };
    auto st = std::make_shared<State>();
    return {"galactic attack order", [st](AppProbe& a, ui::InputFrame& f) {
                const galactic::GalacticSim* g = a.session() ? a.session()->galaxy() : nullptr;
                if (!g || a.screen() != Screen::Galactic) return false;
                const objects::ObjectStore& store = g->store();
                const int32_t me = a.local_player();
                if (st->phase == 0) {
                    uint32_t best_hops = 0xFFFFFFFFu;
                    for (const galactic::FleetState& fl : g->fleets()) {
                        if (!fl.alive || fl.owner != me || fl.moving || fl.planet == kInvalidPlanet) continue;
                        bool combat = false;
                        for (const objects::ObjectHandle m : fl.contents)
                            combat = combat || (store.alive(m) && g->rules().types[store.type(m)].ai_combat_power > 0.0f &&
                                                g->rules().types[store.type(m)].hyperspace);
                        if (!combat) continue;
                        std::vector<uint32_t> hops(g->planets().size(), 0xFFFFFFFFu);
                        std::deque<PlanetIndex> q{fl.planet};
                        hops[fl.planet] = 0;
                        while (!q.empty()) {
                            const PlanetIndex at = q.front();
                            q.pop_front();
                            const galactic::PlanetState& p = g->planets()[at];
                            const bool defended = p.starbase_level > 0 || !g->fleets_at(at, p.owner).empty();
                            if (at != fl.planet && p.is_planet && p.owner >= 0 && g->is_hostile(p.owner, me) && defended && hops[at] < best_hops) {
                                best_hops = hops[at];
                                st->fleet = static_cast<uint32_t>(store.id(fl.object));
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
                    std::printf("script: fleet %u at %s attacks %s (%u hops)\n", st->fleet, g->map().planets.name[st->fleet_at].c_str(),
                                g->map().planets.name[st->target].c_str(), best_hops);
                    const Vec3 c = g->planets()[st->fleet_at].position;
                    a.galactic_camera().set_look_at({c.x, c.y, 0.0f});
                    st->phase = 1;
                    return false;
                }
                const ui::View v = ui::make_view(a.galactic_view().camera_params(a.width(), a.height()), a.width(), a.height());
                if (st->phase == 1 || st->phase == 3) {  // let the camera / frame catch up one frame
                    ++st->phase;
                    if (st->phase == 4) {
                        const Vec3 c = g->planets()[st->target].position;
                        a.galactic_camera().set_look_at({c.x, c.y, 0.0f});
                    }
                    return false;
                }
                if (st->phase == 2) {  // select the fleet: an orbiting fleet is picked through its HUD planet fleet button
                    ui::HudAction act(ui::hud_act::GalacticSelect{{st->fleet}});  // (GalacticSelect {fleet}); the map picks transit fleets only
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
                const ui::View v = ui::make_view(a.galactic_view().camera_params(a.width(), a.height()), a.width(), a.height());
                float fx = 0, fy = 0, px = 0, py = 0;
                const render::GalacticFleetSnap* fs = nullptr;
                for (const render::GalacticFleetSnap& x : a.galactic_view().frame().fleets)
                    if (static_cast<uint32_t>(x.id) == st->fleet) fs = &x;
                if (st->phase == 3 || st->phase == 4) {
                    // The orbiting fleet has no map snapshot (only fleets in transit are drawn): only the target planet
                    // needs a screen position.
                    (void)fs;
                    (void)fx;
                    (void)fy;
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
                    std::fprintf(stderr, "script: galactic move refused (see the submit line)\n");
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
                    std::fprintf(stderr, "script: the moving fleet's unit died\n");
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

}  // namespace script

// The positive frame numbers of a comma-separated environment variable ("10,150,600"), in its order.
std::vector<int> frame_list_env(const char* name) {
    std::vector<int> out;
    const std::string env = env_or_empty(name);
    for (std::string_view rest = env; !rest.empty();) {
        const size_t c = rest.find(',');
        const std::string item(rest.substr(0, c));
        if (const int v = std::atoi(item.c_str()); v > 0) out.push_back(v);
        rest = c == std::string_view::npos ? std::string_view{} : rest.substr(c + 1);
    }
    return out;
}

// Clicks the battle load screen's Begin until the load screen is gone.
ScriptStep step_load_begin() {
    auto c = std::make_shared<script::ClickState>();
    return {"begin", [c](AppProbe& a, ui::InputFrame& f) {
                if (a.screen() != Screen::BattleLoad) return true;
                const ui::GuiDialog* d = a.ui().gui.find(a.ui().load.dialog());
                const int32_t i = d ? d->find("IDC_BEGIN_BUTTON") : -1;
                if (i < 0) return false;
                const ui::GuiRect r = d->control_rect(static_cast<size_t>(i));
                const ui::Vec2f p = a.ui().gui.canvas().canvas_to_pixel(0.5f * (r.min.x + r.max.x), 0.5f * (r.min.y + r.max.y));
                if (script::click_at(*c, f, static_cast<int32_t>(p.x), static_cast<int32_t>(p.y), ui::Button::Left)) *c = {};
                return false;
            },
            600};
}

// #46: ALAMO_SMOKE_STORY_SHOTS=<frame>,<frame>,... with a story campaign or tutorial that opens on a mission (FoC's
// Full_Story_Campaign_Underworld, EaW's story campaigns, the tutorials): the mission's load screen, Begin, then
// game_story_mission_<frame>.png that many frames after Begin (the opening crawl, cinematic letterbox, text, fades and
// locks by eye). True when the steps were added: the script then ends there.
bool add_story_mission_shots(std::vector<ScriptStep>& s) {
    const std::vector<int> story_shots = frame_list_env("ALAMO_SMOKE_STORY_SHOTS");
    if (story_shots.empty()) return false;
    // a campaign that opens on the galaxy map (FoC's Tutorial_One) has no load screen: its frames count from the map.
    auto galactic = std::make_shared<bool>(false);
    s.push_back(script::step_wait("story mission load screen or galaxy map", [galactic](AppProbe& a) {
        *galactic = a.screen() == Screen::Galactic;
        return *galactic || (a.screen() == Screen::BattleLoad && a.ui().load.ready());
    }, 6000));
    for (ScriptStep st : {script::step_shot("game_story_load.png"), step_load_begin()})
        s.push_back({st.name, [galactic, run = std::move(st.run)](AppProbe& a, ui::InputFrame& f) { return *galactic || run(a, f); },
                     st.timeout_frames});
    auto begun = std::make_shared<uint64_t>(0);
    s.push_back(script::step_wait("story mission begun", [begun](AppProbe& a) {
        *begun = a.frames();
        return true;
    }, 2));
    for (const int n : story_shots) {
        s.push_back(script::step_wait("story mission frame " + std::to_string(n),
                              [begun, n](AppProbe& a) { return a.frames() >= *begun + static_cast<uint64_t>(n); },
                              static_cast<uint32_t>(n) + 600u));
        s.push_back(script::step_shot("game_story_mission_" + std::to_string(n) + ".png"));
    }
    return true;
}

std::vector<ScriptStep> script::make_script(const Options& opt, AppProbe& probe) {
    std::vector<ScriptStep> s;
    // Intro movies (when FFmpeg's Bink decoder is present): one frame shown, PNG, then Esc skips each one.
    // #46: ALAMO_SMOKE_MOVIE_SHOTS=<frame>,<frame>,... (with --movie <name>, e.g. a text-crawl movie) shoots the movie at
    // those frames as game_intro_movie_<frame>.png and skips it only after the last one (the crawl's scroll by eye).
    const std::vector<int> movie_shots = frame_list_env("ALAMO_SMOKE_MOVIE_SHOTS");
    const int last_shot = movie_shots.empty() ? 0 : *std::max_element(movie_shots.begin(), movie_shots.end());
    s.push_back({"intro movies skipped", [movie_shots, last_shot](AppProbe& a, ui::InputFrame& f) {
                     static int n = 0;
                     if (a.screen() != Screen::Movie) return true;
                     if (++n % 20 == 0 && n > last_shot) {
                         f.keys_down.set(ui::vk::kEscape);
                         f.keys_pressed.set(ui::vk::kEscape);
                     }
                     // (not the save / load smoke: it shares the PNG folder and writes only game_smoke_saveload_*.png)
                     const bool can_shoot = a.full_movie_shown() && !a.options().png_dir.empty() && a.options().smoke != "saveload";
                     if (n == 10 && can_shoot) a.control().shot_path = a.options().png_dir + "/game_intro_movie.png";
                     if (can_shoot && std::find(movie_shots.begin(), movie_shots.end(), n) != movie_shots.end())
                         a.control().shot_path = a.options().png_dir + "/game_intro_movie_" + std::to_string(n) + ".png";
                     return false;
                 },
                 static_cast<uint32_t>(last_shot) + 1200u});
    s.push_back(step_wait("menu shown", [](AppProbe& a) { return a.ui().gui.top() != nullptr && a.frames() > 2; }, 600));
    if (opt.smoke == "saveload") {  // N1 follow-up: the save / load menus driven like a player (app_script_saveload.cpp)
        add_saveload_steps(s);
        return s;
    }
    s.push_back(step_shot("game_main_menu.png"));
    // with a mod mounted the picker's active row is that mod, and its background check (minutes for a large mod)
    // never gives the base game report the steps below wait for; the no-mod smoke (and its golden) covers the picker.
    const bool no_mod_mounted = std::none_of(opt.game_args.begin(), opt.game_args.end(), [](const std::string& a) { return vfs::is_mod_arg(a); });
    if (opt.smoke == "skirmish" && !no_mod_mounted)
        std::printf("script: mod picker steps left out (a mod is mounted: the picker would check it in the background)\n");
    if (opt.smoke == "skirmish" && no_mod_mounted) {
        // the mod picker from the main menu's Mods button: the rows (base game first, then whatever mods this
        // machine has), the base game's load report once its check finished, PNG, Back. Never launches anything; the
        // skirmish session (and its golden) starts afresh later.
        s.push_back(step_click_control("IDD_MAIN_MENU_DIALOG", "IDC_PORT_MAIN_MENU_MODS"));
        s.push_back(step_wait("mod picker: base game report shown", [](AppProbe& a) {
            const ui::GuiDialog* d = a.ui().gui.find(ui::kPortModsDialog);
            const ui::GuiControl* list = d ? d->get("IDC_PORT_MODS_LIST") : nullptr;
            const ui::GuiControl* rep = d ? d->get("IDC_PORT_MODS_REPORT") : nullptr;
            if (!list || !rep || list->items.empty() || rep->items.empty() || rep->items[0] == U"Checking...") return false;
            std::printf("script: mod picker - %zu rows, base report: %s\n", list->items.size(), utf8_of(rep->items[0]).c_str());
            if (rep->items[0].rfind(U"Loads", 0) != 0) {
                a.control().notes.push_back("mod picker: base game report " + utf8_of(rep->items[0]));
                a.control().smoke_ok = false;
            }
            return true;
        }, 6000));
        s.push_back(step_shot("game_mod_picker.png"));
        s.push_back(step_click_control(ui::kPortModsDialog, "IDC_CANCEL_BUTTON"));
        s.push_back(step_wait("main menu again", [](AppProbe& a) {
            const ui::GuiDialog* d = a.ui().gui.top();
            return d && ascii_iequals(d->name(), "IDD_MAIN_MENU_DIALOG");
        }, 120));
    }
    if (opt.smoke == "skirmish") {
        // #160: the benchmark screen from the main menu's Benchmark button: Full run and the three scenes listed (each
        // runnable or with why not), PNG, Back. Never runs anything.
        s.push_back(step_click_control("IDD_MAIN_MENU_DIALOG", "IDC_PORT_MAIN_MENU_BENCHMARK"));
        s.push_back(step_wait("benchmark screen: scenes listed", [](AppProbe& a) {
            const ui::GuiDialog* d = a.ui().gui.find(ui::kPortBenchDialog);
            const ui::GuiControl* list = d ? d->get("IDC_PORT_BENCH_LIST") : nullptr;
            const ui::GuiControl* res = d ? d->get("IDC_PORT_BENCH_RESULTS") : nullptr;
            if (!list || !res || list->items.empty() || res->items.empty()) return false;
            std::printf("script: benchmark screen - %zu rows, first: %s\n", list->items.size(), utf8_of(list->items[0]).c_str());
            if (list->items.size() != 1 + game::bench_menu_scene_names().size()) {
                a.control().notes.push_back("benchmark screen: " + std::to_string(list->items.size()) + " rows");
                a.control().smoke_ok = false;
            }
            return true;
        }, 120));
        s.push_back(step_shot("game_bench_menu.png"));
        s.push_back(step_click_control(ui::kPortBenchDialog, "IDC_CANCEL_BUTTON"));
        s.push_back(step_wait("main menu after the benchmark screen", [](AppProbe& a) {
            const ui::GuiDialog* d = a.ui().gui.top();
            return d && ascii_iequals(d->name(), "IDD_MAIN_MENU_DIALOG");
        }, 120));
    }
    if (opt.smoke == "skirmish") {
        // OI host: the attract demo behind the main menu (legacy docs/re/MAIN_MENU_BACKGROUND.md; started here as the menu-open path would,
        // scripted runs never start it on their own): its battle world is drawn under the menu (world draws > 0, no
        // tactical HUD) and keeps ticking under the menu and its sub-dialogs (input never stops it); the skirmish's start
        // ends it. Its own session: the skirmish's session, CRC log and recording start afresh afterwards.
        s.push_back(step_wait("attract demo starts", [](AppProbe& a) {
            if (a.attract_menu_opened(a.now_s(), true) == AttractController::Request::None || !a.start_attract_map()) {
                a.control().notes.push_back("attract demo did not start");
                a.control().smoke_ok = false;
                a.stop_attract();
            }
            return true;
        }));
        auto tick0 = std::make_shared<uint64_t>(0);
        s.push_back(step_wait("attract demo drawn under the menu", [tick0](AppProbe& a) {
            if (!a.demo_session()) return true;  // failed above
            const sim::TacticalBattle* b = a.session()->battle();
            const bool drawn = a.screen() == Screen::Menu && a.battle_view().active() && b && a.draw_stats().draws > 0 &&
                               a.ui().gui.find("IDD_MAIN_MENU_DIALOG") && a.ui().tactical_hud.stats().quads == 0;
            if (drawn) {
                *tick0 = b->frame();
                std::printf("script: attract demo - %u world draws under the main menu, battle frame %u\n", a.draw_stats().draws, b->frame());
            }
            return drawn;
        }, 3000));
        s.push_back(step_shot("game_attract_demo.png"));
        // Playtest 3 t14: the demo's hulls must point along their travel direction (models face -Y, facing = the nose; the
        // same convention as the tactical battle): a hull that moved over 120 ticks counts, its final facing against its last 6 ticks of travel.
        {
            struct Orient {
                uint64_t t0 = 0;
                std::map<objects::ObjectId, std::array<float, 2>> pos, late;  // late: 6 ticks before the end (#696)
            };
            auto st = std::make_shared<Orient>();
            s.push_back(step_wait("attract hull heading vs travel", [st](AppProbe& a) {
                const sim::TacticalBattle* b = a.demo_session() ? a.session()->battle() : nullptr;
                if (!b) return true;  // the demo did not start (noted above)
                const std::vector<render::SnapshotObject>& objs = a.battle_view().frame().objects;
                if (st->pos.empty()) {
                    st->t0 = b->frame();
                    for (const render::SnapshotObject& o : objs)
                        if (o.owner >= 0 && sim::LiveBattleReadView(*b).has_combat_unit(o.id)) st->pos[o.id] = {o.position.x, o.position.y};
                    return false;
                }
                if (b->frame() < st->t0 + 114) return false;
                if (st->late.empty()) {
                    for (const render::SnapshotObject& o : objs) st->late[o.id] = {o.position.x, o.position.y};
                    return false;
                }
                if (b->frame() < st->t0 + 120) return false;
                uint32_t moving = 0, forward = 0, sideways = 0, backward = 0;
                double sum_cos = 0.0;
                for (const render::SnapshotObject& o : objs) {
                    const auto it = st->pos.find(o.id);
                    if (it == st->pos.end()) continue;
                    const float dx = o.position.x - it->second[0], dy = o.position.y - it->second[1];
                    const float dl = std::sqrt(dx * dx + dy * dy), fl = std::sqrt(o.facing.x * o.facing.x + o.facing.y * o.facing.y);
                    if (dl < 5.0f || fl < 0.1f) continue;
                    // #696: the facing is checked against the travel over the last 6 ticks. The 120-tick chord only says the hull
                    // moved: a fighter on a turn (Age of Legends' A-/B-Wings) points along its curve, off the chord, while
                    // nose-first (chord cos 0.25 / -0.19 against a last-6-ticks cos 1.00). A hull stopped at the end falls back to the chord.
                    const float chord = (dx * o.facing.x + dy * o.facing.y) / (dl * fl);
                    float c = chord;
                    if (const auto lt = st->late.find(o.id); lt != st->late.end()) {
                        const float lx = o.position.x - lt->second[0], ly = o.position.y - lt->second[1], ll = std::sqrt(lx * lx + ly * ly);
                        if (ll > 0.5f) c = (lx * o.facing.x + ly * o.facing.y) / (ll * fl);
                    }
                    ++moving;
                    sum_cos += static_cast<double>(c);
                    if (c > 0.7f) ++forward;
                    else if (c < -0.7f) ++backward;
                    else if (std::fabs(c) < 0.5f) ++sideways;
                    if (c <= 0.7f)  // which hulls fly off their nose
                        std::printf("script: attract hull off-nose - %s (id %u, owner %d): cos %.2f over the last 6 ticks, chord cos %.2f, moved %.0f in 120 ticks\n",
                                    o.type < a.data().types.size() ? std::string(a.data().types.name(o.type)).c_str() : "?",
                                    static_cast<unsigned>(o.id), o.owner, static_cast<double>(c), static_cast<double>(chord), static_cast<double>(dl));
                }
                std::printf("script: attract orientation - %u moving hulls over 120 ticks: %u nose-first (cos > 0.7), %u backwards, %u sideways, mean cos %.3f\n",
                            moving, forward, backward, sideways, moving ? sum_cos / static_cast<double>(moving) : 0.0);
                if (moving > 0 && forward * 2 < moving) {  // most moving hulls must fly nose-first
                    a.control().notes.push_back("attract hulls are not oriented along their travel direction");
                    a.control().smoke_ok = false;
                }
                return true;
            }, 3000));
            s.push_back(step_shot("game_attract_demo_later.png"));
        }
        // Playtest 3 t14: the demo camera's shots. Four cuts (a forced new shot every 45 ticks, each on the next combat unit),
        // a PNG per shot; at the end the followed hull must not have been seen nose-on / tail-on (within 30 degrees of the
        // view direction) for more than a quarter of the frames (the stand-in camera keeps a side view, attract_mode.hpp).
        {
            auto shot_tick = std::make_shared<uint64_t>(0);
            for (int k = 0; k < 4; ++k) {
                s.push_back(step_wait("attract camera cut", [shot_tick, k](AppProbe& a) {
                    const sim::TacticalBattle* b = a.demo_session() ? a.session()->battle() : nullptr;
                    if (!b) return true;
                    if (k == 0) a.reset_demo_stats();
                    if (k == 0 || b->frame() >= *shot_tick + 45) {
                        *shot_tick = b->frame();
                        a.cut_demo_shot();  // the next demo_camera() frame cuts to the next unit
                        return true;
                    }
                    return false;
                }, 1200));
                s.push_back(step_wait("attract camera shot runs", [shot_tick](AppProbe& a) {
                    const sim::TacticalBattle* b = a.demo_session() ? a.session()->battle() : nullptr;
                    return !b || b->frame() >= *shot_tick + 44;
                }, 1200));
                s.push_back(step_shot("game_attract_cam_" + std::to_string(k) + ".png"));
            }
            s.push_back(step_wait("attract camera nose-on check", [](AppProbe& a) {
                if (!a.demo_session()) return true;
                const auto& st = a.demo_stats();
                std::printf("script: attract camera (%s) - %u frames, followed hull nose-on/tail-on in %u (longest run %u frames), nearby hulls %u / %u nose-on/tail-on\n",
                            a.demo_side_view() ? "side view" : "first stand-in", st.frames, st.target_nose_on, st.longest_run, st.hulls_nose_on, st.hulls);
                // a demo map without combat units (Thrawn's Revenge's End_Demo_Attract_* place only props) has
                // nothing to follow: noted, not a failure. Vanilla demos always follow a hull (frames > 0).
                const sim::TacticalBattle* b = a.session()->battle();
                bool any_unit = false;
                for (const render::SnapshotObject& o : a.battle_view().frame().objects)
                    if (b && o.owner >= 0 && sim::LiveBattleReadView(*b).has_combat_unit(o.id)) any_unit = true;
                if (st.frames == 0 && !any_unit) {
                    a.control().notes.push_back("attract demo: no combat unit on the demo map, camera check skipped");
                } else if (st.frames == 0 || st.target_nose_on * 4 > st.frames) {
                    a.control().notes.push_back("attract camera shows the followed hull nose-on / tail-on for a long stretch");
                    a.control().smoke_ok = false;
                }
                return true;
            }));
        }
        s.push_back(step_wait("attract demo ticks under the menu", [tick0](AppProbe& a) {
            const sim::TacticalBattle* b = a.demo_session() ? a.session()->battle() : nullptr;
            return !b || b->frame() >= *tick0 + 30;
        }, 600));
        s.push_back(step_click_control("IDD_MAIN_MENU_DIALOG", "IDC_MAIN_MENU_SINGLE_PLAYER_GAMES"));
        s.push_back(step_wait("attract demo runs under the single-player dialog", [tick0](AppProbe& a) {
            const sim::TacticalBattle* b = a.demo_session() ? a.session()->battle() : nullptr;
            if (!b) {
                a.control().notes.push_back("attract demo stopped by the menu input");
                a.control().smoke_ok = false;
                return true;
            }
            const bool ok = a.attract_running() && a.battle_view().active() && a.draw_stats().draws > 0 && b->frame() >= *tick0 + 60 &&
                            a.ui().gui.find("IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG") != nullptr;
            if (ok) std::printf("script: attract demo - still running under the single-player dialog, battle frame %u\n", b->frame());
            return ok;
        }, 600));
    } else {
        s.push_back(step_click_control("IDD_MAIN_MENU_DIALOG", "IDC_MAIN_MENU_SINGLE_PLAYER_GAMES"));
    }
    auto battle_steps = [&s, &opt](const std::string& prefix) {
        s.push_back(step_wait("load screen ready", [](AppProbe& a) { return a.screen() == Screen::BattleLoad && a.ui().load.ready(); }, 6000));
        s.push_back(step_shot(prefix + "_load.png"));
        s.push_back(step_load_begin());
        if (env_or_empty("ALAMO_SMOKE_ARRIVAL") == "1") {
            // #1171 by-eye check: the opening fleet's hyperspace-in (docs/re/HYPERSPACE_IN.md; a campaign space battle's
            // fleet, bt_fleet_arrival: a skirmish places its start units) at battle frames: hidden
            // (< 25), coming into view at 30, the fast stretch, the slow glide, landed (> 149). Opt-in, so the smoke's
            // golden run is unchanged.
            for (const uint32_t at : {10u, 31u, 36u, 42u, 60u, 100u, 160u}) {
                s.push_back(step_wait("arrival frame " + std::to_string(at), [at](AppProbe& a) {
                    const sim::TacticalBattle* b = a.session() ? a.session()->battle() : nullptr;
                    return !b || b->frame() >= at;
                }, 2000));
                s.push_back(step_shot(prefix + "_arrival_" + std::to_string(at) + ".png"));
            }
        }
        s.push_back(step_ticks("battle settles", 30));
        const bool camera_playtest = env_or_empty("ALAMO_SMOKE_CAMERA") == "1";  // #1181 / #1182 (app_script_camera.cpp)
        if (camera_playtest) s.push_back(step_tactical360_on());
        // a mod can start a skirmish with no local units at all (Age of Legends' land skirmish has none in retail
        // either, modc t09 A4): select all then passes after its wait and the unit steps up to the battle end are skipped.
        auto no_units = std::make_shared<bool>(false);
        auto no_enemy = std::make_shared<bool>(false);
        s.push_back(step_select_all(no_units));
        const size_t unit_steps = s.size();
        s.push_back(step_ticks("selection drained", 3));
        add_control_group_steps(s);
        if (opt.fleet_groups) add_fleet_group_steps(s, prefix);
        s.push_back(step_encyclopedia("encyclopedia over a unit"));
        s.push_back(step_shot(prefix + "_encyclopedia.png"));
        if (env_or_empty("ALAMO_SMOKE_SCREENS") == "1") s.push_back(step_unit_tooltip(prefix + "_screen_tooltip.png"));
        s.push_back(step_attack_enemy(no_enemy));
        s.push_back(step_wait("attack routed into the battle", [no_enemy](AppProbe& a) {
            return *no_enemy || (a.session() && a.session()->order_stats().attacks >= 1);
        }, 600));
        s.push_back(step_ticks("battle runs", 60));
        s.push_back(step_wait("camera on the local units", [](AppProbe& a) {
            camera_on_local_units(a);
            return true;
        }));
        s.push_back(step_shot(prefix + "_battle.png"));
        if (env_or_empty("ALAMO_SMOKE_DRAG_BOX") == "1") s.push_back(step_drag_box(prefix + "_drag_box.png"));
        // #319 review shots (opt-in: ALAMO_SMOKE_REVIEW=1, so the default smoke command stream is unchanged): the move
        // acknowledgement right after the move order, and the pause banner / shell.
        const bool review = env_or_empty("ALAMO_SMOKE_REVIEW") == "1";
        s.push_back(step_move_ground());
        s.push_back(step_wait("move routed", [](AppProbe& a) {
            static uint32_t waits = 0;  // what was selected when the move did not route
            if (a.session() && a.session()->order_stats().moves >= 1) return true;
            if (a.session() && ++waits == 300) {
                std::printf("script: move not routed after 300 frames - %llu rejected; selection:",
                            static_cast<unsigned long long>(a.session()->order_stats().rejected));
                for (const objects::ObjectId id : a.session()->host().selection(static_cast<uint8_t>(a.local_player()))) {
                    std::string ty = "?";
                    for (const ui::HudUnit& u : a.hud_units())
                        if (u.id == static_cast<uint32_t>(id) && u.type < a.ui().hud_types.size()) ty = a.ui().hud_types[u.type].name;
                    const bool moves = a.unit_moves(id);
                    std::printf(" %u %s%s", static_cast<uint32_t>(id), ty.c_str(), moves ? "" : " (no movement)");
                }
                std::printf("\n");
                std::map<std::string, uint32_t> mine;  // the local player's objects on the map, by type
                for (const ui::HudUnit& u : a.hud_units())
                    if (u.owner == a.local_player() && u.type < a.ui().hud_types.size()) ++mine[a.ui().hud_types[u.type].name];
                std::printf("script:   local objects on the map:");
                for (const auto& [ty, n] : mine) std::printf(" %s x%u", ty.c_str(), n);
                std::printf("\n");
            }
            return false;
        }, 600));
        if (review) s.push_back(step_shot(prefix + "_move_ack.png"));
        // Queueable actions: shift+right-click an enemy (queued attack), then shift+right-click the ground (queued move);
        // the HUD shows the selected units' queue markers.
        s.push_back(step_attack_enemy(no_enemy, true));
        s.push_back(step_move_ground(true));
        s.push_back(step_wait("queued orders routed", [no_enemy](AppProbe& a) {
            return a.session() && (*no_enemy || a.session()->order_stats().attacks >= 2) && a.session()->order_stats().moves >= 2;
        }, 600));
        s.push_back(step_wait("queue markers shown", [](AppProbe& a) {
            if (a.queues().empty()) return false;
            // Movement path lines of the moving selection (HudWaypointLine, same frame: no extra step / tick).
            const ui::TacticalHudStats& hs = a.ui().tactical_hud.stats();
            std::printf("script: path lines - %zu units, %u waypoint dots, %u ability buttons\n", a.waypoints().size(), hs.waypoint_dots,
                        hs.ability_buttons);
            if (a.waypoints().empty()) a.control().notes.push_back("no movement path line for the moving selection");
            return true;
        }, 600));
        s.push_back(step_shot(prefix + "_queued.png"));
        if (env_or_empty("ALAMO_SMOKE_NO_ABILITY_PICK") != "1") s.push_back(step_ability_pick());  // (=1: A/B check, the step moves no CRC)
        if (camera_playtest) add_camera_playtest_steps(s, prefix);
        if (prefix == "game_skirmish") {  // P4 host: the bought fleet overflows the cap - a reserve dropped from the pad
            if (env_or_empty("ALAMO_SMOKE_REINFORCE_HOVER") == "1") s.push_back(step_reinforce_hover(prefix + "_reinforce_hover.png"));
            s.push_back(step_reinforce());
            s.push_back(step_shot(prefix + "_reinforced.png"));
        }
        add_pause_steps(s, review ? prefix + "_paused.png" : std::string());
        if (prefix == "game_land" || prefix == "game_skirmish") {  // combat: the forces engage (shots, deaths, animation, decals)
            s.push_back(step_combat(prefix == "game_land"));
            s.push_back(step_shot(prefix + "_combat.png"));
            if (env_or_empty("ALAMO_SMOKE_VOICE") == "1") s.push_back(step_voice_playtest(5400));  // #379: 90 s of orders
        }
        gate_steps(s, unit_steps, no_units);
        gate_battle_over(s, unit_steps);
        // Battle end (time limit): the battle-end screen, then Continue.
        s.push_back(step_wait("battle-end screen", [](AppProbe& a) { return a.battle_end_open() && a.ui().gui.find(ui::dlg::kBattleEnd); }, 20000));
        s.push_back(step_shot(prefix + "_battle_end.png"));
        if (env_or_empty("ALAMO_SMOKE_SCREENS") == "1") s.push_back(step_victory_screen(prefix + "_screen_victory.png"));
        s.push_back(step_click_control(ui::dlg::kBattleEnd, "IDC_CONTINUE_BUTTON"));
    };
    // Skirmish buy-units screen: buy the first row, sell everything again (the default fleet stays), Start game.
    // P4 host: the space skirmish keeps a bought fleet instead, larger than the space unit cap (reinforcement pool).
    auto buy_steps = [&s](const std::string& prefix) {
        // Row 0; the space skirmish buys corvettes (kSmokeSkirmishBuyType, a cap-counted combat ship) when the list has them.
        const bool space_buy = prefix == "game_skirmish";
        // the buy screen is a [port] feature (SKIRMISH_SETUP §2.7: retail has none); a faction with nothing to buy
        // (Age of Legends' list-header faction) passes it with nothing bought instead of stopping the smoke.
        auto empty = std::make_shared<bool>(false);
        auto skipped = std::make_shared<bool>(false);  // no buy screen (free starting units off, or a mod): nothing to click
        s.push_back({"buy list read", [empty, skipped, space_buy](AppProbe& a, ui::InputFrame&) {
                         if (!a.ui().gui.find(ui::dlg::kBuyUnits)) {
                             if (!a.session()) return false;
                             *empty = *skipped = true;
                             a.control().notes.push_back("no buy screen (free starting units off, or a mod is loaded)");
                             std::printf("script: buy screen skipped - free starting units off, or a mod\n");
                             return true;
                         }
                         // a row counts when it is affordable and, in the space smoke, can move (Max_Speed > 0);
                         // with none the default start force plays (Fall of the Republic's start credits buy only static
                         // stations). Land rows are companies (no Max_Speed of their own): affordable is enough.
                         bool any = false;
                         for (const ui::BuyUnitEntry& e : a.buy().units) {
                             if (!(e.can_buy && e.cost >= 0 && e.cost <= a.buy().credits)) continue;
                             any = any || !space_buy || smoke_unit_moves(a, e.type);
                         }
                         if (!any && env_or_empty("ALAMO_SMOKE_BUY_TYPE").empty()) {
                             *empty = true;
                             a.control().notes.push_back("buy list has no affordable unit that moves: nothing bought");
                             std::printf("script: buy list - %zu rows, nothing to buy that moves\n", a.buy().units.size());
                         }
                         return true;
                     },
                     120});
        const size_t buy_from = s.size();
        s.push_back(step_select_row(ui::dlg::kBuyUnits, "IDC_SKIRMISH_BUY_FORCES_LISTBOX", [space_buy](AppProbe& a) {
            // data without the stock corvette (mods): ALAMO_SMOKE_BUY_TYPE names the type; else the first listed
            // *_Corvette, else the first row that is not Build_Initially_Locked (Thrawn's Revenge lists a locked cheat unit
            // first). Vanilla always finds kSmokeSkirmishBuyType.
            const std::string want = env_or_empty("ALAMO_SMOKE_BUY_TYPE");
            const std::vector<ui::BuyUnitEntry>& u = a.buy().units;
            for (size_t i = 0; i < u.size(); ++i)
                if (!want.empty() && ascii_iequals(u[i].type, want)) return i;
            if (!space_buy) return size_t{0};
            for (size_t i = 0; i < u.size(); ++i)
                if (u[i].type == kSmokeSkirmishBuyType) return i;
            // the mod fallbacks take only rows the player can buy now (Fall of the Republic lists its most
            // expensive ships first: the first corvette row cost more than the start credits, so Buy did nothing).
            // and that can move (Max_Speed > 0): Fall of the Republic's cheapest affordable row is a static
            // defense station, which the smoke's move order cannot use.
            auto affordable = [&a, &u](size_t i) {
                if (!(u[i].can_buy && u[i].cost >= 0 && u[i].cost <= a.buy().credits)) return false;
                return smoke_unit_moves(a, u[i].type);
            };
            for (size_t i = 0; i < u.size(); ++i)
                if (affordable(i) && ascii_upper(u[i].type).find("_CORVETTE") != std::string::npos) return i;
            for (size_t i = 0; i < u.size(); ++i) {
                const uint32_t t = a.data().rules.find_type(u[i].type);
                if (affordable(i) && t != galactic::kNoIndex && !a.data().rules.types[t].build_initially_locked) return i;
            }
            for (size_t i = 0; i < u.size(); ++i)
                if (affordable(i)) return i;
            return size_t{0};
        }));
        s.push_back(step_click_control(ui::dlg::kBuyUnits, "IDC_BUY_BUTTON"));
        s.push_back(step_wait("unit bought", [](AppProbe& a) {
            if (a.bought().empty()) return false;
            for (const auto& [type, n] : a.bought()) std::printf("script: bought %s x%u\n", type.c_str(), static_cast<unsigned>(n));
            return true;
        }, 120));
        s.push_back(step_shot(prefix + "_buy_units.png"));
        if (prefix == "game_skirmish") {
            for (int i = 0; i < kSmokeSkirmishBuys - 1; ++i) s.push_back(step_click_control(ui::dlg::kBuyUnits, "IDC_BUY_BUTTON"));
        } else {
            s.push_back(step_click_control(ui::dlg::kBuyUnits, "IDC_SELL_ALL_BUTTON"));
        }
        gate_steps(s, buy_from, empty);
        const size_t next_from = s.size();
        s.push_back(step_click_control(ui::dlg::kBuyUnits, "IDC_NEXT_BUTTON"));
        gate_steps(s, next_from, skipped);
    };
    if (opt.smoke == "land") {  // land skirmish: the first land map of the list (rows after the space maps)
        if (env_or_empty("ALAMO_SMOKE_SCREENS") == "1") {  // the single-player menu (a mod's title, its wrap)
            s.push_back(step_wait("single player menu open", [](AppProbe& a) { return a.ui().gui.find("IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG") != nullptr; }, 600));
            s.push_back(step_shot("game_land_single_player_menu.png"));
        }
        s.push_back(step_click_control("IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG", "IDC_SKIRMISH_GAMES_BUTTON"));
        // the Land game type (its row, the rows are sorted by text).
        s.push_back(step_select_game_type(ui::kSkirmishGameLand));
        s.push_back(step_wait("land game type listed", [](AppProbe& a) { return !a.ui().front.skirmish_space_type() || !staging_has_game_types(a); }, 60));
        s.push_back(step_select_row("IDD_SKIRMISH_STAGING_DIALOG", "IDC_STAGING_MAP_LIST", [](AppProbe& a) {
            // The first land map by name (the old list's first land row): its row in the staging list as the front end sorted it;
            // else the first land row of the Official tab.
            // ALAMO_SMOKE_LAND_MAP=<map file name> picks that map instead (a mod's map to look at).
            const std::vector<std::string> land = skirmish_land_maps(a.data());
            const char* want = std::getenv("ALAMO_SMOKE_LAND_MAP");
            int32_t row = want && *want ? a.ui().front.skirmish_map_row(want) : -1;
            if (want && *want && row < 0) {
                std::string listed;
                for (const std::string& m : a.ui().front.skirmish_listed_maps()) listed += " " + m;
                std::fprintf(stderr, "script: ALAMO_SMOKE_LAND_MAP %s is not on the Official Land list:%s\n", want, listed.c_str());
            }
            if (row < 0) row = land.empty() ? -1 : a.ui().front.skirmish_map_row(land.front());
            if (row < 0 && a.skirmish_catalog())
                for (const SkirmishMapEntry& e : skirmish_map_rows(*a.skirmish_catalog(), false))
                    if (e.kind == 1 && row < 0) row = a.ui().front.skirmish_map_row(e.map);
            return static_cast<size_t>(std::max<int32_t>(row, 0));
        }));
        s.push_back(step_shot("game_land_staging.png"));
        s.push_back(step_click_control("IDD_SKIRMISH_STAGING_DIALOG", "IDC_SKIRMISH_START_GAME_BUTTON"));
        buy_steps("game_land");
        battle_steps("game_land");
        s.push_back(step_wait("land skirmish over", [](AppProbe& a) { return a.session() && a.skirmish_ended() && a.screen() == Screen::Menu; }, 20000));
    } else if (opt.smoke == "skirmish") {
        s.push_back(step_click_control("IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG", "IDC_SKIRMISH_GAMES_BUTTON"));
        // The dialog opens on Land (legacy docs/re/UI.md 9.7): select the Space game type (its row; the rows are sorted by text); the
        // run starts on its row 0.
        s.push_back(step_select_game_type(ui::kSkirmishGameSpace));
        s.push_back(step_wait("space game type listed", [](AppProbe& a) {
            return a.ui().front.skirmish_space_type() || !staging_has_game_types(a);
        }, 60));
        s.push_back(step_skirmish_faction());
        s.push_back(step_shot("game_skirmish_staging.png"));
        s.push_back(step_click_control("IDD_SKIRMISH_STAGING_DIALOG", "IDC_SKIRMISH_START_GAME_BUTTON"));
        buy_steps("game_skirmish");
        battle_steps("game_skirmish");
        s.push_back(step_wait("skirmish over", [](AppProbe& a) { return a.session() && a.skirmish_ended() && a.screen() == Screen::Menu; }, 20000));
    } else {
        // Selects row `row` exactly: step_select_row stops at the first row >= the wanted one (its click can land below
        // it), then Up keys back to it.
        auto exact_row = [&s](const char* dialog, const char* control, std::shared_ptr<int64_t> row) {
            s.push_back(step_select_row(dialog, control, [row](AppProbe&) { return static_cast<size_t>(std::max<int64_t>(*row, 0)); }));
            auto key_frame = std::make_shared<bool>(false);
            s.push_back({"campaign set row", [row, key_frame, dialog, control](AppProbe& a, ui::InputFrame& f) {
                             const ui::GuiDialog* d = a.ui().gui.find(dialog);
                             const ui::GuiControl* c = d ? d->get(control) : nullptr;
                             if (!c || c->selected < 0 || static_cast<int64_t>(c->selected) <= *row) return true;
                             *key_frame = !*key_frame;
                             if (*key_frame) {
                                 f.keys_down.set(ui::vk::kUp);
                                 f.keys_pressed.set(ui::vk::kUp);
                             }
                             return false;
                         },
                         2000});
        };
        // ALAMO_SMOKE_CAMPAIGN_SET=<Campaign_Set> plays that custom set instead of the list's first one (a mod's
        // first set can be a scripted menu: Thrawn's Revenge's GCMenu). a New Campaign (story) set, or one campaign
        // of such a set (Thrawn's Revenge: Thrawn_Empire), is played through New Campaign: its row, then the faction button
        // of that campaign (the set's first faction for a set name). A mod menu without the New Campaign button (Thrawn's
        // Revenge reaches its historical campaigns through the GCMenu set's story selector) gets the StartCampaign action
        // that button path sends (normal difficulty). Unset: the first custom row, as before.
        const std::string want = env_or_empty("ALAMO_SMOKE_CAMPAIGN_SET");
        auto custom_row = std::make_shared<int64_t>(-1), story_row = std::make_shared<int64_t>(-1);
        size_t story_faction = 0;
        ui::CampaignChoice story_choice;
        // A custom set's own campaign (Sandbox_Equal_Footing_Empire: #1027 / #158 play a chosen faction): its row in the
        // staging list, then the StartCampaign action of that campaign in place of the Play button [port: the smoke
        // skips the staging dialog's faction pick].
        std::optional<ui::CampaignChoice> custom_choice, tutorial_choice;
        if (!want.empty()) {
            const ui::CampaignMenu menu = ui::build_campaign_menu(probe.data().db);
            for (size_t i = 0; i < menu.custom.size() && *custom_row < 0; ++i)
                if (ascii_iequals(menu.custom[i].set, want)) *custom_row = static_cast<int64_t>(i);
            for (size_t i = 0; i < menu.custom.size() && *custom_row < 0; ++i)
                for (const ui::CampaignChoice& c : menu.custom[i].factions)
                    if (*custom_row < 0 && ascii_iequals(c.campaign, want)) *custom_row = static_cast<int64_t>(i), custom_choice = c;
            if (custom_choice) std::printf("script: campaign smoke plays custom row %" PRId64 " as %s (%s)\n", *custom_row, custom_choice->campaign.c_str(), custom_choice->faction.c_str());
            for (size_t i = 0; i < menu.story.size() && *custom_row < 0 && *story_row < 0; ++i) {
                if (ascii_iequals(menu.story[i].set, want)) *story_row = static_cast<int64_t>(i);
                for (size_t j = 0; j < menu.story[i].factions.size() && *story_row < 0; ++j)
                    if (ascii_iequals(menu.story[i].factions[j].campaign, want)) *story_row = static_cast<int64_t>(i), story_faction = j;
                if (*story_row >= 0 && story_faction < menu.story[i].factions.size()) story_choice = menu.story[i].factions[story_faction];
            }
            for (size_t i = 0; i < menu.tutorials.size() && *custom_row < 0 && *story_row < 0 && !tutorial_choice; ++i)
                for (const ui::CampaignChoice& c : menu.tutorials[i].factions)
                    if (!tutorial_choice && (ascii_iequals(menu.tutorials[i].set, want) || ascii_iequals(c.campaign, want))) tutorial_choice = c;
            if (tutorial_choice) std::printf("script: campaign smoke plays the tutorial %s (%s)\n", tutorial_choice->campaign.c_str(), tutorial_choice->faction.c_str());
            if (*custom_row < 0 && *story_row < 0 && !tutorial_choice)
                probe.control().notes.push_back("ALAMO_SMOKE_CAMPAIGN_SET " + want + ": no such campaign set or campaign, first custom row kept");
            if (*story_row >= 0) std::printf("script: campaign smoke plays New Campaign row %" PRId64 ", faction button %zu\n", *story_row, story_faction);
        }
        if (*story_row >= 0) {
            auto direct = std::make_shared<bool>(false);
            s.push_back({"New Campaign button or the campaign's start action", [direct, story_choice](AppProbe& a, ui::InputFrame&) {
                             const ui::GuiDialog* d = a.ui().gui.find("IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG");
                             if (!d || d != a.ui().gui.top()) return false;
                             if (d->find("IDC_NEW_CAMPAIGN_BUTTON") >= 0) return true;
                             *direct = true;
                             std::printf("script: the menu has no New Campaign button: StartCampaign %s (%s)\n", story_choice.campaign.c_str(),
                                         story_choice.faction.c_str());
                             ui::MenuAction act;
                             act.kind = ui::MenuAction::Kind::StartCampaign;
                             act.campaign = story_choice.campaign;
                             act.faction = story_choice.faction;
                             a.menu_action(act);
                             return true;
                         },
                         600});
            const auto unless_direct = [direct](ScriptStep st) {
                return ScriptStep{st.name, [direct, run = std::move(st.run)](AppProbe& a, ui::InputFrame& f) { return *direct || run(a, f); },
                                  st.timeout_frames};
            };
            s.push_back(unless_direct(step_click_control("IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG", "IDC_NEW_CAMPAIGN_BUTTON")));
            // #452: FoC data asks TEXT_SUGGEST_TUTORIAL on the first click (a scripted run's profile is fresh: answered No),
            // then opens IDD_MAIN_CAMPAIGN_DIALOG; other data opens the story-set list.
            // #1036: the question is IDD_DIALOG_BOX2 (retail's wide box), or the quit box in data without it.
            auto asked = std::make_shared<bool>(false), asked_wide = std::make_shared<bool>(false),
                 main_dialog = std::make_shared<bool>(false);
            const auto top_is = [](AppProbe& a, const char* dialog) {
                const ui::GuiDialog* t = a.ui().gui.top();
                return t && t->name() == dialog;
            };
            s.push_back(unless_direct({"the tutorial question or a campaign dialog", [asked, asked_wide, top_is](AppProbe& a, ui::InputFrame&) {
                                           *asked = top_is(a, "IDD_DIALOG_BOX_QUIT_CONFIRM");
                                           *asked_wide = top_is(a, "IDD_DIALOG_BOX2");
                                           return *asked || *asked_wide || top_is(a, "IDD_MAIN_CAMPAIGN_DIALOG") ||
                                                  top_is(a, "IDD_CAMPAIGN_SELECTION_DIALOG");
                                       },
                                       120}));
            const auto when = [direct](std::shared_ptr<bool> flag, bool want, ScriptStep st) {
                return ScriptStep{st.name, [direct, flag, want, run = std::move(st.run)](AppProbe& a, ui::InputFrame& f) {
                                      return *direct || *flag != want || run(a, f);
                                  },
                                  st.timeout_frames};
            };
            s.push_back(when(asked, true, step_click_control("IDD_DIALOG_BOX_QUIT_CONFIRM", "IDC_DIALOG_BOX_BUTTON_RIGHT")));
            s.push_back(when(asked_wide, true, step_click_control("IDD_DIALOG_BOX2", "IDC_DIALOG_BOX_BUTTON_RIGHT")));
            s.push_back(unless_direct({"campaign dialog", [main_dialog, top_is](AppProbe& a, ui::InputFrame&) {
                                           *main_dialog = top_is(a, "IDD_MAIN_CAMPAIGN_DIALOG");
                                           return *main_dialog || top_is(a, "IDD_CAMPAIGN_SELECTION_DIALOG");
                                       },
                                       120}));
            s.push_back(unless_direct(step_shot("game_campaign_select.png")));
            const size_t first = s.size();
            exact_row("IDD_CAMPAIGN_SELECTION_DIALOG", "IDC_CAMPAIGNS_LIST", story_row);
            s.push_back(
                step_click_control("IDD_CAMPAIGN_SELECTION_DIALOG", story_faction == 0 ? "IDC_PLAY_FACTION_A_BUTTON" : "IDC_PLAY_FACTION_B_BUTTON"));
            for (size_t k = first; k < s.size(); ++k) s[k] = when(main_dialog, false, std::move(s[k]));
            // the dialog's Start plays one campaign; another one wanted is started with the action Start sends.
            auto start_click = std::make_shared<bool>(false);
            s.push_back(when(main_dialog, true, {"Start, or the wanted campaign's start action", [start_click, story_choice](AppProbe& a, ui::InputFrame&) {
                                                    const ui::CampaignChoice* c = a.ui().front.main_campaign();
                                                    *start_click = c && ascii_iequals(c->campaign, story_choice.campaign);
                                                    if (*start_click) return true;
                                                    std::printf("script: IDD_MAIN_CAMPAIGN_DIALOG starts %s: StartCampaign %s (%s)\n",
                                                                c ? c->campaign.c_str() : "nothing", story_choice.campaign.c_str(),
                                                                story_choice.faction.c_str());
                                                    ui::MenuAction act;
                                                    act.kind = ui::MenuAction::Kind::StartCampaign;
                                                    act.campaign = story_choice.campaign;
                                                    act.faction = story_choice.faction;
                                                    a.menu_action(act);
                                                    return true;
                                                },
                                                2}));
            s.push_back(when(start_click, true, step_click_control("IDD_MAIN_CAMPAIGN_DIALOG", "IDC_MAIN_CAMPAIGN_START")));
            if (add_story_mission_shots(s)) return s;
        } else if (tutorial_choice) {  // #46: a tutorial, started by the action its IDD_SELECT_TUTORIAL_DIALOG row sends
            s.push_back({"start the tutorial", [c = *tutorial_choice](AppProbe& a, ui::InputFrame&) {
                             const ui::GuiDialog* d = a.ui().gui.find("IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG");
                             if (!d || d != a.ui().gui.top()) return false;
                             ui::MenuAction act;
                             act.kind = ui::MenuAction::Kind::StartCampaign;
                             act.campaign = c.campaign;
                             act.faction = c.faction;
                             a.menu_action(act);
                             return true;
                         },
                         600});
            if (add_story_mission_shots(s)) return s;
        } else {
            s.push_back(step_click_control("IDD_SINGLE_PLAYER_GAMES_MENU_DIALOG", "IDC_CUSTOM_CAMPAIGN_BUTTON"));
            s.push_back(step_shot("game_campaign_select.png"));
            if (*custom_row >= 0) exact_row("IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG", "IDC_STAGING_MAP_LIST", custom_row);
            if (custom_choice) {
                s.push_back({"start the chosen custom campaign", [c = *custom_choice](AppProbe& a, ui::InputFrame&) {
                                 ui::MenuAction act;
                                 act.kind = ui::MenuAction::Kind::StartCampaign;
                                 act.campaign = c.campaign;
                                 act.faction = c.faction;
                                 a.menu_action(act);
                                 return true;
                             },
                             2});
            } else {
                s.push_back(step_click_control("IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG", "IDC_PLAY_BUTTON"));
            }
        }
        s.push_back(step_wait("galactic map", [](AppProbe& a) { return a.screen() == Screen::Galactic; }, 600));
        close_auto_holocron(s);
        s.push_back(step_ticks("galaxy runs", 30));
        // GALACTIC_DIALOGS §2: the opening Story_Dialog event adds its chapter to the mission holocron (retail: b_story_arc_g
        // flashes; [port: Gabriel] a new campaign opens the summary by itself). Clicking the holocron (re)opens the story
        // summary, which holds the ticks.
        {
            auto n = std::make_shared<int>(0);
            s.push_back({"holocron updated", [n](AppProbe& a, ui::InputFrame&) { return a.holocron_updates() > 0 || ++*n > 300; }, 400});
        }
        // without a chapter (Thrawn's Revenge's historical campaigns add none) the summary is not opened, so its shot
        // and close steps are skipped. Vanilla campaigns always have one.
        auto no_summary = std::make_shared<bool>(false);
        s.push_back(step_wait("holocron button opens the story summary", [no_summary](AppProbe& a) {
            if (a.holocron_chapters() == 0) {  // no story chapter in this campaign
                *no_summary = true;
                return true;
            }
            const ui::HudAction act(ui::hud_act::ButtonPress{ui::command_button_of("b_story_arc_g")});
            a.hud_actions({act});
            return a.story_summary_open() && a.ui().gui.find(ui::dlg::kStorySummary) != nullptr;
        }, 10));
        for (ScriptStep st : {step_shot("game_campaign_story.png"), step_click_control(ui::dlg::kStorySummary, "IDC_SUMMARY_DIALOG_CLOSE_BUTTON"),
                              step_wait("story summary closed", [](AppProbe& a) { return !a.story_summary_open(); }, 300)})
            s.push_back({st.name, [no_summary, run = std::move(st.run)](AppProbe& a, ui::InputFrame& f) { return *no_summary || run(a, f); }, st.timeout_frames});
        s.push_back(step_shot("game_campaign_galactic.png"));
        // ALAMO_SMOKE_HUD_CLICKS=a,b,...: each HUD component clicked in turn, 300 ticks, then game_campaign_click_<n>.png
        // (a mod's menu built from HUD components, e.g. Thrawn's Revenge GCMenu: Start_GC).
        {
            const std::string list = env_or_empty("ALAMO_SMOKE_HUD_CLICKS");
            size_t n = 0;
            for (size_t at = 0; at < list.size();) {
                size_t end = list.find(',', at);
                if (end == std::string::npos) end = list.size();
                if (end > at) {
                    s.push_back(step_click_hud(list.substr(at, end - at)));
                    s.push_back(step_ticks("after the HUD click", 300));
                    s.push_back(step_shot("game_campaign_click_" + std::to_string(++n) + ".png"));
                }
                at = end + 1;
            }
            // ALAMO_SMOKE_LOOK_PLANET=<planet type>: then the camera on that planet at the current zoom, and
            // game_campaign_look.png (to set against a retail capture of the same place).
            if (const std::string look = env_or_empty("ALAMO_SMOKE_LOOK_PLANET"); !look.empty()) {
                s.push_back({"look at " + look, [look](AppProbe& a, ui::InputFrame&) {
                                 if (a.screen() != Screen::Galactic) return false;
                                 for (const render::GalacticPlanetSnap& ps : a.galactic_view().frame().planets)
                                     if (ps.type < a.data().types.size() && ascii_iequals(a.data().types.name(ps.type), look)) {
                                         a.galactic_camera().set_look_at({ps.position.x, ps.position.y, 0.0f});
                                         return true;
                                     }
                                 a.control().notes.push_back("look: no planet of type " + look);
                                 return true;
                             },
                             120});
                s.push_back(step_ticks("camera settles", 30));
                s.push_back(step_shot("game_campaign_look.png"));
            }
        }
        if (env_or_empty("ALAMO_SMOKE_FLEET_SLOTS") == "1")
            s.push_back(step_fleet_slots("game_campaign_fleet_slots.png", "game_campaign_fleet_slot_drag.png"));
        if (env_or_empty("ALAMO_SMOKE_ZOOM_LIGHT") == "1") s.push_back(step_zoom_light("game_campaign_zoom_light.png"));
        if (env_or_empty("ALAMO_SMOKE_TRANSIT") == "1") {  // t32: a shot with any fleet in flight (opt-in, gives up after 3000 frames)
            auto n = std::make_shared<int>(0);
            s.push_back({"a fleet in transit", [n](AppProbe& a, ui::InputFrame&) {
                             for (const render::GalacticFleetSnap& fl : a.galactic_view().frame().fleets)
                                 if (fl.flags & render::kGalFleetMoving) {
                                     a.galactic_camera().set_look_at({fl.position.x, fl.position.y, 0.0f});
                                     return true;
                                 }
                             return ++*n > 3000;
                         }, 3100});
            s.push_back(step_shot("game_campaign_transit.png"));
        }
        // Galactic pause / resume. An AI attack's battle prompt (Thrawn's Revenge attacks in the first minutes) is
        // answered first, and the Pause key pressed again every 120 frames the session is not paused (the prompt took
        // the first press); in the vanilla smoke the first press pauses within a few frames, so the steps run as before.
        const size_t pause_at = s.size();
        add_pause_steps(s);
        s[pause_at] = answer_ai_attacks(std::move(s[pause_at]));
        {
            auto frames = std::make_shared<int>(0);
            ScriptStep& w = s[pause_at + 1];
            w = answer_ai_attacks({w.name, [frames, run = std::move(w.run)](AppProbe& a, ui::InputFrame& f) {
                                       if (run(a, f)) return true;
                                       if (++*frames % 120 == 0 && !a.choice_open()) {
                                           f.keys_down.set(ui::vk::kPause);
                                           f.keys_pressed.set(ui::vk::kPause);
                                       }
                                       return false;
                                   },
                                   w.timeout_frames});
        }
        s.push_back(step_encyclopedia("encyclopedia over a planet"));
        s.push_back(step_shot("game_campaign_encyclopedia.png"));
        // the fleet steps below (hops, attacks, the battle, the second attack and its auto-resolve) need a fleet of
        // the local player. A campaign that gives it none (Thrawn's Revenge's only custom set, GCMenu_Rebel, is the mod's
        // scripted selection menu: two planets, no starting forces) skips them with a log line; the pause, encyclopedia,
        // options, video modes, black market, holocron, story summary and campaign score checks before and after still run.
        // Decided on the first frame of the first fleet step, which then runs in that same frame: a campaign with a fleet
        // (every vanilla one) keeps its frame-for-frame step timing and command stream.
        auto no_fleet = std::make_shared<int>(-1);  // -1 not decided yet, 0 the local player has a fleet, 1 none
        auto gated = std::make_shared<size_t>(0);   // how many steps need the fleet
        const auto needs_fleet = [no_fleet, gated](ScriptStep st) {
            return ScriptStep{st.name, [no_fleet, gated, run = std::move(st.run)](AppProbe& a, ui::InputFrame& f) {
                                  if (*no_fleet < 0) {
                                      const galactic::GalacticSim* g = a.session() ? a.session()->galaxy() : nullptr;
                                      if (!g) return run(a, f);
                                      bool own = false;
                                      for (const galactic::FleetState& fl : g->fleets())
                                          own = own || (fl.alive && fl.owner == a.local_player() && !fl.contents.empty());
                                      *no_fleet = own ? 0 : 1;
                                      if (!own)
                                          std::printf("script: the local player owns no fleet in %s: the %zu galactic move, attack and battle steps "
                                                      "are skipped (each logs done without running)\n",
                                                      a.session()->spec().campaign.c_str(), *gated);
                                  }
                                  return *no_fleet == 1 || run(a, f);
                              },
                              st.timeout_frames};
        };
        const size_t fleet_steps = s.size();
        // Plain fleet hops by input, to arrival (click, then drag).
        s.push_back(answer_ai_attacks(step_galactic_move(false)));
        s.push_back(answer_ai_attacks(step_galactic_move(true)));
        s.push_back(answer_ai_attacks(step_galactic_attack()));
        // The pending-battle choice (message box): Fight.
        s.push_back(step_wait("battle prompt shown", [](AppProbe& a) { return a.choice_open(); }, 6000));
        s.push_back(step_shot("game_campaign_battle_choice.png"));
        s.push_back(step_wait("Begin", [](AppProbe& a) {
            const ui::HudAction act(ui::hud_act::BattleBegin{});
            a.hud_actions({act});
            return !a.choice_open();
        }, 10));
        battle_steps("game_campaign");
        s.push_back(step_wait("back on the galactic map", [](AppProbe& a) { return a.screen() == Screen::Galactic && !a.battle_view().active() && !a.battle_end_open(); }, 20000));
        // Shot at once: the AI may start the next conflict within a few ticks (the shot holds the sim).
        s.push_back(step_shot("game_campaign_galactic_after.png"));
        if (env_or_empty("ALAMO_SMOKE_INVADE") == "1") {  // opt-in: a land invasion and its tactical battle (mods' land maps)
            auto skip = std::make_shared<bool>(false);
            const size_t invade_at = s.size();
            s.push_back(answer_ai_attacks(step_galactic_invade(skip)));
            s.push_back(step_wait("invasion battle prompt shown", [](AppProbe& a) { return a.choice_open(); }, 6000));
            s.push_back(step_shot("game_campaign_invade_choice.png"));
            s.push_back(step_wait("Begin the invasion", [](AppProbe& a) {
                const ui::HudAction act(ui::hud_act::BattleBegin{});
                a.hud_actions({act});
                return !a.choice_open();
            }, 10));
            battle_steps("game_campaign_land");
            s.push_back(step_wait("back on the galactic map after the invasion",
                                  [](AppProbe& a) { return a.screen() == Screen::Galactic && !a.battle_view().active() && !a.battle_end_open(); }, 20000));
            for (size_t k = invade_at + 1; k < s.size(); ++k)
                s[k] = ScriptStep{s[k].name, [skip, run = std::move(s[k].run)](AppProbe& a, ui::InputFrame& f) { return *skip || run(a, f); },
                                  s[k].timeout_frames};
        }
        // GALACTIC_DIALOGS §3.1: a second attack answered Auto-Resolve - resolved at once (no progress dialog), the red
        // result line, then the battle-end screen.
        // A prompt for one of our own attacks already up (Thrawn's Revenge: the first fleet went on past the battle to its
        // target, Emberlene) is the one answered: a new order would move that fleet out of its pending conflict.
        {
            ScriptStep attack = step_galactic_attack();
            s.push_back({attack.name, [run = std::move(attack.run)](AppProbe& a, ui::InputFrame& f) {
                             const galactic::ConflictInfo* c = a.choice_open() && a.session() ? a.session()->conflict_head() : nullptr;
                             if (c && c->attacker == a.local_player()) {
                                 std::printf("script: our own attack's battle prompt is up: answered instead of a new attack\n");
                                 return true;
                             }
                             return run(a, f);
                         },
                         attack.timeout_frames});
        }
        s.push_back(step_wait("battle prompt shown again", [](AppProbe& a) { return a.choice_open(); }, 6000));
        s.push_back(step_wait("Auto-Resolve", [](AppProbe& a) {
            const ui::HudAction act(ui::hud_act::BattleAutoResolve{});
            a.hud_actions({act});
            return !a.choice_open();
        }, 10));
        s.push_back(step_wait("auto-resolve battle-end screen", [](AppProbe& a) { return a.auto_results() > 0 && a.battle_end_open() && a.ui().gui.find(ui::dlg::kBattleEnd) && a.screen_text().empty(); }, 600));
        s.push_back(step_shot("game_campaign_auto_result.png"));
        s.push_back(step_click_control(ui::dlg::kBattleEnd, "IDC_CONTINUE_BUTTON"));
        *gated = s.size() - fleet_steps;
        for (size_t k = fleet_steps; k < s.size(); ++k) s[k] = needs_fleet(std::move(s[k]));
        add_holocron_day_steps(s);
        // The galaxy stands still from here (presentation-only hold: no AI conflict interrupts the screen checks).
        s.push_back(step_wait("hold the galaxy", [](AppProbe& a) {
            a.control().script_hold = true;
            return true;
        }, 10));
        // In-game options (legacy docs/re/MAIN_LOOP.md §1.5): the HUD's options button opens the game menu, which pauses the session; the
        // options and their video page keep it paused (the video page lists the display modes); Esc x3 closes them all and
        // the session runs again. The galaxy is held already (no tick moves).
        s.push_back(step_wait("options button opens the game menu", [](AppProbe& a) {
            const ui::HudAction act(ui::hud_act::ButtonPress{ui::command_button_of("b_option_g")});
            a.hud_actions({act});
            return a.menu_paused() && a.ui().front.pause_menu_open();
        }, 10));
        s.push_back(step_click_control("IDD_GAME_OPTIONS_DIALOG", "IDC_INGAME_OPTIONS"));
        s.push_back(step_click_control("IDD_IN_GAME_OPTIONS_DIALOG", "IDC_IN_GAME_OPTIONS_VIDEO"));
        s.push_back(step_wait("video options list the resolutions", [](AppProbe& a) {
            const ui::GuiDialog* d = a.ui().gui.find("IDD_VIDEO_OPTIONS_DIALOG");
            const ui::GuiControl* l = d ? d->get("IDC_RESOLUTION_LIST") : nullptr;
            if (!d || !a.menu_paused()) return false;
            const size_t n = l ? l->items.size() : 0;
            std::printf("script: video options - %zu resolutions (%zu display modes), selected %d, session paused\n", n, a.display_mode_list().size(),
                        l ? l->selected : -1);
            if (n != a.display_mode_list().size()) {
                a.control().notes.push_back("video options: resolution list not filled");
                a.control().smoke_ok = false;
            }
            return true;
        }, 120));
        s.push_back(step_shot("game_campaign_video_options.png"));
        if (env_or_empty("ALAMO_SMOKE_SCREENS") == "1") s.push_back(step_shot("game_campaign_screen_video.png"));
        s.push_back(step_key("close the video options", ui::vk::kEscape));
        s.push_back(step_key("close the options", ui::vk::kEscape));
        s.push_back(step_key("close the game menu", ui::vk::kEscape));
        s.push_back(step_wait("game menu closed, session unpaused", [](AppProbe& a) { return !a.menu_dialog_open() && !a.menu_paused(); }, 120));
        // P4 host: the black-market panel with the local player's real offers (bm_offers) at a planet of another playable
        // faction - a presentation-only preview: the scripted campaign has no natural black-market dialog (that needs an
        // Underworld hero at a Corruption_Black_Market planet), and the preview sends no command.
        s.push_back(step_wait("black market panel", [](AppProbe& a) {
            const galactic::GalacticSim* g = a.session() ? a.session()->galaxy() : nullptr;
            if (!g) return true;
            if (!a.panel_preview()) {
                for (size_t i = 0; i < g->planets().size() && !a.preview_planet(); ++i) {
                    const galactic::PlanetState& p = g->planets()[i];
                    if (!p.is_planet || p.owner == a.local_player() || p.owner < 0 || static_cast<size_t>(p.owner) >= g->players().size()) continue;
                    const uint32_t f = g->players()[static_cast<size_t>(p.owner)].faction;
                    if (f < g->rules().factions.size() && g->rules().factions[f].is_playable) a.set_preview_planet(static_cast<uint32_t>(g->store().id(p.object)));
                }
                a.set_panel_preview(galactic::kSpecialBlackMarket);
            }
            return a.market_open() || !a.preview_planet();  // no such planet: nothing to show
        }, 120));
        s.push_back(step_shot("game_campaign_black_market.png"));
        s.push_back(step_wait("black market closed", [](AppProbe& a) {
            a.set_panel_preview(0);
            return true;
        }, 10));
        // Holocron (hotkey): droid log, then the tech tree and the production summary pages; Esc closes.
        s.push_back(step_hotkey("advisor key", ui::hk::kDroidAdvisor));
        s.push_back(step_wait("droid log shown", [](AppProbe& a) { return a.info().info_dialog() == ui::dlg::kDroidLog; }, 300));
        s.push_back(step_shot("game_campaign_droid_log.png"));
        s.push_back(step_wait("tech tree page", [](AppProbe& a) {
            a.open_holocron(ui::InfoPage::TechTree);
            return !a.info().info_dialog().empty() && a.info().info_page() == ui::InfoPage::TechTree;
        }, 300));
        s.push_back(step_shot("game_campaign_tech_tree.png"));
        s.push_back(step_wait("production summary page", [](AppProbe& a) {
            a.open_holocron(ui::InfoPage::SummaryProduction);
            return a.info().info_dialog() == ui::dlg::kSummaryProduction;
        }, 300));
        s.push_back(step_shot("game_campaign_summary.png"));
        s.push_back(step_key("close the holocron", ui::vk::kEscape));
        s.push_back(step_wait("holocron closed", [](AppProbe& a) { return a.info().info_dialog().empty(); }, 300));
        // Story summary (b_story_arc_g opens it; [smoke] called directly): objectives + recap of the local plot set.
        s.push_back({"story summary", [n = std::make_shared<int>(0)](AppProbe& a, ui::InputFrame&) {
                         if (*n == 1) a.open_story_summary();
                         return ++*n > 3;
                     },
                     100});
        s.push_back(step_wait("story summary shown", [](AppProbe& a) { return a.ui().gui.find(ui::dlg::kStorySummary) != nullptr; }, 300));
        s.push_back(step_shot("game_campaign_story_summary.png"));
        s.push_back(step_key("close the story summary", ui::vk::kEscape));
        s.push_back(step_wait("story summary closed", [](AppProbe& a) { return a.ui().gui.find(ui::dlg::kStorySummary) == nullptr; }, 300));
        // Campaign end: [smoke] forced (the galaxy is not conquered in a smoke run) - the campaign score, then Quit.
        s.push_back(step_wait("campaign score", [](AppProbe& a) {
            if (!a.campaign_over()) a.show_campaign_end(true);
            return a.ui().gui.find(ui::dlg::kCampaignScore) != nullptr;
        }, 300));
        s.push_back(step_shot("game_campaign_score.png"));
        s.push_back(step_click_control(ui::dlg::kCampaignScore, "IDC_QUIT_BUTTON"));
        s.push_back(step_wait("main menu after the campaign", [](AppProbe& a) { return a.screen() == Screen::Menu; }, 300));
    }
    return s;
}

}  // namespace alamo_game_app
