// engine/lua presentation family (L1 stage 2): camera / cinematic / fade / letterbox / fog / audio /
// UI bindings write a deterministic PresentationLog + PresentationState; blocking calls
// (Play_Bink_Movie, Play_Lightning_Effect) finish on fixed sim frames; presentation calls never
// change a sim CRC.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "alamo/core/bytes.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/lua/ai_bridge.hpp"  // reset_script_threads
#include "alamo/lua/bindings.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "alamo/lua/presentation.hpp"
#include "alamo/lua/script_gaps.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "vm_internal.hpp"  // the per-family binding tables (duplicate check)

#include <lua.h>

using namespace alamo;
using namespace alamo::lua;
namespace fs = std::filesystem;

using ::alamo::test::g_fail;

namespace {

// q6 t11 (legacy docs/re/LUA_API.md "Binding error model across all bindings"): a binding error does not unwind; it logs
// "SCRIPT ERROR: ..." and sets the script's stop flag. run() reports those lines as its result (a Lua error as before)
// and clears the flag, so the next snippet runs on a live script.
static std::string run(LuaVm& vm, const std::string& code) {
    std::string err;
    const size_t m0 = vm.messages().size();
    if (!vm.run(code, "test", &err)) return err.empty() ? "error" : err;
    if (!vm.exit_requested()) return {};
    std::string out;
    for (size_t i = m0; i < vm.messages().size(); ++i)
        if (vm.messages()[i].rfind("SCRIPT ERROR: ", 0) == 0) out += vm.messages()[i] + "\n";
    reset_script_threads(vm);
    return out.empty() ? std::string("stop") : out;
}

static double gnum(LuaVm& vm, const char* name) {
    lua_State* L = vm.state();
    lua_pushstring(L, name);
    lua_rawget(L, LUA_GLOBALSINDEX);
    const double d = lua_tonumber(L, -1);
    lua_pop(L, 1);
    return d;
}

static bool contains(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }
// an invalid camera position is a warning (logged "SCRIPT WARNING: ...", the binding returns, no stop).
static bool warned(LuaVm& vm, const std::string& code, const char* part) {
    return run(vm, code).empty() && !vm.exit_requested() && !vm.messages().empty() &&
           vm.messages().back().rfind("SCRIPT WARNING: ", 0) == 0 && contains(vm.messages().back(), part);
}

// PGBase.lua-shaped helpers (same structure as the shipped Sleep / BlockOnCommand / PumpEvents).
static const char* kHelpers =
    "-- the frame: GetCurrentTime.Frame() is game seconds (#242), x 30 rounded\n"
    "function FrameNo() return tonumber(string.format('%d', GetCurrentTime.Frame() * 30 + 0.5)) end\n"
    "function Pump() coroutine.yield(true) local ev = GetEvent() while ev do ev() ev = GetEvent() end end\n"
    "function Sleep(t) ThreadValue.Set('St', GetCurrentTime()) while GetCurrentTime() - ThreadValue('St') < t do Pump() end end\n"
    "function BlockOnCommand(block) Pump() if not block then return nil end\n"
    "  repeat Pump() until block.IsFinished() == true\n"
    "  Pump() return block.Result() end\n";

// First frame on which a Sleep(t) begun on frame `start` returns (time = frame / 30.0, as step()).
static uint32_t sleep_end_frame(uint32_t start, double t) {
    uint32_t f = start;
    while (f / 30.0 - start / 30.0 < t) ++f;
    return f;
}

static void step(LuaVm& vm, uint32_t frame) {
    vm.set_frame(frame);
    vm.set_time(frame / 30.0);
    vm.service_threads();
}

// A tiny object world (one marker type) shared by the tests.
struct World {
    fs::path root;
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    objects::IdCounter ids;
    std::unique_ptr<objects::ObjectStore> store;
    GameRandom rng{1234u, 99u};

    World() {
        root = fs::temp_directory_path() / "alamo_lua_presentation_test";
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root / "Data/XML");
        std::ofstream(root / "Data/XML/GameObjectFiles.xml", std::ios::binary) << "<L><File>S.xml</File></L>";
        std::ofstream(root / "Data/XML/S.xml", std::ios::binary)
            << "<R><Prop Name=\"Cam_Marker\"></Prop><GroundInfantry Name=\"Trooper\">"
               "<Tactical_Health>40</Tactical_Health></GroundInfantry></R>";
        DirectoryProvider dp(root.string());
        CHECK(raw.load(dp));
        CHECK(types.build(raw));
        store = std::make_unique<objects::ObjectStore>(objects::ModeKind::Land, objects::StoreKind::Primary, types, &ids);
        objects::SpawnParams sp;
        sp.type = raw.find("Cam_Marker");
        sp.position = {10.0f, 20.0f, 0.0f};
        store->create(sp);  // id 1
        sp.type = raw.find("Trooper");
        sp.owner = 1;
        sp.position = {-5.0f, 3.0f, 0.0f};
        store->create(sp);  // id 2
    }
    ~World() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    LuaHost host() {
        LuaHost h;
        h.store = store.get();
        h.types = &types;
        h.rng = &rng;
        return h;
    }
};

static const char* kFind =
    "local all = Find_All_Objects_Of_Type('Cam_Marker') marker = all[1]\n"
    "trooper = Find_All_Objects_Of_Type('Trooper')[1]\n";

// ------------------------------------------------------------------------------------------

static void test_registry() {
    // Every presentation binding is implemented and no implemented name is duplicated across families.
    for (const char* n : {"Transition_Cinematic_Camera_Key", "Set_Cinematic_Camera_Key", "Set_Cinematic_Target_Key",
                          "Start_Cinematic_Camera", "End_Cinematic_Camera", "Fade_Screen_In", "Fade_Screen_Out",
                          "Letter_Box_In", "Letter_Box_Out", "Lock_Controls", "Point_Camera_At",
                          "Transition_To_Tactical_Camera", "Cancel_Fast_Forward", "Allow_Localized_SFX",
                          "Play_Bink_Movie", "Play_Lightning_Effect", "Enable_Fog", "Enable_Distance_Fog",
                          "GUI_Component_Visibility", "Activate_Retry_Dialog", "Camera_To_Follow"}) {
        bool found = false;
        for (const BindingInfo& b : binding_table())
            if (b.kind == BindingKind::Global && std::string(b.name) == n) found = binding_implemented(b);
        if (!found) std::printf("not implemented: %s\n", n);
        CHECK(found);
    }
    // No presentation entry is also implemented by another family (the first one would win silently).
    for (const detail::ImplEntry& p : detail::impl_presentation())
        for (const auto family : {detail::impl_core(), detail::impl_objects(), detail::impl_players(), detail::impl_story()})
            for (const detail::ImplEntry& o : family)
                if (o.kind == p.kind && std::string(o.cls) == p.cls && std::string(o.name) == p.name) {
                    std::printf("duplicate binding: %s.%s\n", p.cls, p.name);
                    CHECK(false);
                }
    LuaHost h;
    LuaVm vm(h);
    CHECK(vm.resolve_method("GameObjectWrapper", "Play_SFX_Event") == 1);
    CHECK(vm.resolve_method("LuaSFXCommandsClassClass", "Allow_Ambient_VO") == 1);
    for (int i = 0; i < static_cast<int>(PresentationOp::Count); ++i)
        CHECK(op_name(static_cast<PresentationOp>(i)) != "?");
    CHECK(seconds_to_frames(0.0) == 0 && seconds_to_frames(-1.0) == 0 && seconds_to_frames(0.5) == 15 &&
          seconds_to_frames(1.0) == 30 && seconds_to_frames(0.01) == 1 && seconds_to_frames(12.0) == 360);
}

