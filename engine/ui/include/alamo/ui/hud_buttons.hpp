// P2 stage 2: command-bar button behaviour (legacy docs/re/UI.md §2.1 "textures (state)", "behaviour", "animation";
// §2.3 tooltips; §3.6 UI sounds).
//
// Per component the host / Lua sets a ButtonRuntime (hidden, disabled, selected, flash, blink, icon / text
// overrides, dial fills, tooltip state index). HudButtons tracks the pointer (InputRouter hover + HUD pointer
// events) and gives each component a visual state:
//   Disabled  > Pressed (left button held on it) > Selected (toggle / tab state) > MouseOver > Normal,
// draws it from the component's textures, fires the SFX hook (Mouse_Over_SFX on hover enter, Click_SFX /
// Right_Click_SFX on a click; P3 audio attaches a callback - nothing here plays sound) and reports clicks.
// Toggle components flip `selected` on a left click; a Tab of a Group of two or more tabs is selected by it and the
// group's other tabs cleared.
//
// [port] drawing rules (the original's per-state composition is not in the docs):
//   * layers bottom -> top (submission order in the PrimAlpha list; an additive lower effect goes to the PrimAdditive
//     list, drawn after the layer's alpha list - hud_draw.hpp): lower effect (Lower_Effect_Texture_Name) ->
//     Blank_Texture_Name[alt] -> icon (override, else Icon_Texture_Name, else Icon_Alternate_Texture_Name[alt]) ->
//     state texture -> flash -> build dial -> overlay -> text;
//   * a state texture (Mouse_Over_ / Selected_ / Disabled_Texture_Name) with the icon's atlas size REPLACES the
//     icon (full-art variants such as i_button_command_bar_options_over); otherwise it is drawn over it as a frame
//     (i_button_heros_over on b_retreat); a frame with no atlas alpha (i_button_unit_frame_select*) goes to the additive
//     list and never replaces an icon override; Disabled_Darken / Disable_Darken greys the icon (128) when disabled;
//     a button with ButtonRuntime::disabled_keeps_icon draws no Disabled_Texture at all (the galactic build pads, #1097);
//   * Flash_Texture_Name alternates on / off every 0.25 s while flashing;
//   * blink: Blink_Rate = seconds per on / off half period, for Blink_Duration seconds (65536 = forever); with
//     Blink_Fade the alpha follows a cosine instead of on / off;
//   * a selected Swap_Texture button with no Selected_Texture_Name draws no icon (the build tabs, #1136);
//   * component offsets are canvas units: the art offsets (Icon_Offset, Mouse_Over_Offset, Disabled_Offset,
//     Build_Dial_Offset, Overlay_Offset, ...) +Y up in the bone frame (#1136).
//     Text_Offset and Text_Offset2 use +Y down except for the reinforcement pad's primary caption (#1603).
// Tooltips (TooltipState): after GameConstants Tooltip_Delay (330 ms) of hover on a component with Tooltip_Text,
// the text of key Tooltip_Text[tooltip index] is shown on layer 10 (tooltip_back frame, tooltip_left_text font),
// wrapped at Max_Text_Width (or 200 units), [port] above-right of the cursor and kept inside the canvas.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/ui/hud_components.hpp"
#include "alamo/ui/hud_draw.hpp"
#include "alamo/ui/hud_font.hpp"
#include "alamo/ui/hud_input.hpp"

