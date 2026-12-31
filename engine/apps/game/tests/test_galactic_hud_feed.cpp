// The Galactic HUD from a simulation without a renderer or game data.
#include "alamo/core/host_fs.hpp"
#include "alamo/game/command_admission.hpp"
#include "alamo/game/galactic_admission.hpp"
#include "alamo/game/galactic_hud_feed.hpp"
#include "alamo/game/galactic_panel_capture.hpp"
#include "alamo/game/galactic_panels.hpp"
#include "alamo/game/game_audio_host.hpp"
#include "alamo/game/game_info.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/presentation_lifetime.hpp"
#include "observed_session_host.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/test/galactic_dummies.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/ui/hud_font.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>

using namespace alamo;
using namespace alamo::galactic;

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (false)

// #2077: a dedicated owner (live_sim) writes the battle streams and polls the media gate until it is gone, so replacing
// the presentation ends it while they are still there.
static int presentation_move_ends_the_owner_first() {
    game::SessionPresentation s;
    const void* const stream = s.battle.audio_stream.get();
    const void* const gate = &s.media_gate();
    int ended = 0;
    bool in_place = false;
    s.live_sim = test::observed_session_host([&] {
        ++ended;
        in_place = s.battle.audio_stream.get() == stream && s.media_gate_ptr.get() == gate;
    });
    s = std::move(*std::make_unique<game::SessionPresentation>());
    CHECK(ended == 1 && in_place);
    CHECK(s.battle.audio_stream.get() != stream && !s.live_sim);
    return 0;
}

// #1822: what the story hears of a garrison dragged off the map (0x3d51f0).
static int garrison_drag_story_events() {
    using commands::fleet_management_event;
    constexpr uint32_t kNone = commands::kNoObject;
    const auto raised = [](const commands::EventData& e) {
        const auto s = game::garrison_story_events(e);
        return std::vector<std::string_view>(s.begin(), s.end());
    };
    CHECK(raised(fleet_management_event(commands::kFleetLaunch, 9, kNone, kNone)) ==
          std::vector<std::string_view>({"land_to_space", "merge_fleets"}));
    for (const uint32_t to : {5u, 6u})  // a slot of its own planet, another planet
        CHECK(raised(fleet_management_event(commands::kFleetMoveNew, 5, kNone, kNone, to)) == std::vector<std::string_view>{"land_to_space"});
    // One unit, a fleet's unit, a whole-fleet merge, another command: not a garrison.
    CHECK(raised(fleet_management_event(commands::kFleetLaunch, 9, kNone, 7)).empty());
    CHECK(raised(fleet_management_event(commands::kFleetMoveNew, 5, 9, 7, 6)).empty());
    CHECK(raised(fleet_management_event(commands::kFleetMerge, 9, 8, kNone)).empty());
    CHECK(raised(commands::ev::move_object_to_object(9, 6)).empty());
    return 0;
}

static int fleet_drop() {
    // A world drag ends over a revealed planet. The local selection and the two
    // commands must agree before any HUD action reads the selection.
    game::SessionPresentation session;
    auto& panels = session.panels;
    ui::PickSphere fleet, planet;
    fleet.id = 7;
    fleet.owner = 0;
    fleet.kind = ui::PickKind::Fleet;
    fleet.radius = 5;
    planet.id = 42;
    planet.kind = ui::PickKind::Planet;
    planet.center.x = 100;
    planet.radius = 10;
    const ui::PickSphere items[]{fleet, planet};
    game::GalacticPickInput drag;
    drag.items = items;
    drag.fleet_planet = [](uint32_t) { return 1u; };
    drag.move_target = [](uint32_t id) { return id == 42; };
    ui::InputState input;
    ui::InputFrame mouse;
    mouse.buttons_down = mouse.buttons_pressed = ui::button_bit(ui::Button::Left);
    input.update(mouse);
    mouse.buttons_pressed = 0;
    mouse.mouse_x = 100;
    input.update(mouse);
    drag.left = input.button(ui::Button::Left);
    CHECK(drag.left.dragging && !game::galactic_pick(drag).drag_move);
    mouse.buttons_down = 0;
    mouse.buttons_released = ui::button_bit(ui::Button::Left);
    input.update(mouse);
    drag.left = input.button(ui::Button::Left);
    drag.drag_from = {{static_cast<float>(drag.left.drag.x0), 0, 50}, {0, 0, -1}, 100};
    drag.drag_to = {{static_cast<float>(drag.left.drag.x1), 0, 50}, {0, 0, -1}, 100};
    const auto drop = game::galactic_pick(drag);
    const auto orders = game::GalacticPanels::world_orders(session.orders, drop);
    CHECK(session.orders.selection() == std::vector<uint32_t>{7});
    CHECK(orders.size() == 2 && orders[0] == commands::ev::select({7}) &&
          orders[1] == commands::ev::move_object_to_object(7, 42));
    mouse.buttons_released = 0;
    input.update(mouse);
    drag.left = input.button(ui::Button::Left);
    CHECK(game::GalacticPanels::world_orders(session.orders, game::galactic_pick(drag)).empty());

    // Only a drop that issued an order gets a sound. A session change cancels a drag.
    using Cue = game::GalacticPanels::DragCue;
    CHECK(panels.drag_cue(true, false) == Cue::Start);
    CHECK(panels.drag_cue(true, false) == Cue::None);
    CHECK(panels.drag_cue(false, true) == Cue::Drop);
    CHECK(panels.drag_cue(true, false) == Cue::Start);
    CHECK(panels.drag_cue(false, false) == Cue::None);
    CHECK(panels.drag_cue(true, false) == Cue::Start);
    session.end_session();
    CHECK(panels.drag_cue(false, true) == Cue::None);
    return 0;
}

static int special_panels() {
    ui::ComponentTable table;
    ui::TextureAtlas atlas;
    auto raster = ui::make_box_rasterizer();
    ui::FontCache fonts(*raster);
    game::SessionPresentation session;
    auto& panels = session.panels;
    for (auto* panel : panels.all()) panel->init(table, atlas, fonts);
    panels.build_special({}, kSpecialBlackMarket, 42, {});
    CHECK(panels.market.open() && panels.special_open());
    panels.build_special({}, kSpecialCorruption, 42, {});
    CHECK(!panels.market.open() && panels.corruption.open());
    session.end_battle();
    CHECK(panels.corruption.open());
    session.end_session();
    CHECK(!panels.special_open());
    return 0;
}