// Stage 3 object effects: recorded with the receiver, state for sub-objects / emitters / end cinematic.
static void test_object_effects() {
    World w;
    LuaHost h = w.host();
    LuaVm vm(h);
    PresentationLog log;
    attach_presentation(vm, &log);
    vm.set_frame(7);
    CHECK(run(vm, std::string(kFind) +
                      "Hide_Sub_Object(trooper, 1, 'lightsaber') Hide_Sub_Object(trooper, 0, 'gun') "
                      "trooper.Attach_Particle_Effect('Rescue_Effect') trooper.Attach_Particle_Effect(Find_Object_Type('Trooper'), 'Bone_A') "
                      "trooper.Cinematic_Hyperspace_In(20) trooper.In_End_Cinematic(true) Resume_Hyperspace_In() "
                      "trooper.Show_Emitter('Engine', false) trooper.Play_Cinematic_Engine_Flyby()") == "");
    const auto& ev = log.events();
    CHECK(ev.size() == 9 && ev[0].op == PresentationOp::HideSubObject && ev[0].frame == 7);
    CHECK(ev[2].op == PresentationOp::ObjectAttachParticleEffect && ev[2].args.size() == 2 && ev[2].args[0].id == 2 &&
          ev[2].args[1].text == "Rescue_Effect");
    CHECK(ev[3].args.size() == 3 && ev[3].args[1].kind == PresentationArg::Kind::Type && ev[3].args[2].text == "Bone_A");
    // OI lua: the resolved requests a render host consumes (object id, type index / name, bone), drained with the events.
    // storyb t17 (legacy docs/re/STORYB_T17_SPAWNS_AND_DEATH.md §2): a known type without PARTICLE becomes an object of that type at the
    // receiver, its owner's, returned; an unknown (or a PARTICLE) type stays a render request.
    const auto& pe = log.particle_effects();
    CHECK(pe.size() == 1 && pe[0].frame == 7 && pe[0].seq == ev[2].seq && pe[0].object == 2 && pe[0].type == -1 &&
          pe[0].type_name == "Rescue_Effect" && pe[0].bone.empty());
    const auto trooper_t = static_cast<objects::TypeIndex>(ev[3].args[1].id);
    auto count_t = [&] {
        size_t n = 0;
        for (const objects::ObjectHandle o : w.store->all_objects()) n += w.store->alive(o) && w.store->type(o) == trooper_t ? 1u : 0u;
        return n;
    };
    const size_t before = count_t();
    CHECK(run(vm, "fx = trooper.Attach_Particle_Effect('TROOPER') assert(fx)") == "" &&
          log.particle_effects().size() == 1 && count_t() == before + 1);
    CHECK(ev[4].op == PresentationOp::ObjectCinematicHyperspaceIn && ev[4].args[1].number == 20.0);
    CHECK(ev[6].op == PresentationOp::ResumeHyperspaceIn && ev[8].op == PresentationOp::ObjectPlayCinematicEngineFlyby);
    const PresentationState& s = log.state();
    CHECK(s.hidden_sub_objects.at("2|LIGHTSABER") && !s.hidden_sub_objects.at("2|GUN") && s.in_end_cinematic.at(2) &&
          !s.emitters.at("2|ENGINE"));
    CHECK(contains(run(vm, "Hide_Sub_Object(trooper, 1)"), "LuaHideSubObject -- Expected gameobject pointer parameter 1"));
    CHECK(contains(run(vm, "Hide_Sub_Object(5, 1, 'x')"), "LuaHideSubObject -- Invalid parameter 1, expected a game object"));
    CHECK(contains(run(vm, "Hide_Sub_Object(trooper, 'a', 'x')"), "LuaHideSubObject -- Invalid parameter 2, expected a float"));
    CHECK(contains(run(vm, "trooper.Attach_Particle_Effect()"), "Attach_Particle_Effect -- Invalid number of parameters. Expected 1 or 2, got 0."));
    CHECK(contains(run(vm, "trooper.Attach_Particle_Effect(5)"), "Invalid type for parameter 1. Expected type or type name."));
    CHECK(contains(run(vm, "trooper.Cinematic_Hyperspace_In('x')"), "Cinematic_Hyperspace_In -- invalid type for parameter 1. Expected number."));
    CHECK(contains(run(vm, "trooper.In_End_Cinematic()"), "GameObjectWrapper::Lua_Is_In_End_Cinematic -- Missing required boolean parameter."));
    CHECK(contains(run(vm, "trooper.Show_Emitter('x')"), "Show_Emitter -- invalid number of parameters. Expected 2, got 1."));
}

// Set_New_Environment(int) - legacy docs/re/LUA_API.md contract strings; recorded, then the tactical host's
// ScriptEnvironmentHooks::set_new_environment with the truncated int (the mode clamps).
static void test_set_new_environment() {
    World w;
    LuaHost h = w.host();
    LuaVm vm(h);
    PresentationLog log;
    attach_presentation(vm, &log);
    CHECK(contains(run(vm, "Set_New_Environment()"), "LuaSetNewEnvironment -- Expected int parameter 1"));
    CHECK(contains(run(vm, "Set_New_Environment('x')"), "LuaSetNewEnvironment -- invalid type for parameter 1. Expected int."));
    CHECK(log.events().empty());
    CHECK(run(vm, "Set_New_Environment(1)") == "");  // no host: recorded only
    CHECK(log.events().size() == 1 && log.events()[0].op == PresentationOp::SetNewEnvironment &&
          log.events()[0].args.size() == 1 && log.events()[0].args[0].number == 1.0);
    ObjectBridge bridge;
    ScriptHooks hooks;
    std::vector<int32_t> got;
    hooks.set_new_environment = [&got](int32_t i) { got.push_back(i); };
    bridge.script_hooks = &hooks;
    attach_object_bridge(vm, &bridge);
    CHECK(run(vm, "Set_New_Environment(2) Set_New_Environment(3.9) Set_New_Environment(-1)") == "");
    CHECK(got == std::vector<int32_t>({2, 3, -1}) && log.events().size() == 4);
    CHECK(contains(run(vm, "Set_New_Environment(true)"), "Expected int.") && got.size() == 3);  // refused: no hook call
    // Set_Cinematic_Environment reaches the sim hook with its bool
    std::vector<bool> cin;
    hooks.set_cinematic_environment = [&cin](bool on) { cin.push_back(on); };
    CHECK(run(vm, "Set_Cinematic_Environment(true) Set_Cinematic_Environment(false)") == "");
    CHECK(cin == std::vector<bool>({true, false}));
    attach_object_bridge(vm, nullptr);
}

