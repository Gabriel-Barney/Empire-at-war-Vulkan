// #1511 the tactical targeting module (alamo_game): owns a world pick from its begin to its end and returns what the
// host must do - the commands to submit, the sound cues to play and the overlay to draw. `App` forwards input and the
// battle read view, then submits what comes back; the pick rules live here. It grows from the world picks of #804
// (pick_mode.hpp, kept as the one-pick-at-a-time state underneath).
//
// #1512 update_world routes one world click. A drop or beacon consumes either button, while a strike or
// space aim lets a right cancel through to orders. Drop availability is rechecked even while world input
// is blocked. The mode supplies point tests and the host applies sounds, commands and radar events.
//
// The land strike picks (cu9g t03, HUD_GAPS §9.4 - §9.6; #717):
//   begin     the strike's toggle (b_special_weapon / hotkey 22 for the bombing run 0x2e7950, pb_switch for the
//             bombardment 0x2e7bc0): off -> on ends the running pick silently and plays the striking type's
//             SFXEvent_Bomb_Run_Select_Target (the bomber type; the bombarding ship type, retail's +0x1360 read);
//             on -> off cancels.
//   readiness each frame first: the bombing run ends silently once it is not ready (space, controls locked, no run
//             available, 0x312570's `ready`), the bombardment once its switch is gone (space, bombardment_shown 0x528a10).
//   validity  the ground point under the cursor (re-intersected on the terrain height) against the battle read view
//             (bombing_run_target_valid / bombardment_target_valid 0x528a70).
//   confirm   a left click on a valid point: command 28 BombingRun / 54 PlanetaryBombard at the point, the striking type's
//             SFXEvent_Bomb_Run_Incoming / SFXEvent_Bombard_Incoming (0x5295f0, only from this click); the pick ends.
//   refuse    a left click on an invalid ground point: the GUI negative SFX, the pick stays on (off the ground: silent).
//   cancel    a right click (not the release after a right double press), Esc or the toggle: the local faction's
//             SFXEvent_Bombing_Run_Cancelled / SFXEvent_Bombard_Cancelled; the pick ends (the right click still reaches
//             the world as an order).
//   overlay   while on, the blob under the cursor: the faction's Bombing_Run / Bombardment shadow blob material and size
//             (bombing_run_style / bombardment_style), [M] green valid / red invalid (HUD_GAPS §9.5).
//
// Presentation and command submission only: the battle is read through sim::BattleReadView between ticks; nothing here
// writes sim state. The commands are the ones the host sent before the module.
#pragma once
#ifdef ALAMO_GAME_HAVE_CONTROLS
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/core/galaxy.hpp"
#include "alamo/game/command_admission.hpp"
#include "alamo/game/pick_mode.hpp"
#include "alamo/game/world_pick.hpp"
#include "alamo/ui/hud_buttons.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/tactical/geometry.hpp"

namespace alamo::galactic {
struct FactionRules;
}
namespace alamo::sim {
class BattleReadView;
}

