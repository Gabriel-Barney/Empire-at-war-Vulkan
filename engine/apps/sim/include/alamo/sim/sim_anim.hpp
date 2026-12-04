// S10-int / R3 hookup: the sim-owned animation state (legacy docs/re/ANIM_PARTICLES.md §A, R3 integration asks).
//
// One anim::AnimWorld per mode primary store (rows = objects whose type has a model with a skeleton or clips),
// driven from the SimHost's T5 slot (SimHost::set_object_animation_hook, step "T5.anim", right after the
// mode tick and the S10 battle hook):
//   1. sync the TOP mode's world with its primary store: objects new since the last sync get their model
//      created (§A.7 "model created": default idle, Loop_Idle_Anim_00, Idle_Anim_00_Rate_Mod, random start
//      frame on the SYNCED RNG only when the idle clip exists), in ascending object id; rows of objects that
//      left the store (deferred-delete flush) are removed;
//   2. advance(global frame) through the host's ParallelFor (per-row pure function).
// Behaviours that play clips (the S10 battle: weapon Attack, locomotor Move / Walk, idle fidgets; Lua later)
// use world(mode) directly in their own tick slot. Only the top mode is synced / advanced (only it ticks).
// Worlds of modes that left the stack are dropped at the next service.
// [port] (listed in legacy docs/PHASE4.md): model creation happens at the sync after the spawning step, not inside
// the spawn call, so the start-frame draw sits after that tick's battle draws; hardpoints are flat combat
// sub-records (no own models / rows); the T6 scene models (hardpoint Model_To_Attach models, not sim objects) are posed
// render-side (alamo/render/scene_anim.hpp), so the host's T6 slot advances nothing here. Secondary stores
// get their own world (model created with the FREE RNG, advanced, never hashed). While the top mode is paused
// the service skips behaviours and the advance ([port] frozen rule, see service()).
// Per-tick outputs for the renderer / audio (never hashed): muzzles() (fire-bone muzzle flashes, 4 ticks),
// events() (AnimationSFXMaps.txt SURFACE / SOUND rows crossed by the primary clip: foot plants etc., with the
// bone's world position), corpses(), plus AnimWorld::bone_visibility on the worlds.
// Locomotor / turn / deploy / Berserker / Space Idle / damage-kind deaths / spin-away: service_locomotor(),
// deploy(), set_berserker(), begin_death(kind) (rules in anim_behaviors.hpp, anim_state.hpp).
// R3 behaviours (anim::AnimBehaviors, one per mode next to the world; anim_behaviors.hpp has the rules):
//   * hit()          flinch on a projectile hit (the battle's HitEvents, event order);
//   * service_idle() the idle behaviour incl. idle while engaged (the battle's locomotor step: service_locomotor runs it
//                    every frame the moving gate lets it); its TARGETING lookup is the caller's
//                    LocomotorInput::target (the battle fills it); objects without IDLE get none. The IDLE
//                    attach draw (first fidget frame, synced Get_Int(210, 450)) is made at the row creation;
//   * begin_death()  Die + DeathBehavior: death clip, or removal at once (Remove_Upon_Death without a clip). Called
//                    by the battle BEFORE it destroys the unit; the unit's row then lives on as a CORPSE row
//                    ([port]: the battle removes the store object at death, so the corpse is a detached row +
//                    anim::Corpse record holding the type / owner / position / facing captured at death);
//   * death_clone_spawned()  a Death_Clone object runs its own death sequence (its type's Specific_Death_Anim_*,
//                    else the clip of the killing damage kind) right after its model is created at the next sync [port:
//                    clones die at once]; also the dying type's own clone (0x29f270 always makes one);
//                    with the plan the battle made (plan_clone_death: spin / death type / variant already drawn,
//                    so the service draws nothing for it). The battle owns the clone's REMOVAL (from the same plan, with or
//                    without this service); the service never destroys store objects, its corpse row only follows;
//   * corpse_clone() refix t03, the infantry corpse path (legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §1.6 [L]): no clone object; the
//                    dying unit's row becomes a corpse of the clone type's model running the clone's death sequence;
//   * service: before the advance, the corpse countdown runs (#361: the flinch stages are the idle service's) (Death_Persistence_Duration
//     after the death clip, then Death_Fade_Time); a finished corpse loses its row. a death clone's store
//     object is removed by the battle at the frame plan_death gives (the same frame as this countdown when both read the
//     same model); a corpse row whose store object went first lives on detached until its countdown ends (render only).
// Rows whose store object left are removed unless they are corpses (then marked detached).
// CRC: opt-in "anim" (attach(host, true)): per mode bottom -> top, has-world flag + AnimWorld::hash_state +
// AnimBehaviors::hash.
// Animation draws on the synced RNG, so enabling the service changes the "rng" CRC of runs that use it;
// it is off unless a host attaches it (existing goldens unchanged).
// Build hygiene (battle host): without engine/anim (ALAMO_SIM_HAVE_ANIM unset) this header only declares the class,
// so translation units that include it unconditionally still compile; every use is guarded by ALAMO_SIM_HAVE_ANIM.
#pragma once
#ifndef ALAMO_SIM_HAVE_ANIM
namespace alamo::sim {
class SimAnimation;
}  // namespace alamo::sim
#else
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "alamo/anim/anim_behaviors.hpp"
#include "alamo/anim/anim_events.hpp"
#include "alamo/anim/anim_state.hpp"
#include "alamo/anim/clip.hpp"
#include "alamo/anim/type_params.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/core/parallel.hpp"
#include "alamo/sim/game_modes.hpp"

