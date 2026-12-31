// P4 HUD panels (legacy docs/re/UI.md Â§2.2 shells, Â§2.3 tooltips / encyclopedia, CommandBarComponents.xml): the encyclopedia
// pop-up, the hero roster and the FoC black-market / sabotage / corruption shells. Same host API as the galactic HUD:
// plain data in (a frame struct), a HudDrawList + hit boxes out, clicks -> HudAction out. Nothing
// here reads or writes sim state.
//
// Data (CommandBarComponents.xml):
//   encyclopedia     encyclopedia_back (e_background.tga, faction frame list, Base_Layer 9 = the panel's layer, Color
//                    alpha 128, Size 262 x 14 = width x row height, Offset 5 2 = padding), encyclopedia_header_text (Arial
//                    Bold 7), encyclopedia_text (Arial 7, rows + description), encyclopedia_right_text / _cost_text (right
//                    justified), encyclopedia_center_text, encyclopedia_icon (Size x = unit icon scale 0.75);
//                    zoomed_back / zoomed_* = the same panel on layer 4 at Default_Offset (-132, 30) [port: "zoomed"
//                    variant]; GameConstants Encyclopedia_Delay 750 ms / Long_Encyclopedia_Delay 4000 ms (TooltipConfig)
//   hero roster      good_hero_frame (i_main_hero_frame_rebel.alo) / evil_hero_frame (i_main_hero_frame_empire.alo),
//                    hero_slot_{good,evil}00..10 (ring Blank_Texture, Build_Texture dial), hero_hb_{good,evil}00..10 bars
//   black market     market_frame (i_black_market.alo, Dialog_Scene): market_00..04 item buttons, market_tech_level00..04,
//                    market_title00..13 texts, market_close, i_blackmarket_encycl
//   sabotage         bm_frame (i_sabotage.alo): bm_RR0C target buttons (rows 00..04 x columns 0..1), bm_title_R0C prices,
//                    bm_title_402..4011 names, bm_title / bm_title01 header, bm_tech_level, bm_close, bm_text_steal
//   corruption       corruption_shell (i_corrupt_choice.alo): choices a / b / c - corrupt_button_icon_x, corrupt_title_x,
//                    corrupt_cost_x, corrupt_text00x..04x, corrupt_icon_00x..07x (requirements); corrupt_planet_title00/01,
//                    corrupt_planet_defiler_00/01, corrupt_close, i_corrupt_encycl
// Clicks: hero slot -> HudAction::HeroSelect{unit}; black-market item -> HudAction::BlackMarketBuy{unit = item id, ids =
// {planet}, value = row} (the host answers with the SpecialAbility kind-4 purchase command, legacy docs/re/P4_SIM_SYSTEMS.md
// §1.4); sabotage target -> HudAction::SabotageTarget{unit = target, ids = {planet}}; corruption choice ->
// HudAction::CorruptionChoice{unit = planet, value = corruption type}; *_close -> HudAction::PanelClose{name = shell}.
// Right click on a panel = PanelClose [port].
//
// Host wiring: load the shells with ShellSet (names below) and apply() them to each panel's layout(); keep
// ShellSet::set_visible(shell, panel.open()) so ShellDrawer draws the open ones; route with hit_test() before the
// galactic / tactical HUD's (RouteHooks::hud_hit) and hand the RoutedInput to the panel that owns() the hovered or
// pressed component. Without shell bones the components sit at [port] fallback positions.
// Black market texts (#318, open 0x1403c6680 / item fill 0x1403e5aa0 [H]): market_title00 = TEXT_BLACK_MARKET_TITLE, 01 =
// the planet's name [M], 02 = TEXT_TECH, 03 = TEXT_BLACK_MARKET_SLOTS; item k's name / price on market_title(4 + 2k) /
// (5 + 2k), the price as "$ %d", or TEXT_BLACK_MARKET_PURCHASED in red (ff,10,10) once bought; an unaffordable item's
// name and price are c0c0c0. Sabotage texts (#318, open 0x1403c82f0 / target fill 0x1403e6ff0 [H]): bm_title empty,
// bm_title01 = TEXT_SABOTAGE_BUILDING, bm_text_steal = TEXT_SABOTAGE_DESCRIPTION ([port] one slot: retail word-wraps it
// into cloned lines), target k's "$ %d" price on bm_title_R0C and name on bm_title_40(k + 2); an unaffordable target's
// price and name are c0c0c0, and a price above the base cost is red (f0,0,0). Corruption texts (#318, open 0x1403c6eb0
// [H], choice mode): corrupt_planet_title00 = TEXT_CORRUPTION_TITLE, 01 = the planet's name [M], the defiler lines
// cleared; choice x's description on corrupt_text00x..03x, TEXT_CORRUPTION_REQUIREMENT on corrupt_text04x and its cost
// "$ %d" on corrupt_cost_x. [port] the info mode (TEXT_PLANETARY_CORRUPTION_INFO, TEXT_CORRUPTION_REQUIRED) is not built.
// hero frame good = the local player's bar, evil = the enemy bar (FIXPASS_GALACTIC §2.1); the encyclopedia
// (HUD_GAPS §2.2) appears Encyclopedia_Delay (Long_Encyclopedia_Delay with IDC_DELAY_TOOLTIPS) after the hovered subject
// last changed, fades in / out at Encyclopedia_Fade_Rate, stays at least Encyclopedia_Min_Display_Time, and sits on the
// active command-bar shell's hint bone (not the cursor), kept inside the canvas.
#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/ui/hud_buttons.hpp"
#include "alamo/ui/hud_canvas.hpp"
#include "alamo/ui/hud_components.hpp"
#include "alamo/ui/hud_draw.hpp"
#include "alamo/ui/hud_input.hpp"
#include "alamo/ui/tactical_hud.hpp"

