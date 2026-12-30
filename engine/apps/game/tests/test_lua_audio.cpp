// alamo_game_lua_audio_tests: the Lua presentation log -> audio player bridge (alamo/game/lua_audio.hpp), data-free:
// synthetic audio trees in memory and the null backend. Moved from alamo_audio_tests / alamo_audio_game_tests with the
// bridge (#814: engine/audio does not link engine/lua). Checks the AudioSystem overload (music, SFX gates, object SFX
// start / stop, ignored and malformed ops) and the GameAudio overload (Weather_Audio_Pause, Allow_Enemy_Sighted_VO,
// Master_Volume_Restore), which the AudioSystem overload counts as unhandled.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "alamo/audio/audio_db.hpp"
#include "alamo/audio/audio_system.hpp"
#include "alamo/audio/game_audio.hpp"
#include "alamo/audio/game_audio_data.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/game/lua_audio.hpp"
#include "alamo/lua/presentation.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
using namespace alamo::audio;
using alamo::game::apply_presentation_audio;
using alamo::game::LuaAudioResult;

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

bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) < eps; }

const LogEntry* last_op(const AudioSystem& a, LogOp op) {
    for (auto it = a.log().rbegin(); it != a.log().rend(); ++it)
        if (it->op == op) return &*it;
    return nullptr;
}

using lua::PresentationArg;
using lua::PresentationEvent;
using lua::PresentationOp;

PresentationArg str(const char* s) {
    PresentationArg a;
    a.kind = PresentationArg::Kind::String;
    a.text = s;
    return a;
}
PresentationArg obj(int32_t id) {
    PresentationArg a;
    a.kind = PresentationArg::Kind::Object;
    a.id = id;
    return a;
}
PresentationArg boolean(bool v) {
    PresentationArg a;
    a.kind = PresentationArg::Kind::Bool;
    a.b = v;
    return a;
}
PresentationArg sfx_manager() {
    PresentationArg a;
    a.kind = PresentationArg::Kind::Other;
    a.text = "LuaSFXCommandsClassClass";
    return a;
}

struct Log {
    std::vector<PresentationEvent> ev;
    void add(PresentationOp op, std::vector<PresentationArg> args) {
        PresentationEvent e;
        e.seq = static_cast<uint32_t>(ev.size());
        e.op = op;
        e.args = std::move(args);
        ev.push_back(std::move(e));
    }
};

// ------------------------------------------------------------------ through AudioSystem (from alamo_audio_tests)

const char* kBridgeSfx = R"(<?xml version="1.0"?>
<SFXEvents>
  <SFXEvent Name="Preset_UR">
    <Is_Preset> Yes </Is_Preset>
    <Is_2D> Yes </Is_2D>
    <Is_3D> No </Is_3D>
    <Is_Unit_Response_VO> Yes </Is_Unit_Response_VO>
    <Priority> 1 </Priority>
    <Max_Instances>1</Max_Instances>
    <Min_Volume>90</Min_Volume>
    <Max_Volume>90</Max_Volume>
  </SFXEvent>
  <SFXEvent Name="Preset_LOOP">
    <Is_Preset> Yes </Is_Preset>
    <Is_3D> Yes </Is_3D>
    <Priority> 1 </Priority>
    <Max_Instances> 4 </Max_Instances>
    <Play_Count>-1</Play_Count>
    <Loop_Fade_In_Seconds> 0.5 </Loop_Fade_In_Seconds>
    <Loop_Fade_Out_Seconds> 1.0 </Loop_Fade_Out_Seconds>
  </SFXEvent>
  <SFXEvent Name="Unit_Select_A">
    <Use_Preset>Preset_UR</Use_Preset>
    <Samples>A1_ENG.WAV A2_ENG.WAV A3_ENG.WAV</Samples>
    <Play_Sequentially> Yes </Play_Sequentially>
    <Localize> Yes </Localize>
    <Overlap_Test> Unit_A </Overlap_Test>
  </SFXEvent>
  <SFXEvent Name="Engine_Loop">
    <Use_Preset>Preset_LOOP</Use_Preset>
    <Samples>LOOP.WAV</Samples>
  </SFXEvent>