namespace alamo::sim {

class SimHost;

struct SimAnimStats {
    uint32_t models = 0, models_with_clips = 0, created = 0, removed = 0, rows = 0;
    // R3 behaviours
    uint32_t flinches = 0, deaths = 0, death_clips = 0, removed_at_death = 0, clone_deaths = 0, corpses_removed = 0, corpses = 0;
    uint32_t spin_aways = 0, kind_death_types = 0, turns = 0, deploys = 0, muzzle_flashes = 0, secondary_rows = 0;
    uint64_t events = 0, foot_plants = 0;
};

class SimAnimation {
public:
    // `types` and `files` must outlive this object.
    SimAnimation(const objects::GameObjectTypes& types, const FileProvider& files, anim::AnimTunables tunables = {});
    SimAnimation(const SimAnimation&) = delete;
    SimAnimation& operator=(const SimAnimation&) = delete;

    // the blend times (configuration, not saved or hashed) for every world made from now on and every existing
    // one. The battle sets the GameConstants blends when it binds the service (TacticalBattle::set_animation).
    const anim::AnimTunables& tunables() const { return tunables_; }
    void set_tunables(const anim::AnimTunables& t);

    // Installs the T5 hook on `host` (and the "anim" CRC system when `crc`) and the "anim" save chunk. The object must
    // outlive the host's ticks / CRC captures / saves.
    void attach(SimHost& host, bool crc);
    void detach(SimHost& host);
    // N1 save chunk "anim" (owner: n2-host): u32 version 4, u32 mode depth, then per mode bottom -> top: bool has-world;
    // if so a section with AnimBehaviors::write, a section with AnimWorld::write (primary world), i32 max_seen, the
    // pending death clones (u32 count; per clone i32 id, u8 kind, bool planned, bool spin, i32 type, u32 variant, then #359
    // bool copied, i32 slot type, u32 slot variant, bool slot loop, f32 slot frame, f32 slot speed (unused when not copied)), the
    // event-row ids, the muzzles (id, hardpoint, bone, until). Only version 4 is read (#961: 2 and 3 were). read() validates every mode
    // on scratch copies, then reads the live worlds in place (battle hooks / script bridges hold pointers to them): rows
    // come back with the host's model choice (the store object's type, else the corpse's), nothing is re-created at
    // the next sync (max_seen restored) and no RNG is drawn. Not saved: the secondary (cosmetic) worlds - re-created at
    // the next service with the FREE RNG (max_seen_secondary reset) - per-service events and the stats.
    void write(const SimHost& host, ByteWriter& w) const;
    bool read(SimHost& host, ByteReader& r);

