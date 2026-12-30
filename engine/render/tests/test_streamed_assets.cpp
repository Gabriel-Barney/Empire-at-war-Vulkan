// #1919 (09d): Keep streamed assets valid through concurrent reads and teardown.
// Purely synthetic (no Vulkan driver or retail game data required):
//   1. Concurrent cold reinforcement reads: BattleCatalog::avoid_model + TacticalMode::model_ref,
//      AssetCache + ModelStreamer, ParticleLibrary, and EffectCache simultaneously hitting the same
//      cold MEG and loose assets, compared against serial execution.
//   2. ModelStreamer generation tokens across resize, unload, and scene replacement while uploads are
//      in flight: late completions for retired generations are rejected, never installed into the
//      replacement scene, and GPU resource retirement runs strictly on the main thread through the
//      last outstanding frame in flight.
//   3. No synchronous fallback on eligible cache misses when foreground or background workers exist
//      (synchronous loads permitted only when zero workers).
//   4. Pinned VFS and old PublishedSnapshot / capture tables kept valid across scene teardown.
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "alamo/assets/asset_cache.hpp"
#include "alamo/assets/model.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/meg/meg.h"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/render/pipelines.hpp"
#include "alamo/render/renderer.hpp"
#include "alamo/render/scene_anim.hpp"
#include "renderer_core.hpp"
#include "alamo/render/sim_beams.hpp"
#include "alamo/render/sim_view.hpp"
#include "alamo/render/snapshot_exchange.hpp"
#include "alamo/render/stream_trace.hpp"
#include "alamo/sim/battle_catalog.hpp"
#include "alamo/sim/game_modes.hpp"
#include "alamo/tactical/movement/space_avoid.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/vfs/vfs.hpp"
#ifdef ALAMO_STREAM_TEST_HAVE_PARTICLES
#include "alamo/render/particles/particle_data.hpp"
#endif
#ifdef ALAMO_STREAM_TEST_HAVE_GALACTIC
#include "alamo/render/galactic/galactic_view.hpp"
#endif

using namespace alamo;
namespace fs = std::filesystem;
using ::alamo::test::g_fail;
using ::alamo::test::write_file;