// mcx6 t05 (MCX6_T05_CINEMATIC_BINDINGS §3, 0x5433f0): Promote_To_Space_Cinematic_Layer moves the object to its own position
// raised by 20000 - through the tactical teleport hook when one is installed, else the store position; recorded either way.
static void test_promote_to_space_cinematic_layer() {
    World w;
    LuaHost h = w.host();
    LuaVm vm(h);
    PresentationLog log;
    attach_presentation(vm, &log);
    CHECK(run(vm, std::string(kFind) + "Promote_To_Space_Cinematic_Layer(marker)") == "");
    const objects::ObjectHandle marker = w.store->find(1);
    CHECK(w.store->position(marker).x == 10.0f && w.store->position(marker).y == 20.0f && w.store->position(marker).z == 20000.0f);
    CHECK(log.events().size() == 1 && log.events()[0].op == PresentationOp::PromoteToSpaceCinematicLayer);
    ObjectBridge bridge;
    ScriptHooks hooks;
    std::vector<Vec3> moved;
    hooks.teleport = [&moved](objects::ObjectHandle, Vec3 p, Vec3) { moved.push_back(p); };
    bridge.script_hooks = &hooks;
    attach_object_bridge(vm, &bridge);
    CHECK(run(vm, "Promote_To_Space_Cinematic_Layer(trooper)") == "");
    CHECK(moved.size() == 1 && moved[0].x == -5.0f && moved[0].y == 3.0f && moved[0].z == 20000.0f);
    CHECK(contains(run(vm, "Promote_To_Space_Cinematic_Layer(5)"), "LuaPromoteToSpaceCinematicLayer -- Invalid parameter 1, expected a game object"));
    CHECK(moved.size() == 1 && log.events().size() == 2);
    attach_object_bridge(vm, nullptr);
    // Outside a tactical mode: retail's mode gate (a script error before the argument checks), nothing recorded or moved.
    objects::ObjectStore galactic(objects::ModeKind::Galactic, objects::StoreKind::Primary, w.types, &w.ids);
    LuaHost gh = w.host();
    gh.store = &galactic;
    LuaVm gvm(gh);
    PresentationLog glog;
    attach_presentation(gvm, &glog);
    CHECK(contains(run(gvm, "Promote_To_Space_Cinematic_Layer(5)"), "Command only valid in a tactical game."));
    CHECK(glog.events().empty());
}

// mcx6 (MCX6_T05_CINEMATIC_BINDINGS §2, 0x541e20 -> 0x38ed10): Do_End_Cinematic_Cleanup in a tactical mode (a bridge with
// ScriptHooks) suspends every LOCOMOTOR object not owned by the neutral player (here unknown: -1, no player world)
// and not marked In_End_Cinematic(true), and moves it to (1, 1, 0) through the teleport hook (else the store position).
// Without a tactical bridge it is only recorded.
static void test_end_cinematic_cleanup() {
    const fs::path root = fs::temp_directory_path() / "alamo_lua_presentation_cleanup";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "Data/XML");
    std::ofstream(root / "Data/XML/GameObjectFiles.xml", std::ios::binary) << "<L><File>C.xml</File></L>";
    std::ofstream(root / "Data/XML/C.xml", std::ios::binary)
        << "<R><Prop Name=\"Rock\"></Prop><GroundInfantry Name=\"Walker\"><Tactical_Health>40</Tactical_Health>"
           "<LandBehavior>WALK_LOCOMOTOR</LandBehavior></GroundInfantry></R>";
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    {
        DirectoryProvider dp(root.string());
        CHECK(raw.load(dp));
        CHECK(types.build(raw));
    }
    objects::IdCounter ids;
    objects::ObjectStore store(objects::ModeKind::Land, objects::StoreKind::Primary, types, &ids);
    GameRandom rng{1234u, 99u};
    const auto make = [&](const char* type, int32_t owner, float x) {
        objects::SpawnParams sp;
        sp.type = raw.find(type);
        sp.owner = owner;
        sp.position = {x, 50.0f, 0.0f};
        return store.create(sp);
    };
    const objects::ObjectHandle mine = make("Walker", 0, 100.0f);      // cleaned up
    const objects::ObjectHandle actor = make("Walker", 1, 200.0f);     // In_End_Cinematic(true): kept
    const objects::ObjectHandle neutral = make("Walker", -1, 300.0f);  // the neutral player's: kept
    const objects::ObjectHandle rock = make("Rock", 0, 400.0f);        // no locomotor: kept
    const objects::ObjectHandle unmarked = make("Walker", 1, 500.0f);  // In_End_Cinematic(false): cleaned up
    CHECK(store.has_behavior(mine, objects::beh::Locomotor) && !store.has_behavior(rock, objects::beh::Locomotor));
    LuaHost h;
    h.store = &store;
    h.types = &types;
    h.rng = &rng;
    LuaVm vm(h);
    PresentationLog log;
    attach_presentation(vm, &log);
    // In_End_Cinematic(b) writes PresentationState::in_end_cinematic (test_object_effects); set here directly.
    log.mutable_state().in_end_cinematic[store.id(actor)] = true;
    log.mutable_state().in_end_cinematic[store.id(unmarked)] = false;
    CHECK(run(vm, "Do_End_Cinematic_Cleanup()") == "");  // no bridge: recorded only
    CHECK(log.events().back().op == PresentationOp::DoEndCinematicCleanup && store.position(mine).x == 100.0f);
    ObjectBridge bridge;
    attach_object_bridge(vm, &bridge);
    CHECK(run(vm, "Do_End_Cinematic_Cleanup()") == "" && store.position(mine).x == 100.0f && !bridge.find_state(store.id(mine)));
    ScriptHooks hooks;
    std::vector<std::pair<objects::ObjectId, Vec3>> moved;
    hooks.teleport = [&](objects::ObjectHandle o, Vec3 p, Vec3) { moved.emplace_back(store.id(o), p); };
    bridge.script_hooks = &hooks;
    CHECK(run(vm, "Do_End_Cinematic_Cleanup()") == "");
    CHECK(moved.size() == 2 && moved[0].first == store.id(mine) && moved[1].first == store.id(unmarked));
    CHECK(moved.size() == 2 && moved[0].second.x == 1.0f && moved[0].second.y == 1.0f && moved[0].second.z == 0.0f);
    const auto suspended = [&bridge, &store](objects::ObjectHandle o) {
        const ScriptObjectState* s = bridge.find_state(store.id(o));
        return s && s->end_cinematic_suspended;
    };
    CHECK(suspended(mine) && suspended(unmarked) && !suspended(actor) && !suspended(neutral) && !suspended(rock));
    // No teleport hook: the store position. The bridge state is saved (version 4) and hashed once set.
    hooks.teleport = nullptr;
    CHECK(run(vm, "Do_End_Cinematic_Cleanup()") == "");
    CHECK(store.position(mine).x == 1.0f && store.position(mine).y == 1.0f && store.position(unmarked).x == 1.0f &&
          store.position(actor).x == 200.0f && store.position(neutral).x == 300.0f && store.position(rock).x == 400.0f);
    ByteWriter w;
    bridge.write(w);
    ObjectBridge back;
    ByteReader r(w.bytes());
    CHECK(back.read(r) && r.done());
    const ScriptObjectState* bs = back.find_state(store.id(unmarked));
    CHECK(bs && bs->end_cinematic_suspended && !(back.find_state(store.id(actor)) && back.find_state(store.id(actor))->end_cinematic_suspended));
    StateHasher ha, hb;
    bridge.hash(ha);
    back.hash(hb);
    CHECK(ha.digest() == hb.digest());
    attach_object_bridge(vm, nullptr);
    fs::remove_all(root, ec);
}