</SFXEvents>
)";

const char* kBridgeMusic = R"(<?xml version="1.0"?>
<MusicEvents>
  <MusicEvent Name="Menu">
    <Files>MENU.MP3</Files>
    <Volume_Percent>80</Volume_Percent>
    <Fade_In_Seconds>0.0</Fade_In_Seconds>
    <Fade_Out_Previous_Seconds>2.0</Fade_Out_Previous_Seconds>
    <Loop>Yes</Loop>
  </MusicEvent>
</MusicEvents>
)";

std::optional<double> bridge_duration(const SampleRef& r) {
    if (iequals(r.file, "LOOP.WAV")) return 2.0;
    if (r.bus == Bus::Music) return 10.0;
    if (r.bus == Bus::Speech) return 3.0;
    return 1.0;
}

void test_lua_bridge() {
    MemoryProvider tree;
    tree.add("Data\\XML\\SFXEventFiles.xml", "<SFXEvent_Files><File>SFXEventsTest.xml</File></SFXEvent_Files>");
    tree.add("Data\\XML\\SFXEventsTest.xml", kBridgeSfx);
    tree.add("Data\\XML\\MusicEvents.xml", kBridgeMusic);
    AudioDatabase db;
    db.load(tree);
    NullBackend backend{bridge_duration};
    SimRng rng{0x1234u};
    AudioSystem a(db, backend, rng);

    const PresentationArg mgr = sfx_manager();
    Log log;
    log.add(PresentationOp::PlayMusic, {str("Menu")});
    log.add(PresentationOp::SfxAllowUnitResponseVo, {mgr, boolean(false)});
    log.add(PresentationOp::ObjectPlaySfxEvent, {obj(12), str("Unit_Select_A")});
    log.add(PresentationOp::SfxAllowUnitResponseVo, {mgr, boolean(true)});
    log.add(PresentationOp::ObjectPlaySfxEvent, {obj(12), str("Engine_Loop")});
    log.add(PresentationOp::FadeScreenIn, {});
    log.add(PresentationOp::ResumeModeBasedMusic, {});
    log.add(PresentationOp::PlayMusic, {});
    uint32_t next = 0;
    LuaAudioResult r = apply_presentation_audio(a, log.ev, &next, [](int32_t id) -> std::optional<Vec3> {
        return Vec3{static_cast<float>(id), 0, 0};
    });
    CHECK(r.applied == 6 && r.ignored == 1 && r.unhandled == 0 && r.bad_args == 1 && next == 8);
    CHECK(a.current_music() == "Menu");
    const LogEntry* reject = last_op(a, LogOp::SfxReject);
    CHECK(reject && reject->reason == "unit_response_vo_off");
    const LogEntry* start = last_op(a, LogOp::SfxStart);
    CHECK(a.live_instances() == 1 && start && start->owner == 12);
    log.add(PresentationOp::ObjectStopSfxEvent, {obj(12), str("Engine_Loop")});
    r = apply_presentation_audio(a, log.ev, &next);
    CHECK(r.applied == 1 && next == 9);
    a.update(2.0);
    CHECK(a.live_instances() == 0);
}

// ------------------------------------------------------------------ through GameAudio (from alamo_audio_game_tests)

const char* kGameSfx = R"(<?xml version="1.0"?>
<SFXEvents>
  <SFXEvent Name="Preset_HUD"><Is_Preset>Yes</Is_Preset><Is_2D>Yes</Is_2D><Is_3D>No</Is_3D><Is_HUD_VO>Yes</Is_HUD_VO>
    <Priority>1</Priority><Localize>Yes</Localize></SFXEvent>
  <SFXEvent Name="HUD_Spot_Vader"><Use_Preset>Preset_HUD</Use_Preset><Samples>SV_ENG.WAV</Samples></SFXEvent>