namespace {

using Bytes = std::vector<uint8_t>;

struct ByteBuilder {
    Bytes b;
    template <class T>
    ByteBuilder& put(T v) {
        const size_t at = b.size();
        b.resize(at + sizeof v);
        std::memcpy(b.data() + at, &v, sizeof v);
        return *this;
    }
    ByteBuilder& str(const char* s) {
        b.insert(b.end(), s, s + std::strlen(s));
        b.push_back(0);
        return *this;
    }
    ByteBuilder& raw(const Bytes& o) {
        b.insert(b.end(), o.begin(), o.end());
        return *this;
    }
    ByteBuilder& pad_to(size_t n) {
        b.resize(std::max(b.size(), n), 0);
        return *this;
    }
};

Bytes chunk(uint32_t id, const Bytes& payload, bool children) {
    return ByteBuilder().put(id).put(static_cast<uint32_t>(payload.size()) | (children ? 0x80000000u : 0u)).raw(payload).b;
}

Bytes mini(uint8_t id, const Bytes& payload) {
    Bytes v{id, static_cast<uint8_t>(payload.size())};
    v.insert(v.end(), payload.begin(), payload.end());
    return v;
}

template <class T>
Bytes bytes_of(T v) {
    return ByteBuilder().put(v).b;
}

Bytes cat(std::initializer_list<Bytes> list) {
    Bytes out;
    for (const auto& v : list) out.insert(out.end(), v.begin(), v.end());
    return out;
}

// Builds a valid synthetic ALO model with collision-enabled mesh geometry (for both AvoidModel and ModelAsset).
Bytes make_synthetic_alo(const char* mesh_name, const char* effect_name, float half_x, float half_y, float half_z) {
    ByteBuilder hdr;
    hdr.put(1u).pad_to(128);
    ByteBuilder bone_info;
    bone_info.put(int32_t(-1)).put(1u).put(0u);
    const float ident[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    for (float f : ident) bone_info.put(f);
    const Bytes skel = chunk(0x200,
                             cat({chunk(0x201, hdr.b, false),
                                  chunk(0x202, cat({chunk(0x203, ByteBuilder().str("Root").b, false),
                                                    chunk(0x206, bone_info.b, false)}),
                                        true)}),
                             true);

    ByteBuilder mi;
    mi.put(1u);
    mi.put(-half_x).put(-half_y).put(-half_z).put(half_x).put(half_y).put(half_z);
    mi.put(0u).put(0u).put(1u).pad_to(128);  // collision_enabled = 1
    Bytes mat = chunk(0x10101, ByteBuilder().str(effect_name).b, false);
    ByteBuilder diffuse;
    diffuse.put(1.0f).put(0.8f).put(0.6f).put(1.0f);
    mat = cat({mat, chunk(0x10106, cat({mini(1, ByteBuilder().str("Diffuse").b), mini(2, diffuse.b)}), false)});

    const float verts[4][3] = {
        {-half_x, -half_y, 0.0f},
        {half_x, -half_y, 0.0f},
        {half_x, half_y, half_z},
        {-half_x, half_y, -half_z},
    };
    const uint16_t idx[6] = {0, 1, 2, 0, 2, 3};
    ByteBuilder si;
    si.put(4u).put(2u).pad_to(128);
    ByteBuilder vb;
    for (int i = 0; i < 4; ++i) {
        vb.put(verts[i][0]).put(verts[i][1]).put(verts[i][2]);
        vb.put(0.0f).put(0.0f).put(1.0f);
        vb.put(i & 1 ? 1.0f : 0.0f).put(i >= 2 ? 1.0f : 0.0f);
        for (int k = 0; k < 6; ++k) vb.put(0.0f);  // uv1..3
        vb.put(1.0f).put(0.0f).put(0.0f);         // tangent
        vb.put(0.0f).put(1.0f).put(0.0f);         // binormal
        vb.put(1.0f).put(1.0f).put(1.0f).put(1.0f);
        vb.put(1.0f).put(1.0f).put(1.0f).put(1.0f);
        vb.put(0u).put(0u).put(0u).put(0u);
        vb.put(1.0f).put(0.0f).put(0.0f).put(0.0f);
    }
    ByteBuilder ib;
    for (uint16_t id : idx) ib.put(id);
    const Bytes sub = cat({chunk(0x10001, si.b, false), chunk(0x10002, ByteBuilder().str("alD3dVertNU2").b, false),
                           chunk(0x10007, vb.b, false), chunk(0x10004, ib.b, false)});
    const Bytes mesh = chunk(0x400,
                             cat({chunk(0x401, ByteBuilder().str(mesh_name).b, false), chunk(0x402, mi.b, false),
                                  chunk(0x10100, mat, true), chunk(0x10000, sub, true)}),
                             true);
    const Bytes conn = chunk(
        0x600,
        cat({chunk(0x601, cat({mini(1, bytes_of(1u)), mini(4, bytes_of(1u))}), false),
             chunk(0x602, cat({mini(2, bytes_of(0u)), mini(3, bytes_of(0u))}), false),
             chunk(0x603, cat({mini(5, ByteBuilder().str("pgw_thruster").b), mini(6, bytes_of(0u))}), false)}),
        true);
    return cat({skel, mesh, conn});
}

Bytes make_synthetic_particle_alo(const char* name, uint8_t leave_particles) {
    return chunk(0x900,
                 cat({chunk(0x0, ByteBuilder().str(name).b, false), chunk(0x1, bytes_of(7u), false),
                      chunk(0x2, bytes_of(leave_particles), false)}),
                 true);
}

// Well-formed minimal fx_2_0 shader binary (float4 param + technique/pass with ZWRITEENABLE = 0).
Bytes make_synthetic_fxo(uint32_t zwrite) {
    const uint32_t one = std::bit_cast<uint32_t>(1.0f);
    const std::vector<uint32_t> data = {0,
                                        3, 1, 0, 0, 0, 4, 1,  // @4  float4 typedef
                                        one, one, one, one,   // @32 value
                                        2, 0, 0, 0, 0, 1, 1,  // @48 int typedef
                                        zwrite};              // @76 value
    const std::vector<uint32_t> header = {1, 1, 0, 0, 4, 32, 0, 0, 0, 0, 1, 0, 0, 1, 3, 0, 48, 76, 0, 0};
    ByteBuilder w;
    w.put(0xFEFF0901u).put(static_cast<uint32_t>(data.size() * 4));
    for (uint32_t v : data) w.put(v);
    for (uint32_t v : header) w.put(v);
    return w.b;
}

void write_bytes_file(const fs::path& p, const Bytes& b) {
    write_file(p, std::string_view(reinterpret_cast<const char*>(b.data()), b.size()));
}

void write_meg(const fs::path& p, const std::vector<std::pair<std::string, Bytes>>& files) {
    const uint32_t n = static_cast<uint32_t>(files.size());
    ByteBuilder head;
    head.put(n).put(n);
    for (const auto& [name, _] : files) {
        head.put(static_cast<uint16_t>(name.size()));
        head.b.insert(head.b.end(), name.begin(), name.end());
    }
    struct Rec {
        uint32_t crc;
        uint32_t idx;
    };
    std::vector<Rec> recs;
    recs.reserve(n);
    for (uint32_t i = 0; i < n; ++i) recs.push_back({meg::name_crc(files[i].first), i});
    std::sort(recs.begin(), recs.end(), [](const Rec& a, const Rec& b) { return a.crc < b.crc; });
    uint32_t offset = static_cast<uint32_t>(head.b.size()) + 20u * n;
    ByteBuilder table, data;
    for (uint32_t i = 0; i < n; ++i) {
        const Bytes& payload = files[recs[i].idx].second;
        table.put(recs[i].crc).put(i).put(static_cast<uint32_t>(payload.size())).put(offset).put(recs[i].idx);
        offset += static_cast<uint32_t>(payload.size());
        data.raw(payload);
    }
    write_bytes_file(p, cat({head.b, table.b, data.b}));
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

// CPU backend for ModelStreamer that records thread IDs, supports deterministic upload blocking gates,
// and models FrameRing-deferred GPU resource retirement through the last frame in flight.
class RecordingBackend final : public render::ModelStreamer::Backend {
public:
    explicit RecordingBackend(std::thread::id main_tid) : main_tid_(main_tid) {}

    struct FrameFence {
        RecordingBackend* backend = nullptr;
        uint64_t value = 0;
        bool active = false;
        void complete() {
            if (!active || !backend) return;
            active = false;
            backend->complete_frame(value);
        }
    };

    FrameFence begin_frame() {
        std::lock_guard<std::mutex> lk(mu_);
        const uint64_t v = ++submitted_frame_;
        in_flight_frames_.insert(v);
        return FrameFence{this, v, true};
    }

    void complete_frame(uint64_t value) {
        std::lock_guard<std::mutex> lk(mu_);
        in_flight_frames_.erase(value);
        while (!in_flight_frames_.empty() && *in_flight_frames_.begin() <= completed_frame_) {
            in_flight_frames_.erase(in_flight_frames_.begin());
        }
        completed_frame_ = in_flight_frames_.empty() ? submitted_frame_ : (*in_flight_frames_.begin() - 1);
        collect_deferred_locked();
    }

    void collect_deferred() {
        std::lock_guard<std::mutex> lk(mu_);
        collect_deferred_locked();
    }

    // Block the next upload_model() call until release_gate() is invoked.
    void arm_gate() {
        std::lock_guard<std::mutex> lk(mu_);
        gate_armed_ = true;
        gate_entered_ = false;
        gate_released_ = false;
    }

    bool wait_gate_entered(int timeout_ms = 5000) {
        std::unique_lock<std::mutex> lk(mu_);
        return cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), [&] { return gate_entered_; });
    }

    void release_gate() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            gate_released_ = true;
        }
        cv_.notify_all();
    }

    bool upload_model(std::shared_ptr<const assets::ModelAsset> model, const render::TextureSource&, render::GpuModel& out,
                      jobs::JobSystem*, std::string* error) override {
        if (!model) {
            if (error) *error = "no model";
            return false;
        }
        const bool on_main = std::this_thread::get_id() == main_tid_;
        if (on_main) upload_on_main_.fetch_add(1, std::memory_order_relaxed);
        else upload_on_worker_.fetch_add(1, std::memory_order_relaxed);

        bool should_block = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (gate_armed_) {
                gate_armed_ = false;
                gate_entered_ = true;
                should_block = true;
            }
        }
        if (should_block) {
            cv_.notify_all();
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&] { return gate_released_; });
        }

        const uint64_t uid = next_uid_.fetch_add(1, std::memory_order_relaxed) + 1;
        out = render::GpuModel{};
        out.uid = uid;
        out.asset = std::move(model);
        out.buffers_ready = true;
        {
            std::lock_guard<std::mutex> lk(mu_);
            live_gpu_uids_.insert(uid);
        }
        return true;
    }

    void prepare_pipelines(const render::GpuModel& m) override {
        if (std::this_thread::get_id() != main_tid_) bad_thread_ops_.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lk(mu_);
        prepared_uids_.push_back(m.uid);
    }

    bool make_resident(render::GpuModel& m) override {
        if (std::this_thread::get_id() != main_tid_) bad_thread_ops_.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lk(mu_);
        resident_uids_.push_back(m.uid);
        return true;
    }

    bool finish_uploads(const render::GpuModel&) override {
        if (std::this_thread::get_id() != main_tid_) bad_thread_ops_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    void destroy_model(render::GpuModel& m) override {
        if (std::this_thread::get_id() != main_tid_) {
            destroy_on_worker_.fetch_add(1, std::memory_order_relaxed);
            bad_thread_ops_.fetch_add(1, std::memory_order_relaxed);
        } else {
            destroy_on_main_.fetch_add(1, std::memory_order_relaxed);
        }
        if (m.uid != 0) {
            std::lock_guard<std::mutex> lk(mu_);
            const uint64_t retire_at = in_flight_frames_.empty() ? completed_frame_ : submitted_frame_;
            if (retire_at <= completed_frame_) {
                live_gpu_uids_.erase(m.uid);
                freed_uids_.push_back(m.uid);
            } else {
                deferred_frees_.push_back({m.uid, retire_at});
            }
        }
        m = render::GpuModel{};
    }

    void retry_texture_slots(render::GpuModel&) override {
        if (std::this_thread::get_id() != main_tid_) bad_thread_ops_.fetch_add(1, std::memory_order_relaxed);
    }

    uint32_t upload_on_main() const { return upload_on_main_.load(std::memory_order_relaxed); }
    uint32_t upload_on_worker() const { return upload_on_worker_.load(std::memory_order_relaxed); }
    uint32_t destroy_on_main() const { return destroy_on_main_.load(std::memory_order_relaxed); }
    uint32_t destroy_on_worker() const { return destroy_on_worker_.load(std::memory_order_relaxed); }
    uint32_t bad_thread_ops() const { return bad_thread_ops_.load(std::memory_order_relaxed); }

    size_t live_gpu_count() const {
        std::lock_guard<std::mutex> lk(mu_);
        return live_gpu_uids_.size();
    }
    size_t deferred_free_count() const {
        std::lock_guard<std::mutex> lk(mu_);
        return deferred_frees_.size();
    }
    bool was_resident(uint64_t uid) const {
        std::lock_guard<std::mutex> lk(mu_);
        return std::find(resident_uids_.begin(), resident_uids_.end(), uid) != resident_uids_.end();
    }
    bool was_prepared(uint64_t uid) const {
        std::lock_guard<std::mutex> lk(mu_);
        return std::find(prepared_uids_.begin(), prepared_uids_.end(), uid) != prepared_uids_.end();
    }
    size_t resident_count() const {
        std::lock_guard<std::mutex> lk(mu_);
        return resident_uids_.size();
    }

private:
    void collect_deferred_locked() {
        size_t w = 0;
        for (size_t i = 0; i < deferred_frees_.size(); ++i) {
            if (deferred_frees_[i].retire_at <= completed_frame_) {
                live_gpu_uids_.erase(deferred_frees_[i].uid);
                freed_uids_.push_back(deferred_frees_[i].uid);
            } else {
                deferred_frees_[w++] = deferred_frees_[i];
            }
        }
        deferred_frees_.resize(w);
    }

    std::thread::id main_tid_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool gate_armed_ = false;
    bool gate_entered_ = false;
    bool gate_released_ = false;
    std::atomic<uint64_t> next_uid_{0};
    std::atomic<uint32_t> upload_on_main_{0};
    std::atomic<uint32_t> upload_on_worker_{0};
    std::atomic<uint32_t> destroy_on_main_{0};
    std::atomic<uint32_t> destroy_on_worker_{0};
    std::atomic<uint32_t> bad_thread_ops_{0};
    uint64_t submitted_frame_ = 0;
    uint64_t completed_frame_ = 0;
    std::set<uint64_t> in_flight_frames_;
    std::set<uint64_t> live_gpu_uids_;
    std::vector<uint64_t> prepared_uids_;
    std::vector<uint64_t> resident_uids_;
    std::vector<uint64_t> freed_uids_;
    struct DeferredFree {
        uint64_t uid = 0;
        uint64_t retire_at = 0;
    };
    std::vector<DeferredFree> deferred_frees_;
};

