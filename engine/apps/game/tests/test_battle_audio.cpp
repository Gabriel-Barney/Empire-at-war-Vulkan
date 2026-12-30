// alamo_game_battle_audio_tests (#2212, #2213): a synthetic space battle is played, its own logs go through
// BattleAudioCapture and BattleAudioPlayer, and the sounds are read from the audio system's log (null backend). Nothing
// here fills a batch or a log by hand, so a sound the capture forgets is missing here too. The battle's notices (#2248: the
// intro speech, the superweapon's shot) take the same way through capture_battle_notices_tick. Data-free.
#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "../../sim/tests/battle_test_fixture.hpp"
#include "alamo/audio/audio_system.hpp"
#include "alamo/audio/game_audio.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/game/battle_audio_capture.hpp"
#include "alamo/game/battle_fx.hpp"
#include "alamo/game/battle_notice_batch.hpp"
#include "alamo/game/game_audio_host.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/sim/battle_catalog.hpp"
#include "alamo/sim/battle_records.hpp"
#include "alamo/test/runner.hpp"

using namespace battle_fixture;
namespace game = alamo::game;
namespace audio = alamo::audio;

namespace {

constexpr int32_t kEmpire = 0, kUnderworld = 1;
constexpr uint32_t kAppearanceDelay = 12;  // frames; HP_S10_Slow
constexpr const char* kEvents[] = {"Laser_Fire", "Ship_Fire", "Empire_Arrive", "Underworld_Arrive", "Empire_Exit", "Frigate_Jump",
                                   "Force_Sight_On", "Shields_Down", "Shields_Up"};

void insert_before(std::string& text, std::string_view at, std::string_view what) {
    const size_t p = text.find(at);
    CHECK(p != std::string::npos);
    if (p != std::string::npos) text.insert(p, what);
}
void replace_all(std::string& text, std::string_view from, std::string_view to) {
    for (size_t p = text.find(from); p != std::string::npos; p = text.find(from, p + to.size())) text.replace(p, from.size(), to);
}

// The frigate: a shield that falls and comes back, an ability with a sound, its own jump sound. The corvette fires one hard
// point without a Fire_SFXEvent (the ship's SFXEvent_Fire plays) whose shots appear late.
std::string sound_types(std::string t) {
    replace_all(t, "STARSHIP_LOCOMOTOR", "SIMPLE_SPACE_LOCOMOTOR");
    replace_all(t, "<Projectile_Damage>150</Projectile_Damage>", "<Projectile_Damage>30</Projectile_Damage>");  // a longer battle
    insert_before(t, "<Damage_Hit_Particles>S10_Hit_FX</Damage_Hit_Particles>",
                  "<Shield_Points>200</Shield_Points><Shield_Refresh_Rate>30</Shield_Refresh_Rate>"
                  "<SFXEvent_Shields_Go_Down> Shields_Down </SFXEvent_Shields_Go_Down>"
                  "<SFXEvent_Shields_Go_Back_Up> Shields_Up </SFXEvent_Shields_Go_Back_Up>"
                  "<SFXEvent_Fire>Ship_Fire</SFXEvent_Fire><SFXEvent_Retreat_Engines_Jump>Frigate_Jump</SFXEvent_Retreat_Engines_Jump>");
    replace_all(t, "<Unit_Ability><Type>POWER_TO_WEAPONS</Type>",
                "<Unit_Ability><Type>FORCE_SIGHT</Type><GUI_Activated_Ability_Name>S10_Force_Sight</GUI_Activated_Ability_Name>");
    insert_before(t, "<Unit_Abilities_Data SubObjectList=\"Yes\">",
                  "<Abilities SubObjectList=\"Yes\"><Force_Sight_Ability Name=\"S10_Force_Sight\"><Activation_Style>User_Input</Activation_Style>"
                  "<Force_Sight_Duration_In_Secs>2.0</Force_Sight_Duration_In_Secs><SFXEvent_Activate>Force_Sight_On</SFXEvent_Activate>"
                  "</Force_Sight_Ability></Abilities>");
    insert_before(t, "<Custom_Soft_Footprint_Radius>30</Custom_Soft_Footprint_Radius>",
                  "<SFXEvent_Retreat_Engines_Jump></SFXEvent_Retreat_Engines_Jump>");
    replace_all(t, "<Population_Value>1</Population_Value><HardPoints>HP_S10_Laser_B</HardPoints>",
                "<Population_Value>1</Population_Value><HardPoints>HP_S10_Slow</HardPoints>");
    insert_before(t, "<Space_Tactical_Map>S10_Space_B</Space_Tactical_Map>", "<Planet_Is_Destroyable_By_TSW>Yes</Planet_Is_Destroyable_By_TSW>");
    insert_before(t, "</S10>", R"( <SpaceUnit Name="S10_Death_Star"><Tactical_Health>50000</Tactical_Health><Max_Speed>0.75</Max_Speed>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><CategoryMask>Super</CategoryMask><Population_Value>1</Population_Value>
  <SpaceBehavior>TACTICAL_SUPER_WEAPON, IDLE</SpaceBehavior><TSW_Start_Distance_From_Target>8000.0</TSW_Start_Distance_From_Target>
  <TSW_Attack_Distance_From_Target>2500.0</TSW_Attack_Distance_From_Target><TSW_Power_Up_Countdown_Seconds>1.0</TSW_Power_Up_Countdown_Seconds>
  <TSW_Attack_Anim_Duration_Seconds>0.5</TSW_Attack_Anim_Duration_Seconds></SpaceUnit>
 <SpaceProp Name="S10_Planet_Prop"><Behavior>DUMMY_TACTICAL_SUPER_WEAPON_TARGET</Behavior></SpaceProp>
 <Marker Name="Space Station Position"><Behavior>MARKER</Behavior></Marker>
)");
    return t;
}
std::string sound_hardpoints(std::string t) {
    insert_before(t, "</HardPoints>",
                  "<HardPoint Name=\"HP_S10_Slow\"><Type>HARD_POINT_WEAPON_LASER</Type><Health>100</Health>"
                  "<Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable>"
                  "<Fire_Projectile_Type>S10_Laser_Proj</Fire_Projectile_Type><Fire_Min_Recharge_Seconds>2.0</Fire_Min_Recharge_Seconds>"
                  "<Fire_Max_Recharge_Seconds>3.0</Fire_Max_Recharge_Seconds><Fire_Pulse_Count>1</Fire_Pulse_Count>"
                  "<Fire_Range_Distance>1400</Fire_Range_Distance><Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>180</Fire_Cone_Height>"
                  "<Projectile_Appearance_Delay_Frames>12</Projectile_Appearance_Delay_Frames></HardPoint>\n");
    return t;
}
std::string sound_factions(std::string t) {
    insert_before(t, "<Space_Tactical_Unit_Cap>6</Space_Tactical_Unit_Cap><Space_Retreat_Countdown_Seconds>",
                  "<SFXEvent_Arrive_From_Hyperspace>Empire_Arrive</SFXEvent_Arrive_From_Hyperspace>"
                  "<SFXEvent_Exit_Into_Hyperspace>Empire_Exit</SFXEvent_Exit_Into_Hyperspace>"
                  "<SpeechEvent_Tactical_Intro_Space_Defender>Empire_Intro</SpeechEvent_Tactical_Intro_Space_Defender>"
                  "<Tactical_Intro_Command_Bar_Movie_Name>Empire_Advisor</Tactical_Intro_Command_Bar_Movie_Name>");
    insert_before(t, "<Space_Tactical_Unit_Cap>6</Space_Tactical_Unit_Cap><Base_Population_Capacity>",
                  "<SFXEvent_Arrive_From_Hyperspace>Underworld_Arrive</SFXEvent_Arrive_From_Hyperspace>");
    return t;
}
void sound_files(const fs::path& root) {
    const fs::path x = root / "Data/XML";
    std::string events = "<SFXEvents>\n";
    for (const char* e : kEvents)
        events += std::string("<SFXEvent Name=\"") + e + "\"><Is_3D>Yes</Is_3D><Priority>5</Priority><Max_Instances>64</Max_Instances><Samples>" + e +
                  ".WAV</Samples></SFXEvent>\n";
    write_file(x / "SFXEventFiles.xml", "<SFXEvent_Files><File>S10Sounds.xml</File></SFXEvent_Files>\n");
    write_file(x / "S10Sounds.xml", events + "</SFXEvents>\n");
    write_file(x / "MusicEvents.xml", "<MusicEvents/>\n");
    write_file(x / "SpeechEvents.xml", "<SpeechEvents><SpeechEvent Name=\"Empire_Intro\"><Files>INTRO.MP3</Files></SpeechEvent></SpeechEvents>\n");
    write_file(x / "Audio.xml", "<Audio/>\n");
}

terrain::MapData battle_map() {
    terrain::MapData m = space_map();
    const auto place = [&m](const char* type, float x, float yaw) {
        terrain::ObjectPlacement p;
        p.type_crc = name_crc(type);
        p.owner = 2;
        p.position[0] = x;
        p.rotation_deg[2] = yaw;
        m.objects.push_back(p);
    };
    place("Defending Forces Position", 500.0f, 180.0f);
    place("Attacker Entry Position", -500.0f, 0.0f);
    return m;
}

// Main's side of a battle: a host with its own copy of the audio data, and how often it started each event.
struct Listener {
    game::GameData data;
    game::GameAudioHost host;
    size_t read = 0;
    std::map<std::string, uint32_t> starts;

