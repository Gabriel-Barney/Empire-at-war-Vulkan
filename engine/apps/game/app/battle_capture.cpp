// #1905 (03): extracted battle snapshot producer (see battle_capture.hpp).
#include "battle_capture.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <utility>

#include "alamo/core/ascii.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/lua/presentation.hpp"
#include "alamo/render/map_scene.hpp"
#include "alamo/render/reinforce_mask.hpp"
#include "alamo/render/snapshot_fill.hpp"
#ifdef ALAMO_RENDER_HAVE_ANIM_DRIVER
#include "alamo/render/anim/anim_pose_cache.hpp"
#endif
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/abilities/special_weapons.hpp"
#include "alamo/sim/battle_records.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/ship_names.hpp"
#include "alamo/sim/story_session.hpp"
#include "alamo/sim/sim_host.hpp"
#if defined(ALAMO_SIM_HAVE_STORY) && defined(ALAMO_UI_HAVE_LUA)
#include "alamo/ui/gui_script_lua.hpp"
#endif

namespace alamo::game {

namespace {
// SnapshotEffect::percent of a lobbing charge-up particle [port: one free key next to kEffectJamming].
constexpr uint8_t kEffectLobChargeup = 239;

uint64_t steady_now_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

uint64_t fnv_mix(uint64_t h, uint64_t v) {
    h ^= v;
    h *= 1099511628211ull;
    return h;
}

uint64_t fnv_float(uint64_t h, float f) {
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    return fnv_mix(h, bits);
}

uint64_t fnv_bytes(uint64_t h, std::string_view s) {
    h = fnv_mix(h, s.size());
    for (const char c : s) h = fnv_mix(h, static_cast<uint8_t>(c));
    return h;
}

#ifdef ALAMO_GAME_HAVE_CONTROLS
bool live_local(const render::SnapshotObject& o, int32_t local_player) {
    return o.owner == local_player &&
           (o.flags & (render::kSnapDying | render::kSnapDeathClone | render::kSnapCorpse)) == 0;
}

// The local player's space weapon as App::space_weapon picks it: the first ready one in id order, else the first.
SpaceWeaponPick capture_space_weapon(const sim::BattleReadView& rv, const objects::GameObjectTypes& types,
                                     std::span<const render::SnapshotObject> objs, int32_t local_player,
                                     bool skip_stations) {
    SpaceWeaponPick best;
    if (local_player < 0) return best;
    for (const render::SnapshotObject& o : objs) {
        if (!live_local(o, local_player)) continue;
        SpaceWeaponPick p;
        p.id = static_cast<uint32_t>(o.id);
        float r = -1.0f;
        if ((rv.special_weapon_kinds(o.id) & tactical::abilities::kSwSpecialWeapon) != 0) {
            if (o.type < types.size()) {
                p.icon = std::clamp(types.get_int(o.type, "Special_Weapon_Index"), 0, 2);
                p.pointer = special_weapon_pointer_index(types.get_int(o.type, "Special_Weapon_Target_Action_Index"));
            }
            r = rv.special_weapon_readiness(o.id, rv.frame());
        } else if (const float sr = rv.station_weapon_readiness(o.id); sr >= 0.0f) {
            p.icon = 2;
            p.station = true;
            r = sr;
        }
        if (p.icon < 0 || (p.station && skip_stations)) continue;
        p.ready = r;
        const bool better = best.id == 0 || (best.ready < 1.0f && r >= 1.0f) ||
                            ((r >= 1.0f) == (best.ready >= 1.0f) && p.id < best.id);
        if (better) best = p;
    }
    return best;
}

// #2069: the battle's first TSW as App::tsw_press reads it.
void capture_tsw(const sim::BattleReadView& rv, std::span<const render::SnapshotObject> objs, int32_t local_player,
                 TacticalHudWeapons& out) {
    const objects::ObjectId tsw = rv.first_tsw();
    if (tsw == objects::kNoObjectId) return;
    out.tsw = static_cast<uint32_t>(tsw);
    for (const render::SnapshotObject& o : objs)
        if (o.id == tsw && live_local(o, local_player)) {
            out.tsw_local = true;
            out.tsw_type = static_cast<int32_t>(o.type);
        }
    out.tsw_ready = rv.tsw_planet_ok() && rv.tsw_state(tsw) == tactical::abilities::kTswReady;
}

// #2069: each local unit's autofire abilities, found once at its first sight (App::queue_default_autofire's rule).
void capture_autofire(const sim::BattleReadView& rv, std::span<const render::SnapshotObject> objs,
                      int32_t local_player, std::vector<AutofireCandidate>& seen) {
    std::vector<AutofireCandidate> fresh;
    for (const render::SnapshotObject& o : objs) {
        if (!live_local(o, local_player)) continue;
        const uint32_t id = static_cast<uint32_t>(o.id);
        const auto at = std::lower_bound(seen.begin(), seen.end(), id,
                                         [](const AutofireCandidate& c, uint32_t k) { return c.id < k; });
        if (at != seen.end() && at->id == id) continue;
        AutofireCandidate c{id, {}};
        for (uint32_t t = 1; t <= 75; ++t)
            if (rv.can_enable_autofire(static_cast<tactical::abilities::ObjectId>(id), static_cast<uint8_t>(t)))
                c.abilities.push_back(static_cast<uint8_t>(t));
        fresh.push_back(std::move(c));
    }
    if (fresh.empty()) return;
    seen.insert(seen.end(), std::make_move_iterator(fresh.begin()), std::make_move_iterator(fresh.end()));
    std::sort(seen.begin(), seen.end(), [](const AutofireCandidate& a, const AutofireCandidate& b) { return a.id < b.id; });
}
#endif

}  // namespace

uint64_t deterministic_snapshot_digest(const render::SimSnapshot& snap) {
    uint64_t h = 14695981039346656037ull;
    h = fnv_mix(h, snap.tick);
    h = fnv_mix(h, snap.objects.size());
    h = fnv_mix(h, snap.effects.size());
    h = fnv_mix(h, snap.beams.size());
    h = fnv_mix(h, snap.projectiles.size());
    h = fnv_mix(h, snap.muzzles.size());
    h = fnv_mix(h, snap.hardpoint_events.size());
    h = fnv_mix(h, snap.ability_events.size());
    h = fnv_mix(h, snap.world_effects.size());
    for (const render::SnapshotObject& o : snap.objects) {
        h = fnv_mix(h, static_cast<uint64_t>(o.id));
        h = fnv_mix(h, o.type);
        h = fnv_mix(h, static_cast<uint64_t>(static_cast<int64_t>(o.owner)));
        h = fnv_mix(h, static_cast<uint64_t>(o.flags) | (o.script_hidden ? 0x100ull : 0ull));
        h = fnv_float(h, o.position.x);
        h = fnv_float(h, o.position.y);
        h = fnv_float(h, o.position.z);
        h = fnv_float(h, o.health_fraction);
    }
    return h;
}

namespace {
void hash_transient_vectors(uint64_t tick, std::span<const render::SnapshotMuzzle> muzzles,
                            std::span<const render::SnapshotFootPlant> foot_plants,
                            std::span<const render::SnapshotHardpointEvent> hardpoint_events,
                            std::span<const render::SnapshotAbilityEvent> ability_events,
                            uint32_t& count, uint64_t& digest) {
    count = static_cast<uint32_t>(muzzles.size() + foot_plants.size() +
                                  hardpoint_events.size() + ability_events.size());
    uint64_t h = 14695981039346656037ull;
    h = fnv_mix(h, tick);
    h = fnv_mix(h, muzzles.size());
    for (const render::SnapshotMuzzle& m : muzzles) {
        h = fnv_mix(h, static_cast<uint64_t>(m.id));
        h = fnv_bytes(h, m.bone);
    }
    h = fnv_mix(h, foot_plants.size());
    for (const render::SnapshotFootPlant& fp : foot_plants) {
        h = fnv_mix(h, static_cast<uint64_t>(fp.id));
        h = fnv_bytes(h, fp.trigger);
    }
    h = fnv_mix(h, hardpoint_events.size());
    for (const render::SnapshotHardpointEvent& e : hardpoint_events) {
        h = fnv_mix(h, static_cast<uint64_t>(e.id));
        h = fnv_mix(h, e.index);
    }
    h = fnv_mix(h, ability_events.size());
    for (const render::SnapshotAbilityEvent& e : ability_events) {
        h = fnv_mix(h, static_cast<uint64_t>(e.id));
        h = fnv_mix(h, static_cast<uint64_t>(e.kind));
    }
    digest = h;
}
}  // namespace

void deterministic_transient_summary(const render::SimSnapshot& snap, uint32_t& count, uint64_t& digest) {
    hash_transient_vectors(snap.tick, snap.muzzles, snap.foot_plants, snap.hardpoint_events, snap.ability_events,
                           count, digest);
}

void deterministic_transient_summary_from_events(uint64_t sim_tick, std::span<const render::SnapshotEvent> events,
                                               uint32_t& count, uint64_t& digest) {
    for (const render::SnapshotEvent& ev : events) {
        if (const auto batch = render::transient_effect_batch(ev)) {
            hash_transient_vectors(batch->origin_tick, batch->muzzles, batch->foot_plants,
                                   batch->hardpoint_events, batch->ability_events, count, digest);
            return;
        }
    }
    hash_transient_vectors(sim_tick, {}, {}, {}, {}, count, digest);
}

BattleCapture::BattleCapture(BattleCaptureConfig cfg)
    : table_(std::move(cfg.table)),
      beam_styles_(std::move(cfg.beam_styles)),
      types_(cfg.types),
      local_player_(cfg.local_player),
      space_(cfg.space),
      standalone_(cfg.standalone),
      fleet_groups_option_(cfg.fleet_groups_option),
      faction_icon_(cfg.faction_icon),
      generation_(cfg.generation),
      mode_instance_(cfg.mode_instance),
      status_bones_(std::move(cfg.status_bones)),
      target_poses_(cfg.target_poses)
#ifdef ALAMO_GAME_HAVE_CONTROLS
      ,
      hud_types_(cfg.hud_types),
      hud_consts_(cfg.hud_consts)
#endif
{
#ifdef ALAMO_GAME_HAVE_UI
    if (types_) pick_spheres_ = mouse_spheres(*types_);
#endif
    if (types_) {
        surface_fx_types_.resize(types_->size(), 0);
        for (size_t t = 0; t < types_->size(); ++t) {
            surface_fx_types_[t] = ascii_trim(types_->get_string(static_cast<objects::TypeIndex>(t), "SurfaceFX_Name")).empty() ? 0 : 1;
        }
    }
}

void BattleCapture::set_table(std::shared_ptr<const render::SnapshotTypeTable> table) {
    std::lock_guard<std::mutex> lock(cfg_mutex_);
    table_ = std::move(table);
}

void BattleCapture::set_status_particle_bones(std::string bones) {
    std::lock_guard<std::mutex> lock(cfg_mutex_);
    status_bones_ = std::move(bones);
}

void BattleCapture::set_target_pose_constants(const render::TargetPoseConstants& c) {
    std::lock_guard<std::mutex> lock(cfg_mutex_);
    target_poses_ = c;
}

void BattleCapture::reset(uint64_t generation, uint64_t mode_instance) {
    generation_ = generation;
    mode_instance_ = mode_instance;
    lob_chargeups_.clear();
    ability_fx_.reset();
    prev_snapshot_.reset();
    ship_names_.reset();
    prior_completed_ns_ = 0;
    overlay_pulse_serial_seen_ = 0;
    radar_gravity_synced_ = false;
    radar_gravity_held_.clear();
#ifdef ALAMO_GAME_HAVE_CONTROLS
    last_hud_.reset();
#endif
}

std::vector<render::SnapshotEffect> BattleCapture::lob_chargeup_effects(const sim::BattleReadView& rv,
                                                                        const render::SnapshotTypeTable& table) {
    // The order is gone (cancelled, unit dead) or charged: no particle.
    std::erase_if(lob_chargeups_, [&rv](const TswCue& c) { return rv.fire_at_position_state(c.object) != 1; });
    std::vector<render::SnapshotEffect> fx;
    if (lob_chargeups_.empty() || types_ == nullptr) return fx;
    for (const TswCue& c : lob_chargeups_) {
        if (c.type == objects::kNone || c.type >= types_->size()) continue;
        const std::string_view particle = types_->get_string(c.type, "Lobbing_Superweapon_Chargeup_Particle");
        if (particle.empty()) continue;
        render::SnapshotEffect e;
        e.id = c.object;
        e.asset = std::string(particle);
        const objects::TypeIndex ti = table.find(e.asset);  // a particle object type: its model, else the name as a file
        if (ti != objects::kNone && table.valid(ti) && !table[ti].model.empty()) e.asset = table[ti].model;
        e.percent = kEffectLobChargeup;
        e.frame = c.frame;
        e.bone = std::string(types_->get_string(c.type, "Lobbing_Superweapon_Chargeup_Particle_Bone_Name"));
        fx.push_back(std::move(e));
    }
    return fx;
}

BattleCaptureOutput BattleCapture::capture(const GameSession& session, jobs::JobSystem& sim_js,
                                           render::SnapshotExchange& exchange, const BattleCaptureInput& input) {
    BattleCaptureOutput out = capture_detached(session, sim_js, input);
    if (out.published && out.snapshot) out.event_cursor = exchange.publish(*out.snapshot, out.events);
    return out;
}

#ifdef ALAMO_GAME_HAVE_CONTROLS
bool BattleCapture::capture_hud(const GameSession& session, const render::SimSnapshot& snap, const BattleCaptureInput& input,
                                BattleCaptureOutput& out) {
    const auto hud_t0 = std::chrono::steady_clock::now();
    const sim::SimHost& host = session.host();
    const auto view = sim::live_battle_view(session.battle());
    const sim::TacticalMode* tm = host.modes().top_tactical();
    const objects::ObjectStore* store = tm ? &tm->primary() : nullptr;

    std::vector<uint32_t> sel_ids;
    std::vector<HudObject> hud_objs;
    std::vector<ui::HudUnit> snap_drawn;
    std::array<std::span<const objects::ObjectId>, 10> cgroups{};
    std::vector<std::pair<int8_t, std::span<const objects::ObjectId>>> active_groups;
    std::vector<ui::HudObjective> objectives;
    TacticalHudView owned_view;
    const TacticalHudView* hv = input.hud_view;
    if (!hv) {
        if (input.hud_focus) sel_ids = input.hud_focus->selection;
        if (local_player_ >= 0 && static_cast<uint32_t>(local_player_) < host.players()) {
            if (!input.hud_focus)
                for (const objects::ObjectId oid : host.selection(static_cast<uint8_t>(local_player_)))
                    sel_ids.push_back(static_cast<uint32_t>(oid));
            std::sort(sel_ids.begin(), sel_ids.end());
            for (uint8_t key = 0; key < 10; ++key)
                cgroups[key] = host.control_group(static_cast<uint8_t>(local_player_), key);
            for (const uint8_t key : std::array<uint8_t, 10>{1, 2, 3, 4, 5, 6, 7, 8, 9, 0})
                if (!cgroups[key].empty()) active_groups.emplace_back(static_cast<int8_t>(key), cgroups[key]);
        }
        hud_objs.reserve(snap.objects.size());
        for (const render::SnapshotObject& o : snap.objects)
            hud_objs.push_back({static_cast<uint32_t>(o.id), o.type, o.owner, o.position});
        owned_view.local_player = local_player_;
        owned_view.space = space_;
        owned_view.standalone = standalone_;
        owned_view.view_active = true;
        owned_view.objects = hud_objs;
        owned_view.selection = sel_ids;
        owned_view.fleet_groups_option = fleet_groups_option_;
        owned_view.show_path_lines = input.show_path_lines;
        owned_view.ground = !space_ ? &view->map() : nullptr;
        owned_view.types = types_;
        owned_view.hud_types = hud_types_;
        owned_view.consts = hud_consts_;
        owned_view.faction_icon = faction_icon_;
        if (!active_groups.empty()) {
            owned_view.control_group = [&active_groups](uint32_t id) -> int8_t {
                for (const auto& [key, ids] : active_groups)
                    if (std::binary_search(ids.begin(), ids.end(), static_cast<objects::ObjectId>(id))) return key;
                return -1;
            };
        }
        if (space_ && types_) {
            const SpaceWeaponPick sw = capture_space_weapon(*view, *types_, snap.objects, local_player_, false);
            owned_view.space_weapon_icon = sw.icon;
            owned_view.space_weapon_ready = sw.ready;
        }
#ifdef ALAMO_SIM_HAVE_STORY
        if (const sim::StorySession* story = host.story()) {
            if (const lua::PresentationLog* log = const_cast<sim::StorySession*>(story)->presentation())
                owned_view.controls_locked = log->state().controls_locked;
        }
#endif
        // #2045: the campaign-only fields the App fills from the live galaxy in inline play: the ground cargo kept in
        // orbit (#1603) and a selected unit's galactic name (#157, the galaxy's name: the App's pending renames are
        // not on this thread).
        const galactic::GalacticSim* galaxy = session.galaxy();
        if (galaxy && space_ && !standalone_ && session.battle() && session.battles()) {
            const auto& conflicts = session.battles()->conflicts();
            for (const auto unit : conflicts.orbit_cargo(conflicts.active_request().info.planet, local_player_))
                owned_view.orbit_cargo_types.push_back(galaxy->store().type(unit));
        }
        if (galaxy) {
            owned_view.unit_name = [view, galaxy](uint32_t id) -> std::u32string {
                const auto gid = view->galactic_unit(static_cast<objects::ObjectId>(id));
                if (gid == objects::kNoObjectId) return {};
                const objects::ObjectHandle h = galaxy->store().find(gid);
                return galaxy->store().alive(h) ? ui::utf8_to_utf32(galaxy->object_name(h)) : std::u32string();
            };
        }
        hv = &owned_view;
    }

    std::span<const ui::HudUnit> drawn = input.hud_drawn;
    if (drawn.empty()) {
        snap_drawn.reserve(snap.objects.size());
        for (const render::SnapshotObject& o : snap.objects) {
            if ((o.flags & (render::kSnapDying | render::kSnapDeathClone)) != 0 || o.fade <= 0.0f) continue;
            ui::HudUnit u;
            u.id = static_cast<uint32_t>(o.id);
            u.type = o.type;
            u.owner = o.owner;
            u.position = {o.position.x, o.position.y, o.position.z};
            u.health = o.health_fraction;
            u.selected = std::binary_search(hv->selection.begin(), hv->selection.end(), u.id);
            u.hovered = input.hud_focus && u.id == input.hud_focus->hovered;
            u.shield_on = view->base_shield_on(o.id);
            u.jammed = snap.jamming.is_jammed(o.id);
            u.stealthed = snap.jamming.is_stealthed(o.id);
            u.script_hidden = o.script_hidden;
            u.fog_hidden = (o.flags & render::kSnapFogHidden) != 0;
            u.contained = (o.flags & render::kSnapContained) != 0;
            u.background = (o.flags & render::kSnapBackground) != 0;
            snap_drawn.push_back(u);
        }
        drawn = snap_drawn;
    }

    TacticalHudExtra extra;
    if (input.hud_focus) extra.hovered = input.hud_focus->hovered;
    extra.galaxy = session.galaxy();
    extra.paused = session.pause_requested();
    extra.fast_forward = session.fast_forward_active();
    extra.end_hold_active = view->end_hold_active();
    extra.end_hold_frames_left = view->end_hold_frames_left();
#ifdef ALAMO_SIM_HAVE_STORY
    if (const sim::StorySession* story = host.story()) {
        const auto& marked = story->tutorial().marked_players;
        extra.tutorial_player = std::find(marked.begin(), marked.end(), local_player_) != marked.end();
        if (const lua::PresentationLog* log = const_cast<sim::StorySession*>(story)->presentation()) {
            const lua::PresentationState& ps = log->state();
            extra.presentation_cinematic = ps.cinematic_mode || ps.camera == lua::CameraMode::Cinematic;
        }
#ifdef ALAMO_UI_HAVE_LUA
        if (const lua::StoryModel* m = story->tactical_model()) objectives = ui::hud_objectives(*m);
#endif
    }
#endif
    extra.objectives = objectives;
    if (space_ && types_) {  // #2069
        extra.weapons.space = capture_space_weapon(*view, *types_, snap.objects, local_player_, false);
        extra.weapons.space_no_station = capture_space_weapon(*view, *types_, snap.objects, local_player_, true);
    }
    capture_tsw(*view, snap.objects, local_player_, extra.weapons);
    capture_autofire(*view, snap.objects, local_player_, autofire_seen_);
    extra.autofire = autofire_seen_;

    const bool changed = hud_scratch_.capture(snap.tick, *view, store, *hv, drawn,
                                              input.capture_full_hud ? &extra : nullptr);
    const bool fresh = changed || !last_hud_;
    if (fresh) last_hud_ = hud_scratch_.clone_immutable();
    out.hud_copy_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - hud_t0).count();
    out.hud_alloc_bytes = hud_scratch_.allocated_bytes();
    out.hud_retained_bytes = last_hud_ ? last_hud_->retained_bytes() : 0;
    out.hud_digest = last_hud_ ? last_hud_->digest() : 0;
    return fresh;
}

