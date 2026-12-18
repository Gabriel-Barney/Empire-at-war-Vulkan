// #1905 (03): extracted battle snapshot producer (see battle_capture.hpp).
#include "battle_capture.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

#include "alamo/lua/presentation.hpp"
#include "alamo/render/map_scene.hpp"
#include "alamo/render/reinforce_mask.hpp"
#include "alamo/render/snapshot_fill.hpp"
#ifdef ALAMO_RENDER_HAVE_ANIM_DRIVER
#include "alamo/render/anim/anim_pose_cache.hpp"
#endif
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/sim/battle_records.hpp"
#include "alamo/sim/story_session.hpp"
#include "alamo/sim/sim_host.hpp"

namespace alamo::game {

namespace {
// SnapshotEffect::percent of a lobbing charge-up particle [port: one free key next to kEffectJamming].
constexpr uint8_t kEffectLobChargeup = 239;

uint64_t steady_now_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}
}  // namespace

BattleCapture::BattleCapture(BattleCaptureConfig cfg)
    : table_(std::move(cfg.table)),
      beam_styles_(std::move(cfg.beam_styles)),
      types_(cfg.types),
      local_player_(cfg.local_player),
      space_(cfg.space),
      generation_(cfg.generation),
      mode_instance_(cfg.mode_instance),
      status_bones_(std::move(cfg.status_bones)),
      target_poses_(cfg.target_poses) {
#ifdef ALAMO_GAME_HAVE_UI
    if (types_) pick_radii_ = mouse_sphere_radii(*types_);
#endif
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
    prior_completed_ns_ = 0;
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
    if (view && input.hud_view) {
        const auto hud_t0 = std::chrono::steady_clock::now();
        const sim::TacticalMode* tm = host.modes().top_tactical();
        const objects::ObjectStore* store = tm ? &tm->primary() : nullptr;
        std::vector<ui::HudUnit> snap_drawn;
        std::span<const ui::HudUnit> drawn = input.hud_drawn;
        if (drawn.empty()) {
            snap_drawn.reserve(snap->objects.size());
            for (const render::SnapshotObject& o : snap->objects) {
                ui::HudUnit u;
                u.id = static_cast<uint32_t>(o.id);
                u.type = o.type;
                u.owner = o.owner;
                u.position = {o.position.x, o.position.y, o.position.z};
                u.health = o.health_fraction;
                u.fog_hidden = (o.flags & render::kSnapFogHidden) != 0;
                u.contained = (o.flags & render::kSnapContained) != 0;
                u.background = (o.flags & render::kSnapBackground) != 0;
                snap_drawn.push_back(u);
            }
            drawn = snap_drawn;
        }
        const bool changed = hud_scratch_.capture(snap->tick, *view, store, *input.hud_view, drawn);
        if (changed || !last_hud_) {
            last_hud_ = hud_scratch_.clone_immutable();
            hud_bytes = last_hud_->retained_bytes();
        }
        out.hud_copy_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - hud_t0).count();
        out.hud_alloc_bytes = hud_scratch_.allocated_bytes();
        out.hud_retained_bytes = last_hud_ ? last_hud_->retained_bytes() : 0;
        hud_payload = last_hud_;
    }
#endif

    std::shared_ptr<const CopiedOrderFacts> order_facts;
    size_t order_facts_bytes = 0;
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
            const std::vector<float> radii = mouse_sphere_radii(*types_);
            auto pv = std::make_shared<PublishedPickView>(capture_pick_view(
                *tm, view ? &*view : nullptr, *types_, radii, local_player_,
                [&session](objects::ObjectId id) { return session.script_hidden(id); }, snap->tick, generation_,
                mode_instance_, &cgroups));
            pick_view_bytes = pv->retained_bytes();
            pick_view = std::move(pv);
#endif
        }
    }

    const uint64_t completed_ns = input.completed_ns ? input.completed_ns : steady_now_ns();
    const double copy_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    size_t copy_bytes = render::snapshot_bytes(*snap) + render::appearance_bytes(*appearance) + reinforce_bytes + hud_bytes + order_facts_bytes;
#ifdef ALAMO_GAME_HAVE_UI
    copy_bytes += pick_view_bytes;
#endif

    auto pub = std::make_shared<render::PublishedSnapshot>();
    pub->snapshot = snap;
    pub->table = std::move(table);
    pub->beam_styles = std::move(beam_styles);
    pub->hud_payload = std::move(hud_payload);
    pub->order_facts_payload = std::move(order_facts);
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

}  // namespace alamo::game