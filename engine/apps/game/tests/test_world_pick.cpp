// alamo_game_world_pick_tests (data-free): the tactical world pick 0x36600 (HUD_GAPS §2.2) through
// game::tactical_pick_tests on a SpaceMode with hand-built model collision data (TacticalMode::set_model_source):
// a hit on a collision mesh, a miss inside the model's bound box but outside its meshes (the box-only pick hits there),
// the Mouse_Collide_Override_Sphere_Radius sphere when the precise test misses, the nearest hit over the candidates
// (not the nearest box), equal t -> lower id, the tree box for a type without model data, and mouse_spheres.
// Also #1021: the radar blip filter on types built from XML (ui::build_hud_type_table + ui::radar_blip_shown).
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "alamo/core/file_provider.hpp"
#include "alamo/game/battle_input.hpp"
#include "alamo/game/battle_observers.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/game/tactical_hud_state.hpp"
#include "alamo/game/world_pick.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/sim/game_modes.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/movement/passability.hpp"
#include "alamo/tactical/movement/space_avoid.hpp"
#include "alamo/test/stub_battle_view.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/ui/hud_world.hpp"
#include "alamo/ui/tactical_hud.hpp"

using namespace alamo;
namespace mv = alamo::tactical::movement;

using ::alamo::test::g_fail;

namespace {

class MemoryProvider final : public FileProvider {
public:
    void add(const std::string& path, const std::string& text) {
        files_[normalize_path(path)] = std::vector<uint8_t>(text.begin(), text.end());
    }
    bool read(std::string_view path, std::vector<uint8_t>& out) const override {
        auto it = files_.find(normalize_path(path));
        if (it == files_.end()) return false;
        out = it->second;
        return true;
    }
    bool exists(std::string_view path) const override { return files_.count(normalize_path(path)) != 0; }
    std::string origin(std::string_view path) const override { return exists(path) ? "mem:" + std::string(path) : ""; }

private:
    std::map<std::string, std::vector<uint8_t>> files_;
};

const char* kTypes = R"(<?xml version="1.0"?>
<Pick>
 <SpaceUnit Name="Pick_Station"><Behavior>SELECTABLE</Behavior><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living></SpaceUnit>
 <SpaceUnit Name="Pick_Fighter"><Behavior>SELECTABLE</Behavior><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <Mouse_Collide_Override_Sphere_Radius>60.0</Mouse_Collide_Override_Sphere_Radius></SpaceUnit>
 <SpaceUnit Name="Pick_Box"><Behavior>SELECTABLE</Behavior><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living><Custom_Hard_XExtent>30</Custom_Hard_XExtent></SpaceUnit>
 <Marker Name="Pick_Marker"><Is_Marker>Yes</Is_Marker><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living></Marker>
</Pick>
)";

struct World {
    std::unique_ptr<MemoryProvider> files;
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    objects::TypeIndex station = objects::kNone, fighter = objects::kNone, box = objects::kNone, marker = objects::kNone;
    std::shared_ptr<const mv::AvoidModel> station_model, fighter_model;
    std::vector<game::MouseSphere> spheres;
};

void add_quad(mv::AvoidModel::Mesh& m, mv::F3 a, mv::F3 b, mv::F3 c, mv::F3 d) {
    m.tris.insert(m.tris.end(), {a, b, c, a, c, d});
}

// A plate in the model x-z plane (y = 0): two strips, z in [150, 200] and [-200, -150], x in [-200, 200]; the
// collision bound is [-200, 200] x [-10, 10] x [-200, 200]. So the middle of the bound has no mesh.
mv::AvoidModel make_station_model() {
    mv::AvoidModel m;
    m.bound_c = {0.0f, 0.0f, 0.0f};
    m.bound_h = {200.0f, 10.0f, 200.0f};
    mv::AvoidModel::Mesh top;
    top.name = "TOP";
    top.lo = {-200.0f, -0.5f, 150.0f};
    top.hi = {200.0f, 0.5f, 200.0f};
    add_quad(top, {-200.0f, 0.0f, 150.0f}, {200.0f, 0.0f, 150.0f}, {200.0f, 0.0f, 200.0f}, {-200.0f, 0.0f, 200.0f});
    mv::AvoidModel::Mesh bottom;
    bottom.name = "BOTTOM";
    bottom.lo = {-200.0f, -0.5f, -200.0f};
    bottom.hi = {200.0f, 0.5f, -150.0f};
    add_quad(bottom, {-200.0f, 0.0f, -200.0f}, {200.0f, 0.0f, -200.0f}, {200.0f, 0.0f, -150.0f}, {-200.0f, 0.0f, -150.0f});
    m.meshes.push_back(std::move(top));
    m.meshes.push_back(std::move(bottom));
    return m;
}

// A 10-unit cube (half 5) with its 6 faces as triangles.
mv::AvoidModel make_cube_model() {
    mv::AvoidModel m;
    m.bound_c = {0.0f, 0.0f, 0.0f};
    m.bound_h = {5.0f, 5.0f, 5.0f};
    mv::AvoidModel::Mesh c;
    c.name = "HULL";
    c.lo = {-5.0f, -5.0f, -5.0f};
    c.hi = {5.0f, 5.0f, 5.0f};
    const float s = 5.0f;
    add_quad(c, {-s, -s, -s}, {s, -s, -s}, {s, -s, s}, {-s, -s, s});
    add_quad(c, {-s, s, -s}, {s, s, -s}, {s, s, s}, {-s, s, s});
    add_quad(c, {-s, -s, -s}, {-s, s, -s}, {-s, s, s}, {-s, -s, s});
    add_quad(c, {s, -s, -s}, {s, s, -s}, {s, s, s}, {s, -s, s});
    add_quad(c, {-s, -s, -s}, {s, -s, -s}, {s, s, -s}, {-s, s, -s});
    add_quad(c, {-s, -s, s}, {s, -s, s}, {s, s, s}, {-s, s, s});
    m.meshes.push_back(std::move(c));
    return m;
}

std::unique_ptr<World> make_world() {
    auto w = std::make_unique<World>();
    w->files = std::make_unique<MemoryProvider>();
    w->files->add("Data\\XML\\GameObjectFiles.xml", "<GameObjectFiles><File>PickTypes.xml</File></GameObjectFiles>");
    w->files->add("Data\\XML\\PickTypes.xml", kTypes);
    w->files->add("Data\\XML\\FactionFiles.xml", "<Faction_Files></Faction_Files>");
    CHECK(w->raw.load(*w->files));
    CHECK(w->types.build(w->raw, w->files.get()));
    w->station = w->types.resolve_name("Pick_Station");
    w->fighter = w->types.resolve_name("Pick_Fighter");
    w->box = w->types.resolve_name("Pick_Box");
    w->marker = w->types.resolve_name("Pick_Marker");
    CHECK(w->station != objects::kNone && w->fighter != objects::kNone && w->box != objects::kNone);
    w->station_model = std::make_shared<mv::AvoidModel>(make_station_model());
    w->fighter_model = std::make_shared<mv::AvoidModel>(make_cube_model());
    w->spheres = game::mouse_spheres(w->types);
    return w;
}