// #1935 (18a): Panel-by-panel proof that every galactic panel (diplomacy, economy, planet info/map, fleet organizer,
// build options/queues, hero bar, advisor/holocron/battle prompt, special dialogs, action
// availability) renders field-for-field identically from copied GalacticPanelSnapshot data AFTER the source GalacticSim
// is mutated AND destroyed, plus pause/fast-forward/mode-frame freeze verification.
static int panel_snapshot_mutation_and_destruction() {
    game::GameData data;
    auto& rules = data.rules;
    rules.factions.resize(3);
    rules.factions[0].name = "Empire";
    rules.factions[0].text_id = "TEXT_FACTION_EMPIRE";
    rules.factions[0].can_control_planets = rules.factions[0].is_playable = true;
    rules.factions[0].benefits_from_corruption = true;
    rules.factions[1].name = "Rebel";
    rules.factions[1].text_id = "TEXT_FACTION_REBEL";
    rules.factions[1].can_control_planets = rules.factions[1].is_playable = true;
    rules.factions[2].name = "Neutral";
    rules.factions[2].is_neutral = true;

    rules.types.resize(9);
    rules.types[0].name = "Planet_Home";
    rules.types[0].kind = UnitKind::Planet;
    rules.types[0].max_space_base = 3;
    rules.types[0].ground_structure_slots = 4;
    rules.types[0].population_capacity = 10;

    rules.types[1].name = "Star_Destroyer";
    rules.types[1].kind = UnitKind::SpaceUnit;
    rules.types[1].hyperspace = true;
    rules.types[1].hyperspace_speed = 1.0f;
    rules.types[1].build_cost = 400;
    rules.types[1].build_time_seconds = 20;
    rules.types[1].population = 2;
    rules.types[1].tech_level = 1;
    rules.types[1].ai_combat_power = 250.0f;
    rules.types[1].affiliation = {0, 1};
    rules.types[1].required_star_base = 1;

    rules.types[2].name = "Starbase_1";
    rules.types[2].kind = UnitKind::StarBase;
    rules.types[2].base_level = 1;
    rules.types[2].build_cost = 300;
    rules.types[2].build_time_seconds = 15;
    rules.types[2].affiliation = {0, 1};

    rules.types[3].name = "Stormtrooper";
    rules.types[3].kind = UnitKind::GroundUnit;
    rules.types[3].build_cost = 150;
    rules.types[3].build_time_seconds = 10;
    rules.types[3].population = 1;
    rules.types[3].required_ground_base = 1;
    rules.types[3].ai_combat_power = 40.0f;
    rules.types[3].affiliation = {0, 1};

    rules.types[4].name = "Transport_Company";
    rules.types[4].kind = UnitKind::GroundUnit;
    rules.types[4].company_transport = 1;
    rules.types[4].always_spawn_in_orbit = true;
    rules.types[4].ai_combat_power = 60.0f;
    rules.types[4].affiliation = {0, 1};

    rules.types[5].name = "Darth_Vader";
    rules.types[5].kind = UnitKind::SpaceUnit;
    rules.types[5].hyperspace = true;
    rules.types[5].hyperspace_speed = 1.2f;
    rules.types[5].named_hero = true;
    rules.types[5].build_cost = 500;
    rules.types[5].build_time_seconds = 25;
    rules.types[5].tech_level = 1;
    rules.types[5].ai_combat_power = 400.0f;
    rules.types[5].affiliation = {0};

    rules.types[6].name = "Ground_Barracks";
    rules.types[6].kind = UnitKind::GroundStructure;
    rules.types[6].build_cost = 250;
    rules.types[6].build_time_seconds = 12;
    rules.types[6].base_level = 1;
    rules.types[6].affiliation = {0, 1};

    rules.types[7].name = "Defiler_Hero";
    rules.types[7].kind = UnitKind::GroundUnit;
    rules.types[7].named_hero = true;
    rules.types[7].affiliation = {0};

    rules.types[8].name = "Death_Star_Superweapon";
    rules.types[8].kind = UnitKind::SpaceUnit;
    rules.types[8].hyperspace = true;
    rules.types[8].hyperspace_speed = 0.8f;
    rules.types[8].ai_combat_power = 900.0f;
    rules.types[8].affiliation = {1};
    rules.types[8].build_initially_locked = true;
    rules.types[8].tech_level = 1;
    rules.types[7].build_initially_locked = true;
    rules.types[7].tech_level = 2;

    rules.special.types.resize(9);
    rules.special.types[1].ability_entry_names = {"Destroy"};
    rules.special.activated_destroy_planet = {"Destroy"};
    rules.special.types[5].named_hero = true;
    rules.special.types[7].named_hero = true;
    rules.special.hack_cost = 350.0f;
    rules.special.items.push_back({});
    rules.special.items[0].name = "BM_DISRUPTOR";
    rules.special.items[0].base_cost = 220;
    rules.special.items[0].faction = 0;

    std::vector<ui::HudTypeInfo> types(9);
    types[1].icon_name = "ship";
    types[2].icon_name = "starbase";
    types[3].icon_name = "trooper";
    types[4].icon_name = "transport";
    types[5].icon_name = "vader";
    types[6].icon_name = "barracks";
    types[7].icon_name = "defiler";
    types[8].icon_name = "superweapon";

    ui::TextDatabase text;
    ui::HudConstants constants;

    auto ids = std::make_unique<objects::IdCounter>();
    auto store = std::make_unique<objects::ObjectStore>(objects::ModeKind::Galactic, objects::StoreKind::Primary, data.types, ids.get());
    auto rng = std::make_unique<SimRng>(0x5678u);
    auto sim = std::make_unique<GalacticSim>(rules, *store, *rng);

    GalacticSetup setup;
    for (const char* name : {"Home", "Away", "Far"}) {
        const auto row = setup.map.planets.add(name);
        setup.map.planets.flags[row] = kPlanetHasPlanetBehavior;
        setup.planet_type.push_back(0);
    }
    setup.map.planets.position[1].x = 40.0f;
    setup.map.planets.position[2].x = 400.0f;
    setup.map.max_fleet_move_distance = 60.0f;
    setup.players.resize(3);
    for (uint32_t i = 0; i < 3; ++i) setup.players[i].faction = i;
    setup.players[0].human = true;
    setup.players[0].credits = 2000.0f;
    setup.players[0].tech_level = 1;
    setup.players[1].credits = 1200.0f;
    setup.players[1].tech_level = 1;
    setup.forces = {
        {0, 0, 2}, {0, 0, 1}, {0, 0, 5}, {0, 0, 3}, {0, 0, 4}, {0, 0, 6},
        {1, 1, 2}, {1, 1, 1}, {1, 1, 6}, {1, 1, 8},
        {1, 2, 2}, {1, 2, 1},
    };
    std::vector<std::string> diag;
    CHECK(sim->start(std::move(setup), &diag));
    sim->reveal_all_planets();
    sim->set_siphon(1, 0, 0.2f, 100);
    VisibilityKey spy;
    spy.object = 777;
    CHECK(sim->add_visibility_modifier(1, 0, spy, kVisMaximum, -1.0f));
    CHECK(sim->enqueue(0, 0, 1) == commands::RejectReason::None);
    CHECK(sim->enqueue(0, 0, 3) == commands::RejectReason::None);

    // Pause / mode-frame freeze & fast-forward advancement verification.
    const int32_t frame0 = sim->frame();
    sim->push_pause();
    sim->update();
    sim->update();
    CHECK(sim->frame() == frame0);  // mode-frame stays frozen while paused
    sim->pop_pause();
    sim->update();
    CHECK(sim->frame() == frame0 + 1);  // resumes cleanly
    for (int i = 0; i < 5; ++i) sim->update();  // fast-forward burst
    CHECK(sim->frame() == frame0 + 6);

    const uint32_t home_id = static_cast<uint32_t>(store->id(sim->planets()[0].object));
    const uint32_t away_id = static_cast<uint32_t>(store->id(sim->planets()[1].object));
    const uint32_t far_id = static_cast<uint32_t>(store->id(sim->planets()[2].object));
    uint32_t local_fleet_id = 0;
    uint32_t hero_id = 0;
    for (const FleetState& fl : sim->fleets()) {
        if (!fl.alive || fl.owner != 0 || fl.planet != 0) continue;
        local_fleet_id = static_cast<uint32_t>(store->id(fl.object));
        for (const objects::ObjectHandle h : fl.contents)
            if (store->alive(h) && static_cast<uint32_t>(store->type(h)) == 5)
                hero_id = static_cast<uint32_t>(store->id(h));
        if (hero_id != 0) break;
    }
    CHECK(local_fleet_id != 0 && hero_id != 0);

    // Attach a ConflictManager with a pending space conflict so AdvisorPromptSnap captures battle force summaries.
    CHECK(sim->spawn_unit(0, 1, 1));
    ConflictRules crules;
    auto conflicts = std::make_unique<ConflictManager>(*sim, crules, *rng);
    conflicts->attach();
    conflicts->decide = [](const ConflictInfo&) { return BattleChoice::Pending; };
    CHECK(conflicts->initiate_space_conflict(1, 0, 1));
    sim->update();

    auto make_ctx = [&](uint32_t dlg_kind, PlanetIndex dlg_planet, uint32_t dlg_planet_id,
                        std::span<const NeutralizeCandidate> neut_rows = {},
                        std::span<const SliceEntry> slice_entries = {}) {
        render::GalacticPanelCaptureContext ctx;
        ctx.tick = 42;
        ctx.local_player = 0;
        ctx.simplified_colors = false;
        ctx.battle_choice_pending = true;
        ctx.conflicts = conflicts.get();
        ctx.object_types = &data.types;
        ctx.type_icon = [&types](uint32_t t) { return t < types.size() ? types[t].icon_name : std::string(); };
        ctx.faction_color = [](int32_t owner, bool text_c, render::GalacticRgba8& out) {
            if (owner == 0) out = text_c ? render::GalacticRgba8{10, 200, 255, 255} : render::GalacticRgba8{20, 180, 240, 255};
            else if (owner == 1) out = text_c ? render::GalacticRgba8{255, 40, 40, 255} : render::GalacticRgba8{220, 30, 30, 255};
            else out = {160, 160, 160, 255};
            return true;
        };
        ctx.corrupt_side_color = [](render::GalacticRgba8& out) {
            out = {210, 190, 40, 255};
            return true;
        };
        ctx.autoresolve_locked = [](PlanetIndex, bool) { return false; };
        if (dlg_kind != 0) {
            ctx.special_dialog.open = true;
            ctx.special_dialog.kind = dlg_kind;
            ctx.special_dialog.frame = 42;
            ctx.special_dialog.planet = dlg_planet;
            ctx.special_dialog.planet_id = dlg_planet_id;
            ctx.special_dialog.hero_id = hero_id;
            ctx.special_dialog.neutralize_rows = neut_rows;
            ctx.special_dialog.slice_rows = slice_entries;
        }
        return ctx;
    };

    NeutralizeCandidate neut_cand;
    neut_cand.type = 5;
    neut_cand.object = static_cast<int32_t>(hero_id);
    neut_cand.space = true;
    neut_cand.eligible = true;
    neut_cand.terms = {{NeutralizeTerm::Base, 180.0f}};
    const SliceEntry slice_entry{1, 260.0f, 0.75f};
    const auto snap = std::make_shared<render::GalacticPanelSnapshot>();
    render::build_galactic_panel_snapshot(*sim, make_ctx(kSpecialBlackMarket, 1, away_id), *snap);
    const auto snap_sabotage = std::make_shared<render::GalacticPanelSnapshot>();
    render::build_galactic_panel_snapshot(*sim, make_ctx(kSpecialSabotage, 1, away_id), *snap_sabotage);
    const auto snap_corrupt = std::make_shared<render::GalacticPanelSnapshot>();
    render::build_galactic_panel_snapshot(*sim, make_ctx(kSpecialCorruption, 1, away_id), *snap_corrupt);
    const auto snap_hack = std::make_shared<render::GalacticPanelSnapshot>();
    render::build_galactic_panel_snapshot(*sim, make_ctx(kSpecialHack, 1, away_id), *snap_hack);
    const auto snap_neut = std::make_shared<render::GalacticPanelSnapshot>();
    render::build_galactic_panel_snapshot(*sim, make_ctx(kSpecialNeutralize, 1, away_id, {&neut_cand, 1}, {}), *snap_neut);
    const auto snap_slice = std::make_shared<render::GalacticPanelSnapshot>();
    render::build_galactic_panel_snapshot(*sim, make_ctx(kSpecialSlice, 1, away_id, {}, {&slice_entry, 1}), *snap_slice);
    const uint64_t digest_before = snap->digest();
    CHECK(digest_before != 0);

    std::vector<game::GalacticHudPlanet> shown(3);
    for (PlanetIndex i = 0; i < 3; ++i) {
        shown[i].row = i;
        shown[i].id = store->id(sim->planets()[i].object);
        shown[i].starbase_level = 1;
    }
    shown[2].fogged = true;

    game::GalacticPanels ref_panels;
    ref_panels.pending_rename(local_fleet_id, 42, "Death Squadron");
    game::GalacticHudView ref_view;
    ref_view.local_player = 0;
    ref_view.selected_planet = home_id;
    ref_view.selected_fleet = local_fleet_id;
    ref_view.selection = {local_fleet_id};
    ref_view.zoomed = true;
    ref_view.map_open = true;
    ref_view.pause_requested = true;
    ref_view.name = [&ref_panels](uint32_t id, std::string_view fb) { return ref_panels.displayed_object_name(id, fb); };

    // Build pre-mutation reference outputs for every panel from `snap`.
    game::GalacticHudFeed ref_feed(data, types, text, constants);
    std::vector<ui::GalacticPlanetInfo> ref_planets;
    ui::GalacticHudFrame ref_frame;
    ref_feed.fill_from_snapshot(snap, shown, ref_view, ref_planets, ref_frame);

    std::vector<ui::GalacticFleet> ref_fleets;
    ref_frame.providers.fleets(home_id, ref_fleets);
    std::vector<ui::GalacticBuildOption> ref_opts;
    ref_frame.providers.build_options(home_id, ref_opts);
    std::vector<ui::HudQueueEntry> ref_queue;
    ref_frame.providers.build_queue(ref_queue);
    ui::GalacticSpecialAbility ref_ability;
    const bool ref_has_ability = ref_frame.providers.drag_special_ability(local_fleet_id, home_id, ref_ability);
    const bool ref_dest_away = ref_frame.providers.fleet_destination({}, away_id);
    const bool ref_dest_far = ref_frame.providers.fleet_destination({}, far_id);
    const auto ref_route_span = ref_panels.drag_route(*snap, local_fleet_id, away_id, 1);
    const std::vector<PlanetIndex> ref_route(ref_route_span.begin(), ref_route_span.end());
    const bool ref_map_allowed = game::planet_map_allowed(snap.get(), home_id, 0);
    const uint32_t hero_sel[]{hero_id};
    const auto ref_heroes = game::galactic_hero_entries(*snap, [&types](uint32_t t) { return t < types.size() ? types[t].icon_name : std::string(); },
                                                        hero_sel, 11);

    game::Holocron ref_holo;
    ref_holo.sample(*snap);
    const std::vector<std::u32string> advisor_rows = {U"Fleet ready."};
    const auto ref_droid = ref_holo.droid_log(*snap, data, text, advisor_rows);
    const auto ref_chart = ref_holo.chart(*snap, data, text);
    const auto ref_tech = ref_holo.tech_tree(*snap, data, types, 0, false);
    const auto tech_states = [&](const ui::TechTreeInfo& tree, ui::TechState equal_level) {
        ui::TechTreeItem item;
        return tree.item("Death_Star_Superweapon", item) && item.state == equal_level &&
               tree.item("Defiler_Hero", item) && item.state == ui::TechState::Locked &&
               tree.item("Star_Destroyer", item) && item.state == ui::TechState::Researched;
    };
    const auto before_unlock = ref_holo.tech_tree(*sim, data, types, 0, false);
    CHECK(tech_states(before_unlock, ui::TechState::Locked) && tech_states(ref_tech, ui::TechState::Locked));
    sim->unlock_type(0, 8);
    sim->unlock_type(0, 7);
    auto unlocked = std::make_unique<render::GalacticPanelSnapshot>();
    render::build_galactic_panel_snapshot(*sim, make_ctx(0, 0, 0), *unlocked);
    CHECK(tech_states(ref_holo.tech_tree(*sim, data, types, 0, false), ui::TechState::Researched));
    CHECK(tech_states(ref_holo.tech_tree(*unlocked, data, types, 0, false), ui::TechState::Researched));
    CHECK(tech_states(before_unlock, ui::TechState::Locked) && tech_states(ref_tech, ui::TechState::Locked));
    const auto ref_summary = ref_holo.summary(*snap, data, text, types, 0);
    const auto ref_score = game::campaign_score(*snap, text, true, game::BattleTally{});

    const auto ref_bm = game::special_panel(*snap, data, text, types, kSpecialBlackMarket, 1);
    const auto ref_sab = game::special_panel(*snap_sabotage, data, text, types, kSpecialSabotage, 1);
    const auto ref_cor = game::special_panel(*snap_corrupt, data, text, types, kSpecialCorruption, 1);
    const auto ref_hack = game::special_panel(*snap_hack, data, text, types, kSpecialHack, 1);
    const auto ref_neut = game::neutralize_dialog_rows(data, text, snap_neut->actions.special_dialog.neutralize, snap_neut->economy.local_credits);
    const auto ref_slice = game::slice_dialog_rows(*snap_slice, data, text);

    // Sanity-check that panels actually populated non-trivial data before destruction.
    CHECK(ref_planets.size() == 3);
    CHECK(!ref_fleets.empty());
    bool saw_renamed_fleet = false;
    for (const auto& rf : ref_fleets)
        if (rf.fleet == local_fleet_id && rf.name == U"Death Squadron") saw_renamed_fleet = true;
    CHECK(saw_renamed_fleet);
    CHECK(ref_queue.size() == 2);  // 1 ground + 1 space
    CHECK(ref_has_ability && ref_dest_away && !ref_dest_far && ref_route.size() == 2);
    CHECK(ref_map_allowed && !ref_heroes.empty() && ref_heroes[0].selected);
    CHECK(snap->advisor.prompt.pending && !snap->advisor.prompt.linked && snap->advisor.prompt.planet == 1);
    {  // #2068: each side lists its units (type, object id) for a dedicated auto-resolve's end rows
        const auto& pr = snap->advisor.prompt;
        CHECK(pr.left.members.size() == pr.left.units && pr.right.members.size() == pr.right.units);
        CHECK(pr.left.units + pr.right.units > 0);
        for (const auto* side : {&pr.left, &pr.right})
            for (const auto& m : side->members) CHECK(m.type >= 0 && m.id != 0);
    }
    CHECK(ref_chart.economy.size() == 2 && !ref_summary.economy.empty());
    const auto sim_summary = ref_holo.summary(*sim, data, text, types, 0);  // the overload that reads the simulation
    CHECK(sim_summary.production.size() == ref_summary.production.size());
    for (size_t i = 0; i < sim_summary.production.size(); ++i)
        CHECK(sim_summary.production[i].sort == ref_summary.production[i].sort);
    CHECK(ref_summary.production[0].sort[7] == 2.0);  // both queues of the home planet are producing
    CHECK(!ref_neut.empty() && !ref_slice.empty());

    // NOW: heavily mutate the live simulation AND completely destroy it, its ConflictManager, ObjectStore, and SimRng!
    sim->add_credits(0, -sim->credits(0), false);
    sim->set_relation(0, 1, Relation::Ally);
    StoryGates mut_gates;
    mut_gates.set(1, StoryGates::kRestricted, true);
    mut_gates.fleet_combine = false;
    mut_gates.combat_cinematic = true;
    sim->set_story_gates(mut_gates);
    for (int i = 0; i < 10; ++i) sim->update();
    conflicts.reset();
    sim.reset();
    store.reset();
    rng.reset();
    ids.reset();

    // Digest must be completely invariant after source destruction.
    CHECK(snap->digest() == digest_before);

    // Rebuild EVERY SINGLE panel from scratch from ONLY the copied snapshots after source destruction!
    game::GalacticPanels post_panels;
    post_panels.pending_rename(local_fleet_id, 42, "Death Squadron");
    game::GalacticHudView post_view = ref_view;
    post_view.name = [&post_panels](uint32_t id, std::string_view fb) { return post_panels.displayed_object_name(id, fb); };
    game::GalacticHudFeed post_feed(data, types, text, constants);
    std::vector<ui::GalacticPlanetInfo> post_planets;
    ui::GalacticHudFrame post_frame;
    post_feed.fill_from_snapshot(snap, shown, post_view, post_planets, post_frame);

    // 1. Diplomacy & colors
    const render::GalacticRgba8 exp_map0{20, 180, 240, 255};
    const render::GalacticRgba8 exp_txt1{255, 40, 40, 255};
    const render::GalacticRgba8 exp_corrupt{210, 190, 40, 255};
    CHECK(snap->diplomacy.relation(0, 1) == Relation::Enemy);
    CHECK(snap->diplomacy.map_color_of(0) == exp_map0);
    CHECK(snap->diplomacy.text_color_of(1) == exp_txt1);
    CHECK(snap->diplomacy.corrupt_side_color == exp_corrupt);
    CHECK(snap->diplomacy.benefits_from_corruption(0));

    // 2. Economy & top bar
    CHECK(post_frame.credits == ref_frame.credits);
    CHECK(post_frame.income == ref_frame.income);
    CHECK(post_frame.pop == ref_frame.pop && post_frame.pop_cap == ref_frame.pop_cap);
    CHECK(post_frame.tech == ref_frame.tech && post_frame.day == ref_frame.day);
    CHECK(post_frame.cycle_fraction == ref_frame.cycle_fraction);

    // 3. Planet info & planet map
    CHECK(post_planets.size() == ref_planets.size());
    for (size_t i = 0; i < ref_planets.size(); ++i) {
        CHECK(post_planets[i].planet == ref_planets[i].planet);
        CHECK(post_planets[i].name == ref_planets[i].name);
        CHECK(post_planets[i].credits == ref_planets[i].credits);
        CHECK(post_planets[i].income == ref_planets[i].income);
        CHECK(post_planets[i].space_level == ref_planets[i].space_level && post_planets[i].ground_level == ref_planets[i].ground_level);
        CHECK(post_planets[i].smuggler == ref_planets[i].smuggler && post_planets[i].smuggled == ref_planets[i].smuggled);
        CHECK(post_planets[i].building == ref_planets[i].building && post_planets[i].fogged == ref_planets[i].fogged);
        CHECK(post_planets[i].stacks.size() == ref_planets[i].stacks.size());
    }
    CHECK(post_frame.advanced_map_open == ref_frame.advanced_map_open);
    CHECK(post_frame.planet_map.planet == ref_frame.planet_map.planet);
    CHECK(post_frame.planet_map.units == ref_frame.planet_map.units);
    CHECK(post_frame.planet_map.orbit.size() == ref_frame.planet_map.orbit.size());
    CHECK(game::planet_map_allowed(snap.get(), home_id, 0) == ref_map_allowed);

    // 4. Fleet organizer & land forces
    std::vector<ui::GalacticFleet> post_fleets;
    post_frame.providers.fleets(home_id, post_fleets);
    CHECK(post_fleets.size() == ref_fleets.size());
    for (size_t i = 0; i < ref_fleets.size(); ++i) {
        CHECK(post_fleets[i].fleet == ref_fleets[i].fleet && post_fleets[i].name == ref_fleets[i].name);
        CHECK(post_fleets[i].units.size() == ref_fleets[i].units.size());
    }
    CHECK(post_frame.garrison.size() == ref_frame.garrison.size());

    // 5. Build options & queues
    std::vector<ui::GalacticBuildOption> post_opts;
    post_frame.providers.build_options(home_id, post_opts);
    CHECK(post_opts.size() == ref_opts.size());
    for (size_t i = 0; i < ref_opts.size(); ++i) {
        CHECK(post_opts[i].type_index == ref_opts[i].type_index && post_opts[i].cost == ref_opts[i].cost &&
              post_opts[i].queued == ref_opts[i].queued && post_opts[i].enabled == ref_opts[i].enabled);
    }
    std::vector<ui::HudQueueEntry> post_queue;
    post_frame.providers.build_queue(post_queue);
    CHECK(post_queue.size() == ref_queue.size());
    for (size_t i = 0; i < ref_queue.size(); ++i)
        CHECK(post_queue[i].icon == ref_queue[i].icon && post_queue[i].progress == ref_queue[i].progress &&
              post_queue[i].land == ref_queue[i].land && post_queue[i].type_index == ref_queue[i].type_index);

    // 6. Hero bar
    const auto post_heroes = game::galactic_hero_entries(*snap, [&types](uint32_t t) { return t < types.size() ? types[t].icon_name : std::string(); },
                                                         hero_sel, 11);
    CHECK(post_heroes.size() == ref_heroes.size());
    for (size_t i = 0; i < ref_heroes.size(); ++i) {
        CHECK(post_heroes[i].object == ref_heroes[i].object && post_heroes[i].icon == ref_heroes[i].icon &&
              post_heroes[i].selected == ref_heroes[i].selected && post_heroes[i].respawn == ref_heroes[i].respawn);
    }

    // 7. Advisor / Holocron / Battle prompt / Campaign score
    game::Holocron post_holo;
    post_holo.sample(*snap);
    const auto post_droid = post_holo.droid_log(*snap, data, text, advisor_rows);
    const auto post_chart = post_holo.chart(*snap, data, text);
    const auto post_tech = post_holo.tech_tree(*snap, data, types, 0, false);
    const auto post_summary = post_holo.summary(*snap, data, text, types, 0);
    const auto post_score = game::campaign_score(*snap, text, true, game::BattleTally{});
    CHECK(post_droid.entries == ref_droid.entries);
    CHECK(post_chart.economy.size() == ref_chart.economy.size() && post_chart.military.size() == ref_chart.military.size());
    CHECK(post_tech.dialog == ref_tech.dialog && static_cast<bool>(post_tech.item) == static_cast<bool>(ref_tech.item));
    if (ref_tech.item && post_tech.item) {
        ui::TechTreeItem rti, pti;
        CHECK(post_tech.item("Star_Destroyer", pti) == ref_tech.item("Star_Destroyer", rti));
        CHECK(pti.icon == rti.icon && pti.state == rti.state);
    }
    CHECK(post_summary.economy.size() == ref_summary.economy.size() && post_summary.production.size() == ref_summary.production.size());
    CHECK(post_score.military == ref_score.military && post_score.conquest == ref_score.conquest);

    // 8. Special dialogs (Black Market, Sabotage, Corruption, Hack, Neutralize, Slice)
    const auto post_bm = game::special_panel(*snap, data, text, types, kSpecialBlackMarket, 1);
    const auto post_sab = game::special_panel(*snap_sabotage, data, text, types, kSpecialSabotage, 1);
    const auto post_cor = game::special_panel(*snap_corrupt, data, text, types, kSpecialCorruption, 1);
    const auto post_hack = game::special_panel(*snap_hack, data, text, types, kSpecialHack, 1);
    const auto post_neut = game::neutralize_dialog_rows(data, text, snap_neut->actions.special_dialog.neutralize, snap_neut->economy.local_credits);
    const auto post_slice = game::slice_dialog_rows(*snap_slice, data, text);
    CHECK(post_bm.title == ref_bm.title && post_bm.market.size() == ref_bm.market.size());
    CHECK(post_sab.title == ref_sab.title && post_sab.sabotage.size() == ref_sab.sabotage.size());
    CHECK(post_cor.title == ref_cor.title && post_cor.corruption.size() == ref_cor.corruption.size());
    CHECK(post_hack.hack_target == ref_hack.hack_target && post_hack.hack_enabled == ref_hack.hack_enabled);
    CHECK(post_neut.size() == ref_neut.size() && post_neut[0].price == ref_neut[0].price && post_neut[0].enabled == ref_neut[0].enabled);
    CHECK(post_slice.size() == ref_slice.size() && post_slice[0].price == ref_slice[0].price && post_slice[0].chance == ref_slice[0].chance);

    // 9. Action availability (fleet_destination, drag_route, drag_special_ability)
    ui::GalacticSpecialAbility post_ability;
    CHECK(post_frame.providers.drag_special_ability(local_fleet_id, home_id, post_ability) == ref_has_ability);
    CHECK(post_ability.text_key == ref_ability.text_key && post_ability.icon == ref_ability.icon);
    CHECK(post_frame.providers.fleet_destination({}, away_id) == ref_dest_away);
    CHECK(post_frame.providers.fleet_destination({}, far_id) == ref_dest_far);
    const auto post_route_span = post_panels.drag_route(*snap, local_fleet_id, away_id, 1);
    CHECK(std::vector<PlanetIndex>(post_route_span.begin(), post_route_span.end()) == ref_route);
    return 0;
}