static void test_argument_contracts() {
    World w;
    LuaHost h = w.host();
    LuaVm vm(h);
    CHECK(run(vm, kFind) == "");
    CHECK(contains(run(vm, "Fade_Screen_In()"), "LuaFadeScreenIn -- Expected float parameter 1"));
    CHECK(contains(run(vm, "Fade_Screen_Out('x')"), "LuaFadeScreenOut -- Invalid parameter 1, expected a float"));
    CHECK(contains(run(vm, "Letter_Box_In({})"), "LuaLetterBoxIn -- Invalid parameter 1, expected a float"));
    CHECK(contains(run(vm, "Lock_Controls()"), "LuaLockControls -- Expected float parameter 1"));
    CHECK(contains(run(vm, "Set_Cinematic_Camera_Key(marker, 1, 2)"), "LuaSetCinematicCameraKey -- Expected 8 parameters"));
    CHECK(warned(vm, "Set_Cinematic_Camera_Key(5, 300, 5, 100, 1, 0, 0, 0)",
                 "LuaSetCinematicCameraKey -- Invalid parameter 1, expected a position."));
    CHECK(contains(run(vm, "Transition_Cinematic_Target_Key(marker, 'x', 0, 0, 0, 0, 0, 0, 0)"),
                   "LuaTransitionCinematicTargetKey -- Invalid parameter 2, expected a float"));
    CHECK(contains(run(vm, "Transition_Cinematic_Camera_Key(marker, 2, 500, 10, 97, 1, marker, 0)"),
                   "LuaTransitionCinematicCameraKey -- Expected 9 parameters"));
    CHECK(warned(vm, "Point_Camera_At(nil)", "LuaPointCamera -- Expected position parameter 1"));
    CHECK(contains(run(vm, "Start_Cinematic_Camera(3)"), "LuaStartCinematicCamera -- invalid type for parameter 1. Expected bool."));
    CHECK(contains(run(vm, "Enable_Fog(1)"), "LuaEnableFog -- invalid type for parameter 1. Expected bool."));
    CHECK(contains(run(vm, "Enable_Distance_Fog()"), "Enable_Distance_Fog -- invalid number of parameters. Expected 1, got 0."));
    CHECK(contains(run(vm, "Allow_Localized_SFX()"), "LuaAllowLocalizedSFX -- Expected bool parameter 1"));
    CHECK(contains(run(vm, "Play_Music()"), "Play_Music -- invalid number of parameters. Expected 1, got 0."));
    CHECK(contains(run(vm, "Cinematic_Zoom(1)"), "LuaCinematicZoom -- Expected float param 1 time, float param 2 delta"));
    CHECK(contains(run(vm, "GUI_Component_Visibility('b_sell', 1)"),
                   "GUI_Component_Visibility -- invalid type for parameter 2. Expected bool."));
    CHECK(contains(run(vm, "Play_Bink_Movie(3)"), "LuaPlayBinkMovie -- Expected type string for parameter 1"));
    CHECK(contains(run(vm, "Play_Lightning_Effect('Zap', marker)"),
                   "Play_Lightning_Effect -- invalid number of parameters. Expected 3, got 2."));
    CHECK(contains(run(vm, "trooper.Play_SFX_Event(1)"), "GameObjectWrapper::Play_SFX_Event -- invalid type for parameter 1. Expected string."));
    // Failed calls record nothing.
    CHECK(presentation(vm).events().empty());
    // #1665: more arguments than the count are accepted, as retail's count < 8 / count < 9 tests do.
    CHECK(run(vm, "Set_Cinematic_Camera_Key(marker, 300, 5, 100, 1, 0, 0, 0, 0)") == "");
    CHECK(run(vm, "Transition_Cinematic_Camera_Key(marker, 2, 500, 10, 97, 1, marker, 0, 0, 0)") == "");
    CHECK(presentation(vm).events().size() == 2);
}

// The canonical cinematic sequence of the shipped story scripts, driven frame by frame.
static const char* kCinematic =
    "function Intro()\n"
    "  Lock_Controls(1) Suspend = nil\n"
    "  Start_Cinematic_Camera()\n"
    "  Letter_Box_In(1)\n"
    "  Fade_Screen_Out(.5)\n"
    "  Set_Cinematic_Camera_Key(marker, 300, 5, 100, 1, 0, 0, 0)\n"
    "  Set_Cinematic_Target_Key(trooper, 0, 0, 0, 0, trooper, 0, 0)\n"
    "  Transition_Cinematic_Camera_Key(marker, 2, 500, 10, 97, 1, marker, 0, 0)\n"
    "  Enable_Fog(false) Allow_Localized_SFX(false) Cancel_Fast_Forward()\n"
    "  SFXManager.Allow_Ambient_VO(false) trooper.Play_SFX_Event('Unit_Select', 2)\n"
    "  Play_Music('Cinematic_Empire_Intro_Music_Event_2') Game_Message('TEXT_X')\n"
    "  Sleep(2)\n"
    "  marks = FrameNo()\n"
    "  Transition_To_Tactical_Camera(1) Letter_Box_Out(.5) Fade_Screen_In(.5)\n"
    "  Sleep(1)\n"
    "  End_Cinematic_Camera() Lock_Controls(0) Resume_Mode_Based_Music()\n"
    "  marke = FrameNo()\n"
    "end\n";

struct CinematicRun {
    std::vector<PresentationEvent> events;
    uint64_t digest = 0;
    double sleep_end = 0, end = 0;
};

static CinematicRun run_cinematic(bool check_state) {
    World w;
    LuaHost h = w.host();
    LuaVm vm(h);
    PresentationLog log;
    attach_presentation(vm, &log);
    log.set_fast_forward(true);
    CHECK(run(vm, std::string(kHelpers) + kFind + kCinematic + "Create_Thread('Intro')") == "");
    const uint32_t blend_mid = sleep_end_frame(10, 2.0) + 15;
    for (uint32_t f = 10; f <= 200; ++f) {
        step(vm, f);
        if (!check_state) continue;
        const PresentationState& s = log.state();
        if (f == blend_mid)  // half way through Transition_To_Tactical_Camera(1); still cinematic
            CHECK(s.tactical_blend.at(f) == 0.5 && s.camera == CameraMode::Cinematic && s.controls_locked);
        if (f == 10) {
            // All the first-frame calls happened at frame 10.
            CHECK(s.camera == CameraMode::Cinematic && s.cinematic_rate_lock() && s.controls_locked);
            CHECK(!s.fog_enabled && !s.localized_sfx && !s.fast_forward && !s.ambient_vo);
            CHECK(log.letterbox_level(10) == 0.0 && log.letterbox_level(25) == 0.5 && log.letterbox_level(40) == 1.0);
            CHECK(log.fade_level(10) == 0.0 && log.fade_level(25) == 1.0);
            CHECK(s.camera_key.set && s.camera_key.start == 10 && s.camera_key.end == 70);
            CHECK(s.camera_key.args.size() == 8 && s.camera_key.args[0].kind == PresentationArg::Kind::Object &&
                  s.camera_key.args[0].id == 1 && s.camera_key.args[1].number == 500.0 &&
                  s.camera_key.args[5].kind == PresentationArg::Kind::Object);
            CHECK(s.target_key.set && s.target_key.start == s.target_key.end && s.target_key.args[0].id == 2);
            CHECK(s.music == "Cinematic_Empire_Intro_Music_Event_2" && !s.mode_based_music);
        }
    }
    CinematicRun r;
    r.sleep_end = gnum(vm, "marks");
    r.end = gnum(vm, "marke");
    if (check_state) {
        const PresentationState& s = log.state();
        const uint32_t ms = sleep_end_frame(10, 2.0), me = sleep_end_frame(ms, 1.0);
        CHECK(r.sleep_end == ms && r.end == me && ms >= 70 && ms <= 71);
        // Out/in ramps started at the end of Sleep(2) from the full level.
        CHECK(log.letterbox_level(ms) == 1.0 && log.letterbox_level(ms + 15) == 0.0);
        CHECK(log.fade_level(ms) == 1.0 && log.fade_level(ms + 15) == 0.0);
        CHECK(s.tactical_blend.start == me && s.tactical_blend.end == me);  // reset by End_Cinematic_Camera
        CHECK(s.camera == CameraMode::Tactical && !s.cinematic_rate_lock() && !s.controls_locked);
        CHECK(s.mode_based_music && s.music.empty());
        // Event log: every call, in call order, stamped with its sim frame.
        const auto& ev = log.events();
        CHECK(ev.size() == 20);
        for (size_t i = 0; i < ev.size(); ++i) CHECK(ev[i].seq == i);
        CHECK(ev.front().op == PresentationOp::LockControls && ev.front().frame == 10);
        CHECK(ev[1].op == PresentationOp::StartCinematicCamera && ev[1].args.empty());
        CHECK(ev[3].op == PresentationOp::FadeScreenOut && ev[3].args.size() == 1 && ev[3].args[0].number == 0.5);
        const PresentationEvent* sfx = nullptr;
        for (const auto& e : ev)
            if (e.op == PresentationOp::ObjectPlaySfxEvent) sfx = &e;
        CHECK(sfx && sfx->args.size() == 3 && sfx->args[0].id == 2 && sfx->args[1].text == "Unit_Select");
        CHECK(ev.back().op == PresentationOp::ResumeModeBasedMusic && ev.back().frame == me);
        CHECK(op_name(ev[6].op) == "Transition_Cinematic_Camera_Key");
    }
    r.events = log.events();
    r.digest = log.digest();
    attach_presentation(vm, nullptr);
    return r;
}