    // The world of `mode` (created empty when absent). Valid until the mode leaves the stack.
    anim::AnimWorld& world(const GameMode& mode);
    const anim::AnimWorld* find_world(const GameMode& mode) const;
    // Model (shared, cached) and parameters of a type in a mode; null model = no animated model.
    const anim::AnimModel* model_for(objects::TypeIndex type, objects::ModeKind mode);
    const anim::TypeAnimParams& params_for(objects::TypeIndex type, objects::ModeKind mode);
    // #109: loads the models model_for will load for `types` in `mode`, through `pf` (one job per model file), so a map
    // load's start-frame draws find them cached. The same models and stats: model_for counts a preloaded model at its
    // first use, as if it loaded it there.
    void preload(std::span<const objects::TypeIndex> types, objects::ModeKind mode, const ParallelFor& pf);
    // preload in three parts, so the loads can run on another thread: preload_list and preload_adopt on the owning thread,
    // preload_load anywhere meanwhile (it touches only `p`, the files and the locked clip cache). preload_adopt keeps a
    // model model_for loaded in between.
    struct Preload {
        struct Model {
            std::string key, model, anim_override;
            std::unique_ptr<anim::AnimModel> loaded;
        };
        std::vector<Model> models;
    };
    Preload preload_list(std::span<const objects::TypeIndex> types, objects::ModeKind mode) const;
    void preload_load(Preload& p, const ParallelFor& pf);
    void preload_adopt(Preload&& p);
    // Test / tool hook: `model` (caller-owned, must outlive this object; null = no row) is used for `type` in
    // `mode` instead of loading the type's model. Call before the type's first use.
    void set_model(objects::TypeIndex type, objects::ModeKind mode, const anim::AnimModel* model);
    // #414 (trace cu8k Endor [H]): per-object map-load creation hooks (0x3a4820 model start frame and 0x62dd40 IDLE
    // attach fidget timer), called from ObjectStore::create during bt_map_load so the synced RNG draws happen in
    // retail's object-parse order instead of deferred to the first sync(). create_on_load creates the AnimWorld row
    // (sync() skips existing rows via w.contains(id)); draw_start_frame_on_load makes the identical start-frame draw
    // when no SimAnimation service is attached (headless parity).
    void create_on_load(const GameMode& mode, ObjectId id, objects::TypeIndex type, SimRng& rng, uint64_t frame);
    void draw_start_frame_on_load(const GameMode& mode, objects::TypeIndex type, SimRng& rng);
    void attach_idle_on_load(const GameMode& mode, ObjectId id, SimRng& rng, uint64_t frame);
    static uint64_t draw_idle_timer(SimRng& rng, uint64_t frame) { return frame + static_cast<uint64_t>(rng.range_int(210, 450)); }