struct FixturePaths {
    fs::path root;
    fs::path foc;
    fs::path mod;
};

FixturePaths build_stream_fixture(const fs::path& base_dir, const char* subdir) {
    FixturePaths p;
    p.root = base_dir / subdir;
    std::error_code ec;
    fs::remove_all(p.root, ec);
    p.foc = p.root / "corruption";
    p.mod = p.foc / "Mods" / "ReinfMod";

    write_file(p.foc / "StarWarsG.exe", "MZ");
    write_file(p.foc / "Data" / "MegaFiles.xml",
               "<Mega_Files><File>Data\\Models.meg</File><File>Data\\Shaders.meg</File></Mega_Files>\n");

    const Bytes ship_alo = make_synthetic_alo("Hull_Reinf", "ReinfHull.fx", 12.0f, 24.0f, 6.0f);
    const Bytes escort_alo_old = make_synthetic_alo("Hull_Old", "ReinfHull.fx", 4.0f, 4.0f, 2.0f);
    const Bytes escort_alo_mod = make_synthetic_alo("Hull_Mod", "ReinfShield.fx", 8.0f, 15.0f, 5.0f);
    const Bytes part_meg = make_synthetic_particle_alo("P_REINF_ENGINE", 1);
    const Bytes part_loose = make_synthetic_particle_alo("P_LOOSE_TRAIL", 0);
    const Bytes fxo_hull = make_synthetic_fxo(0);
    const Bytes fxo_shield = make_synthetic_fxo(1);

    write_meg(p.foc / "Data" / "Models.meg",
              {{"DATA\\ART\\MODELS\\REINF_SHIP.ALO", ship_alo},
               {"DATA\\ART\\MODELS\\REINF_ESCORT.ALO", escort_alo_old},
               {"DATA\\ART\\MODELS\\P_REINF_ENGINE.ALO", part_meg}});
    write_meg(p.foc / "Data" / "Shaders.meg", {{"DATA\\ART\\SHADERS\\REINFHULL.FXO", fxo_hull}});

    // Loose mod override for escort model, loose base particle, loose mod shader.
    write_bytes_file(p.mod / "Data" / "Art" / "Models" / "Reinf_Escort.alo", escort_alo_mod);
    write_bytes_file(p.foc / "Data" / "Art" / "Models" / "P_Loose_Trail.alo", part_loose);
    write_bytes_file(p.mod / "Data" / "Art" / "Shaders" / "ReinfShield.fxo", fxo_shield);
    // GameObjectTypes XML for BattleCatalog & TacticalMode.
    write_file(p.foc / "Data" / "XML" / "GameObjectFiles.xml",
               "<GameObjectFiles><File>ReinfTypes.xml</File></GameObjectFiles>\n");
    write_file(p.foc / "Data" / "XML" / "ReinfTypes.xml",
               R"(<Types>
 <SpaceUnit Name="Reinf_Frigate">
  <Space_Model_Name>REINF_SHIP.ALO</Space_Model_Name>
  <Scale_Factor>1.5</Scale_Factor>
  <Tactical_Health>800</Tactical_Health>
  <Behavior>SELECTABLE</Behavior>
  <SpaceBehavior>STARSHIP_LOCOMOTOR</SpaceBehavior>
 </SpaceUnit>
 <SpaceUnit Name="Reinf_Escort">
  <Space_Model_Name>REINF_ESCORT.ALO</Space_Model_Name>
  <Scale_Factor>1.0</Scale_Factor>
  <Tactical_Health>400</Tactical_Health>
  <Behavior>SELECTABLE</Behavior>
  <SpaceBehavior>STARSHIP_LOCOMOTOR</SpaceBehavior>
 </SpaceUnit>
</Types>
)");
    return p;
}

std::unique_ptr<vfs::Vfs> open_fixture_vfs(const FixturePaths& p) {
    vfs::VfsConfig cfg;
    cfg.foc_root = path_to_utf8(p.foc);
    cfg.mod_search = {{vfs::ModSearchEntry::Kind::Path, path_to_utf8(p.mod)}};
    cfg.eaw_root = std::string();
    std::string err;
    return vfs::Vfs::create(cfg, &err);
}

struct LoadedTypes {
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    bool load(const FileProvider& files) {
        std::vector<std::string> diag;
        return raw.load(files, &diag) && types.build(raw, &files, &diag);
    }
};