    uint32_t heard(const std::string& event) const {
        const auto it = starts.find(event);
        return it != starts.end() ? it->second : 0;
    }

    explicit Listener(const Data& d) {
        data.files = std::make_unique<DirectoryProvider>(path_to_utf8(d.root));
        std::string err;
        CHECK(host.init(data, game::AudioBackendKind::Null, 7, &err));
        host.begin_battle({"Empire", "Underworld", "Neutral"});
    }
    void count() {
        const auto& log = host.system()->log();
        if (log.size() < read) read = 0;
        for (; read < log.size(); ++read)
            if (log[read].op == audio::LogOp::SfxStart) ++starts[log[read].event];
    }
};

// What the battle itself did, read straight from its state: the numbers the sounds must match.
struct Expected {
    uint32_t hardpoint_shots = 0, ship_shots = 0, late_shots_cut = 0;
    uint32_t arrivals[2] = {0, 0}, departures = 0, activations = 0, shields_down = 0, shields_up = 0;
};

void test_battle_logs_to_playback(const Data& d) {
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2027;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    const uint32_t frigate = type_of(d, "S10_Frigate"), corvette = type_of(d, "S10_Corvette");
    galactic::GalacticSetup setup = make_setup(d, false);
    setup.forces = {{0, 1, frigate}, {0, 1, corvette}, {1, 2, frigate}, {1, 2, corvette}};
    galactic::GalacticSim* gs = host.start_galactic(d.rules, setup);
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Space_B") return false;
                                m = battle_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    for (const uint32_t f : gs->fleets_at(2, kUnderworld)) CHECK(gs->move_fleet(kUnderworld, f, 1) == commands::RejectReason::None);

    Listener now(d), late(d);
    game::BattleAudioCapture capture;
    game::OrderedBattleAudioStream stream(100000);
    std::vector<game::AudioCueTraceEntry> now_trace, late_trace;
    capture.begin(now.host.battle_rules(), {"Empire", "Underworld", "Neutral"});

    Expected want;
    game::BattleAudioCaptureInput input;
    input.local_player = kEmpire;
    uint32_t serial = 0;
    std::map<objects::ObjectId, bool> shield_up;
    std::set<uint32_t> appearance_frames, late_fire_frames;
    uint32_t battle_ticks = 0;
    bool ordered = false, retreat_asked = false;
    SimRng drop_rng(99);
    for (uint32_t t = 0; t < 6000; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (battle_ticks > 0) break;
            continue;
        }
        ++battle_ticks;
        const LiveBattleReadView view(*b);
        const objects::ObjectStore& st = tm->primary();
        for (size_t i = 0; i < view.projectile_count(); ++i) {
            const auto p = view.projectile(i);
            if (p.serial <= serial) continue;
            const objects::ObjectHandle shooter = st.find(p.shooter);
            if (!st.exists(shooter)) continue;
            if (st.type(shooter) == corvette) {
                ++want.ship_shots;
                CHECK(p.spawn_frame == view.frame() + kAppearanceDelay);
                appearance_frames.insert(p.spawn_frame);
            } else {
                ++want.hardpoint_shots;
            }
        }
        for (size_t i = 0; i < view.projectile_count(); ++i) serial = std::max(serial, view.projectile(i).serial);
        for (size_t i = 0; i < view.combat_unit_count(); ++i) {
            const objects::ObjectId id = view.combat_unit_at(i);
            const objects::ObjectHandle h = st.find(id);
            if (!st.alive(h) || d.types.get_string(st.type(h), "SFXEvent_Shields_Go_Down").empty()) continue;
            const bool up = view.shield_fraction(id) > 0.0f;
            const auto [it, fresh] = shield_up.try_emplace(id, up);
            if (!fresh && it->second != up) ++(up ? want.shields_up : want.shields_down);
            it->second = up;
        }

        game::BattleAudioTickBatch batch = capture.tick(view, st, d.types, input);
        for (const game::BattleAudioCue& c : batch.cues)
            if (c.call == game::BattleAudioCue::Call::WeaponFire && c.event == "Ship_Fire") late_fire_frames.insert(view.frame());
        game::BattleAudioPlayer::play_batch(now.host, batch, d.types, &now_trace);
        now.count();
        // The same frame again (the dedicated thread publishes while paused): no sound, no audio tick.
        const game::BattleAudioTickBatch again = capture.tick(view, st, d.types, input);
        CHECK(again.cue_count() == 0 && !again.advance_sim_tick && again.objects.size() == batch.objects.size());
        stream.publish(std::move(batch));

        if (!ordered && view.frame() >= 60) {  // each side calls a frigate in; the local player's frigate uses its ability
            ordered = true;
            for (const int32_t player : {kEmpire, kUnderworld}) {
                objects::ObjectId reserve = objects::kNoObjectId;
                CHECK(b->add_built_reserve(player, frigate, reserve));
                const bool script = player == kEmpire;  // no unit of this data clears the fog for the human's own drop
                CHECK(b->order_reinforce(*tm, static_cast<uint8_t>(player), reserve, player == kEmpire ? 900.0f : -900.0f, 900.0f, drop_rng,
                                         script) == commands::RejectReason::None);
            }
            commands::EventData ev(commands::EventType::SetUnitAbilityMode);
            std::vector<uint32_t> ids;
            for (const objects::ObjectHandle h : st.owned_by(kEmpire))
                if (st.alive(h) && st.type(h) == frigate) ids.push_back(static_cast<uint32_t>(st.id(h)));
            CHECK(!ids.empty());
            ev.set("ability", tactical::abilities::kForceSight).set("on", 1).set_ids("units", ids);
            CHECK(host.execute_direct(kEmpire, commands::CommandSource::Player, ev) == commands::RejectReason::None);
        }
        if (!retreat_asked && view.frame() >= 300 && b->retreat_block(kEmpire) == 0) retreat_asked = b->request_retreat(kEmpire);
        want.arrivals[0] = want.arrivals[1] = want.departures = 0;
        for (const auto& e : b->records().hyperspace_sfx()) {
            if (e.kind == BattleRecords::HyperspaceSfx::Kind::Arrive) ++want.arrivals[e.owner == kEmpire ? 0 : 1];
            else ++want.departures;
        }
        if (!view.ability_activations().empty()) want.activations = view.ability_activations().back().serial;  // counted from 1
    }
    // The dedicated thread's main side, far behind: every batch after the battle is gone, a few frames' worth at a time.
    game::BattleAudioCursor cursor;
    uint32_t played = 0;
    while (played < battle_ticks) {
        const uint32_t n = cursor.play_up_to(stream, cursor.consumed_cursor() + 7, late.host, d.types, &late_trace);
        if (n == 0) break;
        played += n;
        late.count();
    }
    CHECK(played == battle_ticks);

