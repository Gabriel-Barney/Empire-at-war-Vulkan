// #1929: Synthetic unit tests for save_checkpoint core, presentation patching, detached CRC
// snapshot/commit ordering, and inline vs checkpoint continuation determinism (data-free).
#include "alamo/core/log.hpp"
#include "alamo/core/diagnostics.hpp"
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "alamo/core/bytes.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/log.hpp"
#include "alamo/core/save_file.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/recovery_save.hpp"
#include "alamo/game/save_checkpoint.hpp"
#include "alamo/game/save_games.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/test/galactic_dummies.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
namespace fs = std::filesystem;
using ::alamo::test::g_fail;
using ::alamo::test::write_file;

namespace {

const char* kTypes = R"(<GS>
 <Planet Name="GS_Planet"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain><Planet_Credit_Value>10</Planet_Credit_Value></Planet>
 <SpaceUnit Name="GS_Frigate"><Victory_Relevant>Yes</Victory_Relevant>
  <Tactical_Health>900</Tactical_Health><Max_Speed>3.0</Max_Speed><Max_Rate_Of_Turn>2.0</Max_Rate_Of_Turn>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><AI_Combat_Power>1000</AI_Combat_Power>
  <CategoryMask>Frigate</CategoryMask><Population_Value>2</Population_Value><Armor_Type>Armor_Ship</Armor_Type>
  <Behavior>SELECTABLE</Behavior><SpaceBehavior>STARSHIP_LOCOMOTOR, REVEAL</SpaceBehavior>
  <Space_FOW_Reveal_Range>800</Space_FOW_Reveal_Range></SpaceUnit>
</GS>
)";

const char* kFactions = R"(<Factions>
 <Faction Name="Empire"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicEmpire</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap></Faction>
</Factions>
)";

struct Fixture {
    fs::path root;
    game::GameData data;
    game::SessionSpec spec;
    bool ok = false;

    Fixture() {
        root = fs::temp_directory_path() / "alamo_save_checkpoint_test";
        std::error_code ec;
        remove_all_long(root, ec);
        const fs::path x = root / "Data/XML";
        write_file(x / "GameObjectFiles.xml", "<GameObjectFiles><File>GSTypes.xml</File></GameObjectFiles>\n");
        write_file(x / "GSTypes.xml", ::alamo::test::with_galactic_dummies(kTypes));
        write_file(x / "HardPointDataFiles.xml", "<Hard_Point_Files></Hard_Point_Files>\n");
        write_file(x / "FactionFiles.xml", "<FactionFiles><File>GSFactions.xml</File></FactionFiles>\n");
        write_file(x / "GSFactions.xml", kFactions);
        write_file(x / "TradeRouteFiles.xml", "<TradeRouteFiles></TradeRouteFiles>\n");
        write_file(x / "CampaignFiles.xml", "<CampaignFiles><File>GSCampaigns.xml</File></CampaignFiles>\n");
        write_file(x / "GSCampaigns.xml",
                   "<Campaigns><Campaign Name=\"GC_CP\"><Locations>GS_Planet</Locations>"
                   "<Is_Listed>Yes</Is_Listed><Starting_Active_Player>Empire</Starting_Active_Player>"
                   "<Starting_Credits>Empire, 1000</Starting_Credits>"
                   "<Starting_Forces>Empire, GS_Planet, GS_Frigate</Starting_Forces>"
                   "</Campaign></Campaigns>\n");
        write_file(x / "GameConstants.xml",
                   "<GameConstants><Damage_Types>Damage_Default</Damage_Types>"
                   "<Armor_Types>Armor_Default, Armor_Ship</Armor_Types></GameConstants>\n");
        std::string err;
        ok = game::load_game_data_dir(path_to_utf8(root), data, &err);
        spec.kind = game::SessionKind::Campaign;
        spec.campaign = "GC_CP";
        spec.seed = 77;
    }

    ~Fixture() {
        std::error_code ec;
        remove_all_long(root, ec);
    }
};

struct DecodedGameChunk {
    uint32_t version = 0;
    bool paused = false;
    bool pause_pending = false;
    bool invaded = false;
    bool choice_sent = false;
    uint64_t events_seen = 0;
    std::vector<uint8_t> presentation;
    bool banner_sent = false;
    bool build_tab_space = false;
    std::vector<uint8_t> overlay;
    bool ok = false;
};

