// alamo_vfs unit tests (no framework; returns non-zero on failure). Builds fake FoC/EaW/mod/
// fallback installs with small V1 MEGs in a temp dir and checks the verified resolution order.
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "alamo/core/compat_issue.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/meg/meg.h"
#include "alamo/vfs/vfs.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

namespace fs = std::filesystem;
using alamo::vfs::Vfs;
using alamo::vfs::VfsConfig;

using ::alamo::test::g_fail;

namespace {

using Files = std::vector<std::pair<std::string, std::string>>;  // name, content

using ::alamo::test::write_file;

void put_u16(std::string& s, uint32_t v) {
    s.push_back(static_cast<char>(v & 0xFFu));
    s.push_back(static_cast<char>((v >> 8) & 0xFFu));
}
void put_u32(std::string& s, uint32_t v) {
    for (int i = 0; i < 4; ++i) s.push_back(static_cast<char>((v >> (8 * i)) & 0xFFu));
}

// Retail-style MEG V1: filename table (insertion order), records sorted by CRC, contiguous data. sorted = false stores
// the records in descending CRC order (a malformed table: meg_unsorted).
void write_meg(const fs::path& p, const Files& files, bool sorted = true) {
    const uint32_t n = static_cast<uint32_t>(files.size());
    std::string head;
    put_u32(head, n);
    put_u32(head, n);
    for (const auto& f : files) {
        put_u16(head, static_cast<uint32_t>(f.first.size()));
        head += f.first;
    }
    struct Rec { uint32_t crc, name_index; };
    std::vector<Rec> recs;
    for (uint32_t i = 0; i < n; ++i) recs.push_back({alamo::meg::name_crc(files[i].first), i});
    std::sort(recs.begin(), recs.end(), [sorted](const Rec& a, const Rec& b) { return sorted ? a.crc < b.crc : a.crc > b.crc; });
    uint32_t offset = static_cast<uint32_t>(head.size()) + 20u * n;
    std::string table, data;
    for (uint32_t i = 0; i < n; ++i) {
        const std::string& payload = files[recs[i].name_index].second;
        put_u32(table, recs[i].crc);
        put_u32(table, i);
        put_u32(table, static_cast<uint32_t>(payload.size()));
        put_u32(table, offset);
        put_u32(table, recs[i].name_index);
        offset += static_cast<uint32_t>(payload.size());
        data += payload;
    }
    write_file(p, head + table + data);
}

std::string read_str(const Vfs& v, std::string_view path) {
    std::vector<uint8_t> buf;
    if (!v.read(path, buf)) return "<missing>";
    return std::string(buf.begin(), buf.end());
}

std::string megafiles(const std::vector<std::string>& entries) {
    std::string s = "<?xml version=\"1.0\"?>\n<Mega_Files>\n  <!-- <File>Data\\Bogus.meg</File> -->\n";
    for (const auto& e : entries) s += "\t<File> " + e + " </File>\n";
    return s + "</Mega_Files>\n";
}

class ReusableBarrier {
public:
    explicit ReusableBarrier(int parties) : parties_(parties) {}
    void arrive_and_wait() {
        std::unique_lock<std::mutex> lk(mu_);
        const uint64_t g = gen_;
        if (++arrived_ == parties_) {
            arrived_ = 0;
            ++gen_;
            cv_.notify_all();
        } else {
            cv_.wait(lk, [&] { return gen_ != g; });
        }
    }

private:
    const int parties_;
    std::mutex mu_;
    std::condition_variable cv_;
    int arrived_ = 0;
    uint64_t gen_ = 0;
};

// Consumer-side per-key first-use cache modelling avoidance, model, particle, and shader consumers.
struct ConsumerCache {
    struct Slot {
        std::once_flag once;
        bool ok = false;
        std::vector<uint8_t> bytes;
        uint64_t hash = 0;
        std::optional<Vfs::Resolution> res;
    };
    std::mutex mu;
    std::map<std::string, std::shared_ptr<Slot>> slots;
    std::atomic<uint32_t> reads{0};