// ------------------------------------------------------------------ Test 1: Concurrent cold reinforcement consumers
void test_concurrent_reinforcement_consumers(const fs::path& base_dir) {
    const FixturePaths fix = build_stream_fixture(base_dir, "reinf_concurrent");
    LoadedTypes lt;
    {
        auto vt = open_fixture_vfs(fix);
        CHECK(vt != nullptr && lt.load(*vt));
    }
    const objects::GameObjectTypes& types = lt.types;
    const objects::TypeIndex t_frigate = types.raw().find("Reinf_Frigate");
    const objects::TypeIndex t_escort = types.raw().find("Reinf_Escort");
    CHECK(t_frigate != objects::kNone && t_escort != objects::kNone);

    // 1. Serial reference run on a fresh VFS.
    tactical::movement::AvoidModel serial_avoid_frigate, serial_avoid_escort;
    tactical::Aabb serial_box_frigate{}, serial_box_escort{};
    size_t serial_model_verts_frigate = 0, serial_model_verts_escort = 0;
    size_t serial_effect_passes_hull = 0, serial_effect_passes_shield = 0;
#ifdef ALAMO_STREAM_TEST_HAVE_PARTICLES
    std::string serial_part_meg_name, serial_part_loose_name;
    bool serial_part_meg_leave = false, serial_part_loose_leave = true;
#endif
    {
        auto vs = open_fixture_vfs(fix);
        CHECK(vs != nullptr);
        if (!vs) return;
        sim::BattleCatalog cat(types, vs.get(), nullptr);
        const tactical::movement::AvoidModel* am_f = cat.avoid_model(t_frigate, true);
        const tactical::movement::AvoidModel* am_e = cat.avoid_model(t_escort, true);
        CHECK(am_f != nullptr && am_e != nullptr);
        if (!am_f || !am_e) return;
        serial_avoid_frigate = *am_f;
        serial_avoid_escort = *am_e;
        CHECK(!serial_avoid_frigate.meshes.empty() && !serial_avoid_escort.meshes.empty());
        // Verify mod loose override won for Reinf_Escort (bound_h.x == 8.0 vs old MEG 4.0).
        CHECK(std::fabs(serial_avoid_escort.bound_h.x - 8.0f) < 1e-3f);
        CHECK(std::fabs(serial_avoid_frigate.bound_h.x - 12.0f) < 1e-3f);

        objects::IdCounter ids;
        sim::SpaceMode mode(types, ids, 2);
        mode.set_model_source([&cat](objects::TypeIndex t) {
            sim::TacticalMode::ModelRef r;
            r.model = cat.shared_avoid_model(t, true);
            r.known = r.model != nullptr;
            return r;
        });
        objects::SpawnParams sp;
        sp.type = t_frigate;
        sp.position = {10.0f, 20.0f, 0.0f};
        const objects::ObjectHandle hf = mode.spawn(sp);
        sp.type = t_escort;
        sp.position = {-15.0f, 5.0f, 2.0f};
        const objects::ObjectHandle he = mode.spawn(sp);
        serial_box_frigate = mode.bounds_of(hf);
        serial_box_escort = mode.bounds_of(he);

        render::EffectCache effects(vs.get());
        assets::AssetCache ac(*vs, effects.model_load_options());
        jobs::JobSystem serial_js(jobs::JobSystemConfig{0});
        RecordingBackend backend(std::this_thread::get_id());
        render::ModelStreamer streamer(backend, ac, serial_js);
        const uint32_t h1 = streamer.request("REINF_SHIP.ALO");
        const uint32_t h2 = streamer.request("REINF_ESCORT.ALO");
        streamer.finish_pending();
        CHECK(streamer.state(h1) == render::ModelStreamer::State::Ready);
        CHECK(streamer.state(h2) == render::ModelStreamer::State::Ready);
        const render::GpuModel* gm1 = streamer.model(h1);
        const render::GpuModel* gm2 = streamer.model(h2);
        CHECK(gm1 && gm1->asset && !gm1->asset->submeshes.empty());
        CHECK(gm2 && gm2->asset && !gm2->asset->submeshes.empty());
        if (gm1 && gm1->asset && !gm1->asset->submeshes.empty()) serial_model_verts_frigate = gm1->asset->submeshes[0].vertex_count;
        if (gm2 && gm2->asset && !gm2->asset->submeshes.empty()) serial_model_verts_escort = gm2->asset->submeshes[0].vertex_count;
        streamer.destroy_all();

        const auto eh = effects.get("ReinfHull.fx");
        const auto es = effects.get("ReinfShield.fx");
        CHECK(eh != nullptr && es != nullptr);
        if (eh) serial_effect_passes_hull = eh->passes.size();
        if (es) serial_effect_passes_shield = es->passes.size();

#ifdef ALAMO_STREAM_TEST_HAVE_PARTICLES
        render::particles::ParticleLibrary plib(vs.get());
        const auto pm = plib.get("P_REINF_ENGINE.ALO");
        const auto pl = plib.get("P_LOOSE_TRAIL.ALO");
        CHECK(pm != nullptr && pl != nullptr);
        CHECK(plib.get("REINF_SHIP.ALO") == nullptr);  // model ALO, not a particle
        if (pm) {
            serial_part_meg_name = pm->name;
            serial_part_meg_leave = pm->leave_particles;
        }
        if (pl) {
            serial_part_loose_name = pl->name;
            serial_part_loose_leave = pl->leave_particles;
        }
#endif
    }

    // 2. Concurrent cold pass: avoidance construction + TacticalMode::model_ref + ModelStreamer +
    //    ParticleLibrary + EffectCache all collide simultaneously on a brand-new cold VFS.
    {
        auto vc = open_fixture_vfs(fix);
        CHECK(vc != nullptr);
        if (!vc) return;
        sim::BattleCatalog cat(types, vc.get(), nullptr);
        objects::IdCounter ids;
        sim::SpaceMode mode(types, ids, 2);
        // Spawn objects BEFORE attaching model_source so their types remain cold until the barrier releases.
        objects::SpawnParams sp;
        sp.type = t_frigate;
        sp.position = {10.0f, 20.0f, 0.0f};
        const objects::ObjectHandle hf = mode.spawn(sp);
        sp.type = t_escort;
        sp.position = {-15.0f, 5.0f, 2.0f};
        const objects::ObjectHandle he = mode.spawn(sp);

        std::atomic<uint32_t> source_calls_frigate{0};
        std::atomic<uint32_t> source_calls_escort{0};
        mode.set_model_source([&](objects::TypeIndex t) {
            if (t == t_frigate) source_calls_frigate.fetch_add(1, std::memory_order_relaxed);
            if (t == t_escort) source_calls_escort.fetch_add(1, std::memory_order_relaxed);
            sim::TacticalMode::ModelRef r;
            r.model = cat.shared_avoid_model(t, true);
            r.known = r.model != nullptr;
            return r;
        });

        render::EffectCache effects(vc.get());
        assets::AssetCache ac(*vc, effects.model_load_options());
        jobs::JobSystemConfig jcfg;
        jcfg.workers = 2;
        jcfg.background_workers = 2;
        jobs::JobSystem js(jcfg);
        RecordingBackend backend(std::this_thread::get_id());
        render::ModelStreamer streamer(backend, ac, js);
#ifdef ALAMO_STREAM_TEST_HAVE_PARTICLES
        render::particles::ParticleLibrary plib(vc.get());
        plib.set_job_system(&js);
#endif

        ReusableBarrier barrier(5);  // 2 avoidance threads + 1 particle thread + 1 shader thread + main streamer thread
        std::atomic<int> bad{0};
        std::atomic<const tactical::movement::AvoidModel*> seen_f[2] = {nullptr, nullptr};
        std::atomic<const tactical::movement::AvoidModel*> seen_e[2] = {nullptr, nullptr};

        auto same_aabb = [](const tactical::Aabb& a, const tactical::Aabb& b) {
            return std::fabs(a.min.x - b.min.x) < 1e-4f && std::fabs(a.min.y - b.min.y) < 1e-4f &&
                   std::fabs(a.min.z - b.min.z) < 1e-4f && std::fabs(a.max.x - b.max.x) < 1e-4f &&
                   std::fabs(a.max.y - b.max.y) < 1e-4f && std::fabs(a.max.z - b.max.z) < 1e-4f;
        };

        // Two threads concurrently racing on BattleCatalog::avoid_model and TacticalMode::model_ref / bounds_of / obstacle_of.
        std::vector<std::thread> threads;
        for (int k = 0; k < 2; ++k) {
            threads.emplace_back([&, k] {
                barrier.arrive_and_wait();
                // Interleave non-resolving and resolving reads on the same cold TacticalMode entries.
                tactical::movement::AvoidObstacle probe{};
                (void)mode.obstacle_of(hf, probe, false);
                const tactical::movement::AvoidModel* af = cat.avoid_model(t_frigate, true);
                const tactical::movement::AvoidModel* ae = cat.avoid_model(t_escort, true);
                seen_f[k].store(af, std::memory_order_release);
                seen_e[k].store(ae, std::memory_order_release);
                const tactical::Aabb bf = mode.bounds_of(hf);
                const tactical::Aabb be = mode.bounds_of(he);
                if (!af || !ae || !same_aabb(bf, serial_box_frigate) || !same_aabb(be, serial_box_escort)) ++bad;
                if (af && (std::fabs(af->bound_h.x - serial_avoid_frigate.bound_h.x) > 1e-4f ||
                           af->meshes.size() != serial_avoid_frigate.meshes.size()))
                    ++bad;
                if (ae && (std::fabs(ae->bound_h.x - serial_avoid_escort.bound_h.x) > 1e-4f ||
                           ae->meshes.size() != serial_avoid_escort.meshes.size()))
                    ++bad;
                tactical::movement::AvoidObstacle of{}, oe{};
                if (!mode.obstacle_of(hf, of, false) || of.model != af) ++bad;
                if (!mode.obstacle_of(he, oe, false) || oe.model != ae) ++bad;
            });
        }

        // Particle loader thread (async + direct get + model probe against the same VFS).
        threads.emplace_back([&] {
            barrier.arrive_and_wait();
#ifdef ALAMO_STREAM_TEST_HAVE_PARTICLES
            bool p1 = false, p2 = false;
            (void)plib.get_async("P_REINF_ENGINE.ALO", p1);
            (void)plib.get_async("P_LOOSE_TRAIL.ALO", p2);
            const auto pm = plib.get("P_REINF_ENGINE.ALO");
            const auto pl = plib.get("P_LOOSE_TRAIL.ALO");
            const auto non_p = plib.get("REINF_SHIP.ALO");
            if (!pm || pm->name != serial_part_meg_name || pm->leave_particles != serial_part_meg_leave) ++bad;
            if (!pl || pl->name != serial_part_loose_name || pl->leave_particles != serial_part_loose_leave) ++bad;
            if (non_p != nullptr) ++bad;
#else
            std::vector<uint8_t> raw;
            if (!vc->read("Data\\Art\\Models\\P_REINF_ENGINE.ALO", raw) || raw.empty()) ++bad;
#endif
        });

        // Shader reader thread hitting the same EffectCache while ModelStreamer workers also query vertex_type_override.
        threads.emplace_back([&] {
            barrier.arrive_and_wait();
            const auto eh = effects.get("ReinfHull.fx");
            const auto es = effects.get("ReinfShield.fx");
            if (!eh || eh->passes.size() != serial_effect_passes_hull) ++bad;
            if (!es || es->passes.size() != serial_effect_passes_shield) ++bad;
            std::vector<uint8_t> raw;
            if (!vc->read("Data\\Art\\Shaders\\ReinfHull.fxo", raw) || raw.empty()) ++bad;
        });

        // Main thread launches ModelStreamer requests for the exact same unseen models simultaneously.
        barrier.arrive_and_wait();
        const uint32_t h1 = streamer.request("REINF_SHIP.ALO");
        const uint32_t h2 = streamer.request("REINF_ESCORT.ALO");
        CHECK(backend.upload_on_main() == 0);  // never synchronous while workers exist
        for (int spin = 0; spin < 5000 && (streamer.state(h1) != render::ModelStreamer::State::Ready ||
                                           streamer.state(h2) != render::ModelStreamer::State::Ready);
             ++spin) {
            streamer.update();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        for (auto& th : threads) th.join();

        CHECK(bad.load() == 0);
        // First-use synchronization: each TacticalMode type resolved via model_source_ AT MOST ONCE.
        CHECK(source_calls_frigate.load() == 1);
        CHECK(source_calls_escort.load() == 1);
        // Single-flight pointer identity across concurrent BattleCatalog::avoid_model callers.
        CHECK(seen_f[0].load() != nullptr && seen_f[0].load() == seen_f[1].load());
        CHECK(seen_e[0].load() != nullptr && seen_e[0].load() == seen_e[1].load());
        // ModelStreamer dispatched asynchronously to worker threads (zero synchronous fallback).
        CHECK(backend.upload_on_worker() == 2 && backend.upload_on_main() == 0);
        CHECK(backend.bad_thread_ops() == 0);
        CHECK(streamer.state(h1) == render::ModelStreamer::State::Ready);
        CHECK(streamer.state(h2) == render::ModelStreamer::State::Ready);
        const render::GpuModel* gm1 = streamer.model(h1);
        const render::GpuModel* gm2 = streamer.model(h2);
        CHECK(gm1 && gm1->asset && gm1->asset->submeshes[0].vertex_count == serial_model_verts_frigate);
        CHECK(gm2 && gm2->asset && gm2->asset->submeshes[0].vertex_count == serial_model_verts_escort);

        streamer.destroy_all();
        CHECK(backend.destroy_on_worker() == 0 && backend.live_gpu_count() == 0);
    }

    std::error_code ec;
    fs::remove_all(fix.root, ec);
}

// ------------------------------------------------------------------ Test 2: Resize / unload / replacement & late completions
void test_generation_retirement_and_main_thread_teardown(const fs::path& base_dir) {
    const FixturePaths fix = build_stream_fixture(base_dir, "reinf_teardown");
    auto vfs_ptr = open_fixture_vfs(fix);
    CHECK(vfs_ptr != nullptr);
    if (!vfs_ptr) return;

    assets::AssetCache ac(*vfs_ptr);
    jobs::JobSystemConfig jcfg;
    jcfg.workers = 2;
    jcfg.background_workers = 2;
    jobs::JobSystem js(jcfg);
    RecordingBackend backend(std::this_thread::get_id());
    render::ModelStreamer streamer(backend, ac, js);

    // Case A: Scene replacement while Generation 1 upload is mid-flight on a worker.
    CHECK(streamer.generation() == 1);
    backend.arm_gate();
    const uint32_t h_gen1 = streamer.request("REINF_SHIP.ALO");
    CHECK(backend.wait_gate_entered());

    // Replace scene -> Generation 2 while Gen 1 worker is still parked inside upload_model().
    const uint64_t gen2 = streamer.retire_generation();
    CHECK(gen2 == 2 && streamer.generation() == 2);
    CHECK(streamer.retired_pending() == 1);
    // Stale handle from Gen 1 is immediately rejected.
    CHECK(streamer.state(h_gen1) == render::ModelStreamer::State::Failed);
    CHECK(streamer.model(h_gen1) == nullptr);

    // Replacement scene requests the SAME model asset -> gets a distinct handle and completes cleanly.
    const uint32_t h_gen2 = streamer.request("REINF_SHIP.ALO");
    CHECK(h_gen2 != h_gen1);
    for (int spin = 0; spin < 2000 && streamer.state(h_gen2) != render::ModelStreamer::State::Ready; ++spin) {
        streamer.update();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(streamer.state(h_gen2) == render::ModelStreamer::State::Ready);
    const render::GpuModel* m_gen2 = streamer.model(h_gen2);
    CHECK(m_gen2 != nullptr);
    const uint64_t gen2_uid = m_gen2 ? m_gen2->uid : 0;
    CHECK(gen2_uid != 0 && backend.was_resident(gen2_uid));
    const size_t resident_before_late = backend.resident_count();

    // Release Gen 1's late worker completion: worker must NOT destroy GPU resources; main thread rejects and retires it.
    backend.release_gate();
    streamer.wait_jobs();
    CHECK(backend.destroy_on_worker() == 0);
    CHECK(streamer.retired_pending() == 1);  // still waiting for main-thread collect_retired / update
    streamer.update();
    CHECK(streamer.retired_pending() == 0);
    CHECK(streamer.stale_completions_rejected() == 1);
    CHECK(backend.destroy_on_worker() == 0);
    CHECK(backend.destroy_on_main() >= 1);
    // Late completion was never prepared or made resident, and never disturbed Gen 2's active entry.
    CHECK(backend.resident_count() == resident_before_late);
    CHECK(streamer.state(h_gen2) == render::ModelStreamer::State::Ready);
    CHECK(streamer.model(h_gen2) == m_gen2 && m_gen2->uid == gen2_uid);

    // Case B: Resize + Unload while 2 frames are in flight and another streaming job is mid-upload.
    auto frame1 = backend.begin_frame();
    auto frame2 = backend.begin_frame();
    backend.arm_gate();
    const uint32_t h_gen2_escort = streamer.request("REINF_ESCORT.ALO");
    CHECK(backend.wait_gate_entered());

    // Simulate resize (retire -> Gen 3), immediate request in Gen 3, then unload (retire -> Gen 4).
    const uint64_t gen3 = streamer.retire_generation();
    CHECK(gen3 == 3);
    CHECK(streamer.state(h_gen2) == render::ModelStreamer::State::Failed);
    CHECK(streamer.state(h_gen2_escort) == render::ModelStreamer::State::Failed);
    // Gen 2's resident model was already finished, so destroy_model ran on main thread and deferred GPU free behind frame2.
    CHECK(backend.deferred_free_count() == 1 && backend.live_gpu_count() >= 1);

    const uint32_t h_gen3 = streamer.request("REINF_SHIP.ALO");
    CHECK(h_gen3 != h_gen1 && h_gen3 != h_gen2);
    const uint64_t gen4 = streamer.retire_generation();
    CHECK(gen4 == 4);
    CHECK(streamer.state(h_gen3) == render::ModelStreamer::State::Failed);

    backend.release_gate();
    streamer.wait_jobs();
    streamer.update();
    CHECK(streamer.retired_pending() == 0);
    CHECK(streamer.stale_completions_rejected() >= 2);
    CHECK(backend.destroy_on_worker() == 0 && backend.bad_thread_ops() == 0);

    // Vulkan resources stay alive while Frame 1 and Frame 2 are still in flight!
    CHECK(backend.deferred_free_count() >= 2 && backend.live_gpu_count() >= 2);
    frame1.complete();
    CHECK(backend.deferred_free_count() >= 2 && backend.live_gpu_count() >= 2);  // Frame 2 still in flight
    frame2.complete();
    CHECK(backend.deferred_free_count() == 0 && backend.live_gpu_count() == 0);  // Retired cleanly after last frame!

    // Case C: Old handles never alias new handles after destroy_all().
    const uint32_t h_gen4 = streamer.request("REINF_SHIP.ALO");
    streamer.finish_pending();
    CHECK(streamer.state(h_gen4) == render::ModelStreamer::State::Ready);
    streamer.destroy_all();
    const uint32_t h_gen5 = streamer.request("REINF_ESCORT.ALO");
    streamer.finish_pending();
    CHECK(h_gen5 != h_gen4);
    CHECK(streamer.state(h_gen4) == render::ModelStreamer::State::Failed && streamer.model(h_gen4) == nullptr);
    CHECK(streamer.state(h_gen5) == render::ModelStreamer::State::Ready && streamer.model(h_gen5) != nullptr);
    streamer.destroy_all();
    CHECK(backend.destroy_on_worker() == 0 && backend.bad_thread_ops() == 0 && backend.live_gpu_count() == 0);

    std::error_code ec;
    fs::remove_all(fix.root, ec);
}

// ------------------------------------------------------------------ Test 3: Worker dispatch vs zero-worker fallback
void test_worker_dispatch_and_zero_worker_fallback(const fs::path& base_dir) {
    const FixturePaths fix = build_stream_fixture(base_dir, "reinf_dispatch");
    auto vfs_ptr = open_fixture_vfs(fix);
    CHECK(vfs_ptr != nullptr);
    if (!vfs_ptr) return;

    auto poll_ready = [](render::ModelStreamer& s, uint32_t h) {
        for (int spin = 0; spin < 5000 && s.state(h) != render::ModelStreamer::State::Ready &&
                           s.state(h) != render::ModelStreamer::State::Failed;
             ++spin) {
            s.update();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };

    // 3a: Regular worker pool -> strictly async on worker thread (zero synchronous uploads).
    {
        assets::AssetCache ac(*vfs_ptr);
        jobs::JobSystem js(jobs::JobSystemConfig{2});
        RecordingBackend backend(std::this_thread::get_id());
        render::ModelStreamer streamer(backend, ac, js);
        const uint32_t h = streamer.request("REINF_SHIP.ALO");
        CHECK(backend.upload_on_main() == 0);
        poll_ready(streamer, h);
        CHECK(streamer.state(h) == render::ModelStreamer::State::Ready);
        CHECK(backend.upload_on_worker() == 1 && backend.upload_on_main() == 0);
        streamer.destroy_all();
    }

    // 3b: Hybrid pool (workers = 1, background_workers = 1) -> strictly async, no synchronous fallback!
    {
        assets::AssetCache ac(*vfs_ptr);
        jobs::JobSystemConfig cfg;
        cfg.workers = 1;
        cfg.background_workers = 1;
        jobs::JobSystem js(cfg);
        CHECK(js.worker_count() == 1 && js.background_worker_count() == 1);
        RecordingBackend backend(std::this_thread::get_id());
        render::ModelStreamer streamer(backend, ac, js);
        const uint32_t h = streamer.request("REINF_SHIP.ALO");
        CHECK(backend.upload_on_main() == 0);
        poll_ready(streamer, h);
        CHECK(streamer.state(h) == render::ModelStreamer::State::Ready);
        CHECK(backend.upload_on_worker() == 1 && backend.upload_on_main() == 0);
        streamer.destroy_all();
    }

    // 3c: Zero workers (workers = 0, background_workers = 0) -> synchronous load permitted.
    {
        assets::AssetCache ac(*vfs_ptr);
        jobs::JobSystemConfig cfg;
        cfg.workers = 0;
        cfg.background_workers = 0;
        jobs::JobSystem js(cfg);
        RecordingBackend backend(std::this_thread::get_id());
        render::ModelStreamer streamer(backend, ac, js);
        const uint32_t h = streamer.request("REINF_SHIP.ALO");
        CHECK(backend.upload_on_main() == 1 && backend.upload_on_worker() == 0);
        streamer.update();
        CHECK(streamer.state(h) == render::ModelStreamer::State::Ready);
        CHECK(backend.upload_on_main() == 1 && backend.upload_on_worker() == 0);
        streamer.destroy_all();
    }

    std::error_code ec;
    fs::remove_all(fix.root, ec);
}

// ------------------------------------------------------------------ Test 4: Pinned VFS & PublishedSnapshot across teardown
void test_pinned_vfs_and_published_snapshot_across_teardown(const fs::path& base_dir) {
    const FixturePaths fix = build_stream_fixture(base_dir, "reinf_pinned");

    // 4a: VFS pinned via shared_ptr stays valid through the last concurrent worker read after scene drops its handle.
    std::shared_ptr<vfs::Vfs> pinned_vfs = open_fixture_vfs(fix);
    CHECK(pinned_vfs != nullptr);
    if (!pinned_vfs) return;
    LoadedTypes lt;
    CHECK(lt.load(*pinned_vfs));
    const objects::GameObjectTypes& types = lt.types;
    const objects::TypeIndex t_frigate = types.raw().find("Reinf_Frigate");
    CHECK(t_frigate != objects::kNone);
    std::vector<uint8_t> expected_meg, expected_loose;
    CHECK(pinned_vfs->read("Data\\Art\\Models\\REINF_SHIP.ALO", expected_meg));
    CHECK(pinned_vfs->read("Data\\Art\\Models\\REINF_ESCORT.ALO", expected_loose));

    ReusableBarrier read_start(2);
    std::atomic<bool> worker_ok{false};
    std::thread reader([v = pinned_vfs, &read_start, &expected_meg, &expected_loose, &worker_ok] {
        read_start.arrive_and_wait();
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        std::vector<uint8_t> a, b;
        const bool ok_a = v->read("Data\\Art\\Models\\REINF_SHIP.ALO", a);
        const bool ok_b = v->read("Data\\Art\\Models\\REINF_ESCORT.ALO", b);
        worker_ok.store(ok_a && ok_b && a == expected_meg && b == expected_loose, std::memory_order_release);
    });
    read_start.arrive_and_wait();
    // Drop the caller's VFS reference while the worker is still about to read!
    std::weak_ptr<vfs::Vfs> weak_vfs = pinned_vfs;
    pinned_vfs.reset();
    CHECK(!weak_vfs.expired());
    reader.join();
    CHECK(worker_ok.load(std::memory_order_acquire));
    CHECK(weak_vfs.expired());

    // 4b: Keep an old PublishedSnapshot alive across full scene teardown (ModelStreamer + table + builder destroyed).
    auto scene_vfs = open_fixture_vfs(fix);
    CHECK(scene_vfs != nullptr);
    if (!scene_vfs) return;

    std::shared_ptr<const render::PublishedSnapshot> held_pub;
    std::vector<render::Instance> inst_before, bg_before;
    render::GpuModel surviving_model;
    {
        assets::AssetCache ac(*scene_vfs);
        surviving_model.asset = ac.model("REINF_SHIP.ALO");
        CHECK(surviving_model.asset != nullptr);
        jobs::JobSystem js(jobs::JobSystemConfig{2});
        RecordingBackend backend(std::this_thread::get_id());
        render::ModelStreamer streamer(backend, ac, js);

        auto table = std::make_shared<render::SnapshotTypeTable>();
        table->build(types, objects::ModeKind::Space);
        auto beams = std::make_shared<render::BeamStyleTable>();
        render::BeamConstants bc;
        beams->build(types, bc);

        auto streamed_models = std::make_unique<render::StreamedSimModels>(*table, streamer);
        auto snap = std::make_shared<render::SimSnapshot>();
        snap->tick = 42;
        render::SnapshotObject obj;
        obj.id = 777;
        obj.type = t_frigate;
        obj.position = {120.0f, -45.0f, 8.0f};
        snap->objects.push_back(obj);

        auto app = std::make_shared<render::PublishedAppearance>();
        app->hidden_meshes[obj.id] = {"Hull_Reinf"};
        app->emitter_overrides[obj.id] = render::PublishedEmitterOverride{0x0u, 0x08u};
        app->environment_index = 2;

        auto pub = std::make_shared<render::PublishedSnapshot>();
        pub->snapshot = snap;
        pub->table = table;
        pub->beam_styles = beams;
        pub->appearance = app;
        pub->timing.generation = 1;
        pub->timing.tick = 42;
        held_pub = pub;

        render::InterpolatedFrame frame_before;
        render::interpolate(nullptr, held_pub->snapshot, 1.0f, render::InterpMode::Original, frame_before);
        streamed_models->request(frame_before);
        streamer.finish_pending();

        render::SimInstanceBuilder builder(*held_pub->table);
        const auto ap = held_pub->appearance;
        builder.set_hidden_mesh_source([ap](objects::ObjectId id) { return ap->hidden_sub_objects(id); });
        builder.set_emitter_source([ap](objects::ObjectId id) {
            const auto ov = ap->emitter_override(id);
            return render::SimInstanceBuilder::EmitterOverride{ov.show, ov.hide};
        });
        render::SimInstanceStats st{};
        builder.build(frame_before, *streamed_models, inst_before, bg_before, &st);
        CHECK(inst_before.size() == 1 && st.script_hidden_meshes == 1 && st.script_emitters == 1);

        // Tear down the entire scene, streamer, and original capture tables while held_pub remains alive!
        streamer.retire_generation();
        streamer.destroy_all();
        streamed_models.reset();
        table.reset();
        beams.reset();
        scene_vfs.reset();
        CHECK(backend.live_gpu_count() == 0 && backend.destroy_on_worker() == 0);
    }

    // Old PublishedSnapshot + its pinned tables remain completely valid after full scene teardown!
    struct SurvivingModels final : render::SimModelSource {
        const render::GpuModel* m = nullptr;
        const render::GpuModel* type_model(objects::TypeIndex) override { return m; }
        const render::GpuModel* named_model(const std::string&) override { return m; }
    };
    SurvivingModels after_models;
    after_models.m = &surviving_model;

    render::InterpolatedFrame frame_after;
    render::interpolate(nullptr, held_pub->snapshot, 1.0f, render::InterpMode::Original, frame_after);
    render::SimInstanceBuilder builder_after(*held_pub->table);
    const auto ap_after = held_pub->appearance;
    builder_after.set_hidden_mesh_source([ap_after](objects::ObjectId id) { return ap_after->hidden_sub_objects(id); });
    builder_after.set_emitter_source([ap_after](objects::ObjectId id) {
        const auto ov = ap_after->emitter_override(id);
        return render::SimInstanceBuilder::EmitterOverride{ov.show, ov.hide};
    });
    std::vector<render::Instance> inst_after, bg_after;
    render::SimInstanceStats st_after{};
    builder_after.build(frame_after, after_models, inst_after, bg_after, &st_after);
    CHECK(inst_after.size() == 1 && inst_before.size() == 1);
    CHECK(st_after.script_hidden_meshes == 1 && st_after.script_emitters == 1);
    if (!inst_after.empty() && !inst_before.empty()) {
        CHECK(std::memcmp(&inst_after[0].transform, &inst_before[0].transform, sizeof(inst_before[0].transform)) == 0);
    }

    std::error_code ec;
    fs::remove_all(fix.root, ec);
}


// FileProvider wrapper that parks read() on a gate so async library/animator tests can retire a generation mid-load.
class GatedFileProvider final : public FileProvider {
public:
    explicit GatedFileProvider(const FileProvider* inner) : inner_(inner) {}

    void arm_gate() {
        std::lock_guard<std::mutex> lk(mu_);
        gate_armed_ = true;
        gate_entered_ = false;
        gate_released_ = false;
    }

    bool wait_gate_entered(int timeout_ms = 5000) {
        std::unique_lock<std::mutex> lk(mu_);
        return cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), [&] { return gate_entered_; });
    }

    void release_gate() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            gate_released_ = true;
        }
        cv_.notify_all();
    }

    uint32_t read_calls() const { return read_calls_.load(std::memory_order_acquire); }

    bool read(std::string_view path, std::vector<uint8_t>& out) const override {
        read_calls_.fetch_add(1, std::memory_order_relaxed);
        {
            std::unique_lock<std::mutex> lk(mu_);
            if (gate_armed_) {
                gate_armed_ = false;
                gate_entered_ = true;
                cv_.notify_all();
                cv_.wait(lk, [&] { return gate_released_; });
            }
        }
        return inner_ && inner_->read(path, out);
    }

    bool exists(std::string_view path) const override { return inner_ ? inner_->exists(path) : true; }
    std::string origin(std::string_view path) const override { return inner_ ? inner_->origin(path) : "gated-synthetic"; }