static void test_cinematic_sequence() {
    const CinematicRun a = run_cinematic(true);
    const CinematicRun b = run_cinematic(false);
    CHECK(a.events == b.events && a.digest == b.digest && a.digest != 0);
    CHECK(a.sleep_end == b.sleep_end && a.end == b.end);
}

static void test_private_log_and_digest() {
    // Without attach_presentation the VM keeps its own log (destroyed with the VM).
    LuaHost h;
    uint64_t d1 = 0, d2 = 0, d3 = 0;
    {
        LuaVm vm(h);
        vm.set_frame(5);
        CHECK(run(vm, "Fade_Screen_Out(1) Letter_Box_On() Enable_Distance_Fog(false)") == "");
        CHECK(presentation(vm).events().size() == 3 && presentation(vm).events()[0].frame == 5);
        CHECK(presentation(vm).fade_level(20) == 0.5 && presentation(vm).state().letterbox.at(5) == 1.0);
        d1 = presentation(vm).digest();
        // #918: the private log is outside the Lua state, so the VM still saves (AI script VMs keep such a log), and
        // a VM read from that image starts with an empty one.
        ByteWriter img;
        vm.write(img);
        CHECK(vm.save_error().empty());
        LuaVm back(h);
        ByteReader r(img.bytes());
        CHECK(back.read(r) && r.done() && presentation(back).events().empty());
    }
    {  // #918: a host log (LuaHost::presentation) takes the calls of a VM without an attached one, outside its image
        PresentationLog host_log;
        LuaHost hh = h;
        hh.presentation = &host_log;
        LuaVm vm(hh);
        CHECK(run(vm, "Fade_Screen_Out(1)") == "");
        CHECK(host_log.events().size() == 1 && &presentation(vm) == &host_log);
        ByteWriter img;
        vm.write(img);
        CHECK(vm.save_error().empty());
        PresentationLog attached;
        attach_presentation(vm, &attached);  // an attached log comes first
        CHECK(run(vm, "Letter_Box_On()") == "" && attached.events().size() == 1 && host_log.events().size() == 1);
        attach_presentation(vm, nullptr);
    }
    {
        LuaVm vm(h);
        vm.set_frame(5);
        CHECK(run(vm, "Fade_Screen_Out(1) Letter_Box_On() Enable_Distance_Fog(false)") == "");
        d2 = presentation(vm).digest();
    }
    {
        LuaVm vm(h);
        vm.set_frame(6);  // same calls one frame later: different log
        CHECK(run(vm, "Fade_Screen_Out(1) Letter_Box_On() Enable_Distance_Fog(false)") == "");
        d3 = presentation(vm).digest();
    }
    CHECK(d1 == d2 && d1 != d3);
}

static void test_blocking() {
    World w;
    LuaHost h = w.host();
    LuaVm vm(h);
    PresentationLog log;
    log.config().movie_frames = 45;
    log.config().lightning_frames_of = [](std::string_view e) { return e == "Hack_Electicity_Zaps" ? 12u : 30u; };
    attach_presentation(vm, &log);
    CHECK(run(vm, std::string(kHelpers) + kFind +
                      "function Movie()\n"
                      "  local b = Play_Bink_Movie('Star_Wars_Intro')\n"
                      "  started = FrameNo() before = b.IsFinished() and 1 or 0\n"
                      "  res = BlockOnCommand(b)\n"
                      "  movie_done = FrameNo()\n"
                      "  BlockOnCommand(Play_Lightning_Effect('Hack_Electicity_Zaps', marker, trooper))\n"
                      "  zap_done = FrameNo()\n"
                      "  Play_Lightning_Effect('Other', marker, trooper)\n"  // not waited on
                      "end\n"
                      "Create_Thread('Movie')") == "");
    for (uint32_t f = 0; f <= 120; ++f) step(vm, f);
    CHECK(gnum(vm, "started") == 0.0 && gnum(vm, "before") == 0.0);
    // Finished on frame 0 + 45; PGBase's BlockOnCommand pumps once more after IsFinished, so the
    // script continues on the next service.
    CHECK(gnum(vm, "movie_done") == 46.0);
    CHECK(gnum(vm, "zap_done") == 46.0 + 12.0 + 1.0);
    CHECK(vm.thread_count() == 0 && vm.errors().empty());
    CHECK(log.state().movie == "Star_Wars_Intro");

    // Stop_Bink_Movie from another thread ends the block early; the waiter resumes on its next service.
    log.config().movie_frames = 1000;
    CHECK(run(vm, "function Long() BlockOnCommand(Play_Bink_Movie('Long')) long_done = FrameNo() end\n"
                  "function Stopper() Sleep(1) Stop_Bink_Movie() stopped_at = FrameNo() end\n"
                  "Create_Thread('Long') Create_Thread('Stopper')") == "");
    for (uint32_t f = 200; f <= 300; ++f) step(vm, f);
    const uint32_t stop = sleep_end_frame(200, 1.0);
    CHECK(gnum(vm, "stopped_at") == stop);
    // Long (lower thread id) checks before Stopper runs on frame `stop`: sees it finished on stop + 1.
    CHECK(gnum(vm, "long_done") == stop + 2.0);
    CHECK(log.state().movie.empty() && log.state().movie_block == 0);
    // Blocking events carry their block id.
    uint32_t blocks = 0;
    for (const auto& e : log.events())
        if (e.block) ++blocks;
    CHECK(blocks == 4);
    // #51 t03: lightning_block_frames, the deterministic stand-in for retail's render-time length, in 30 Hz frames:
    // (Number_Bolts - 1) x the mean interval + Fadeout_Time_Max, rounded up; Replace_Faded never ends.
    CHECK(lightning_block_frames(23, 0.0005f, 0.1f, 0.6f, false) == 52u);  // Hack_Electicity_Zaps: 1.71 s
    CHECK(lightning_block_frames(3, 0.5f, 0.5f, 11.0f, false) == 360u);    // Kessel_Mouse_Droid_Hack: 12 s exactly
    CHECK(lightning_block_frames(1, 0.0f, 0.1f, 1.0f, false) == 30u && lightning_block_frames(0, 5.0f, 5.0f, 0.0f, false) == 0u);
    CHECK(lightning_block_frames(4, 0.1f, 0.2f, 1.0f, true) == kLightningNeverEnds);
    CHECK(lightning_block_frames(1, 0.0f, 0.0f, 0.6f, false) == 18u && lightning_block_frames(1, 0.0f, 0.0f, 0.1f, false) == 3u);
    // A never-ending block: no wrap past the frame counter, block_end reports it, and it is not finished much later.
    log.config().lightning_frames_of = [](std::string_view) { return kLightningNeverEnds; };
    CHECK(run(vm, "z = Play_Lightning_Effect('Corruption_Line', marker, trooper)") == "");
    const PresentationEvent& forever = log.events().back();
    CHECK(forever.op == PresentationOp::PlayLightningEffect && forever.block != 0);
    CHECK(log.block_end(forever.block) == kLightningNeverEnds && !log.block_finished(forever.block, 0x7FFFFFFFu));
    CHECK(log.block_end(0xFFFFu) == 0u);  // unknown id
    log.config().lightning_frames_of = [](std::string_view) { return 12u; };
    CHECK(run(vm, "Play_Lightning_Effect('Hack_Electicity_Zaps', marker, trooper)") == "");
    CHECK(log.block_end(log.events().back().block) == log.events().back().frame + 12u);
    attach_presentation(vm, nullptr);
}