    const Slot& load(const Vfs& vfs, std::string_view path) {
        const std::string key = alamo::normalize_path(path);
        std::shared_ptr<Slot> s;
        {
            std::lock_guard<std::mutex> lk(mu);
            auto& ref = slots[key];
            if (!ref) ref = std::make_shared<Slot>();
            s = ref;
        }
        std::call_once(s->once, [&] {
            reads.fetch_add(1, std::memory_order_relaxed);
            s->res = vfs.resolve(path);
            s->ok = vfs.read(path, s->bytes);
            s->hash = s->ok ? alamo::fnv1a64(s->bytes.data(), s->bytes.size()) : 0u;
        });
        return *s;
    }
};

std::string make_pattern_bytes(char tag, size_t size, uint32_t salt) {
    std::string out(size, '\0');
    for (size_t i = 0; i < size; ++i)
        out[i] = static_cast<char>((static_cast<uint32_t>(tag) + static_cast<uint32_t>(i * 31u + salt)) & 0xFFu);
    return out;
}

// #1919 (09d): Exercise loose files and MEG archives concurrently across realistic consumer roles
// (avoidance model construction, model streaming, particle loading, shader reads) hitting the same
// uncached assets simultaneously, comparing bytes, resolutions, and cache contents against serial execution.
void test_concurrent_realistic_consumers(const fs::path& root_dir) {
    const fs::path R = root_dir / "concurrent_consumers_09d";
    std::error_code ec;
    fs::remove_all(R, ec);
    const fs::path FOC = R / "corruption";
    const fs::path MOD = FOC / "Mods" / "StreamMod";
    const fs::path FB = R / "Fallback";

    write_file(FOC / "StarWarsG.exe", "MZ");
    write_file(FOC / "Data" / "MegaFiles.xml",
               megafiles({"Data\\Models.meg", "Data\\Particles.meg", "Data\\Shaders.meg"}));

    // MEG-backed assets (with Patch.meg overriding Models.meg on one model to exercise MEG precedence).
    const std::string meg_frigate_old = make_pattern_bytes('O', 8192, 11);
    const std::string meg_frigate_new = make_pattern_bytes('F', 12288, 29);
    const std::string meg_cruiser_base = make_pattern_bytes('C', 6144, 41);
    const std::string meg_particle = make_pattern_bytes('P', 4096, 53);
    const std::string meg_shader_fxo = make_pattern_bytes('S', 10240, 67);
    const std::string meg_shared_tex = make_pattern_bytes('T', 9216, 79);

    write_meg(FOC / "Data" / "Models.meg",
              {{"DATA\\ART\\MODELS\\REINF_FRIGATE.ALO", meg_frigate_old},
               {"DATA\\ART\\MODELS\\REINF_CRUISER.ALO", meg_cruiser_base},
               {"DATA\\ART\\TEXTURES\\REINF_SHARED.DDS", meg_shared_tex}});
    write_meg(FOC / "Data" / "Patch.meg", {{"DATA\\ART\\MODELS\\REINF_FRIGATE.ALO", meg_frigate_new}});
    write_meg(FOC / "Data" / "Particles.meg", {{"DATA\\ART\\MODELS\\P_REINF_ENGINE.ALO", meg_particle}});
    write_meg(FOC / "Data" / "Shaders.meg", {{"DATA\\ART\\SHADERS\\REINF_HULL.FXO", meg_shader_fxo}});

    // Loose files across Mod, Base, and Fallback tiers (some overriding MEG entries, some loose-only).
    const std::string loose_cruiser_mod = make_pattern_bytes('L', 14336, 97);
    const std::string loose_particle_base = make_pattern_bytes('B', 5120, 103);
    const std::string loose_shader_fx = make_pattern_bytes('X', 7168, 113);
    const std::string loose_fallback_tex = make_pattern_bytes('K', 3072, 127);

    write_file(MOD / "Data" / "Art" / "Models" / "Reinf_Cruiser.alo", loose_cruiser_mod);
    write_file(FOC / "Data" / "Art" / "Models" / "P_Loose_Spark.alo", loose_particle_base);
    write_file(MOD / "Data" / "Art" / "Shaders" / "Reinf_Hull.fx", loose_shader_fx);
    write_file(FB / "Data" / "Art" / "Textures" / "Reinf_Fallback.dds", loose_fallback_tex);

    const auto u8_path = [](const fs::path& p) {
        const auto s = p.u8string();
        return std::string(reinterpret_cast<const char*>(s.data()), s.size());
    };
    VfsConfig cfg;
    cfg.foc_root = u8_path(FOC);
    cfg.mod_search = {{alamo::vfs::ModSearchEntry::Kind::Path, u8_path(MOD)}};
    cfg.fallback_paths = {u8_path(FB)};
    cfg.eaw_root = std::string();

    const std::vector<std::string> assets = {
        "Data\\Art\\Models\\REINF_FRIGATE.ALO",     // MEG (Patch.meg beats Models.meg)
        "Data\\Art\\Models\\REINF_CRUISER.ALO",     // Loose Mod beats MEG
        "Data\\Art\\Models\\P_REINF_ENGINE.ALO",    // MEG particle
        "Data\\Art\\Models\\P_LOOSE_SPARK.ALO",     // Loose Base particle
        "Data\\Art\\Shaders\\REINF_HULL.FXO",       // MEG shader binary
        "Data\\Art\\Shaders\\REINF_HULL.FX",        // Loose Mod shader source
        "Data\\Art\\Textures\\REINF_SHARED.DDS",    // MEG texture
        "Data\\Art\\Textures\\REINF_FALLBACK.DDS",  // Loose Fallback texture
        "Data\\Art\\Models\\REINF_MISSING.ALO",     // Negative lookup
    };

    // 1. Serial reference execution on a fresh Vfs.
    struct SerialRef {
        bool exists = false;
        bool read_ok = false;
        std::vector<uint8_t> bytes;
        std::optional<Vfs::Resolution> res;
        std::vector<Vfs::Resolution> all_res;
        std::string origin;
        uint64_t hash = 0;
    };
    std::vector<SerialRef> ref(assets.size());
    std::vector<std::string> ref_shader_list;
    {
        std::string err;
        auto vs = Vfs::create(cfg, &err);
        CHECK(vs != nullptr);
        if (!vs) return;
        ConsumerCache serial_avoid, serial_model, serial_particle, serial_shader;
        for (size_t i = 0; i < assets.size(); ++i) {
            ref[i].exists = vs->exists(assets[i]);
            ref[i].res = vs->resolve(assets[i]);
            ref[i].all_res = vs->resolve_all(assets[i]);
            ref[i].origin = vs->origin(assets[i]);
            ref[i].read_ok = vs->read(assets[i], ref[i].bytes);
            ref[i].hash = ref[i].read_ok ? alamo::fnv1a64(ref[i].bytes.data(), ref[i].bytes.size()) : 0u;
            (void)serial_avoid.load(*vs, assets[i]);
            (void)serial_model.load(*vs, assets[i]);
            (void)serial_particle.load(*vs, assets[i]);
            (void)serial_shader.load(*vs, assets[i]);
        }
        ref_shader_list = vs->list("Data\\Art\\Shaders\\*.*");
        CHECK(ref[0].res && ref[0].res->layer == Vfs::Resolution::Meg && ref[0].bytes.size() == meg_frigate_new.size());
        CHECK(ref[1].res && ref[1].res->layer == Vfs::Resolution::Mod && ref[1].bytes.size() == loose_cruiser_mod.size());
        CHECK(ref[3].res && ref[3].res->layer == Vfs::Resolution::Base);
        CHECK(ref[7].res && ref[7].res->layer == Vfs::Resolution::Fallback);
        CHECK(!ref[8].exists && !ref[8].read_ok && !ref[8].res);
        CHECK(ref_shader_list.size() == 2);
    }

    // 2. Concurrent uncached reads on a brand-new cold Vfs: 8 threads across 4 consumer roles
    // synchronized at a barrier for EVERY uncached asset so all threads collide on cold reads.
    {
        std::string err;
        auto vc = Vfs::create(cfg, &err);
        CHECK(vc != nullptr);
        if (!vc) return;
        ConsumerCache avoid_cache, model_cache, particle_cache, shader_cache;
        constexpr int kThreads = 8;
        ReusableBarrier barrier(kThreads);
        std::atomic<int> bad{0};
        auto check_res = [](const std::optional<Vfs::Resolution>& a, const std::optional<Vfs::Resolution>& b) {
            if (a.has_value() != b.has_value()) return false;
            if (!a) return true;
            return a->layer == b->layer && a->layer_index == b->layer_index && a->location == b->location;
        };

        std::vector<std::thread> workers;
        workers.reserve(kThreads);
        for (int t = 0; t < kThreads; ++t) {
            workers.emplace_back([&, t] {
                ConsumerCache& role_cache = (t % 4 == 0)   ? avoid_cache
                                            : (t % 4 == 1) ? model_cache
                                            : (t % 4 == 2) ? particle_cache
                                                           : shader_cache;
                // Phase A: Every thread hits the exact same uncached asset simultaneously on every round.
                for (size_t i = 0; i < assets.size(); ++i) {
                    barrier.arrive_and_wait();
                    std::vector<uint8_t> raw;
                    const bool ok = vc->read(assets[i], raw);
                    const bool ex = vc->exists(assets[i]);
                    const auto r = vc->resolve(assets[i]);
                    const auto all = vc->resolve_all(assets[i]);
                    const std::string org = vc->origin(assets[i]);
                    const ConsumerCache::Slot& cached = role_cache.load(*vc, assets[i]);
                    if (ok != ref[i].read_ok || ex != ref[i].exists || raw != ref[i].bytes ||
                        !check_res(r, ref[i].res) || org != ref[i].origin || all.size() != ref[i].all_res.size() ||
                        cached.ok != ref[i].read_ok || cached.bytes != ref[i].bytes || cached.hash != ref[i].hash ||
                        !check_res(cached.res, ref[i].res)) {
                        ++bad;
                    }
                    if (t % 4 == 3 && vc->list("Data\\Art\\Shaders\\*.*") != ref_shader_list) ++bad;
                }
                // Phase B: Sustained mixed loose + MEG hammer while thread 0 concurrently preloads loose & MEG files.
                barrier.arrive_and_wait();
                if (t == 0) {
                    const std::vector<std::string> to_preload = {assets[0], assets[1], assets[4], assets[7]};
                    (void)vc->preload_files(to_preload);
                }
                for (int iter = 0; iter < 150; ++iter) {
                    const size_t idx = static_cast<size_t>(iter + t) % assets.size();
                    std::vector<uint8_t> raw;
                    const bool ok = vc->read(assets[idx], raw);
                    if (ok != ref[idx].read_ok || raw != ref[idx].bytes) ++bad;
                    const auto r = vc->resolve(assets[idx]);
                    if (!check_res(r, ref[idx].res)) ++bad;
                }
            });
        }
        for (auto& th : workers) th.join();
        CHECK(bad.load() == 0);
        // Each consumer cache executed first-use read exactly once per unique asset key.
        CHECK(avoid_cache.reads.load() == assets.size());
        CHECK(model_cache.reads.load() == assets.size());
        CHECK(particle_cache.reads.load() == assets.size());
        CHECK(shader_cache.reads.load() == assets.size());
        vc.reset();
    }

    fs::remove_all(R, ec);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_vfs_tests") {
    const fs::path T = fs::temp_directory_path() / "alamo_vfs_test";
    fs::remove_all(T);
    const fs::path FOC = T / "corruption";
    const fs::path GD = T / "GameData";
    const fs::path MODA = FOC / "Mods" / "ModA";
    const fs::path MODB = FOC / "Mods" / "Mod B";
    const fs::path MEGMOD = FOC / "Mods" / "MegMod";
    const fs::path FB1 = T / "Fall Back 1";
    const fs::path FB2 = T / "FB2";
    const fs::path X = fs::path("Data") / "XML";

    write_file(GD / "sweaw.exe", "MZ");
    write_file(FOC / "StarWarsG.exe", "MZ");

    // --- precedence pairs (loose) ---
    write_file(MODA / X / "P_ModA_ModB.xml", "A");
    write_file(MODB / X / "P_ModA_ModB.xml", "B");
    write_file(MODB / X / "P_ModB_Base.xml", "B");
    write_file(FOC / X / "P_ModB_Base.xml", "BASE");
    write_file(FOC / X / "P_Base_Meg.xml", "BASE");
    write_file(MODA / X / "P_Mod_Meg.xml", "A");
    write_file(FB1 / X / "P_Meg_FB.xml", "FB1");
    write_file(FB1 / X / "P_EawMeg_FB.xml", "FB1");
    write_file(GD / X / "P_EawMeg_FB.xml", "GD");
    write_file(FOC / X / "P_Base_FB.xml", "BASE");
    write_file(FB1 / X / "P_Base_FB.xml", "FB1");
    write_file(FB1 / X / "P_FB1_FB2.xml", "FB1");
    write_file(FB2 / "data" / "xml" / "p_fb1_fb2.XML", "FB2");  // lower-case Data dir
    write_file(FB2 / "data" / "xml" / "FB2Only.xml", "FB2");
    write_file(FOC / "Data" / "xml" / "MixedCase.XML", "MIXED");
    // Probe E.
    write_file(GD / "Data" / "Scripts" / "Library" / "ProbeE1.lua", "E1-GAMEDATA");
    write_file(FB1 / "Data" / "Scripts" / "Library" / "ProbeE2.lua", "E2-FB");
    write_file(GD / "Data" / "Scripts" / "Library" / "ProbeE2.lua", "E2-GAMEDATA");
    // list() fixtures.
    const fs::path AI = fs::path("Data") / "Scripts" / "AI";
    write_file(MODA / AI / "A1.lua", "MOD-A1");
    write_file(FOC / AI / "a1.lua", "BASE-A1");
    write_file(FOC / AI / "Base.lua", "BASE");
    write_file(FOC / AI / "SpaceMode" / "Sub.lua", "SUB");
    write_file(FB1 / AI / "Fb.lua", "FB");

    // --- MEGs: priority (highest first) FoC 64Patch, patch2, Patch, Second, Config, EaW same ---
    const char* const kTiers[10] = {"FOC64", "FOCP2", "FOCP", "FOCSECOND", "FOCCONFIG",
                                    "EAW64", "EAWP2", "EAWP", "EAWSECOND", "EAWCONFIG"};
    Files megs[10];
    for (int k = 0; k < 10; ++k) {
        for (int j = k; j < 10; ++j) megs[j].push_back({"DATA\\XML\\ORDER" + std::to_string(k) + ".XML", kTiers[j]});
    }
    megs[4].push_back({"DATA\\XML\\P_BASE_MEG.XML", "MEG"});
    megs[0].push_back({"DATA\\XML\\P_MOD_MEG.XML", "MEG"});
    megs[4].push_back({"DATA\\XML\\P_MEG_FB.XML", "MEG"});
    megs[9].push_back({"DATA\\XML\\P_EAWMEG_FB.XML", "EAWMEG"});
    megs[4].push_back({"data/xml/lower_stored.xml", "LOWER"});  // Probe B: stored lower-case + '/'
    megs[4].push_back({"DATA\\SCRIPTS\\AI\\MEG1.LUA", "MEG1"});
    megs[4].push_back({"DATA\\SCRIPTS\\AI\\BASE.LUA", "MEGBASE"});
    megs[3].push_back({"DATA\\XML\\S2_SECOND.XML", "FOCSECOND"});
    megs[2].push_back({"DATA\\XML\\S2_PATCH.XML", "FOCPATCH"});
    megs[2].push_back({"DATA\\XML\\S2_BASEPATCHONLY.XML", "FOCPATCH"});
    write_meg(FOC / "Data" / "64Patch.meg", megs[0]);
    write_meg(FOC / "Data" / "patch2.meg", megs[1]);
    write_meg(FOC / "Data" / "Patch.meg", megs[2]);
    write_meg(FOC / "Data" / "Second.meg", megs[3]);
    write_meg(FOC / "Data" / "Config.meg", megs[4]);
    write_meg(GD / "Data" / "64Patch.meg", megs[5]);
    write_meg(GD / "Data" / "patch2.meg", megs[6]);
    write_meg(GD / "Data" / "Patch.meg", megs[7]);
    write_meg(GD / "Data" / "Second.meg", megs[8]);
    write_meg(GD / "Data" / "Config.meg", megs[9]);
    write_file(FOC / "Data" / "MegaFiles.xml", megafiles({"Data\\Config.meg", "Data\\Missing.meg", "Data/second.MEG", ".\\data\\CONFIG.MEG"}));
    write_file(GD / "Data" / "MegaFiles.xml", megafiles({"Data\\Config.meg", "Data\\Second.meg"}));

    // Mod with its own MegaFiles.xml + Patch.meg.
    write_file(MEGMOD / "Data" / "MegaFiles.xml", megafiles({"Data\\ModOnly.meg", "Data\\Config.meg"}));
    write_meg(MEGMOD / "Data" / "ModOnly.meg", {{"DATA\\XML\\S2_MODONLY.XML", "MODONLY"}});
    write_meg(MEGMOD / "Data" / "Patch.meg", {{"DATA\\XML\\S2_PATCH.XML", "MODPATCH"}});

    // Mod that only ships its own Data\Config.meg (Q14: replaces FoC's in the MegaFiles.xml slot).
    const fs::path CFGMOD = FOC / "Mods" / "CfgMod";
    write_meg(CFGMOD / "Data" / "Config.meg", {{"DATA\\XML\\ORDER4.XML", "CFGMOD"}, {"DATA\\XML\\S2B.XML", "CFGMOD"}});

    const auto u8 = [](const fs::path& p) { return alamo::path_to_utf8(p); };

    // ================= Scenario 1: two mods, two fallback dirs, auto-detected EaW =================
    VfsConfig cfg;
    cfg.foc_root = u8(FOC);
    cfg.mod_search = {{alamo::vfs::ModSearchEntry::Kind::Path, u8(MODA)}, {alamo::vfs::ModSearchEntry::Kind::Path, u8(MODB)}};
    cfg.fallback_paths = {u8(FB1), u8(FB2)};
    std::string err;
    auto v = Vfs::create(cfg, &err);
    CHECK(v != nullptr);
    if (!v) {
        std::printf("create failed: %s\n", err.c_str());
        return 1;
    }
    CHECK(alamo::iequals(v->eaw_root(), u8(GD)) || fs::equivalent(alamo::path_from_utf8(v->eaw_root()), GD));

    // Mount order.
    const char* const kReasons[10] = {"EaW MegaFiles.xml", "EaW MegaFiles.xml", "EaW Patch", "EaW patch2", "EaW 64Patch",
                                      "FoC MegaFiles.xml", "FoC MegaFiles.xml", "FoC Patch", "FoC patch2", "FoC 64Patch"};
    CHECK(v->mounts().size() == 10);
    for (size_t i = 0; i < v->mounts().size() && i < 10; ++i) CHECK(v->mounts()[i].reason == kReasons[i]);
    CHECK(!v->warnings().empty());  // Data\Missing.meg
    bool missing_warned = false;
    for (const auto& w : v->warnings()) missing_warned |= w.find("Missing.meg") != std::string::npos;
    CHECK(missing_warned);

    // Precedence pairs.
    CHECK(read_str(*v, "Data\\XML\\P_ModA_ModB.xml") == "A");
    CHECK(read_str(*v, "Data\\XML\\P_ModB_Base.xml") == "B");
    CHECK(read_str(*v, "Data\\XML\\P_Base_Meg.xml") == "BASE");
    CHECK(read_str(*v, "Data\\XML\\P_Mod_Meg.xml") == "A");
    CHECK(read_str(*v, "Data\\XML\\P_Meg_FB.xml") == "MEG");
    CHECK(read_str(*v, "Data\\XML\\P_EawMeg_FB.xml") == "EAWMEG");
    CHECK(read_str(*v, "Data\\XML\\P_Base_FB.xml") == "BASE");
    CHECK(read_str(*v, "Data\\XML\\P_FB1_FB2.xml") == "FB1");
    CHECK(read_str(*v, "Data\\XML\\FB2Only.xml") == "FB2");
    // Probe E.
    CHECK(read_str(*v, "Data\\Scripts\\Library\\ProbeE1.lua") == "E1-GAMEDATA");
    CHECK(read_str(*v, "Data\\Scripts\\Library\\ProbeE2.lua") == "E2-FB");
    // MEG priority chain: FoC 64Patch > patch2 > Patch > Second (later listed) > Config > EaW ...
    for (int k = 0; k < 10; ++k) {
        const std::string p = "Data\\XML\\Order" + std::to_string(k) + ".xml";
        if (read_str(*v, p) != kTiers[k]) {
            std::printf("  order %d -> %s (expected %s)\n", k, read_str(*v, p).c_str(), kTiers[k]);
            ++g_fail;
        }
        const auto r = v->resolve(p);
        CHECK(r && r->layer == Vfs::Resolution::Meg && r->layer_index == 9 - k);
    }
    CHECK(read_str(*v, "Data\\XML\\S2_Second.xml") == "FOCSECOND");
    CHECK(read_str(*v, "Data\\XML\\S2_Patch.xml") == "FOCPATCH");

    // Resolution metadata.
    {
        auto r = v->resolve("Data\\XML\\P_ModB_Base.xml");
        CHECK(r && r->layer == Vfs::Resolution::Mod && r->layer_index == 1);
        r = v->resolve("Data\\XML\\P_Base_FB.xml");
        CHECK(r && r->layer == Vfs::Resolution::Base && r->layer_index == 0);
        r = v->resolve("Data\\XML\\FB2Only.xml");
        CHECK(r && r->layer == Vfs::Resolution::Fallback && r->layer_index == 1);
        r = v->resolve("Data\\Scripts\\Library\\ProbeE1.lua");
        CHECK(r && r->layer == Vfs::Resolution::Fallback && r->layer_index == 2);  // GameData is last
        r = v->resolve("Data\\XML\\P_Meg_FB.xml");
        CHECK(r && r->location.find("Config.meg#") != std::string::npos);
        CHECK(v->origin("Data\\XML\\P_Meg_FB.xml") == r->location);
    }
    // read_nth: the copies in resolution order: mod A, mod B; mod B, base; base, MEG, fallback
    {
        std::vector<uint8_t> b;
        Vfs::Resolution w{};
        const auto str = [&b] { return std::string(b.begin(), b.end()); };
        CHECK(v->read_nth("Data\\XML\\P_ModA_ModB.xml", 0, b) && str() == "A");
        CHECK(v->read_nth("Data\\XML\\P_ModA_ModB.xml", 1, b, &w) && str() == "B" && w.layer == Vfs::Resolution::Mod &&
              w.layer_index == 1);
        CHECK(!v->read_nth("Data\\XML\\P_ModB_Base.xml", 2, b) && b.empty());
        CHECK(v->read_nth("Data\\XML\\P_ModB_Base.xml", 1, b, &w) && str() == "BASE" && w.layer == Vfs::Resolution::Base);
        CHECK(v->read_nth("Data\\XML\\P_Meg_FB.xml", 1, b, &w) && w.layer == Vfs::Resolution::Fallback);
        CHECK(v->read_nth("Data\\XML\\Order0.xml", 1, b, &w) && w.layer == Vfs::Resolution::Meg && w.layer_index == 8);
        CHECK(!v->read_nth("Data\\XML\\Nothing.xml", 0, b));
    }

    // layers in resolution order with their provenance; layer_of / resolve_all.
    {
        using alamo::vfs::Layer;
        const auto& L = v->layers();
        CHECK(L.size() == 2 + 1 + 10 + 3);  // mods A, B; base; 10 MEGs; FB1, FB2, GameData
        if (L.size() == 16) {
            CHECK(L[0].kind == Layer::Kind::Mod && L[0].index == 0 && L[0].mod == 0 && fs::equivalent(alamo::path_from_utf8(L[0].host_root), MODA));
            CHECK(L[1].kind == Layer::Kind::Mod && L[1].index == 1 && L[1].mod == 1 && L[1].issue_layer() == 1);
            CHECK(L[2].kind == Layer::Kind::Base && L[2].mod == -1 && L[2].issue_layer() == alamo::kBaseLayer);
            CHECK(L[3].kind == Layer::Kind::Meg && L[3].index == 9 && L[3].host_root == v->mounts()[9].path);  // newest first
            CHECK(L[12].kind == Layer::Kind::Meg && L[12].index == 0);
            for (size_t i = 3; i < 13; ++i) CHECK(!L[i].from_mod());
            CHECK(L[13].kind == Layer::Kind::Fallback && L[13].index == 0 && L[15].index == 2 && L[15].mod == -1);
        }
        const auto lay = [&](std::string_view path) -> const Layer* {
            const auto r = v->resolve(path);
            return r ? v->layer_of(*r) : nullptr;
        };
        if (L.size() == 16) {
            CHECK(lay("Data\\XML\\P_ModB_Base.xml") == &L[1]);
            CHECK(lay("Data\\XML\\P_Base_FB.xml") == &L[2]);
            CHECK(lay("Data\\XML\\Order0.xml") == &L[3]);
            CHECK(lay("Data\\XML\\FB2Only.xml") == &L[14]);
            CHECK(lay("Data\\Scripts\\Library\\ProbeE1.lua") == &L[15]);
        }
        CHECK(v->layer_of(Vfs::Resolution{Vfs::Resolution::Meg, "", 10}) == nullptr);
        CHECK(v->layer_of(Vfs::Resolution{Vfs::Resolution::Base, "", 1}) == nullptr);
        CHECK(v->layer_of(Vfs::Resolution{Vfs::Resolution::Mod, "", -1}) == nullptr);
        // resolve_all: every copy, the order read_nth reads; [0] is resolve().
        const auto all = v->resolve_all("data/xml/p_moda_modb.xml");
        CHECK(all.size() == 2 && all[0].layer == Vfs::Resolution::Mod && all[0].layer_index == 0 && all[1].layer_index == 1);
        CHECK(!all.empty() && all[0].location == v->origin("Data\\XML\\P_ModA_ModB.xml"));
        const auto mf = v->resolve_all("Data\\XML\\P_Meg_FB.xml");
        CHECK(mf.size() == 2 && mf[0].layer == Vfs::Resolution::Meg && mf[1].layer == Vfs::Resolution::Fallback);
        const auto o0 = v->resolve_all("Data\\XML\\Order0.xml");
        CHECK(o0.size() == 10);
        for (size_t i = 0; i < o0.size(); ++i) CHECK(o0[i].layer == Vfs::Resolution::Meg && o0[i].layer_index == static_cast<int>(9 - i));
        CHECK(v->resolve_all("Data\\XML\\Nope.xml").empty());
    }

    // Case / separator / prefix insensitivity; not found.
    CHECK(read_str(*v, "data/xml/p_moda_modb.XML") == "A");
    CHECK(read_str(*v, ".\\Data\\XML\\P_ModA_ModB.xml") == "A");
    CHECK(read_str(*v, "./data//xml/order0.xml") == "FOC64");
    CHECK(read_str(*v, "DATA\\XML\\LOWER_STORED.XML") == "LOWER");
    CHECK(read_str(*v, "Data/Xml/Lower_Stored.xml") == "LOWER");
    CHECK(read_str(*v, "Data\\XML\\mixedcase.xml") == "MIXED");
    CHECK(v->exists("DATA/XML/MIXEDCASE.XML"));
    CHECK(!v->exists("Data\\XML\\Nope.xml"));
    CHECK(!v->resolve("Data\\XML\\Nope.xml"));
    CHECK(v->origin("Data\\XML\\Nope.xml").empty());
    {
        std::vector<uint8_t> buf{1, 2, 3};
        CHECK(!v->read("Data\\XML\\Nope.xml", buf) && buf.empty());
    }

    // list(): union, dedupe, '*' does not cross '\\', '**' does. mcx3 t13 (MCX4_GAL2_RE_ANSWERS Q6, legacy docs/re/UI.md §9.2): retail's
    // find order - the mod trees, the base tree, the MEGs (mount order, record order), the fallback trees.
    {
        const auto l = v->list("Data\\Scripts\\AI\\*.lua");
        const std::vector<std::string> want = {"DATA\\SCRIPTS\\AI\\A1.LUA", "DATA\\SCRIPTS\\AI\\BASE.LUA",
                                               "DATA\\SCRIPTS\\AI\\MEG1.LUA", "DATA\\SCRIPTS\\AI\\FB.LUA"};
        CHECK(l == want);
        if (l != want)
            for (const auto& s : l) std::printf("  list: %s\n", s.c_str());
        const auto all = v->list("data/scripts/ai/**.LUA");
        CHECK(all.size() == 5);
        CHECK(std::find(all.begin(), all.end(), "DATA\\SCRIPTS\\AI\\SPACEMODE\\SUB.LUA") != all.end());
        CHECK(read_str(*v, l[0]) == "MOD-A1");
        CHECK(read_str(*v, l[1]) == "BASE");  // loose base beats MEGBASE
        CHECK(v->list("Data\\XML\\Order?.xml").size() == 10);
        CHECK(alamo::vfs::path_glob_match("Data/*/x.?", "DATA\\XML\\X.Y"));
        CHECK(!alamo::vfs::path_glob_match("Data\\*.y", "DATA\\XML\\X.Y"));
    }
    CHECK(v->describe().find("FoC 64Patch") != std::string::npos);

    // Concurrent reads.
    {
        std::atomic<int> bad{0};
        std::vector<std::thread> ts;
        for (int t = 0; t < 8; ++t) {
            ts.emplace_back([&, t] {
                for (int i = 0; i < 400; ++i) {
                    const int k = (i + t) % 10;
                    if (read_str(*v, "Data\\XML\\Order" + std::to_string(k) + ".xml") != kTiers[k]) ++bad;
                    if (read_str(*v, "Data\\XML\\P_ModA_ModB.xml") != "A") ++bad;
                    if (read_str(*v, "Data\\Scripts\\Library\\ProbeE2.lua") != "E2-FB") ++bad;
                    if (v->exists("Data\\XML\\Nope.xml")) ++bad;
                    if ((i % 50) == 0 && v->list("Data\\Scripts\\AI\\*.lua").size() != 4) ++bad;
                }
            });
        }
        for (auto& th : ts) th.join();
        CHECK(bad.load() == 0);
    }

    // #1919 (09d): Realistic multi-consumer concurrent reads (loose + MEG, uncached collision, preload overlap).
    test_concurrent_realistic_consumers(T);

    // ================= Scenario 2: mod MegaFiles.xml + Patch.meg replace FoC's =================
    {
        VfsConfig c2;
        c2.foc_root = u8(FOC);
        c2.mod_search = {{alamo::vfs::ModSearchEntry::Kind::Path, u8(MEGMOD)}};
        auto v2 = Vfs::create(c2, &err);
        CHECK(v2 != nullptr);
        if (v2) {
            CHECK(read_str(*v2, "Data\\XML\\S2_ModOnly.xml") == "MODONLY");
            CHECK(read_str(*v2, "Data\\XML\\S2_Second.xml") == "<missing>");        // FoC list replaced
            CHECK(read_str(*v2, "Data\\XML\\S2_Patch.xml") == "MODPATCH");          // mod Patch.meg
            CHECK(read_str(*v2, "Data\\XML\\S2_BasePatchOnly.xml") == "<missing>");  // base Patch.meg not mounted
            CHECK(read_str(*v2, "Data\\XML\\Order4.xml") == "FOCCONFIG");           // base Config.meg via mod list
            CHECK(read_str(*v2, "Data\\XML\\Order0.xml") == "FOC64");               // base 64Patch still mounts
            CHECK(v2->mounts().size() == 10);
            // Mod list order: ModOnly then Config -> Config mounted later.
            CHECK(v2->mounts()[5].path.find("ModOnly.meg") != std::string::npos);
            CHECK(v2->mounts()[7].path.find("MegMod") != std::string::npos);  // FoC Patch slot from the mod
            // a MEG opened from the mod's folder belongs to the mod; the base Config.meg it lists does not.
            const auto lay = [&](std::string_view path) -> const alamo::vfs::Layer* {
                const auto r = v2->resolve(path);
                return r ? v2->layer_of(*r) : nullptr;
            };
            const alamo::vfs::Layer* mo = lay("Data\\XML\\S2_ModOnly.xml");
            CHECK(mo && mo->kind == alamo::vfs::Layer::Kind::Meg && mo->index == 5 && mo->mod == 0 && mo->issue_layer() == 0);
            const alamo::vfs::Layer* mp = lay("Data\\XML\\S2_Patch.xml");
            CHECK(mp && mp->kind == alamo::vfs::Layer::Kind::Meg && mp->mod == 0);
            const alamo::vfs::Layer* cf = lay("Data\\XML\\Order4.xml");
            CHECK(cf && cf->kind == alamo::vfs::Layer::Kind::Meg && cf->mod == -1 && !cf->from_mod());
            const alamo::vfs::Layer* p64 = lay("Data\\XML\\Order0.xml");
            CHECK(p64 && p64->mod == -1);
            // the files one layer holds (a MEG's reachable records; a loose tree in byte order).
            if (mo) CHECK(v2->layer_files(*mo) == std::vector<std::string>{"DATA\\XML\\S2_MODONLY.XML"});
            const std::vector<std::string> modfiles = v2->layer_files(v2->layers()[0]);
            CHECK(std::is_sorted(modfiles.begin(), modfiles.end()) &&
                  std::find(modfiles.begin(), modfiles.end(), "DATA\\MODONLY.MEG") != modfiles.end());
            if (mo) CHECK(v->layer_files(*mo).empty());  // a layer of another Vfs
        }
    }

    // ================= Scenario 2c (ums0): a malformed MEG in a mod goes to the IssueSink with the mod's layer =================
    {
        const fs::path BADMOD = FOC / "Mods" / "BadMegMod";
        write_file(BADMOD / "Data" / "MegaFiles.xml", megafiles({"Data\\Bad.meg", "Data\\Config.meg", "Data\\Gone.meg"}));
        write_meg(BADMOD / "Data" / "Bad.meg",
                  {{"DATA\\XML\\BAD_A.XML", "A"}, {"DATA\\XML\\BAD_B.XML", "B"}, {"DATA\\XML\\BAD_C.XML", "C"}}, false);
        VfsConfig c2;
        c2.foc_root = u8(FOC);
        c2.eaw_root = std::string();
        c2.mod_search = {{alamo::vfs::ModSearchEntry::Kind::Path, u8(MODA)}, {alamo::vfs::ModSearchEntry::Kind::Path, u8(BADMOD)}};
        alamo::IssueSink sink;
        auto v2 = Vfs::create(c2, &err, &sink);
        CHECK(v2 != nullptr);
        if (v2) {
            CHECK(v2->meg_issues().size() == 1);
            if (!v2->meg_issues().empty()) {
                const std::string& a = v2->meg_issues()[0].archive;
                const alamo::CompatIssue* i = sink.find(alamo::IssueKind::MegUnsorted, a, a);
                CHECK(i && i->layer == 1 && i->retail_equivalent && i->severity == alamo::IssueSeverity::Info);
            }
            CHECK(sink.count(alamo::IssueKind::MegUnsorted) == 1);
            // other VFS findings too: a list entry no layer has, on the layer of the mod whose list names it.
            const alamo::CompatIssue* gone = sink.find(alamo::IssueKind::MissingFile, "DATA\\GONE.MEG", "DATA\\MEGAFILES.XML");
            CHECK(gone && gone->layer == 1 && !gone->retail_equivalent);
            CHECK(sink.size() == 2 && v2->warnings().size() == 2);  // every finding is also a warnings() line
            // Without a sink the VFS is the same (the parameter is optional).
            auto v3 = Vfs::create(c2, &err);
            CHECK(v3 && v3->meg_issues().size() == v2->meg_issues().size() && v3->layers().size() == v2->layers().size());
        }
    }

    // ================= Scenario 2b: mod Data\Config.meg replaces the base one =================
    {
        VfsConfig c2;
        c2.foc_root = u8(FOC);
        c2.mod_search = {{alamo::vfs::ModSearchEntry::Kind::Path, u8(CFGMOD)}};
        auto v2 = Vfs::create(c2, &err);
        CHECK(v2 != nullptr);
        if (v2) {
            CHECK(read_str(*v2, "Data\\XML\\S2B.xml") == "CFGMOD");
            CHECK(read_str(*v2, "Data\\XML\\Order4.xml") == "CFGMOD");        // mod Config.meg in the Config slot
            CHECK(read_str(*v2, "Data\\XML\\Order3.xml") == "FOCSECOND");     // later-listed MEG still wins
            CHECK(read_str(*v2, "Data\\XML\\P_Meg_FB.xml") == "<missing>");   // only in the base Config.meg
            CHECK(v2->mounts().size() == 10);  // base Config.meg not mounted; duplicate list entry skipped
            int cfg_mounts = 0;
            for (const auto& m : v2->mounts()) {
                if (m.path.find("Config.meg") == std::string::npos || m.reason != "FoC MegaFiles.xml") continue;
                ++cfg_mounts;
                CHECK(m.path.find("CfgMod") != std::string::npos);
            }
            CHECK(cfg_mounts == 1);
            CHECK(v2->mounts()[5].path.find("CfgMod") != std::string::npos);  // first FoC list entry
        }
    }

    // ================= CU2 t10: mount_game == foc_root + parse_command_line + create =================
    {
        std::string merr;
        CHECK(alamo::vfs::mount_game(u8(T / "no such dir"), {}, &merr) == nullptr);
        CHECK(merr.rfind("VFS: FoC root is not a directory", 0) == 0);
        const std::vector<std::string> margs = {"MODPATH=Mods\\ModA", "FALLBACKPATH=", "unknown"};
        VfsConfig mc;
        mc.foc_root = u8(FOC);
        alamo::vfs::parse_command_line(margs, mc);
        auto ref = Vfs::create(mc, &err);
        auto got = alamo::vfs::mount_game(u8(FOC), margs, &merr);
        CHECK(ref != nullptr && got != nullptr);
        if (ref && got) {
            CHECK(got->mod_dirs() == ref->mod_dirs());
            CHECK(got->eaw_root() == ref->eaw_root() && !got->eaw_root().empty());  // auto-detected sibling GameData
            CHECK(got->mounts().size() == ref->mounts().size());
        }
        auto no_eaw = alamo::vfs::mount_game(u8(FOC), {}, &merr, std::string());
        CHECK(no_eaw != nullptr && no_eaw->eaw_root().empty());
    }

    // ================= Scenario 3: no EaW (eaw_root = "") and no MEGs =================
    {
        VfsConfig c3;
        c3.foc_root = u8(FOC);
        c3.fallback_paths = {u8(FB1)};
        c3.eaw_root = std::string();
        auto v3 = Vfs::create(c3, &err);
        CHECK(v3 != nullptr);
        if (v3) {
            CHECK(v3->eaw_root().empty());
            CHECK(v3->mounts().size() == 5);
            CHECK(read_str(*v3, "Data\\Scripts\\Library\\ProbeE1.lua") == "<missing>");
            CHECK(read_str(*v3, "Data\\XML\\P_EawMeg_FB.xml") == "FB1");
            CHECK(read_str(*v3, "Data\\XML\\Order5.xml") == "<missing>");
        }
        c3.mount_megs = false;
        c3.eaw_root = u8(GD);  // explicit override
        auto v4 = Vfs::create(c3, &err);
        CHECK(v4 && v4->mounts().empty());
        if (v4) {
            CHECK(read_str(*v4, "Data\\XML\\P_Meg_FB.xml") == "FB1");
            CHECK(read_str(*v4, "Data\\Scripts\\Library\\ProbeE1.lua") == "E1-GAMEDATA");
        }
        VfsConfig bad;
        bad.foc_root = u8(T / "does_not_exist");
        err.clear();
        CHECK(Vfs::create(bad, &err) == nullptr && !err.empty());
    }

    // ================= Command line =================
    {
        VfsConfig c;
        c.foc_root = u8(FOC);
        const std::vector<std::string> args = {"StarWarsG.exe",
                                               "MODPATH=Mods\\ModA",
                                               "modpath=\"Mods\\Mod B\"",
                                               "\"FallbackPath=" + u8(FB1) + "\"",
                                               "FALLBACKPATH=..\\FB2\\",
                                               "SteamMod=1234567",
                                               "NOARTPROCESS",
                                               "MODPATH="};
        CHECK(!alamo::vfs::parse_command_line(args, c));  // empty MODPATH= reported
        CHECK(c.mod_search.size() == 3 && c.fallback_paths.size() == 2);
        CHECK(c.mod_search[2].kind == alamo::vfs::ModSearchEntry::Kind::SteamWorkshop && c.mod_search[2].value == "1234567");
        CHECK(alamo::vfs::parse_command_line(std::vector<std::string>{"MODPATH=mods\\moda"}, c));
        CHECK(c.mod_search.size() == 4);
        auto vc = Vfs::create(c, &err);
        CHECK(vc != nullptr);
        if (vc) {
            CHECK(read_str(*vc, "Data\\XML\\P_ModA_ModB.xml") == "A");
            CHECK(read_str(*vc, "Data\\XML\\P_ModB_Base.xml") == "B");  // "Mods\Mod B" with a space
            CHECK(read_str(*vc, "Data\\XML\\FB2Only.xml") == "FB2");    // "..\FB2\" relative
            CHECK(read_str(*vc, "Data\\XML\\P_FB1_FB2.xml") == "FB1");
            const auto r = vc->resolve("Data\\XML\\P_ModA_ModB.xml");
            CHECK(r && r->layer == Vfs::Resolution::Mod && r->layer_index == 0);
            bool warned = false;  // the case-mismatched mods\moda must still index (Linux)
            for (const auto& w : vc->warnings()) warned |= w.find("moda") != std::string::npos;
            CHECK(!warned);
            bool steam_warned = false;  // no resolver: STEAMMOD skipped with a warning
            for (const auto& w : vc->warnings()) steam_warned |= w.find("STEAMMOD=1234567") != std::string::npos;
            CHECK(steam_warned && vc->mod_dirs().size() == 3);
        }
    }

    // ================= Command line: MODPATH= / STEAMMOD= interleaved (Q14) =================
    {
        const auto resolver = [&](std::string_view id) -> std::optional<std::string> {
            if (id == "111") return u8(MODA);
            if (id == "222") return u8(MODB);
            return std::nullopt;  // not subscribed
        };
        // STEAMMOD(ModA) before MODPATH(Mod B): ModA wins.
        VfsConfig c;
        c.foc_root = u8(FOC);
        c.steam_resolver = resolver;
        CHECK(alamo::vfs::parse_command_line(
            std::vector<std::string>{"STEAMMOD=999", "STEAMMOD=111", "MODPATH=Mods\\Mod B"}, c));
        CHECK(c.mod_search.size() == 3);
        auto va = Vfs::create(c, &err);
        CHECK(va != nullptr);
        if (va) {
            CHECK(va->mod_dirs().size() == 2);  // 999 unresolved: nothing mounted for it
            CHECK(read_str(*va, "Data\\XML\\P_ModA_ModB.xml") == "A");
            const auto r = va->resolve("Data\\XML\\P_ModB_Base.xml");
            CHECK(r && r->layer == Vfs::Resolution::Mod && r->layer_index == 1);
            CHECK(va->describe().find("STEAMMOD=111") != std::string::npos);
        }
        // MODPATH(Mod B) before STEAMMOD(ModA): Mod B wins; the later entry (ModA again) is searched last.
        VfsConfig d;
        d.foc_root = u8(FOC);
        d.steam_resolver = resolver;
        CHECK(alamo::vfs::parse_command_line(std::vector<std::string>{"MODPATH=Mods\\Mod B", "STEAMMOD=111"}, d));
        d.mod_search.push_back({alamo::vfs::ModSearchEntry::Kind::Path, u8(MODA)});
        auto vb = Vfs::create(d, &err);
        CHECK(vb != nullptr);
        if (vb) {
            CHECK(vb->mod_dirs().size() == 3);
            CHECK(read_str(*vb, "Data\\XML\\P_ModA_ModB.xml") == "B");
            const auto r = vb->resolve("Data\\XML\\P_Mod_Meg.xml");  // only in ModA (index 1 = STEAMMOD 111)
            CHECK(r && r->layer == Vfs::Resolution::Mod && r->layer_index == 1);
        }
    }

    // MegaFiles.xml extractor.
    {
        const std::string x = "<Mega_Files><!--<File>a</File>--><Files>no</Files><file>Data\\A.meg</file>"
                              "<File/><FILE attr=\"1\">\r\n Data\\B.meg\t</FILE></Mega_Files>";
        const auto e = alamo::vfs::parse_megafiles_xml(
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(x.data()), x.size()));
        CHECK(e.size() == 2 && e[0] == "Data\\A.meg" && e[1] == "Data\\B.meg");
    }

