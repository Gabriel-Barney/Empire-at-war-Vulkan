// alamo_game App: the story presentation rewards (ui2; legacy docs/re/STORY_PRESENTATION_REWARDS.md). The fired rewards of the
// local player's plots feed game::StoryPresenter (story_present.hpp, data-free and tested without a window); this file
// wires its state to the host: the text column (SCREEN_TEXT / MULTIMEDIA lines on the tutorial_text / tutorial_text_back
// look), the advisor hint box, and what the other tasks of the group read (locks, camera commands, pointers).
//
// Presentation only (rule 3): nothing here writes sim state. The presenter's clock is now_s_ (wall time).
#include "game_app.hpp"

#include "alamo/galactic/economy.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/ui/hud_buttons.hpp"

namespace alamo_game_app {

namespace {
constexpr uint32_t kTextLayer = 9, kBackLayer = 8;
}  // namespace

// The presenter's hooks (text ids, type display names) and the per-session reset.
void App::story_present_setup() {
    StoryPresenter::Hooks h;
    h.text = [this](std::string_view id) -> std::u32string {
        if (const std::u16string* s = ui_.text.find(id)) return ui::utf16_to_utf32(*s);
        return {};
    };
    StoryPresenter::Config& cfg = session_ui_.presenter.config();  // Advisor_Hint_Interval / Advisor_Hint_Duration
    load_story_advisor_config(data_.db.constants(), cfg);
    StoryPresenter::Colors colors;  // the screen-text colours (STORY_PRESENTATION_REWARDS §1.1)
    load_story_colors(data_.db.constants().element, colors);
    session_ui_.presenter.set_colors(colors);
    advisor_.hints_mode = 255;  // #149: the clock itself is the presenter's (reset with it, restored from a save)
    h.type_name = [this](std::string_view type) -> std::u32string {
        const uint32_t t = data_.rules.find_type(type);
        if (t == 0xFFFFFFFFu) return {};
        return type_label(data_, ui_.text, static_cast<objects::TypeIndex>(t));
    };
    session_ui_.presenter.set_hooks(std::move(h));
}

// the presenter the loaded save carried (GameSession "game" chunk v2), read at this frame's clock. False (presenter
// reset) when the save has none (v1) or it does not read.
void App::sync_live_story_scripts() {
#ifdef ALAMO_SIM_HAVE_STORY
    auto& loads = session_ui_.live_story.batch.dialog_loads;
    if (!loads.empty()) {
        sync_story_script_names(loads, data_, session_ui_.story_scripts);
        loads.clear();
    }
#endif
}

std::vector<ui::StoryDialogInfo> App::take_live_story_dialogs(std::vector<StoryMovie>* movies,
                                                              std::vector<StoryDialogMeta>* meta) {
#ifdef ALAMO_SIM_HAVE_STORY
    sync_live_story_scripts();
    auto& entries = session_ui_.live_story.batch.dialog_entries;
    if (entries.empty()) return {};
    std::vector<ui::StoryDialogInfo> out = build_story_dialogs(entries, session_ui_.story_scripts, ui_.text, movies, meta);
    entries.clear();
    return out;
#else
    (void)movies;
    (void)meta;
    return {};
#endif
}

bool App::story_present_restore() {
    std::optional<std::vector<uint8_t>> saved;
    if (session_) saved = session_->take_loaded_presentation();
    else if (auto* live = game::live_session_host_ptr(session_ui_.live_sim)) saved = live->take_loaded_presentation();
    if (!saved) return false;
    ByteReader r(*saved);
    if (session_ui_.presenter.read(r, now_s_) && ui_.galactic_hud.read_fleet_order(r)) return true;
    std::printf("saves: the story presentation state did not read; the lasting rewards are fed again\n");
    session_ui_.presenter.reset();
    return false;
}

// Feed one reward and the clocks; called by story_reward_step for every reward of a local plot set.
void App::story_present_reward(const lua::StoryFired& f, uint8_t mode) {
    std::vector<std::string> params;
    params.reserve(f.reward_params.size());
    for (const lua::StoryParam& p : f.reward_params) params.push_back(p.text);
    session_ui_.presenter.on_reward(f.reward_type, params, now_s_, mode);
}

// Lua calls that reach the presenter (lua_presentation).
void App::story_present_lua(const lua::PresentationEvent& e) {
    using Op = lua::PresentationOp;
    if (e.op == Op::GameMessage && !e.args.empty()) {
        session_ui_.presenter.game_message(e.args.front().text);
    } else if (e.op == Op::RemoveAllText) {
        session_ui_.presenter.remove_all_text();
    }
    // Lua Highlight / Highlight_Small make a real Object_Highlight[_Small] object (legacy docs/re/STORYB_T17_SPAWNS_AND_DEATH.md
    // §1), which the scene draws; the 2D bracket stand-in is kept for the HIGHLIGHT_OBJECT reward only.
}

// 6.4 / 6.5: the local player's periodic hint text (Galactic / Space / Land_Advisor_Hints of the faction), the first one 90
// ticks after the mode starts, then every Advisor_Hint_Interval seconds; the hint sound per queue entry (6.6). Retail runs it per
// sim tick of the mode: a battle uses its frame (a pause stops it), the galactic mode the render clock since it began [port].
void App::story_advisor_frame() {
    const auto* live = game::live_session_host_ptr(session_ui_.live_sim);
    if ((!session_ && !live) || bench_active() || demo_session()) return;
    // #149: the clock (mode, tick, galactic seconds) is the presenter's (advisor_step), so a save carries it and a load
    // continues the schedule; the galactic seconds stop while the session is paused.
    uint8_t mode = 255;
    uint32_t frame = 0;
    bool paused = false;
    if (session_) {
        paused = session_->paused();
        if (const auto b = sim::live_battle_view(battle()); b && screen() == Screen::Battle) {
            mode = bview_.space() ? 1 : 2;
            frame = static_cast<uint32_t>(b->frame());
        } else if (galaxy() && screen() == Screen::Galactic) {
            mode = 0;  // 6.4: begins once per campaign (a return from a battle does not restart its hint clock)
        }
    } else if (live) {
        paused = session_ui_.live_story.state.session_paused;
        if (bview_.active() && screen() == Screen::Battle) {
            mode = bview_.space() ? 1 : 2;
            frame = static_cast<uint32_t>(session_ui_.live_story.state.battle_frame);
        } else if (screen() == Screen::Galactic) {
            mode = 0;
        }
    }
    const uint32_t tick = session_ui_.presenter.advisor_step(mode, frame, static_cast<double>(dt_), paused);
    if (mode == 255) return;
    if (mode != advisor_.hints_mode) {  // the mode's faction hint list (after a load too)
        advisor_.hints = faction_advisor_hints(data_.db, local_faction(), mode);
        advisor_.hints_mode = mode;
    }
    session_ui_.presenter.tick_advisor(mode, tick, advisor_.hints);
}

void App::story_present_frame() {
    // Retail shows the next hint only with no Bink movie open, no advanced map and no cinematic mode (§6.3).
    // ... nor while the Lua cinematic camera or mode is on (5.8).
    // q6 t36 (Q6_T27 §3 and "Probe answer" 7 [H]): any open Bink holds the queue (the full-screen slot, a talking head on the
    // advisor slot, the Light_Loop an encyclopedia pop-up keeps open), except the Light_Loop held for the text that just
    // ended: retail closes it and opens it again in the frame the next text starts. [port] the pop-up holds the queue also
    // when that movie cannot open.
    const bool popup = encyclopedia().stage() == ui::EncyclopediaPanel::Stage::Shown;
    const bool bink = full_movie_.playing() || (advisor_movie_.playing() && !light_loop_held());
    const bool blocked = bink || popup || session_ui_.planet_map_open || session_ui_.presenter.cinematic_mode() || story_hides_hud();
    session_ui_.presenter.config().subtitles = menu_.options.audio.subtitles;  // IDC_USE_MOVIE_SUBTITLES gates the Subtitle channel (1.1)
    session_ui_.presenter.update(now_s_, blocked);
    light_loop_step(popup);
    // ACTIVATE_RETRY_DIALOG as a reward (5.4): the same IDD_RETRY_DIALOG as the Lua call. USE_RETRY_DIALOG only marks the end-of-battle
    // choice (retail reads it in the battle-end flow, which the port's defeat path already routes to this dialog); HIDE_AUTORESOLVE
    // has no reader in retail (5.3), so the flag is kept and nothing reads it.
    if (session_ui_.presenter.take_retry_request() && info_ui_.screens.show_retry()) ++totals_.retry_boxes;
    for (uint32_t n = session_ui_.presenter.take_text_hint_sounds(); n > 0; --n) audio_.ui("GUI_Text_Hint_SFX");  // 1.1: the HINT channel's sound
    if (const std::optional<bool> od = session_ui_.presenter.take_objective_display()) session_ui_.battle.hud.show_objectives(*od);  // 5.5: one shared byte
    story_advisor_frame();
    // TUTORIAL_DIALOG (4): IDD_TUTORIAL_DIALOG with the localized text; a dialog already up ignores the next one.
    for (const StoryTutorialDialog& d : session_ui_.presenter.take_dialogs()) {
        if (info_ui_.dialogs.tutorial_open()) continue;
        std::u32string text;
        if (const std::u16string* s = ui_.text.find(d.text_id)) text = ui::utf16_to_utf32(*s);
        else text = ui::utf8_to_utf32(d.text_id);  // [port] a missing id shows the id
        info_ui_.dialogs.show_tutorial({std::move(text)}, d.continue_button);
    }
    if (session_ui_.presenter.hint_started()) {  // 6.6: Message for the back of the queue, Urgent for a front insert, Hint for the periodic text
        const StoryShownHint* sh = session_ui_.presenter.shown_hint();
        const StoryHint::Sound snd = sh ? sh->hint.sound : StoryHint::Sound::Message;
        audio_.faction_sfx(snd == StoryHint::Sound::Urgent ? "SFXEvent_HUD_Advisor_Urgent_Message"
                           : snd == StoryHint::Sound::Hint ? "SFXEvent_HUD_Advisor_Hint"
                                                           : "SFXEvent_HUD_Advisor_Message");
        // ui4 t11 (P4_SIM_SYSTEMS §2.7.2): a line shown in galactic mode goes to the Droid Log as three rows.
        if (sh && screen() == Screen::Galactic) {
            std::optional<int32_t> gal_day;
            if (const galactic::GalacticSim* g = galaxy()) gal_day = static_cast<int32_t>(g->galactic_day());
            else if (game::live_session_host_ptr(session_ui_.live_sim))
                gal_day = static_cast<int32_t>(session_ui_.live_story.state.galactic_day);
            if (gal_day) {
                const std::u16string* day = ui_.text.find("TEXT_LOG_CYCLE_01");
                const std::u16string* sep = ui_.text.find("TEXT_HELP_SEPERATOR");
                for (std::u32string& r : game::droid_log_rows(day ? ui::utf16_to_utf32(*day) : std::u32string(U"Day ##0"),
                                                              *gal_day, sh->hint.text,
                                                              sep ? ui::utf16_to_utf32(*sep) : std::u32string(U"________")))
                    session_ui_.droid_rows.push_back(std::move(r));
                // mcx4 t14 (P4_SIM_SYSTEMS §2.7.2): "Day N" in Droid_Date_Color, the text in the line's colour, the
                // separator in Droid_Seperator_Color.
                const StoryColor lc = sh->hint.color;
                session_ui_.droid_row_colors.insert(session_ui_.droid_row_colors.end(), {hud_consts_.droid_date_color, ui::Rgba8{lc.r, lc.g, lc.b, lc.a},
                                                                   hud_consts_.droid_separator_color});
            }
        }
    }
}

// q6 t36 (Q6_T27 §3, 0x140305c40 [H]): while a hint text or an encyclopedia pop-up is up and no other movie is open, the
// HUD plays Light_Loop looping on the advisor slot; when both are gone it closes it. The slot is shared with the story's
// talking heads: one of those replaces it (advisor_.light_loop is cleared where they open).
bool App::light_loop_held() const { return advisor_.light_loop && advisor_movie_.playing() && ascii_iequals(advisor_movie_.name(), "Light_Loop"); }

void App::light_loop_step(bool popup) {
    if (advisor_.light_loop && !light_loop_held()) advisor_.light_loop = false;  // stopped elsewhere (session end, benchmark)
    const bool want = session_ui_.presenter.hint_up(now_s_) || popup;
    if (want && !advisor_.light_loop && !advisor_.light_loop_failed && !advisor_movie_.playing() && !full_movie_.playing() && !advisor_.story_playing()) {
        std::string err;
        if (open_advisor_movie("Light_Loop", true, &err, MovieSlot::Lookup::Registered)) {
            advisor_.light_loop = true;
        } else {
            advisor_.light_loop_failed = true;  // once per run: no retry every frame
            std::fprintf(stderr, "advisor movie Light_Loop: %s\n", err.c_str());
        }
    } else if (!want && advisor_.light_loop) {
        advisor_movie_.stop(audio_);
        gpu_.hud.clear_image_page(kAdvisorPage);
        advisor_.light_loop = false;
    }
}

// The text column (§1.1): lines from the top-left, the typewriter reveal, one back plate around the block. #1053: the
// geometry is game::story_text_layout (0x31d750 [H]) from the screen's top-left corner; the cinematic camera (CinematicClass
// +0x34a: the Lua cinematic camera, the battle cam, the TSW shot) widens the plate and the wrap to the canvas.
void App::build_story_text(ui::HudDrawList& dl, const ui::HudCanvas& canvas) {
    const auto& lines = session_ui_.presenter.lines(now_s_);
    const bool notices = screen() == Screen::Galactic && !session_ui_.screen_text.empty();
    if ((!notices && lines.empty()) || !ui_.fonts) return;
    const ui::StoryTextLook look = ui::story_text_look(ui_.components, *ui_.fonts, canvas);
    const int32_t font = look.style.font;
    if (font < 0) return;
    const bool cinematic = story_.camera().active() || cine().shot.active() || cine().cam.active();
    const auto layout = [&](size_t n) {
        return story_text_layout(canvas.corners[0].x, canvas.corners[0].y, canvas.width, canvas.units_per_pixel_x,
                                 canvas.units_per_pixel_y, n, cinematic, look.back_width, look.line_step);
    };
    const float wrap_px = ui::wrap_width_px(canvas, layout(0).wrap_width);
    struct Row {
        std::u32string text;
        ui::Rgba8 color;
    };
    std::vector<Row> rows;
    for (const StoryTextLine& l : lines) {
        const std::vector<std::u32string> wrapped = ui::wrap_text(*ui_.fonts, font, l.text, wrap_px);
        const size_t revealed = l.typewriter ? l.revealed(now_s_, hud_consts_.text_reveal_rate) : l.text.size();  // mcx4 t14
        size_t pos = 0;
        for (const std::u32string& w : wrapped) {
            // a continuation row starts only after the row above has finished (§1.1): the characters are revealed in order
            const size_t take = revealed > pos ? std::min(w.size(), revealed - pos) : 0;
            pos += w.size();
            rows.push_back({w.substr(0, take), {l.color.r, l.color.g, l.color.b, l.color.a}});
        }
    }
    if (rows.empty() && !notices) return;
    const StoryTextLayout l = layout(rows.size());
    if (!rows.empty() && look.back_color.a > 0)
        ui::add_atlas_quad(dl, kBackLayer, ui::HudList::Alpha, ui_.atlas, look.back_texture, {l.plate_cx, l.plate_cy},
                           {l.plate_w, l.plate_h}, 1.0f, look.back_color, {l.plate_w, l.plate_h});
    ui::HudTextStyle st = look.style;
    float y = l.first_y + look.text_offset.y;  // ui::add_text's anchor is the line's vertical centre, as retail's line position
    for (const Row& r : rows) {
        if (!r.text.empty()) {
            st.color = r.color;
            ui::add_text(dl, kTextLayer, ui::HudList::Text, *ui_.fonts, canvas, r.text, {l.left + look.text_offset.x, y}, st);
        }
        y -= l.line_step;
    }
    if (notices)
        ui::add_galactic_screen_text(dl, *ui_.fonts, canvas, session_ui_.screen_text, {l.left + look.text_offset.x, y}, look, l.wrap_width);
}

// The advisor hint (§6.3): one hint at a time in a plate above the command bar, fading in and out. [port] placement.
void App::build_story_hint(ui::HudDrawList& dl, const ui::HudCanvas& canvas) {
    const StoryShownHint* sh = session_ui_.presenter.shown_hint();
    if (!sh || !ui_.fonts) return;
    const uint8_t alpha = session_ui_.presenter.hint_alpha(now_s_);
    if (alpha == 0) return;
    const int32_t font = ui_.fonts->font("EmpireAtWar-Medium", 7.0f, canvas.font_height());
    if (font < 0) return;
    ui::HudTextStyle st;
    st.font = font;
    st.outline = true;
    st.align = ui::TextAlign::Center;
    st.color = {sh->hint.color.r, sh->hint.color.g, sh->hint.color.b, alpha};
    st.outline_color = {0, 0, 0, alpha};
    const float width = 520.0f;
    const ui::TextBlock tb = ui::measure_text_block(*ui_.fonts, canvas, sh->hint.text, width, st);
    const float cx = 0.0f, top = -0.5f * canvas.height + 190.0f + tb.height;
    ui::HudQuad plate;
    plate.min = {cx - 0.5f * width - 8.0f, top - tb.height - 6.0f};
    plate.max = {cx + 0.5f * width + 8.0f, top + 6.0f};
    plate.color = {0, 0, 0, static_cast<uint8_t>(alpha * 150u / 255u)};
    dl.add(kBackLayer, ui::HudList::Alpha, plate);
    ui::add_text_block(dl, kTextLayer, ui::HudList::Text, *ui_.fonts, canvas, sh->hint.text, {cx, top}, width, st);
}

// ---- pointers, flashes, highlights (t02) ----------------------------------------------------------------------------

namespace {
constexpr uint32_t kPointerLayer = 10;
constexpr ui::Rgba8 kArrowColor{255, 224, 40, 255}, kFlashColor{255, 255, 80, 255}, kHighlightColor{80, 255, 120, 255};

// A downward arrow whose tip is at `tip` (canvas units) bouncing with the clock: [port] a 2D stand-in for the 3D model
// i_tutorial_arrow.alo (legacy docs/re/STORY_PRESENTATION_REWARDS.md §3.2).
void draw_arrow(ui::HudDrawList& dl, ui::Vec2f tip, double now, float scale = 1.0f) {
    const float bob = 5.0f * static_cast<float>(std::sin(now * 6.0));
    const float x = tip.x, y = tip.y + 6.0f * scale + std::abs(bob);
    ui::HudQuad head;
    head.has_corners = true;
    head.corners = {ui::Vec2f{x - 11.0f * scale, y + 16.0f * scale}, ui::Vec2f{x + 11.0f * scale, y + 16.0f * scale}, ui::Vec2f{x, y},
                    ui::Vec2f{x, y}};
    head.color = kArrowColor;
    dl.add(kPointerLayer, ui::HudList::Alpha, head);
    ui::HudQuad stem;
    stem.min = {x - 4.0f * scale, y + 16.0f * scale};
    stem.max = {x + 4.0f * scale, y + 34.0f * scale};
    stem.color = kArrowColor;
    dl.add(kPointerLayer, ui::HudList::Alpha, stem);
}

// Four corner brackets around `center` pulsing with the clock: the stand-in for the Object_Highlight effect.
void draw_highlight(ui::HudDrawList& dl, ui::Vec2f center, float half, double now, ui::Rgba8 color) {
    const float pulse = 0.75f + 0.25f * static_cast<float>(std::sin(now * 5.0));
    const float h = half * pulse, t = 2.0f, l = std::max(6.0f, half * 0.45f);
    color.a = static_cast<uint8_t>(190.0f + 65.0f * pulse);
    auto bar = [&](float x0, float y0, float x1, float y1) {
        ui::HudQuad q;
        q.min = {std::min(x0, x1), std::min(y0, y1)};
        q.max = {std::max(x0, x1), std::max(y0, y1)};
        q.color = color;
        dl.add(kPointerLayer, ui::HudList::Alpha, q);
    };
    for (const float sx : {-1.0f, 1.0f})
        for (const float sy : {-1.0f, 1.0f}) {
            const float cx = center.x + sx * h, cy = center.y + sy * h;
            bar(cx, cy, cx - sx * l, cy + sy * t);
            bar(cx, cy, cx + sx * t, cy - sy * l);
        }
}
}  // namespace

// The screen position (canvas units) of a world point in the screen's world view, false off screen.
bool App::story_project(const ui::HudCanvas& canvas, float x, float y, float z, ui::Vec2f& out) const {
    const uint32_t w = targets_.width, h = targets_.height;
    if (w == 0 || h == 0) return false;
    ui::View v;
    if (screen() == Screen::Galactic && gview_.attached()) v = ui::make_view(gview_.camera_params(w, h), w, h);
    else if (screen() == Screen::Battle && bview_.active()) v = ui::make_view(bview_.camera_params(w, h), w, h);
    else return false;
    float sx = 0.0f, sy = 0.0f;
    if (!ui::project(v, {x, y, z}, sx, sy)) return false;
    if (sx < 0.0f || sy < 0.0f || sx >= static_cast<float>(w) || sy >= static_cast<float>(h)) return false;
    out = canvas.pixel_to_canvas(sx, sy);
    return true;
}

// First instance of an object type by name: the first planet of that planet type on the galactic screen, the first object
// in the snapshot on a battle (legacy docs/re/STORY_PRESENTATION_REWARDS.md §2.1, §3: "the first instance").
bool App::story_type_position(std::string_view type, ui::Vec3& out) const {
    const uint32_t t = data_.rules.find_type(type);
    if (t == galactic::kNoIndex) return false;
    if (screen() == Screen::Galactic) {
        if (const galactic::GalacticSim* g = galaxy()) {
            for (const galactic::PlanetState& p : g->planets())
                if (p.type == t) {
                    out = {p.position.x, p.position.y, p.position.z};
                    return true;
                }
            return false;
        }
        for (const render::GalacticPlanetSnap& p : gview_.frame().planets)
            if (p.type == t) {
                out = {p.position.x, p.position.y, p.position.z};
                return true;
            }
        return false;
    }
    if (screen() == Screen::Battle && bview_.active())
        for (const render::SnapshotObject& o : bview_.frame().objects)
            if (o.type == t) {
                out = {o.position.x, o.position.y, o.position.z};
                return true;
            }
    return false;
}

bool App::story_container_position(std::string_view type, ui::Vec3& out) const {
    const uint32_t t = data_.rules.find_type(type);
    const galactic::GalacticSim* g = screen() == Screen::Galactic ? galaxy() : nullptr;
    if (t == galactic::kNoIndex || !g) return false;
    for (const galactic::FleetState& f : g->fleets()) {
        if (!f.alive) continue;
        for (const objects::ObjectHandle h : f.contents)
            if (static_cast<uint32_t>(g->store().type(h)) == t) {
                out = {f.position.x, f.position.y, f.position.z};
                return true;
            }
    }
    for (const galactic::PlanetState& p : g->planets())
        for (const objects::ObjectHandle h : p.surface)
            if (static_cast<uint32_t>(g->store().type(h)) == t) {
                out = {p.position.x, p.position.y, p.position.z};
                return true;
            }
    return false;
}

bool App::story_object_position(int32_t object, ui::Vec3& out) const {
    if (screen() == Screen::Galactic) {
        const galactic::GalacticSim* g = galaxy();
        if (!g && dedicated_live()) {  // #2068: the published galaxy's planets
            if (const auto snap = gview_.latest_snapshot())
                for (const render::GalacticPlanetSnap& p : snap->planets)
                    if (p.id != objects::kNoObjectId && static_cast<int32_t>(p.id) == object) {
                        out = {p.position.x, p.position.y, p.position.z};
                        return true;
                    }
            return false;
        }
        if (!g) return false;
        const PlanetIndex row = planet_index(*g, static_cast<uint32_t>(object));
        if (row == kInvalidPlanet) return false;
        const Vec3 p = g->planets()[row].position;
        out = {p.x, p.y, p.z};
        return true;
    }
    if (screen() == Screen::Battle && bview_.active())
        for (const render::SnapshotObject& o : bview_.frame().objects)
            if (static_cast<int32_t>(o.id) == object) {
                out = {o.position.x, o.position.y, o.position.z};
                return true;
            }
    return false;
}

// The component flashes (§3.1) set the button's runtime flash; a component the presenter flashes is outlined as well, so a
// component without a flash texture still reads [port].
void App::story_component_flash(ui::HudDrawList& dl, const ui::HudCanvas& canvas) {
    (void)canvas;
    const bool gal = screen() == Screen::Galactic;
    if (!gal && screen() != Screen::Battle) return;
    ui::HudButtons& buttons = gal ? ui_.galactic_hud.buttons() : ui_.tactical_hud.buttons();
    const ui::HudLayout& layout = gal ? ui_.galactic_hud.layout() : ui_.tactical_hud.layout();
    std::set<int32_t> active;
    for (const StoryComponentFlash& f : session_ui_.presenter.flashes()) {
        if (now_s_ < f.start || now_s_ >= f.until) continue;  // this entry's window (DUAL_FLASH steps start later)
        const int32_t idx = ui_.components.find(f.component);
        if (idx < 0) continue;
        active.insert(idx);
        ui::ButtonRuntime& st = buttons.state(static_cast<uint32_t>(idx));
        st.flash = true;
        const ui::ComponentPlacement& pl = layout.placement(static_cast<uint32_t>(idx));
        if (!pl.placed || st.hidden) continue;
        const bool on = (static_cast<int64_t>(std::floor((now_s_ - f.start) / (kFlashSeconds * 0.5))) % 2) == 0;
        if (on)
            ui::frame_rect(dl, kPointerLayer, pl.center, {std::max(pl.size.x, 24.0f) + 6.0f, std::max(pl.size.y, 24.0f) + 6.0f},
                           ui::Rgba8{255, 255, 80, 40}, kFlashColor);
    }
    for (const int32_t idx : info_ui_.story_flashed)
        if (!active.contains(idx)) buttons.state(static_cast<uint32_t>(idx)).flash = false;
    info_ui_.story_flashed = std::move(active);
}

void App::build_story_pointers(ui::HudDrawList& dl, const ui::HudCanvas& canvas) {
    if (screen() != Screen::Galactic && screen() != Screen::Battle) return;
    story_component_flash(dl, canvas);
    const bool gal = screen() == Screen::Galactic;
    const ui::HudLayout& layout = gal ? ui_.galactic_hud.layout() : ui_.tactical_hud.layout();
    const ui::HudButtons& buttons = gal ? ui_.galactic_hud.buttons() : ui_.tactical_hud.buttons();
    // Arrow slots (§3.2): one arrow per slot at its target.
    for (const StoryArrow& a : session_ui_.presenter.arrows()) {
        if (!a.has_pointer) continue;
        ui::Vec2f at;
        bool ok = false;
        if (a.kind == StoryArrow::Kind::Component) {
            const int32_t idx = ui_.components.find(a.target);
            if (idx >= 0) {
                const ui::ComponentPlacement& pl = layout.placement(static_cast<uint32_t>(idx));
                const ui::ButtonRuntime* st = buttons.find_state(static_cast<uint32_t>(idx));
                if (pl.placed && !(st && st->hidden)) {
                    at = {pl.center.x, pl.center.y + 0.5f * std::max(pl.size.y, 24.0f)};
                    ok = true;
                }
            }
        } else if (a.kind == StoryArrow::Kind::Production || a.kind == StoryArrow::Kind::Ability) {
            // 3.6 / 3.7: the build pad / special button bound to the type; the arrow comes with a frame flash.
            int32_t idx = -1;
            if (a.kind == StoryArrow::Kind::Production && gal) {
                const uint32_t t = data_.rules.find_type(a.target);
                if (t != galactic::kNoIndex) idx = ui_.galactic_hud.build_component(static_cast<uint16_t>(t));
            } else if (a.kind == StoryArrow::Kind::Ability && !gal) {
                const uint8_t at_type = tactical::abilities::ability_type_from_name(a.target);
                if (at_type != 0) idx = ui_.tactical_hud.ability_component(at_type);
            }
            if (idx >= 0) {
                const ui::ComponentPlacement& pl = layout.placement(static_cast<uint32_t>(idx));
                if (pl.placed) {
                    const ui::Vec2f size{std::max(pl.size.x, 24.0f) + 6.0f, std::max(pl.size.y, 24.0f) + 6.0f};
                    if ((static_cast<int64_t>(std::floor(now_s_ / (kFlashSeconds * 0.5))) % 2) == 0)
                        ui::frame_rect(dl, kPointerLayer, pl.center, size, ui::Rgba8{255, 255, 80, 40}, kFlashColor);
                    at = {pl.center.x, pl.center.y + 0.5f * std::max(pl.size.y, 24.0f)};
                    ok = true;
                }
            }
        } else if (a.kind == StoryArrow::Kind::Fleet) {
            ui::Vec3 p;
            if (story_container_position(a.target, p) && story_project(canvas, p.x, p.y, p.z, at)) {
                at.y += 14.0f;
                ok = true;
            }
        } else if (a.kind == StoryArrow::Kind::Planet || a.kind == StoryArrow::Kind::MapObject) {
            ui::Vec3 p;
            if (story_type_position(a.target, p) && story_project(canvas, p.x, p.y, p.z, at)) {
                at.y += 14.0f;
                ok = true;
            }
        }
        if (ok) draw_arrow(dl, at, now_s_);
    }
    // Numeric 2D pointers (HIGHLIGHT_OBJECT P3, FLASH_TERRAIN): at an object type's first instance or a world position.
    for (const StoryPointer& pt : session_ui_.presenter.pointers()) {
        ui::Vec3 p{pt.x, pt.y, pt.z};
        ui::Vec2f at;
        if ((pt.terrain || story_type_position(pt.object_type, p)) && story_project(canvas, p.x, p.y, p.z, at)) draw_arrow(dl, at, now_s_, 0.8f);
    }
    // Object highlights: the reward's by type (first instance) and Lua Highlight / Highlight_Small by object id.
    for (const StoryHighlight& hl : session_ui_.presenter.highlights()) {
        ui::Vec3 p;
        ui::Vec2f at;
        const bool found = hl.object != 0 ? story_object_position(hl.object, p) : story_type_position(hl.type_name, p);
        if (found && story_project(canvas, p.x, p.y, p.z + hl.z_offset, at))
            draw_highlight(dl, at, hl.small ? 14.0f : 26.0f, now_s_, kHighlightColor);
    }
    for (const StoryObjectFlash& f : session_ui_.presenter.object_flashes()) {  // FLASH_OBJECT / FLASH_PLANET: the object's colour flash
        if (now_s_ >= f.until || now_s_ < f.start) continue;  // a held DUAL_FLASH step starts later
        ui::Vec3 p;
        ui::Vec2f at;
        if ((static_cast<int64_t>(std::floor((now_s_ - f.start) / 0.2)) % 2) == 0 && story_type_position(f.type_name, p) &&
            story_project(canvas, p.x, p.y, p.z, at))
            draw_highlight(dl, at, 22.0f, now_s_, kFlashColor);
    }
    // Planet highlights of the story (Add_Planet_Highlight): a bracket frame on the planet while listed.
#ifdef ALAMO_SIM_HAVE_STORY
    if (gal)
        if (const sim::StorySession* story = session_ && !demo_session() ? session_->host().story() : nullptr)
            for (size_t set = 0; set < story->plot_set_count(); ++set) {
                if (story->plot_set_player(set) != local_player()) continue;
                for (const lua::StoryHighlight& hl : story->model(set).highlights()) {
                    ui::Vec3 p;
                    ui::Vec2f at;
                    if (story_object_position(hl.object_id, p) && story_project(canvas, p.x, p.y, p.z, at))
                        draw_highlight(dl, at, 30.0f, now_s_, kHighlightColor);
                }
                // the galactic Add_Radar_Blip(planet) turns the planet's highlight on (an unnamed blip).
                for (const lua::StoryBlip& b : story->model(set).blips()) {
                    ui::Vec3 p;
                    ui::Vec2f at;
                    if (b.name.empty() && story_object_position(b.object_id, p) && story_project(canvas, p.x, p.y, p.z, at))
                        draw_highlight(dl, at, 30.0f, now_s_, kHighlightColor);
                }
            }
    if (gal && dedicated_live())  // #2068: the owner's list of the same highlights and blips
        for (const int32_t object : session_ui_.live_story.state.story_highlights) {
            ui::Vec3 p;
            ui::Vec2f at;
            if (story_object_position(object, p) && story_project(canvas, p.x, p.y, p.z, at))
                draw_highlight(dl, at, 30.0f, now_s_, kHighlightColor);
        }
#endif
}

// mcx4 t14 (MCX4_T14_RE_ANSWERS "GameConstants.Win_Lose_Message_Font", 0x365150): the banner text centred horizontally,
// its top at 0.4 of the screen height, in Win_Lose_Message_Font at Win_Lose_Message_Font_Size.
void App::build_win_banner(ui::HudDrawList& dl, const ui::HudCanvas& canvas) {
    if (screen() != Screen::Battle || session_ui_.battle.win_banner.empty() || !ui_.fonts) return;
    // ledger: consumes GameConstants.Win_Lose_Message_Font
    // ledger: consumes GameConstants.Win_Lose_Message_Font_Size
    const int32_t font = ui_.fonts->font(hud_consts_.win_lose_font, hud_consts_.win_lose_font_size, canvas.font_height());
    if (font < 0) return;
    ui::HudTextStyle st;
    st.font = font;
    st.outline = true;
    st.align = ui::TextAlign::Center;
    st.color = session_ui_.battle.win_banner_color;
    const float width = canvas.width;
    // MCX4_PRES_RE_ANSWERS_2 Q2 (0x365150): Y = 0.4 from top of screen is the banner's top edge, horizontally centred.
    const ui::Vec2f anchor = canvas.fraction_to_canvas(0.5f, 0.4f);
    ui::add_text_block(dl, kTextLayer, ui::HudList::Text, *ui_.fonts, canvas, session_ui_.battle.win_banner, anchor, width, st);
}

// mcx4 t14 (MCX4_PRES_RE_ANSWERS_2 Q1): the countdown column, outlined text in the Game_Play_UI_Countdown font with its
// top-left corner at the mode's screen fractions. Tactical (not during a cinematic shot): the retreat timer of whoever
// retreats (every player sees it), in the retreating faction's label and colour. Galactic: every planet's queue-head
// build with Build_Countdown_Timer (no owner filter), ground queue first, Spacing apart.
void App::build_countdown_column(ui::HudDrawList& dl, const ui::HudCanvas& canvas) {
    if (!ui_.fonts || (screen() != Screen::Battle && screen() != Screen::Galactic)) return;
    const galactic::GalacticSim* g = galaxy();
    const game::LiveStoryState* live = dedicated_live() ? &session_ui_.live_story.state : nullptr;  // #2068 the owner's
    if (!g && !live) return;
    const std::string_view fname = hud_consts_.countdown_font.empty() ? std::string_view("Arial") : std::string_view(hud_consts_.countdown_font);
    int32_t font = ui_.fonts->font(fname, hud_consts_.countdown_font_size, canvas.font_height());
    if (font < 0) font = ui_.fonts->font("Arial", hud_consts_.countdown_font_size, canvas.font_height());
    if (font < 0) return;
    ui::HudTextStyle st;
    st.font = font;
    st.outline = true;
    const auto line = [&](std::u32string text, const ui::Rgba8& col, float x, float y) {
        st.color = col;
        ui::add_text_block(dl, kTextLayer, ui::HudList::Text, *ui_.fonts, canvas, text, canvas.fraction_to_canvas(x, y),
                           canvas.width, st);
    };
    const auto ascii32 = [](const std::string& s) { return std::u32string(s.begin(), s.end()); };
    if (screen() == Screen::Battle && live) {
        if (cine().shot.active() || live->retreat_player < 0) return;
        ui::Rgba8 col{255, 255, 255, 255};
        ui::parse_rgba8(live->retreat_faction_rgba, col);
        line(txt(ascii_trim(live->retreat_faction_label), U"") + ascii32(game::retreat_countdown_number(live->retreat_seconds)), col,
             hud_consts_.tactical_countdown_x, hud_consts_.tactical_countdown_y);
        return;
    }
    if (screen() == Screen::Battle) {
        const auto b = sim::live_battle_view(battle());
        if (!b || cine().shot.active()) return;
        const int32_t rp = b->retreating_player();
        const float left = b->retreat_seconds_left();
        if (rp < 0 || left < 0.0f || static_cast<size_t>(rp) >= g->players().size()) return;
        const uint32_t fi = g->players()[static_cast<size_t>(rp)].faction;
        if (fi >= g->rules().factions.size()) return;
        const galactic::FactionRules& fr = g->rules().factions[fi];
        const bool land = !b->is_space();
        // ledger: consumes Faction.Land_Retreat_Countdown_Text_ID
        // ledger: consumes Faction.Space_Retreat_Countdown_Text_ID
        const std::string_view label = ascii_trim(fr.xml_text(land ? "Land_Retreat_Countdown_Text_ID" : "Space_Retreat_Countdown_Text_ID"));
        ui::Rgba8 col{255, 255, 255, 255};
        // ledger: consumes Faction.Land_Retreat_Countdown_Color_RGBA
        // ledger: consumes Faction.Space_Retreat_Countdown_Color_RGBA
        ui::parse_rgba8(fr.xml_text(land ? "Land_Retreat_Countdown_Color_RGBA" : "Space_Retreat_Countdown_Color_RGBA"), col);
        line(txt(label, U"") + ascii32(game::retreat_countdown_number(left)), col, hud_consts_.tactical_countdown_x,
             hud_consts_.tactical_countdown_y);
        return;
    }
    float y = hud_consts_.strategic_countdown_y;
    const auto timer = [&](objects::TypeIndex t, float rem) {
        // ledger: consumes GameObjectType.Build_Countdown_Text_ID
        const std::string_view label = ascii_trim(data_.types.get_string(t, "Build_Countdown_Text_ID"));
        ui::Rgba8 col{255, 255, 255, 255};
        ui::parse_rgba8(data_.types.get_string(t, "Build_Countdown_Text_RGBA"), col);  // ledger: consumes GameObjectType.Build_Countdown_Text_RGBA
        line(txt(label, U"") + ascii32(game::build_countdown_clock(rem)), col, hud_consts_.strategic_countdown_x, y);
        y += hud_consts_.strategic_countdown_spacing;
    };
    if (live) {
        for (const game::LiveStoryState::BuildTimer& bt : live->build_timers)
            if (bt.type >= 0 && static_cast<size_t>(bt.type) < data_.types.size()) timer(static_cast<objects::TypeIndex>(bt.type), bt.remaining);
        return;
    }
    for (const galactic::PlanetState& p : g->planets())
        for (const auto& q : p.queue) {
            if (q.empty()) continue;
            const galactic::BuildEntry& e = q.front();
            if (e.type >= data_.types.size()) continue;
            const auto t = static_cast<objects::TypeIndex>(e.type);
            if (!data_.types.get_bool(t, "Build_Countdown_Timer")) continue;  // ledger: consumes GameObjectType.Build_Countdown_Timer
            timer(t, galactic::econ::timer_remaining_seconds(e.start, e.duration, g->frame()));
        }
}

void App::build_story_overlay(ui::HudDrawList& dl, const ui::HudCanvas& canvas) {
    build_win_banner(dl, canvas);
    build_countdown_column(dl, canvas);
    if (!story_text_on_bars()) build_story_text(dl, canvas);  // #1105: else drawn over the letterbox bars (draw_letterbox)
    build_story_pointers(dl, canvas);
    build_story_hint(dl, canvas);
}

// FORCE_CLICK_GUI (§3.4): the presenter's queued component names become a click on the component, ahead of the HUD's own
// input handling (appended to the routed pointer events).
void App::story_forced_clicks() {
    if (screen() != Screen::Galactic && screen() != Screen::Battle) {
        (void)session_ui_.presenter.take_forced_clicks();
        return;
    }
    const bool gal = screen() == Screen::Galactic;
    const ui::HudLayout& layout = gal ? ui_.galactic_hud.layout() : ui_.tactical_hud.layout();
    for (const std::string& name : session_ui_.presenter.take_forced_clicks()) {
        const int32_t idx = ui_.components.find(name);
        if (idx < 0) continue;
        const ui::ComponentPlacement& pl = layout.placement(static_cast<uint32_t>(idx));
        const ui::Vec2f px = ui_.gui.canvas().canvas_to_pixel(pl.center.x, pl.center.y);
        controls_.routed.hud.push_back({ui::HudPointerEvent::Kind::Click, ui::Button::Left, idx, static_cast<int32_t>(px.x), static_cast<int32_t>(px.y), true});
    }
}

}  // namespace alamo_game_app