DecodedGameChunk decode_game_chunk(const SaveFile& sf) {
    DecodedGameChunk out;
    const SaveChunk* c = sf.find("game");
    if (!c) return out;
    ByteReader r(c->data);
    out.version = r.u32();
    out.paused = r.boolean();
    out.pause_pending = r.boolean();
    out.invaded = r.boolean();
    out.choice_sent = r.boolean();
    out.events_seen = r.u64();
    if (!get_section(r, [&](ByteReader& s) {
            const std::span<const uint8_t> b = s.raw(s.remaining());
            out.presentation.assign(b.begin(), b.end());
            return true;
        }))
        return out;
    out.banner_sent = r.boolean();
    out.build_tab_space = r.boolean();
    if (!get_section(r, [&](ByteReader& s) {
            const std::span<const uint8_t> b = s.raw(s.remaining());
            out.overlay.assign(b.begin(), b.end());
            return true;
        }))
        return out;
    out.ok = r.ok() && r.done();
    return out;
}

CrcLog records_from(const CrcLog& log, uint64_t tick) {
    CrcLog out;
    out.systems = log.systems;
    out.parity_parts = log.parity_parts;
    for (const CrcRecord& r : log.records)
        if (r.tick >= tick) out.records.push_back(r);
    return out;
}

void test_patch_game_chunk_preserves_sim_fields_and_round_trips(const Fixture& f) {
    // 1. Direct wire-level check: all 6 sim fields non-default must survive patching verbatim.
    SaveFile sf;
    ByteWriter w;
    w.u32(6u);
    w.boolean(true).boolean(true).boolean(true).boolean(true);  // paused, pause_pending, invaded, choice_sent
    w.u64(42u);                                                 // events_seen
    const std::vector<uint8_t> pres0 = {0x11, 0x22, 0x33};
    put_section(w, [&](ByteWriter& s) { s.raw(pres0); });
    w.boolean(true);   // banner_sent
    w.boolean(false);  // build_tab_space
    const std::vector<uint8_t> ov0 = {0xAA, 0xBB};
    put_section(w, [&](ByteWriter& s) { s.raw(ov0); });
    sf.add("game", 1u, w);

    // Patch ONLY overlay (paused fade update); presentation and build_tab_space stay untouched.
    game::GamePresentationSaveData patch1;
    patch1.overlay = {0xDE, 0xAD, 0xBE, 0xEF};
    patch1.has_overlay = true;
    std::string err;
    CHECK(game::patch_game_chunk_presentation(sf, patch1, &err));
    const DecodedGameChunk d1 = decode_game_chunk(sf);
    CHECK(d1.ok && d1.version == 6u);
    CHECK(d1.paused && d1.pause_pending && d1.invaded && d1.choice_sent && d1.events_seen == 42u && d1.banner_sent);
    CHECK(d1.presentation == pres0 && !d1.build_tab_space && d1.overlay == patch1.overlay);

    // Patch presentation, build_tab_space=true, and clear overlay to empty bytes (fade finished).
    game::GamePresentationSaveData patch2;
    patch2.presentation = {0x44, 0x55};
    patch2.has_presentation = true;
    patch2.build_tab_space = true;
    patch2.overlay.clear();
    patch2.has_overlay = true;
    CHECK(game::patch_game_chunk_presentation(sf, patch2, &err));
    const DecodedGameChunk d2 = decode_game_chunk(sf);
    CHECK(d2.ok && d2.version == 6u);
    CHECK(d2.paused && d2.pause_pending && d2.invaded && d2.choice_sent && d2.events_seen == 42u && d2.banner_sent);
    CHECK(d2.presentation == patch2.presentation && d2.build_tab_space && d2.overlay.empty());

    // Error paths: missing chunk and unsupported version.
    SaveFile empty_sf;
    err.clear();
    CHECK(!game::patch_game_chunk_presentation(empty_sf, patch1, &err) && !err.empty());
    SaveFile bad_ver;
    ByteWriter bw;
    bw.u32(4u);
    bad_ver.add("game", 1u, bw);
    err.clear();
    CHECK(!game::patch_game_chunk_presentation(bad_ver, patch1, &err) && !err.empty());

    // 2. Round-trip through GameSession::start_from_save() including paused fade update after check_save().
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    game::GameSession s(f.data, js, f.spec);
    const std::vector<uint8_t> pres_initial = {0x01, 0x02, 0x03};
    const std::vector<uint8_t> overlay_initial = {0x09, 0x08};
    s.set_presentation_writer([&](ByteWriter& pw) { pw.raw(pres_initial); });
    s.set_build_tab_source([]() { return false; });
    s.set_overlay_writer([&](ByteWriter& ow) { ow.raw(overlay_initial); });
    std::vector<std::string> diag;
    CHECK(s.start(&diag));
    for (int i = 0; i < 3; ++i) CHECK(s.tick());
    const auto grant = game::cheat_event(true, "credits", "1000");
    CHECK(grant && s.submit(*grant).ok());
    for (int i = 0; i < 2; ++i) CHECK(s.tick());
    CHECK(s.port_stats().cheated);
    const bool pause_submitted = s.set_paused(true);
    if (pause_submitted) {
        CHECK(s.tick());
        CHECK(s.paused());
    }

    // Check save caches the initial presentation state, then paused presentation advances before checkpoint write.
    CHECK(s.check_save().empty());
    game::SaveCheckpointRequest req;
    req.request_id = 11;
    req.session_generation = 2;
    req.mode_instance = 1;
    req.name = "roundtrip";
    req.title = "Roundtrip Save";
    req.saved_at = 1700000000;
    req.dir = path_to_utf8(f.root / "saves_rt");
    game::SaveCheckpointResult cp = game::capture_save_checkpoint(s, req);
    CHECK(cp.ok && !cp.refused && cp.has_pending_crc && cp.save_tick == s.host().frame());

    game::GamePresentationSaveData post_check_pres;
    post_check_pres.presentation = {0x10, 0x20, 0x30, 0x40};
    post_check_pres.has_presentation = true;
    post_check_pres.build_tab_space = true;
    post_check_pres.overlay = {0xCC, 0xDD};
    post_check_pres.has_overlay = true;
    std::string written_path;
    err.clear();
    CHECK(game::write_checkpoint_file(cp, post_check_pres, req.dir, req.name, &written_path, &err));
    CHECK(!written_path.empty());

    SaveFile loaded_sf;
    CHECK(game::read_save_file(written_path, loaded_sf, &err));
    game::SessionSpec loaded_spec;
    CHECK(game::GameSession::spec_from_save(loaded_sf, loaded_spec, &err));
    game::GameSession restored(f.data, js, loaded_spec);
    CHECK(restored.start_from_save(loaded_sf, &err));
    CHECK(restored.port_stats().cheated);
    CHECK(alamo::log::current_tick() == cp.save_tick);
    std::string report(alamo::diagnostics::kSnapshotBytes, '\0');
    report.resize(alamo::diagnostics::copy_snapshot(std::span(report).first<alamo::diagnostics::kSnapshotBytes>()));
    CHECK(report.find("seed: 77\nmode: galactic\nmap: GC_CP\n") != std::string::npos);
    CHECK(report.find("cheated: yes") != std::string::npos);
    if (pause_submitted) CHECK(restored.paused());
    const auto got_pres = restored.take_loaded_presentation();
    const auto got_overlay = restored.take_loaded_overlay();
    CHECK(got_pres.has_value() && *got_pres == post_check_pres.presentation);
    CHECK(restored.loaded_build_tab_space());
    CHECK(got_overlay.has_value() && *got_overlay == post_check_pres.overlay);
    if (restored.paused()) CHECK(restored.set_paused(false));
    CHECK(restored.tick());
    CHECK(alamo::log::current_tick() == cp.save_tick + 1);
}