namespace alamo::ui {

class FontCache;

// UI SFX hook point (legacy docs/re/UI.md §3.6): `event` is the SFXEventsGUI.xml name (Mouse_Over_SFX, Click_SFX, ...).
using HudSfxHook = std::function<void(std::string_view event, int32_t component)>;

struct ButtonRuntime {
    bool hidden = false, disabled = false, selected = false;
    bool flash = false;
    double blink_start = -1.0;     // < 0: not blinking (Lua Blink / host): started at this time
    int32_t alt = -1;              // alternate texture index (-1: the HUD's faction index)
    int32_t tooltip_index = 0;     // Tooltip_Text entry (< 0: no tooltip)
    std::string tooltip_key;       // replaces the Tooltip_Text entry (ability / unit text); "" = data
    std::u32string tooltip_text;   // [port] literal tooltip text (a player-given fleet / ship name), shown after the key text
    std::string icon_override;     // replaces the icon texture ("" = data)
    std::u32string text;           // drawn with the component's font ("" = none)
    std::u32string text2;          // second text (Text_Offset2)
    float build_fill = -1.0f;      // Build_Texture_Name dial 0..100 (< 0: none)
    float build_fill2 = -1.0f;     // second dial (Build_Dial2_Offset)
    bool overlay = false, overlay2 = false, lower_effect = false, upper_effect = false;
    Rgba8 tint{255, 255, 255, 255};
    // #478 skirmish_upgrade: a Show_In_Sidebar_Tray = False slot draws no Blank_Texture_Name frame; the icon is drawn at
    // Scale x icon_scale (the component's Size.y, 0.8: vf +0x40 [M]).
    bool no_blank = false;
    bool unit_frame = false;  // the rollover highlights a pad, even when the frame and portrait have the same size
    // The icon is icon_override only, never the data's Icon / Icon_Alternate_Texture_Name (the planet-map pads: their
    // alternates are the drag-pulse frames, set only while animating; retail sets their icon explicitly, vf +0xa0).
    bool no_data_icon = false;
    // #1097: while disabled, no Disabled_Texture_Name is drawn and the icon stays, coloured by `tint`. The galactic build
    // pads: 0x309af0 [H] sets the type's picture (vf +0xa0) and, on a blocked pad, only greys the button (vf +0x10,
    // 128 128 128); b_Create_NN's dark pad is the icon's size, so the rule above would draw it in the picture's place
    // (retail's capture shows the picture, [M] on the dark pad).
    bool disabled_keeps_icon = false;
    float icon_scale = 1.0f;
    // [port] multiplies the component's Scale for every texture of the button (blank, icon, states); the galactic fleet
    // header uses it to fit its big fleet icon on the organiser tab (#75 t06).
    float draw_scale = 1.0f;
    // [port] the text's width factor (HudTextStyle::width_scale): the galactic resource row narrows a line that would run
    // into the next item (#75 t04, galactic_resource_row_fit).
    float text_width_scale = 1.0f;
    // P4 Lua GUI control (gui_script.hpp): GUI_Text_Color override, GUI_Component_Play_Anim state (anim_start >= 0: the
    // Can_Animate frame animation plays, anim_frame / HudButtons::draw).
    bool text_color_set = false;
    Rgba8 text_color{255, 255, 255, 255};
    std::string anim;
    bool anim_loop = false;
    double anim_start = -1.0;
    // Lua GUI_Component_Visibility / _Enable as a MOD override (HUD_GAPS §5.2: vanilla ships no GUI Lua): -1 = no script
    // call, 0 / 1 = the last script value. Components whose state the engine recomputes every frame (the tactical order
    // buttons) apply these over the engine state; other components just keep the hidden / disabled the script wrote.
    int8_t script_visible = -1, script_enabled = -1;
    // #767 Scale_Duration (0x350df0 "activate scale up" [H]): while >= 0, the time the pad's scale-up started. The pad then
    // draws at Scale x elapsed / Scale_Duration, growing from nothing to its Scale (0x34ff70), and at Scale once that is
    // over. The owner resets it to -1 when it is done (GalacticHud: on the next pad build after a second).
    double scale_up_start = -1.0;
};

enum class ButtonVisual : uint8_t { Normal, MouseOver, Pressed, Selected, Disabled };

struct ButtonClick {
    int32_t component = -1;
    Button button = Button::Left;
    bool shift = false, ctrl = false;
    int32_t x = 0, y = 0;  // pixel
};

class HudButtons {
public:
    void bind(const ComponentTable& table) { table_ = &table; }
    // Both fast-forward buttons display the effective speed, even when it changes without a click.
    void set_fast_forward(bool fast) { fast_forward_ = fast; }
    // #698 Associated_Text (component type +0x3c0): retail's component creation (0x349a20 [H]) looks a non-empty key up in
    // the text table and makes it the component's text. Gives every bound component with one that text (localised by
    // `text`; the key itself without a table or an entry, as the HUDs' other keyed texts). HUD code may replace it later.
    void apply_associated_text(const TextDatabase* text);
    // A new game: the Lua GUI_Component_Visibility / _Enable overrides end (each component's Hidden / Disabled again) and
    // its flash / blink stop. Retail builds the HUD anew per game; Thrawn's Revenge shows its GC menu backdrop (Dialog_Scene
    // s_shield_24) right before LOAD_CAMPAIGN, and the loaded campaign starts without it.
    void reset_script_state();
    // Runtime state of a component; created on first use with hidden / disabled = the component's Hidden /
    // Disabled data (components without a runtime entry also use those).
    ButtonRuntime& state(uint32_t component);
    const ButtonRuntime* find_state(uint32_t component) const;
    void set_sfx_hook(HudSfxHook hook) { sfx_ = std::move(hook); }
    void play_sfx(std::string_view event, int32_t component) const {  // a HUD's own sound (GUI_Cancel_SFX)
        if (sfx_) sfx_(event, component);
    }
    // Can_Animate frame animation (anim_frame): start (restarts when already playing) / stop.
    void play_anim(uint32_t component, double now, bool loop = false, std::string name = "play");
    void stop_anim(uint32_t component);

