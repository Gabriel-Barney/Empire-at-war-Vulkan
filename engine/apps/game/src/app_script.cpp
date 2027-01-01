// The smoke programs in execution order. Each command is implemented with its topic.
#include "script_steps.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"

namespace alamo_game_app {

constexpr int kSmokeSkirmishBuys = 14;  // units bought in the space skirmish smoke (more than the space unit cap holds)
constexpr const char* kSmokeSkirmishBuyType = "Corellian_Corvette";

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
// Full_Story_Campaign_Underworld, EaW's story campaigns, the tutorials, a mod's custom set): the mission's load screen,
// Begin, then game_story_mission_<frame>.png that many frames after Begin (the opening crawl, cinematic letterbox, text,
// fades and locks by eye). True when the steps were added: the script then ends there.
bool add_story_mission_shots(std::vector<ScriptStep>& s) {
    const std::vector<int> story_shots = frame_list_env("ALAMO_SMOKE_STORY_SHOTS");
    if (story_shots.empty()) return false;
    // a campaign that opens on the galaxy map (FoC's Tutorial_One) has no load screen: its frames count from the map. A
    // campaign's first story event shows the map for a tick or two before its mission: only a map that stays counts. A
    // dedicated owner's ticks do not follow the drawn frames, so there its own ticks count.
    auto galactic = std::make_shared<bool>(false);
    s.push_back(script::step_wait("story mission load screen or galaxy map", [galactic, shown = 0](AppProbe& a) mutable {
        shown = a.screen() == Screen::Galactic ? shown + 1 : 0;
        *galactic = a.dedicated_live() ? shown > 0 && a.live_tick() > 60 : shown > 10;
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

std::vector<ScriptStep> script::make_script(const SmokeOptions& opt, AppProbe& probe) {
    std::vector<ScriptStep> s;
    // Intro movies (when FFmpeg's Bink decoder is present): one frame shown, PNG, then Esc skips each one.
    // #46: ALAMO_SMOKE_MOVIE_SHOTS=<frame>,<frame>,... (with --movie <name>, e.g. a text-crawl movie) shoots the movie at
    // those frames as game_intro_movie_<frame>.png and skips it only after the last one (the crawl's scroll by eye).
    const std::vector<int> movie_shots = frame_list_env("ALAMO_SMOKE_MOVIE_SHOTS");
    const int last_shot = movie_shots.empty() ? 0 : *std::max_element(movie_shots.begin(), movie_shots.end());
    s.push_back({"intro movies skipped", [movie_shots, last_shot, n = 0](AppProbe& a, ui::InputFrame& f) mutable {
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
    const int builder_row = std::atoi(env_or_empty("ALAMO_SMOKE_BUILDER_ROW").c_str());  // the fewest options to accept
    if (opt.smoke == "dedicated" && builder_row <= 0) {
        add_dedicated_steps(s);
        return s;
    }
    if (opt.smoke == "saveload") {  // N1 follow-up: the save / load menus driven like a player (app_script_saveload.cpp)
        add_saveload_steps(s);
        return s;
    }
    s.push_back(step_shot("game_main_menu.png"));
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
            const auto b = sim::live_battle_view(a.session()->battle());
            const bool drawn = a.screen() == Screen::Menu && a.battle_active() && b && a.draw_stats().draws > 0 &&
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
                const auto b = sim::live_battle_view(a.demo_session() ? a.session()->battle() : nullptr);
                if (!b) return true;  // the demo did not start (noted above)
                const auto objs = a.drawn_units();
                if (st->pos.empty()) {
                    st->t0 = b->frame();
                    for (const DrawnUnit& o : objs)
                        if (o.owner >= 0 && b->has_combat_unit(o.id)) st->pos[o.id] = {o.position.x, o.position.y};
                    return false;
                }
                if (b->frame() < st->t0 + 114) return false;
                if (st->late.empty()) {
                    for (const DrawnUnit& o : objs) st->late[o.id] = {o.position.x, o.position.y};
                    return false;
                }
                if (b->frame() < st->t0 + 120) return false;
                uint32_t moving = 0, forward = 0, sideways = 0, backward = 0;
                double sum_cos = 0.0;
                for (const DrawnUnit& o : objs) {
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
                    const auto b = sim::live_battle_view(a.demo_session() ? a.session()->battle() : nullptr);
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
                    const auto b = sim::live_battle_view(a.demo_session() ? a.session()->battle() : nullptr);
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
                const auto b = sim::live_battle_view(a.session()->battle());
                bool any_unit = false;
                for (const DrawnUnit& o : a.drawn_units())
                    if (b && o.owner >= 0 && b->has_combat_unit(o.id)) any_unit = true;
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
            const auto b = sim::live_battle_view(a.demo_session() ? a.session()->battle() : nullptr);
            return !b || b->frame() >= *tick0 + 30;
        }, 600));
        s.push_back(step_click_control("IDD_MAIN_MENU_DIALOG", "IDC_MAIN_MENU_SINGLE_PLAYER_GAMES"));
        s.push_back(step_wait("attract demo runs under the single-player dialog", [tick0](AppProbe& a) {
            const auto b = sim::live_battle_view(a.demo_session() ? a.session()->battle() : nullptr);
            if (!b) {
                a.control().notes.push_back("attract demo stopped by the menu input");
                a.control().smoke_ok = false;
                return true;
            }
            const bool ok = a.attract_running() && a.battle_active() && a.draw_stats().draws > 0 && b->frame() >= *tick0 + 60 &&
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
                    const auto b = sim::live_battle_view(a.session() ? a.session()->battle() : nullptr);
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
        add_card_click_steps(s);
        if (opt.fleet_groups) add_fleet_group_steps(s, prefix);
        s.push_back(step_encyclopedia("encyclopedia over a unit"));
        s.push_back(step_shot(prefix + "_encyclopedia.png"));
        if (env_or_empty("ALAMO_SMOKE_SCREENS") == "1") s.push_back(step_unit_tooltip(prefix + "_screen_tooltip.png"));
        s.push_back(step_attack_enemy(no_enemy));
        s.push_back(step_wait("attack routed into the battle", [no_enemy](AppProbe& a) {
            return *no_enemy || (a.order_stats().attacks >= 1);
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
        s.push_back(step_wait("move routed", [waits = 0u](AppProbe& a) mutable {
            if (a.order_stats().moves >= 1) return true;
            if (a.session() && ++waits == 300) {
                std::printf("script: move not routed after 300 frames - %llu rejected; selection:",
                            static_cast<unsigned long long>(a.order_stats().rejected));
                for (const objects::ObjectId id : a.sim_selection()) {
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
            return a.session() && (*no_enemy || a.order_stats().attacks >= 2) && a.order_stats().moves >= 2;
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
        // Battle end (time limit): the battle-end screen, then Esc, which is its Continue (#2272).
        s.push_back(step_wait("battle-end screen", [](AppProbe& a) { return a.battle_end_open() && a.ui().gui.find(ui::dlg::kBattleEnd); }, 20000));
        s.push_back(step_shot(prefix + "_battle_end.png"));
        if (env_or_empty("ALAMO_SMOKE_SCREENS") == "1") s.push_back(step_victory_screen(prefix + "_screen_victory.png"));
        s.push_back(step_key("close the results", ui::vk::kEscape));
        s.push_back(step_wait("on from the results", [](AppProbe& a) { return !a.battle_end_open(); }, 120));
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
            add_buy_steps(s, "_SQUADRON");  // a second type for the cards of the selection (add_card_click_steps)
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
        if (env_or_empty("ALAMO_SMOKE_STARTING_UNITS") == "1") {
            constexpr const char* options = "IDD_INTERNET_STAGING_DIALOG_ADVANCED_SKIRMISH_OPTIONS";
            constexpr const char* units = "IDC_ALLOW_STARTING_UNIT_PURCHASE";
            s.push_back(step_click_control("IDD_SKIRMISH_STAGING_DIALOG", "IDC_SELECT_OPTIONS"));
            s.push_back({"enable free starting units", [click = step_click_control(options, units)](AppProbe& a, ui::InputFrame& f) {
                             const auto* d = a.ui().gui.find(options);
                             const auto* c = d ? d->get(units) : nullptr;
                             return (c && c->checked) || click.run(a, f);
                         }, 120});
            s.push_back(step_click_control(options, "IDC_BUTTON_ACCEPT"));
        }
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
                s.push_back(step_staging_faction());
                s.push_back(step_click_control("IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG", "IDC_PLAY_BUTTON"));
            }
            if (add_story_mission_shots(s)) return s;
            if (builder_row > 0) {
                s.push_back(step_wait("the campaign's battle loaded", [](AppProbe& a) {  // no load screen with the dedicated thread
                    return a.screen() == Screen::Battle || (a.screen() == Screen::BattleLoad && a.ui().load.ready());
                }, 6000));
                s.push_back(step_load_begin());
                s.push_back(step_ticks("battle settles", 60));
                add_builder_row_steps(s, static_cast<uint32_t>(builder_row));
                return s;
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
                                 for (const DrawnPlanet& ps : a.drawn_planets())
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
                             if (const auto fleet = a.moving_fleet()) {
                                 a.galactic_camera().set_look_at({fleet->x, fleet->y, 0.0f});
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
        s.push_back(step_wait("back on the galactic map", [](AppProbe& a) { return a.screen() == Screen::Galactic && !a.battle_active() && !a.battle_end_open(); }, 20000));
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
                                  [](AppProbe& a) { return a.screen() == Screen::Galactic && !a.battle_active() && !a.battle_end_open(); }, 20000));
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
            std::printf("script: video options - %zu resolutions (%zu display modes), selected %d, session paused\n", n, a.display_mode_count(),
                        l ? l->selected : -1);
            if (n != a.display_mode_count()) {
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
        s.push_back(story_summary_step<AppProbe>());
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