    std::printf("  battle %u ticks: shots %u + %u, arrivals %u / %u, departures %u, activations %u, shields down %u up %u\n", battle_ticks,
                want.hardpoint_shots, want.ship_shots, want.arrivals[0], want.arrivals[1], want.departures, want.activations, want.shields_down,
                want.shields_up);
    for (const Listener* l : {&now, &late}) {
        std::printf("  heard %s:", l == &now ? "at once" : "late");
        for (const auto& [event, n] : l->starts) std::printf(" %s %u", event.c_str(), n);
        std::printf("\n");
    }
    CHECK(want.hardpoint_shots > 0 && want.ship_shots > 0 && want.arrivals[0] > 0 && want.arrivals[1] > 0 && want.departures > 0 && want.activations > 0 &&
          want.shields_down > 0 && want.shields_up > 0);
    CHECK(now.heard("Laser_Fire") == want.hardpoint_shots);
    // A late shot sounds on the frame it appears, and not at all when it was taken away before that.
    CHECK(now.heard("Ship_Fire") > 0 && now.heard("Ship_Fire") <= want.ship_shots);
    CHECK(!late_fire_frames.empty() && std::includes(appearance_frames.begin(), appearance_frames.end(), late_fire_frames.begin(), late_fire_frames.end()));
    CHECK(now.heard("Empire_Arrive") == want.arrivals[0] && now.heard("Underworld_Arrive") == want.arrivals[1]);
    CHECK(now.heard("Frigate_Jump") + now.heard("Empire_Exit") == want.departures);
    CHECK(now.heard("Force_Sight_On") == want.activations);
    CHECK(now.heard("Shields_Down") == want.shields_down && now.heard("Shields_Up") == want.shields_up);
    CHECK(now.host.stats().fires == now.heard("Laser_Fire") + now.heard("Ship_Fire"));
    // Played at once or long after: the same cues, the same sounds.
    CHECK(now_trace == late_trace);
    CHECK(now.starts == late.starts);
}

