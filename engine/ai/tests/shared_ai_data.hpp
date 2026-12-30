// Process-scoped, read-only FoC AI dataset shared across retail cases in alamo_ai_unit_tests --cases
// (and across test_foc_data / test_save_foc inside alamo_ai_galactic_tests).
// Loaded lazily on first use for the active FoC root; strictly const to callers so cases cannot interfere.
#pragma once
#ifdef ALAMO_AI_HAVE_VFS
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "alamo/ai/ai_definitions.hpp"
#include "alamo/ai/perception_equations.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/data/game_database.hpp"
#ifdef ALAMO_AI_HAVE_GALACTIC_SIM
#include "alamo/galactic/galactic_rules.hpp"
#endif
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/vfs/vfs.hpp"

namespace alamo::ai::testing {

struct SharedAiFocData {
    std::unique_ptr<vfs::Vfs> vfs;
    EquationSet equations;
    LoadReport equation_report;
    AiDefinitions defs;
    bool defs_loaded = false;
    data::GameDatabase db;
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    bool db_complete = false;
#ifdef ALAMO_AI_HAVE_GALACTIC_SIM
    galactic::GalacticRules rules;
    bool rules_loaded = false;
#endif
};

// Returns nullptr if `root` has no Data/ directory or Vfs::create fails (populating `*vfs_err` if non-null).
inline const SharedAiFocData* shared_ai_foc_data(const std::string& root, std::string* vfs_err = nullptr) {
    static std::string cached_root;
    static bool attempted = false;
    static std::string cached_err;
    static std::unique_ptr<SharedAiFocData> cached;

    std::error_code ec;
    if (root.empty() || !std::filesystem::is_directory(path_from_utf8(root) / "Data", ec)) return nullptr;
    if (attempted && cached_root == root) {
        if (vfs_err) *vfs_err = cached_err;
        return cached.get();
    }

    cached_root = root;
    attempted = true;
    cached_err.clear();
    cached.reset();

    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    std::string err;
    auto v = vfs::Vfs::create(cfg, &err);
    if (!v) {
        cached_err = err;
        if (vfs_err) *vfs_err = err;
        return nullptr;
    }

    auto d = std::make_unique<SharedAiFocData>();
    d->vfs = std::move(v);
    const std::vector<std::string> equation_files = d->vfs->list(kPerceptionEquationGlob);
    d->equation_report = load_equation_files(*d->vfs, equation_files, d->equations);

    const vfs::Vfs* vp = d->vfs.get();
    const AiDataPaths paths = list_ai_data([vp](std::string_view g) { return vp->list(g); });
    d->defs_loaded = load_ai_definitions(*d->vfs, paths, d->defs);

    std::vector<std::string> diag;
    const bool db_ok = d->db.load(*d->vfs, {}, &diag);
    const bool raw_ok = d->raw.load(*d->vfs, &diag);
    const bool types_ok = raw_ok && d->types.build(d->raw, d->vfs.get(), &diag);
    d->db_complete = db_ok && raw_ok && types_ok;
#ifdef ALAMO_AI_HAVE_GALACTIC_SIM
    if (d->db_complete) {
        d->rules_loaded = galactic::load_galactic_rules(*d->vfs, d->db, d->types, d->rules, &diag);
    }
#endif
    cached = std::move(d);
    return cached.get();
}

}  // namespace alamo::ai::testing
#endif  // ALAMO_AI_HAVE_VFS