// A space mode whose model source knows the station and fighter models (Pick_Box: no model data).
struct Battle {
    objects::IdCounter ids;
    std::unique_ptr<sim::SpaceMode> mode;
};
std::unique_ptr<Battle> make_battle(const World& w) {
    auto b = std::make_unique<Battle>();
    b->mode = std::make_unique<sim::SpaceMode>(w.types, b->ids, 2u);
    const World* wp = &w;
    b->mode->set_model_source([wp](objects::TypeIndex t) {
        sim::TacticalMode::ModelRef r;
        if (t == wp->station || t == wp->marker) r.model = wp->station_model;
        if (t == wp->fighter) r.model = wp->fighter_model;
        r.known = r.model != nullptr;
        return r;
    });
    return b;
}
uint32_t spawn(Battle& b, objects::TypeIndex type, alamo::Vec3 pos, alamo::Vec3 facing = {0.0f, 1.0f, 0.0f}) {
    objects::SpawnParams p;
    p.type = type;
    p.owner = 1;
    p.position = pos;
    p.facing = facing;  // the default: model y -> world -y, so the station plate lies in the world x-z plane
    const objects::ObjectHandle h = b.mode->spawn(p);
    return static_cast<uint32_t>(b.mode->primary().id(h));
}

// The camera on -Y looking at the origin; the test rays run along +Y (parallel to the view axis).
ui::View make_test_view() {
    ui::CameraParams cp;
    cp.eye = {0.0f, -2000.0f, 0.0f};
    cp.target = {0.0f, 0.0f, 0.0f};
    cp.zfar = 10000.0f;
    return ui::make_view(cp, 800, 600);
}
tactical::Ray ray_y(float x, float z) { return {{x, -2000.0f, z}, {0.0f, 4000.0f, 0.0f}, 1.0f}; }  // y -2000 -> 2000

bool near(float a, float b, float eps) { return std::fabs(a - b) <= eps; }

void test_mesh_hit_and_box_miss() {
    const auto w = make_world();
    const auto b = make_battle(*w);
    const uint32_t s = spawn(*b, w->station, {0.0f, 0.0f, 0.0f});
    const ui::View v = make_test_view();
    const ui::WorldPickTests tests = game::tactical_pick_tests(*b->mode, nullptr, w->spheres);
    tactical::QueryContext qc;
    const tactical::SpatialTree& all = b->mode->trees().all();
    // The tree box is the model collision bound: 400 x 20 x 400.
    const tactical::Aabb* box = all.bounds(s);
    CHECK(box && near(box->max.x - box->min.x, 400.0f, 0.01f) && near(box->max.z - box->min.z, 400.0f, 0.01f));
    // On a strip: the precise test hits the plate at y = 0 (t = 0.5).
    auto hit = ui::pick_world(all, v, ray_y(0.0f, 175.0f), tactical::kSkipDead, qc, &tests);
    CHECK(hit && hit->id == s && near(hit->t, 0.5f, 1e-4f));
    hit = ui::pick_world(all, v, ray_y(-150.0f, -180.0f), tactical::kSkipDead, qc, &tests);
    CHECK(hit && hit->id == s);
    // Through the middle of the bound: inside the box, no mesh there. The box-only pick takes the station; the world pick
    // picks nothing (the right click on open space next to a station moves instead of attacking).
    CHECK(ui::pick(all, ray_y(0.0f, 0.0f), tactical::kSkipDead, qc).has_value());
    CHECK(!ui::pick_world(all, v, ray_y(0.0f, 0.0f), tactical::kSkipDead, qc, &tests).has_value());
    CHECK(!ui::pick_world(all, v, ray_y(120.0f, -100.0f), tactical::kSkipDead, qc, &tests).has_value());
    // Without tests (or without a precise test) pick_world is the box pick.
    CHECK(ui::pick_world(all, v, ray_y(0.0f, 0.0f), tactical::kSkipDead, qc, nullptr).has_value());
    // Outside the bound: nothing.
    CHECK(!ui::pick_world(all, v, ray_y(0.0f, 260.0f), tactical::kSkipDead, qc, &tests).has_value());
}

void test_sphere_override() {
    const auto w = make_world();
    CHECK(w->spheres.size() == w->types.size() && near(w->spheres[w->fighter].radius, 60.0f, 0.0f) && w->spheres[w->station].radius == 0.0f);
    const auto b = make_battle(*w);
    const uint32_t f = spawn(*b, w->fighter, {400.0f, 0.0f, 0.0f});
    const uint32_t s = spawn(*b, w->station, {-400.0f, 0.0f, 0.0f});
    const ui::View v = make_test_view();
    const ui::WorldPickTests tests = game::tactical_pick_tests(*b->mode, nullptr, w->spheres);
    tactical::QueryContext qc;
    const tactical::SpatialTree& all = b->mode->trees().all();
    // On the hull: the precise hit (the cube face at y = -5).
    auto hit = ui::pick_world(all, v, ray_y(402.0f, 0.0f), tactical::kSkipDead, qc, &tests);
    CHECK(hit && hit->id == f && near(hit->t, (2000.0f - 5.0f) / 4000.0f, 1e-4f));
    // 40 units off the hull and off its tree box: the precise test misses, the 60-unit sphere at the position hits
    // (entry y = -sqrt(60^2 - 40^2)).
    CHECK(!ui::pick(all, ray_y(440.0f, 0.0f), tactical::kSkipDead, qc).has_value());
    hit = ui::pick_world(all, v, ray_y(440.0f, 0.0f), tactical::kSkipDead, qc, &tests);
    CHECK(hit && hit->id == f && near(hit->t, (2000.0f - std::sqrt(2000.0f)) / 4000.0f, 1e-3f));
    hit = ui::pick_world(all, v, ray_y(400.0f, 55.0f), tactical::kSkipDead, qc, &tests);
    CHECK(hit && hit->id == f);
    CHECK(!ui::pick_world(all, v, ray_y(470.0f, 0.0f), tactical::kSkipDead, qc, &tests).has_value());  // beyond 60
    // #2181 (0x398440): the sphere sits Ranged_Target_Z_Adjust (default 6) above the position.
    CHECK(ui::pick_world(all, v, ray_y(400.0f, 64.0f), tactical::kSkipDead, qc, &tests).has_value());
    CHECK(!ui::pick_world(all, v, ray_y(400.0f, -56.0f), tactical::kSkipDead, qc, &tests).has_value());
    // The station has no override sphere: its mesh gap stays a miss.
    CHECK(!ui::pick_world(all, v, ray_y(-400.0f, 0.0f), tactical::kSkipDead, qc, &tests).has_value());
    CHECK(s != f);
}

