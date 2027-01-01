#include "../app/game_movies.hpp"

#include <cstdlib>

#include "alamo/audio/audio_system.hpp"
#include "alamo/test/memory_files.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/vfs/vfs.hpp"

using namespace alamo;
using namespace alamo::game;
using ::alamo::test::g_fail;

ALAMO_TEST_MAIN("alamo_game_audio_host_movies_tests") {
    vfs::VfsConfig cfg;
    const char* foc = std::getenv("ALAMO_FOC_DATA");
    if (!foc || !*foc) return 77;
    cfg.foc_root = foc;
    if (const char* eaw = std::getenv("ALAMO_EAW_DATA")) cfg.eaw_root = eaw;
    auto source = vfs::Vfs::create(cfg);
    CHECK(source && movies_available());
    if (!source || !movies_available()) return 1;

    auto files = std::make_unique<test::MemoryFiles>();
    std::vector<uint8_t> bytes;
    CHECK(source->read("Data\\Art\\Movies\\Binked\\Credits_Loop.bik", bytes));
    files->add("loop.bik", {reinterpret_cast<const char*>(bytes.data()), bytes.size()});
    files->add("Data\\XML\\Movies.xml", R"(<Movies><Movie Name="Loop">
        <Movie_File>loop.bik</Movie_File><MusicEvent_Frame>Theme, 0</MusicEvent_Frame>
        <SFXEvent_Frame>Click, 1</SFXEvent_Frame><SpeechEvent_Frame>Line, 1</SpeechEvent_Frame>
        <Caption_Frame>TEXT_LINE, 1</Caption_Frame></Movie></Movies>)");
    files->add("Data\\XML\\SFXEventFiles.xml", "<SFXEvent_Files><File>Sounds.xml</File></SFXEvent_Files>");
    files->add("Data\\XML\\Sounds.xml", R"(<SFXEvents><SFXEvent Name="Click"><Is_2D>Yes</Is_2D>
        <Is_GUI>Yes</Is_GUI><Max_Instances>3</Max_Instances><Samples>CLICK.WAV</Samples></SFXEvent></SFXEvents>)");
    files->add("Data\\XML\\MusicEvents.xml", R"(<MusicEvents><MusicEvent Name="Theme"><Files>T.MP3</Files></MusicEvent></MusicEvents>)");
    files->add("Data\\XML\\SpeechEvents.xml", R"(<SpeechEvents><SpeechEvent Name="Line"><Files>L_ENG.MP3</Files></SpeechEvent></SpeechEvents>)");
    files->add("Data\\XML\\Audio.xml", "<Audio/>");
    GameData data;
    data.files = std::move(files);
    GameAudioHost audio;
    CHECK(audio.init(data, AudioBackendKind::Null, 7));
    if (!audio.active()) return 1;

    ui::HudRenderer hud;
    MovieSlot movie;
    CHECK(movie.open(data, audio, "Loop", true));
    // The credits loop has two frames at 30 fps. Skip a whole pass on the last step.
    const auto check_pass = [&](uint64_t pass, double dt) {
        CHECK(movie.update(dt, hud, 0));
        CHECK(movie.caption() == "TEXT_LINE");
        CHECK(audio.stats().movie_cues == pass);
        CHECK(audio.stats().ui == pass);
        CHECK(audio.stats().speech == pass);
    };
    check_pass(1, 0.0);
    CHECK(movie.update(0.034, hud, 0));
    CHECK(movie.caption().empty());
    check_pass(2, 0.034);
    check_pass(3, 0.067);

    GameData retail;
    retail.files = std::move(source);
    {
        MovieSlot logo;
        CHECK(logo.open(retail, audio, "LucasArtsLogo", false));
        CHECK(logo.audio_clock());
        CHECK(audio.system()->open_streams() == 1);
    }
    CHECK(audio.system()->open_streams() == 0);
    return g_fail == 0 ? 0 : 1;
}
