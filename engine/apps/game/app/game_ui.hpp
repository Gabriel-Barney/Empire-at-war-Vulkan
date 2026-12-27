// alamo_game UI resources (P2 / P4): GUI dialogs + menus + load screens (GuiManager / FrontEnd / LoadScreen), the
// galactic HUD and the tactical HUD with their command-bar shells, fonts, the MT_CommandBar atlas, MasterTextFile and
// the GUI image pages. Presentation only: HUD / menu actions leave as commands or MenuActions for the host.
#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "alamo/game/game_data.hpp"
#include "alamo/game/tactical_hud_state.hpp"
#include "alamo/ui/galactic_hud.hpp"
#include "alamo/ui/gui_dialog.hpp"
#include "alamo/ui/gui_menus.hpp"
#include "alamo/ui/gui_resource.hpp"
#include "alamo/ui/hud_font.hpp"
#include "alamo/ui/hud_model_draw.hpp"
#include "alamo/ui/hud_shell.hpp"
#include "alamo/ui/hud_shell_draw.hpp"
#include "alamo/ui/hud_world.hpp"
#include "alamo/ui/load_screen.hpp"
#include "alamo/ui/tactical_hud.hpp"
#include "game_render.hpp"

namespace alamo::game {

class GameUi {
public:
    // Loads every UI table through data.files and uploads the atlas / shells. False + err when the GUI script or the
    // atlas is missing (the game cannot show its menus then).
    bool init(GpuCore& gpu, const GameData& data, ui::MenuProviders providers, std::string* err);
    void shutdown(GpuCore& gpu);
    // Returns true when a fixed-pixel probe changed component (the galactic shell dump).
    bool debug_hud_hit(bool tactical, int32_t mouse_x, int32_t mouse_y);
    // `ui_scale_pct`: the DPI-style UI scale in percent (Options > Video > UI Scale, hud_canvas.hpp); 0 = the original fitted size.
    void resize(uint32_t w, uint32_t h, int32_t ui_scale_pct = 0);
    // Uploads image pages the dialogs asked for since the last call (MenuBack_overlay, load-screen icons, ...).
    // `portraits`: serves "planet_portrait:<type>" pages (null = they fail like a missing texture).
    // `budget_ms` > 0 caps synchronous disk-backed texture loads per frame (always loads at least one) to prevent hitches.
    void upload_pages(GpuCore& gpu, render::PlanetPortraits* portraits = nullptr, double budget_ms = 0.0);
    // Faction look of both HUDs. [port] (the original's selection is not traced) modc t20: by the GameConstants sides, not
    // by name: the Good_Side_Name faction gets shell alternate 1 and pad index 0, the Evil_Side_Name faction shell 0 / pad
    // 1, any other faction shell 2 / pad 1 (FoC: Rebel 1/0, Empire 0/1, Underworld 2/1 - the shells' _ALT faceplates and
    // the pad lists "rebel, empire").
    void set_faction(std::string_view faction, std::string_view good_side, std::string_view evil_side);
    uint8_t faction_alt() const { return faction_alt_; }
    // #1908: pinned, immutable story text lookup safe to pass to sessions without capturing UI or App.
    std::function<bool(std::string_view, std::string&)> story_text_lookup() const { return ui::make_text_lookup(story_text); }

    ui::GuiData gui_data;
    ui::TextureAtlas atlas;
    ui::TextDatabase text;
    std::shared_ptr<const ui::ImmutableTextTable> story_text;
    ui::ComponentTable components;
    std::unique_ptr<ui::GlyphRasterizer> raster;
    std::unique_ptr<ui::FontCache> fonts;
    ui::GuiManager gui;
    ui::GuiImagePages pages;
    // GUI image pages served from memory instead of the data files, by the name the dialog asked for (the staging map
    // preview's embedded image, legacy docs/re/UI.md 9.6); upload_pages checks it before the asset cache.
    std::map<std::string, std::shared_ptr<const assets::TextureAsset>> memory_textures;
    ui::FrontEnd front;
    ui::LoadScreen load;
    ui::GalacticHud galactic_hud;
    ui::TacticalHud tactical_hud;
    TacticalHudConfig tactical_config;
    ui::ShellSet panel_shells;
    ui::ShellDrawer panel_drawer;
    bool panel_shells_ok = false;
    bool map_shell_open = false;  // HUD_GAPS §4.2: visibility applied to the advanced planet map shell
    ui::ShellSet galactic_shells, tactical_shells;
    ui::ShellDrawer galactic_drawer, tactical_drawer;
    bool galactic_shells_ok = false, tactical_shells_ok = false;
    ui::HudModelDrawer radar_drawer;  // tactical radar event .alo models (RadarMap.xml Event_Model_Name), Models2 step
    bool radar_models_ok = false;
    ui::HudModelDrawer story_arrow_drawer;  // InfoState::story_arrows, Models2 step
    std::vector<ui::HudTypeInfo> hud_types;
    ui::HotkeyTable hotkeys;
    ui::Bindings bindings;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    TacticalHudReader published_hud_reader;
#endif
    BenchReplayRuntime bench_rt;
    // #2282: this frame's quads of retail's hero glow (0x2fa890 [H]: p_hero_empire_fx.alo, for both bars) around (0, 0).
    std::vector<ui::HudQuad> hero_glow(const FileProvider& files, double seconds);

private:
#ifdef ALAMO_PARTICLES_HAVE_SIM
    render::particles::SystemPtr hero_glow_;  // read on the first use; empty when the file is missing
#endif
    bool hud_hit_debug_ = false;
    // ALAMO_HUD_HIT_DEBUG=x,y: probe that fixed pixel instead of the cursor (smoke runs) and list the visible shells.
    int32_t hud_hit_px_ = -1, hud_hit_py_ = -1;
    int32_t hud_hit_last_ = -2;
    uint8_t faction_alt_ = 1;
};

}  // namespace alamo::game