void test_nearest_hit_order() {
    const auto w = make_world();
    const ui::View v = make_test_view();
    tactical::QueryContext qc;
    {
        // The farther station first (lower id): the nearer hit wins whatever the id order.
        const auto b = make_battle(*w);
        const uint32_t far_id = spawn(*b, w->station, {0.0f, 500.0f, 0.0f});
        const uint32_t near_id = spawn(*b, w->station, {0.0f, -500.0f, 0.0f});
        CHECK(far_id < near_id);
        const ui::WorldPickTests tests = game::tactical_pick_tests(*b->mode, nullptr, w->spheres);
        const tactical::SpatialTree& all = b->mode->trees().all();
        auto hit = ui::pick_world(all, v, ray_y(0.0f, 175.0f), tactical::kSkipDead, qc, &tests);
        CHECK(hit && hit->id == near_id && near(hit->t, 0.375f, 1e-4f));
        // ignore: the next hit.
        hit = ui::pick_world(all, v, ray_y(0.0f, 175.0f), tactical::kSkipDead, qc, &tests, near_id);
        CHECK(hit && hit->id == far_id && near(hit->t, 0.625f, 1e-4f));
        // q6 t19 (OBJECT_SCRIPTS §10.3): a Lua-hidden object is skipped (no pick, no attack cursor): the next hit.
        const ui::WorldPickTests hid = game::tactical_pick_tests(
            *b->mode, nullptr, w->spheres, [near_id](objects::ObjectId id) { return static_cast<uint32_t>(id) == near_id; });
        CHECK(hid.skip && hid.skip(near_id) && !hid.skip(far_id) && !tests.skip(near_id));
        hit = ui::pick_world(all, v, ray_y(0.0f, 175.0f), tactical::kSkipDead, qc, &hid);
        CHECK(hit && hit->id == far_id);
    }
    {
        // The ray crosses the nearer station's bound in its mesh gap and the farther one's strip: the farther station
        // (the box-only pick returns the nearer box).
        const auto b = make_battle(*w);
        const uint32_t near_id = spawn(*b, w->station, {0.0f, -500.0f, 0.0f});
        const uint32_t far_id = spawn(*b, w->station, {0.0f, 500.0f, -100.0f});
        const ui::WorldPickTests tests = game::tactical_pick_tests(*b->mode, nullptr, w->spheres);
        const tactical::SpatialTree& all = b->mode->trees().all();
        const auto boxed = ui::pick(all, ray_y(0.0f, 75.0f), tactical::kSkipDead, qc);
        CHECK(boxed && boxed->id == near_id);
        const auto hit = ui::pick_world(all, v, ray_y(0.0f, 75.0f), tactical::kSkipDead, qc, &tests);
        CHECK(hit && hit->id == far_id && near(hit->t, 0.625f, 1e-4f));
    }
    {
        // Equal t: the lower id. A type without model data: its tree box stands in.
        const auto b = make_battle(*w);
        const uint32_t a = spawn(*b, w->station, {0.0f, 0.0f, 0.0f});
        const uint32_t c = spawn(*b, w->station, {0.0f, 0.0f, 0.0f});
        const uint32_t x = spawn(*b, w->box, {-600.0f, 0.0f, 0.0f});
        const ui::WorldPickTests tests = game::tactical_pick_tests(*b->mode, nullptr, w->spheres);
        const tactical::SpatialTree& all = b->mode->trees().all();
        auto hit = ui::pick_world(all, v, ray_y(0.0f, 175.0f), tactical::kSkipDead, qc, &tests);
        CHECK(a < c && hit && hit->id == a);
        hit = ui::pick_world(all, v, ray_y(-620.0f, 20.0f), tactical::kSkipDead, qc, &tests);  // inside the 30 extent box
        CHECK(hit && hit->id == x && near(hit->t, (2000.0f - 30.0f) / 4000.0f, 1e-4f));
        CHECK(!ui::pick_world(all, v, ray_y(-640.0f, 0.0f), tactical::kSkipDead, qc, &tests).has_value());
    }
}

// #2181, #2218: the published pick (the dedicated simulation thread, which has no live battle on the main thread) takes the
// same object as the live one at every point: a mesh's gap and the corners of its box are open space there too.
void test_published_pick_matches_live() {
    const auto w = make_world();
    const auto b = make_battle(*w);
    const uint32_t near_id = spawn(*b, w->station, {0.0f, -500.0f, 0.0f});
    const uint32_t far_id = spawn(*b, w->station, {60.0f, 500.0f, -100.0f}, {0.6f, 0.8f, 0.0f});
    spawn(*b, w->fighter, {-300.0f, 0.0f, 50.0f});
    spawn(*b, w->box, {300.0f, 0.0f, 0.0f});
    const ui::View v = make_test_view();
    const ui::WorldPickTests live = game::tactical_pick_tests(*b->mode, nullptr, w->spheres);
    const auto pv = std::make_shared<const game::PublishedPickView>(game::capture_pick_view(*b->mode, nullptr, w->types, w->spheres, 0));
    const ui::WorldPickTests published = game::displayed_pick_tests(pv, {});
    tactical::QueryContext qc;
    const tactical::SpatialTree& all = b->mode->trees().all();
    uint32_t hits = 0, gaps = 0;
    for (float x = -400.0f; x <= 400.0f; x += 10.0f)
        for (float z = -350.0f; z <= 250.0f; z += 10.0f) {
            const tactical::Ray ray = ray_y(x + 0.5f, z + 0.5f);
            const auto want = ui::pick_world(all, v, ray, tactical::kSkipDead, qc, &live);
            const auto direct = game::pick_displayed_world(*pv, {}, v, ray);
            const auto tested = ui::pick_world(all, v, ray, tactical::kSkipDead, qc, &published);
            CHECK(want.has_value() == direct.has_value() && want.has_value() == tested.has_value());
            if (want && direct && tested) CHECK(want->id == direct->id && want->id == tested->id && near(want->t, direct->t, 1e-5f));
            hits += want ? 1 : 0;
            gaps += !want && ui::pick(all, ray, tactical::kSkipDead, qc) ? 1 : 0;
        }
    CHECK(hits > 500 && gaps > 500);
    // The published view keeps the mesh after the battle is gone.
    const auto mesh = std::weak_ptr<const mv::AvoidModel>(w->station_model);
    b->mode.reset();
    w->station_model.reset();
    CHECK(!mesh.expired() && game::pick_displayed_world(*pv, {}, v, ray_y(0.0f, 175.0f))->id == near_id);
    CHECK(near_id != far_id);
}

// #2216: an object the caller does not want does not hide the one behind it (the hover wants only objects with an icon).
void test_published_pick_skip() {
    const auto w = make_world();
    const auto b = make_battle(*w);
    const uint32_t near_id = spawn(*b, w->station, {0.0f, -500.0f, 0.0f});
    const uint32_t far_id = spawn(*b, w->station, {0.0f, 500.0f, 0.0f});
    const auto pv = game::capture_pick_view(*b->mode, nullptr, w->types, w->spheres, 0);
    const ui::View v = make_test_view();
    const auto first = game::pick_displayed_world(pv, {}, v, ray_y(0.0f, 175.0f));
    const auto behind = game::pick_displayed_world(pv, {}, v, ray_y(0.0f, 175.0f), [near_id](const auto& o) { return o.id == near_id; });
    CHECK(first && first->id == near_id && behind && behind->id == far_id);
}