    // ---- R3 behaviours (battle hookups; sim thread, the caller's service order) ----
    anim::AnimBehaviors& behaviors(const GameMode& mode);
    const anim::AnimBehaviors* find_behaviors(const GameMode& mode) const;
    // Flinch of `victim` hit along `travel` (2-D; victim facing `facing`) with intensity `weight` (I +0x58: a projectile's
    // Induced_Flinch_Intensity, or an explosion's distance-scaled one, #362). True if it played.
    bool hit(const GameMode& mode, ObjectId victim, Vec3 facing, Vec3 travel, SimRng& rng, uint64_t frame, float weight);
    // One IDLE service (incl. idle while engaged; s78k t02 rules in anim_behaviors.hpp) of a battle unit with
    // IdleTarget::NoTarget. s78l t03 (b): nothing for an object without IDLE.
    bool service_idle(const GameMode& mode, ObjectId id, SimRng& rng, uint64_t frame);
    // the same with the host's gate inputs - `gated`: the moving gate (TACTICAL_COMBAT slot 47 "s78l t03" (a))
    // stops the service (the idle records are cleared, no draw); `target`: the TARGETING lookup; `presence`: the
    // default idle type's presence step (null: none).
    bool service_idle(const GameMode& mode, ObjectId id, bool gated, anim::IdleTarget target, SimRng& rng, uint64_t frame,
                      const anim::PresenceIdleFn* presence = nullptr);
    // Death of a live store object (call before destroying it). RemoveNow: no corpse (the caller removes it).
    // `damage_kind` = the killing hit's DamageType (death type by kind, anim_behaviors.hpp). `spin`: the spin-away
    // decision already drawn (#356: combat's DeathEvent::spin_away; anim::DeathParams::spin_decision), unset = drawn here.
    anim::DeathResult begin_death(const GameMode& mode, ObjectId id, SimRng& rng, uint64_t frame, uint8_t damage_kind = 1,
                                  std::optional<bool> spin = std::nullopt);
    // A Death_Clone object was spawned: its death sequence runs after its model creation at the next sync.
    // `damage_kind` = the killing hit's kind (the death clip when the clone type sets no Specific_Death_Anim_*).
    // `plan`: the battle's plan_clone_death result - played as planned, no draws; null = drawn at the sync.
    // #359 (legacy S9_DEATH_CLONE_SHIELDS §1.6 [H], 0x29f270 -> 0x395590 -> 0x3a92f0): `dying` (its row still present) - the
    // clone's row starts on the dying row's primary slot (type, variant, frame, speed, loop) instead of the model-created
    // idle and its synced start-frame draw ([port] no draw); no row / kNoObjectId: the usual creation.
    void death_clone_spawned(const GameMode& mode, ObjectId clone, uint8_t damage_kind = 1, const anim::DeathPlan* plan = nullptr,
                             ObjectId dying = objects::kNoObjectId);
    // anim::plan_death for a clone of `type` in `mode` (the type's DeathBehavior fields, the model model_for
    // gives: the same clip data the clone's row plays). Draws on `rng` like the death would. Usable without attach().
    // mcx4 tac2 (MCX4_T10_RE_ANSWERS §16 / §18, 0x29f270 [H]): `persistence_override` (null: none) replaces the type's
    // Death_Persistence_Duration - the battle passes GC Override_Death_Persistence_Duration for an Infantry dying type.
    anim::DeathPlan plan_clone_death(objects::TypeIndex type, objects::ModeKind mode, uint8_t damage_kind, SimRng& rng,
                                     const float* persistence_override = nullptr);
    // infantry corpse path (S9 §1.6 [L]: the clone goes to a lighter corpse list, not the sim store). Call
    // before the battle destroys `dying`: its row (created when absent) gets `clone_type`'s model without a clip (no
    // draw), then the clone type's death sequence starts with the CorpseInfo of `clone_type`, so the row lives on as a
    // detached corpse drawn with the clone's model. RemoveNow / no model: nothing stays (the row is dropped).
    // mcx4 tac2: `persistence_override` as plan_clone_death (the corpse path is taken only for Infantry dying types).
    anim::DeathResult corpse_clone(const GameMode& mode, ObjectId dying, objects::TypeIndex clone_type, SimRng& rng,
                                   uint64_t frame, uint8_t damage_kind, const float* persistence_override = nullptr);
    // Corpses of `mode` (ascending id). `detached` ones have no store object: the renderer draws them from
    // Corpse::info with the row's pose (AnimWorld row of the same id) and Corpse::alpha(frame); `spin_away`
    // ones spin until removal (the spin motion and Spin_Away_On_Death_Explosion are render-side).
    std::span<const anim::Corpse> corpses(const GameMode& mode) const;