// Presentation calls change nothing the sim CRC hashes (objects, synced RNG) and draw no randomness.
static void test_sim_crc_unchanged() {
    auto capture = [](bool with_presentation, PresentationLog* out_log) {
        World w;
        LuaHost h = w.host();
        LuaVm vm(h);
        PresentationLog log;
        attach_presentation(vm, &log);
        CrcRegistry reg;
        w.store->register_crc(reg, "objects");
        reg.add("rng", [&w](StateHasher& s) { w.rng.hash(s); });
        const std::string pres =
            with_presentation
                ? "Start_Cinematic_Camera() Lock_Controls(1) Letter_Box_In(1) Fade_Screen_Out(.5) Enable_Fog(false)\n"
                  "Set_Cinematic_Camera_Key(marker, 300, 5, 100, 1, 0, 0, 0) Point_Camera_At(trooper)\n"
                  "trooper.Play_SFX_Event('X') Play_Music('M') Cancel_Fast_Forward()\n"
                  "Play_Bink_Movie('Intro') Play_Lightning_Effect('Z', marker, trooper) GUI_Component_Text('a', 'TEXT_B')\n"
                  "SFXManager.Allow_HUD_VO(false) Transition_To_Tactical_Camera(1) End_Cinematic_Camera()\n"
                : "";
        std::vector<CrcRecord> recs;
        CHECK(run(vm, std::string(kFind) + "r1 = GameRandom(1, 100)\n" + pres + "r2 = GameRandom(1, 100)\n") == "");
        for (uint32_t f = 0; f < 5; ++f) {
            step(vm, f);
            recs.push_back(reg.capture(f));
        }
        if (out_log) *out_log = log;
        attach_presentation(vm, nullptr);
        return std::make_pair(recs, gnum(vm, "r1") * 1000.0 + gnum(vm, "r2"));
    };
    PresentationLog with_log;
    const auto plain = capture(false, nullptr);
    const auto with = capture(true, &with_log);
    CHECK(with_log.events().size() == 16);  // the calls did happen
    CHECK(plain.first == with.first);       // identical per-tick CRC records (ordered + parity)
    CHECK(plain.second == with.second);     // identical random draws around the calls
}

// N1 save / load: a cinematic saved mid-sequence (letterbox / fade ramps running, a movie block open, sub-object /
// emitter / end-cinematic flags set, events and particle requests not drained) together with its VM image continues
// identically after a load into a fresh VM + log; write -> read -> write is byte-identical; bad data is refused.
static void test_save_load() {
    const std::string script = std::string(kHelpers) + kFind + kCinematic +
                               "function Movie() Sleep(0.5) Hide_Sub_Object(trooper, 1, 'gun') trooper.Show_Emitter('Engine', true)\n"
                               "  trooper.In_End_Cinematic(true) trooper.Attach_Particle_Effect('Trooper', 'Bone_A')\n"
                               "  res = BlockOnCommand(Play_Bink_Movie('Mid_Movie')) movie_done = FrameNo() end\n"
                               "Create_Thread('Intro') Create_Thread('Movie')";
    World w1;
    LuaHost h1 = w1.host();
    LuaVm a(h1);
    PresentationLog la;
    la.config().movie_frames = 60;
    attach_presentation(a, &la);
    la.set_fast_forward(true);
    CHECK(run(a, script) == "");
    for (uint32_t f = 10; f <= 40; ++f) step(a, f);
    const PresentationState& sa = la.state();
    CHECK(sa.camera == CameraMode::Cinematic && sa.controls_locked && sa.movie == "Mid_Movie" && sa.movie_block != 0 &&
          !sa.hidden_sub_objects.empty() && !sa.emitters.empty() && !sa.in_end_cinematic.empty() && la.events().size() > 10 &&
          la.particle_effects().empty());  // the 'Trooper' effect is an object
    ByteWriter wl;
    la.write(wl);
    ByteWriter wv;
    a.write(wv);
    CHECK(a.save_error().empty());

    World w2;
    LuaHost h2 = w2.host();
    LuaVm b(h2);
    PresentationLog lb;
    lb.config().movie_frames = 60;  // configuration is the host's (not saved)
    attach_presentation(b, &lb);
    {
        ByteReader r(wl.bytes());
        CHECK(lb.read(r) && r.done());
        ByteReader rv(wv.bytes());
        CHECK(b.read(rv));
    }
    CHECK(lb.digest() == la.digest() && lb.events() == la.events() && lb.particle_effects() == la.particle_effects());
    ByteWriter again;
    lb.write(again);
    CHECK(again.bytes() == wl.bytes());

    bool same = true;
    for (uint32_t f = 41; f <= 200; ++f) {
        step(a, f);
        step(b, f);
        same = same && la.digest() == lb.digest() && la.fade_level(f) == lb.fade_level(f) && la.letterbox_level(f) == lb.letterbox_level(f);
        if (f % 50 == 0) {  // a consumer draining both logs
            la.clear_events();
            lb.clear_events();
        }
    }
    CHECK(same);
    CHECK(gnum(b, "marke") > 0.0 && gnum(a, "marke") == gnum(b, "marke") && gnum(b, "movie_done") > 0.0 &&
          gnum(a, "movie_done") == gnum(b, "movie_done"));
    CHECK(a.errors().empty() && b.errors().empty() && b.thread_count() == 0);
    std::printf("save: presentation log (%zu bytes) + VM image round trip mid-cinematic; 160 frames identical after load\n",
                wl.bytes().size());

    // Rejection: every truncation and the corruptions below fail and leave the log unchanged.
    const uint64_t before = lb.digest();
    const std::vector<uint8_t>& img = wl.bytes();
    const auto rejects = [&lb, before](std::span<const uint8_t> data) {
        ByteReader r(data);
        return !lb.read(r) && !r.ok() && lb.digest() == before;
    };
    bool trunc = true;
    for (size_t cut = 0; cut < img.size(); ++cut) trunc = trunc && rejects(std::span<const uint8_t>(img.data(), cut));
    CHECK(trunc);
    uint32_t nblocks = 0;
    std::memcpy(&nblocks, img.data() + 12, 4);
    CHECK(nblocks >= 1);
    std::vector<uint8_t> bad = img;
    bad[0] = 9;  // version
    CHECK(rejects(bad));
    bad = img;
    std::memset(bad.data() + 8, 0, 4);  // next block id 0
    CHECK(rejects(bad));
    bad = img;
    std::memcpy(bad.data() + 16, img.data() + 8, 4);  // block id == next block id (never handed out)
    CHECK(rejects(bad));
    bad = img;
    bad[16 + 8 * static_cast<size_t>(nblocks)] = 2;  // camera mode 2
    CHECK(rejects(bad));
    bad = img;
    bad[16 + 8 * static_cast<size_t>(nblocks) + 1] = 7;  // cinematic-mode switch: not a bool
    CHECK(rejects(bad));
    bad = img;
    bad[12] = 0xFF;  // block count past the data
    bad[14] = 0xFF;
    CHECK(rejects(bad));
    attach_presentation(a, nullptr);
    attach_presentation(b, nullptr);
}