namespace alamo::game {

// A sound the host plays for a pick.
struct TargetingCue {
    enum class Kind : uint8_t {
        TypeSfx,     // the SFX event named by `type`'s tag `tag` (GameAudioHost::ui), 2D
        FactionSfx,  // the local faction's tag `tag` (GameAudioHost::faction_sfx)
        Negative,    // the GUI negative feedback (GameAudioHost::negative_feedback)
    };
    Kind kind = Kind::Negative;
    objects::TypeIndex type = objects::kNone;
    std::string_view tag;
    bool operator==(const TargetingCue&) const = default;
};

// A ground blob the battle view draws (render::JamBlob's fields; the host copies it over).
struct TargetBlob {
    Vec3 center{};
    float half_size = 0.0f;
    std::string material;
    float color[4] = {1, 1, 1, 1};
};

// #1824: a model shown at the cursor while a reserve is dragged onto the map.
struct DropUnit {
    objects::TypeIndex type = objects::kNone;
    int32_t owner = -1;
    Vec3 position{};
    float yaw_deg = 0.0f;
    float light[3] = {1, 1, 1};
};

class PreviewQueryChannel;

// What the host knows of the battle this frame.
struct TargetingContext {
    const sim::BattleReadView* view = nullptr;  // null: use `published` when present, else no battle
    const PublishedPickView* published = nullptr;  // #1934: immutable published battle facts (zero live sim reads)
    int32_t player = -1;                        // the local player
    bool space = false;
    bool controls_locked = false;                       // the story's control lock
    const galactic::FactionRules* faction = nullptr;    // the local faction (blob styles); null: no blob
    const objects::GameObjectTypes* types = nullptr;    // null: no drop models
    std::function<bool(float, float)> fog_visible;      // #1934: published FOW check (true = visible / not fogged)
    std::function<bool(float, float, uint32_t)> passable_at;  // #1934: published land passability check
    PreviewQueryChannel* preview_channel = nullptr;
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
};

// One frame's world input for the running pick.
struct TargetingInput {
    tactical::Ray ray{};  // the pick ray under the cursor
    PickClick click = PickClick::None;
    std::function<float(float, float)> ground_height;  // land terrain height; empty: no ground (no strike point)
    bool world_blocked = false;                         // a linked battle's input block: no world input this frame
    uint32_t released_reserve = 0;                     // a HUD-owned drag ended, without a world click
};

struct SpaceAim {
    objects::ObjectId id = objects::kNoObjectId;
    float ready = 0;
    int32_t pointer = 0;
    bool station = false;
};

// Queries requiring the live tactical mode, cursor hit test or game data. Called only for the active pick.
struct TargetingQueries {
    std::function<std::optional<Vec3>(objects::ObjectId)> position;
    std::function<SpaceAim()> aim;
    std::function<uint32_t()> pick_target;
    std::function<bool(objects::ObjectId, objects::ObjectId)> can_target;
    std::function<bool(objects::ObjectId, float, float)> drop_ok;
    std::function<float(uint32_t, float, float)> drop_half_size;
    std::function<bool(uint32_t)> has_move_sfx;
    ui::Rgba8 good{}, bad{};
};

// What the host does after a call.
struct TargetingResult {
    std::vector<commands::EventData> commands;  // submit in order
    std::vector<TargetingCue> cues;             // play in order
    bool click_used = false;  // right cancellation also consumes the click for a drop or beacon
    bool placement_click = false;  // suppress reticle orders and sell/palette actions
    bool dropped = false, drop_refused = false;
    std::optional<Vec3> beacon;
};

class TacticalTargeting {
public:
    // Read-only state for the host HUD and cursor.
    const WorldPicks& picks() const { return picks_; }
    void begin_ability(const ui::HudAction& action) { picks_.begin_ability(action); }
    void pause() {
        picks_.pause();
        rings_.clear();
    }
    bool update_ability(const ui::InputState& input, const ui::Bindings& keys, const ui::OrderContext& orders,
                        bool blocked, std::vector<commands::EventData>& commands);
    const std::vector<TargetBlob>& rings() const { return rings_; }

    TargetingResult begin_drop(const TargetingContext& ctx, uint32_t unit);
    static bool beacon_ready(double elapsed, float delay) { return elapsed >= static_cast<double>(delay); }
    TargetingResult toggle_beacon(const TargetingContext& ctx, double elapsed, float delay);
    void toggle_aim(const TargetingContext& ctx, SpaceAim aim, bool hotkey);
    TargetingResult update_world(const TargetingContext& ctx, const TargetingInput& in, const TargetingQueries& q);
    const std::optional<TargetBlob>& drop_blob() const { return drop_blob_; }
    const std::vector<DropUnit>& drop_units() const { return drop_units_; }
    bool drop_valid() const { return picks_.is(WorldPick::Reinforcement) && drop_valid_; }

    // A strike's toggle (`strike` = BombingRun or Bombardment; anything else does nothing).
    TargetingResult toggle_strike(WorldPick strike, const TargetingContext& ctx);
    // Esc: ends a reinforcement, beacon, bombing-run or bombardment pick (WorldPicks::escape); a strike plays its cancel.
    // `ended` (optional) gets the pick that was ended (None when Esc did not go to a pick).
    TargetingResult escape(WorldPick* ended = nullptr);
    // One frame of the strike picks: the readiness check, then (unless the world is blocked) the click and the blob.
    TargetingResult update_strike(const TargetingContext& ctx, const TargetingInput& in);
    // Ends every pick and clears the overlay (a new battle).
    void reset();