void test_detached_crc_snapshot_and_conditional_commit(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    game::GameSession s(f.data, js, f.spec);
    std::vector<std::string> diag;
    CHECK(s.start(&diag));
    s.host().set_crc_cadence(10u, 0u);  // checkpoint every 10 ticks so off-checkpoint saves exercise log.keep

    for (int i = 0; i < 3; ++i) CHECK(s.tick());
    CHECK(s.host().frame() == 3u);
    CHECK(s.host().crc_log().records.size() == 1u && s.host().crc_log().records.front().tick == 0u);
    CHECK(s.host().crc_log().keep.empty());

    // capture_save_checkpoint adds ZERO records to CrcLog.
    game::SaveCheckpointRequest req;
    req.request_id = 1;
    req.session_generation = 1;
    req.mode_instance = 1;
    req.name = "slot_a";
    req.title = "Slot A";
    req.saved_at = 1700000100;
    req.dir = path_to_utf8(f.root / "saves_crc");
    game::SaveCheckpointResult cp = game::capture_save_checkpoint(s, req);
    CHECK(cp.ok && cp.has_pending_crc && cp.save_tick == 3u && cp.pending_crc.tick == 3u);
    CHECK(s.host().crc_log().records.size() == 1u);
    CHECK(s.host().crc_log().keep.empty());

    // Failed write_checkpoint_file (bad dir blocking create_directories + empty name) commits ZERO records.
    const fs::path blocker_file = f.root / "not_a_dir";
    write_file(blocker_file, "x");
    const game::GamePresentationSaveData empty_pres;
    std::string err;
    CHECK(!game::write_checkpoint_file(cp, empty_pres, path_to_utf8(blocker_file), "slot_a", nullptr, &err) && !err.empty());
    err.clear();
    CHECK(!game::write_checkpoint_file(cp, empty_pres, req.dir, "", nullptr, &err) && !err.empty());
    CHECK(s.host().crc_log().records.size() == 1u && s.host().crc_log().keep.empty());

    // Successful write + commit_saved_crc adds exactly 1 record at save_tick (3) and records keep = {3}.
    std::string path_a;
    err.clear();
    CHECK(game::write_checkpoint_file(cp, empty_pres, req.dir, req.name, &path_a, &err));
    s.commit_saved_crc(cp.pending_crc);
    CHECK(s.host().crc_log().records.size() == 2u);
    CHECK(s.host().crc_log().records[0].tick == 0u && s.host().crc_log().records[1].tick == 3u);
    CHECK(s.host().crc_log().keep == (std::vector<uint64_t>{3u}));

    // Second save on the SAME tick (3) commits NO duplicate record and NO duplicate keep entry.
    req.request_id = 2;
    req.name = "slot_b";
    game::SaveCheckpointResult cp2 = game::capture_save_checkpoint(s, req);
    CHECK(cp2.ok && cp2.has_pending_crc && cp2.save_tick == 3u);
    CHECK(game::write_checkpoint_file(cp2, empty_pres, req.dir, req.name, nullptr, &err));
    s.commit_saved_crc(cp2.pending_crc);
    CHECK(s.host().crc_log().records.size() == 2u);
    CHECK(s.host().crc_log().keep == (std::vector<uint64_t>{3u}));

    // Late commit AFTER the session has continued ticking to save_tick + 5 (5 -> 10):
    // inserts in ascending tick order and preserves sorted deduplicated log.keep.
    CHECK(s.tick());  // frame 4
    CHECK(s.tick());  // frame 5
    req.request_id = 3;
    req.name = "slot_late";
    game::SaveCheckpointResult cp5 = game::capture_save_checkpoint(s, req);
    CHECK(cp5.ok && cp5.has_pending_crc && cp5.save_tick == 5u);
    CHECK(s.host().crc_log().records.size() == 2u);  // still [0, 3]

    for (int i = 0; i < 5; ++i) CHECK(s.tick());  // advance to frame 10 (checkpoint recorded at 10)
    CHECK(s.host().frame() == 10u);
    CHECK(s.host().crc_log().records.size() == 3u);  // [0, 3, 10]

    CHECK(game::write_checkpoint_file(cp5, empty_pres, req.dir, req.name, nullptr, &err));
    s.commit_saved_crc(cp5.pending_crc);
    const CrcLog& log = s.host().crc_log();
    CHECK(log.records.size() == 4u);
    if (log.records.size() == 4u) {
        CHECK(log.records[0].tick == 0u && log.records[1].tick == 3u && log.records[2].tick == 5u && log.records[3].tick == 10u);
    }
    CHECK(log.keep == (std::vector<uint64_t>{3u, 5u}));
    CrcLog parsed;
    CHECK(CrcLog::parse(log.to_text(), parsed, &err));

    // Ring eviction guard: committing a tick older than the evicted ring front is a clean no-op.
    game::GameSession ring_s(f.data, js, f.spec);
    CHECK(ring_s.start(&diag));
    ring_s.host().set_crc_cadence(1u, 3u);
    CHECK(ring_s.tick());  // frame 1
    const CrcRecord old_rec = ring_s.snapshot_crc_record();
    CHECK(old_rec.tick == 1u);
    for (int i = 0; i < 8; ++i) CHECK(ring_s.tick());  // triggers ring trim (size > 6 -> shrinks to 3)
    const uint64_t front_before = ring_s.host().crc_log().records.front().tick;
    const size_t count_before = ring_s.host().crc_log().records.size();
    CHECK(front_before > old_rec.tick);
    ring_s.commit_saved_crc(old_rec);
    CHECK(ring_s.host().crc_log().records.size() == count_before);
    CHECK(ring_s.host().crc_log().records.front().tick == front_before);
}