// a position argument is resolved when the script calls: "@pos", x, y, z follow the call's own arguments.
static void test_camera_positions() {
    World w;
    LuaHost h = w.host();
    LuaVm vm(h);
    PresentationLog log;
    attach_presentation(vm, &log);
    CHECK(run(vm, std::string(kFind) +
                      "Set_Cinematic_Camera_Key(Create_Position(1, 2, 3), 4, 5, 6, 0, 0, 0, 0) Point_Camera_At(Create_Position(7, 8, 9)) "
                      "Transition_Cinematic_Target_Key(trooper, 2, 0, 0, 7, 0, trooper, 0, 0) Scroll_Camera_To(trooper)") == "");
    const auto& ev = log.events();
    CHECK(ev.size() == 4);
    CHECK(ev[0].args.size() == 12 && ev[0].args[8].text == "@pos" && ev[0].args[9].number == 1.0 && ev[0].args[10].number == 2.0 &&
          ev[0].args[11].number == 3.0);
    CHECK(ev[1].op == PresentationOp::PointCameraAt && ev[1].args.size() == 5 && ev[1].args[1].text == "@pos" && ev[1].args[2].number == 7.0 &&
          ev[1].args[4].number == 9.0);
    CHECK(ev[2].args.size() == 13 && ev[2].args[9].text == "@pos");  // the object's own position at call time
    CHECK(ev[3].args.size() == 5 && ev[3].args[1].text == "@pos");
    // Play_Lightning_Effect carries the resolved end (param 2) and start (param 3) after its own arguments.
    CHECK(run(vm, "Play_Lightning_Effect('Zap', Create_Position(1, 2, 3), Create_Position(4, 5, 6))") == "");
    const PresentationEvent& zap = log.events().back();
    CHECK(zap.op == PresentationOp::PlayLightningEffect && zap.args.size() == 11 && zap.args[0].text == "Zap");
    CHECK(zap.args[3].text == "@pos" && zap.args[4].number == 1.0 && zap.args[6].number == 3.0);
    CHECK(zap.args[7].text == "@pos" && zap.args[8].number == 4.0 && zap.args[10].number == 6.0);
    attach_presentation(vm, nullptr);
}

// #51 t02 (legacy docs/re/STORY_PRESENTATION_LUA.md §3: Point_Camera_At 0x5432d0 / Scroll_Camera_To take "one position
// (object, marker or vector)"): an AI target is resolved at the call like any other position, a unit target to its object's
// position and a region target to the host's position; an invalid target records no position. Outside a tactical mode
// the camera calls are a script error before the binding runs (retail's mode gate, legacy docs/re/LUA_API.md "Mode gates"),
// so nothing is recorded.
struct CameraAi final : AiScriptHost {
    std::vector<objects::ObjectHandle> units;
    bool tf_valid(int32_t tf) override { return tf == 3; }
    int32_t tf_force_count(int32_t) override { return static_cast<int32_t>(units.size()); }
    void tf_set_flag(int32_t, AiTfFlag, bool) override {}
    int32_t tf_produce_force(int32_t, const AiArg&, bool) override { return -1; }
    int32_t tf_get_stage(int32_t) override { return -1; }
    bool tf_all_on_free_store(int32_t) override { return false; }
    int32_t tf_order(int32_t, AiTfOrder, const AiArg&) override { return -1; }
    bool tf_is_raid_capable(int32_t) override { return false; }
    void tf_release_forces(int32_t, double) override {}
    void tf_release_unit(int32_t, objects::ObjectHandle) override {}
    std::vector<objects::ObjectHandle> tf_units(int32_t tf) override { return tf == 3 ? units : std::vector<objects::ObjectHandle>{}; }
    std::string tf_goal_type_name(int32_t) override { return {}; }
    bool tf_collect_free_units(int32_t, uint64_t) override { return false; }
    bool status_finished(int32_t) override { return true; }
    AiStatusResult status_result(int32_t) override { return AiStatusResult::Nil; }
    objects::ObjectHandle unit{};  // target 5: a unit target
    bool target_valid(int32_t t) override { return t == 5 || t == 6; }
    objects::ObjectHandle target_object(int32_t t) override { return t == 5 ? unit : objects::ObjectHandle{}; }
    bool target_position(int32_t t, Vec3& out) override {
        if (t != 6) return false;
        out = {700.0f, 300.0f, 0.0f};
        return true;
    }
    double target_distance(int32_t, const AiArg&) override { return -1.0; }
    double budget_op(int32_t, AiBudgetOp, double, std::string_view) override { return 0.0; }
    int32_t budget_wait(int32_t, AiBudgetOp, double) override { return -1; }
    int32_t free_store_count(int32_t, int) override { return 0; }
    bool free_store_has(int32_t, objects::ObjectHandle) override { return false; }
    bool unit_in_transit(objects::ObjectHandle) override { return false; }
    bool unit_safe(objects::ObjectHandle) override { return true; }
    bool free_store_move(int32_t, objects::ObjectHandle, const AiArg&) override { return false; }
    int32_t find_target(int32_t, const AiFindTargetRequest&) override { return -1; }
    int32_t find_stage_area(int32_t, const AiArg&, const AiArg&, const AiArg&) override { return -1; }
    AiGlobalValue global_value(std::string_view) override { return {}; }
    void set_global_value(std::string_view, const AiGlobalValue&) override {}
};

static void test_camera_ai_target() {
    World w;
    LuaHost h = w.host();
    LuaVm vm(h);
    PresentationLog log;
    attach_presentation(vm, &log);
    CameraAi ai;
    ai.unit = w.store->find(2);  // the trooper at (-5, 3, 0)
    attach_ai_host(vm, &ai, 1);
    set_ai_target_global(vm, "Unit", 5);
    set_ai_target_global(vm, "Region", 6);
    set_ai_target_global(vm, "Bad", 9);
    CHECK(run(vm, "Point_Camera_At(Region) Scroll_Camera_To(Unit) Point_Camera_At(Bad)") == "");
    const auto& ev = log.events();
    CHECK(ev.size() == 3);
    if (ev.size() == 3) {
        CHECK(ev[0].op == PresentationOp::PointCameraAt && ev[0].args.size() == 5 && ev[0].args[1].text == "@pos" &&
              ev[0].args[2].number == 700.0 && ev[0].args[3].number == 300.0 && ev[0].args[4].number == 0.0);
        CHECK(ev[1].op == PresentationOp::ScrollCameraTo && ev[1].args.size() == 5 && ev[1].args[1].text == "@pos" &&
              ev[1].args[2].number == -5.0 && ev[1].args[3].number == 3.0 && ev[1].args[4].number == 0.0);
        CHECK(ev[2].op == PresentationOp::PointCameraAt && ev[2].args.size() == 1);
    }
    // A unit target whose unit has died records no position (like a dead object).
    CHECK(w.store->destroy(ai.unit));
    CHECK(run(vm, "Point_Camera_At(Unit)") == "");
    CHECK(log.events().size() == 4 && log.events().back().args.size() == 1);
    attach_ai_host(vm, nullptr, -1);
    attach_presentation(vm, nullptr);
    // Galactic: retail's tactical-mode gate, a script error and no event.
    objects::ObjectStore galactic(objects::ModeKind::Galactic, objects::StoreKind::Primary, w.types, &w.ids);
    LuaHost gh = w.host();
    gh.store = &galactic;
    LuaVm gvm(gh);
    PresentationLog glog;
    attach_presentation(gvm, &glog);
    CHECK(contains(run(gvm, "Point_Camera_At(Create_Position(1, 2, 3))"), "only"));
    CHECK(glog.events().empty());
    attach_presentation(gvm, nullptr);
}