std::shared_ptr<const TacticalHudCopy> BattleCapture::refresh_hud(const GameSession& session, const BattleCaptureInput& input) {
    if (!prev_snapshot_ || !session.in_battle()) return nullptr;
    BattleCaptureOutput out;
    capture_hud(session, *prev_snapshot_, input, out);
    return last_hud_;
}
#endif

BattleCaptureOutput BattleCapture::capture_detached(const GameSession& session, jobs::JobSystem& sim_js,
                                                    const BattleCaptureInput& input) {
    BattleCaptureOutput out;
    const auto t0 = std::chrono::steady_clock::now();

    std::shared_ptr<const render::SnapshotTypeTable> table;
    std::shared_ptr<const render::BeamStyleTable> beam_styles;
    std::string status_bones;
    render::TargetPoseConstants target_poses;
    {
        std::lock_guard<std::mutex> lock(cfg_mutex_);
        table = table_;
        beam_styles = beam_styles_;
        status_bones = status_bones_;
        target_poses = target_poses_;
    }
    if (!table) return out;

    const sim::SimHost& host = session.host();
    auto snap = std::make_shared<render::SimSnapshot>();
    auto appearance = std::make_shared<render::PublishedAppearance>();
    appearance->fog_master = input.fog_master;
    appearance->fog_distance = input.fog_distance;
    appearance->fow_render_hidden = input.fow_render_hidden;
    const ParallelFor pf = jobs::make_parallel_for(sim_js);
    const auto view = sim::live_battle_view(session.battle());
    if (view) {  // every tick's cues, also when no snapshot is made
        const auto& rv = *view;
        if (const sim::TacticalMode* tm = host.modes().top_tactical())
            track_lob_chargeups(lob_chargeups_, tsw_cues(rv.tick_records()->special_weapon_events(), tm->primary()));
        // binding-consumer: Set_New_Environment
        // binding-consumer: Set_Cinematic_Environment
        appearance->environment_index = rv.environment_index();
        render::WeatherView w;
        if (!space_) {
            const terrain::Environment* env = render::active_environment(rv.map(), appearance->environment_index);
            if (env) w.lightning = env->lightning_intensity;
            if (rv.weather_active()) {  // #811
                w.active = true;
                w.emitter_intensity = rv.weather_intensity();
                w.lightning = rv.weather_lightning();
                w.fog_alpha = rv.weather_fog_alpha();
                if (env && rv.weather_data())
                    if (const tactical::combat::WeatherScenario* sc = rv.weather_data()->find(env->weather_effect))
                        w.emitter = sc->emitter;
            }
        }
        appearance->weather = std::move(w);
    }

    const bool tactical = host.modes().top_tactical() != nullptr;
    render::SnapshotFill in;
    in.table = table.get();
    in.beam_styles = beam_styles.get();
    in.prev = prev_snapshot_.get();
    in.local_player = local_player_;
    in.draw_fog = session.view_draws_fog();
    // #1917 (07a): reinforcement overlay mask is built and cached on main from PublishedReinforceOverlay so hidden
    // ticks never rasterize or re-copy a full fog-grid mask on the simulation owner.
    in.fog_reinforce = false;
    in.script_hidden = [&session](objects::ObjectId id) { return session.script_hidden(id); };
    std::vector<render::SnapshotEffect> lob_fx, lua_fx;
    if (view && tactical) lob_fx = lob_chargeup_effects(*view, *table);
    in.host_effects = lob_fx;
#ifdef ALAMO_SIM_HAVE_STORY
    // binding-consumer: GameObjectWrapper.Attach_Particle_Effect (engine/lua/tools/gen_bindings.py effect ledger)
    if (view)
        if (const sim::StorySession* story = host.story())
            if (const sim::TacticalMode* tm = host.modes().top_tactical())
                if (const lua::PresentationLog* log = const_cast<sim::StorySession*>(story)->presentation()) {
                    // binding-consumer: GameObjectWrapper.Show_Emitter
                    for (const auto& [id, groups] : game::emitter_overrides(log->state().emitters))
                        appearance->emitter_overrides.emplace(id, render::PublishedEmitterOverride{groups.show, groups.hide});
                    const uint64_t since = host.frame() >= tm->frame() ? host.frame() - tm->frame() : 0;
                    lua_fx = render::snapshot_lua_effects(log->particle_effects(), *table, since);
                }
#endif
    in.lua_effects = lua_fx;
    std::vector<render::SnapshotCorpse> corpses;
    std::vector<render::SnapshotMuzzle> muzzles;
    std::vector<render::SnapshotFootPlant> foot_plants;
    bool animated = false;
#ifdef ALAMO_SIM_HAVE_ANIM
    if (const sim::SimAnimation* a = session.animation())
        if (const sim::GameMode* top = host.modes().top(); top && tactical) {
            animated = true;
            corpses = render::snapshot_corpses(a->corpses(*top), host.frame());
            muzzles = render::snapshot_muzzles(a->muzzles(*top), host.frame());
            foot_plants = render::snapshot_foot_plants(a->events(*top));
        }
#endif
    in.corpses = corpses;
    in.muzzles = muzzles;
    in.foot_plants = foot_plants;
    in.ability_fx = &ability_fx_;
    in.status_bones = status_bones;
    in.target_poses = &target_poses;
    in.types = types_;
    if (!render::fill_snapshot(host, view ? &*view : nullptr, in, *snap, pf)) return out;

    // #1917 (07a): capture the local player's grid geometry and non-allied prevention circles on every space tick
    // so main can toggle the reinforcement overlay immediately even while paused (zero ticks).
    std::shared_ptr<const render::PublishedReinforceOverlay> reinforce_overlay;
    size_t reinforce_bytes = 0;
    if (space_ && view && in.draw_fog) {
        reinforce_overlay = render::capture_reinforce_overlay(*view, local_player_);
        if (reinforce_overlay) reinforce_bytes = render::reinforce_overlay_bytes(*reinforce_overlay);
    }

    if (animated) {
        out.corpses_added = static_cast<uint32_t>(corpses.size());
        for (const render::SnapshotObject& o : snap->objects)
            if ((o.flags & render::kSnapDeathClone) != 0 && (o.flags & render::kSnapDrawable) != 0) ++out.corpses_added;
        out.muzzles = snap->muzzles.size();
    }

    // #1906 (04a): capture sub-mesh visibility, spent flame proxies and evaluated animation poses into the immutable
    // PublishedAppearance so presentation never retains callbacks into GameSession or AnimWorld.
    for (const render::SnapshotObject& o : snap->objects) {
        // binding-consumer: Hide_Sub_Object
        if (const auto hidden = session.hidden_sub_objects(o.id); !hidden.empty())
            appearance->hidden_meshes.emplace(o.id, std::vector<std::string>(hidden.begin(), hidden.end()));
        if (view) {
            // #1294 (0x7061b0 [H]): FLAME_ATTACK (0x2d) still playing after the flaming stopped hides its emitter proxy.
            // ledger: consumes Personal_Flame_Thrower_Ability.Flame_Emitter_Model_Name
            const tactical::abilities::SpecialAbilityDesc* d =
                view->world_clip_type(o.id) == 0x2d ? view->spent_flame(o.id) : nullptr;
            if (d && !d->flame_emitter_model_name.empty())
                appearance->hidden_proxies.emplace(o.id, d->flame_emitter_model_name);
        }
    }
#ifdef ALAMO_RENDER_HAVE_ANIM_DRIVER
    const anim::AnimWorld* world = nullptr;
#ifdef ALAMO_SIM_HAVE_ANIM
    if (const sim::SimAnimation* a = session.animation())
        if (const sim::GameMode* top = host.modes().top()) world = a->find_world(*top);
#endif
    if (world) {
        auto poses = std::make_shared<render::AnimPoseCache>();
        poses->update(world, pf);
        appearance->anim_pose_bytes = poses->byte_size();
        appearance->anim_poses = std::move(poses);
    }
#endif

    size_t hud_bytes = 0;
    std::shared_ptr<const void> hud_payload;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    if (view && (input.hud_view || input.capture_full_hud)) {
        if (capture_hud(session, *snap, input, out)) hud_bytes = last_hud_->retained_bytes();
        hud_payload = last_hud_;
    }
#endif

    std::shared_ptr<const CopiedOrderFacts> order_facts;
    size_t order_facts_bytes = 0;
    std::shared_ptr<const PublishedOverlayRadarBatch> overlay_radar;
    size_t overlay_radar_bytes = 0;
    std::shared_ptr<const BattleSceneFacts> scene_facts;
    size_t scene_facts_bytes = 0;
#ifdef ALAMO_GAME_HAVE_UI
    std::shared_ptr<const PublishedPickView> pick_view;
    size_t pick_view_bytes = 0;
#endif
    if (tactical && types_) {
        if (const sim::TacticalMode* tm = host.modes().top_tactical()) {
            std::span<const objects::ObjectId> sel;
            if (local_player_ >= 0 && static_cast<uint32_t>(local_player_) < host.players())
                sel = host.selection(static_cast<uint8_t>(local_player_));
            auto facts = std::make_shared<CopiedOrderFacts>(capture_order_facts(
                tm->primary(), view ? &*view : nullptr, *types_, local_player_, sel, snap->tick, generation_, mode_instance_));
            order_facts_bytes = facts->retained_bytes();
            order_facts = std::move(facts);
#ifdef ALAMO_GAME_HAVE_UI
            std::array<std::vector<uint32_t>, 10> cgroups;
            if (local_player_ >= 0 && static_cast<uint32_t>(local_player_) < host.players()) {
                for (uint8_t g = 0; g < 10; ++g) {
                    const auto& ids = host.control_group(static_cast<uint8_t>(local_player_), g);
                    cgroups[g].reserve(ids.size());
                    for (const objects::ObjectId oid : ids) cgroups[g].push_back(static_cast<uint32_t>(oid));
                }
            }
            auto pv = std::make_shared<PublishedPickView>(capture_pick_view(
                *tm, view ? &*view : nullptr, *types_, pick_spheres_, local_player_,
                [&session](objects::ObjectId id) { return session.script_hidden(id); }, snap->tick, generation_,
                mode_instance_, &cgroups));
            pick_view_bytes = pv->retained_bytes();
            pick_view = std::move(pv);
#endif
            if (view) {
                auto scene = std::make_shared<BattleSceneFacts>(
                    scene_capture_.capture(*view, tm->primary(), *types_, local_player_, host.players()));
                scene->stats = view->stats();
                scene->orders = session.order_stats();
                scene->selection.assign(sel.begin(), sel.end());
                if (const sim::ShipNames* sn = host.ship_names(); sn && (!ship_names_ || ship_names_->size() != sn->names().size()))
                    ship_names_ = std::make_shared<const std::map<objects::ObjectId, std::string>>(sn->names());  // it only grows
                scene->ship_names = ship_names_;
                scene_facts_bytes = scene->retained_bytes();
                scene_facts = std::move(scene);
                auto orb = std::make_shared<PublishedOverlayRadarBatch>();
                const auto to_pulse = [](const tactical::abilities::LightEffectDesc& l) {
                    render::LightPulse p;
                    p.type = l.type;
                    std::copy(l.color, l.color + 3, p.c1);
                    std::copy(l.color2, l.color2 + 3, p.c2);
                    p.duration = l.duration;
                    p.pulses = l.pulses;
                    return p;
                };
                for (const tactical::abilities::AbilityActivation& a : view->ability_activations()) {
                    if (a.serial <= overlay_pulse_serial_seen_) continue;
                    overlay_pulse_serial_seen_ = a.serial;
                    const tactical::abilities::SpecialAbilityDesc* d = view->special_desc(a.special);
                    if (!d) continue;
                    PublishedAbilityLightEvent ev;
                    ev.serial = a.serial;
                    ev.owner_id = static_cast<uint32_t>(a.id);
                    ev.owner_pulse = to_pulse(d->owner_light);
                    if (a.target != tactical::abilities::kNoObject) {
                        ev.target_id = static_cast<uint32_t>(a.target);
                        ev.target_pulse = to_pulse(d->target_light);
                    }
                    orb->ability_lights.push_back(ev);
                }
                for (const tactical::combat::DamageEvent& dmg : view->damage_events()) {
                    if (dmg.absorbed > 0.0f && dmg.hardpoint != tactical::combat::kHardpointBaseShieldDome)
                        orb->shield_flash_victims.push_back(static_cast<uint32_t>(dmg.victim));
                }
                if (!space_) {
                    for (const render::SnapshotObject& o : snap->objects) {
                        if (o.type >= surface_fx_types_.size() || !surface_fx_types_[o.type] || (o.flags & render::kSnapDying))
                            continue;
                        orb->ground_tints.push_back({static_cast<uint32_t>(o.id), view->unit_hud_status(o.id)});
                    }
                }
#ifdef ALAMO_GAME_HAVE_CONTROLS
                const lua::StoryModel* story_model = nullptr;
#ifdef ALAMO_SIM_HAVE_STORY
                if (const sim::StorySession* story = host.story()) story_model = story->tactical_model();
#endif
                orb->radar = capture_radar_tick(*view, tm->primary(), *types_, hud_types_, local_player_, story_model,
                                                radar_gravity_synced_, radar_gravity_held_);
#endif
                overlay_radar_bytes = orb->retained_bytes();
                overlay_radar = std::move(orb);
            }
        }
    }

    const uint64_t completed_ns = input.completed_ns ? input.completed_ns : steady_now_ns();
    const double copy_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    size_t copy_bytes = render::snapshot_bytes(*snap) + render::appearance_bytes(*appearance) + reinforce_bytes + hud_bytes +
                        order_facts_bytes + overlay_radar_bytes + scene_facts_bytes;
#ifdef ALAMO_GAME_HAVE_UI
    copy_bytes += pick_view_bytes;
#endif

    auto pub = std::make_shared<render::PublishedSnapshot>();
    pub->snapshot = snap;
    pub->table = std::move(table);
    pub->beam_styles = std::move(beam_styles);
    pub->hud_payload = std::move(hud_payload);
    pub->order_facts_payload = std::move(order_facts);
    pub->overlay_radar_payload = std::move(overlay_radar);
    pub->scene_facts_payload = std::move(scene_facts);
#ifdef ALAMO_GAME_HAVE_UI
    pub->pick_view_payload = std::move(pick_view);
#endif
    pub->appearance = std::move(appearance);
    pub->reinforce_overlay = std::move(reinforce_overlay);
    pub->timing.generation = generation_;
    pub->timing.mode_instance = mode_instance_;
    pub->timing.tick = snap->tick;
    pub->timing.completed_ns = completed_ns;
    pub->timing.prior_completed_ns = input.discontinuity ? 0 : prior_completed_ns_;
    pub->timing.period_ms = host.pacing().period_ms();
    pub->timing.paused = session.paused();
    pub->timing.discontinuity = input.discontinuity || !prev_snapshot_;
    pub->copy_bytes = copy_bytes;
    pub->copy_ms = copy_ms;

    out.published = true;
    out.tick = snap->tick;
    out.objects = static_cast<uint32_t>(snap->objects.size());
    out.effects = static_cast<uint32_t>(snap->effects.size());
    out.fog = snap->fog != nullptr;
    out.copy_bytes = copy_bytes;
    out.copy_ms = copy_ms;
    out.snapshot_digest = deterministic_snapshot_digest(*snap);
    deterministic_transient_summary(*snap, out.transient_events, out.transient_digest);
    const uint32_t tick_steps = (!input.discontinuity && prev_snapshot_ && snap->tick > prev_snapshot_->tick)
                                    ? static_cast<uint32_t>(snap->tick - prev_snapshot_->tick)
                                    : 0u;
    out.events = input.events;
    out.events.push_back(render::make_transient_effect_event(*snap, snap->tick, tick_steps));
    out.snapshot = std::move(pub);

    prev_snapshot_ = snap;
    prior_completed_ns_ = completed_ns;
    return out;
}