    // ================= Roots deeper than MAX_PATH (260) =================
    // FoC, GameData and a mod under a > 300-character root: loose files, MEGs (both MegaFiles.xml
    // lists) and the GameData auto-detection must all work without the process long-path opt-in.
    {
        const fs::path TL = fs::temp_directory_path() / "alamo_vfs_test_long";
        std::error_code lec;
        alamo::remove_all_long(TL, lec);
        fs::path deep = TL;
        while (deep.native().size() <= 300) deep /= "a_rather_long_directory_name_0123456789";
        const fs::path LFOC = deep / "corruption";
        const fs::path LGD = deep / "GameData";
        const fs::path LMOD = LFOC / "Mods" / "Deep Mod";
        const auto write_long = [](const fs::path& p, const std::string& content) {
            std::error_code e;
            fs::create_directories(alamo::long_path(p.parent_path()), e);
            std::ofstream f(alamo::long_path(p), std::ios::binary);
            f.write(content.data(), static_cast<std::streamsize>(content.size()));
        };
        const auto meg_bytes = [&](const Files& files) {
            const fs::path scratch = T / "scratch.meg";
            write_meg(scratch, files);
            std::vector<uint8_t> b;
            alamo::read_host_file(scratch, b);
            return std::string(b.begin(), b.end());
        };
        write_long(LGD / "sweaw.exe", "MZ");
        write_long(LGD / X / "DeepGD.xml", "DEEP-GD");
        write_long(LGD / "Data" / "Config.meg", meg_bytes({{"DATA\\XML\\DEEPEAWMEG.XML", "DEEP-EAWMEG"}}));
        write_long(LGD / "Data" / "MegaFiles.xml", megafiles({"Data\\Config.meg"}));
        write_long(LFOC / X / "Deep.xml", "DEEP-BASE");
        write_long(LFOC / "Data" / "xml" / "Lower Case Dir.XML", "DEEP-CI");
        write_long(LFOC / "Data" / "Config.meg", meg_bytes({{"DATA\\XML\\DEEPMEG.XML", "DEEP-MEG"}}));
        write_long(LFOC / "Data" / "MegaFiles.xml", megafiles({"Data\\Config.meg"}));
        write_long(LMOD / X / "Deep.xml", "DEEP-MOD");
        CHECK(u8(LMOD / X / "Deep.xml").size() > 300);

        VfsConfig cl;
        cl.foc_root = u8(LFOC);
        cl.mod_search = {{alamo::vfs::ModSearchEntry::Kind::Path, u8(LMOD)}};
        auto vl = Vfs::create(cl, &err);
        CHECK(vl != nullptr);
        if (!vl) std::printf("  deep create failed: %s\n", err.c_str());
        if (vl) {
            CHECK(!vl->eaw_root().empty());
            CHECK(vl->mounts().size() == 2);
            CHECK(read_str(*vl, "Data\\XML\\Deep.xml") == "DEEP-MOD");
            CHECK(read_str(*vl, "Data\\XML\\Lower Case Dir.xml") == "DEEP-CI");
            CHECK(read_str(*vl, "Data\\XML\\DeepMeg.xml") == "DEEP-MEG");
            CHECK(read_str(*vl, "Data\\XML\\DeepEawMeg.xml") == "DEEP-EAWMEG");
            CHECK(read_str(*vl, "Data\\XML\\DeepGD.xml") == "DEEP-GD");
            CHECK(vl->list("Data\\XML\\Deep*.xml").size() == 4);
            const auto rm = vl->resolve("Data\\XML\\DeepMeg.xml");
            CHECK(rm && rm->layer == Vfs::Resolution::Meg && rm->location.find("Config.meg#") != std::string::npos);
            const auto rl = vl->resolve("Data\\XML\\Deep.xml");
            CHECK(rl && rl->layer == Vfs::Resolution::Mod);
            // Reported paths stay plain (no "\\?\" prefix).
            CHECK(rm && rm->location.find('?') == std::string::npos);
            CHECK(rl && rl->location.find('?') == std::string::npos);
            for (const auto& m : vl->mounts()) CHECK(m.path.find('?') == std::string::npos);
            for (const auto& w : vl->warnings()) std::printf("  deep warning: %s\n", w.c_str());
            CHECK(vl->warnings().empty());
        }
        vl.reset();
        CHECK(alamo::remove_all_long(TL, lec) > 0 && !lec);
    }