    // One frame of pointer input: `hover` = RoutedInput::hover_component, `events` = RoutedInput::hud.
    // Hidden / disabled components never click (a disabled click is swallowed). Clicks are appended to `clicks`.
    void update(int32_t hover, std::span<const HudPointerEvent> events, bool shift, bool ctrl, double now,
                std::vector<ButtonClick>& clicks);
    ButtonVisual visual(uint32_t component) const;
    int32_t hover() const { return hover_; }
    double hover_since() const { return hover_since_; }
    int32_t pressed() const { return pressed_; }

    // Draws `component` centred at `center` (canvas) on its Base_Layer (+ layer_bias). `size` = its rectangle
    // (from the shell placeholder; {0,0} = the blank / icon atlas size). Returns the drawn rectangle size.
    // t47: fit a single line about its bone, leaving adjacent bar rows free.
    static TextBlock fitted_line(HudDrawList& dl, uint32_t layer, FontCache& fonts, const HudCanvas& canvas,
                                 std::u32string_view text, Vec2f center, float max_width, HudTextStyle style);
    enum class Caption { Normal, Separate, OffsetYUp };
    Vec2f draw(HudDrawList& dl, const TextureAtlas& atlas, FontCache* fonts, const HudCanvas& canvas, uint32_t component,
               Vec2f center, Vec2f size, int32_t faction_alt, double now, int32_t layer_bias = 0,
               Caption caption = Caption::Normal) const;
    // #767 Cross_Fade (0x352d80 / 0x350360 [H]): the cross-fade length when a Cross_Fade component's icon changes.
    static constexpr double kCrossFadeSeconds = 0.1;

private:
    const ComponentTable* table_ = nullptr;
    void select_tab(uint32_t component);         // a Tab's click: it selected, its Group's other tabs cleared
    std::map<uint32_t, ButtonRuntime> runtime_;  // ordered: deterministic
    // #767 Cross_Fade: per component, the icon last drawn, the one it changed from and when (start < 0: no fade). Kept by
    // draw(), which is where the port sees a texture change (retail: the texture set 0x352d80).
    struct IconFade {
        std::string last, from;
        double start = -1.0;
    };
    mutable std::map<uint32_t, IconFade> fades_;
    HudSfxHook sfx_;
    bool fast_forward_ = false;
    int32_t hover_ = -1, pressed_ = -1;
    double hover_since_ = 0.0;
};

// Blink alpha factor 0..1 for a component's Blink_* fields started at `start` (legacy docs/re/UI.md §2.1 animation, [port]).
float blink_alpha(const CommandBarComponent& c, double start, double now);
// L1/S4 wave 1 / #1524: collect CommandBarComponents names for STORY_CLICK_GUI from this frame's HUD pointer events.
// Only non-forced left clicks on non-disabled components emit STORY_CLICK_GUI (FORCE_CLICK_GUI sets forced = true so
// it updates HUD state without feeding back into STORY_CLICK_GUI).
void collect_story_gui_clicks(std::span<const HudPointerEvent> events, const ComponentTable& table,
                              const HudButtons& buttons, std::vector<std::string_view>& out);
// A TextButton's text style: its font, Text_Color (else white), outline, emboss and justification (HudButtons::draw;
// #763 the dragged pad's text).
HudTextStyle button_text_style(const CommandBarComponent& c, FontCache& fonts, const HudCanvas& canvas);

// Can_Animate frame animation (legacy docs/re/UI.md §2.1 "animation"; [port] rules): the frames are the component's
// Icon_Alternate_Texture_Name list played at Anim_FPS (<= 0: 10) from `start`; Animate_Back plays forward then back
// (ping-pong, the end frames once per turn); Loop_Anim (or the runtime's anim_loop, e.g. Lua Play_Anim) repeats, else
// the animation ends after one pass and the button shows its normal icon again. Returns the frame index, or -1 when
// not playing / finished. HudButtons::draw draws the frame in place of the icon, or over it (later in the Alpha list) when
// Animate_Upper_Effect is set (the autofire outline of special_button_NN). ButtonRuntime::anim_start >= 0 = playing;
// HudButtons::play_anim / stop_anim (and Lua GUI_Component_Play_Anim / Stop_Anim) start / stop it.
int32_t anim_frame(const CommandBarComponent& c, double start, double now, size_t frames, bool loop);

struct TooltipConfig {
    double delay = 0.330;              // GameConstants Tooltip_Delay (ms / 1000)
    double encyclopedia_delay = 0.750; // Encyclopedia_Delay
    double long_encyclopedia_delay = 4.0;  // Long_Encyclopedia_Delay: the encyclopedia delay with delay_tooltips
    float default_wrap_units = 200.0f;
    // HUD_GAPS §2.2: the gameplay option IDC_DELAY_TOOLTIPS ("delay tooltips", player profile) - host feed.
    bool delay_tooltips = false;
    float encyclopedia_fade_rate = 4.0f;       // Encyclopedia_Fade_Rate: alpha per second, in and out
    double encyclopedia_min_display = 1.0;     // Encyclopedia_Min_Display_Time (s): shown at least this long
    // mcx4 t14 (HUD_GAPS §2.2): the pop-up layout, canvas units from the panel's top-left corner: GameConstants
    // Encyclopedia_Population_Offset / _Name_Offset / _Cost_Offset (x of the band's columns), _Icon_X_Offset /
    // _Icon_Y_Offset (the icon, +y up) and _Class_Y_Offset (the class line below the band). FoC 11 / 68 / 258 / 39 / -12 / 5.
    float enc_population_x = 11.0f, enc_name_x = 68.0f, enc_cost_x = 258.0f, enc_icon_x = 39.0f, enc_icon_y = -12.0f,
          enc_class_y = 5.0f;
    // #727 (0x9db00 -> pop-up placement 0x308890 [H]): GameConstants Droid_Encyclopedia_Offset (FoC 24 -179), added to
    // the pop-up's anchor while the Droid Log or a tech tree dialog is open [M: bone space, +y up, like the anchor].
    Vec2f droid_encyclopedia_offset{24.0f, -179.0f};
    double encyclopedia_wait() const { return delay_tooltips ? long_encyclopedia_delay : encyclopedia_delay; }
};
// GameConstants Tooltip_Delay / Encyclopedia_Delay / Long_Encyclopedia_Delay (ms), Encyclopedia_Fade_Rate (/s) and
// Encyclopedia_Min_Display_Time (s) from a parsed GameConstants root.
TooltipConfig tooltip_config_from(const data::XmlNode& game_constants_root);

// #727 the space reinforcement grid (fog palette 3, SpaceReinforceFOWSampler) of the space FOW update 0x4d8de0 [H]:
// - SpaceReinforceFeedbackOnlyWhileDragging off (FoC): shown while the reinforcement list i_main_reinforce (component
//   0x218) is shown (0x2f9c30: it exists and 0x34ce60 says it is not hidden);
// - on: shown while a reinforcement is being placed (space mode +0x2cc, set by 0x33d50 and cleared by 0x343e0 [H]; the
//   port's pick of a drop point [M]).
inline bool space_reinforce_overlay_shown(bool only_while_dragging, bool reinforce_list_open, bool placing) {
    return only_while_dragging ? placing : reinforce_list_open;
}

// HUD values the host copies into the frames (GameConstants; defaults = FoC's values).
struct HudConstants {
    float health_bar_spacing = 2.0f;               // Health_Bar_Spacing (pixels between stacked bars, legacy docs/re/UI.md §1.2)
    float team_healthbar_offset = 20.0f;           // Team_Healthbar_Offset (#1057, 0x2e7fd0 [H]; FoC 20)
    bool radar_colorize_selected = true;           // Radar_Colorize_Selected_Units (legacy docs/re/UI.md §1.7)
    Rgba8 radar_selected_color{209, 255, 209, 255};  // Radar_Selected_Units_Color
    Rgba8 battle_pending_color{255, 32, 32, 240};  // Battle_Pending_Message_Color (GALACTIC_DIALOGS §1.3)
    // mcx4 t14 (P4_SIM_SYSTEMS §2.7.2): the Droid Log's "Day N" and separator rows.
    Rgba8 droid_date_color{255, 0, 0, 255};         // Droid_Date_Color
    Rgba8 droid_separator_color{128, 128, 128, 255};  // Droid_Seperator_Color (retail spelling)
    // mcx4 t14 / t15 (MCX4_T14_RE_ANSWERS "GameConstants.Win_Lose_Message_Font", banner 0x365150): the tactical win / lose
    // banner's font (the last occurrence of each tag wins: FoC lists the size twice, 36 then 24) and colours.
    std::string win_lose_font = "EmpireAtWar-Bold";   // Win_Lose_Message_Font
    float win_lose_font_size = 24.0f;                 // Win_Lose_Message_Font_Size
    Rgba8 win_message_color{223, 243, 255, 255};      // Win_Message_Color
    Rgba8 lose_message_color{255, 244, 223, 255};     // Lose_Message_Color
    int32_t cb_flash_count = 4;                       // CB_Flash_Count (b_reinforcement flashes on a pool add)
    // #698 (GC +0x121f0 / +0x121f4, defaults 0x18 / 0x1a at 0x2cb1d1 [H]): the build buttons the command bar fills. The
    // galactic build pads are component ids 10 .. 9 + Strategic count (0x2f5a50 case 2, the bar fill), the tactical ones
    // 0x109 .. 0x108 + Tactical count (0x31be00's button id, 0x2f4e20). [M] b_Create_k is component id 10 + k (the name
    // table order); the port's tactical buy buttons are the Build_00..05 bone grid, so the tactical count caps those.
    int32_t strategic_build_buttons = 26;             // Strategic_Command_Bar_Buildable_Row_Count
    int32_t tactical_build_buttons = 24;              // Tactical_Command_Bar_Buildable_Row_Count
    // #727 SpaceReinforceFeedbackOnlyWhileDragging (GC +0x11d4, FoC false; space_reinforce_overlay_shown).
    bool space_reinforce_feedback_only_while_dragging = false;
    // #727 the galactic build-queue pad tints (docs/re/GALACTIC_BUILD_QUEUE.md "The queue tints", 0x3e6220 [H]): the space
    // queue's pads take the left tint, the ground queue's the right one. [port] (tier 1: docs/SIMULATION.md "Parity
    // tiers") FoC's values as the defaults, the exe's own not traced: harmless, as base GameConstants.xml sets both tags.
    Rgba8 left_queue_tint{128, 128, 255, 215};        // Left_Queue_Tint
    Rgba8 right_queue_tint{255, 128, 128, 215};       // Right_Queue_Tint
    // #731 the land reinforcement drop preview (0x345c0 [H]: the preview blob's colour, +0xb8, is GC +0x116e8 when the drop
    // point is valid, else +0x116f8; space tints its preview models, x 1.5, which the port does not draw). [port] FoC's
    // values as the defaults, the exe's own not traced.
    Rgba8 reinforcement_overlay_good{0, 128, 0, 128};  // ReinforcementOverlayGoodColor
    Rgba8 reinforcement_overlay_bad{128, 0, 0, 128};   // ReinforcementOverlayBadColor
    // #1281 the land setup-phase drag (0x3bd840 / 0x3bded0 [H], GC +0x114c): a unit dragged to an invalid spot carries a
    // steady Color_Flash light record in this colour. [port] FoC's value as the default; the light takes it / 255 [M].
    Rgba8 setup_invalid_drag_color{200, 0, 0, 0};      // SetupPhaseInvalidDragColor
    // #731 the ground colour tints (ground_tint.hpp, 0x5ee820 [H]; GC +0x115c / +0x117c / +0x118c / +0x119c / +0x11ac).
    // [port] FoC's values as the defaults, the exe's own not traced; the light effect takes them / 255 [M].
    Rgba8 good_ground_tint{0, 255, 0, 255};      // Good_Ground_Color_Tint
    Rgba8 high_ground_tint{0, 0, 255, 255};      // High_Ground_Color_Tint
    Rgba8 slow_ground_tint{255, 255, 0, 255};    // Slow_Ground_Color_Tint
    Rgba8 lava_ground_tint{255, 0, 0, 255};      // Lava_Ground_Color_Tint
    Rgba8 infantry_ground_tint{0, 255, 255, 255};  // Infantry_Ground_Color_Tint
    int32_t icons_per_column = 13;                    // Icons_Per_Column (#478: the skirmish_upgrade sidebar's rows)
    // #296 lt_weather_icon thresholds (MCX4_PRES_RE_ANSWERS_3 Q5, GC +0x13bc / +0x13c0 [H]; FoC 0.4 / 0.5)
    float min_accuracy_for_icon = 0.4f;               // Min_Accuracy_For_Icon
    float min_sight_range_for_icon = 0.5f;            // Min_Sight_Range_For_Icon
    // #727 the land waypoint line (MCX4_T14_RE_ANSWERS "GameConstants.WaypointFlagModelName", draw 0x3e240 / 0x3e9e0 [H];
    // GC +0x13e4 / +0x13e8 / +0x13ec, FoC 5 / 5 / 1): dash and gap in world units, the scroll per frame.
    float waypoint_dash_length = 5.0f;                // WaypointLineLandDashLength
    // #734 WaypointLineTextureName (the segment draw 0x3e9e0 [H]): the waypoint line's texture (FoC w_generic_white.tga).
    std::string waypoint_texture = "w_generic_white.tga";
    float waypoint_gap_length = 5.0f;                 // WaypointLineLandGapLength
    float waypoint_dash_velocity = 1.0f;              // WaypointLineLandDashVelocity
    // #734 the tactical drag box (0x030fc0 / 0x039420 -> 0x02ee40 [H]): Use_Neutral_UI_Color picks Neutral_UI_Color, else the
    // local faction's colour (0x33e340); drag_box_colors makes the outline and fill from it.
    bool use_neutral_ui_color = true;                 // Use_Neutral_UI_Color (FoC True)
    Rgba8 neutral_ui_color{150, 150, 150, 255};       // Neutral_UI_Color (FoC 150,150,150,255)
    // #734 CB_Movie_Color (0x2fc7a0 [H]): the command-bar advisor movie quad's colour (FoC 255 255 255 220).
    Vec2f cb_movie_offset{0.0f, 200.0f};
    Rgba8 cb_movie_color{255, 255, 255, 220};
    DefaultFonts fonts;                               // the GameConstants default fonts (FontCache::set_defaults)
    float text_reveal_rate = 120.0f;                  // Text_Reveal_Rate (story text typewriter, chars / s)
    // mcx4 t14 (MCX4_PRES_RE_ANSWERS_3 Q2): Num_Structures_For_Medium_Planet_Name / _Large_ (planet_label_class)
    int32_t medium_planet_structures = 3, large_planet_structures = 5;
    // mcx4 t14 (MCX4_PRES_RE_ANSWERS_2 Q1): the countdown timer column. One font for every timer (empty name: Arial; FoC
    // writes Countdowns_Font_Name / _Size, tags the exe does not know, so the defaults stay); the top-left corner of the
    // column as screen fractions (tactical: the retreat timer; strategic: the build timers, Spacing apart).
    std::string countdown_font;                       // Game_Play_UI_Countdown_Font_Name
    float countdown_font_size = 12.0f;                // Game_Play_UI_Countdown_Font_Size
    float tactical_countdown_x = 0.005f, tactical_countdown_y = 0.10f;    // GUI_Tactical_Countdown_Timers_Screen_X / _Y
    float strategic_countdown_x = 0.005f, strategic_countdown_y = 0.02f;  // GUI_Strategic_Countdown_Timers_Screen_X / _Y
    float strategic_countdown_spacing = 0.05f;        // GUI_Strategic_Countdown_Timers_Screen_Spacing
};
HudConstants hud_constants_from(const data::XmlNode& game_constants_root);

struct AdvisorMovieFrame {
    int32_t page = -1;
    bool alpha = true;
    Vec2f commandbar_offset{};  // #725 Movies.xml Commandbar_Offset
};

bool draw_advisor_movie(HudDrawList& dl, const ComponentTable& table, const HudLayout& layout, int32_t component,
                        const AdvisorMovieFrame& movie, const HudConstants& constants);
// "r g b [a]" / "r, g, b[, a]" bytes (alpha 255 when absent); false (out unchanged) with fewer than three numbers.
bool parse_rgba8(std::string_view text, Rgba8& out);

class TooltipState {
public:
    // Shows a tooltip when `buttons` has hovered a component with Tooltip_Text for `delay`.
    void update(const HudButtons& buttons, const ComponentTable& table, const TooltipConfig& cfg, double now);
    bool active() const { return component_ >= 0; }
    int32_t component() const { return component_; }
    // No tooltip this frame (a HUD modal is up). The hover time is the buttons', so the delay does not restart.
    void clear() { component_ = -1; }
    // Text key for the hovered component (Tooltip_Text[tooltip index], clamped), "" when none.
    std::string key(const HudButtons& buttons, const ComponentTable& table) const;
    // Draws the tooltip near the cursor pixel. Returns false when nothing was drawn.
    bool draw(HudDrawList& dl, const TextureAtlas& atlas, FontCache& fonts, const HudCanvas& canvas,
              const ComponentTable& table, const HudButtons& buttons, const TextDatabase* text, Vec2f cursor_px,
              int32_t faction_alt, const TooltipConfig& cfg) const;
    // The same tooltip box for a given text (e.g. a hero type's name on the hero bar). Returns false for "".
    static bool draw_text(HudDrawList& dl, const TextureAtlas& atlas, FontCache& fonts, const HudCanvas& canvas,
                          const ComponentTable& table, const std::u32string& body, Vec2f cursor_px, int32_t faction_alt,
                          const TooltipConfig& cfg);

private:
    int32_t component_ = -1;
};

// Back + faction frame of a tooltip / encyclopedia box whose inner rectangle is `center`, `size`. `back` = tooltip_back /
// encyclopedia_back: Blank_Texture_Name at `back_color`, Icon_Alternate_Texture_Name[faction_alt] the frame.
// [inferred, base-game captures C3_*tooltip*] the frame textures are filled light-blue rectangles (empire: soft rim,
// rebel: flat, translucent), so the frame goes UNDER the back and kTooltipFrameMargin larger on every side: only a rim
// shows. Additive frames use a soft underlay and narrow outline. Missing back art falls back to a flat dark box.
inline constexpr float kTooltipFrameMargin = 6.0f;  // canvas units (the captures' 8 px rim at 1080p)
void add_tooltip_box(HudDrawList& dl, uint32_t layer, const TextureAtlas& atlas, const CommandBarComponent* back,
                     int32_t faction_alt, Vec2f center, Vec2f size, Rgba8 back_color);

// GUIDialogs.xml <Tooltips>: dialog control id (IDC_*) -> MasterTextFile key (<TextID>).
std::map<std::string, std::string> parse_dialog_tooltips(const data::XmlNode& gui_dialogs_root);

}  // namespace alamo::ui