// #1936 (18b): Galactic fleet/planet orders, selection, special dialogs, and local voices routed through
// CommandAdmissionQueue inline:
//   - Planet changing owner before reply -> refused (OwnerChanged), 0 gameplay effect on new owner's planet.
//   - Fleet changing owner before reply -> refused (OwnerChanged), 0 gameplay effect on new owner's fleet.
//   - Special dialog / battle choice validation & stale dialog refusal (0 bytes emitted).
//   - Refusal, late response after mode change (StaleMode), and newer selection: stale reply never retargets a
//     new object, never overwrites newer selection (selection outcome vs gameplay outcome checked separately),
//     and never replays local voices (audio.stats().responses unchanged on ack, refusal, or stale reply).
static int galactic_order_admission_ownership_and_voices_1936() {
    namespace fs = std::filesystem;
    struct TempDir {
        fs::path root;
        ~TempDir() {
            std::error_code ec;
            remove_all_long(root, ec);
        }
    } tmp{fs::temp_directory_path() / "alamo_galactic_admission_1936_test"};
    {
        std::error_code ec;
        remove_all_long(tmp.root, ec);
    }
    auto write_text = [](const fs::path& p, std::string_view text) {
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        f.write(text.data(), static_cast<std::streamsize>(text.size()));
    };
    const fs::path x = tmp.root / "Data/XML";
    write_text(x / "GameObjectFiles.xml", "<GameObjectFiles><File>Types.xml</File></GameObjectFiles>\n");
    const char* kTypes = R"(<G18B>
  <Planet Name="Home"><Behavior>PLANET</Behavior><Planet_Credit_Value>100</Planet_Credit_Value>
    <Galactic_Position>0.0, 0.0, 0.0</Galactic_Position><Max_Space_Base>3</Max_Space_Base>
    <Additional_Population_Capacity>20</Additional_Population_Capacity></Planet>
  <Planet Name="Target"><Behavior>PLANET</Behavior><Planet_Credit_Value>100</Planet_Credit_Value>
    <Galactic_Position>100.0, 0.0, 0.0</Galactic_Position><Max_Space_Base>3</Max_Space_Base>
    <Additional_Population_Capacity>20</Additional_Population_Capacity></Planet>
  <SpaceUnit Name="GS_Ship"><Affiliation>Empire, Rebel</Affiliation><Hyperspace>Yes</Hyperspace>
    <Hyperspace_Speed>1.0</Hyperspace_Speed><Build_Cost_Credits>100</Build_Cost_Credits>
    <Build_Time_Seconds>10</Build_Time_Seconds><Population_Value>1</Population_Value>
    <Tech_Level>0</Tech_Level><Required_Star_Base_Level>0</Required_Star_Base_Level>
    <SFXEvent_Select>Unit_Select_Ship</SFXEvent_Select><SFXEvent_Move>Unit_Move_Ship</SFXEvent_Move>
    <SFXEvent_Fleet_Move>Unit_Move_Ship</SFXEvent_Fleet_Move></SpaceUnit>
</G18B>
)";
    write_text(x / "Types.xml", ::alamo::test::with_galactic_dummies(kTypes));
    write_text(x / "HardPointDataFiles.xml", "<Hard_Point_Files></Hard_Point_Files>\n");
    write_text(x / "FactionFiles.xml", "<FactionFiles><File>Factions.xml</File></FactionFiles>\n");
    write_text(
        x / "Factions.xml",
        "<Factions>"
        "<Faction Name=\"Empire\"><Is_Playable>Yes</Is_Playable><Can_Control_Planets>Yes</Can_Control_Planets></Faction>"
        "<Faction Name=\"Rebel\"><Is_Playable>Yes</Is_Playable><Can_Control_Planets>Yes</Can_Control_Planets></Faction>"
        "</Factions>\n");
    write_text(x / "TradeRouteFiles.xml", "<TradeRouteFiles><File>Routes.xml</File></TradeRouteFiles>\n");
    write_text(
        x / "Routes.xml",
        "<TradeRoutes><TradeRoute Name=\"R_HT\"><Point_A>Home</Point_A><Point_B>Target</Point_B></TradeRoute></TradeRoutes>\n");
    write_text(x / "CampaignFiles.xml", "<CampaignFiles><File>Campaigns.xml</File></CampaignFiles>\n");
    write_text(
        x / "Campaigns.xml",
        "<Campaigns><Campaign Name=\"GC_18B\"><Locations>Home, Target</Locations>"
        "<Trade_Routes>R_HT</Trade_Routes>"
        "<Starting_Active_Player>Empire</Starting_Active_Player>"
        "<Starting_Credits>Empire, 5000</Starting_Credits><Starting_Credits>Rebel, 5000</Starting_Credits>"
        "<Starting_Tech_Level>Empire, 1</Starting_Tech_Level><Starting_Tech_Level>Rebel, 1</Starting_Tech_Level>"
        "<AI_Player_Control>Empire, None</AI_Player_Control><AI_Player_Control>Rebel, None</AI_Player_Control>"
        "<Starting_Forces>Empire, Home, GS_Ship</Starting_Forces>"
        "<Starting_Forces>Rebel, Target, GS_Ship</Starting_Forces>"
        "</Campaign></Campaigns>\n");
    write_text(x / "GameConstants.xml",
               "<GameConstants><MaximumFleetMovementDistance>500.0</MaximumFleetMovementDistance></GameConstants>\n");
    write_text(x / "SFXEventFiles.xml", "<SFXEvent_Files><File>Sfx.xml</File></SFXEvent_Files>\n");
    write_text(
        x / "Sfx.xml",
        "<SFXEvents>"
        "<SFXEvent Name=\"Unit_Select_Ship\"><Is_2D>Yes</Is_2D><Is_3D>No</Is_3D><Max_Instances>8</Max_Instances><Samples>SEL.WAV</Samples></SFXEvent>"
        "<SFXEvent Name=\"Unit_Move_Ship\"><Is_2D>Yes</Is_2D><Is_3D>No</Is_3D><Max_Instances>8</Max_Instances><Samples>MOV.WAV</Samples></SFXEvent>"
        "</SFXEvents>\n");
    write_text(x / "MusicEvents.xml", "<MusicEvents/>\n");
    write_text(x / "SpeechEvents.xml", "<SpeechEvents/>\n");
    write_text(x / "Audio.xml", "<Audio/>\n");

    game::GameData data;
    std::string err;
    CHECK(game::load_game_data_dir(path_to_utf8(tmp.root), data, &err));

    game::GameAudioHost audio;
    CHECK(audio.init(data, game::AudioBackendKind::Null, 1936, &err));

    jobs::JobSystemConfig jsc;
    jsc.workers = 0;
    jobs::JobSystem js(jsc);
    game::SessionSpec spec;
    spec.kind = game::SessionKind::Campaign;
    spec.campaign = "GC_18B";
    spec.seed = 1936;
    auto session = std::make_unique<game::GameSession>(data, js, spec);
    std::vector<std::string> diag;
    CHECK(session->start(&diag));
    CHECK(session->tick());

    auto* gm = session->host().galactic_mode();
    CHECK(gm && gm->sim());
    GalacticSim* g = gm->sim();
    CHECK(g->planets().size() == 2);
    g->set_planet_revealed(0, true);
    g->set_planet_revealed(1, true);
    const uint32_t ship_type = g->rules().find_type("GS_Ship");
    CHECK(ship_type != kNoIndex);

    const uint32_t home_id = static_cast<uint32_t>(g->store().id(g->planets()[0].object));
    const uint32_t target_id = static_cast<uint32_t>(g->store().id(g->planets()[1].object));
    const auto emp_fleets = g->fleets_at(0, 0);
    CHECK(!emp_fleets.empty());
    const uint32_t fleet_a_id = static_cast<uint32_t>(g->store().id(g->fleets()[emp_fleets.front()].object));

    auto capture_snap = [&]() {
        render::GalacticPanelSnapshot snap;
        game::GalacticSessionCaptureInputs in;
        in.data = &data;
        (void)game::capture_galactic_session_panels(*session, in, snap);
        return snap;
    };

    const uint64_t gen = 1;
    const uint64_t mode_inst = session->active_mode_instance();
    game::CommandAdmissionQueue queue;
    game::SelectionReconciler sel_rec;

    auto fire_local_voice = [&](const render::GalacticPanelSnapshot& snap, const commands::EventData& ev,
                                const std::vector<uint32_t>& cur_sel) {
        game::GameAudioHost::OrderWorld world;
        world.tactical = false;
        world.local_player = 0;
        world.selection = cur_sel;
        world.galactic_panels = &snap;  // strictly copied snapshot: world.store == nullptr, world.galaxy == nullptr!
        audio.respond(data.types, ev, world);
    };

    // 1. Valid galactic Select + local voice strictly from copied GalacticPanelSnapshot.
    render::GalacticPanelSnapshot snap0 = capture_snap();
    CHECK(!snap0.planets.planets.empty());
    const commands::EventData sel_a = commands::ev::select({fleet_a_id});
    const uint64_t resp_before = audio.stats().responses;
    fire_local_voice(snap0, sel_a, {fleet_a_id});
    const uint64_t resp_after_sel = audio.stats().responses;
    if (audio.active()) CHECK(resp_after_sel == resp_before + 1);

    const auto acc_sel = queue.enqueue(game::build_galactic_order_request(&snap0, gen, mode_inst, sel_a));
    CHECK(acc_sel.accepted());
    sel_rec.on_local_select(acc_sel.id, {fleet_a_id});
    queue.drain_on_owner(*session, gen, mode_inst);
    std::vector<game::AdmissionAck> replies;
    queue.take_replies(replies);
    CHECK(replies.size() == 1 && replies[0].scheduled());
    sel_rec.on_ack(replies[0], {});
    CHECK(audio.stats().responses == resp_after_sel);  // voice NEVER replayed on ack!
    CHECK(session->tick());
    const render::GalacticPanelSnapshot snap_after_sel = capture_snap();
    const std::vector<uint32_t> auth_sel = game::galactic_authoritative_selection(snap_after_sel, sel_rec.selection());
    CHECK(auth_sel == std::vector<uint32_t>{fleet_a_id});
    sel_rec.on_published_tick(snap_after_sel.tick, auth_sel);
    CHECK(!sel_rec.pending() && sel_rec.selection() == std::vector<uint32_t>{fleet_a_id});
    CHECK(sel_rec.confirmed_selection() == std::vector<uint32_t>{fleet_a_id});

    // 2. Planet changing owner before reply -> refused (OwnerChanged), 0 gameplay effect on new owner's planet.
    render::GalacticPanelSnapshot snap_planet = capture_snap();
    const auto acc_prod = queue.enqueue(game::build_galactic_order_request(
        &snap_planet, gen, mode_inst,
        commands::ev::production(static_cast<uint16_t>(ship_type), home_id, false, 1, 0)));
    const auto acc_act = queue.enqueue(*game::build_galactic_special_request(
        snap_planet, game::GalacticSpecialAction::activate_fleet(fleet_a_id, home_id), gen, mode_inst));
    CHECK(acc_prod.accepted() && acc_act.accepted());
    // Flip Home owner from Empire (0) to Rebel (1) BEFORE drain_on_owner!
    CHECK(g->change_owner(g->planets()[0].object, 1));
    const uint64_t resp_before_planet_refusal = audio.stats().responses;
    queue.drain_on_owner(*session, gen, mode_inst);
    replies.clear();
    queue.take_replies(replies);
    CHECK(replies.size() == 2);
    CHECK(replies[0].refused() && replies[0].refusal == game::AdmissionRefusal::OwnerChanged);
    CHECK(replies[1].refused() && replies[1].refusal == game::AdmissionRefusal::OwnerChanged);
    CHECK(queue.stats().refused_owner_changed == 2);
    CHECK(session->tick());
    CHECK(g->planets()[0].queue[0].empty() && g->planets()[0].queue[1].empty());  // 0 gameplay effect!
    CHECK(audio.stats().responses == resp_before_planet_refusal);  // 0 voice replay on refusal!

    // Restore Home to Empire (0) for fleet owner-flip test.
    CHECK(g->change_owner(g->planets()[0].object, 0));

    // 3. Fleet changing owner before reply -> refused (OwnerChanged), 0 gameplay effect on new owner's fleet.
    render::GalacticPanelSnapshot snap_fleet = capture_snap();
    const commands::EventData move_a = commands::ev::move_object_to_object(fleet_a_id, target_id);
    fire_local_voice(snap_fleet, move_a, {fleet_a_id});
    const uint64_t resp_after_move_voice = audio.stats().responses;
    if (audio.active()) CHECK(resp_after_move_voice == resp_before_planet_refusal + 1);
    const auto acc_move = queue.enqueue(game::build_galactic_order_request(&snap_fleet, gen, mode_inst, move_a));
    CHECK(acc_move.accepted());
    // Flip fleet_a owner from Empire (0) to Rebel (1) BEFORE drain_on_owner!
    const objects::ObjectHandle fleet_a_h = g->store().find(static_cast<objects::ObjectId>(fleet_a_id));
    CHECK(g->change_owner(fleet_a_h, 1));
    queue.drain_on_owner(*session, gen, mode_inst);
    replies.clear();
    queue.take_replies(replies);
    CHECK(replies.size() == 1 && replies[0].refused() && replies[0].refusal == game::AdmissionRefusal::OwnerChanged);
    CHECK(queue.stats().refused_owner_changed == 3);
    CHECK(session->tick());
    const uint32_t fi_a = g->fleet_of(fleet_a_h);
    CHECK(fi_a != kNoFleet && !g->fleets()[fi_a].moving);  // 0 gameplay effect on flipped fleet!
    CHECK(audio.stats().responses == resp_after_move_voice);  // 0 voice replay on refusal!

    // 4. Special dialogs routed through CommandAdmissionQueue: exact payload & stale dialog refusal (0 bytes).
    {
        render::GalacticPanelSnapshot sd_snap = capture_snap();
        sd_snap.economy.local_credits = 5000.0f;
        auto& sd = sd_snap.actions.special_dialog;
        sd.open = true;
        sd.kind = kSpecialBlackMarket;
        sd.frame = 77;
        sd.planet = 0;
        sd.planet_id = home_id;
        sd.hero_id = fleet_a_id;
        sd.respawn_seconds = 30.0f;
        sd.black_market.push_back({0, 500.0f, false, 0, 0x12345678u, "BM_Test"});
        auto bm_req = game::build_galactic_special_request(
            sd_snap, game::GalacticSpecialAction::black_market(0), gen, mode_inst);
        CHECK(bm_req.has_value());
        CHECK(bm_req->event.type() == commands::EventType::SpecialAbility && bm_req->event.u("kind") == kSpecialBlackMarket);
        CHECK(bm_req->expected_special_dialog_kind == kSpecialBlackMarket && bm_req->expected_special_dialog_frame == 77);
        CHECK(bm_req->story_buy_black_market_item == "BM_Test");
        // Live session has NO open special dialog -> drain_on_owner refuses cleanly with StaleTarget (0 bytes submitted).
        const uint64_t applied_before = session->host().commands_applied();
        const auto acc_bm = queue.enqueue(std::move(*bm_req));
        CHECK(acc_bm.accepted());
        queue.drain_on_owner(*session, gen, mode_inst);
        replies.clear();
        queue.take_replies(replies);
        CHECK(replies.size() == 1 && replies[0].refused() && replies[0].refusal == game::AdmissionRefusal::StaleTarget);
        CHECK(session->tick());
        CHECK(session->host().commands_applied() == applied_before);

        // Battle choice & BeginLinked builders from copied advisor prompt snapshot.
        sd_snap.advisor.prompt.pending = true;
        sd_snap.advisor.prompt.linked = false;
        sd_snap.advisor.prompt.planet = 0;
        auto bc_req = game::build_galactic_special_request(
            sd_snap, game::GalacticSpecialAction::choose_battle(BattleChoice::AutoResolve), gen, mode_inst);
        CHECK(bc_req.has_value() && bc_req->require_battle_choice_pending &&
              bc_req->battle_choice_value == static_cast<uint8_t>(BattleChoice::AutoResolve));
        const auto acc_bc = queue.enqueue(std::move(*bc_req));
        CHECK(acc_bc.accepted());
        queue.drain_on_owner(*session, gen, mode_inst);
        replies.clear();
        queue.take_replies(replies);
        CHECK(replies.size() == 1 && replies[0].refused() && replies[0].refusal == game::AdmissionRefusal::StaleTarget);
    }

    // 5. Refusal, late response after mode change (StaleMode), and newer selection:
    //    Validate selection outcome and gameplay outcome separately, and assert ZERO voice replays.
    CHECK(g->change_owner(fleet_a_h, 0));
    const auto s_new = g->spawn_unit(0, 0, ship_type);
    CHECK(s_new);
    g->set_galactic_stealth(s_new, true);
    const auto s_new_other = g->spawn_unit(0, 0, ship_type);
    CHECK(s_new_other);
    const uint32_t fleet_b_id = static_cast<uint32_t>(g->store().id(g->fleets()[g->fleet_containing(s_new)].object));
    CHECK(fleet_b_id != 0 && fleet_b_id != fleet_a_id);

    render::GalacticPanelSnapshot snap_mode = capture_snap();
    const uint64_t old_mode = mode_inst;
    const uint64_t new_mode = mode_inst + 1;
    // Player selects fleet_a and issues a move under old_mode.
    const auto acc_stale_sel = queue.enqueue(
        game::build_galactic_order_request(&snap_mode, gen, old_mode, commands::ev::select({fleet_a_id})));
    const auto acc_stale_move = queue.enqueue(
        game::build_galactic_order_request(&snap_mode, gen, old_mode, commands::ev::move_object_to_object(fleet_a_id, target_id)));
    CHECK(acc_stale_sel.accepted() && acc_stale_move.accepted());
    sel_rec.on_local_select(acc_stale_sel.id, {fleet_a_id});
    // Mode switches and player makes a NEWER local selection {fleet_b_id} (1 local voice).
    const commands::EventData sel_b = commands::ev::select({fleet_b_id});
    fire_local_voice(snap_mode, sel_b, {fleet_b_id});
    const uint64_t resp_after_new_sel = audio.stats().responses;
    const auto acc_new_sel = queue.enqueue(game::build_galactic_order_request(&snap_mode, gen, new_mode, sel_b));
    CHECK(acc_new_sel.accepted());
    sel_rec.on_local_select(acc_new_sel.id, {fleet_b_id});
    // Drain under new_mode: stale old_mode select + move are refused (StaleMode); newer select is scheduled.
    queue.drain_on_owner(*session, gen, new_mode);
    replies.clear();
    queue.take_replies(replies);
    CHECK(replies.size() == 3);
    CHECK(replies[0].refused() && replies[0].refusal == game::AdmissionRefusal::StaleMode);
    CHECK(replies[1].refused() && replies[1].refusal == game::AdmissionRefusal::StaleMode);
    CHECK(replies[2].scheduled());
    // Feed all replies (stale refusals + newer ack) into SelectionReconciler:
    const std::vector<uint32_t> synced_a{fleet_a_id};
    for (const auto& ack : replies) sel_rec.on_ack(ack, synced_a);
    // Selection outcome: newer selection {fleet_b_id} is preserved, NEVER overwritten by stale refusal!
    CHECK(sel_rec.selection() == std::vector<uint32_t>{fleet_b_id});
    CHECK(session->tick());
    // Gameplay outcome (validated separately): neither fleet_a nor fleet_b started moving!
    CHECK(!g->fleets()[g->fleet_of(fleet_a_h)].moving);
    const objects::ObjectHandle fleet_b_h = g->store().find(static_cast<objects::ObjectId>(fleet_b_id));
    CHECK(!g->fleets()[g->fleet_of(fleet_b_h)].moving);
    // Voice outcome: ZERO voice replays on ack, refusal, or stale reply!
    CHECK(audio.stats().responses == resp_after_new_sel);

    // 6. Destroy source GameSession completely and verify copied-data galactic voice still resolves fleet -> member!
    session.reset();
    audio.update(5.0);
    CHECK(snap_mode.fleets.find_fleet(fleet_a_id) != nullptr);
    fire_local_voice(snap_mode, commands::ev::move_object_to_object(fleet_a_id, target_id), {fleet_a_id});
    if (audio.active()) CHECK(audio.stats().responses == resp_after_new_sel + 1);
    return 0;
}