// #1021 (the radar blip filter 0x35b4d0 and the GameObjectType ctor 0x367100 [H]): a type without Is_Visible_On_Radar has
// no blip (the FoC "Asteroid Small" props), Is_Visible_On_Enemy_Radar defaults to Yes, and an Is_Asteroid_Field /
// Is_Nebula / Is_Ion_Storm type never has one, even when it is Is_Visible_On_Radar.
const char* kRadarTypes = R"(<?xml version="1.0"?>
<Radar>
 <SpaceProp Name="Radar_Rock"><Is_Impassable_Asteroid>Yes</Is_Impassable_Asteroid></SpaceProp>
 <SpaceUnit Name="Radar_Ship"><Is_Visible_On_Radar>Yes</Is_Visible_On_Radar></SpaceUnit>
 <SpaceUnit Name="Radar_Hidden_From_Enemy"><Is_Visible_On_Radar>Yes</Is_Visible_On_Radar><Is_Visible_On_Enemy_Radar>No</Is_Visible_On_Enemy_Radar></SpaceUnit>
 <SpaceProp Name="Radar_Field"><Is_Visible_On_Radar>Yes</Is_Visible_On_Radar><Is_Asteroid_Field>Yes</Is_Asteroid_Field></SpaceProp>
 <SpaceProp Name="Radar_Nebula"><Is_Visible_On_Radar>Yes</Is_Visible_On_Radar><Is_Nebula>Yes</Is_Nebula></SpaceProp>
 <SpaceProp Name="Radar_Storm"><Is_Visible_On_Radar>Yes</Is_Visible_On_Radar><Is_Ion_Storm>Yes</Is_Ion_Storm></SpaceProp>
 <SpaceUnit Name="Radar_Iconed"><Radar_Icon_Name>i_radar_isd.tga</Radar_Icon_Name><Radar_Icon_Size>0.1 0.08</Radar_Icon_Size></SpaceUnit>
</Radar>
)";

// #2281: a station stands on its map marker, whose editor model is not drawn; the cursor finds the station.
void test_marker_is_never_picked() {
    const auto w = make_world();
    CHECK(w->marker != objects::kNone);
    const auto b = make_battle(*w);
    spawn(*b, w->marker, {0.0f, -100.0f, 0.0f});  // nearer to the camera
    const uint32_t s = spawn(*b, w->station, {0.0f, 0.0f, 0.0f});
    const ui::View v = make_test_view();
    const auto pv = std::make_shared<const game::PublishedPickView>(game::capture_pick_view(*b->mode, nullptr, w->types, w->spheres, 0));
    const auto published = game::pick_displayed_world(*pv, {}, v, ray_y(0.0f, 175.0f), {});
    CHECK(published && published->id == s);
    tactical::QueryContext qc;
    for (const ui::WorldPickTests& tests : {game::tactical_pick_tests(*b->mode, nullptr, w->spheres), game::displayed_pick_tests(pv, {})}) {
        const auto hit = ui::pick_world(b->mode->trees().all(), v, ray_y(0.0f, 175.0f), tactical::kSkipDead, qc, &tests);
        CHECK(hit && hit->id == s);
    }
}

// #2276: a click on a hidden enemy finds nothing, as on the dedicated thread's published view.
void test_live_pick_skips_hidden_enemies() {
    const auto w = make_world();
    const auto b = make_battle(*w);
    const auto s = static_cast<objects::ObjectId>(spawn(*b, w->station, {0.0f, 0.0f, 0.0f}));  // player 1's
    const auto battle = std::make_shared<test::StubBattleView>();
    battle->enemies = {{0, 1}};
    battle->fog_on = true;
    const auto found = [&](int32_t player) {
        const ui::WorldPickTests tests = game::tactical_pick_tests(*b->mode, battle, w->spheres, {}, player);
        tactical::QueryContext qc;
        return ui::pick_world(b->mode->trees().all(), make_test_view(), ray_y(0.0f, 175.0f), tactical::kSkipDead, qc, &tests).has_value();
    };
    CHECK(found(0));
    battle->units[s].fog_hidden = true;
    CHECK(!found(0) && found(1) && found(2));  // its enemy; its owner; a player it is no enemy of
    battle->units[s].fog_hidden = false;
    battle->units[s].stealthed = true;
    CHECK(!found(0) && found(1));
}

void test_radar_blip_types() {
    MemoryProvider files;
    files.add("Data\\XML\\GameObjectFiles.xml", "<GameObjectFiles><File>RadarTypes.xml</File></GameObjectFiles>");
    files.add("Data\\XML\\RadarTypes.xml", kRadarTypes);
    files.add("Data\\XML\\FactionFiles.xml", "<Faction_Files></Faction_Files>");
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    CHECK(raw.load(files) && types.build(raw, &files));
    const std::vector<ui::HudTypeInfo> hud = ui::build_hud_type_table(types);
    const auto info = [&](const char* name) -> const ui::HudTypeInfo* {
        const objects::TypeIndex t = types.resolve_name(name);
        return t < hud.size() ? &hud[t] : nullptr;
    };
    const ui::HudTypeInfo *rock = info("Radar_Rock"), *ship = info("Radar_Ship"), *shy = info("Radar_Hidden_From_Enemy");
    const ui::HudTypeInfo *field = info("Radar_Field"), *nebula = info("Radar_Nebula"), *storm = info("Radar_Storm");
    CHECK(rock && ship && shy && field && nebula && storm);
    if (!rock || !ship || !shy || !field || !nebula || !storm) return;
    CHECK(!rock->visible_on_radar && ship->visible_on_radar && ship->visible_on_enemy_radar && !shy->visible_on_enemy_radar);
    CHECK(!ship->radar_field && field->radar_field && nebula->radar_field && storm->radar_field);
    ui::HudUnit u;
    CHECK(!ui::radar_blip_shown(u, rock, false) && ui::radar_blip_shown(u, ship, false) && ui::radar_blip_shown(u, ship, true));
    CHECK(ui::radar_blip_shown(u, shy, false) && !ui::radar_blip_shown(u, shy, true));
    CHECK(!ui::radar_blip_shown(u, field, false) && !ui::radar_blip_shown(u, nebula, false) && !ui::radar_blip_shown(u, storm, false));
    // the GameObjectType ctor (0x368459 / 0x368b7e): an unset Radar_Icon_Name is i_radar_default_blip.tga, an unset
    // Radar_Icon_Size 0.05 0.05; a set name and size are kept.
    const ui::HudTypeInfo* iconed = info("Radar_Iconed");
    CHECK(iconed);
    if (!iconed) return;
    CHECK(ship->radar_icon == "i_radar_default_blip.tga" && ship->radar_icon_size.x == 0.05f && ship->radar_icon_size.y == 0.05f);
    CHECK(iconed->radar_icon == "i_radar_isd.tga" && iconed->radar_icon_size.x == 0.1f && iconed->radar_icon_size.y == 0.08f);
}