    // The strike blob of the last update (none: no strike pick, no ground point under the cursor or no style).
    const std::optional<TargetBlob>& strike_blob() const { return strike_blob_; }

private:
    TargetingResult update_drop(const TargetingContext& ctx, const TargetingInput& in, const TargetingQueries& q);
    void preview_ability(const TargetingContext& ctx, const TargetingInput& in, const TargetingQueries& q);
    std::vector<TargetBlob> rings_;
    std::optional<TargetBlob> drop_blob_;
    std::vector<DropUnit> drop_units_;
    bool drop_valid_ = false;
    WorldPicks picks_;
    std::optional<TargetBlob> strike_blob_;
};

// #1916 (07): pure fleet formation preview slot computed from copied PublishedPickView facts (no live sim reads,
// preserves fleet locks without restoring retired persistent Fleet Groups UI #1773).
struct FormationPreviewSlot {
    uint32_t unit_id = 0;
    Vec3 position{};
    float facing_rad = 0.0f;
    bool locked = false;
};

// Computes pure formation preview destinations for `selection` at `destination` / `facing_rad` from copied unit and
// formation facts (using `displayed_poses` when provided so previews match the displayed battle view).
std::vector<FormationPreviewSlot> compute_formation_preview(const PublishedPickView& view,
                                                            std::span<const DisplayedPose> displayed_poses,
                                                            std::span<const uint32_t> selection, Vec3 destination,
                                                            std::optional<float> facing_rad = std::nullopt);

// #1916 (07): tagged async preview query channel that coalesces ONLY superseded queries of the same kind and discards
// outdated replies by tag, session generation, or mode instance.
enum class PreviewKind : uint8_t {
    FormationMove = 0,
    DragMove = 1,
    ReinforcementDrop = 2,
    BuildPlacement = 3,
    TargetCheck = 4,
};

struct PreviewQuery {
    uint64_t tag = 0;
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    PreviewKind kind = PreviewKind::FormationMove;
    uint32_t subject_id = 0;
    std::optional<StableObjectRef> target_ref;
    Vec3 point{};
    std::optional<float> facing_rad;
    std::vector<uint32_t> selection;
};

struct PreviewReply {
    uint64_t tag = 0;
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    PreviewKind kind = PreviewKind::FormationMove;
    bool valid = false;
    bool target_missing = false;
    Vec3 point{};
    std::vector<FormationPreviewSlot> formation_slots;
};

struct PreviewChannelStats {
    uint64_t submitted = 0;
    uint64_t coalesced = 0;
    uint64_t replies_accepted = 0;
    uint64_t replies_discarded = 0;
};

class PreviewQueryChannel {
public:
    // Submits a preview query, assigning a monotonic tag. Coalesces ONLY an unserviced superseded query of the same
    // PreviewKind + (session_generation, mode_instance); distinct kinds are never coalesced.
    uint64_t submit(PreviewQuery query);
    // Owner drains all pending non-superseded queries in submission order.
    std::vector<PreviewQuery> take_pending();
    // Owner posts a reply for a serviced query.
    void post_reply(PreviewReply reply);
    // Presentation polls the newest valid reply for `kind`, discarding any reply from an older tag, generation, or mode.
    std::optional<PreviewReply> poll_latest(PreviewKind kind, uint64_t active_generation, uint64_t active_mode_instance);
    void reset();
    PreviewChannelStats stats() const;

private:
    mutable std::mutex mu_;
    uint64_t next_tag_ = 1;
    std::vector<PreviewQuery> pending_;
    std::vector<PreviewReply> replies_;
    std::unordered_map<uint8_t, uint64_t> latest_delivered_tag_;
    PreviewChannelStats stats_;
};

// #1916 (07): commit-time validation of a previewed order against current authoritative state (disappeared target,
// hidden/removed target, reused storage slot, reinforcement/build placement, drag-move).
enum class CommitCheckReason : uint8_t {
    Ok = 0,
    StaleGeneration,
    StaleMode,
    TargetMissing,
    TargetHidden,
    TargetSlotReused,
    PlacementInvalid,
};

struct CommitValidationResult {
    CommitCheckReason reason = CommitCheckReason::Ok;
    bool ok() const noexcept { return reason == CommitCheckReason::Ok; }
};

CommitValidationResult validate_commit_against_view(const objects::ObjectStore& store,
                                                    const sim::BattleReadView* battle, int32_t local_player,
                                                    uint64_t active_generation, uint64_t active_mode_instance,
                                                    uint64_t req_generation, uint64_t req_mode_instance,
                                                    const std::optional<StableObjectRef>& target_ref,
                                                    const std::function<bool(objects::ObjectId)>& script_hidden = {},
                                                    const std::function<bool()>& placement_ok = {});

}  // namespace alamo::game
#endif