BattleAudioTickBatch capture_battle_audio_for_session(const GameSession& session, const objects::GameObjectTypes& types,
                                                      int32_t local_player, BattleAudioCapture& audio, bool session_events) {
    const sim::SimHost& host = session.host();
    const sim::TacticalMode* tm = host.modes().top_tactical();
    const auto view = sim::live_battle_view(session.battle());
    if (!tm || !view) return {};
    std::vector<GameAudioHost::AnimSound> anim_sounds;
    std::vector<GameAudioHost::SpinDeath> spin_deaths;
#ifdef ALAMO_SIM_HAVE_ANIM
    if (const sim::SimAnimation* an = session.animation()) {
        if (const sim::GameMode* top = host.modes().top()) {
            for (const sim::SimAnimation::FrameEvent& e : an->events(*top)) {
                if (!e.def || e.def->kind != anim::AnimEventDef::Kind::Sound) continue;
                anim_sounds.push_back({static_cast<uint64_t>(e.id), e.def->name, e.position});
            }
            for (const anim::Corpse& c : an->corpses(*top)) {
                if (c.spin_away) {
                    spin_deaths.push_back(
                        {static_cast<uint64_t>(c.id), static_cast<objects::TypeIndex>(c.info.object_type),
                         {c.info.position[0], c.info.position[1], c.info.position[2]}});
                }
            }
        }
    }
#endif
    BattleAudioCaptureInput ain;
    ain.local_player = local_player;
    ain.corruption_mission = session.battles() && session.battles()->active_corruption_player() >= 0;
    ain.advance_sim_tick = session_events;
    ain.script_hidden = [&session](objects::ObjectId id) { return session.script_hidden(id); };
    ain.anim_sounds = anim_sounds;
    ain.spin_deaths = spin_deaths;
    if (session_events) ain.presentation_events = &session.presentation_events();
    return audio.tick(*view, tm->primary(), types, ain);
}