namespace alamo::ui {

class FontCache;

// ---- Encyclopedia ---------------------------------------------------------------------------------------------
struct EncyclopediaRow {
    std::u32string left{}, right{};  // label / value (encyclopedia_text / encyclopedia_right_text)
    std::u32string center{};     // a centred row instead (encyclopedia_center_text) when not empty
    std::string id{};            // #308: "" or the row's id, for the app's filters (never shown)
    Rgba8 color{};               // #724: the row's text colour (alpha 0 = the component's)
};
// t40 (HUD_GAPS §2.2, captures C3_*tooltip*): a unit shows name, class + ability icons, description, then the Strong / Weak
// icon rows; `rows` are for what is not a unit (a planet's income) [port].
struct EncyclopediaEntry {
    std::u32string header;       // unit / planet name
    std::string icon;            // atlas texture (unit icon), "" none
    std::u32string cost;         // encyclopedia_cost_text, "" none
    int32_t population = 0;      // Population_Value, shown in e_topbar's circle; 0: e_topbar2, no circle
    std::u32string unit_class;   // Encyclopedia_Unit_Class ("Class: Fighter"), "" none
    std::vector<std::string> abilities;  // ability button art (i_sa_*.tga), list order
    std::vector<EncyclopediaRow> rows;
    std::u32string description;  // long form (Encyclopedia_Text), shown after the long delay
    std::u32string strong_label, weak_label;  // TEXT_GOOD_AGAINST / TEXT_VULNERABLE_TO
    std::vector<std::string> strong, weak;    // unit icons (Encyclopedia_Good_Against / _Vulnerable_To): both empty = no rows
    // #471 (docs/re/SCORE_TOOLTIPS_GAME_OPTIONS.md "t13" [H content, M layout]): a galactic fleet / land summary. The icon
    // takes `icon_tint` (the owner colour on the stack art); `badges` is a centred line under the head; `cells` is the
    // unit grid, six per row, each cell its icon, the stealth overlay and its
    // "x%d" label at the bottom right.
    struct Cell {
        std::string icon;
        std::u32string label;
        bool stealth = false;
    };
    Rgba8 icon_tint{};
    std::string representative_icon;  // the visible ship over the tinted fleet stack
    std::u32string badges;
    std::vector<Cell> cells;
    // #1030 a planet (0x2e2910 -> header 0x2eb890, pip rows 0x2ec0b0 [H]): `population` is the planet's
    // Additional_Population_Capacity, drawn green when `population_gain` (a unit's cost is yellow); the weather icon is in
    // `abilities`; the income is `cost` ("$ %d", only when > 0). After the description: e_line2, then one row per pip
    // row, `total` pips of `icon` at scale 1.5 from the left, the first `filled` in `pip_color`, the rest at half its RGB.
    bool population_gain = false;
    struct PipRow {
        std::string icon;
        int32_t filled = 0, total = 0;
        bool fit_width = false;
        Rgba8 tint(Rgba8 color, int32_t index) const {
            if (index < filled) return color;
            return {static_cast<uint8_t>(color.r >> 1), static_cast<uint8_t>(color.g >> 1),
                    static_cast<uint8_t>(color.b >> 1), 255};
        }
    };
    std::vector<PipRow> pip_rows;
    bool credit_breakdown = false;
    float header_left(const TooltipConfig& config, bool shift_for_icon) const {
        // 0x2f2ca8 / 0x2f2e91: a credit heading starts at the population column.
        if (credit_breakdown) return config.enc_population_x;
        return config.enc_name_x - (shift_for_icon ? config.enc_population_x : 0.0f);
    }
    Rgba8 pip_color{};
    // #724 (0x2ed780 [H content, M layout]): the corruption requirements list of an uncorrupted planet's g_corruption_icon
    // pop-up, drawn under the head: the `req_header` texture, `req_title` in `req_title_color`, then one row per choice on
    // `req_backdrop`: the choice icon at the left edge, one item per `req_spacing` from x = `req_left_edge` (its icon
    // centred there, its text right of it; an unmet item's text red, its icon grey 148 when `tint_icon`), the status
    // arrow `req_complete` / `req_incomplete` at x 64 (the choice icon grey when incomplete); then e_line2 and `req_footer`.
    struct ReqItem {
        std::string icon;
        std::u32string text;
        bool met = true;
        bool tint_icon = true;  // false: the money icon (only its text turns red)
    };
    struct ReqRow {
        std::string icon;
        bool complete = false;
        std::vector<ReqItem> items;
    };
    std::vector<ReqRow> req_rows;
    std::string req_header, req_backdrop, req_complete, req_incomplete;
    float req_left_edge = 101.0f, req_spacing = 50.0f;
    std::u32string req_title, req_footer;
    Rgba8 req_title_color{};
};

class EncyclopediaPanel {
public:
    enum class Stage : uint8_t { Hidden, Shown };
    void init(const ComponentTable& table, const TextureAtlas& atlas, FontCache& fonts, const TextDatabase* text = nullptr);
    void set_config(const TooltipConfig& c) { cfg_ = c; }
    const TooltipConfig& config() const { return cfg_; }
    // #727 (0x9db00 [H]): the Droid Log / a tech tree dialog is open - hint_anchor adds Droid_Encyclopedia_Offset.
    void set_holocron_open(bool open) { holocron_open_ = open; }
    // What the cursor is over this frame (a HUD component and / or a world object; -1 / 0 = nothing), called once per
    // frame. HUD_GAPS §2.2: the countdown (cfg.encyclopedia_wait(): 750 ms, 4000 ms with delay_tooltips) restarts
    // whenever the subject changes or is lost; when it expires the pop-up is created for that subject (shown_*) and
    // fades in at encyclopedia_fade_rate / s. Once the subject is lost (or replaced) it stays until
    // encyclopedia_min_display s after it appeared, then fades out at the same rate and is destroyed (Stage::Hidden).
    // [port] a new subject's pop-up replaces a fading one and starts again from alpha 0.
    void update(int32_t component, uint32_t object, double now);
    Stage stage() const { return stage_; }
    float alpha() const { return alpha_; }
    // The hovered subject (countdown target).
    int32_t component() const { return component_; }
    uint32_t object() const { return object_; }
    // The subject the pop-up shows (kept while it fades out after the hover is lost): the host builds the entry for it.
    int32_t shown_component() const { return shown_component_; }
    uint32_t shown_object() const { return shown_object_; }
    // Draws the panel for `e` (nothing while Hidden), every colour's alpha scaled by alpha(). `anchor` = top-left corner
    // in canvas units; nullopt = near the cursor pixel. `zoomed`: the zoomed_* variant. Returns the panel rectangle size
    // (0 when nothing was drawn).
    Vec2f build(HudDrawList& dl, const HudCanvas& canvas, const EncyclopediaEntry& e, Vec2f cursor_px,
                std::optional<Vec2f> anchor = std::nullopt, int32_t faction_alt = 1, bool zoomed = false) const;
    // HUD_GAPS §2.2 anchor: the panel's bottom-left corner at hint_anchor(layout, canvas) (the hint bone of the active
    // command-bar shell + encyclopedia_back / zoomed_back Default_Offset "offset from hint bone"); it does not follow the
    // cursor. `layout` = the HUD whose shells are on screen (GalacticHud / TacticalHud::layout()), same canvas size.
    Vec2f build(HudDrawList& dl, const HudCanvas& canvas, const EncyclopediaEntry& e, const HudLayout& layout,
                int32_t faction_alt = 1, bool zoomed = false) const;
    // Hint bone [M: the shell's help-text bone, the only text area bone of each command bar]: the first of
    // Text_adv_help (map_shell, planetary_mode.alo), Text_galactic_help (i_galactic_controls.alo), Text_tactical_help
    // (i_tactical_controls.alo) found on an ACTIVE shell of `layout`, + Default_Offset (+Y up). [port] without one:
    // the galactic bone's place on the base canvas (65, 309 from the bottom-left corner).
    Vec2f hint_anchor(const HudLayout& layout, const HudCanvas& canvas, bool zoomed = false) const;
    // #1030 (0x308890 with zoomed = 1, drawn by 0x2ff5a0 [H]): the planet close-up's own zoomed_* copy of the pop-up, for the
    // selected planet. No hover, countdown or fade (full alpha, whatever this panel's hover state); its bottom-left corner
    // at `anchor` (the planet_info component, canvas units) + zoomed_back Default_Offset (-132 30: centred over it).
    Vec2f build_pinned(HudDrawList& dl, const HudCanvas& canvas, const EncyclopediaEntry& e, Vec2f anchor,
                       int32_t faction_alt = 1) const;
    static constexpr const char* kHintBones[3] = {"Text_adv_help", "Text_galactic_help", "Text_tactical_help"};

private:
    Vec2f build_at(HudDrawList& dl, const HudCanvas& canvas, const EncyclopediaEntry& e, Vec2f cursor_px,
                   std::optional<Vec2f> top_left, std::optional<Vec2f> bottom_left, int32_t faction_alt, bool zoomed) const;
    const ComponentTable* table_ = nullptr;
    const TextureAtlas* atlas_ = nullptr;
    FontCache* fonts_ = nullptr;
    const TextDatabase* text_ = nullptr;
    TooltipConfig cfg_;
    bool holocron_open_ = false;
    int32_t component_ = -1;
    uint32_t object_ = 0;
    double since_ = 0.0;
    int32_t shown_component_ = -1;
    uint32_t shown_object_ = 0;
    double shown_at_ = 0.0, last_ = 0.0;
    bool has_last_ = false;
    float alpha_ = 0.0f;
    Stage stage_ = Stage::Hidden;
};

// ---- Shell panels (common part) ---------------------------------------------------------------------------------
struct PanelSlot {
    int32_t component = -1;
    std::u32string text, text2;
    std::string icon;          // icon override ("" = data)
    bool disabled = false, selected = false, flash = false;
    float dial = -1.0f;        // Build_Texture dial 0..1 (< 0 none)
    float bar = -1.0f;         // Bar components: fill 0..1 (< 0 hidden)
    bool text_color_set = false;  // the text's colour (ButtonRuntime::text_color); false = the component's
    Rgba8 text_color{255, 255, 255, 255};
    int32_t alt = -1;          // alternate texture index (-1: the frame's faction)
    uint32_t id = 0;           // object / type the slot stands for
    int32_t value = -1;        // panel-specific
};

struct PanelFrame {
    bool open = false;
    uint8_t faction_alt = 1;
    bool shells_loaded = false;
    double time = 0.0;
    Vec2f cursor_px{};
    bool dialog_has_focus = false;
};

class HudPanel {
public:
    virtual ~HudPanel() = default;
    // false when none of the panel's shells is in the table.
    bool init(const ComponentTable& table, const TextureAtlas& atlas, FontCache& fonts, const TextDatabase* text = nullptr);
    void resize(uint32_t width, uint32_t height);
    // [port: Gabriel] DPI-style UI scale (hud_canvas.hpp; 1 = 100 %, 0 = the original fitted canvas): takes effect on the
    // next resize().
    void set_ui_scale(float s) { canvas_.ui_scale = s > 0.0f ? s : 0.0f; }
    const HudCanvas& canvas() const { return canvas_; }
    HudLayout& layout() { return layout_; }
    HudButtons& buttons() { return buttons_; }
    void set_sfx_hook(HudSfxHook hook) { buttons_.set_sfx_hook(std::move(hook)); }
    void set_tooltip_config(const TooltipConfig& c) { tooltip_cfg_ = c; }