    // Locomotor clip selection of a unit (AnimBehaviors::service_locomotor with the type's parameters) and then its IDLE
    // service with the caller's in.target; in.has_idle = the object has IDLE (no idle service without),
    // in.on_path is the caller's moving gate; in.allow_idle_when_moving comes from the type (Allow_Idle_When_Moving);
    // `presence` = the default idle type's presence step (null: none). `walk_ratio` / `min_ratio`: the battle's tunables.
    uint32_t service_locomotor(const GameMode& mode, ObjectId id, anim::LocomotorInput in, float walk_ratio, float min_ratio, SimRng& rng,
                               uint64_t frame, const anim::PresenceIdleFn* presence = nullptr);
    // the Walk arrival turn popped its path (MOVEMENT 3.5.1 step 6): the default idle type (with `presence`, the
    // records as they are), index 0, loop Loop_Idle_Anim_00, idle blend, speed 1 - unless the current clip is idle-class
    // (0x27b5e0). No draw. True if it played.
    bool play_default_idle(const GameMode& mode, ObjectId id, uint64_t frame, const anim::PresenceIdleFn* presence = nullptr);
    // Deploy / undeploy clip (Deployment_Anim_Rate). True if a clip started.
    bool deploy(const GameMode& mode, ObjectId id, bool undeploy, SimRng& rng, uint64_t frame);
    // the Deploy clip on its last frame (a walk that ends deployed, AnimBehaviors::deploy_at_end).
    bool deploy_at_end(const GameMode& mode, ObjectId id, uint64_t frame);
    // Berserker ability state (AnimWorld::set_berserker).
    void set_berserker(const GameMode& mode, ObjectId id, bool active);
    // Per-object frozen flag (object +0x3a7 [L]): the row's advance is skipped.
    void set_frozen(const GameMode& mode, ObjectId id, bool frozen);
    // The default idle type (0x395920) has no garrison container table: its garrison case is presence-induced idle
    // (TACTICAL_GAPS §6.2 [H]), served through `presence`; the TARGETING lookup comes from the caller (the battle fills
    // LocomotorInput::target / service_idle's `target`). cu8 t06 removed the never-installed idle-type / target hooks.

    // Muzzle flash (§A.7 attack row: muzzle sub-objects shown, re-hidden after 4 ticks [M]). hardpoint = index into
    // the unit's HardPoints list of the shooting hardpoint (-1 = the unit's own weapon); bone = that fire bone
    // (Fire_Bone_A / _B) in the object's skeleton when it resolved there, -1 otherwise (the renderer resolves it,
    // e.g. inside the hardpoint's attached model, or picks the unit's muzzle bones).
    void muzzle_flash(const GameMode& mode, ObjectId id, int32_t hardpoint, int32_t bone, uint64_t frame);
    struct Muzzle {
        ObjectId id = 0;
        int32_t hardpoint = -1;
        int32_t bone = -1;
        uint64_t until = 0;  // visible while frame < until
    };
    std::span<const Muzzle> muzzles(const GameMode& mode) const;  // ascending (id, hardpoint, bone)

    // Animation events of the last service (AnimationSFXMaps.txt SURFACE / SOUND rows crossed by the primary clip;
    // anim_events.hpp): foot plants for footprints, body impacts, animation SFX. Object order (ascending id), then
    // time order. Visual / audio output only (never hashed).
    struct FrameEvent {
        ObjectId id = 0;
        const anim::AnimEventDef* def = nullptr;  // kind, name (SurfaceFX / SFX event), bone name, time
        int32_t bone = -1;                        // skeleton bone index (-1: none / not found)
        Vec3 position{};                          // world position of the bone (object position without a bone)
        bool corpse = false;
    };
    std::span<const FrameEvent> events(const GameMode& mode) const;
    // Event table (loaded from Data\XML\AnimationSFXMaps.txt at the first service; tests may set it).
    const anim::AnimEventMap& event_map();
    void set_event_map(anim::AnimEventMap map);

    // Secondary (local, cosmetic) store animation: free RNG, never hashed (§A.8).
    const anim::AnimWorld* find_secondary_world(const GameMode& mode) const;