BattleNoticeTickBatch capture_battle_notices_for_session(const GameSession& session, int32_t local_player, const BattleAudioCapture& audio,
                                                         BattleObservers& observers, const std::function<float(objects::TypeIndex)>& shot_z_adjust,
                                                         std::span<const Vec3> base_attack_pings) {
    const sim::TacticalMode* tm = session.host().modes().top_tactical();
    const auto view = sim::live_battle_view(session.battle());
    if (!tm || !view) return {};
    BattleNoticeCaptureInput in;
    in.tick = session.host().frame();
    in.local_player = local_player;
    in.corruption_mission = session.battles() && session.battles()->active_corruption_player() >= 0;
    in.shot_z_adjust = shot_z_adjust;
    in.base_attack_pings = base_attack_pings;
    if (session.spec().kind == SessionKind::Campaign) in.galaxy = session.galaxy();
    in.faction = audio.faction(local_player);
    return capture_battle_notices_tick(*view, tm->primary(), observers, in);
}

BattleStreamsCaptureResult capture_battle_streams_for_session(
    const GameSession& session, const objects::GameObjectTypes& types, int32_t local_player,
    BattleAudioCapture& audio, BattleObservers& observers, const std::function<float(objects::TypeIndex)>& shot_z_adjust) {
    BattleStreamsCaptureResult res;
    const sim::TacticalMode* tm = session.host().modes().top_tactical();
    const auto view = sim::live_battle_view(session.battle());
    if (!tm || !view) return res;

    const auto ta0 = std::chrono::steady_clock::now();
    res.audio = capture_battle_audio_for_session(session, types, local_player, audio, true);
    res.audio_copy_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ta0).count();

    const auto tn0 = std::chrono::steady_clock::now();
    res.notices = capture_battle_notices_for_session(session, local_player, audio, observers, shot_z_adjust);
    res.notice_copy_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tn0).count();
    return res;
}

}  // namespace alamo::game
