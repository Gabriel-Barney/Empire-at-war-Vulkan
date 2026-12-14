// OI host (alamo_game): the main-menu attract demo controller - the owner of the audio attract-mode flag (legacy docs/re/AUDIO.md §1.6:
// 3D voices silent, no battle mode music while the demo runs; the menu theme plays) and of the demo's idle pause.
//
// legacy docs/re/MAIN_MENU_BACKGROUND.md §3 (the original controller 0x22bc0 / 0x22f10 / 0x22c50 / 0x22bf0) [H]:
//   * menu_opened(): every time the main menu opens with Main_Menu_Demo_Attract_Mode set - not running: arm and Start
//     the first map at once; running: the map-cycle check (0x235f0).
//   * the first load shows entry zero (retail FotR Test 1.5.1, #1534). Later loads advance modulo the list size.
//   * input never stops the demo (it runs under the main menu and every sub-dialog); input only refreshes the idle
//     clock. Demo_Attract_Start_Timeout_Seconds is the idle PAUSE threshold: idle longer than it -> the tactical pause
//     (idle_paused()), the next input resumes.
//   * map cycling while running and not idle-paused, once now - map start > Demo_Attract_Map_Cycle_Delay_Seconds[index]
//     (120 s when the list is shorter than the map list): with no dialog open at once; with the main menu open after
//     8 s idle, with another dialog open after 20 s idle (and the window active).
//   * stop(): a real game starts, credits, exit, the menu closes.
// Wall time only: never part of the sim (the demo session itself is an ordinary deterministic session).
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace alamo::data {
struct GameConstants;
}