// #1916 (07): immutable PublishedPickView + picking and box-selection against displayed interpolated poses
// (NOT live TacticalBattle positions), visibility/target flags, formation facts, and control-group preservation.
void test_published_pick_view_and_displayed_pose_1916() {
    MemoryProvider files;
    files.add("Data\\XML\\GameObjectFiles.xml", "<GameObjectFiles><File>Pick1916.xml</File></GameObjectFiles>");
    files.add("Data\\XML\\Pick1916.xml", R"(<?xml version="1.0"?>
<Pick1916>
  <SpaceUnit Name="P16_Fighter"><Behavior>SELECTABLE</Behavior><CategoryMask>Fighter</CategoryMask>
    <Mouse_Collide_Override_Sphere_Radius>45.0</Mouse_Collide_Override_Sphere_Radius></SpaceUnit>
  <SpaceUnit Name="P16_Hero"><Behavior>SELECTABLE</Behavior><CategoryMask>SpaceHero</CategoryMask>
    <Custom_Hard_XExtent>25</Custom_Hard_XExtent></SpaceUnit>
  <SpaceUnit Name="P16_Structure"><Behavior>SELECTABLE</Behavior><CategoryMask>Structure</CategoryMask>
    <HardPoints>HP_Laser</HardPoints><Custom_Hard_XExtent>40</Custom_Hard_XExtent></SpaceUnit>
  <SpaceUnit Name="P16_NonSel"><Behavior>SELECTABLE</Behavior><Not_Really_Selectable>Yes</Not_Really_Selectable>
    <Custom_Hard_XExtent>20</Custom_Hard_XExtent></SpaceUnit>
</Pick1916>
)");
    files.add("Data\\XML\\FactionFiles.xml", "<Faction_Files></Faction_Files>");
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    CHECK(raw.load(files) && types.build(raw, &files));
    const objects::TypeIndex t_fighter = types.resolve_name("P16_Fighter");
    const objects::TypeIndex t_hero = types.resolve_name("P16_Hero");
    const objects::TypeIndex t_struct = types.resolve_name("P16_Structure");
    const objects::TypeIndex t_nonsel = types.resolve_name("P16_NonSel");
    CHECK(t_fighter != objects::kNone && t_hero != objects::kNone && t_struct != objects::kNone && t_nonsel != objects::kNone);

    objects::IdCounter ids;
    sim::SpaceMode mode(types, ids, 2u);
    auto spawn_u = [&](objects::TypeIndex t, int32_t owner, Vec3 pos) {
        objects::SpawnParams sp;
        sp.type = t;
        sp.owner = owner;
        sp.position = pos;
        sp.facing = {1.0f, 0.0f, 0.0f};
        return mode.spawn(sp);
    };
    const objects::ObjectHandle h_own = spawn_u(t_fighter, 0, {0.0f, 0.0f, 0.0f});
    const objects::ObjectHandle h_squad2 = spawn_u(t_fighter, 0, {50.0f, 0.0f, 0.0f});
    const objects::ObjectHandle h_hero = spawn_u(t_hero, 0, {-200.0f, 0.0f, 0.0f});
    const objects::ObjectHandle h_enemy_vis = spawn_u(t_struct, 1, {300.0f, 0.0f, 0.0f});
    const objects::ObjectHandle h_enemy_fog = spawn_u(t_fighter, 1, {-400.0f, 0.0f, 0.0f});
    const objects::ObjectHandle h_enemy_stealth = spawn_u(t_fighter, 1, {500.0f, 0.0f, 0.0f});
    const objects::ObjectHandle h_hidden = spawn_u(t_fighter, 1, {600.0f, 0.0f, 0.0f});
    const objects::ObjectHandle h_nonsel = spawn_u(t_nonsel, 0, {0.0f, 0.0f, 100.0f});

    const uint32_t id_own = static_cast<uint32_t>(mode.primary().id(h_own));
    const uint32_t id_sq2 = static_cast<uint32_t>(mode.primary().id(h_squad2));
    const uint32_t id_hero = static_cast<uint32_t>(mode.primary().id(h_hero));
    const uint32_t id_evis = static_cast<uint32_t>(mode.primary().id(h_enemy_vis));
    const uint32_t id_efog = static_cast<uint32_t>(mode.primary().id(h_enemy_fog));
    const uint32_t id_estealth = static_cast<uint32_t>(mode.primary().id(h_enemy_stealth));
    const uint32_t id_hid = static_cast<uint32_t>(mode.primary().id(h_hidden));
    const uint32_t id_nonsel = static_cast<uint32_t>(mode.primary().id(h_nonsel));

    test::StubBattleView battle;
    battle.space = true;
    battle.fog_on = true;
    battle.enemies.push_back({0, 1});
    battle.unit(mode.primary().id(h_enemy_fog)).fog_hidden = true;
    battle.unit(mode.primary().id(h_enemy_stealth)).stealthed = true;
    battle.unit(mode.primary().id(h_own)).stealthed = true;  // #1841: a cloak hides nothing from its owner
    battle.unit(mode.primary().id(h_enemy_vis)).active.insert(tactical::abilities::kStealth);  // cloaked, but just detected
    // Squad container linking id_own and id_sq2.
    battle.unit(mode.primary().id(h_own)).container = 999;
    battle.unit(mode.primary().id(h_squad2)).container = 999;
    // Locked fleet group with h_own + h_hero.
    battle.groups_on = true;
    sim::FleetGroup fg;
    fg.id = 4;
    fg.owner = 0;
    fg.locked = true;
    fg.members = {sim::FleetMember{mode.primary().id(h_own)}, sim::FleetMember{mode.primary().id(h_hero)}};
    battle.groups.push_back(fg);

    std::array<std::vector<uint32_t>, 10> cgroups{};
    cgroups[1] = {id_hero, id_own};

    const std::vector<game::MouseSphere> spheres = game::mouse_spheres(types);
    const game::PublishedPickView pv = game::capture_pick_view(
        mode, &battle, types, spheres, 0, [id_hid](objects::ObjectId id) { return static_cast<uint32_t>(id) == id_hid; },
        /*tick=*/15, /*generation=*/2, /*mode_instance=*/5, &cgroups);

    // Verify captured facts: radii, visibility, ownership, target flags, formation facts, control groups.
    const auto* p_own = pv.find(id_own);
    const auto* p_hero = pv.find(id_hero);
    const auto* p_evis = pv.find(id_evis);
    const auto* p_efog = pv.find(id_efog);
    const auto* p_estealth = pv.find(id_estealth);
    const auto* p_hid = pv.find(id_hid);
    const auto* p_nonsel = pv.find(id_nonsel);
    CHECK(p_own && near(p_own->sphere.radius, 45.0f, 1e-4f) && p_own->selectable && p_own->ally_to_local && !p_own->enemy_to_local);
    CHECK(p_own && p_own->fleet_group_id == 4 && p_own->fleet_group_locked && near(p_own->formation_offset_x, 100.0f, 1e-3f));
    CHECK(p_hero && p_hero->is_hero && p_hero->fleet_group_id == 4 && near(p_hero->formation_offset_x, -100.0f, 1e-3f));
    CHECK(p_evis && p_evis->is_structure && p_evis->has_hardpoints && p_evis->enemy_to_local && !p_evis->fog_hidden);
    CHECK(p_efog && p_efog->fog_hidden && !pv.pickable_target(*p_efog));
    CHECK(p_estealth && p_estealth->stealthed && !pv.pickable_target(*p_estealth));
    CHECK(p_hid && p_hid->script_hidden && !pv.pickable_target(*p_hid));
    CHECK(p_nonsel && p_nonsel->not_really_selectable && !pv.selectable_by_local(*p_nonsel));
    CHECK(pv.control_group(1).size() == 2 && pv.control_group(1)[0] == id_own && pv.control_group(1)[1] == id_hero);

    // #2403: the special weapon cursor and confirmation use the same owner decision for this weapon and target.
    battle.target_allowed = true;
    auto armed = std::make_shared<const game::PublishedPickView>(
        game::capture_pick_view(mode, &battle, types, spheres, 0, {}, 16, 2, 5, &cgroups, id_hero));
    battle.target_allowed = false;
    CHECK(armed->sw_can_target(id_hero, id_evis));
    CHECK(!armed->sw_can_target(id_hero, id_efog) && !armed->sw_can_target(id_own, id_evis));
    CHECK(!game::capture_pick_view(mode, &battle, types, spheres, 0, {}, 17, 2, 5, &cgroups, id_hero)
               .sw_can_target(id_hero, id_evis));
    game::BattleInputQueries reads;
    ui::OrderContext orders;
    game::populate_published_battle_input(armed, {}, {}, true, 0, {}, {}, orders, reads);
    CHECK(reads.target.can_target && reads.target.can_target(mode.primary().id(h_hero), mode.primary().id(h_enemy_vis)));

    // Move live objects in mode far away after capture: displayed picking must use DisplayedPose, NOT live positions!
    mode.primary().set_position(h_own, {9000.0f, 0.0f, 0.0f});
    mode.primary().set_position(h_enemy_vis, {9500.0f, 0.0f, 0.0f});

    // Displayed interpolated poses place id_own at x = +120 and id_evis at x = +360 (interpolated mid-tick).
    const std::vector<game::DisplayedPose> displayed = {
        {id_own, {120.0f, 0.0f, 0.0f}, 0.0f, true},
        {id_sq2, {170.0f, 0.0f, 0.0f}, 0.0f, true},
        {id_hero, {-200.0f, 0.0f, 0.0f}, 0.0f, true},
        {id_evis, {360.0f, 0.0f, 0.0f}, 0.0f, true},
        {id_efog, {-400.0f, 0.0f, 0.0f}, 0.0f, true},
        {id_estealth, {500.0f, 0.0f, 0.0f}, 0.0f, true},
        {id_hid, {600.0f, 0.0f, 0.0f}, 0.0f, true},
        {id_nonsel, {120.0f, 0.0f, 100.0f}, 0.0f, true},
    };
    const ui::View cam = make_test_view();

    // Ray at old capture pos (x = 0) misses id_own; ray at displayed interpolated pose (x = 85, 35 units from 120 within 45 sphere) hits id_own!
    CHECK(!game::pick_displayed_world(pv, displayed, cam, ray_y(0.0f, 0.0f)).has_value());
    const auto hit_own = game::pick_displayed_world(pv, displayed, cam, ray_y(85.0f, 0.0f));
    CHECK(hit_own && hit_own->id == id_own);
    const auto hit_evis = game::pick_displayed_world(pv, displayed, cam, ray_y(360.0f, 0.0f));
    CHECK(hit_evis && hit_evis->id == id_evis);

    // Hidden / fogged / stealthed enemies are NOT picked even when a ray aims straight at their displayed pose.
    CHECK(!game::pick_displayed_world(pv, displayed, cam, ray_y(-400.0f, 0.0f)).has_value());
    CHECK(!game::pick_displayed_world(pv, displayed, cam, ray_y(500.0f, 0.0f)).has_value());
    CHECK(!game::pick_displayed_world(pv, displayed, cam, ray_y(600.0f, 0.0f)).has_value());

    // Box selection uses displayed interpolated pose, expands squad (id_own -> includes id_sq2), skips not_really_selectable & enemy.
    float sx = 0.0f, sy = 0.0f;
    CHECK(ui::project(cam, {120.0f, 0.0f, 0.0f}, sx, sy));
    ui::DragRect rect;
    rect.x0 = static_cast<int32_t>(sx) - 10;
    rect.y0 = static_cast<int32_t>(sy) - 10;
    rect.x1 = static_cast<int32_t>(sx) + 10;
    rect.y1 = static_cast<int32_t>(sy) + 10;
    const std::vector<uint32_t> boxed = game::box_select_displayed(pv, displayed, cam, rect);
    CHECK(boxed.size() == 2 && boxed[0] == id_own && boxed[1] == id_sq2);
}

