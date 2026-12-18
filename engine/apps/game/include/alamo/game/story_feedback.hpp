// #1926 (Simulation 13a): Story and media callback inventory, owner-copied presentation batches using pinned
// immutable StoryTextLookup (09e), and ordered gameplay feedback routing through CommandAdmissionQueue.
//
// Every story/media callback falls into exactly one of three classes (StoryCallbackClass):
//   1. PresentationOnly     copied on the simulation owner using pinned StoryTextLookup and applied on main;
//                           never gates the next simulation tick or mutates simulation state.
//   2. GameplayNotification emitted back to the simulation owner via CommandAdmissionQueue::enqueue_gameplay_feedback
//                           using story_ui_event() / story_esc_event() (byte-for-byte identical to GameSession),
//                           preserving origin_tick, monotonic StoryFeedbackId, (generation, mode) filtering,
//                           duplicate suppression, and replay non-duplication.
//   3. TickGating           immediate result gates the next simulation tick (covered by #1927 MediaGateFence):
//                           Pause_Game_While_Playing movies, Lua cinematic_rate_lock, pause rewards, and blocking
//                           speech completion waits.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/game/command_admission.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/story_ui.hpp"
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/lua/presentation.hpp"
#include "alamo/lua/story_model.hpp"
#endif

namespace alamo::game {

// Convenience alias matching sim::StoryUiEvent.
using StoryUiKind = sim::StoryUiEvent;

// ---- 1. Three-class callback inventory ----

enum class StoryCallbackClass : uint8_t {
    PresentationOnly = 0,      // copied on owner with pinned StoryTextLookup; applied on main; never blocks next tick
    GameplayNotification = 1,  // ordered notification back to sim owner via CommandAdmissionQueue::enqueue_gameplay_feedback
    TickGating = 2,            // immediate result gates next sim tick (Pause_Game_While_Playing, cinematic_rate_lock, etc.)
};

const char* story_callback_class_name(StoryCallbackClass c) noexcept;

enum class StoryCallbackSource : uint8_t {
    StoryReward = 0,
    LuaPresentationOp = 1,
    StoryUiNotification = 2,
    StoryEsc = 3,
};

struct StoryCallbackInventoryEntry {
    StoryCallbackSource source = StoryCallbackSource::StoryReward;
    std::string_view name;
    StoryCallbackClass callback_class = StoryCallbackClass::PresentationOnly;
    bool conditional_tick_gating = false;  // true when TickGating depends on runtime flag (e.g. Pause_Game_While_Playing)
    std::string_view note;
};

// Classifies any story reward type (ASCII case-insensitive). When `movie_pauses_game` is true, START_MOVIE,
// MULTIMEDIA, and blocking SPEECH waits classify as TickGating; otherwise PresentationOnly.
StoryCallbackClass classify_story_reward(std::string_view reward_type, bool movie_pauses_game = false) noexcept;

#ifdef ALAMO_SIM_HAVE_STORY
// Classifies a Lua presentation op. StartCinematicMode / EndCinematicMode (cinematic_rate_lock) and
// PlayBinkMovie (when `movie_pauses_game` is true) classify as TickGating; all others are PresentationOnly.
StoryCallbackClass classify_lua_presentation_op(lua::PresentationOp op, bool movie_pauses_game = false) noexcept;
#endif

// Classifies a host->sim StoryUiEvent notification (all valid kinds are GameplayNotification).
StoryCallbackClass classify_story_ui_kind(sim::StoryUiEvent kind) noexcept;

// Classifies Story_Handle_Esc (always GameplayNotification).
StoryCallbackClass classify_story_esc() noexcept;

// Complete static inventory documenting every story reward (Ui owner), Lua presentation op, story UI notification,
// and Story_Handle_Esc callback.
std::span<const StoryCallbackInventoryEntry> story_callback_inventory() noexcept;

// ---- 2. Copied presentation batch (zero borrowed pointers to StoryModel / StorySession / App) ----

struct CopiedStoryText {
    std::string id;        // original text ID (empty when no text ID applies)
    std::string utf8;      // resolved UTF-8 text (falls back to `id` if lookup misses)
    std::u32string utf32;  // resolved UTF-32 text decoded from `utf8`
    bool found = false;    // true when StoryTextLookup resolved the ID
    friend bool operator==(const CopiedStoryText&, const CopiedStoryText&) = default;
};

// Resolves `text_id` via pinned immutable StoryTextLookup into owned UTF-8 and UTF-32 strings.
// Preserves non-ASCII UTF-8 and falls back to `text_id` with `found == false` when missing.
CopiedStoryText resolve_story_text_copy(std::string_view text_id, const StoryTextLookup& text_lookup);

struct CopiedStoryReward {
    uint32_t sequence = 0;  // lua::StoryFired::sequence
    uint32_t frame = 0;     // owner sim frame at firing
    uint8_t mode = 0;       // 0 galactic, 1 space, 2 land
    bool lasting = false;   // replayed lasting reward (legacy save restore)
    bool tactical = false;  // fired from the tactical plot set
    StoryCallbackClass callback_class = StoryCallbackClass::PresentationOnly;
    std::string plot_name;
    std::string event_name;
    std::string event_type;
    std::string reward_type;          // upper-case reward type
    std::vector<std::string> params;  // index 0 = Reward_Param1
    CopiedStoryText resolved_text;    // resolved P1 text ID for SCREEN_TEXT, MULTIMEDIA, TUTORIAL_DIALOG
    std::vector<StoryMediaCue> media_cues;
    bool operator==(const CopiedStoryReward& other) const;
};

#ifdef ALAMO_SIM_HAVE_STORY
struct CopiedStoryLuaEvent {
    lua::PresentationEvent event;  // fully owned value copy
    StoryCallbackClass callback_class = StoryCallbackClass::PresentationOnly;
    CopiedStoryText resolved_text;  // resolved text ID for GameMessage / GuiComponentText
    friend bool operator==(const CopiedStoryLuaEvent&, const CopiedStoryLuaEvent&) = default;
};
#endif

struct StoryPresentationBatch {
    uint64_t batch_seq = 0;  // monotonic capture sequence
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    uint64_t origin_tick = 0;
    uint8_t mode = 0;  // 0 galactic, 1 space, 2 land
    bool stop_advisor = false;
    bool cinematic_rate_lock = false;
    std::vector<CopiedStoryReward> rewards;
#ifdef ALAMO_SIM_HAVE_STORY
    std::vector<CopiedStoryLuaEvent> lua_events;
#endif
    bool empty() const noexcept;
};

struct StoryBatchCaptureContext {
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    uint64_t origin_tick = 0;
    uint8_t mode = 0;  // 0 galactic, 1 space, 2 land
    bool stop_advisor = false;
    bool cinematic_rate_lock = false;
    // Optional predicate returning true when a movie (e.g. START_MOVIE / PlayBinkMovie) has Pause_Game_While_Playing.
    std::function<bool(std::string_view movie_name)> movie_pauses_game;
};

#ifdef ALAMO_SIM_HAVE_STORY
// Copies a fired story reward into owned data, resolving any text ID through pinned immutable `text_lookup`.
CopiedStoryReward capture_story_reward_copy(const lua::StoryFired& fired, uint8_t mode,
                                            const StoryTextLookup& text_lookup, bool movie_pauses_game = false,
                                            bool lasting = false, bool tactical = false);

// Copies a Lua presentation event into owned data, resolving any text ID through pinned immutable `text_lookup`.
CopiedStoryLuaEvent capture_story_lua_event_copy(const lua::PresentationEvent& ev, const StoryTextLookup& text_lookup,
                                                 bool movie_pauses_game = false);

// Captures newly fired galactic/tactical rewards and Lua presentation events into an owned,
// generation+mode-tagged StoryPresentationBatch with monotonic `batch_seq` (`++next_batch_seq`).
StoryPresentationBatch capture_story_presentation_batch(
    const StoryBatchCaptureContext& ctx, uint64_t& next_batch_seq,
    std::span<const lua::StoryFired* const> lasting_rewards,
    std::span<const lua::StoryFired* const> galactic_rewards,
    std::span<const lua::StoryFired> tactical_rewards,
    std::span<const lua::PresentationEvent> lua_events,
    const StoryTextLookup& text_lookup);
#endif

// ---- 3. Gameplay notification router ----

using StoryFeedbackId = uint64_t;
inline constexpr StoryFeedbackId kNoStoryFeedbackId = 0;
inline constexpr uint64_t kNoStoryOpKey = 0;

enum class StoryFeedbackResult : uint8_t {
    Submitted = 0,         // enqueued into CommandAdmissionQueue::enqueue_gameplay_feedback
    SuppressedReplay = 1,  // replay_active == true: never enqueues duplicate commands
    StaleGeneration = 2,   // session_generation != active_session_generation
    StaleMode = 3,         // mode_instance != active_mode_instance
    Duplicate = 4,         // duplicate op_key or feedback_id for active (generation, mode)
    RefusedQueue = 5,      // CommandAdmissionQueue refused acceptance (retryable without false dedup)
    Invalid = 6,           // malformed notification payload (e.g. StoryUiEvent::Count)
};

const char* story_feedback_result_name(StoryFeedbackResult r) noexcept;

struct StoryFeedbackEnvelope {
    StoryFeedbackId feedback_id = kNoStoryFeedbackId;  // 0 = router assigns monotonic ID; non-zero = caller ID (deduped)
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    uint64_t origin_tick = 0;         // original simulation tick of the gameplay feedback
    uint64_t op_key = kNoStoryOpKey;  // non-zero operation key for duplicate completion suppression
    sim::StoryUiNotification notification;
};

struct StoryFeedbackReceipt {
    StoryFeedbackResult result = StoryFeedbackResult::Invalid;
    StoryFeedbackId feedback_id = kNoStoryFeedbackId;
    uint64_t origin_tick = 0;
    uint64_t op_key = kNoStoryOpKey;
    AdmissionAck admission;  // populated when result == Submitted or RefusedQueue
    bool submitted() const noexcept { return result == StoryFeedbackResult::Submitted; }
};

struct StoryFeedbackRecord {
    StoryFeedbackId feedback_id = kNoStoryFeedbackId;
    RequestId request_id = kNoRequestId;
    uint64_t session_generation = 0;
    uint64_t mode_instance = 0;
    uint64_t origin_tick = 0;
    uint64_t op_key = kNoStoryOpKey;
    bool is_esc = false;
    sim::StoryUiEvent ui_kind = sim::StoryUiEvent::Count;
    bool tactical = false;
};

struct StoryFeedbackStats {
    uint64_t submitted = 0;
    uint64_t suppressed_replay = 0;
    uint64_t dropped_stale_gen = 0;
    uint64_t dropped_stale_mode = 0;
    uint64_t dropped_duplicate = 0;
    uint64_t refused_queue = 0;
};

// Thread-safe router that guards presentation -> simulation gameplay feedback callbacks:
//   * Replay non-duplication (never enqueues while replay_active == true).
//   * (session_generation, mode_instance) filtering (drops delayed callbacks from old sessions or modes).
//   * Bounded per-(generation, mode) duplicate suppression on (channel, op_key) and feedback_id.
//   * Monotonic StoryFeedbackId assignment and origin_tick preservation across delayed delivery.
//   * Routes through CommandAdmissionQueue::enqueue_gameplay_feedback using story_ui_event() / story_esc_event().
class StoryFeedbackRouter {
public:
    explicit StoryFeedbackRouter(size_t max_dedup_history = 256);