namespace alamo::game {

struct AttractConfig {
    bool enabled = false;                // Main_Menu_Demo_Attract_Mode
    double start_timeout_s = 3600.0;     // Demo_Attract_Start_Timeout_Seconds
    std::vector<std::string> maps;       // Demo_Attract_Maps, ".ted" stripped
    std::vector<double> cycle_delay_s;   // Demo_Attract_Map_Cycle_Delay_Seconds (per map; 120 s past its end)
};
// Reads the four GameConstants fields (comma / whitespace lists). Missing fields keep the defaults above.
AttractConfig load_attract_config(const data::GameConstants& gc);

// EaW data (Demo_Attract_Maps = Front_end_demo_attract.rec, GameData\Recordings; Gabriel 2026-10-28 "EaW main-menu attract
// demo"): a .rec entry is NOT replayed - only its map is read and the same live AI-vs-AI demo runs on it. [port] header
// scan (no layout spec): the first NUL-terminated ASCII run in the first 8 KB that contains ".\Data\Art\Maps\" and ends in
// ".ted" (case-insensitive; the path starts at that prefix - the EaW file has printable header bytes right before it). Returns the map name without folder and extension ("Front_end_demo_attract"), ""
// when there is none.
std::string attract_rec_map(std::span<const uint8_t> bytes);
// True for a Demo_Attract_Maps entry naming a recording (".rec", case-insensitive).
bool is_attract_recording(const std::string& entry);

// The attract demo camera's counts (playtest 3 t14): per rendered demo frame, how often the followed hull / the hulls near
// the look-at point are seen nose-on or tail-on, and the longest run of such frames of the followed hull. Presentation only.
struct DemoCamStats {
    uint32_t frames = 0, target_nose_on = 0, run = 0, longest_run = 0, hulls = 0, hulls_nose_on = 0;
};

// --- the demo's camera (presentation only, wall time; never part of the sim) ---
// The original films the demo with the in-game cinematic ("interesting object") camera: a code-driven camera, not data (the
// demo map holds no camera keys, Demo_Attract_Controller.lua only reveals the map and sends the fleets to the story zones;
// the shot logic is untraced, legacy docs/re/MAIN_MENU_BACKGROUND.md §3.1 step 8). [M] stand-in (Playtest 3 t14, hulls seen nose-on):
// shots of `shot_seconds` on the next live combat unit; the camera keeps a SIDE view of the followed hull - its view
// direction stays within `swing_deg` of perpendicular to the hull's facing (turn rate limited), so a nose-on or tail-on
// view never lasts. Yaw convention of ui::TacticalCameraController: degrees about +Z, 0 = looking north (+Y), positive
// clockwise from above, horizontal view direction (sin yaw, cos yaw); facing = the hull's nose (snapshot facing).
struct DemoCameraTuning {
    double shot_seconds = 8.0;          // [M] kept from the first stand-in
    float pitch_deg = 35.0f;            // [M] below the tactical 50: more profile than plan view
    float swing_deg = 18.0f;            // [M] slow orbit amplitude around the side view
    float swing_period_s = 14.0f;       // [M]
    float max_turn_deg_per_s = 25.0f;   // [M] how fast the yaw follows a turning hull
};
float demo_wrap_deg(float deg);  // to (-180, 180]
// mcx4 (tac2 handover; MCX4_T11_T12_RE_ANSWERS §C2, scorer 0x520df0 under Start_Interesting_Object_Cinematic 0x2cd930):
// the interesting-object pick. Each candidate's seven features are normalised to [0, 1] by their minimum and maximum
// over the candidates (0 when all are equal); score = sum of weight x normalised feature; the highest score wins (the
// first in candidate order on a tie). Returns features.size() when there is no candidate. [M] the feature names.
struct SaliencyWeights {
    float size = 1.0f, power = 1.0f, x = 0.5f, y = 0.5f, health = 1.0f, targets = 1.5f, speed = 1.0f;  // FoC values
};
struct SaliencyFeatures {
    float size = 0.0f;     // squared model extent
    float power = 0.0f;    // combat power
    float x = 0.0f, y = 0.0f;
    float health = 0.0f;
    float targets = 0.0f;  // objects targeting it
    float speed = 0.0f;    // distance moved since the last sample
};
// Count over the full source list before either camera filters its final candidates.
class SaliencyTargets {
public:
    enum class SelfTargets { Count, Exclude };
    explicit SaliencyTargets(SelfTargets policy) : policy_(policy) {}
    // Count every source, even if it is filtered out of the shot. Preserve source order for ties.
    template<class Object, class Target, class Eligible>
    std::vector<const Object*> candidates(const std::vector<const Object*>& sources, Target target, Eligible eligible) {
        incoming_.clear();
        std::vector<const Object*> result;
        for (const Object* object : sources) {
            observe(object->id, target(object->id));
            if (eligible(*object)) result.push_back(object);
        }
        return result;
    }
    template<class Object, class Target>
    std::vector<const Object*> demo_candidates(const std::vector<const Object*>& sources, Target target, int32_t previous) {
        return candidates(sources, target, [&](const Object& o) { return sources.size() == 1 || o.id != previous; });
    }
    // Both camera modes read the same snapshot fields but measure size differently.
    SaliencyFeatures features(const auto& object, float size, float power, float speed) const {
        return {size, power, object.position.x, object.position.y, object.health, count(object.id), speed};
    }
    float count(int32_t id) const {
        const auto it = incoming_.find(id);
        return it == incoming_.end() ? 0.0f : static_cast<float>(it->second);
    }

private:
    void observe(int32_t source, int32_t target) {
        if (policy_ == SelfTargets::Count || source != target) ++incoming_[target];
    }
    SelfTargets policy_;
    std::unordered_map<int32_t, size_t> incoming_;
};

SaliencyWeights load_saliency_weights(const data::GameConstants& gc);  // GameConstants Saliency_*; missing: the defaults
size_t saliency_pick(std::span<const SaliencyFeatures> features, const SaliencyWeights& w);
// |cos| of the angle between the camera's horizontal view direction and the hull's facing (x, y): 1 = nose-on or tail-on,
// 0 = broadside. 0 for a vertical facing (no horizontal direction).
float demo_view_alignment(float yaw_deg, float facing_x, float facing_y);
// The camera yaw that looks along the hull's broadside (view direction perpendicular to the facing), the one of the two
// sides nearest `from_yaw_deg`. A vertical facing keeps `from_yaw_deg`.
float demo_side_yaw_deg(float facing_x, float facing_y, float from_yaw_deg);
// One frame of a shot: the yaw `dt` seconds after `current_yaw_deg`, heading for the side view of the facing plus the slow
// swing at shot time `shot_t`, at most max_turn_deg_per_s * dt. Pure.
float demo_shot_yaw_deg(float current_yaw_deg, float facing_x, float facing_y, float shot_t, float dt, const DemoCameraTuning& t = {});

class AttractController {
public:
    enum class Request : uint8_t { None, Start, Next };
    // Which dialogs are open this frame (the cycle's idle threshold).
    enum class Dialogs : uint8_t { None, MainMenu, Other };
    explicit AttractController(AttractConfig cfg = {}) : cfg_(std::move(cfg)) {}
    void set_config(AttractConfig cfg) { cfg_ = std::move(cfg); }
    const AttractConfig& config() const { return cfg_; }

    // The main menu opened (0xc58e0 step 3): Start when enabled (or `force`, the --attract option) and not running, else
    // the cycle check. Disabled / no maps: None.
    Request menu_opened(double now, bool force = false);
    // Once per frame while armed: `input` = any key / button / wheel / mouse motion this frame, `window_active` = the
    // window has the focus. Returns Next when the map cycles.
    Request update(double now, bool input, Dialogs dialogs, bool window_active = true);
    // A finished demo can advance before its timer expires when the menu is idle.
    Request finished(double now, Dialogs dialogs);
    // Track input while a map switch has already been scheduled.
    void update_idle(double now, bool input);
    // Ends the demo (and disarms).
    void stop();
    bool running() const { return running_; }
    bool armed() const { return armed_; }
    // Idle longer than Start_Timeout: the demo's tactical pause (rendering continues).
    bool idle_paused() const { return paused_; }
    size_t map_index() const { return index_; }
    const std::string& map() const;
    double cycle_delay() const;  // of the current map (120 s past the end of the delay list)
    uint64_t starts() const { return starts_; }

private:
    Request start(double now);
    bool cycle_due(double now, Dialogs dialogs, bool window_active, bool finished = false) const;
    AttractConfig cfg_;
    bool running_ = false, armed_ = false, paused_ = false;
    double last_input_ = 0.0, started_at_ = 0.0;
    size_t index_ = 0;
    uint64_t starts_ = 0;
};

}  // namespace alamo::game