// #1839: with the simulation on its own thread the hovered ship's hard points come from the published tick. They must be the
// ones the battle itself gives, on every tick, and stay as published until the next one.
void test_published_hardpoint_bars_1839() {
    MemoryProvider files;
    files.add("Data\\XML\\GameObjectFiles.xml", "<GameObjectFiles><File>Bars.xml</File></GameObjectFiles>");
    files.add("Data\\XML\\Bars.xml",
              "<Bars><SpaceUnit Name=\"Bar_Ship\"><Behavior>SELECTABLE</Behavior></SpaceUnit></Bars>");
    files.add("Data\\XML\\FactionFiles.xml", "<Faction_Files></Faction_Files>");
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    CHECK(raw.load(files) && types.build(raw, &files));
    objects::IdCounter ids;
    sim::SpaceMode mode(types, ids, 2u);
    test::StubBattleView battle;
    battle.space = true;
    battle.fog_on = true;
    battle.enemies.push_back({0, 1});
    std::array<objects::ObjectId, 4> ship{};  // own, seen enemy, fogged enemy, stealthed enemy
    for (size_t i = 0; i < ship.size(); ++i) {
        objects::SpawnParams sp;
        sp.type = types.resolve_name("Bar_Ship");
        sp.owner = i == 0 ? 0 : 1;
        sp.position = {static_cast<float>(i) * 100.0f, 0.0f, 0.0f};
        sp.facing = {1.0f, 0.0f, 0.0f};
        ship[i] = mode.primary().id(mode.spawn(sp));
        auto& u = battle.unit(ship[i]);
        u.combat = true;
        u.owner = sp.owner;
        u.position = {sp.position.x, 0.0f, 0.0f};
        u.facing = {1.0f, 0.0f, 0.0f};
        u.hardpoints.resize(3);
        for (auto& hp : u.hardpoints) hp.max = hp.health = 100.0f;
        u.hardpoints[1].disabled = true;
    }
    battle.unit(ship[2]).fog_hidden = true;
    battle.unit(ship[3]).stealthed = true;

    const auto publish = [&](uint64_t tick) { return game::capture_pick_view(mode, &battle, types, {}, 0, {}, tick, 1, 1); };
    game::BattleObservers observers;
    game::TacticalHudState hud;
    ui::TacticalHudFrame frame;  // what the HUD draws
    const auto same = [&](const game::PublishedPickView& pv, objects::ObjectId id, size_t count) {
        const auto s = static_cast<uint32_t>(id);
        std::vector<game::ReticleHardpoint> now;
        game::read_reticle_hardpoints(battle, s, 0, now);
        hud.hover(pv, s, -1, observers, frame);
        const auto& shown = frame.hardpoints;
        return now.size() == count &&
               std::equal(now.begin(), now.end(), shown.begin(), shown.end(), [&](const game::ReticleHardpoint& x, const ui::HudHardPoint& y) {
                   return game::hardpoint_type_name(x.kind) == y.type && x.ship == y.parent && x.health == y.health &&
                          y.enemy == (id != ship[0]) && x.disabled == y.disabled && x.repairing == y.repairing &&
                          y.position.x == battle.unit(id).position.x + x.offset.x;
               });
    };
    game::PublishedPickView pv = publish(1);
    CHECK(same(pv, ship[0], 3) && same(pv, ship[1], 2));
    CHECK(pv.hardpoints_of(static_cast<uint32_t>(ship[2])).empty() && pv.hardpoints_of(static_cast<uint32_t>(ship[3])).empty());
    CHECK(pv.retained_bytes() >= sizeof(pv) + 5 * sizeof(game::ReticleHardpoint));
    for (const float health : {70.0f, 30.0f, 55.0f}) {  // hit, hit again, repaired
        battle.unit(ship[0]).hardpoints[0].health = health;
        battle.unit(ship[1]).hardpoints[2].health = health;
        const float shown = hud.hardpoints().empty() ? -1.0f : hud.hardpoints().back().health;
        hud.hover(pv, static_cast<uint32_t>(ship[1]), -1, observers, frame);
        CHECK(hud.hardpoints().size() == 2 && hud.hardpoints().back().health == shown);  // the old tick is unchanged
        pv = publish(pv.tick + 1);
        CHECK(same(pv, ship[0], 3) && same(pv, ship[1], 2));
        CHECK(near(hud.hardpoints().back().health, health / 100.0f, 1e-5f));
    }
    battle.unit(ship[1]).hardpoints[2].targetable = false;  // destroyed
    pv = publish(9);
    CHECK(same(pv, ship[1], 1));
    hud.hover(pv, 0, -1, observers, frame);
    CHECK(hud.hardpoints().empty() && frame.hardpoints.empty() && hud.hover_ship() == 0);
}