    void reset();
    void set_active_context(uint64_t session_generation, uint64_t mode_instance, bool replay_active = false);
    void set_replay_active(bool replay_active);

    uint64_t active_session_generation() const;
    uint64_t active_mode_instance() const;
    bool replay_active() const;
    size_t max_dedup_history() const noexcept { return max_dedup_history_; }

    StoryFeedbackReceipt submit_notification(const StoryFeedbackEnvelope& env, CommandAdmissionQueue& queue);
    StoryFeedbackReceipt submit_story_esc(uint64_t gen, uint64_t mode, uint64_t origin_tick, uint64_t op_key,
                                          CommandAdmissionQueue& queue);

    // Correlates a drained AdmissionAck back to its preserved StoryFeedbackId and origin_tick.
    std::optional<StoryFeedbackRecord> find_record_by_request(RequestId request_id) const;
    std::optional<StoryFeedbackRecord> find_record_by_feedback_id(StoryFeedbackId feedback_id) const;
    std::vector<StoryFeedbackRecord> recent_records() const;
    StoryFeedbackStats stats() const;

private:
    struct DedupOpKey {
        uint8_t channel = 0;  // StoryUiEvent (0..Count-1) or kEscChannel (0xFF)
        uint64_t op_key = kNoStoryOpKey;
        friend bool operator<(const DedupOpKey& a, const DedupOpKey& b) noexcept {
            return a.channel != b.channel ? (a.channel < b.channel) : (a.op_key < b.op_key);
        }
    };