void test_inline_vs_checkpoint_continuation_bit_identical(const Fixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    constexpr uint64_t kSaveTick = 6u;
    constexpr uint64_t kContinueTicks = 10u;

    const std::vector<uint8_t> pres_a = {0x31, 0x32, 0x33};
    const std::vector<uint8_t> overlay_a = {0x71, 0x72};
    const std::vector<uint8_t> overlay_b = {0x81, 0x82, 0x83};  // paused fade update on second save at tick T

    // Run A: inline save_game path (repeated save on tick T with fade update), then continue T+10.
    game::GameSession inline_s(f.data, js, f.spec);
    std::vector<uint8_t> inline_overlay = overlay_a;
    inline_s.set_presentation_writer([&](ByteWriter& pw) { pw.raw(pres_a); });
    inline_s.set_build_tab_source([]() { return true; });
    inline_s.set_overlay_writer([&](ByteWriter& ow) { ow.raw(inline_overlay); });
    std::vector<std::string> diag;
    CHECK(inline_s.start(&diag));
    for (uint64_t i = 0; i < kSaveTick; ++i) CHECK(inline_s.tick());

    const std::string inline_dir = path_to_utf8(f.root / "saves_inline");
    std::string inline_path1, inline_path2, err;
    CHECK(game::save_game(inline_s, inline_dir, "slot1", "Inline 1", 1700000200, &inline_path1, &err));
    inline_overlay = overlay_b;  // fade progressed on same tick T
    CHECK(game::save_game(inline_s, inline_dir, "slot2", "Inline 2", 1700000201, &inline_path2, &err));
    for (uint64_t i = 0; i < kContinueTicks; ++i) CHECK(inline_s.tick());

    // Run B: detached checkpoint save path (repeated save on tick T with fade update), then continue T+10.
    game::GameSession cp_s(f.data, js, f.spec);
    CHECK(cp_s.start(&diag));
    for (uint64_t i = 0; i < kSaveTick; ++i) CHECK(cp_s.tick());

    const std::string cp_dir = path_to_utf8(f.root / "saves_cp");
    game::SaveCheckpointRequest req1;
    req1.request_id = 10;
    req1.session_generation = 1;
    req1.mode_instance = 1;
    req1.name = "slot1";
    req1.title = "Checkpoint 1";
    req1.saved_at = 1700000200;
    req1.dir = cp_dir;
    game::SaveCheckpointResult cp1 = game::capture_save_checkpoint(cp_s, req1);
    CHECK(cp1.ok && cp1.has_pending_crc && cp1.save_tick == kSaveTick);
    game::GamePresentationSaveData pres_data1;
    pres_data1.presentation = pres_a;
    pres_data1.has_presentation = true;
    pres_data1.build_tab_space = true;
    pres_data1.overlay = overlay_a;
    pres_data1.has_overlay = true;
    std::string cp_path1;
    CHECK(game::write_checkpoint_file(cp1, pres_data1, cp_dir, req1.name, &cp_path1, &err));
    cp_s.commit_saved_crc(cp1.pending_crc);

    game::SaveCheckpointRequest req2 = req1;
    req2.request_id = 11;
    req2.name = "slot2";
    req2.title = "Checkpoint 2";
    req2.saved_at = 1700000201;
    game::SaveCheckpointResult cp2 = game::capture_save_checkpoint(cp_s, req2);
    CHECK(cp2.ok && cp2.has_pending_crc && cp2.save_tick == kSaveTick);
    game::GamePresentationSaveData pres_data2 = pres_data1;
    pres_data2.overlay = overlay_b;
    std::string cp_path2;
    CHECK(game::write_checkpoint_file(cp2, pres_data2, cp_dir, req2.name, &cp_path2, &err));
    cp_s.commit_saved_crc(cp2.pending_crc);

    for (uint64_t i = 0; i < kContinueTicks; ++i) CHECK(cp_s.tick());

    // Run C: restore from checkpoint slot2 and continue T+10.
    std::unique_ptr<game::GameSession> restored = game::load_game(f.data, js, cp_path2, &err);
    CHECK(restored != nullptr);
    if (!restored) return;
    const auto got_pres = restored->take_loaded_presentation();
    const auto got_ov = restored->take_loaded_overlay();
    CHECK(got_pres.has_value() && *got_pres == pres_a);
    CHECK(restored->loaded_build_tab_space());
    CHECK(got_ov.has_value() && *got_ov == overlay_b);
    for (uint64_t i = 0; i < kContinueTicks; ++i) CHECK(restored->tick());

    // Compare full logs (inline vs checkpoint) and continuation logs (T..T+10 vs restored).
    const CrcDivergence d_ab = first_divergence(inline_s.host().crc_log(), cp_s.host().crc_log());
    CHECK(!d_ab.diverged);
    const CrcDivergence d_ac = first_divergence(records_from(inline_s.host().crc_log(), kSaveTick), restored->host().crc_log());
    CHECK(!d_ac.diverged);
    const CrcDivergence d_bc = first_divergence(records_from(cp_s.host().crc_log(), kSaveTick), restored->host().crc_log());
    CHECK(!d_bc.diverged);
}

