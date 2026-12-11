#include "alamo/ui/hud_input.hpp"

#include <algorithm>

namespace alamo::ui {

void InputRouter::route(const InputFrame& raw, const RouteHooks& h, RoutedInput& out) {
    out.world = raw;
    out.world.buttons_cancelled = 0;
    out.world.chord_orbit_active = false;
    out.world.chord_dx = 0;
    out.world.chord_dy = 0;
    out.hud.clear();
    out.chord_just_promoted = false;
    out.chord_cancelled_world = false;
    out.chord_dx = 0;
    out.chord_dy = 0;

    const int32_t frame_dx = raw.has_raw_delta ? raw.raw_dx : (have_prev_mouse_ ? raw.mouse_x - prev_mouse_x_ : 0);
    const int32_t frame_dy = raw.has_raw_delta ? raw.raw_dy : (have_prev_mouse_ ? raw.mouse_y - prev_mouse_y_ : 0);
    prev_mouse_x_ = raw.mouse_x;
    prev_mouse_y_ = raw.mouse_y;
    have_prev_mouse_ = true;

    const bool overlay = h.overlay_active && h.overlay_active();
    const bool targeting = h.targeting_active && h.targeting_active();
    const bool focus = h.dialog_focus && h.dialog_focus();
    const int32_t x = raw.mouse_x, y = raw.mouse_y;
    const int32_t under = (!overlay && !targeting && h.hud_hit && raw.mouse_inside) ? h.hud_hit(x, y) : -1;
    out.hover_component = under;

    constexpr size_t kL = static_cast<size_t>(Button::Left);
    constexpr size_t kR = static_cast<size_t>(Button::Right);
    const uint8_t bit_l = button_bit(Button::Left);
    const uint8_t bit_r = button_bit(Button::Right);
    const uint8_t lr_mask = static_cast<uint8_t>(bit_l | bit_r);

    const bool was_down_l = (prev_down_ & bit_l) != 0;
    const bool was_down_r = (prev_down_ & bit_r) != 0;
    const bool now_down_l = (raw.buttons_down & bit_l) != 0;
    const bool now_down_r = (raw.buttons_down & bit_r) != 0;
    const bool pressed_l = (raw.buttons_pressed & bit_l) != 0 || (now_down_l && !was_down_l);
    const bool pressed_r = (raw.buttons_pressed & bit_r) != 0 || (now_down_r && !was_down_r);
    const bool released_l = (raw.buttons_released & bit_l) != 0 || (was_down_l && !now_down_l);
    const bool released_r = (raw.buttons_released & bit_r) != 0 || (was_down_r && !now_down_r);

    // Track chord phase transitions when already inside OrbitActive or ChordDraining before normal button routing.
    bool consume_lr = false;
    if (chord_phase_ == ChordPhase::OrbitActive) {
        consume_lr = true;
        const bool keep_orbit = h.chord_orbit_enabled && !overlay && !targeting && !focus &&
                                now_down_l && now_down_r && !released_l && !released_r;
        if (keep_orbit) {
            out.world.chord_orbit_active = true;
            out.world.chord_dx = frame_dx;
            out.world.chord_dy = frame_dy;
            out.chord_dx = frame_dx;
            out.chord_dy = frame_dy;
        } else if (!now_down_l && !now_down_r) {
            chord_phase_ = ChordPhase::Idle;
            owner_[kL] = owner_[kR] = PointerTarget::None;
            press_component_[kL] = press_component_[kR] = -1;
        } else {
            chord_phase_ = ChordPhase::ChordDraining;
        }
    } else if (chord_phase_ == ChordPhase::ChordDraining) {
        consume_lr = true;
        if (!now_down_l && !now_down_r && !pressed_l && !pressed_r) {
            chord_phase_ = ChordPhase::Idle;
            owner_[kL] = owner_[kR] = PointerTarget::None;
            press_component_[kL] = press_component_[kR] = -1;
        }
    }

    uint8_t world_down = 0, world_pressed = 0, world_released = 0;
    for (size_t i = 0; i < kButtonCount; ++i) {
        const auto b = static_cast<Button>(i);
        if (consume_lr && (b == Button::Left || b == Button::Right)) continue;
        const uint8_t bit = button_bit(b);
        const bool was_down = (prev_down_ & bit) != 0;
        const bool now_down = (raw.buttons_down & bit) != 0;
        const bool pressed = (raw.buttons_pressed & bit) != 0 || (now_down && !was_down);
        const bool released = (raw.buttons_released & bit) != 0 || (was_down && !now_down);
        if (pressed) {
            PointerTarget t = PointerTarget::World;
            if (overlay) t = PointerTarget::Overlay;
            else if (targeting) t = PointerTarget::Targeting;
            else if (h.dialog_hit && h.dialog_hit(x, y)) t = PointerTarget::Dialog;
            else if (b == Button::Left && h.chat_hit && h.chat_hit(x, y)) t = PointerTarget::Chat;
            else if (b != Button::Middle && under >= 0 && (!h.hud_takes || h.hud_takes(under, b))) t = PointerTarget::Hud;
            owner_[i] = t;
            press_component_[i] = t == PointerTarget::Hud ? under : -1;
            if (t == PointerTarget::Hud) out.hud.push_back({HudPointerEvent::Kind::Press, b, under, x, y});
        }
        const PointerTarget own = owner_[i];
        if (own == PointerTarget::World) {
            if (now_down) world_down |= bit;
            if (pressed) world_pressed |= bit;
            if (released) world_released |= bit;
        }
        if (released) {
            if (own == PointerTarget::Hud) {
                out.hud.push_back({HudPointerEvent::Kind::Release, b, under, x, y});
                if (under >= 0 && under == press_component_[i])
                    out.hud.push_back({HudPointerEvent::Kind::Click, b, under, x, y});
            } else if (own == PointerTarget::World && b != Button::Middle && under >= 0) {
                // The HUD hears the release too, never as a click (it did not own the press) [port: the original
                // skips this while a drag-select box is active; a lone release is a no-op for HUD components].
                out.hud.push_back({HudPointerEvent::Kind::Release, b, under, x, y});
            }
            if (!now_down) {
                owner_[i] = PointerTarget::None;
                press_component_[i] = -1;
            }
        }
    }

    // Chord promotion check from Idle: both LMB + RMB down and owned by PointerTarget::World,
    // with any previously held button still pending (not already committed).
    if (!consume_lr && h.chord_orbit_enabled && !overlay && !targeting && !focus &&
        now_down_l && now_down_r && owner_[kL] == PointerTarget::World && owner_[kR] == PointerTarget::World) {
        bool eligible = true;
        if (was_down_l && !was_down_r && h.chord_first_eligible) eligible = h.chord_first_eligible(Button::Left);
        else if (was_down_r && !was_down_l && h.chord_first_eligible) eligible = h.chord_first_eligible(Button::Right);
        if (eligible) {
            chord_phase_ = ChordPhase::OrbitActive;
            out.chord_just_promoted = true;
            out.chord_cancelled_world = true;
            world_down = static_cast<uint8_t>(world_down & ~lr_mask);
            world_pressed = static_cast<uint8_t>(world_pressed & ~lr_mask);
            world_released = static_cast<uint8_t>(world_released & ~lr_mask);
            out.world.buttons_cancelled = static_cast<uint8_t>(out.world.buttons_cancelled | lr_mask);
            out.world.chord_orbit_active = true;
            out.world.chord_dx = 0;
            out.world.chord_dy = 0;
            std::erase_if(out.hud, [](const HudPointerEvent& ev) {
                return ev.button == Button::Left || ev.button == Button::Right;
            });
        }
    }

    out.world.buttons_down = world_down;
    out.world.buttons_pressed = world_pressed;
    out.world.buttons_released = world_released;
    out.owner = owner_;
    out.chord_phase = chord_phase_;
    prev_down_ = raw.buttons_down;

    // Wheel: dialogs while focused, overlay, targeting, else the world (the HUD never takes it).
    out.wheel_target = PointerTarget::None;
    if (raw.wheel != 0.0f) {
        out.wheel_target = focus ? PointerTarget::Dialog
                           : overlay ? PointerTarget::Overlay
                           : targeting ? PointerTarget::Targeting
                                       : PointerTarget::World;
    }
    if (out.wheel_target != PointerTarget::World) out.world.wheel = 0.0f;
    // Keys: only dialogs while one has focus. #1525: keys held while a dialog had focus (e.g. Escape closing the
    // pause menu while still held on the next frame) stay suppressed from the world until released so InputState does
    // not synthesize a fresh rising edge when focus returns to the world.
    out.keys_to_world = !focus;
    if (focus) {
        for (size_t i = 0; i < 4; ++i) dialog_keys_.w[i] |= raw.keys_down.w[i] | raw.keys_pressed.w[i];
        out.world.keys_down = {};
        out.world.keys_pressed = {};
    } else {
        for (size_t i = 0; i < 4; ++i) {
            dialog_keys_.w[i] &= raw.keys_down.w[i] & ~raw.keys_pressed.w[i];
            out.world.keys_down.w[i] &= ~dialog_keys_.w[i];
            out.world.keys_pressed.w[i] &= ~dialog_keys_.w[i];
        }
    }
}

}  // namespace alamo::ui