    static constexpr uint8_t kEscChannel = 0xFFu;

    void clear_context_history_locked();
    void remember_op_key_locked(DedupOpKey key);
    void remember_feedback_id_locked(StoryFeedbackId id);
    void remember_record_locked(StoryFeedbackRecord rec);

    StoryFeedbackReceipt submit_impl(uint64_t gen, uint64_t mode, uint64_t origin_tick, uint64_t op_key,
                                     StoryFeedbackId requested_id, uint8_t channel, bool is_esc,
                                     sim::StoryUiEvent ui_kind, bool tactical, commands::EventData ev,
                                     CommandAdmissionQueue& queue);

    mutable std::mutex mu_;
    size_t max_dedup_history_ = 256;
    uint64_t active_session_generation_ = 0;
    uint64_t active_mode_instance_ = 0;
    bool replay_active_ = false;
    StoryFeedbackId next_feedback_id_ = 1;
    std::deque<DedupOpKey> op_key_fifo_;
    std::set<DedupOpKey> op_key_set_;
    std::deque<StoryFeedbackId> feedback_id_fifo_;
    std::set<StoryFeedbackId> feedback_id_set_;
    std::deque<StoryFeedbackRecord> records_;
    StoryFeedbackStats stats_;
};

}  // namespace alamo::game