</SFXEvents>
)";

const char* kGameMusic = R"(<?xml version="1.0"?>
<MusicEvents>
  <MusicEvent Name="Amb_Temperate"><Files>AT1.MP3</Files><Loop>Yes</Loop></MusicEvent>
</MusicEvents>
)";

const char* kGameFactions = R"(<?xml version="1.0" ?>
<Factions>
  <Faction Name="Rebel">
    <Music_Event_List_Ambient> Temperate, Amb_Temperate </Music_Event_List_Ambient>
    <SFXEvent_Unit_Type_Spotted> Darth_Vader, HUD_Spot_Vader </SFXEvent_Unit_Type_Spotted>
  </Faction>
</Factions>
)";

std::optional<double> game_duration(const SampleRef& r) {
    if (r.bus == Bus::Music) return 30.0;
    if (r.bus == Bus::Speech) return 2.0;
    return 0.5;
}

struct GameRig {
    MemoryProvider tree;
    AudioDatabase db;
    GameAudioData data;
    NullBackend backend{game_duration};
    SimRng rng{0xBEEFu};
    std::unique_ptr<AudioSystem> a;
    std::unique_ptr<GameAudio> g;
    GameRig() {
        tree.add("Data\\XML\\SFXEventFiles.xml", "<SFXEvent_Files><File>SFXEventsTest.xml</File></SFXEvent_Files>");
        tree.add("Data\\XML\\SFXEventsTest.xml", kGameSfx);
        tree.add("Data\\XML\\MusicEvents.xml", kGameMusic);
        tree.add("Data\\XML\\FactionFiles.xml", "<Faction_Files><File>Factions.xml</File></Faction_Files>");
        tree.add("Data\\XML\\Factions.xml", kGameFactions);
        db.load(tree);
        data.load(tree);
        a = std::make_unique<AudioSystem>(db, backend, rng);
        g = std::make_unique<GameAudio>(*a, data, rng);
        g->set_local_faction("Rebel");
        TacticalSetup land;
        land.environment = "Temperate";
        g->enter_tactical(land);
    }
};

void test_lua_game() {
    {  // the fixture is live: with the VO allowed, the Vader sighting plays
        GameRig control;
        CHECK(control.g->unit_type_spotted("Darth_Vader") != 0);
    }
    GameRig rig;
    AudioSystem& a = *rig.a;
    GameAudio& g = *rig.g;
    Log log;
    log.add(PresentationOp::WeatherAudioPause, {boolean(true)});
    log.add(PresentationOp::SfxAllowEnemySightedVo, {sfx_manager(), boolean(false)});
    log.add(PresentationOp::MasterVolumeRestore, {});
    log.add(PresentationOp::WeatherAudioPause, {});
    a.save_master_volume();  // 0.8 (#223: nothing is saved at first)
    a.set_bus_level(AudioBus::Master, 0.2f);
    uint32_t next = 0;
    LuaAudioResult r = apply_presentation_audio(g, log.ev, &next);
    CHECK(r.applied == 3 && r.unhandled == 0 && r.bad_args == 1 && next == 4);
    CHECK(g.ambience().paused() && g.unit_type_spotted("Darth_Vader") == 0 && near(a.bus_level(AudioBus::Master), 0.8f));
    // The AudioSystem overload has no GameAudio: Weather_Audio_Pause x2 and Allow_Enemy_Sighted_VO unhandled.
    uint32_t n2 = 0;
    r = apply_presentation_audio(a, log.ev, &n2);
    CHECK(r.unhandled == 3 && r.applied == 1);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_game_lua_audio_tests") {
    test_lua_bridge();
    test_lua_game();
    if (g_fail) {
        std::printf("%d check(s) FAILED\n", g_fail);
        return 1;
    }
    std::printf("alamo_game_lua_audio_tests: all passed\n");
    return 0;
}