    bool open() const { return open_; }
    // Shell component indices this panel uses (for ShellSet::load / set_visible), and the one shown now (-1: closed).
    const std::vector<int32_t>& shells() const { return shells_; }
    int32_t active_shell() const { return open_ ? active_shell_ : -1; }
    virtual std::vector<std::string> shell_names() const = 0;
    // Shell clicks of this frame -> `actions`. `wheel` = the frame's wheel notches (InputFrame::wheel); no shell panel reads
    // it since the slice pick became IDD_SLICE_DIALOG (#71 t01), whose listbox scrolls itself.
    virtual void update_input(const RoutedInput& routed, bool shift, bool ctrl, double now, std::vector<HudAction>* actions = nullptr,
                              float wheel = 0.0f) = 0;

    const HudDrawList& draw_list() const { return dl_; }
    const std::vector<HudHitBox>& hit_boxes() const { return hits_; }
    int32_t hit_test(int32_t px, int32_t py) const;
    bool owns(int32_t component) const;  // a slot of the last build
    const std::vector<PanelSlot>& slots() const { return slots_; }

protected:
    // Subclasses fill slots_ then call draw_slots(). `shell` = index into shells_ to activate.
    void begin(const PanelFrame& f, int32_t shell);
    void draw_slots(const PanelFrame& f);
    void end(const PanelFrame& f);
    std::vector<ButtonClick> clicks(const RoutedInput& routed, bool shift, bool ctrl, double now);
    // Shared by build() and update_input() of the shell panels.
    void add_text_slot(std::string_view name, std::u32string text);  // a text-only slot (text role)
    void add_text_slot(std::string_view name, std::u32string text, Rgba8 color);  // ... in that colour
    void add_close(std::string_view name);                           // the shell's close button slot
    HudAction click_action(const ButtonClick& k, HudAction::Data data) const;  // data + component + component name
    template <class Accept, class Make>
    void shell_clicks(const RoutedInput& routed, bool shift, bool ctrl, double now, std::vector<HudAction>* actions,
                      Accept accept, Make make);
    const PanelSlot* slot_of(int32_t component) const;
    int32_t find(std::string_view name) const { return table_ ? table_->find(name) : -1; }
    virtual void fallback_layout() = 0;  // [port] positions without shell bones
    void put(std::string_view name, float x, float y);  // fallback position (canvas units, +Y up)

