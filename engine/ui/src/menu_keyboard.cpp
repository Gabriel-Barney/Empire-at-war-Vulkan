#include "menu_dialogs.hpp"

#include <cmath>
#include <iterator>

#include "alamo/core/ascii.hpp"
#include "alamo/ui/hud_components.hpp"
#include "ui_strings.hpp"

namespace alamo::ui {
using namespace menu_detail;

namespace {
constexpr const char* kKeyboardPages[5] = {"IDD_KEYBOARD_OPTIONS_DIALOG", "IDD_KEYBOARD_OPTIONS_DIALOG_2",
                                           "IDD_KEYBOARD_OPTIONS_DIALOG_3", "IDD_KEYBOARD_OPTIONS_DIALOG_4",
                                           "IDD_KEYBOARD_OPTIONS_DIALOG_5"};
bool is_port_controls(std::string_view dialog) { return ascii_iequals(dialog, kPortControlsDialog); }

int32_t keyboard_page(std::string_view dialog) {
    for (int32_t i = 0; i < 5; ++i)
        if (ascii_iequals(dialog, kKeyboardPages[i])) return i;
    return -1;
}

// [port-text-begin: hotkey slot names (hotkeys.hpp ids), never shown]
// IDC_EDIT_* (keyboard dialogs) -> hotkey slot name (hotkeys.hpp). The order is the retail one - the edit-name
// string table (0x8063d0 .. 0x807310, stride 0x20, legacy docs/re/UI.md §4.3) lists the boxes in slot order, entry i = slot i
// (alamo_ui_hud_ui3_tests checks every entry).
struct EditSlot {
    const char* edit;
    const char* slot;
};
constexpr EditSlot kEditSlots[] = {
    {"IDC_EDIT_SELECT_ALL", "SelectAll"}, {"IDC_EDIT_SELECT_LIKE", "SelectLike"}, {"IDC_EDIT_NEXT_UNIT", "NextUnit"},
    {"IDC_EDIT_PREV_UNIT", "PreviousUnit"}, {"IDC_EDIT_GUARD", "Guard"}, {"IDC_EDIT_ATTACK", "Attack"},
    {"IDC_EDIT_STOP", "Stop"}, {"IDC_EDIT_MOVE", "Move"}, {"IDC_EDIT_WAYPOINT", "Waypoint"}, {"IDC_EDIT_RETREAT", "Retreat"},
    {"IDC_EDIT_REINFORCE", "Reinforce"}, {"IDC_EDIT_PLACE_BEACON", "PlaceBeacon"}, {"IDC_EDIT_SUPER_WEAPON", "SuperWeapon"},
    {"IDC_EDIT_ATTACK_MOVE", "AttackMove"}, {"IDC_EDIT_DEPLOY", "Ability_Deploy"}, {"IDC_EDIT_SPREAD_OUT", "Ability_SpreadOut"},
    {"IDC_EDIT_JET_PACK", "Ability_JetPack"}, {"IDC_EDIT_THERMAL_DETONATOR", "Ability_StickyBomb"},
    {"IDC_EDIT_THERMAL_DETONATOR_DROP", "Ability_UntargetedStickyBomb"}, {"IDC_EDIT_ROCKET_ATTACK", "Ability_RocketAttack"},
    {"IDC_EDIT_CABLE_ATTACK", "Ability_CableAttack"}, {"IDC_EDIT_SENSOR_PING", "Ability_FowRevealPing"},
    {"IDC_EDIT_BOOST_WEAPON_POWER", "Ability_PowerToWeapons"}, {"IDC_EDIT_SELF_DESTRUCT", "Ability_SelfDestruct"},
    {"IDC_EDIT_DEPLOY_STORMTROOPERS", "Ability_DeployTroopers"}, {"IDC_EDIT_MAXIMUM_FIREPOWER", "Ability_MaximumFirepower"},
    {"IDC_EDIT_SPRINT", "Ability_Sprint"}, {"IDC_EDIT_SYSTEM_CONTROL", "Ability_SystemControl"},
    {"IDC_EDIT_REMOTE_EXPLOSIVE", "Ability_PlaceRemoteBomb"}, {"IDC_EDIT_DETONATE_REMOTE", "Ability_DetonateRemoteBomb"},
    {"IDC_EDIT_MAGNEPULSE_SHOT", "Ability_FireLobbingSuperweapon"}, {"IDC_EDIT_LASER_DEFENSE", "Ability_LaserDefense"},
    {"IDC_EDIT_STIM_PACK", "Ability_StimPack"}, {"IDC_EDIT_SWAP_WEAPONS", "Ability_SwapWeapons"},
    {"IDC_EDIT_MINOR_LIFE_DRAIN", "Ability_MinorDrainLife"}, {"IDC_EDIT_PROXIMITY_MINES", "Ability_ProximityMines"},
    {"IDC_EDIT_DEFEND", "Ability_Defend"}, {"IDC_EDIT_TRACTOR_BEAM", "Ability_TractorBeam"},
    {"IDC_EDIT_GRAVITY_WELL", "Ability_Interdict"}, {"IDC_EDIT_BARRAGE_AREA", "Ability_Barrage"},
    {"IDC_EDIT_HUNT_ENEMIES", "Ability_Hunt"}, {"IDC_EDIT_BOOST_ENGINE_POWER", "Ability_Turbo"},
    {"IDC_EDIT_LURE_FIGHTERS", "Ability_Lure"}, {"IDC_EDIT_MISSILE_JAMMING_FIELD", "Ability_MissileShield"},
    {"IDC_EDIT_LOCK_WINGS", "Ability_SpoilerLock"}, {"IDC_EDIT_ION_CANON_SHOT", "Ability_IonCannonShot"},
    {"IDC_EDIT_DESTROY_PLANET", "Ability_DestroyPlanet"}, {"IDC_EDIT_SENSOR_JAMMING", "Ability_SensorJamming"},
    {"IDC_EDIT_STEALTH", "Ability_Stealth"}, {"IDC_EDIT_LEECH_SHIELDS", "Ability_LeechShields"},
    {"IDC_EDIT_BUZZ_DROIDS", "Ability_BuzzDroids"}, {"IDC_EDIT_SUPER_LASER", "Ability_SuperLaser"},
    {"IDC_EDIT_CLUSTER_BOMB", "Ability_ClusterBomb"}, {"IDC_EDIT_SPACE_LASER_DEFENSE", "Ability_SpaceLaserDefense"},
    {"IDC_EDIT_SPACE_SELF_DESTRUCT", "Ability_SpaceSelfDestruct"}, {"IDC_EDIT_FULL_SALVO", "Ability_FullSalvo"},
    {"IDC_EDIT_DEPLOY_SQUADRON", "DeploySquad"}, {"IDC_EDIT_DROID_ADVISOR", "DroidAdvisor"},
    {"IDC_EDIT_INITIATE_CHAT", "InitiateChat"}, {"IDC_EDIT_SCROLL_UP", "ScrollUp"}, {"IDC_EDIT_SCROLL_DOWN", "ScrollDown"},
    {"IDC_EDIT_SCROLL_LEFT", "ScrollLeft"}, {"IDC_EDIT_SCROLL_RIGHT", "ScrollRight"}, {"IDC_EDIT_CAMERA_RESET", "CameraReset"},
    {"IDC_EDIT_CAMERA_CENTER", "CameraCentre"}, {"IDC_EDIT_CAMERA_HOME", "CameraHome"},
    {"IDC_EDIT_TACTICAL_OVERVIEW", "TacticalOverview"}, {"IDC_EDIT_TETHER_CAMERA", "CameraTether"},
    {"IDC_EDIT_BATTLE_CAM", "MovieMode"}, {"IDC_EDIT_CINEMATIC_PREVIEW", "CinematicView"},
    {"IDC_EDIT_SCREEN_SHOT", "Screenshot"}, {"IDC_EDIT_QUICK_SAVE", "QuickSave"}, {"IDC_EDIT_QUICK_LOAD", "QuickLoad"},
    {"IDC_EDIT_MISSION_HOLOCRON", "MissionHolocron"}, {"IDC_EDIT_TAUNT_ONE", "Taunt1"}, {"IDC_EDIT_TAUNT_TWO", "Taunt2"},
    {"IDC_EDIT_TAUNT_THREE", "Taunt3"}, {"IDC_EDIT_GIVE_CREDITS", "GiveCredits"},
    {"IDC_EDIT_TOGGLE_INTERFACE", "ToggleInterface"}, {"IDC_EDIT_TOGGLE_PLAYER_LIST", "TogglePlayerList"},
    {"IDC_EDIT_LUCKY_SHOT", "Ability_LuckyShot"}, {"IDC_EDIT_CALL_WINGMEN", "Ability_ReplenishWingmen"},
    {"IDC_EDIT_FORCE_CRUSH", "Ability_Telekinesis"}, {"IDC_EDIT_FORCE_PUSH", "Ability_Whirlwind"},
    {"IDC_EDIT_FORCE_LIGHTNING", "Ability_Lightning"}, {"IDC_EDIT_FORCE_CORRUPT", "Ability_AreaConvert"},
    {"IDC_EDIT_FORCE_PROTECT", "Ability_TargetedInvulnerability"}, {"IDC_EDIT_CAPTURE_VEHICLE", "Ability_CaptureVehicle"},
    {"IDC_EDIT_EJECT_VEHICLE_THIEF", "Ability_EjectVehicleThief"}, {"IDC_EDIT_PROTON_BEAM", "Ability_EnergyWeapon"},
    {"IDC_EDIT_SEISMIC_CHARGE", "Ability_HarmonicBomb"}, {"IDC_EDIT_WEAKEN", "Ability_WeakenEnemy"},
    {"IDC_EDIT_INVULNERABILITY", "Ability_Invulnerability"}, {"IDC_EDIT_AOE_STUN", "Ability_AreaStun"},
    {"IDC_EDIT_COMMAND_TURRET", "Ability_TargetedHack"}, {"IDC_EDIT_REPAIR_VEHICLE", "Ability_TargetedRepair"},
    {"IDC_EDIT_FLAME_THROWER", "Ability_FlameThrower"}, {"IDC_EDIT_REDIRECT_FIREPOWER", "Ability_HomeOne"},
    {"IDC_EDIT_LIGHTSABER_THROW", "Ability_SaberThrow"}, {"IDC_EDIT_HERO_CLOAK", "Ability_ForceCloak"},
    {"IDC_EDIT_FORCE_CONFUSE", "Ability_ForceConfuse"}, {"IDC_EDIT_FORCE_SIGHT", "Ability_ForceSight"},
    {"IDC_EDIT_BERSERKER", "Ability_Berserker"}, {"IDC_EDIT_CONTAMINATE", "Ability_RadioactiveContaminate"},
    {"IDC_EDIT_INFECTION", "Ability_Infection"}, {"IDC_EDIT_DRAIN_LIFE", "Ability_DrainLife"},
    {"IDC_EDIT_SUMMON_RANCOR", "Ability_Summon"}, {"IDC_EDIT_BLAST", "Ability_Blast"},
    {"IDC_EDIT_SHIELD_FLARE", "Ability_ShieldFlare"}, {"IDC_EDIT_SONIC_STUN", "Ability_Stun"},
    {"IDC_EDIT_BRIBE", "Ability_TacticalBribe"}, {"IDC_EDIT_ASSAULT", "Ability_FoCFullSalvo"},
    {"IDC_EDIT_SENSOR_JAM", "Ability_FoCSensorJamming"},
    // [port: Gabriel] IDD_PORT_CAMERA_CONTROLS_DIALOG
    {"IDC_EDIT_PORT_PAUSE", "Pause"}, {"IDC_EDIT_PORT_YAW_LEFT", "CameraYawLeft"}, {"IDC_EDIT_PORT_YAW_RIGHT", "CameraYawRight"},
    {"IDC_EDIT_PORT_PITCH_UP", "CameraPitchUp"}, {"IDC_EDIT_PORT_PITCH_DOWN", "CameraPitchDown"},
    {"IDC_EDIT_PORT_ROLL_LEFT", "CameraRollLeft"}, {"IDC_EDIT_PORT_ROLL_RIGHT", "CameraRollRight"},
    {"IDC_EDIT_PORT_SCROLL_UP", "ScrollUp"}, {"IDC_EDIT_PORT_SCROLL_DOWN", "ScrollDown"}, {"IDC_EDIT_PORT_SCROLL_LEFT", "ScrollLeft"},
    {"IDC_EDIT_PORT_SCROLL_RIGHT", "ScrollRight"}, {"IDC_EDIT_PORT_ZOOM_IN", "CameraZoomIn"},
    {"IDC_EDIT_PORT_ZOOM_OUT", "CameraZoomOut"},   {"IDC_EDIT_PORT_GALACTIC_ZOOM_IN", "GalacticMapZoomIn"},
    {"IDC_EDIT_PORT_GALACTIC_ZOOM_OUT", "GalacticMapZoomOut"},
    {"IDC_EDIT_PORT_LEVEL_HORIZON", "CameraLevelHorizon"},
    {"IDC_EDIT_PORT_FOCUS_SELECTION", "CameraFocusSelection"},
    {"IDC_EDIT_PORT_FIGHTER_WING", "SelectFighterWing"},
    {"IDC_EDIT_PORT_BOMBER_WING", "SelectBomberWing"},
    {"IDC_EDIT_PORT_FLEET_CREATE", "FleetGroupCreate"},
    {"IDC_EDIT_PORT_FLEET_UNGROUP", "FleetGroupUngroup"},
    {"IDC_EDIT_PORT_FLEET_LOCK", "FleetGroupLock"},
    {"IDC_EDIT_PORT_FLEET_COHESION", "FleetCohesion"},
};
// [port-text-end]

// The queue modifier list (docs/DECISIONS.md "Camera and controls"): the stored modifier bits and the row's name, retail's
// key names TEXT_KEY_SHIFT / CONTROL / ALT (#45 t08); the table has no "None" [port].
struct QueueModChoice {
    uint8_t mods;
    const char* key;
    const char32_t* english;
};
// [port-text-begin: the keys' stand-ins, and None]
constexpr QueueModChoice kQueueModChoices[] = {
    {kModShift, "TEXT_KEY_SHIFT", U"Shift"}, {kModCtrl, "TEXT_KEY_CONTROL", U"Ctrl"}, {kModAlt, "TEXT_KEY_ALT", U"Alt"}, {0, nullptr, U"None"}};
// [port-text-end]
std::u32string fov_text(float deg) { return ascii32(std::to_string(static_cast<int>(std::lround(deg)))); }
}  // namespace

int32_t keyboard_edit_slot(std::string_view control_id) {
    if (ascii_istarts_with(control_id, "IDC_EDIT_GROUP_") && control_id.size() == std::string_view("IDC_EDIT_GROUP_0_SELECT").size()) {
        const char d = control_id[15];
        if (d >= '0' && d <= '9') return d == '0' ? 9 : d - '1';  // slot 0..8 = groups 1..9, slot 9 = group 0
    }
    for (const EditSlot& e : kEditSlots)
        if (ascii_iequals(control_id, e.edit)) return hotkey_slot(e.slot);
    return -1;
}

void FrontEnd::Keyboard::fill_port_controls(FrontEnd& host, GuiDialog& d, const CameraSettings& s) {
    d.set_items("IDC_PORT_CAMERA_MODE",
                {host.gui_->port_text(U"Current Controls"), host.gui_->port_text(U"Tactical 360"), host.gui_->port_text(U"Classic Retail")},
                static_cast<int32_t>(s.tactical_camera_mode));  // the row = the enum value (#1185)
    d.set_checked("IDC_PORT_CHORD_ORBIT", s.chord_orbit);
    d.enable("IDC_PORT_CHORD_ORBIT", s.tactical_camera_mode == TacticalCameraMode::Tactical360);
    d.set_range("IDC_PORT_GALACTIC_FOV_SLIDER", static_cast<int32_t>(kGalacticFovMinDeg), static_cast<int32_t>(kGalacticFovMaxDeg));
    d.set_range("IDC_PORT_TACTICAL_FOV_SLIDER", static_cast<int32_t>(kTacticalFovMinDeg), static_cast<int32_t>(kTacticalFovMaxDeg));
    d.set_value("IDC_PORT_GALACTIC_FOV_SLIDER", static_cast<int32_t>(std::lround(s.galactic_fov_deg)));
    d.set_value("IDC_PORT_TACTICAL_FOV_SLIDER", static_cast<int32_t>(std::lround(s.tactical_fov_deg)));
    d.set_text("IDC_PORT_GALACTIC_FOV_VALUE", fov_text(s.galactic_fov_deg));
    d.set_text("IDC_PORT_TACTICAL_FOV_VALUE", fov_text(s.tactical_fov_deg));
    std::vector<std::u32string> mods;
    int32_t sel = 0;
    for (const QueueModChoice& q : kQueueModChoices) {
        if (q.mods == s.queue_mods) sel = static_cast<int32_t>(mods.size());
        mods.push_back(text_or_port(host.gui_->text_db(), q.key, q.english));
    }
    d.set_items("IDC_PORT_QUEUE_MODIFIER", std::move(mods), sel);
    use_ui_font(d, {"IDC_PORT_CAMERA_MODE", "IDC_PORT_QUEUE_MODIFIER"});
    d.set_checked("IDC_PORT_SHOW_PATH_LINES", s.show_path_lines);
    d.set_checked("IDC_PORT_FLEET_GROUPS", s.fleet_groups);
    fill_keyboard(host, d);
}

CameraSettings FrontEnd::Keyboard::read_port_controls(FrontEnd& host, const GuiDialog& d) const {
    CameraSettings s = host.p_.camera_settings ? host.p_.camera_settings() : CameraSettings{};
    if (const GuiControl* c = d.get("IDC_PORT_CAMERA_MODE"))
        s.tactical_camera_mode = c->selected == 1   ? TacticalCameraMode::Tactical360
                                 : c->selected == 2 ? TacticalCameraMode::ClassicRetail
                                                    : TacticalCameraMode::CurrentControls;
    if (const GuiControl* c = d.get("IDC_PORT_CHORD_ORBIT")) s.chord_orbit = c->checked;
    if (const GuiControl* c = d.get("IDC_PORT_GALACTIC_FOV_SLIDER")) s.galactic_fov_deg = static_cast<float>(c->value);
    if (const GuiControl* c = d.get("IDC_PORT_TACTICAL_FOV_SLIDER")) s.tactical_fov_deg = static_cast<float>(c->value);
    if (const GuiControl* c = d.get("IDC_PORT_QUEUE_MODIFIER"); c && c->selected >= 0 && static_cast<size_t>(c->selected) < std::size(kQueueModChoices))
        s.queue_mods = kQueueModChoices[c->selected].mods;
    if (const GuiControl* c = d.get("IDC_PORT_SHOW_PATH_LINES")) s.show_path_lines = c->checked;
    if (const GuiControl* c = d.get("IDC_PORT_FLEET_GROUPS")) s.fleet_groups = c->checked;
    return s;
}

void FrontEnd::Keyboard::fill_keyboard(FrontEnd& host, GuiDialog& d) {
    const int32_t page = keyboard_page(d.name());
    const char* radios[5] = {"IDC_KEYBOARD_OPTIONS_1", "IDC_KEYBOARD_OPTIONS_2", "IDC_KEYBOARD_OPTIONS_3",
                             "IDC_KEYBOARD_OPTIONS_4", "IDC_KEYBOARD_OPTIONS_5"};
    if (page >= 0) d.set_checked(radios[page], true);
    for (size_t i = 0; i < d.size(); ++i) {
        GuiControl& c = d[i];
        if (c.type != GuiGadgetType::EditBox) continue;
        const int32_t slot = keyboard_edit_slot(c.id());
        c.read_only = true;
        c.key_capture = slot >= 0;
        c.text = slot >= 0 ? hotkey_label(keys_work_.binding(static_cast<uint16_t>(slot)), host.gui_->text_db()) : std::u32string();
        if (slot < 0) c.enabled = false;
    }
}

void FrontEnd::Keyboard::apply_keys(FrontEnd& host, std::vector<MenuAction>& out) {
    if (host.p_.hotkeys) *host.p_.hotkeys = keys_work_;
    if (host.p_.hotkeys && host.p_.bindings)
        host.p_.hotkeys->apply_to_bindings(*host.p_.bindings, host.p_.camera_settings ? host.p_.camera_settings().tactical_camera_mode
                                                                       : TacticalCameraMode::CurrentControls);
    out.push_back(act(MenuAction::Kind::KeybindingsChanged));
}

void FrontEnd::Keyboard::refill_keys(FrontEnd& host) {
    if (GuiDialog* d = host.gui_->top(); d && (keyboard_page(d->name()) >= 0 || is_port_controls(d->name()))) fill_keyboard(host, *d);
}

void FrontEnd::Keyboard::open(FrontEnd& host, bool controls) {
    keys_work_ = host.p_.hotkeys ? *host.p_.hotkeys : HotkeyTable{};
    host.push(controls ? kPortControlsDialog : kKeyboardPages[0]);
}

void FrontEnd::Keyboard::capture(FrontEnd& host, const InputFrame& raw) {
    // Key capture: a focused IDC_EDIT_* of a keyboard dialog takes the next key (Tab / Esc / modifiers excluded).
    if (GuiDialog* d = host.gui_->top(); d && (keyboard_page(d->name()) >= 0 || is_port_controls(d->name())) && d->focus_index() >= 0) {
        GuiControl& c = (*d)[static_cast<size_t>(d->focus_index())];
        const int32_t slot = c.type == GuiGadgetType::EditBox ? keyboard_edit_slot(c.id()) : -1;
        if (slot >= 0) {
            auto capture_key = [&](uint32_t k) {
                HotkeyBinding b;
                b.key = static_cast<int32_t>(k);
                b.mod = raw.keys_down.test(vk::kControl) ? HotkeyMod::Ctrl
                        : raw.keys_down.test(vk::kAlt)   ? HotkeyMod::Alt
                        : raw.keys_down.test(vk::kShift) ? HotkeyMod::Shift
                                                         : HotkeyMod::None;
                // [port] the port's own controls dialog (no retail counterpart) keeps a way to unbind its keys.
                if (is_port_controls(d->name()) && (k == vk::kBack || k == vk::kDelete) && b.mod == HotkeyMod::None) b = HotkeyBinding{};
                if (const std::vector<uint16_t> cf = keys_work_.conflicts(static_cast<uint16_t>(slot), b); !cf.empty()) {
                    rebind_slot_ = slot;  // TEXT_KEYBIND_WARNING_0 / _1: OK takes the key from the other action
                    rebind_other_ = cf.front();
                    rebind_key_ = b;
                    host.question_ = Question::Rebind;
                    host.push(kQuit);
                    return;
                }
                keys_work_.bind(static_cast<uint16_t>(slot), b);
                fill_keyboard(host, *d);
            };
            bool captured = false;
            const bool wheel_slot = slot == static_cast<int32_t>(hk::kGalacticMapZoomIn) ||
                                    slot == static_cast<int32_t>(hk::kGalacticMapZoomOut);
            if (is_port_controls(d->name()) && wheel_slot && raw.wheel != 0.0f) {
                capture_key(raw.wheel > 0.0f ? vk::kWheelUp : vk::kWheelDown);
                captured = true;
            }
            for (uint32_t k = 1; !captured && k < 256; ++k) {
                // UI5 t09 (legacy docs/re/UI.md §4.3 Capture): every key but Shift / Ctrl / Alt alone binds, Delete and Backspace
                // included (retail has no per-slot clear); Esc is the dialog's cancel event. [port] Tab is a key here
                // (MissionHolocron's default; whether retail's field receives Tab is not settled).
                if (!raw.keys_pressed.test(k) || k == vk::kEscape || k == vk::kShift || k == vk::kControl || k == vk::kAlt ||
                    (k >= 0xA0 && k <= 0xA5))
                    continue;
                capture_key(k);
                break;
            }
        }
    }
}

void FrontEnd::Keyboard::describe_conflict(FrontEnd& host, GuiDialog& d) {
    if (rebind_other_ >= 0 && rebind_slot_ >= 0) {  // UI5 t09 (legacy docs/re/UI.md §4.3 Capture): retail's two lines
        auto action = [&](int32_t slot) {
            const auto s = static_cast<uint16_t>(slot);
            const char* id = hotkey_action_text_id(s);
            return id ? host.text_or(id, hotkey_action_label(s)) : host.gui_->port_text(hotkey_action_label(s));
        };
        const std::u32string key = hotkey_label(rebind_key_, host.gui_->text_db());
        std::u32string line1 = host.text_or("TEXT_KEYBIND_WARNING_0", U"##0 is already assigned to the game command ##1.");
        std::u32string line2 = host.text_or("TEXT_KEYBIND_WARNING_1", U"Do you want to re-assign ##0 to game command ##2?");
        d.set_text("IDC_USER_TEXT_STRING_1", replace_all(replace_all(std::move(line1), U"##0", key), U"##1", action(rebind_other_)));
        d.set_text("IDC_USER_TEXT_STRING_2", replace_all(replace_all(std::move(line2), U"##0", key), U"##2", action(rebind_slot_)));
        d.show("IDC_USER_TEXT_STRING_1", true);
        d.show("IDC_USER_TEXT_STRING_2", true);
    }
}

void FrontEnd::Keyboard::confirm(FrontEnd& host, bool accept) {
    if (accept && rebind_slot_ >= 0) {
        keys_work_.bind(static_cast<uint16_t>(rebind_slot_), rebind_key_);
        refill_keys(host);
    }
    rebind_slot_ = rebind_other_ = -1;
}

bool FrontEnd::Keyboard::handles(std::string_view n) const {
    return keyboard_page(n) >= 0 || is_port_controls(n);
}

void FrontEnd::Keyboard::setup(FrontEnd& host, GuiDialog& d) {
    const std::string_view n = d.name();
    if (is_port_controls(n)) {
        fill_port_controls(host, d, host.p_.camera_settings ? host.p_.camera_settings() : CameraSettings{});
    } else {
        fill_keyboard(host, d);
    }
}

void FrontEnd::Keyboard::event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) {
    const std::string_view n = e.dialog;
    if (e.kind == GuiEvent::Kind::Cancel) {
        if (keyboard_page(n) >= 0) {  // UI5 t09 (legacy docs/re/UI.md §4.3 Capture): a field in capture goes back to its applied key
            if (GuiDialog* d = host.gui_->find(n); d && d->focus_index() >= 0) {
                const GuiControl& c = (*d)[static_cast<size_t>(d->focus_index())];
                const int32_t slot = c.type == GuiGadgetType::EditBox ? keyboard_edit_slot(c.id()) : -1;
                if (slot >= 0) {
                    const auto s = static_cast<uint16_t>(slot);
                    keys_work_.bind(s, host.p_.hotkeys ? host.p_.hotkeys->binding(s) : HotkeyTable{}.binding(s));
                    d->clear_focus();
                    fill_keyboard(host, *d);
                    return;
                }
            }
            host.pop();
            return;
        }
        host.pop();
        return;
    }
    GuiDialog* d = host.gui_->find(n);
    if (e.kind == GuiEvent::Kind::Clicked) {
        const std::string_view c = e.control;
        auto is = [&](std::string_view id) { return ascii_iequals(c, id); };
        if (keyboard_page(n) >= 0 && d) {
            if (is("IDC_APPLY")) {
                apply_keys(host, out);
                host.pop();
            } else if (is("IDC_OK")) {  // Back drops edits. The next open copies the applied table.
                host.pop();
            } else if (is("IDC_RESTORE_DEFAULTS")) {
                keys_work_.reset_defaults();
                fill_keyboard(host, *d);
            }
        } else if (is_port_controls(n) && d) {
            if (is("IDC_BUTTON_ACCEPT")) {
                MenuAction a = act(MenuAction::Kind::ApplyCamera);
                a.camera = read_port_controls(host, *d);
                if (host.p_.hotkeys) *host.p_.hotkeys = keys_work_;
                if (host.p_.hotkeys && host.p_.bindings) host.p_.hotkeys->apply_to_bindings(*host.p_.bindings, a.camera.tactical_camera_mode);
                if (host.p_.bindings) host.p_.bindings->set_queue_mods(a.camera.queue_mods);
                out.push_back(std::move(a));
                out.push_back(act(MenuAction::Kind::KeybindingsChanged));
                host.pop();
            } else if (is("IDC_CANCEL_BUTTON")) {
                host.pop();
            } else if (is("IDC_DEFAULTS_BUTTON")) {
                const HotkeyTable defaults;
                for (const EditSlot& es : kEditSlots) {
                    if (!ascii_istarts_with(es.edit, "IDC_EDIT_PORT_")) continue;
                    const int32_t slot = hotkey_slot(es.slot);
                    if (slot >= 0) keys_work_.bind(static_cast<uint16_t>(slot), defaults.binding(static_cast<uint16_t>(slot)));
                }
                fill_port_controls(host, *d, CameraSettings{});
            }
        }
        return;
    }
    if (!d) return;
    if (is_port_controls(n) && e.kind == GuiEvent::Kind::ValueChanged) {  // [port: Gabriel] FOV value labels
        if (e.control == "IDC_PORT_GALACTIC_FOV_SLIDER") d->set_text("IDC_PORT_GALACTIC_FOV_VALUE", fov_text(static_cast<float>(e.value)));
        if (e.control == "IDC_PORT_TACTICAL_FOV_SLIDER") d->set_text("IDC_PORT_TACTICAL_FOV_VALUE", fov_text(static_cast<float>(e.value)));
    } else if (is_port_controls(n) && e.kind == GuiEvent::Kind::SelectionChanged && e.control == "IDC_PORT_CAMERA_MODE") {
        d->enable("IDC_PORT_CHORD_ORBIT", e.value == 1);
    } else if (keyboard_page(n) >= 0 && e.kind == GuiEvent::Kind::Checked && ascii_istarts_with(e.control, "IDC_KEYBOARD_OPTIONS_")) {
        const int32_t page = e.control.back() - '1';
        if (page >= 0 && page < 5 && !ascii_iequals(n, kKeyboardPages[page])) host.go(kKeyboardPages[page]);
    }
}

}  // namespace alamo::ui