private:
    const FileProvider* inner_;
    mutable std::atomic<uint32_t> read_calls_{0};
    mutable std::mutex mu_;
    mutable std::condition_variable cv_;
    mutable bool gate_armed_ = false;
    mutable bool gate_entered_ = false;
    mutable bool gate_released_ = true;
};

// ------------------------------------------------------------------ Test 5: Repeated ModelStreamer retire cycles
void test_repeated_model_streamer_retire_cycles(const fs::path& base_dir) {
    const FixturePaths fix = build_stream_fixture(base_dir, "reinf_repeat_models");
    auto vfs_ptr = open_fixture_vfs(fix);
    CHECK(vfs_ptr != nullptr);
    if (!vfs_ptr) return;

    assets::AssetCache ac(*vfs_ptr);
    jobs::JobSystemConfig jcfg;
    jcfg.workers = 2;
    jcfg.background_workers = 2;
    jobs::JobSystem js(jcfg);
    RecordingBackend backend(std::this_thread::get_id());
    render::ModelStreamer streamer(backend, ac, js);

    constexpr int kCycles = 5;
    uint64_t expected_gen = 1;
    uint64_t prev_stale = 0;
    for (int i = 0; i < kCycles; ++i) {
        backend.arm_gate();
        const uint32_t h_a = streamer.request("REINF_SHIP.ALO");
        const uint32_t h_b = streamer.request("REINF_ESCORT.ALO");
        CHECK(backend.wait_gate_entered());

        expected_gen = streamer.retire_generation();
        CHECK(streamer.generation() == expected_gen);
        CHECK(streamer.state(h_a) == render::ModelStreamer::State::Failed);
        CHECK(streamer.state(h_b) == render::ModelStreamer::State::Failed);

        backend.release_gate();
        streamer.wait_jobs();
        streamer.update();
        CHECK(streamer.retired_pending() == 0);
        CHECK(streamer.stale_completions_rejected() > prev_stale);
        prev_stale = streamer.stale_completions_rejected();
        CHECK(backend.resident_count() == 0);
        CHECK(backend.live_gpu_count() == 0);
    }

    // Final load in the latest generation succeeds cleanly with zero lingering retired state.
    const uint32_t h_final = streamer.request("REINF_SHIP.ALO");
    streamer.finish_pending();
    CHECK(streamer.state(h_final) == render::ModelStreamer::State::Ready);
    CHECK(streamer.retired_pending() == 0);
    streamer.destroy_all();
    CHECK(backend.live_gpu_count() == 0 && backend.destroy_on_worker() == 0 && backend.bad_thread_ops() == 0);

    std::error_code ec;
    fs::remove_all(fix.root, ec);
}