// #2401: PresentationLog::prune bounds events_, expires aged galactic particle_effects_ while protecting requests at or
// after protect_particles_from_seq and non-expired requests, removes unreferenced finished blocks_ while preserving
// active blocks, movie_block, and blocks referenced by retained events (with block_finished still true for pruned
// finished blocks); erase_particles_from_seq removes tactical requests from an ended battle without dropping earlier
// galactic requests — including a galactic particle emitted on the exact same frame as battle start (lower seq).
static void test_prune_and_erase_particles() {
    {  // 1. Events cap (<= kMaxEvents) with monotonic seq / next_seq().
        PresentationLog log;
        for (uint32_t i = 0; i < 2500u; ++i) log.record(i, PresentationOp::GameMessage);
        CHECK(log.events().size() == 2500u && log.next_seq() == 2500u);
        log.prune(3000u, UINT32_MAX, {});
        CHECK(log.events().size() <= PresentationLog::kMaxEvents && !log.events().empty() && log.next_seq() == 2500u);
        const uint32_t first_seq = log.events().front().seq;
        CHECK(first_seq == 2500u - static_cast<uint32_t>(log.events().size()));
        for (size_t i = 0; i < log.events().size(); ++i)
            CHECK(log.events()[i].seq == first_seq + static_cast<uint32_t>(i));
        CHECK(log.events().back().seq == 2499u);
        const PresentationEvent& next = log.record(3001u, PresentationOp::GameMessage);
        CHECK(next.seq == 2500u && log.next_seq() == 2501u);
    }

    {  // 2. Particle expiry, seq-based battle protection window, same-frame galactic survival, and erase_particles_from_seq().
        PresentationLog log;
        auto push_fx = [&log](uint32_t frame, uint32_t seq, int32_t obj, const char* name) {
            ParticleEffectRequest r;
            r.frame = frame;
            r.seq = seq;
            r.object = obj;
            r.type_name = name;
            log.record_particle_effect(std::move(r));
        };
        push_fx(10u, 1u, 1, "Short_FX");   // 10 + 20 + 60 = 90 < 200 -> expired
        push_fx(10u, 2u, 2, "Long_FX");    // 10 + 500 + 60 = 570 >= 200 -> non-expired galactic
        push_fx(150u, 3u, 3, "Short_FX");  // 150 + 20 + 60 = 230 >= 200 -> recent galactic
        push_fx(500u, 4u, 4, "Long_FX");   // same frame as battle start, lower seq (< 5) -> galactic, must survive end_battle
        constexpr uint32_t kBattleStartSeq = 5u;
        push_fx(500u, 5u, 5, "Short_FX");  // seq >= kBattleStartSeq -> protected tactical
        push_fx(520u, 6u, 6, "Short_FX");  // seq >= kBattleStartSeq -> protected tactical

        const auto lifetime = [](std::string_view name) -> int32_t { return name == "Long_FX" ? 500 : 20; };
        log.prune(/*current_frame=*/900u, /*protect_particles_from_seq=*/kBattleStartSeq, lifetime, /*particle_frame=*/200u);
        const auto has_seq = [&log](uint32_t seq) {
            for (const ParticleEffectRequest& r : log.particle_effects())
                if (r.seq == seq) return true;
            return false;
        };
        CHECK(log.particle_effects().size() == 5u);
        CHECK(!has_seq(1u) && has_seq(2u) && has_seq(3u) && has_seq(4u) && has_seq(5u) && has_seq(6u));

        // Even when particle_frame advances past the tactical requests' lifetime, protect_particles_from_seq preserves them,
        // while the unprotected same-frame galactic particle (seq 4, frame 500, life 500 -> 1060 >= 900) stays live.
        log.prune(/*current_frame=*/900u, /*protect_particles_from_seq=*/kBattleStartSeq, lifetime, /*particle_frame=*/900u);
        CHECK(!has_seq(2u) && !has_seq(3u) && has_seq(4u) && has_seq(5u) && has_seq(6u));

        // Ending the battle erases tactical requests (seq >= kBattleStartSeq) while preserving the same-frame galactic one (seq 4).
        log.erase_particles_from_seq(kBattleStartSeq);
        CHECK(log.particle_effects().size() == 1u && has_seq(4u) && !has_seq(5u) && !has_seq(6u));
    }

    {  // 3. O(1) early-skip when all retained particles are protected tactical particles above kMaxParticleEffects.
        PresentationLog log;
        constexpr uint32_t kBattleStartSeq = 10u;
        const size_t n = PresentationLog::kMaxParticleEffects + 64u;
        for (size_t i = 0; i < n; ++i) {
            ParticleEffectRequest r;
            r.frame = 100u;
            r.seq = kBattleStartSeq + static_cast<uint32_t>(i);
            r.object = 1;
            r.type_name = "Short_FX";
            log.record_particle_effect(std::move(r));
        }
        uint32_t calls = 0;
        log.prune(/*current_frame=*/5000u, /*protect_particles_from_seq=*/kBattleStartSeq,
                  [&calls](std::string_view) -> int32_t {
                      ++calls;
                      return 10;
                  });
        CHECK(calls == 0u && log.particle_effects().size() == n);
        log.erase_particles_from_seq(kBattleStartSeq);
        CHECK(log.particle_effects().empty());
    }

    {  // 4. Finished block pruning vs active blocks, movie_block, and blocks referenced by retained events.
        PresentationLog log;
        const uint32_t b_unreferenced = log.open_block(100u);
        const uint32_t b_referenced = log.open_block(100u);
        const uint32_t b_movie = log.open_block(100u);
        const uint32_t b_active = log.open_block(300u);
        const uint32_t b_forever = log.open_block(kLightningNeverEnds);
        log.mutable_state().movie_block = b_movie;

        // First event references b_unreferenced; push > 2048 subsequent events so that event is pruned out.
        log.record(10u, PresentationOp::PlayLightningEffect).block = b_unreferenced;
        for (uint32_t i = 0; i < 2100u; ++i) log.record(20u + i, PresentationOp::GameMessage);
        // Retained tail event references b_referenced.
        log.record(2200u, PresentationOp::PlayLightningEffect).block = b_referenced;

        log.prune(/*current_frame=*/200u, UINT32_MAX, {});
        CHECK(log.block_end(b_unreferenced) == 0u && log.block_finished(b_unreferenced, 200u) &&
              log.block_finished(b_unreferenced, 0u));
        CHECK(log.block_end(b_referenced) == 100u && log.block_finished(b_referenced, 200u));
        CHECK(log.block_end(b_movie) == 100u && log.block_finished(b_movie, 200u));
        CHECK(log.block_end(b_active) == 300u && !log.block_finished(b_active, 200u));
        CHECK(log.block_end(b_forever) == kLightningNeverEnds && !log.block_finished(b_forever, 200u));
    }
}

}  // namespace

ALAMO_TEST_MAIN("alamo_lua_presentation_tests") {
    test_registry();
    test_argument_contracts();
    test_set_new_environment();
    test_promote_to_space_cinematic_layer();
    test_end_cinematic_cleanup();  // mcx6
    test_object_effects();
    test_camera_positions();
    test_camera_ai_target();  // #51 t02
    test_cinematic_sequence();
    test_private_log_and_digest();
    test_blocking();
    test_sim_crc_unchanged();
    test_save_load();
    test_prune_and_erase_particles();  // #2401
    if (g_fail) {
        std::printf("%d check(s) failed\n", g_fail);
        return 1;
    }
    std::printf("alamo_lua_presentation_tests: all passed\n");
    return 0;
}