static int planet_hover_test() {
    render::GalacticPlanetPanelSnap::PlanetEntry p;
    ui::TextDatabase text;
    text.add("TEXT_TOOLTIP_CREDITS_CURRENT", u"Income");
    text.add("TEXT_TOOLTIP_CREDITS_BASE", u"Base");
    text.add("TEXT_TOOLTIP_CREDITS_TOTAL", u"Total");
    p.income.base_value = 120;
    p.income.net_preview = 177;
    p.income.lines = {{kIncomeBase, 120}, {kIncomeTrade, 67}};
    p.income.siphoned = 10;
    ui::TooltipConfig cfg;
    const auto hidden = game::planet_credit_entry(p, text);
    CHECK(hidden.header == U"Base" && hidden.rows.empty());
    CHECK(hidden.cost == U"$ 120");
    p.info_mask = render::planet_info_bit(PlanetInfo::CreditIncome);
    const auto income = game::planet_credit_entry(p, text);
    CHECK(income.cost == U"$ 177" && income.rows.empty());
    p.info_mask |= render::planet_info_bit(PlanetInfo::CreditIncomeBreakdown);
    const auto breakdown = game::planet_credit_entry(p, text);
    CHECK(breakdown.header == U"Income" && breakdown.rows.size() == 4);
    CHECK(breakdown.rows.front().right == U"$ 120");
    CHECK(breakdown.rows[2].right == U"$ -10");
    CHECK(breakdown.rows.back().left == U"Total" && breakdown.rows.back().right == U"$ 177");
    cfg.enc_population_x = 11;
    const ui::EncyclopediaEntry ordinary;
    const float normal = ordinary.header_left(cfg, false);
    const float left = breakdown.header_left(cfg, false);
    cfg.enc_population_x = 19;
    CHECK(breakdown.header_left(cfg, false) == left + 8);
    CHECK(ordinary.header_left(cfg, false) == normal);
    CHECK(ordinary.header_left(cfg, true) == normal - 19);
    render::GalacticPanelSnapshot panels;
    panels.diplomacy.players.resize(2);
    panels.diplomacy.players[1].neutral = true;
    p.control = -2.0f;
    p.map_owner = 0;
    const auto control = [&](int32_t count, const std::string& icon = "emblem.tga") {
        ui::EncyclopediaEntry e;
        e.icon = icon;
        e.pip_color = {201, 90, 31, 255};
        game::add_control_pips(e, p, panels.diplomacy, count);
        return e;
    };
    CHECK(control(5).pip_rows.empty());
    p.revealed_raw = true;
    CHECK(control(5).pip_rows.empty());
    p.info_mask |= render::planet_info_bit(PlanetInfo::PoliticalControl);
    const auto visible = control(5);
    CHECK(visible.pip_rows.size() == 1);
    const auto& row = visible.pip_rows.front();
    CHECK(row.total == 5 && row.filled == 2);
    CHECK(row.tint(visible.pip_color, 1).r == 201);
    const auto dim = row.tint(visible.pip_color, 2);
    CHECK(dim.r == 100 && dim.g == 45 && dim.b == 15 && dim.a == 255);
    CHECK(control(4).pip_rows.front().total == 4);
    CHECK(control(0).pip_rows.empty());
    CHECK(control(5, "").pip_rows.empty());
    p.control = 2.25f;
    CHECK(control(4).pip_rows.front().filled == 3);
    p.map_owner = 1;
    p.control = 0;
    const auto neutral = control(5);
    CHECK(neutral.pip_rows.size() == 1 && neutral.pip_rows.front().total == 1 && neutral.pip_rows.front().filled == 0);
    p.map_owner = -1;
    CHECK(control(5).pip_rows.empty());
    return 0;
}