// #1963 the save written when the GPU device is lost: a slot of its own that never replaces a save, a normal save of the
// tick it was taken at (it loads and goes on like a save the player made there), and the manual save's refusals.
void test_recovery_save(const Fixture& f) {
    constexpr int64_t kNow = 1700000300;
    const std::string dir = path_to_utf8(f.root / "saves_recovery");
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    game::GameSession s(f.data, js, f.spec);
    CHECK(!game::write_recovery_save(s, dir, "Not started", kNow).written);  // no game is running yet
    std::vector<std::string> diag;
    CHECK(s.start(&diag));
    for (int i = 0; i < 5; ++i) CHECK(s.tick());

    const game::RecoverySave first = game::write_recovery_save(s, dir, "Recovery test", kNow);
    CHECK(first.written && first.reason.empty() && first.name.starts_with("Recovery - 2023-11-1"));
    CHECK(first.path == game::save_path(dir, first.name) && game::save_exists(dir, first.name));
    std::string player_path, err;
    CHECK(game::save_game(s, dir, "player", "Player", kNow, &player_path, &err));
    const std::string before = ::alamo::test::read_file(path_from_utf8(first.path));
    const game::RecoverySave second = game::write_recovery_save(s, dir, "Recovery test", kNow);  // within the same minute
    CHECK(second.written && second.name == first.name + " (2)");
    CHECK(::alamo::test::read_file(path_from_utf8(first.path)) == before);
    CHECK(game::list_saves(dir).size() == 3);

    const auto continued = [&](const std::string& path) {
        std::unique_ptr<game::GameSession> loaded = game::load_game(f.data, js, path, &err);
        CHECK(loaded != nullptr);
        if (!loaded) return CrcLog{};
        for (int i = 0; i < 10; ++i) CHECK(loaded->tick());
        return loaded->host().crc_log();
    };
    const CrcLog recovered = continued(first.path), saved = continued(player_path);
    CHECK(recovered.records.size() >= 10 && recovered.records.size() == saved.records.size());
    CHECK(!first_divergence(recovered, saved).diverged);

    const game::RecoverySave homeless = game::write_recovery_save(s, "", "", kNow);
    CHECK(!homeless.written && homeless.reason == "no saved games folder");
    const fs::path blocker = f.root / "recovery_blocker";
    write_file(blocker, "x");
    const game::RecoverySave blocked = game::write_recovery_save(s, path_to_utf8(blocker), "", kNow);
    CHECK(!blocked.written && !blocked.reason.empty());
}

}  // namespace

ALAMO_TEST_MAIN("alamo_game_save_checkpoint_tests") {
    log::set_min_level(log::Level::Error);
    std::printf("alamo_save_checkpoint_tests\n");
    const Fixture f;
    CHECK(f.ok);
    if (f.ok) {
        test_patch_game_chunk_preserves_sim_fields_and_round_trips(f);
        test_detached_crc_snapshot_and_conditional_commit(f);
        test_inline_vs_checkpoint_continuation_bit_identical(f);
        test_recovery_save(f);
    }
    std::printf(g_fail ? "FAILED (%d)\n" : "OK\n", g_fail);
    return g_fail ? 1 : 0;
}
