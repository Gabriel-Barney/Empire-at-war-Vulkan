// the story script's cinematic camera (legacy docs/re/STORY_PRESENTATION_LUA.md §2): key tracks for the eye and the
// look-at target, on the shot clock in mode frames (30 per second, a pause stops them). Set_Cinematic_*_Key writes a hold
// key, Transition_Cinematic_*_Key a start key at the last key position and a blend key `int(30 x seconds)` later (ease
// 0.5 / 0.5), Transition_To_Tactical_Camera a blend to the RTS camera's pose (ease 0.25 / 0.25), Cinematic_Zoom a move along
// the eye-to-target line. Presentation only, data-free and clock-free (the caller passes frames), so the model is covered
// by tests without a window.
#pragma once
#include <cstdint>
#include <functional>
#include <vector>

#include "alamo/game/battle_fx.hpp"  // ObjectFrame, shot_accel
#include "alamo/tactical/geometry.hpp"

namespace alamo {
class ByteWriter;
class ByteReader;
}  // namespace alamo

namespace alamo::game {

// One Set_/Transition_Cinematic_Camera_Key / _Target_Key call as the script gave it (§2.4).
struct ScriptKeyCall {
    tactical::Vec3 base;        // the position argument, resolved when the script called
    int32_t object = -1;        // attach_object (arg 6), -1 none
    float a = 0, b = 0, c = 0;  // x / y / z offset, or distance / pitch / yaw degrees when `euler`
    bool euler = false;         // arg 5 > 0
    bool use_rotation = false;  // arg 7 > 0: the offset in the attached object's rotating frame
    bool animation = false;     // arg 8 > 0 (the muzzle-bone sampling is not drawn: [port] the object's origin)
};

struct ScriptPose {
    tactical::Vec3 eye, target;
};

class ScriptCamera {
public:
    static constexpr int32_t kFps = 30;
    // The attached object's current frame (position + axes) or false (gone: the last good position is used).
    using Resolver = std::function<bool(int32_t object, ObjectFrame& out)>;

    bool active() const { return active_; }
    // Start_Cinematic_Camera: the tracks are cleared and a hold key each at clock 0 on the RTS camera's pose.
    void start(const ScriptPose& rts, uint32_t frame);
    void end();  // End_Cinematic_Camera: the keys go, the RTS camera is the view again
    void set_key(bool camera, const ScriptKeyCall& k, uint32_t frame);
    void transition_key(bool camera, const ScriptKeyCall& k, double seconds, uint32_t frame);
    // Transition_To_Tactical_Camera: from the pose at `frame` to `rts` over `seconds` (the shot clock restarts; the camera
    // stays cinematic until end()); at least one frame.
    void to_tactical(const ScriptPose& rts, double seconds, uint32_t frame, const Resolver& r);
    // Cinematic_Zoom(t, scale): the eye moves along its line to the target to `scale` x the current distance over `t` s.
    void zoom(double seconds, double scale, uint32_t frame, const Resolver& r);
    // Scroll_Camera_To inside the Lua cinematic (0x44c7a0 state 4 -> 0x4aaae0, speed 10): the shot clock restarts and both
    // tracks blend (ease 0.5 / 0.5) from their last key positions to `to` (target) and `to` + (last eye - last target)
    // (eye) over int(distance / 10) frames (at least 1), the distance taken from the last target key. With an object both
    // end keys are attached to it (the eye's offset in world axes).
    void scroll_to(const tactical::Vec3& to, int32_t object, uint32_t frame);
    // The pose at mode frame `frame`.
    ScriptPose pose(uint32_t frame, const Resolver& r) const;
    int32_t clock(uint32_t frame) const { return frame >= start_frame_ ? static_cast<int32_t>(frame - start_frame_) : 0; }
    size_t key_count(bool camera) const { return (camera ? eye_ : look_).size(); }

private:
    struct Key {
        int32_t clock = 0;
        bool blend = false;  // false: hold (a cut at the next key)
        bool attached = false;
        int32_t object = -1;
        tactical::Vec3 base, offset;
        bool use_rotation = false;
        float ease_out = 0.5f, ease_in = 0.5f;
    };
    static tactical::Vec3 offset_of(const ScriptKeyCall& k);
    tactical::Vec3 position(const Key& k, const Resolver& r, int track) const;
    tactical::Vec3 evaluate(const std::vector<Key>& keys, int track, int32_t clock, const Resolver& r) const;
    static void insert(std::vector<Key>& keys, const Key& k);
    static Key key_from(const ScriptKeyCall& k, int32_t clock);

