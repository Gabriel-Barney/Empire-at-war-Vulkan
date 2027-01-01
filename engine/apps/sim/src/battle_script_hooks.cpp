// #815 (ARCH3): one wiring of the battle script hooks (battle_script_hooks.hpp).
#include "alamo/sim/battle_script_hooks.hpp"

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

#include "alamo/sim/game_modes.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/sim/tactical_battle.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

namespace {
constexpr HookWire N = HookWire::none;
constexpr HookWire B = HookWire::battle;
constexpr HookWire H = HookWire::host;

// Which VM gets which hook. Columns: story VMs, added for object-script sessions, AI VMs, and for a hook the story VMs get
// and the AI VMs do not, why (#816, from #808's classification: a hook is wired for the AI VMs when a shipped battle-AI
// script reaches it, otherwise left unwired with kNoShippedAiCaller). The AI VMs' wiring is BattleAi's constructor; with
// the AI lane on it also layers the captured-view reads and queued writes on top (BattleAi::wrap_lane_hooks).
constexpr std::string_view kR = kNoShippedAiCaller;
constexpr BattleScriptHookRow kTable[] = {
    // name                                          story object_scripts ai
    {"ObjectBridge.is_enemy",                           B, N, B},
    {"ObjectBridge.garrison_spawn_changed",             B, N, B},
    {"ObjectBridge.representative_type",                B, N, B},
    {"ObjectBridge.team_company_type",                  B, N, B},
    {"ObjectBridge.map_hint",                           B, N, B},
    {"ObjectBridge.reinforce_facing",                   B, N, B},
    {"ObjectBridge.ship_name",                          B, N, B},  // #816: was wired for the AI VMs outside the table (CampaignBattles::ai_begin)
    {"ObjectBridge.anim_frame",                         B, N, N, kR},
    {"ObjectBridge.spawn_ability_target",               B, N, B},
    {"ObjectBridge.raise_order_replaced",               B, N, B},
    {"ObjectBridge.container_of",                       B, N, B},  // #816 (lane: the captured garrisons)
    {"ObjectBridge.contents_of",                        B, N, B},  // #816 (lane: the captured garrisons)
    {"ObjectBridge.order_finished",                     N, B, B},
    {"ObjectBridge.invulnerable_changed",               N, B, N, kR},
    {"ObjectBridge.opportunity_fire_changed",           N, B, B},
    {"ObjectBridge.prevent_ai_usage",                   N, H, N, kR},
    {"ObjectBridge.evaluate_player",                    H, H, N, "AI VMs use AiTacticalScriptHost directly"},
    {"ObjectBridge.evaluate_object",                    N, H, N, "AI VMs use AiTacticalScriptHost directly"},
    {"ObjectBridge.has_model",                          N, B, N, kR},
    {"ObjectBridge.spawn_facing",                       N, B, N, kR},
    {"ObjectBridge.spawn_from_pool",                    B, N, N, kR},  // #1175: story scripts only (Felucia, Underworld M07 / M12)
    {"ObjectBridge.reinforce",                          B, N, N, kR},  // #1174: story ReinforceList, SandCrawler / MarkerTrigger objects
    {"ObjectBridge.reinforcement_done",                 B, N, N, kR},  // #1174: the Reinforce_Unit block's completion
    {"ScriptWeaponHooks.weapon_readiness",              B, N, B},
    {"ScriptWeaponHooks.begin_targeting",               B, N, B},
    {"ScriptWeaponHooks.fire_at_object",                B, N, B},
    {"ScriptWeaponHooks.fire_lobbing_at",               B, N, B},
    {"ScriptWeaponHooks.special_weapons_allowed",       B, N, B},
    {"ScriptWeaponHooks.station_readiness",             B, N, B},  // #816 (lane: the captured readiness)
    {"ScriptWeaponHooks.station_fire",                  B, N, B},  // #816 (lane: queued, answered from the captured can-fire test)
    {"ScriptWeaponHooks.tsw_state",                     B, N, B},
    {"ScriptWeaponHooks.tsw_fire",                      B, N, B},
    {"ScriptMovementHooks.engines_online",              B, N, B},
    {"ScriptMovementHooks.teleport",                    B, N, B},
    {"ScriptMovementHooks.face_immediate",              B, N, B},
    {"ScriptMovementHooks.movement_first_lock",         B, N, B},
    {"ScriptMovementHooks.hyperspace_out_link",         B, N, B},
    {"ScriptMovementHooks.cancel_hyperspace",           B, N, N, kR},
    {"ScriptMovementHooks.cinematic_arrival",           B, N, N, kR},
    {"ScriptMovementHooks.cinematic_hyperspace_in",     B, N, N, kR},
    {"ScriptMovementHooks.resume_hyperspace_in",        H, N, N, kR},
    {"ScriptMovementHooks.retreat_increment_frames",    B, N, B},
    {"ScriptMovementHooks.request_retreat",             B, N, N, kR},  // [port] an AI script's Retreat is refused
    {"ScriptMovementHooks.move_to",                     B, N, H},
    {"ScriptMovementHooks.move_goal",                   B, N, B},
    {"ScriptCombatHooks.in_hero_clash",                 B, N, B},
    {"ScriptCombatHooks.hero_clash_locked",             B, N, B},
    {"ScriptCombatHooks.release_hero_clash_lock",       B, N, B},
    {"ScriptCombatHooks.can_garrison_fire",             B, N, N, kR},
    {"ScriptCombatHooks.projectile_types",              B, N, B},
    {"ScriptCombatHooks.current_projectile",            B, N, B},
    {"ScriptCombatHooks.should_switch_weapons",         B, N, B},
    {"ScriptCombatHooks.energy",                        B, N, B},
    {"ScriptCombatHooks.rate_of_damage",                B, N, B},
    {"ScriptCombatHooks.time_till_dead",                B, N, B},
    {"ScriptCombatHooks.final_blow_player",             B, N, B},
    {"ScriptEnvironmentHooks.ground_height",            B, N, B},
    {"ScriptEnvironmentHooks.set_new_environment",      B, N, B},
    {"ScriptEnvironmentHooks.set_cinematic_environment",B, N, B},
    {"ScriptEnvironmentHooks.point_in_field",           B, N, B},
    {"ScriptEnvironmentHooks.nearest_field",            B, N, B},
    {"ScriptEnvironmentHooks.object_in_field",          B, N, B},
    {"ScriptEnvironmentHooks.opposite_sides_of_shield", B, N, B},
    {"ScriptEnvironmentHooks.opposite_sides_of_shield4",B, N, B},
    {"ScriptEnvironmentHooks.force_weather",            B, N, B},
    {"ScriptBuildPadHooks.build",                       B, N, B},
    {"ScriptBuildPadHooks.build_pad_contents",          B, N, B},
    {"ScriptBuildPadHooks.lock_build_pad",              B, N, B},
    {"ScriptStrikeHooks.orbital_bombardment",           B, N, B},
    {"ScriptStrikeHooks.bombing_run",                   B, N, B},
    {"ScriptStrikeHooks.bombing_run_available",         B, N, B},
    {"ScriptStrikeHooks.bombardment_available",         B, N, B},
    {"ScriptStrikeHooks.bombing_run_finished",          B, N, B},
    {"ScriptStrikeHooks.bombing_run_result",            B, N, B},
    {"ScriptStrikeHooks.set_bombing_run_disabled",      B, N, B},
    {"ScriptStrikeHooks.set_bombardment_disabled",      B, N, B},
    {"ScriptStrikeHooks.remove_bombardment",            B, N, B},
    {"ScriptGalacticHooks.battle_planet_corruption",    H, N, H},  // #816 (lane: captured)
    {"FogScriptHooks.object",                           B, N, B},
    {"FogScriptHooks.object_hidden",                    B, N, B},
    {"FogScriptHooks.set_globals",                      H, N, N, "Disable_Rendering's fallback without a fog (the story host's switches); the AI VMs always have the battle's fog"},
};
}  // namespace