    const ComponentTable* table_ = nullptr;
    const TextureAtlas* atlas_ = nullptr;
    FontCache* fonts_ = nullptr;
    const TextDatabase* text_ = nullptr;
    HudCanvas canvas_ = HudCanvas::make(1024, 768);
    HudLayout layout_;
    HudButtons buttons_;
    TooltipState tooltip_;
    TooltipConfig tooltip_cfg_;
    HudDrawList dl_;
    std::vector<HudHitBox> hits_;
    std::vector<PanelSlot> slots_;
    std::vector<int32_t> shells_;
    int32_t active_shell_ = -1;
    bool open_ = false;
};

// ---- Hero roster ----------------------------------------------------------------------------------------------
struct HeroEntry {
    uint32_t object = 0;       // the hero object; 0 / kNoObject while it is being built or respawning (clicks do nothing)
    std::string icon;
    float health = 1.0f;       // 0..1
    float respawn = -1.0f;     // 0..1 while dead and returning (dial), < 0 alive
    bool selected = false;
    bool glow = false;         // #2282: HeroPanelFrame::glow around the portrait
    // GALAXY_MAP_PRESENTATION §4 sort keys (host: the hero type's Ranking_In_Category and its type name as written in the
    // XML, e.g. "Boba_Fett_Team"; hero_tie_key applies the case rule).
    int32_t ranking = 0;
    std::string type_name;
    // FIXPASS_GALACTIC §2 click targets (host feeds):
    uint32_t planet = commands::kNoObject;     // galactic: the planet found by walking up the hero's parent chain
                                               // (kNoObject = in hyperspace / no planet -> the click does nothing)
    uint32_t container = commands::kNoObject;  // tactical: the hero's parent / container (kNoObject = none)
    std::u32string tooltip;                    // the hero type's tooltip text (display name); "" = no tooltip
};
// The planet a galactic hero entry's click focuses (HeroFocusPlanet ids, FIXPASS_GALACTIC §2.2), 0 when the click does
// nothing: no object (building / respawning) or no planet (hyperspace).
inline uint32_t hero_focus_planet(const HeroEntry& h) {
    const bool object = h.object != 0 && h.object != commands::kNoObject;
    return object && h.planet != commands::kNoObject ? h.planet : 0u;
}
// FIXPASS_GALACTIC §2.4 tie key. FoC (comparator 0x3202e0) breaks equal rankings by type +0x11C = CRC-32 of the
// UPPER-CASED type name. Capture C3 (FoC 1.121): the name is the hero's bar type (game::hero_bar_type), not the *_Team
// type: Emperor_Palpatine, Boba_Fett, General_Veers, Grand_Moff_Tarkin, Accuser_Star_Destroyer, right to left.
uint32_t hero_tie_key(std::string_view type_name);
// Comparator (stable insertion sort): a before b when both rankings are > 0 and a's is lower; equal rankings ->
// hero_tie_key ascending (unsigned); a ranking <= 0 on either side = equal (gathering order kept). Slot 00 (the frame's
// first slot: rightmost on the friendly bar, which grows left; leftmost on the enemy bar) gets the first entry.
// HeroPanel::build sorts its copy of the frame's heroes.
void sort_hero_entries(std::vector<HeroEntry>& heroes);
struct HeroPanelFrame : PanelFrame {
    // FIXPASS_GALACTIC §2.1: good_hero_frame = the LOCAL player's bar (self / allied heroes; the only slots with click
    // callbacks), evil_hero_frame = the enemy bar (no callbacks: clicks do nothing). Host: good = true for the local
    // player's heroes whatever the faction.
    bool good = true;
    bool tactical = false;     // false: galactic map clicks (§2.2), true: tactical clicks (§2.3)
    std::span<const HeroEntry> heroes;  // up to 11
    std::span<const HudQuad> glow;      // #2282: additive quads around (0, 0), drawn behind the portraits of the heroes with a glow
};
// Input (FIXPASS_GALACTIC §2), good slots only, left button only (right click: nothing). A double click = a second
// left click on the same slot within InputConfig::double_click_time (0.5 s) / 4 px; the second click repeats the
// single-click action, then adds the double-click one:
//   galactic single  HeroFocusPlanet {unit = hero, ids = {planet}}: centre the galactic camera on the planet and
//                    select / focus it (the fleet is not selected, no panel opens). Nothing while the hero has no
//                    object (building / respawning) or no planet (hyperspace).
//   galactic double  + HeroZoomPlanet {unit = hero, ids = {planet}}: with a planet selected, camera zoom state 0 / 2 ->
//                    zoom into it, 1 / 3 -> zoom out (or close the advanced planet map when open); story control lock
//                    gates both.
//   tactical single  HeroSelect {unit = hero, ids = {hero}, shift / ctrl}: replace the selection (modifier: add [M]).
//                    Nothing without an object.
//   tactical double  + HeroSelectGroup {unit = hero, ids = {container} or {} = every object of the hero's type}, then
//                    centre the tactical camera on the hero.
// Hover: hover_hero() / hover_component() name the hovered good slot's hero for the host's EncyclopediaPanel::update;
// the panel draws HeroEntry::tooltip after Tooltip_Delay itself.
class HeroPanel : public HudPanel {
public:
    std::vector<std::string> shell_names() const override { return {"good_hero_frame", "evil_hero_frame"}; }
    void build(const HeroPanelFrame& f);
    void update_input(const RoutedInput& routed, bool shift, bool ctrl, double now, std::vector<HudAction>* actions = nullptr,
                      float wheel = 0.0f) override;
    uint32_t hover_hero() const;        // hovered good slot's hero object (0 = none)
    int32_t hover_component() const;    // its slot component (-1 = none)
    // The frame's _ALT<n> meshes, one width per hero count (0x31af30 [H]): the count - 1, at most 5.
    int32_t frame_alt() const { return std::clamp(static_cast<int32_t>(shown_.size()), 1, 6) - 1; }

private:
    void fallback_layout() override;
    bool good_ = true, tactical_ = false;
    std::vector<HeroEntry> shown_;      // sorted entries of the last build (index = slot number)
    int32_t last_click_component_ = -1;
    double last_click_time_ = -1e30;
    int32_t last_click_x_ = 0, last_click_y_ = 0;
};

// ---- Black market (FoC) ---------------------------------------------------------------------------------------
struct BlackMarketItem {
    uint32_t item = 0;         // the host's item id (alamo_game: SpecialRules::items index), reported by the click
    std::string icon;
    std::u32string name, description;
    int32_t cost = -1;
    bool enabled = true;       // affordable / allowed
    // the item faction's Tech_Level_Icon_Name (FoC i_button_r_tech_upgrade_ / _e_): market_tech_levelNN shows the
    // first of its Icon_Alternate_Texture_Name entries that starts with it (any case); "" or no match: hidden.
    std::string tech_icon;
    bool purchased = false;    // bought: the price slot shows BlackMarketFrame::purchased_label in red
};
struct BlackMarketFrame : PanelFrame {
    uint32_t planet = commands::kNoObject;  // the market's planet (reported by the click)
    std::u32string title, subtitle;  // TEXT_BLACK_MARKET_TITLE, the planet's name
    std::u32string tech_label, slots_label, purchased_label;  // TEXT_TECH, TEXT_BLACK_MARKET_SLOTS, TEXT_BLACK_MARKET_PURCHASED
    std::span<const BlackMarketItem> items;  // up to 5
};
class BlackMarketPanel : public HudPanel {
public:
    std::vector<std::string> shell_names() const override { return {"market_frame"}; }
    void build(const BlackMarketFrame& f);
    void update_input(const RoutedInput& routed, bool shift, bool ctrl, double now, std::vector<HudAction>* actions = nullptr,
                      float wheel = 0.0f) override;

private:
    void fallback_layout() override;
    uint32_t planet_ = commands::kNoObject;
};

// ---- Sabotage (FoC) -------------------------------------------------------------------------------------------
struct SabotageTarget {
    uint32_t object = 0;
    std::string icon;
    std::u32string name;
    int32_t cost = -1;
    bool enabled = true;
    bool raised = false;  // the cost is above the type's base sabotage cost (a cost modifier): the price is red
};
struct SabotageFrame : PanelFrame {
    uint32_t planet = commands::kNoObject;
    std::u32string title, subtitle, steal_text;  // "" (retail clears bm_title), TEXT_SABOTAGE_BUILDING, TEXT_SABOTAGE_DESCRIPTION
    std::span<const SabotageTarget> targets;  // up to 10 (5 rows x 2 columns, row-major)
};
class SabotagePanel : public HudPanel {
public:
    std::vector<std::string> shell_names() const override { return {"bm_frame"}; }
    void build(const SabotageFrame& f);
    void update_input(const RoutedInput& routed, bool shift, bool ctrl, double now, std::vector<HudAction>* actions = nullptr,
                      float wheel = 0.0f) override;

private:
    void fallback_layout() override;
    uint32_t planet_ = commands::kNoObject;
};

// ---- Corruption choice (FoC) ----------------------------------------------------------------------------------
struct CorruptionOption {
    int32_t corruption_type = -1;  // CorruptionTypeEnum (legacy docs/re/OBJECT_TYPES.md: Intimidation 0 .. Bonded_Citizens 7)
    std::string icon;
    std::u32string title;
    int32_t cost = -1;
    std::vector<std::u32string> lines;      // up to 4 (corrupt_text00x..03x); corrupt_text04x is the frame's requirement_label
    std::vector<std::string> requirements;  // up to 8 icons (corrupt_icon_00x..07x)
    bool enabled = true;
    // #724 (0x2e0c20 [H]): the button's pop-up (icon, header = choice name, description = briefing); empty header = none.
    EncyclopediaEntry tooltip;
};
struct CorruptionFrame : PanelFrame {
    uint32_t planet = commands::kNoObject;
    std::u32string planet_title, planet_subtitle;
    std::u32string defiler_text, defiler_text2;  // choice mode: cleared (0x1403c6eb0)
    std::u32string requirement_label;           // TEXT_CORRUPTION_REQUIREMENT, on every choice's corrupt_text04x (#318)
    std::span<const CorruptionOption> options;  // up to 3 (a, b, c)
};
class CorruptionPanel : public HudPanel {
public:
    std::vector<std::string> shell_names() const override { return {"corruption_shell"}; }
    void build(const CorruptionFrame& f);
    void update_input(const RoutedInput& routed, bool shift, bool ctrl, double now, std::vector<HudAction>* actions = nullptr,
                      float wheel = 0.0f) override;
    // #724: the hovered corrupt_button_icon_a/b/c - its component (-1 = none) and option index (frame order, -1 = none),
    // for the host's EncyclopediaPanel::update with CorruptionOption::tooltip.
    int32_t hover_component() const;
    int32_t hover_option() const;

private:
    void fallback_layout() override;
    uint32_t planet_ = commands::kNoObject;
};

// ---- Hack (FoC, i_hack.alo) -----------------------------------------------------------------------------------
// hack_shell: hack_title01 (title), hack_text_00..06 (Hack_Desc lines), hack_cost, hack_hack (confirm button, its caption
// = confirm_text), hack_close. hack_hack -> HudAction::HackConfirm{unit = target, ids = {planet}} (disabled when
// !enabled); close / right click -> PanelClose.
struct HackFrame : PanelFrame {
    uint32_t target = 0;                    // object to hack
    uint32_t planet = commands::kNoObject;
    std::u32string title, cost, confirm_text = U"Hack";
    std::vector<std::u32string> lines;      // up to 7
    bool enabled = true;
};
class HackPanel : public HudPanel {
public:
    std::vector<std::string> shell_names() const override { return {"hack_shell"}; }
    void build(const HackFrame& f);
    void update_input(const RoutedInput& routed, bool shift, bool ctrl, double now, std::vector<HudAction>* actions = nullptr,
                      float wheel = 0.0f) override;

private:
    void fallback_layout() override;
    uint32_t target_ = 0, planet_ = commands::kNoObject;
};

}  // namespace alamo::ui