// ------------------------------------------------------------------ Test 6: ParticleLibrary retire_generation
void test_particle_library_retire_generation(const fs::path& base_dir) {
#ifdef ALAMO_STREAM_TEST_HAVE_PARTICLES
    const FixturePaths fix = build_stream_fixture(base_dir, "reinf_particle_retire");
    auto vfs_ptr = open_fixture_vfs(fix);
    CHECK(vfs_ptr != nullptr);
    if (!vfs_ptr) return;

    GatedFileProvider gated(vfs_ptr.get());
    jobs::JobSystemConfig jcfg;
    jcfg.workers = 1;
    jcfg.background_workers = 1;
    jobs::JobSystem js(jcfg);

    {
        render::particles::ParticleLibrary plib(&gated);
        plib.set_job_system(&js);
        CHECK(plib.generation() == 1);

        gated.arm_gate();
        bool pending = false;
        CHECK(plib.get_async("P_REINF_ENGINE.ALO", pending) == nullptr);
        CHECK(pending);
        CHECK(gated.wait_gate_entered());

        // Retire while the particle read is parked in flight -> stale completion must be rejected without caching.
        const uint64_t gen2 = plib.retire_generation();
        CHECK(gen2 == 2 && plib.generation() == 2);
        gated.release_gate();
        plib.set_job_system(nullptr);

        CHECK(plib.stale_completions_rejected() == 1);
        const auto st = plib.stats();
        CHECK(st.loaded == 0 && st.missing == 0 && st.not_particle == 0 && st.malformed == 0);

        // Repeated retire cycle + destructor with an active queued job drains cleanly and leak-free.
        plib.set_job_system(&js);
        gated.arm_gate();
        pending = false;
        CHECK(plib.get_async("P_LOOSE_TRAIL.ALO", pending) == nullptr);
        CHECK(pending);
        CHECK(gated.wait_gate_entered());
        const uint64_t gen3 = plib.retire_generation();
        CHECK(gen3 == 3 && plib.generation() == 3);
        gated.release_gate();
        // Let ~ParticleLibrary() retire & wait on any remaining in-flight job.
    }

    // A fresh library loads both particle systems normally after the prior library retired cleanly.
    render::particles::ParticleLibrary fresh(vfs_ptr.get());
    CHECK(fresh.get("P_REINF_ENGINE.ALO") != nullptr);
    CHECK(fresh.get("P_LOOSE_TRAIL.ALO") != nullptr);
    CHECK(fresh.stats().loaded == 2);

    std::error_code ec;
    fs::remove_all(fix.root, ec);
#else
    (void)base_dir;
#endif
}

