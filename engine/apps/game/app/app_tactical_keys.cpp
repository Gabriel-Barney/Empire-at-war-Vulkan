// alamo_game App: ui3 t01 - t04 - the tactical hotkeys and command-bar buttons beyond the camera keys and the move toggles
// (app_input.cpp): order buttons c_button00 / 02 / 04, ability hotkeys, selection keys, retreat / reinforcement / beacon /
// movie-mode buttons, the reinforcement pad's availability and the drop-point preview's state.
//
// Retail references: HUD_GAPS §5.1 (who enables the buttons), BATTLE_TRANSITIONS §3.4 (retreat), TACTICAL_GAPS §4.2.1
// (the human drop preview 0x345c0), legacy docs/re/UI.md §4.3 (slots). What a key does in the hotkey dispatch 0x63f00 is not traced
// for most slots: those are [port] choices, listed in legacy docs/PHASE4.md ("ui3 tactical hotkeys").
#include <filesystem>

#include "alamo/tactical/abilities/ability_types.hpp"
#include "game_app.hpp"
#include "alamo/game/setup_drag.hpp"
#include "alamo/sim/battle_read_view.hpp"

namespace alamo_game_app {

bool App::reinforce_available(objects::ObjectId galactic_id) const {
    if (story_controls_locked()) return false;
    if (const auto b = sim::live_battle_view(battle()))
        return b->reinforce_block(local_player(), galactic_id) == commands::RejectReason::None;
    if (const auto pub = bview_.latest_publication()) {
        if (const auto pv = published_pick_view(*pub))
            return pv->reinforce_block(galactic_id) == commands::RejectReason::None;
    }
    return false;
}

// R / b_reinforcement (#463, 0x2e5580 [H]; docs/re/TACTICAL_HOTKEYS.md "Reinforce"): toggle the reinforcement list
// (TacticalHud::toggle_reinforce_list). Opening it plays the local faction's Reinforcements_Selection line (mcx4 t13,
// faction +0x2250) and flashes b_reinforcement; a list entry then starts its drop pick (BeginReinforcement). [port] The
// open gates: a battle, controls not story-locked, and no drop point being picked (0x3400b0: nothing held [M]).
void App::toggle_reinforcement_list() {
    const bool allowed = (battle() != nullptr || bview_.active()) && !story_controls_locked() &&
                         !session_ui_.battle.targeting.picks().is(game::WorldPick::Reinforcement);
    if (ui_.tactical_hud.toggle_reinforce_list(allowed) != ui::TacticalHud::ReinforceListToggle::Opened) return;
    audio_.faction_sfx("Reinforcements_Selection_SFXEvent");  // ledger: consumes Faction.Reinforcements_Selection_SFXEvent
    session_ui_.presenter.flash_component("b_reinforcement", hud_consts_.cb_flash_count, now_s_);
}

bool App::cancel_picks() {
    game::WorldPick p = game::WorldPick::None;
    take_targeting(session_ui_.battle.targeting.escape(&p));  // a bombing run / bombardment plays its cancel
    return p != game::WorldPick::None;
}

// NextUnit / PreviousUnit (#461, 0x2fb150 [H]; ui::unit_cycle): the candidates are the local player's units, one per
// squadron (TacticalBattle::icon_links), ascending id ([port]: retail's filters and order 0x20a9b0 are open). An empty
// selection selects the first, with no camera move; otherwise the one after (before) the first selected object is
// selected and the camera centres on it.
void App::select_cycle(int32_t step) {
    if (!bview_.active()) return;
    const auto b = sim::live_battle_view(battle());
    const std::vector<render::SnapshotObject>& objs = bview_.frame().objects;  // ascending id
    std::vector<const render::SnapshotObject*> mine;
    if (b) {
        for (const sim::BattleReadView::IconLink& l : b->icon_links()) {
            const auto it = std::lower_bound(objs.begin(), objs.end(), l.unit,
                                             [](const render::SnapshotObject& x, objects::ObjectId v) { return x.id < v; });
            if (it != objs.end() && it->id == l.unit && it->owner == local_player()) mine.push_back(&*it);
        }
    } else if (const auto pub = bview_.latest_publication()) {
        if (const auto pv = published_pick_view(*pub)) {
            for (const render::SnapshotObject& o : objs) {
                const game::PublishedPickObject* po = pv->find(static_cast<uint32_t>(o.id));
                if (po && pv->selectable_by_local(*po) && po->has_movement) mine.push_back(&o);
            }
        }
    } else {
        return;
    }
    std::sort(mine.begin(), mine.end(), [](const auto* x, const auto* y) { return x->id < y->id; });
    std::vector<uint32_t> ids;
    for (const render::SnapshotObject* o : mine) ids.push_back(static_cast<uint32_t>(o->id));
    const ui::UnitCyclePick pick = ui::unit_cycle(session_ui_.orders.selection(), ids, step);
    if (pick.id == 0) return;
    submit(commands::ev::select({pick.id}));
    if (!pick.move_camera) return;
    const auto o = std::find_if(mine.begin(), mine.end(), [&](const auto* m) { return static_cast<uint32_t>(m->id) == pick.id; });
    bview_.camera().jump_to({(*o)->position.x, (*o)->position.y, (*o)->position.z});
}

// SelectLike (#461, 0x63f00 -> 0x3a690(type, 1) [H]; ui::select_like): the type of the local player's object under the
// cursor (hover_ship(), the HUD's hovered unit: no props, nothing over the HUD); every own object of that type on screen
// is appended to the selection. No own object under the cursor: nothing happens.
void App::select_like() {
    if (!bview_.active()) return;
    const uint32_t w = targets_.width, h = targets_.height;
    const ui::View view = ui::make_view(bview_.camera_params(w, h), w, h);
    std::optional<uint32_t> type;
    std::vector<ui::SelectableObject> visible;
    for (const render::SnapshotObject& o : bview_.frame().objects) {
        if (o.owner != local_player()) continue;
        if (hover_ship() != 0 && static_cast<uint32_t>(o.id) == hover_ship()) type = static_cast<uint32_t>(o.type);
        float sx = 0.0f, sy = 0.0f;
        if (!ui::project(view, {o.position.x, o.position.y, o.position.z}, sx, sy)) continue;
        if (sx < 0.0f || sy < 0.0f || sx >= static_cast<float>(w) || sy >= static_cast<float>(h)) continue;
        visible.push_back({static_cast<uint32_t>(o.id), static_cast<uint32_t>(o.type)});
    }
    const std::vector<uint32_t> ids = ui::select_like(session_ui_.orders.selection(), type, visible, ui::OrderTranslator::kMaxSelect);
    if (ids.size() > session_ui_.orders.selection().size()) submit(commands::ev::select(ids));
}

// A wing button / F2 / F3: select the wing (`add`: the selection plus the wing); a second press of the same wing within
// 0.4 s [port], or `centre_only`, centres the camera on the wing's members.
void App::select_wing(size_t wing, bool add, bool centre_only) {
    const auto wings = (!session_ || bench_live_battle()) ? ui_.published_hud_reader.wings() : session_ui_.battle.hud.feed().wings();
    if (screen() != Screen::Battle || !bview_.active() || wing >= wings.size() || wings[wing].ids.empty()) return;
    const std::vector<uint32_t>& members = wings[wing].ids;
    const bool again = session_ui_.battle.camera.select_wing(static_cast<int32_t>(wing), now_s_);
    if (!centre_only) {
        std::vector<uint32_t> ids = members;
        if (add) {
            const std::vector<uint32_t> sel = session_ui_.orders.selection();
            ids.insert(ids.end(), sel.begin(), sel.end());
            std::sort(ids.begin(), ids.end());
            ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        }
        if (ids.size() > ui::OrderTranslator::kMaxSelect) ids.resize(ui::OrderTranslator::kMaxSelect);
        submit(commands::ev::select(ids));
    }
    if (again || centre_only) {
        double x = 0.0, y = 0.0, z = 0.0;
        size_t n = 0;
        for (const render::SnapshotObject& o : bview_.frame().objects)
            if (std::binary_search(members.begin(), members.end(), static_cast<uint32_t>(o.id))) {
                x += o.position.x;
                y += o.position.y;
                z += o.position.z;
                ++n;
            }
        if (n > 0) {
            const double k = 1.0 / static_cast<double>(n);
            bview_.camera().jump_to({static_cast<float>(x * k), static_cast<float>(y * k), static_cast<float>(z * k)});
        }
    }
}

// QuickSave (F6) / QuickLoad (F5) / Screenshot (F12), galactic and tactical: the save slot game::kQuickSaveName
// ("[QuickSave]", 0x55c00 / 0x562c0, #430 [H]) through the save / load dialogs' path. The screenshot (#466 [H]): the next
// presented frame as ScreenShots\EAW_<YYYYMMDD>_<HHMMSScc> (game::screenshot_file_name); [port] (docs/DECISIONS.md
// "Front-end and skirmish choices") a PNG, in a folder beside the saves (retail's is under the game's working folder).
void App::interface_hotkey(uint16_t slot) {
    const std::string quick(game::kQuickSaveName);
    if (slot == ui::hk::kQuickSave) {
        save_game_as(quick);
    } else if (slot == ui::hk::kQuickLoad) {
        std::error_code ec;
        if (!menu_.saves.directory.empty() && std::filesystem::exists(host_path(save_path(menu_.saves.directory, quick)), ec)) load_saved_game(quick);
        else audio_.negative_feedback();
    } else if (slot == ui::hk::kScreenshot && script_.control.shot_path.empty() && !menu_.saves.directory.empty()) {
        std::error_code ec;
        const std::filesystem::path dir = host_path(menu_.saves.directory).parent_path() / game::kScreenshotFolder;  // #137: UTF-8
        std::filesystem::create_directories(dir, ec);
        // One request at a time (shot_path is busy until the frame is written), so a name repeats only across runs.
        if (const std::string name = game::screenshot_file_name_now(); !name.empty()) script_.control.shot_path = host_utf8(dir / name);
        else std::printf("screenshot: the local time could not be read\n");
    }
}

void App::tactical_hotkeys(const std::vector<ui::HotkeyEvent>& hk, std::vector<commands::EventData>& cmds,
                           std::vector<ui::HudAction>& acts) {
    namespace hk_ = ui::hk;
    for (const ui::HotkeyEvent& e : hk) {
        if (e.kind == ui::HotkeyKind::Ability || e.slot == hk_::kDeploySquad) {
            // t02: the ability button of that type in the selection panel, as a left click (targeted abilities start
            // their pick). The slot's modifier is part of the key, so it is never the queue modifier here.
            // #430 (0x63f00): SwapWeapons and ForceCloak activate a second type too.
            for (const std::string_view name : {ui::hotkey_ability_name(e.slot), ui::hotkey_ability_name2(e.slot)}) {
                const uint8_t type = name.empty() ? uint8_t{0} : tactical::abilities::ability_type_from_name(name);
                if (type != 0 && !story_controls_locked()) ui_.tactical_hud.activate_ability(type, false, cmds, &acts);
            }
            continue;
        }
        switch (e.slot) {
            case hk_::kQuickSave:
            case hk_::kQuickLoad:
            case hk_::kScreenshot: interface_hotkey(e.slot); break;
            case hk_::kAttack: session_ui_.orders.toggle_move_toggle(ui::MoveToggle::Attack); break;  // #430: a toggle, no button test
            case hk_::kMove: session_ui_.orders.toggle_move_toggle(ui::MoveToggle::Move); break;
            case hk_::kSelectLike: select_like(); break;
            case hk_::kNextUnit: select_cycle(1); break;
            case hk_::kPrevUnit: select_cycle(-1); break;
            case hk_::kReinforce: toggle_reinforcement_list(); break;
            case hk_::kBeacon: {
                handle_hud_actions({ui::HudAction(ui::hud_act::ButtonPress{ui::CommandButton::Beacon})});
                break;
            }
            case hk_::kCameraTether:
                if (bview_.active() && bview_.camera().tactical360()) {
                    if (bview_.camera().following()) {
                        bview_.camera().stop_follow();
                        session_ui_.battle.observers.clear_follow();
                    } else {
                        focus_selection(false);  // smooth pan-to-release follow without distance re-frame
                    }
                } else {
                    session_ui_.battle.observers.toggle_tether(session_ui_.orders.selection());
                }
                break;
            // MovieMode (on key up) and CinematicView: the battle cam (battle_cam_input, #462).
            case hk_::kToggleInterface: session_ui_.battle.interface_hidden = !session_ui_.battle.interface_hidden; break;
            case hk_::kHolocron: session_ui_.battle.hud.toggle_objectives(); break;  // [port] the battle's holocron = the objectives box
            // Taunts, chat, give credits, player list: multiplayer / not traced - no action (legacy docs/PHASE4.md).
            default: break;
        }
    }
}

// legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §2.3 (`0x418b0`): the particle by priority attack > guard > double > normal (a double first kills
// the nearest live normal ack silently), scaled GUI_Move_Acknowledge_Scale_Land / _Space; the radar ping
// Default_Attack_Click / Default_Click, a double removing the playing Default_Click and playing Default_Double_Click.
// cu9g t03 (HUD_GAPS §9.2): the land HUD's `ready`: controls not locked and the local bombing run available.
bool App::bombing_run_ready() const {
    if (story_controls_locked()) return false;
    if (const auto b = sim::live_battle_view(battle())) return b->bombing_run_available(local_player());
    if (const auto pub = bview_.latest_publication())
        if (const auto pv = published_pick_view(*pub)) return pv->land_targeting.bombing_run_available;
    return false;
}

// 0x2e7950 / #717 0x2e7bc0 (cancel = 0): a strike pick's toggle (tactical_targeting.hpp).
void App::strike_toggle(game::WorldPick strike) {
    std::optional<sim::LiveBattleReadView> rv;
    take_targeting(session_ui_.battle.targeting.toggle_strike(strike, targeting_context(rv)));
}

// The targeting module's view of this frame: `rv` holds the battle read view while the context is used.
game::TargetingContext App::targeting_context(std::optional<sim::LiveBattleReadView>& rv) const {
    game::TargetingContext c;
    if (const sim::TacticalBattle* b = battle()) c.view = &rv.emplace(*b);
    c.player = local_player();
    c.space = bview_.space();
    c.types = &data_.types;
    c.controls_locked = story_controls_locked();
    const galactic::GalacticSim* g = galaxy();
    if (g && c.player >= 0 && static_cast<size_t>(c.player) < g->players().size()) {
        const uint32_t fi = g->players()[static_cast<size_t>(c.player)].faction;
        if (fi < g->rules().factions.size()) c.faction = &g->rules().factions[fi];
    } else if (bview_.active()) {
        const uint32_t fi = data_.rules.find_faction(bview_.start_info().local_faction);
        if (fi < data_.rules.factions.size()) c.faction = &data_.rules.factions[fi];
    }
    if (!c.view && bview_.active()) {
        if (const auto pub = bview_.latest_publication()) {
            const auto pv = published_pick_view(*pub);
            c.published = pv.get();
            c.session_generation = pub->timing.generation;
            c.mode_instance = pub->timing.mode_instance;
            if (pub->snapshot && pub->snapshot->fog) {
                const auto fog = pub->snapshot->fog;
                c.fog_visible = [fog](float x, float y) { return game::setup_drag_valid(fog.get(), x, y); };
            }
            if (!c.space && !bview_.start_info().land_passability.effective.empty()) {
                const auto* lp = &bview_.start_info().land_passability;
                c.passable_at = [lp](float x, float y, uint32_t mask) { return lp->passable_world(x, y, mask); };
            }
        }
        c.preview_channel = session_ui_.battle.preview_channel.get();
    }
    return c;
}

// Plays a targeting result's cues and queues its commands (`cmds`: none from a toggle or Esc).
void App::take_targeting(const game::TargetingResult& r, std::vector<commands::EventData>* cmds) {
    for (const game::TargetingCue& c : r.cues) {
        switch (c.kind) {
            case game::TargetingCue::Kind::TypeSfx: audio_.ui(data_.types.get_string(c.type, c.tag)); break;
            case game::TargetingCue::Kind::FactionSfx: audio_.faction_sfx(c.tag); break;
            case game::TargetingCue::Kind::Negative: audio_.negative_feedback(); break;
        }
    }
    if (cmds)
        for (const commands::EventData& e : r.commands) cmds->push_back(e);
}

}  // namespace alamo_game_app