    // list(glob, layers): the layer-restricted listing, on its own fixture folder (unique to this block).
    {
        const fs::path TX = fs::temp_directory_path() / "alamo_vfs_test_list_layers";
        fs::remove_all(TX);
        const fs::path FX = TX / "corruption", MX = TX / "ModX", BX = TX / "Fallback";
        const fs::path MAPS = fs::path("Data") / "Art" / "Maps";
        write_file(FX / "StarWarsG.exe", "MZ");
        write_file(FX / MAPS / "Loose_Only.ted", "L");
        write_file(FX / MAPS / "Both.ted", "L");
        write_file(FX / MAPS / "Mod_Over_Base.ted", "L");
        write_meg(FX / "Data" / "Patch.meg", {{"DATA\\ART\\MAPS\\BOTH.TED", "M"},
                                              {"DATA\\ART\\MAPS\\MEG_ONLY.TED", "M"},
                                              {"DATA\\XML\\NOT_A_MAP.XML", "M"}});
        write_file(MX / MAPS / "Mod_Only.TED", "D");
        write_file(MX / MAPS / "mod_over_base.ted", "D");
        write_file(BX / MAPS / "Fb_Only.ted", "F");
        VfsConfig cx;
        cx.foc_root = u8(FX);
        cx.mod_search = {{alamo::vfs::ModSearchEntry::Kind::Path, u8(MX)}};
        cx.fallback_paths = {u8(BX)};
        cx.eaw_root = std::string();  // no EaW
        std::string errx;
        auto vx = Vfs::create(cx, &errx);
        CHECK(vx != nullptr);
        if (vx) {
            using L = std::vector<std::string>;
            const auto p = [](const char* n) { return std::string("DATA\\ART\\MAPS\\") + n + ".TED"; };
            const std::string g = "Data\\Art\\Maps\\*.TED";
            CHECK(vx->mounts().size() == 1);
            CHECK(vx->list(g, Vfs::kLayerMod) == (L{p("MOD_ONLY"), p("MOD_OVER_BASE")}));
            CHECK(vx->list(g, Vfs::kLayerBase) == (L{p("BOTH"), p("LOOSE_ONLY"), p("MOD_OVER_BASE")}));
            // A MEG lists in record order (write_meg stores records by CRC, as real archives do).
            const bool both_first = alamo::meg::name_crc(p("BOTH")) < alamo::meg::name_crc(p("MEG_ONLY"));
            CHECK(vx->list(g, Vfs::kLayerMeg) == (both_first ? L{p("BOTH"), p("MEG_ONLY")} : L{p("MEG_ONLY"), p("BOTH")}));
            CHECK(vx->list(g, Vfs::kLayerFallback) == (L{p("FB_ONLY")}));
            // Base + MEG: BOTH is loose and in the MEG, listed once.
            CHECK(vx->list(g, Vfs::kLayerBase | Vfs::kLayerMeg) == (L{p("BOTH"), p("LOOSE_ONLY"), p("MOD_OVER_BASE"), p("MEG_ONLY")}));
            // All layers = the plain list(); mask 0 and unknown bits select nothing.
            const L everything = {p("MOD_ONLY"), p("MOD_OVER_BASE"), p("BOTH"), p("LOOSE_ONLY"), p("MEG_ONLY"), p("FB_ONLY")};
            CHECK(vx->list(g) == everything);
            CHECK(vx->list(g, Vfs::kLayerAll) == everything);
            CHECK(vx->list(g, 0).empty());
            CHECK(vx->list(g, 0x100u).empty());
            // The glob still applies per layer (the XML entry in the MEG does not match the map glob).
            CHECK(vx->list("Data\\XML\\*.XML", Vfs::kLayerMeg) == (L{"DATA\\XML\\NOT_A_MAP.XML"}));
            CHECK(vx->list("Data\\XML\\*.XML", Vfs::kLayerBase | Vfs::kLayerMod).empty());
            // A name listed from a layer is not an assertion about what a read returns (the mod copy wins).
            CHECK(read_str(*vx, p("MOD_OVER_BASE")) == "D");
        } else {
            std::printf("layers create failed: %s\n", errx.c_str());
        }
        vx.reset();
        std::error_code lx;
        fs::remove_all(TX, lx);
    }

    if (std::getenv("ALAMO_VFS_DESCRIBE")) std::printf("%s", v->describe().c_str());
    v.reset();
    std::error_code ec;
    fs::remove_all(T, ec);
    std::printf(g_fail ? "alamo_vfs_tests: %d failure(s)\n" : "alamo_vfs_tests: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