// #1934: Land terrain-height ray picking, infantry team squad expansion, fog/build-pad visibility,
// and published land interaction/targeting facts (zero live TacticalBattle reads on presentation).
void test_land_pick_squad_fog_and_targeting_1934() {
    MemoryProvider files;
    files.add("Data\\XML\\GameObjectFiles.xml", "<GameObjectFiles><File>LandTypes.xml</File></GameObjectFiles>");
    files.add("Data\\XML\\FactionFiles.xml", "<Faction_Files></Faction_Files>");
    files.add("Data\\XML\\LandTypes.xml", R"(<?xml version="1.0"?>
<LandPick>
 <GroundInfantry Name="Land_Trooper">
  <Behavior>SELECTABLE, LOCOMOTOR</Behavior>
  <CategoryMask>Infantry</CategoryMask>
  <Custom_Hard_XExtent>8</Custom_Hard_XExtent><Custom_Hard_YExtent>8</Custom_Hard_YExtent>
  <Mouse_Collide_Override_Sphere_Radius>18.0</Mouse_Collide_Override_Sphere_Radius>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
 </GroundInfantry>
 <GroundStructure Name="Land_Bunker">
  <Behavior>SELECTABLE, GARRISON_STRUCTURE</Behavior>
  <CategoryMask>Structure</CategoryMask>
  <Custom_Hard_XExtent>40</Custom_Hard_XExtent><Custom_Hard_YExtent>40</Custom_Hard_YExtent>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
 </GroundStructure>
 <GroundStructure Name="Land_Shield_Gen">
  <Behavior>SELECTABLE, BASE_SHIELD</Behavior>
  <CategoryMask>Structure</CategoryMask>
  <Base_Shield_Radius>120.0</Base_Shield_Radius>
  <Bombing_Run_Prevention_Radius>180.0</Bombing_Run_Prevention_Radius>
 </GroundStructure>
</LandPick>)");
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    CHECK(raw.load(files));
    CHECK(types.build(raw, &files));
    const objects::TypeIndex t_trooper = types.resolve_name("Land_Trooper");
    const objects::TypeIndex t_bunker = types.resolve_name("Land_Bunker");
    const objects::TypeIndex t_shield = types.resolve_name("Land_Shield_Gen");
    CHECK(t_trooper != objects::kNone && t_bunker != objects::kNone && t_shield != objects::kNone);

    objects::IdCounter ids;
    sim::LandMode mode(types, ids, 2u);
    auto spawn_l = [&](objects::TypeIndex t, int32_t owner, Vec3 pos) {
        objects::SpawnParams sp;
        sp.type = t;
        sp.owner = owner;
        sp.position = pos;
        sp.facing = {1.0f, 0.0f, 0.0f};
        return mode.spawn(sp);
    };
    const auto h_m1 = spawn_l(t_trooper, 0, {100.0f, 50.0f, 42.0f});
    const auto h_m2 = spawn_l(t_trooper, 0, {130.0f, 50.0f, 42.0f});
    const auto h_bunker = spawn_l(t_bunker, 0, {250.0f, 50.0f, 42.0f});
    const auto h_enemy_sh = spawn_l(t_shield, 1, {600.0f, 50.0f, 42.0f});
    const auto h_enemy_fog = spawn_l(t_trooper, 1, {-300.0f, 50.0f, 42.0f});

    const uint32_t id_m1 = static_cast<uint32_t>(mode.primary().id(h_m1));
    const uint32_t id_m2 = static_cast<uint32_t>(mode.primary().id(h_m2));
    const uint32_t id_bunker = static_cast<uint32_t>(mode.primary().id(h_bunker));
    const uint32_t id_esh = static_cast<uint32_t>(mode.primary().id(h_enemy_sh));
    const uint32_t id_efog = static_cast<uint32_t>(mode.primary().id(h_enemy_fog));

    const auto oid = [](uint32_t v) { return static_cast<sim::BattleReadView::ObjectId>(v); };
    test::StubBattleView battle;
    battle.space = false;
    battle.fog_on = true;
    battle.setup_phase = true;
    battle.garrison_allowed = true;
    battle.enemies.push_back({0, 1});
    battle.unit(oid(id_m1)).movable = true;
    battle.unit(oid(id_m1)).movement_mask = mv::kPassClear | mv::kPassInfantryOnly;
    battle.unit(oid(id_m1)).container = 500;
    battle.unit(oid(id_m2)).movable = true;
    battle.unit(oid(id_m2)).container = 500;
    battle.unit(oid(id_efog)).fog_hidden = true;
    battle.player(0).bombing_run_available = true;
    battle.player(0).bomber_type = t_trooper;
    battle.player(0).bombardment_shown = true;
    battle.player(0).bombard_ship_type = t_bunker;
    battle.player(0).drop_yaw = 90.0f;
    battle.player(0).reserves.push_back({901, t_trooper});

    const auto spheres = game::mouse_spheres(types);
    game::PublishedPickView pv = game::capture_pick_view(mode, &battle, types, spheres, 0, {}, 20, 1, 3);
    CHECK(!pv.space && pv.fog_setup_phase);
    CHECK(pv.land_targeting.bombing_run_available && pv.land_targeting.bombing_run_bomber_type == t_trooper);
    CHECK(pv.land_targeting.bombardment_shown && pv.land_targeting.bombardment_ship_type == t_bunker);
    CHECK(near(pv.land_targeting.player_drop_yaw, 90.0f, 1e-3f));
    {  // #1824: a space battle publishes the entry facing for the drop preview
        battle.space = true;
        const auto space = game::capture_pick_view(mode, &battle, types, spheres, 0, {}, 20, 1, 3);
        CHECK(space.space && near(space.land_targeting.player_drop_yaw, 90.0f, 1e-3f) && space.find_reserve(901));
        battle.space = false;
    }
    CHECK(pv.land_targeting.reserves.size() == 1 && pv.land_targeting.reserves[0].galactic_id == 901);
    CHECK(pv.land_targeting.base_shields.size() == 1 && near(pv.land_targeting.base_shields[0].radius, 120.0f, 1e-3f));
    CHECK(pv.land_targeting.bombing_preventions.size() == 1 && near(pv.land_targeting.bombing_preventions[0].radius, 180.0f, 1e-3f));

    const auto* pm1 = pv.find(id_m1);
    const auto* pbunk = pv.find(id_bunker);
    const auto* pefog = pv.find(id_efog);
    CHECK(pm1 && pm1->has_movement && pm1->can_be_garrisoned && !pm1->sellable);
    CHECK(pbunk && pbunk->is_structure && pbunk->garrison_holder && !pbunk->sellable);
    CHECK(pv.can_garrison(id_m1, id_bunker) && pv.can_garrison(id_m2, id_bunker) && !pv.can_garrison(id_bunker, id_bunker));
    CHECK(pefog && !pv.pickable_target(*pefog));

    // Infantry team squad expansion.
    std::vector<uint32_t> sq;
    pv.squad_members(id_m1, sq);
    CHECK(sq.size() == 2 && sq[0] == id_m1 && sq[1] == id_m2);

    // Strike target checks from published base shield & bombing prevention circles + fog visibility.
    const auto vis_ok = [](float x, float) { return x > -100.0f; };
    CHECK(!pv.bombardment_target_valid({-200.0f, 50.0f, 42.0f}, vis_ok));  // fogged
    CHECK(!pv.bombardment_target_valid({620.0f, 50.0f, 42.0f}, vis_ok));   // inside base shield (dist 20 < 120)
    CHECK(pv.bombardment_target_valid({450.0f, 50.0f, 42.0f}, vis_ok));    // outside shield (dist 150 >= 120)
    CHECK(!pv.bombing_run_target_valid({450.0f, 50.0f, 42.0f}, vis_ok));   // inside bombing prevention (dist 150 <= 180)
    CHECK(pv.bombing_run_target_valid({350.0f, 50.0f, 42.0f}, vis_ok));    // outside both (dist 250 > 180)

    // Terrain-height ray picking at elevated displayed pose (z = 42.0f).
    ui::CameraParams cp;
    cp.eye = {100.0f, -200.0f, 300.0f};
    cp.target = {100.0f, 50.0f, 42.0f};
    cp.zfar = 4000.0f;
    const ui::View cam = ui::make_view(cp, 800, 600);
    const std::vector<game::DisplayedPose> poses = {
        {id_m1, {100.0f, 50.0f, 42.0f}, 0.0f, true},
        {id_m2, {130.0f, 50.0f, 42.0f}, 0.0f, true},
        {id_bunker, {250.0f, 50.0f, 42.0f}, 0.0f, true},
        {id_esh, {600.0f, 50.0f, 42.0f}, 0.0f, true},
        {id_efog, {-300.0f, 50.0f, 42.0f}, 0.0f, true},
    };
    const tactical::Ray down_ray{{100.0f, 50.0f, 200.0f}, {0.0f, 0.0f, -400.0f}, 1.0f};
    const auto hit = game::pick_displayed_world(pv, poses, cam, down_ray);
    CHECK(hit && hit->id == id_m1);

    // Box select over trooper 1 expands to full infantry squad {id_m1, id_m2}.
    float sx = 0.0f, sy = 0.0f;
    CHECK(ui::project(cam, {100.0f, 50.0f, 42.0f}, sx, sy));
    const ui::DragRect rect{static_cast<int32_t>(sx) - 10, static_cast<int32_t>(sy) - 10,
                            static_cast<int32_t>(sx) + 10, static_cast<int32_t>(sy) + 10};
    const auto boxed = game::box_select_displayed(pv, poses, cam, rect);
    CHECK(boxed.size() == 2 && boxed[0] == id_m1 && boxed[1] == id_m2);

    // Setup drop clearance & published land drop validity.
    pv.objects[0].drop_half_x = 10.0f;
    pv.objects[0].drop_half_y = 10.0f;
    pv.land_targeting.drop_blockers.push_back({id_bunker, sim::DropBox{250.0f, 50.0f, 40.0f, 40.0f, 0.0f}});
    CHECK(!pv.setup_drop_clear(id_m1, 250.0f, 50.0f));  // overlaps bunker
    CHECK(pv.setup_drop_clear(id_m1, 50.0f, 50.0f));    // clear
    CHECK(pv.retained_bytes() > 0);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_game_world_pick_tests") {
    test_mesh_hit_and_box_miss();
    test_sphere_override();
    test_nearest_hit_order();
    test_published_pick_matches_live();
    test_published_pick_skip();
    test_marker_is_never_picked();
    test_live_pick_skips_hidden_enemies();
    test_radar_blip_types();
    test_published_pick_view_and_displayed_pose_1916();  // #1916 (07)
    test_published_hardpoint_bars_1839();
    test_land_pick_squad_fog_and_targeting_1934();       // #1934
    std::printf(g_fail == 0 ? "game world pick tests passed\n" : "%d game world pick check(s) FAILED\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