    bool active_ = false;
    uint32_t start_frame_ = 0;
    std::vector<Key> eye_, look_;
    mutable tactical::Vec3 last_good_[2];  // per track: the last position an attached key resolved to (the object is gone)
    tactical::Vec3 last_key_[2];           // per track: the "last key position" later Transition keys start from
};

// The script fade (legacy docs/re/STORY_PRESENTATION_LUA.md §1.2) on the render clock (seconds): black only, linear.
class ScreenFade {
public:
    void fade_out(double seconds, double now) { begin(Mode::Out, seconds, now); }  // clear -> black over `seconds`; stays black
    void fade_in(double seconds, double now) { begin(Mode::In, seconds, now); }    // snaps to black, then clears over `seconds`
    void on() { mode_ = Mode::Black; }
    void off() { mode_ = Mode::Clear; }
    void clear() { mode_ = Mode::Clear; }  // the mode ended (§1.5)
    float alpha(double now) const;         // 0 clear .. 1 black
    bool active() const { return mode_ != Mode::Clear; }
    // #1014 (retail saves its cinematic overlay with the game, 0x44c120 / 0x44b770 [H]): the mode and the fade's start
    // relative to `now` (the render clock at the save / at the load). read() refuses a bad mode or a non-finite time and
    // then leaves the fade as it was.
    void write(ByteWriter& w, double now) const;
    bool read(ByteReader& r, double now);

private:
    enum class Mode : uint8_t { Clear, Out, In, Black };
    void begin(Mode m, double seconds, double now);
    Mode mode_ = Mode::Clear;
    double start_ = 0.0, seconds_ = 0.0;
};

// The script letterbox (§1.4): bars of Letterbox_Height x level; the first bar-in hides the HUD until the bars are gone.
class ScreenLetterbox {
public:
    void bar_in(double seconds, double now);
    void bar_out(double seconds, double now);
    void on();
    void off();
    void clear() { off(); }
    float level(double now) const;
    bool hud_hidden() const { return hud_hidden_; }
    void update(double now);  // finishes a bar-out: the HUD shows again
    // #1014: the bars' animation (its start relative to `now`, the overlay clock at the save / at the load) and the HUD
    // flag. read() refuses a level outside 0..1 or a non-finite time and then leaves the bars as they were.
    void write(ByteWriter& w, double now) const;
    bool read(ByteReader& r, double now);

private:
    float from_ = 0.0f, to_ = 0.0f;
    double t0_ = 0.0, seconds_ = 0.0;
    bool hud_hidden_ = false;
};

// The overlay update's clock (0x44bc90): render seconds, except that the letterbox, the RTS camera scroll and the yaw
// rotation stand still while a modal GUI dialog has focus (the DAT_140a78510 +0x98 test); the fade runs on regardless.
class OverlayClock {
public:
    void advance(double wall, bool modal) {
        if (started_ && !modal && wall > last_) now_ += wall - last_;
        last_ = wall;
        started_ = true;
        frozen_ = modal;
    }
    double now() const { return now_; }
    bool frozen() const { return frozen_; }

private:
    double now_ = 0.0, last_ = 0.0;
    bool started_ = false, frozen_ = false;
};

// Rotate_Camera_To's yaw delta (0x44c020): the target clamped to +-360 and a negative one raised by 360, minus the
// current yaw; `shortest` (dir, default true) keeps it when |delta| < 180, false keeps it when |delta| > 180, else it is
// taken the other way round (+-360). |delta| = 180 stays as it is.
float rotate_to_delta(float target_deg, float yaw_deg, bool shortest);

// SCROLL_CAMERA (STORY_PRESENTATION_REWARDS 5.15; 0x44a1a0 start, 0x44a3f0 mover): from the camera's point towards the
// target at 0.8 x the distance per second (170 when the distance is 0) on the mode's game seconds, straight; it snaps to
// the target once 5 units or less are left. [port] Only the mover's normal path: the galactic transition states 2 / 3
// (a timed fly with a fade-out) are not ported.
class RewardScroll {
public:
    void start(const tactical::Vec3& from, const tactical::Vec3& to, double t);
    // Advances to game time `t`; the point to put the camera at. False when no scroll runs.
    bool step(double t, tactical::Vec3& out);
    bool active() const { return active_; }
    void clear() { active_ = false; }

private:
    tactical::Vec3 pos_, to_, dir_;
    float remaining_ = 0.0f, speed_ = 0.0f;
    double last_ = 0.0;
    bool active_ = false;
};

// The z raise of an attached key's object (0x49d640): the type's Ranged_Target_Z_Adjust (`type_value`, null = unset:
// 6.0) for an object with a render model; a model-less object is its position + offset.
inline float attach_z_adjust(bool has_model, const float* type_value) { return has_model ? (type_value ? *type_value : 6.0f) : 0.0f; }

}  // namespace alamo::game