    // One service (what the hook runs): prune, sync the top mode, behaviours, advance it.
    void service(SimHost& host);
    void hash(const SimHost& host, StateHasher& h) const;
    const SimAnimStats& stats() const { return stats_; }

private:
    struct ModeWorld {
        const GameMode* mode = nullptr;
        std::unique_ptr<anim::AnimWorld> world;
        std::unique_ptr<anim::AnimBehaviors> behaviors;
        std::unique_ptr<anim::AnimWorld> secondary;
        struct PendingClone {
            ObjectId id = 0;
            uint8_t kind = 1;      // the killing damage kind
            bool planned = false;  // `plan` holds the battle's spin / type / variant
            anim::DeathPlan plan;
            // #359: the dying row's primary slot (type, index, loop, speed, start_frame) that starts the clone's row
            std::optional<anim::PlayRequest> slot;
        };
        std::vector<PendingClone> pending_clones;  // request order
        ObjectId max_seen = INT32_MIN;               // highest store id considered for model creation
        ObjectId max_seen_secondary = INT32_MIN;
        std::vector<ObjectId> event_rows;            // rows whose model has event clips (ascending)
        std::vector<Muzzle> muzzles;
        std::vector<FrameEvent> events;
    };
    struct EventSnap {
        ObjectId id;
        const anim::ClipRef* clip;
        int32_t type;
        uint32_t variant;
        float frame;
        bool loop;
    };
    anim::IdleParams idle_params(const GameMode& mode, objects::TypeIndex t, const anim::AnimModel* m);
    void create_row(ModeWorld& mw, const GameMode& mode, ObjectId id, objects::TypeIndex type, const anim::AnimModel* m, SimRng& rng,
                    uint64_t frame);
    void sync_secondary(ModeWorld& mw, const GameMode& mode, SimRng& rng, uint64_t frame);
    void collect_events(ModeWorld& mw, const GameMode& mode);
    bool model_has_events(const anim::AnimModel* m);
    ModeWorld& mode_world(const GameMode& mode);
    const ModeWorld* find_mode_world(const GameMode& mode) const;
    anim::DeathResult start_death(ModeWorld& mw, const GameMode& mode, ObjectId id, SimRng& rng, uint64_t frame, uint8_t damage_kind = 1,
                                  objects::TypeIndex type_override = objects::kNone, const anim::DeathPlan* plan = nullptr,
                                  const float* persistence_override = nullptr, std::optional<bool> spin = std::nullopt);
    struct TypeEntry {
        anim::TypeAnimParams params;
        const anim::AnimModel* model = nullptr;
    };
    void prune(const SimHost& host);
    void sync(const GameMode& mode, SimRng& rng, uint64_t frame);

    const objects::GameObjectTypes* types_;
    const FileProvider* files_;
    anim::AnimTunables tunables_;
    anim::ClipCache clips_;
    std::vector<ModeWorld> worlds_;                                   // lookup by mode identity only
    std::map<std::string, std::unique_ptr<anim::AnimModel>> models_;  // by normalised model|override (lookup)
    std::map<uint64_t, TypeEntry> types_cache_;                       // (mode << 32 | type) (lookup)
    std::set<std::string> preloaded_;  // #109: models_ keys loaded by preload and not yet used by model_for (stats)
    std::vector<ObjectId> scratch_ids_, scratch_remove_, scratch_destroy_;
    SimAnimStats stats_;
    anim::AnimEventMap events_map_;
    bool events_loaded_ = false;
    std::map<const anim::AnimModel*, bool> model_events_;                                // lookup only
    std::map<const anim::Clip*, const std::vector<anim::AnimEventDef>*> clip_events_;  // lookup only
    std::vector<EventSnap> snaps_;
    std::vector<uint32_t> scratch_hits_;
};

}  // namespace alamo::sim
#endif  // ALAMO_SIM_HAVE_ANIM