// ------------------------------------------------------------------ Test 7: SceneModelAnimator retire_generation
void test_scene_anim_retire_generation() {
    GatedFileProvider gated(nullptr);
    jobs::JobSystemConfig jcfg;
    jcfg.workers = 1;
    jcfg.background_workers = 1;
    jobs::JobSystem js(jcfg);

    auto model_asset = std::make_shared<assets::ModelAsset>();
    model_asset->name = "REINF_TURRET.ALO";
    model_asset->skeleton.names.push_back("ROOT");
    model_asset->skeleton.parents.push_back(-1);
    model_asset->skeleton.billboard_mode.push_back(0);
    model_asset->skeleton.bind_local.push_back(assets::Mat3x4{});
    render::GpuModel gm;
    gm.uid = 9001;
    gm.asset = model_asset;

    render::SceneModelAnimator anim(&gated);
    anim.set_job_system(&js);
    CHECK(anim.generation() == 1);

    gated.arm_gate();
    CHECK(anim.pose(gm, 0).empty());
    CHECK(anim.models() == 1);
    const bool entered = gated.wait_gate_entered(500);
    const uint64_t gen2 = anim.retire_generation();
    CHECK(gen2 == 2 && anim.generation() == 2);
    CHECK(anim.models() == 0 && anim.animated() == 0);
    gated.release_gate();
    anim.set_job_system(nullptr);

    CHECK(entered);
    CHECK(anim.stale_completions_rejected() == 1);
    CHECK(anim.animated() == 0 && anim.models() == 0);

    // Repeated retire cycles stay deterministic.
    for (int i = 0; i < 4; ++i) {
        const uint64_t next = anim.retire_generation();
        CHECK(next == static_cast<uint64_t>(3 + i));
        CHECK(anim.generation() == next);
        CHECK(anim.models() == 0 && anim.animated() == 0);
    }
}