std::span<const BattleScriptHookRow> battle_script_hook_table() { return kTable; }

HookWire battle_script_hook_wire(BattleVm vm, std::string_view name) {
    for (const BattleScriptHookRow& r : kTable) {
        if (r.name != name) continue;
        if (vm == BattleVm::Ai) return r.ai;
        if (r.story != HookWire::none || vm == BattleVm::Story) return r.story;
        return r.object_scripts;
    }
    return HookWire::none;
}

// Each hook's one implementation. `src` resolves the battle, its mode and a handle's id when the script calls, so a hook
// built before the battle's mode is the host's current one (the story bridge before map load) and a hook outliving the
// battle (the story bridge between battles) give their "no battle" answers.
void wire_battle_script_hooks(BattleVm vm, BattleScriptHookSource source, const BattleScriptHookSlots& out) {
    const auto src = std::make_shared<const BattleScriptHookSource>(std::move(source));
    const auto wire = [vm](std::string_view name) { return battle_script_hook_wire(vm, name); };
    const auto wired = [&wire](std::string_view name) { return wire(name) != HookWire::none; };
    lua::ObjectBridge& b = out.bridge;
    lua::ScriptHooks& k = out.hooks;

    // ---- ObjectBridge ----
    if (wired("ObjectBridge.is_enemy"))
        b.is_enemy = [src](int32_t x, int32_t y) {
            TacticalBattle* bt = src->battle();
            return bt && bt->combat().is_enemy(x, y);
        };
    if (wired("ObjectBridge.garrison_spawn_changed"))  // Lua Set_Garrison_Spawn -> hangar spawn flag
        b.garrison_spawn_changed = [src](objects::ObjectHandle o, bool on) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            if (bt && tm && tm->primary().alive(o)) bt->set_garrison_spawn(tm->primary().id(o), on);
        };
    // Find_All_Objects_Of_Type / Find_Nearest match TEAM containers on their company / team type.
    if (wired("ObjectBridge.representative_type"))
        b.representative_type = [src](objects::ObjectHandle o) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return (bt && tm && tm->primary().exists(o)) ? bt->representative_type(tm->primary().id(o)) : objects::kNone;
        };
    // Get_Game_Scoring_Type answers a TEAM container's company type.
    if (wired("ObjectBridge.team_company_type"))
        b.team_company_type = [src](objects::ObjectHandle o) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return (bt && tm && tm->primary().exists(o)) ? bt->team_company_type(tm->primary().id(o)) : objects::kNone;
        };
    // q6 t28 (TERRAIN_WATER_POST 1.6): Find_Hint / Get_Hint see the map objects' .ted hint names.
    if (wired("ObjectBridge.map_hint"))
        b.map_hint = [src](objects::ObjectHandle o) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return (bt && tm && tm->primary().exists(o)) ? bt->map_hint(tm->primary().id(o)) : std::string_view();
        };
    // the Reinforce_Unit stand-in faces the owner's entry-facing record (TACTICAL_COMBAT §3.1.1 "other spawns").
    if (wired("ObjectBridge.reinforce_facing"))
        b.reinforce_facing = [src](int32_t player) {
            TacticalBattle* bt = src->battle();
            return bt ? bt->player_drop_facing(player) : Vec3{1.0f, 0.0f, 0.0f};
        };
    // Get_Name (the host's ship names, MCX8_BINDINGS_OBJECTS §"Ship names").
    if (wired("ObjectBridge.ship_name"))
        b.ship_name = [src](objects::ObjectHandle o) {
            const TacticalMode* tm = src->mode();
            return tm ? src->host->ship_name_of(tm->primary(), o) : std::string_view();
        };
    if (wired("ObjectBridge.anim_frame")) b.anim_frame = [src] { return src->host->frame(); };
    // L1/S4 wave 2b / S7 t32 (AI_TACTICAL §7.3.3 part 6): Dummy_Barrage_Target for Lua position-targeted abilities.
    if (wired("ObjectBridge.spawn_ability_target"))
        b.spawn_ability_target = [src](Vec3 p, int32_t owner) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return (bt && tm) ? bt->spawn_dummy_target(*tm, owner, p, src->host->random().synced()) : objects::kNoObjectId;
        };
    // S7 t31 (AI_TACTICAL §7.3.3): a VM's own Activate_Ability raises signal 0xb through the battle.
    if (wired("ObjectBridge.raise_order_replaced"))
        b.raise_order_replaced = [src](objects::ObjectId id) {
            if (TacticalBattle* bt = src->battle()) bt->raise_order_replaced(id);
        };
    // S4: garrison containment (Is_In_Garrison, Has_Garrison, Get_Garrisoned_Units, Eject_Garrison, Get_Parent_Object): a
    // garrisoned unit's container is its holder, a holder's contents its occupants (entry order); other objects keep the
    // store's container links.
    if (wired("ObjectBridge.container_of"))
        b.container_of = [src](objects::ObjectHandle o) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            if (!tm || !bt) return objects::ObjectHandle{};
            const objects::ObjectStore& s2 = tm->primary();
            if (!s2.exists(o)) return objects::ObjectHandle{};
            const objects::ObjectId holder = bt->garrison_holder_of(s2.id(o));
            return holder != objects::kNoObjectId ? s2.find(holder) : s2.container(o);
        };
    if (wired("ObjectBridge.contents_of"))
        b.contents_of = [src](objects::ObjectHandle o) {
            std::vector<objects::ObjectHandle> res;
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            if (!tm || !bt) return res;
            const objects::ObjectStore& s2 = tm->primary();
            if (!s2.exists(o)) return res;
            for (const objects::ObjectId id : bt->garrisoned_units(s2.id(o))) res.push_back(s2.find(id));
            if (!res.empty()) return res;
            for (const objects::ObjectHandle m : s2.all_objects())
                if (s2.container(m) == o) res.push_back(m);
            return res;
        };
    if (wired("ObjectBridge.order_finished"))
        b.order_finished = [src](objects::ObjectId id, uint32_t) {
            TacticalBattle* bt = src->battle();
            return !bt || std::ranges::none_of(bt->mover_views(id), &tactical::movement::UnitView::has_goal);
        };
    // q6 (OBJECT_SCRIPTS §10.1-10.3): Make_Invulnerable -> combat's damage-kind gate, Prevent_AI_Usage -> the owner's AI free
    // store, Hide -> the model test.
    if (wired("ObjectBridge.invulnerable_changed"))
        b.invulnerable_changed = [src](objects::ObjectHandle u, bool on) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            if (bt && tm && tm->primary().alive(u)) bt->script_invulnerable(tm->primary().id(u), on);
        };
    if (wired("ObjectBridge.opportunity_fire_changed"))  // Lua Prevent_Opportunity_Fire
        b.opportunity_fire_changed = [src](objects::ObjectHandle u, bool on) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            if (bt && tm && tm->primary().alive(u)) bt->script_opportunity_fire(tm->primary().id(u), on);
        };
    if (wired("ObjectBridge.prevent_ai_usage")) b.prevent_ai_usage = src->prevent_ai_usage;
    if (wired("ObjectBridge.evaluate_player")) b.evaluate_player = src->evaluate_player;
    if (wired("ObjectBridge.evaluate_object")) b.evaluate_object = src->evaluate_object;
    if (wired("ObjectBridge.has_model"))
        b.has_model = [src](objects::ObjectHandle u) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return !bt || !tm || bt->script_has_model(*tm, u);
        };
    // #1175: Spawn_From_Reinforcement_Pool takes the unit out of the player's reinforcement pool.
    if (wired("ObjectBridge.spawn_from_pool"))
        b.spawn_from_pool = [src](objects::TypeIndex type, int32_t player, Vec3 pos) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return bt && tm ? bt->script_spawn_from_pool(*tm, type, player, pos, src->host->random().synced())
                            : std::vector<objects::ObjectHandle>{};
        };
    // #1174: Reinforce_Unit drops the type from the pool (landing transport / space arrival); nil on a refusal.
    if (wired("ObjectBridge.reinforce"))
        b.reinforce = [src](const lua::ReinforceRequest& r) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return bt && tm && bt->script_reinforce(*tm, r.type, r.player, r.has_location, r.position, r.obey_zones, r.id,
                                                     src->host->random().synced());
        };
    if (wired("ObjectBridge.reinforcement_done"))
        b.reinforcement_done = [src](uint32_t id, std::vector<objects::ObjectId>& units) {
            const TacticalBattle* bt = src->battle();
            return bt && bt->script_reinforce_done(id, units);
        };
    if (wired("ObjectBridge.spawn_facing"))
        b.spawn_facing = [src](Vec3 pos) {
            TacticalBattle* bt = src->battle();
            return bt ? bt->script_spawn_facing(pos) : Vec3{1.0f, 0.0f, 0.0f};
        };

    // ---- ScriptHooks (script_hooks.hpp, by domain): the battle's L1 systems (tactical_battle.hpp "L1 systems") ----
    if (wired("ScriptWeaponHooks.weapon_readiness"))
        k.weapon_readiness = [src](objects::ObjectHandle w) {
            TacticalBattle* bt = src->battle();
            return bt ? bt->sw_readiness(src->id_of(w)) : -1.0f;
        };
    if (wired("ScriptWeaponHooks.begin_targeting"))
        k.begin_targeting = [src](objects::ObjectHandle w) {
            TacticalBattle* bt = src->battle();
            return bt && bt->sw_begin_targeting(src->id_of(w));
        };
    if (wired("ScriptWeaponHooks.fire_at_object"))
        k.fire_at_object = [src](objects::ObjectHandle w, objects::ObjectHandle t) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return bt && tm && bt->sw_fire_at_object(*tm, src->id_of(w), src->id_of(t));
        };
    if (wired("ScriptWeaponHooks.fire_lobbing_at"))
        k.fire_lobbing_at = [src](objects::ObjectHandle w, Vec3 p) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return bt && tm && bt->sw_fire_lobbing_at(*tm, src->id_of(w), p);
        };
    if (wired("ScriptWeaponHooks.special_weapons_allowed"))
        k.special_weapons_allowed = [src](int32_t player) {
            TacticalBattle* bt = src->battle();
            return !bt || bt->special_weapons_allowed(player);
        };
    // S8: Fire_Special_Weapon on a space station (legacy docs/re/SCRIPT_GAPS.md §1.1 step 5) -> the battle's CombatSystem (the
    // can-fire test refuses targets hidden from the station's owner with force 1).
    if (wired("ScriptWeaponHooks.station_readiness"))
        k.station_readiness = [src](objects::ObjectHandle h) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return (bt && tm) ? bt->combat().special_weapon_readiness(tm->primary().id(h)) : -1.0f;
        };
    if (wired("ScriptWeaponHooks.station_fire"))
        k.station_fire = [src](objects::ObjectHandle h, objects::ObjectHandle t, int32_t) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            if (!bt || !tm) return false;
            const objects::ObjectStore& s = tm->primary();
            return bt->station_special_weapon_fire(s.id(h), s.id(t));
        };
    if (wired("ScriptWeaponHooks.tsw_state"))
        k.tsw_state = [src](objects::ObjectHandle t) {
            TacticalBattle* bt = src->battle();
            return bt ? bt->tsw_state(src->id_of(t)) : -1;
        };
    if (wired("ScriptWeaponHooks.tsw_fire"))
        k.tsw_fire = [src](objects::ObjectHandle t) {
            TacticalBattle* bt = src->battle();
            return bt && bt->tsw_fire(src->id_of(t));
        };
    if (wired("ScriptMovementHooks.engines_online"))
        k.engines_online = [src](objects::ObjectHandle u) {
            TacticalBattle* bt = src->battle();
            return bt ? bt->engines_online(src->id_of(u)) : -1;
        };
    if (wired("ScriptEnvironmentHooks.ground_height"))
        k.ground_height = [src](float x, float y) {
            TacticalBattle* bt = src->battle();
            return bt ? bt->ground_height(x, y) : -3.0e38f;
        };
    if (wired("ScriptMovementHooks.teleport"))
        k.teleport = [src](objects::ObjectHandle u, Vec3 p, Vec3 f) {
            TacticalBattle* bt = src->battle();
            if (TacticalMode* tm = src->mode(); bt && tm) bt->teleport(*tm, src->id_of(u), p, f);
        };
    if (wired("ScriptMovementHooks.face_immediate"))  // storyb t11: movement facing, presentation
        k.face_immediate = [src](objects::ObjectHandle u, Vec3 f) {
            TacticalBattle* bt = src->battle();
            if (TacticalMode* tm = src->mode(); bt && tm) bt->face_immediate(*tm, src->id_of(u), f);
        };
    if (wired("ScriptMovementHooks.movement_first_lock"))  // cu8l t02: Lock_Current_Orders' first lock
        k.movement_first_lock = [src](objects::ObjectHandle u) {
            TacticalBattle* bt = src->battle();
            if (TacticalMode* tm = src->mode(); bt && tm) bt->script_first_lock(*tm, src->id_of(u));
        };
    if (wired("ScriptMovementHooks.cancel_hyperspace"))
        k.cancel_hyperspace = [src](objects::ObjectHandle u) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return bt && tm && bt->cancel_hyperspace(*tm, src->id_of(u));
        };
    if (wired("ScriptMovementHooks.cinematic_arrival"))
        k.cinematic_arrival = [src](objects::ObjectHandle u) {
            TacticalBattle* bt = src->battle();
            return bt && bt->cinematic_arrival(src->id_of(u));
        };
    if (wired("ScriptMovementHooks.cinematic_hyperspace_in"))
        k.cinematic_hyperspace_in = [src](objects::ObjectHandle u, int32_t delay) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return bt && tm && bt->cinematic_hyperspace_in(*tm, src->id_of(u), delay);
        };
    // Hyperspace_Away / Start_Cinematic_Space_Retreat
    if (wired("ScriptMovementHooks.hyperspace_out_link"))
        k.hyperspace_out_link = [src](objects::ObjectHandle u, int32_t delay, bool keep) {
            TacticalBattle* bt = src->battle();
            return bt && bt->hyperspace_out(src->id_of(u), delay, keep);
        };
    if (wired("ScriptMovementHooks.resume_hyperspace_in")) k.resume_hyperspace_in = src->resume_hyperspace_in;  // story t12
    if (wired("ScriptEnvironmentHooks.set_new_environment"))  // cu8g t03
        k.set_new_environment = [src](int32_t index) {
            if (TacticalBattle* bt = src->battle()) bt->set_environment(index);
        };
    if (wired("ScriptEnvironmentHooks.set_cinematic_environment"))  // ui2 t08
        k.set_cinematic_environment = [src](bool on) {
            if (TacticalBattle* bt = src->battle()) bt->set_cinematic_environment(on);
        };
    if (wired("ScriptMovementHooks.retreat_increment_frames"))
        k.retreat_increment_frames = [src](int32_t player) {
            TacticalBattle* bt = src->battle();
            return bt ? bt->retreat_increment_frames(player) : 0;
        };
    if (wired("ScriptMovementHooks.request_retreat"))
        k.request_retreat = [src](int32_t player) {
            TacticalBattle* bt = src->battle();
            return bt ? static_cast<int32_t>(bt->script_request_retreat(player)) : -1;
        };

    // ---- ScriptHooks: fields, weather, Divert, hero clashes, build pads, combat queries, land strikes ----
    // Space fields (Is_In_* / Is_Point_In_* / Find_Nearest_Space_Field): the battle's field index (kField* bits are the Lua
    // mask bits).
    if (wired("ScriptEnvironmentHooks.point_in_field"))
        k.point_in_field = [src](Vec3 p, uint32_t mask) {
            TacticalBattle* bt = src->battle();
            return bt && (bt->field_kinds_at(p.x, p.y) & mask) != 0;
        };
    if (wired("ScriptEnvironmentHooks.nearest_field"))
        k.nearest_field = [src](Vec3 p, uint32_t mask) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            if (!bt || !tm) return objects::ObjectHandle{};
            const objects::ObjectId id = bt->nearest_field(p.x, p.y, mask);
            return id == objects::kNoObjectId ? objects::ObjectHandle{} : tm->primary().find(id);
        };
    if (wired("ScriptEnvironmentHooks.object_in_field"))
        k.object_in_field = [src](objects::ObjectHandle o, uint32_t kind) {
            TacticalBattle* bt = src->battle();
            return bt ? bt->object_in_field(src->id_of(o), kind) : -1;
        };
    if (wired("ScriptEnvironmentHooks.opposite_sides_of_shield"))  // 2-argument form: no player filter
        k.opposite_sides_of_shield = [src](Vec3 a, Vec3 c, int32_t) {
            TacticalBattle* bt = src->battle();
            return bt && bt->opposite_sides_of_shield(a, c, -1, true);
        };
    if (wired("ScriptEnvironmentHooks.opposite_sides_of_shield4"))
        k.opposite_sides_of_shield4 = [src](Vec3 a, Vec3 c, int32_t player, bool friendly) {
            TacticalBattle* bt = src->battle();
            return bt && bt->opposite_sides_of_shield(a, c, player, friendly);
        };
    if (wired("ScriptEnvironmentHooks.force_weather"))
        k.force_weather = [src]() {
            TacticalBattle* bt = src->battle();
            return bt && bt->force_weather(src->host->random().synced());
        };
    // Divert / Is_On_Diversion (L1_S4_REMAINING §2.3): a one-unit order_move of the unit's owner; the goal is the movement
    // system's current goal. The AI VMs: their host's AI move (HookWire::host).
    switch (wire("ScriptMovementHooks.move_to")) {
        case HookWire::battle:
            k.move_to = [src](objects::ObjectHandle u, Vec3 p) {
                TacticalBattle* bt = src->battle();
                TacticalMode* tm = src->mode();
                if (!bt || !tm || !tm->primary().alive(u)) return false;
                const objects::ObjectId id = tm->primary().id(u);
                const int32_t owner = tm->primary().owner(u);
                const objects::ObjectId one[] = {id};
                return owner >= 0 && bt->order_move(*tm, static_cast<uint8_t>(owner), one, p.x, p.y, src->host->random().synced()) ==
                                         commands::RejectReason::None;
            };
            break;
        case HookWire::host: k.move_to = src->move_to; break;
        case HookWire::none: break;
    }
    if (wired("ScriptMovementHooks.move_goal"))
        k.move_goal = [src](objects::ObjectHandle u, Vec3& goal) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            if (!bt || !tm || !tm->primary().alive(u)) return false;
            const objects::ObjectId id = tm->primary().id(u);
            if (!bt->movement().has_unit(id)) return false;
            const tactical::movement::UnitView v = bt->movement().view(id);
            if (!v.has_goal) return false;
            goal = Vec3{v.order_goal.x, v.order_goal.y, 0.0f};
            return true;
        };
    if (wired("ScriptCombatHooks.in_hero_clash"))  // s78n t06
        k.in_hero_clash = [src](objects::ObjectHandle u) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            if (!bt || !tm || !tm->primary().alive(u)) return false;
            const objects::ObjectId id = tm->primary().id(u);
            return bt->combat().has_unit(id) && (bt->combat().flags(id) & tactical::combat::kUnitHeroClash) != 0;
        };
    if (wired("ScriptCombatHooks.hero_clash_locked"))  // s78n t06 review
        k.hero_clash_locked = [src](objects::ObjectHandle u) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return bt && tm && tm->primary().alive(u) && bt->hero_clash_locked(tm->primary().id(u));
        };
    if (wired("ScriptCombatHooks.release_hero_clash_lock"))  // s78n t06 review: a TEAM Unlock
        k.release_hero_clash_lock = [src](objects::ObjectHandle u) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return bt && tm && tm->primary().alive(u) && bt->release_hero_clash_lock(tm->primary().id(u));
        };
    // Int-final: build pads (Build / Get_Build_Pad_Contents / Lock_Build_Pad_Contents -> the battle's pad host).
    if (wired("ScriptBuildPadHooks.build"))
        k.build = [src](objects::ObjectHandle pad, objects::TypeIndex t, bool check) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return (bt && tm) ? bt->pad_build(*tm, src->id_of(pad), t, check) : -1;
        };
    if (wired("ScriptBuildPadHooks.build_pad_contents"))
        k.build_pad_contents = [src](objects::ObjectHandle pad) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            if (!bt || !tm) return objects::ObjectHandle{};
            const objects::ObjectId id = bt->pad_contents(src->id_of(pad));
            return id == objects::kNoObjectId ? objects::ObjectHandle{} : tm->primary().find(id);
        };
    if (wired("ScriptBuildPadHooks.lock_build_pad"))
        k.lock_build_pad = [src](objects::ObjectHandle pad, bool lock) {
            if (TacticalBattle* bt = src->battle()) bt->pad_lock(src->id_of(pad), lock);
        };
    if (wired("ScriptCombatHooks.can_garrison_fire"))
        k.can_garrison_fire = [src](objects::ObjectHandle u) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return bt && tm && bt->can_garrison_fire(tm->primary().id(u));
        };
    if (wired("ScriptCombatHooks.projectile_types"))
        k.projectile_types = [src](objects::ObjectHandle u) {
            TacticalBattle* bt = src->battle();
            return bt ? bt->projectile_types(src->id_of(u)) : std::vector<objects::TypeIndex>{};
        };
    if (wired("ScriptCombatHooks.current_projectile"))
        k.current_projectile = [src](objects::ObjectHandle u) {
            TacticalBattle* bt = src->battle();
            return bt ? bt->current_projectile(src->id_of(u)) : objects::kNone;
        };
    if (wired("ScriptCombatHooks.should_switch_weapons"))  // aitac t06
        k.should_switch_weapons = [src](objects::ObjectHandle u, objects::ObjectHandle t) {
            TacticalBattle* bt = src->battle();
            return bt ? bt->should_switch_weapons(src->id_of(u), t ? src->id_of(t) : objects::kNoObjectId) : int32_t{0};
        };
    if (wired("ScriptCombatHooks.energy"))
        k.energy = [src](objects::ObjectHandle u) {
            TacticalBattle* bt = src->battle();
            if (!bt || !src->mode()) return -1.0f;
            const objects::ObjectId id = src->id_of(u);
            return bt->combat().has_unit(id) ? bt->combat().energy(id) : -1.0f;
        };
    if (wired("ScriptCombatHooks.rate_of_damage"))
        k.rate_of_damage = [src](objects::ObjectHandle u) {
            TacticalBattle* bt = src->battle();
            return bt ? bt->rate_of_damage(src->id_of(u)) : -1.0;
        };
    if (wired("ScriptCombatHooks.time_till_dead"))
        k.time_till_dead = [src](objects::ObjectHandle u) {
            TacticalBattle* bt = src->battle();
            return bt ? bt->time_till_dead(src->id_of(u)) : -1.0;
        };
    if (wired("ScriptCombatHooks.final_blow_player"))
        k.final_blow_player = [src](objects::ObjectHandle o) {
            TacticalBattle* bt = src->battle();
            return bt ? bt->final_blow_player(src->id_of(o)) : -1;
        };
    // ref5 t04 (Get_Bribe_Cost, §2.8): the battle planet of the parent galactic mode, corrupted or not.
    if (wired("ScriptGalacticHooks.battle_planet_corruption")) k.battle_planet_corruption = src->battle_planet_corruption;
    // land strikes (Bombing_Run / Fire_Orbital_Bombardment, BombingBlockStatus, availability, PlayerWrapper switches)
    if (wired("ScriptStrikeHooks.orbital_bombardment"))
        k.orbital_bombardment = [src](int32_t player, Vec3 p) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return bt && tm && bt->start_bombardment(*tm, player, p, src->host->random().synced());
        };
    if (wired("ScriptStrikeHooks.bombing_run"))
        k.bombing_run = [src](int32_t player, Vec3 p) {
            TacticalBattle* bt = src->battle();
            TacticalMode* tm = src->mode();
            return bt && tm && bt->start_bombing_run(*tm, player, p);
        };
    if (wired("ScriptStrikeHooks.bombing_run_available"))
        k.bombing_run_available = [src](int32_t p) {
            TacticalBattle* bt = src->battle();
            return bt && bt->bombing_run_available(p);
        };
    if (wired("ScriptStrikeHooks.bombardment_available"))
        k.bombardment_available = [src](int32_t p) {
            TacticalBattle* bt = src->battle();
            return bt && bt->bombardment_available(p);
        };
    if (wired("ScriptStrikeHooks.bombing_run_finished"))
        k.bombing_run_finished = [src](int32_t p) {
            TacticalBattle* bt = src->battle();
            return !bt || bt->bombing_run_finished(p);
        };
    if (wired("ScriptStrikeHooks.bombing_run_result"))
        k.bombing_run_result = [src](int32_t p) {
            TacticalBattle* bt = src->battle();
            return bt ? bt->bombing_run_result(p) : 1.0f;
        };
    if (wired("ScriptStrikeHooks.set_bombing_run_disabled"))
        k.set_bombing_run_disabled = [src](int32_t p, bool on) {
            if (TacticalBattle* bt = src->battle()) bt->set_bombing_run_disabled(p, on);
        };
    if (wired("ScriptStrikeHooks.set_bombardment_disabled"))
        k.set_bombardment_disabled = [src](int32_t p, bool on) {
            if (TacticalBattle* bt = src->battle()) bt->set_bombardment_disabled(p, on);
        };
    if (wired("ScriptStrikeHooks.remove_bombardment"))
        k.remove_bombardment = [src](int32_t p, bool on) {
            if (TacticalBattle* bt = src->battle()) bt->remove_bombardment(p, on);
        };

    // ---- FogScriptHooks: FogOfWar.* / Undo_Reveal / Find_Nearest's fog test on the battle's fog ----
    if (lua::FogScriptHooks* f = out.fog) {
        if (wired("FogScriptHooks.object"))
            f->object = [src](objects::ObjectHandle h, tactical::fog::FogObject& res) {
                TacticalBattle* bt = src->battle();
                return bt && src->mode() && bt->fog_object(src->id_of(h), res);
            };
        // Find_Nearest with a player (FOW_Object_Hidden, FOG_OF_WAR §5; 0x35f470, force = 1).
        if (wired("FogScriptHooks.object_hidden"))
            f->object_hidden = [src](objects::ObjectHandle h, int32_t player, bool force) {
                TacticalBattle* bt = src->battle();
                TacticalMode* tm = src->mode();
                return bt && tm && tm->primary().exists(h) && bt->fog_object_hidden(player, tm->primary().id(h), force);
            };
        if (wired("FogScriptHooks.set_globals")) f->set_globals = src->fog_set_globals;
    }
}

}  // namespace alamo::sim