// #2248: a planet's defender hears the intro once, 10 s in, and the attacker's superweapon starts the shot with the frame and
// the places it had when it fired. The notices are read at once, as inline play does, and long after the battle, as the main
// thread may when the simulation has its own.
void test_battle_notices_to_presentation(const Data& d) {
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 7;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    const uint32_t frigate = type_of(d, "S10_Frigate");
    galactic::GalacticSetup setup = make_setup(d, false);
    setup.forces = {{0, 1, frigate}, {0, 1, frigate}, {1, 2, frigate}, {1, 2, type_of(d, "S10_Death_Star")}};
    galactic::GalacticSim* gs = host.start_galactic(d.rules, setup);
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    const Vec3 planet{0.0f, 3000.0f, 100.0f}, station{250.0f, -400.0f, 0.0f};
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [&](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Space_B") return false;
                                m = battle_map();
                                for (const auto& [type, at] : {std::pair{"S10_PLANET_PROP", planet}, {"SPACE STATION POSITION", station}}) {
                                    terrain::ObjectPlacement p;
                                    p.type_crc = name_crc(type);
                                    p.owner = 2;
                                    p.position[0] = at.x;
                                    p.position[1] = at.y;
                                    p.position[2] = at.z;
                                    m.objects.push_back(p);
                                }
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    for (const uint32_t f : gs->fleets_at(2, kUnderworld)) CHECK(gs->move_fleet(kUnderworld, f, 1) == commands::RejectReason::None);

    Listener main_side(d);
    game::BattleAudioCapture audio;
    audio.begin(main_side.host.battle_rules(), {"Empire", "Underworld", "Neutral"});
    game::BattleObservers observers;
    game::OrderedBattleNoticeStream stream(100000), late_stream(100000);
    game::BattleNoticeCursor cursor, late_cursor;
    std::vector<game::BattleNotice> shown, shown_late;
    uint32_t battle_ticks = 0;
    uint64_t intro_tick = 0, fire_tick = 0;
    for (uint32_t t = 0; t < 3000 && battle_ticks < 400; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (battle_ticks > 0) break;
            continue;
        }
        ++battle_ticks;
        const LiveBattleReadView view(*b);
        for (const auto& e : b->records().special_weapon_events())
            if (e.kind == tactical::abilities::SwEventKind::TswFiring) fire_tick = host.frame();
        if (view.frame() == 300) intro_tick = host.frame();
        game::BattleNoticeCaptureInput input;
        input.tick = host.frame();
        input.local_player = kEmpire;
        input.shot_z_adjust = [](objects::TypeIndex) { return 6.0f; };
        input.galaxy = gs;
        input.faction = audio.faction(kEmpire);
        const game::BattleNoticeTickBatch batch = game::capture_battle_notices_tick(view, tm->primary(), observers, input);
        CHECK(game::capture_battle_notices_tick(view, tm->primary(), observers, input).notices.empty());  // paused: the frame again
        uint64_t at = 0;
        stream.publish(batch, &at);
        cursor.consume(stream, at, [&](const game::BattleNotice& n) { shown.push_back(n); });
        late_stream.publish(batch);
        if (view.frame() == 30) CHECK(view.first_tsw() != objects::kNoObjectId && b->tsw_fire(view.first_tsw()));
    }
    late_cursor.consume(late_stream, late_stream.committed_cursor(), [&](const game::BattleNotice& n) { shown_late.push_back(n); });
    CHECK(shown == shown_late);

    uint32_t intros = 0, shots = 0;
    for (const game::BattleNotice& n : shown_late) {
        if (n.kind == game::BattleNoticeKind::IntroCue) {
            ++intros;
            CHECK(n.tick == intro_tick && n.speech_event == "Empire_Intro" && n.advisor_movie == "Empire_Advisor");
            const uint64_t before = main_side.host.stats().speech;
            CHECK(!main_side.host.say_intro(n.speech_event, true) && main_side.host.stats().speech == before);  // a cinematic camera
            CHECK(main_side.host.say_intro(n.speech_event, false) && main_side.host.stats().speech == before + 1);
            CHECK(!main_side.host.say_intro(n.speech_event, false));  // a line is queued already
        }
        if (n.kind == game::BattleNoticeKind::SuperweaponCamera && n.tsw_cue.kind == game::TswCue::Kind::Firing) {
            ++shots;
            CHECK(fire_tick != 0 && n.tick == fire_tick);
            const auto in = game::tsw_shot_inputs(n.tsw_cue);
            CHECK(in && in->have_station && in->dummy_position.y == planet.y && in->dummy_position.z == planet.z &&
                  in->station_position.x == station.x && in->station_position.y == station.y);
            if (!in) continue;
            game::TswFiringShot shot;
            shot.begin(*in, static_cast<uint32_t>(n.tick), 0, 0);
            CHECK(shot.active() && shot.clock(static_cast<uint32_t>(host.frame())) == static_cast<int32_t>(host.frame() - fire_tick));
        }
    }
    std::printf("  notices: battle %u ticks, intro at %llu, superweapon fired at %llu\n", battle_ticks, static_cast<unsigned long long>(intro_tick),
                static_cast<unsigned long long>(fire_tick));
    CHECK(intros == 1 && shots == 1);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_game_battle_audio_tests") {
    g_temp_prefix = "alamo_game_battle_audio_tests";
    WorldPatches patches;
    patches.types = sound_types;
    patches.hardpoints = sound_hardpoints;
    patches.factions = sound_factions;
    patches.data_extra = sound_files;
    const std::unique_ptr<Data> d = make_data({}, patches);
    test_battle_logs_to_playback(*d);
    test_battle_notices_to_presentation(*d);
    d->files.reset();
    std::error_code ec;
    fs::remove_all(d->root, ec);
    std::printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