// ------------------------------------------------------------------ Test 8: RendererCore scene_generation isolation
void test_renderer_core_scene_generation() {
    render::RendererCore core;
    CHECK(core.scene_generation() == 1);
    CHECK(core.pipelines().scene_generation() == 1);
    CHECK(core.translation_stats().pending == 0);
    CHECK(core.pipelines().stats().pending == 0);
    CHECK(core.collect_released() == 0);
    CHECK(core.buffers_pending() == 0);

    for (uint64_t expected = 2; expected <= 6; ++expected) {
        const uint64_t next = core.retire_scene_generation();
        CHECK(next == expected);
        CHECK(core.scene_generation() == expected);
        CHECK(core.pipelines().scene_generation() == expected);
        CHECK(core.translation_stats().pending == 0);
        CHECK(core.pipelines().stats().pending == 0);
        CHECK(core.collect_released() == 0);
        CHECK(core.buffers_pending() == 0);
    }
}

// ------------------------------------------------------------------ Test 9: the galaxy outlives a battle (#2152)
void test_galactic_models_after_retirement([[maybe_unused]] const fs::path& base_dir) {
#ifdef ALAMO_STREAM_TEST_HAVE_GALACTIC
    const FixturePaths fix = build_stream_fixture(base_dir, "galaxy_after_battle");
    auto vfs_ptr = open_fixture_vfs(fix);
    CHECK(vfs_ptr != nullptr);
    if (!vfs_ptr) return;
    assets::AssetCache ac(*vfs_ptr);
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    RecordingBackend backend(std::this_thread::get_id());
    render::ModelStreamer streamer(backend, ac, js);
    render::Renderer renderer;  // no device: streamed models go through the backend
    const std::string planet = "REINF_SHIP.ALO";
    const auto draw = [&](render::GalacticModels& m) {
        (void)m.model(planet);
        m.update();
        return m.model(planet);
    };
    render::GalacticModels galaxy(renderer, &streamer, &ac, vfs_ptr.get()), portraits(renderer, &streamer, &ac, vfs_ptr.get());
    CHECK(draw(galaxy) != nullptr && draw(portraits) != nullptr);
    CHECK(draw(galaxy) == draw(portraits));  // one upload serves both
    for (int battle = 0; battle < 2; ++battle) {
        streamer.retire_generation();  // BattleView::stop
        CHECK(!portraits.model_failed(planet));  // a portrait gives up for good on a failed model
        CHECK(draw(galaxy) != nullptr && draw(portraits) != nullptr);
        CHECK(galaxy.requested() == 1 && galaxy.ready() == 1 && galaxy.failed() == 0 && galaxy.all_finished());
    }
    // a model that really is missing still fails
    (void)galaxy.model("NO_SUCH_PLANET.ALO");
    CHECK(galaxy.model_failed("NO_SUCH_PLANET.ALO"));
    galaxy.destroy();
    portraits.destroy();
    streamer.destroy_all();
#else
    std::printf("SKIP galaxy after a battle: alamo_render_galactic not configured\n");
#endif
}

}  // namespace

ALAMO_TEST_MAIN("alamo_render_streamed_assets_tests") {
    const fs::path base = fs::temp_directory_path() / "alamo_render_streamed_assets_tests";
    std::error_code ec;
    fs::remove_all(base, ec);

    test_concurrent_reinforcement_consumers(base);
    test_generation_retirement_and_main_thread_teardown(base);
    test_worker_dispatch_and_zero_worker_fallback(base);
    test_pinned_vfs_and_published_snapshot_across_teardown(base);
    test_repeated_model_streamer_retire_cycles(base);
    test_particle_library_retire_generation(base);
    test_scene_anim_retire_generation();
    test_renderer_core_scene_generation();
    test_galactic_models_after_retirement(base);

    fs::remove_all(base, ec);
    std::printf(g_fail ? "alamo_render_streamed_assets_tests: %d failure(s)\n"
                       : "alamo_render_streamed_assets_tests: OK\n",
                g_fail);
    return g_fail ? 1 : 0;
}