ALAMO_TEST_MAIN("alamo_game_galactic_hud_feed_tests") {
    CHECK(planet_hover_test() == 0);
    CHECK(special_panels() == 0);
    CHECK(presentation_move_ends_the_owner_first() == 0);
    CHECK(fleet_drop() == 0);
    CHECK(garrison_drag_story_events() == 0);
    CHECK(panel_snapshot_mutation_and_destruction() == 0);
    CHECK(galactic_order_admission_ownership_and_voices_1936() == 0);
    game::GameData data;
    auto& rules = data.rules;
    rules.factions.resize(3);
    rules.factions[0].name = "Empire";
    rules.factions[1].name = "Rebel";
    for (size_t i = 0; i < 2; ++i) rules.factions[i].can_control_planets = rules.factions[i].is_playable = true;
    rules.factions[2].name = "Neutral";
    rules.factions[2].is_neutral = true;
    rules.types.resize(8);
    rules.types[0].kind = UnitKind::Planet;
    rules.types[0].max_space_base = 3;
    rules.types[0].ground_structure_slots = 4;
    rules.types[1].kind = UnitKind::SpaceUnit;
    rules.types[1].hyperspace = true;
    rules.types[1].hyperspace_speed = 1.0f;
    rules.types[1].build_cost = 1050;
    rules.types[2].kind = UnitKind::StarBase;
    rules.types[2].base_level = 1;
    rules.types[3].kind = UnitKind::GroundUnit;
    rules.types[4].kind = UnitKind::GroundUnit;
    rules.types[4].company_transport = 1;
    rules.types[4].always_spawn_in_orbit = true;
    rules.types[5].kind = UnitKind::Squadron;
    rules.types[1].squadron_capacity = 1;
    rules.types[6].kind = rules.types[7].kind = UnitKind::GroundStructure;
    rules.types[6].dummy = kDummyGroundStructure;
    rules.types[6].build_cost = 750;
    rules.types[7].dummy = kDummyOrbitalStructure;
    rules.special.types.resize(8);
    rules.special.types[1].ability_entry_names = {"Destroy"};
    rules.special.activated_destroy_planet = {"Destroy"};
    GalacticSetup setup;
    for (const char* name : {"Home", "Away", "Far", "Beyond"}) {
        const auto row = setup.map.planets.add(name);
        setup.map.planets.flags[row] = kPlanetHasPlanetBehavior;
        setup.planet_type.push_back(0);
    }
    setup.map.planets.position[1].x = 50.0f;
    setup.map.planets.position[2].x = 500.0f;
    setup.map.planets.position[3].x = 100.0f;
    setup.map.max_fleet_move_distance = 60.0f;  // Beyond requires transit through hostile Away
    setup.players.resize(3);
    for (uint32_t i = 0; i < 3; ++i) setup.players[i].faction = i;
    setup.players[0].human = true;
    setup.players[0].credits = 1500.0f;
    setup.forces = {{0, 0, 2}, {0, 0, 1}, {0, 0, 1}, {0, 0, 3}, {1, 1, 2}, {1, 1, 1}, {1, 2, 2}, {1, 2, 1}};
    objects::IdCounter ids;
    objects::ObjectStore store{objects::ModeKind::Galactic, objects::StoreKind::Primary, data.types, &ids};
    SimRng rng{0x1234u};
    GalacticSim sim{rules, store, rng};
    std::vector<std::string> diag;
    CHECK(sim.start(std::move(setup), &diag));
    sim.reveal_all_planets();
    // The siphon is visible even in fog. Only the player receiving it sees the smuggler badge.
    sim.set_siphon(0, 1, 0.25f, 100);
    sim.set_siphon(1, 0, 0.25f, 100);
    sim.set_siphon(2, 0, 0.25f, 100);
    VisibilityKey spy;
    spy.object = 4242;
    CHECK(sim.add_visibility_modifier(1, 0, spy, kVisMaximum, -1.0f));

    std::vector<ui::HudTypeInfo> types(8);
    types[6].icon_name = "barracks";
    types[7].icon_name = "yard";
    types[4].icon_name = "transport";
    types[1].icon_name = "ship";
    types[3].icon_name = "trooper";
    ui::TextDatabase text;
    game::SessionPresentation campaign;
    campaign.holocron.sample(sim);
    campaign.holocron.sample(sim);
    CHECK(campaign.holocron.samples() == 1);
    const auto chart = campaign.holocron.chart(sim, data, text);
    CHECK(chart.economy.size() == 2 && chart.military.size() == 2 && chart.planets.size() == 2);
    campaign.end_session();
    CHECK(campaign.holocron.chart(sim, data, text).economy.empty());

    ui::HudConstants constants;
    game::GalacticHudFeed feed(data, types, text, constants);
    game::GalacticHudView view;
    view.local_player = 0;
    std::vector<game::GalacticHudPlanet> shown(4);
    for (PlanetIndex i = 0; i < shown.size(); ++i) {
        shown[i].row = i;
        shown[i].id = store.id(sim.planets()[i].object);
        shown[i].starbase_level = 1;
    }
    shown[2].fogged = true;
    ui::GalacticHudFrame frame;
    std::vector<ui::GalacticPlanetInfo> planets;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(frame.planets.size() == 4);
    const auto& home = planets[0];
    CHECK(home.name == U"Home" && home.space_max == 3 && home.ground_max == 4);
    CHECK(home.smuggled && !home.smuggler);
    CHECK(planets[1].smuggler && !planets[1].smuggled);
    CHECK(planets[2].smuggler && !planets[2].smuggled);
    CHECK(home.garrison_icon == "trooper");
    CHECK(home.stacks.size() == 2);
    CHECK(home.stacks[0].icon == "ship" && home.stacks[0].units == 2);
    CHECK(home.stacks[1].icon == "trooper");
    CHECK(!planets[1].fogged && planets[1].stacks.size() == 1);
    CHECK(planets[1].stacks.front().icon == "ship");
    CHECK(planets[2].fogged && planets[2].stacks.empty() && !planets[2].building);
    view.selected_fleet = home.stacks[0].fleet;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(planets[0].stacks[0].selected);
    CHECK(frame.slot_sources.size() == 1 && frame.slot_sources[0].fleet == view.selected_fleet &&
          frame.slot_sources[0].planet == planets[0].planet && !frame.slot_sources[0].unit);
    CHECK(frame.providers.fleet_destination);
    CHECK(frame.providers.fleet_destination({}, planets[0].planet));
    CHECK(frame.providers.fleet_destination({}, planets[1].planet));
    const auto stranded = static_cast<uint32_t>(store.id(sim.planets()[0].surface.front()));
    CHECK(frame.providers.fleet_destination({&stranded, 1}, planets[0].planet));
    CHECK(!frame.providers.fleet_destination({&stranded, 1}, planets[1].planet));
    CHECK(!frame.providers.fleet_destination({}, planets[2].planet));  // disconnected
    {  // #1822: a planet's id names the garrison there. #1821: landing needs troops aboard, over the planet, and a surface.
        const uint32_t here = planets[0].planet, ships = home.stacks[0].fleet;
        CHECK(home.stacks[1].land && home.stacks[1].fleet == here);
        CHECK(frame.providers.fleet_destination({&here, 1}, here));
        CHECK(!frame.providers.fleet_destination({&here, 1}, planets[1].planet));  // no transport to jump with
        CHECK(!frame.providers.land_destination({&ships, 1}, here));                // two warships
        const auto trooper = sim.planets()[0].surface.front();
        CHECK(sim.launch_units(0, 0, {&trooper, 1}) == commands::RejectReason::None);
        feed.fill(&sim, shown, view, planets, frame);
        const auto loaded = static_cast<uint32_t>(store.id(sim.fleets()[sim.fleet_containing(trooper)].object));
        CHECK(frame.providers.land_destination({&loaded, 1}, here));
        CHECK(!frame.providers.land_destination({&loaded, 1}, planets[1].planet));  // not in that orbit
        rules.types[0].surface_accessible = false;
        feed.reset();
        feed.fill(&sim, shown, view, planets, frame);
        CHECK(!frame.providers.land_destination({&loaded, 1}, here));
        rules.types[0].surface_accessible = true;
        CHECK(sim.execute(0, commands::fleet_management_event(commands::kFleetLand, here, loaded, commands::kNoObject)) == commands::RejectReason::None);
        feed.reset();
        feed.fill(&sim, shown, view, planets, frame);
    }
    CHECK(!frame.providers.fleet_destination({&planets[1].stacks.front().fleet, 1}, planets[1].planet));  // foreign
    StoryGates gates;
    gates.set(1, StoryGates::kRestricted, true);
    sim.set_story_gates(gates);
    // Provider reads the immutable snapshot captured at the last fill, not the mutated live sim.
    CHECK(frame.providers.fleet_destination({}, planets[1].planet));
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(!frame.providers.fleet_destination({}, planets[1].planet));
    sim.set_story_gates({});
    view.selected_planet = planets[0].planet;
    view.zoomed = true;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(frame.organize_open && frame.planets[0].selected && frame.structure_slots == 4);
    CHECK(frame.garrison_shown && frame.garrison_known && frame.garrison.size() == 1);
    CHECK(frame.garrison.front().icon == "trooper" && !frame.garrison.front().foreign);
    CHECK(!frame.garrison.front().selected);
    // #1598: the selection can change while the campaign is paused on this planet.
    const auto fleet_id = view.selected_fleet;
    const auto* home_fleet = game::fleet_by_id(sim, fleet_id);
    CHECK(home_fleet && home_fleet->contents.size() == 2);
    const auto second = static_cast<uint32_t>(store.id(home_fleet->contents.back()));
    view.selected_fleet = stranded;
    view.selection = {stranded, second};
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(frame.garrison.front().selected);
    std::vector<ui::GalacticFleet> panes;
    frame.providers.fleets(view.selected_planet, panes);
    CHECK(panes.size() == 1 && panes.front().units.size() == 2);
    CHECK(!panes.front().units.front().selected && panes.front().units.back().selected);
    view.selection.clear();
    view.selected_fleet = fleet_id;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(!frame.garrison.front().selected);
    panes.clear();
    frame.providers.fleets(view.selected_planet, panes);
    CHECK(panes.size() == 1 && panes.front().units.size() == 2 && !panes.front().units.back().selected);
    CHECK(frame.credits == static_cast<int64_t>(sim.credits(0)) && frame.day == sim.galactic_day());
    ui::GalacticSpecialAbility row;
    CHECK(frame.providers.drag_special_ability(view.selected_fleet, view.selected_planet, row));
    CHECK(row.text_key == "TEXT_TOOLTIP_ABILITY_DESTROY_PLANET_NAME" && row.icon == "ship");
    row = {};
    CHECK(frame.providers.drag_special_ability(view.selected_fleet, view.selected_planet, row) && row.icon == "ship");
    CHECK(sim.spawn_unit(0, 0, 4));
    CHECK(sim.spawn_unit(0, 0, 7));
    CHECK(sim.spawn_unit(0, 0, 6));
    feed.reset();
    view.selected_planet = planets[0].planet;
    view.map_open = true;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(frame.advanced_map_open && frame.planet_map.planet == view.selected_planet);
    CHECK(!frame.planet_map.foreign && frame.planet_map.units == 1 && frame.planet_map.structure_cap == 4);
    CHECK(frame.planet_map.structures == 1);  // #1819: the shipyard is no surface building
    CHECK(frame.structure_icons.size() == 1 && frame.structure_icons.front() == "barracks");
    {  // #1840: the sell offers
        CHECK(frame.structure_objects.size() == 1);
        const uint32_t structure = frame.structure_objects.front();
        const auto offer = frame.providers.sell_offer(structure);
        CHECK(offer && offer->refund == 375);
        CHECK(!frame.providers.sell_offer(commands::kNoObject));
    }
    CHECK(frame.planet_map.orbit.size() == 1);
    CHECK(frame.planet_map.orbit.front().icon == "transport");
    const auto* fleet = game::fleet_by_id(sim, view.selected_fleet);
    CHECK(fleet && fleet->slot == 0);
    const auto preview = game::fleet_preview_units(sim, 0, *fleet);
    CHECK(preview.size() == planets[0].stacks.front().units && preview.size() == 3);
    CHECK(game::fleet_preview_units(sim, 0, sim.fleets()[sim.fleet_containing(preview.back())]) == preview);
    const auto unit = static_cast<uint32_t>(store.id(preview.front()));
    view.selection = {unit};
    view.selected_fleet = unit;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(frame.slot_sources.size() == 1 && frame.slot_sources.front().unit == unit &&
          frame.slot_sources.front().fleet == static_cast<uint32_t>(store.id(sim.fleets()[sim.fleet_containing(preview.front())].object)));
    // #1614: a stranded squadron can travel with the carrier in the same map button.
    const auto fighter = sim.spawn_unit(0, 0, 5);
    CHECK(fighter);
    sim.set_galactic_stealth(fighter, true);
    feed.reset();
    feed.fill(&sim, shown, view, planets, frame);
    const auto& button = planets[0].stacks.front();
    CHECK(button.merged_fleets.size() == 2);
    const uint32_t squadron = button.merged_fleets.back();
    const uint32_t carrier = button.fleet;
    view.selection = {squadron};
    view.selected_fleet = squadron;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(!frame.providers.fleet_destination({}, planets[1].planet));
    const uint32_t drag[]{squadron, carrier};
    CHECK(frame.providers.fleet_destination(drag, planets[1].planet));
    CHECK(!frame.providers.fleet_destination({}, planets[1].planet));
    view.selection.push_back(carrier);
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(frame.providers.fleet_destination({}, planets[1].planet));
    CHECK(!frame.providers.fleet_destination({}, planets[2].planet));
    // Changing the lead of a mixed-stealth group preserves the same transit options.
    const uint32_t reversed[]{carrier, squadron};
    CHECK(!frame.providers.fleet_destination({}, planets[3].planet) && !frame.providers.fleet_destination(reversed, planets[3].planet));
    // #2220: the targets, selected or dragged, are the planets the order accepts. Away's base bars the way to Beyond.
    const uint32_t lead[]{carrier};
    for (PlanetIndex to = 1; to < planets.size(); ++to) {
        std::vector<PlanetIndex> path;
        const bool accepted = sim.order_path(0, 0, to, false, path) == commands::RejectReason::None;
        CHECK(accepted == (to == 1) && frame.providers.fleet_destination(lead, planets[to].planet) == accepted);
        CHECK(game::fleet_drag_route(sim, 0, carrier, to) == path);
    }
    gates = {};
    gates.fleet_combine = false;
    sim.set_story_gates(gates);
    // Immutable until the next snapshot capture/fill.
    CHECK(frame.providers.fleet_destination({}, planets[1].planet));
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(!frame.providers.fleet_destination({}, planets[1].planet));
    CHECK(!frame.providers.fleet_destination(reversed, planets[1].planet));
    sim.set_story_gates({});
    view.selection.push_back(stranded);
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(!frame.providers.fleet_destination({}, planets[1].planet));
    view.selection.clear();
    view.selected_fleet = 0;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(frame.slot_sources.empty());
    // #1600: allied fleets have separate buttons even without enemy fleet-count visibility.
    sim.set_relation(0, 1, Relation::Ally);
    CHECK(sim.spawn_unit(1, 2, 4));
    feed.reset();
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(!sim.can_see_planet_info(0, 2, GalacticSim::PlanetInfo::NumFleets));
    CHECK(planets[2].stacks.size() == 2 && planets[2].stacks[0].fleet != planets[2].stacks[1].fleet);
    for (const auto& stack : planets[2].stacks) {
        const auto* ally = game::fleet_by_id(sim, stack.fleet);
        CHECK(ally && stack.units == 1 && game::fleet_preview_units(sim, 0, *ally) == ally->contents);
    }
    return 0;
}
