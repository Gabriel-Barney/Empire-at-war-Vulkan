// Process-scoped, read-only FoC game data shared across retail cases in alamo_sim_unit_tests --cases.
// Loaded lazily on first use for the active ALAMO_FOC_DATA root; strictly const to callers so cases cannot interfere.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "alamo/data/game_database.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#ifdef ALAMO_SIM_HAVE_BATTLES
#include "alamo/sim/battle_catalog.hpp"
#endif
#include "alamo/test/support.hpp"
#include "alamo/vfs/vfs.hpp"

namespace alamo::sim::testing {

struct SharedSimFocData {
    const vfs::Vfs* files = nullptr;  // non-owning view into shared_sim_foc_vfs()
    data::GameDatabase db;
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    galactic::GalacticRules rules;
    galactic::ConflictRules crules;
#ifdef ALAMO_SIM_HAVE_BATTLES
    std::unique_ptr<BattleCatalog> catalog;
#endif
};

// Lazily mounts FoC's VFS for ALAMO_FOC_DATA (returns nullptr if unset or Vfs::create fails).
// Used directly by tests that only scan XML files (e.g. test_story_rewards) and backing shared_sim_foc_data().
inline const vfs::Vfs* shared_sim_foc_vfs() {
    static std::string cached_root;
    static bool attempted = false;
    static std::unique_ptr<vfs::Vfs> cached;

    const std::string root = ::alamo::test::env_or_empty("ALAMO_FOC_DATA");
    if (root.empty()) return nullptr;
    if (attempted && cached_root == root) return cached.get();

    cached_root = root;
    attempted = true;
    cached.reset();

    vfs::VfsConfig vc;
    vc.foc_root = root;
    std::string err;
    cached = vfs::Vfs::create(vc, &err);
    ALAMO_CHECK(cached != nullptr);
    return cached.get();
}

// Lazily loads the full read-only FoC sim dataset for ALAMO_FOC_DATA (returns nullptr if unset or load fails).
inline const SharedSimFocData* shared_sim_foc_data() {
    static std::string cached_root;
    static bool attempted = false;
    static std::unique_ptr<SharedSimFocData> cached;

    const std::string root = ::alamo::test::env_or_empty("ALAMO_FOC_DATA");
    if (root.empty()) return nullptr;
    if (attempted && cached_root == root) return cached.get();

    cached_root = root;
    attempted = true;
    cached.reset();

    const vfs::Vfs* files = shared_sim_foc_vfs();
    if (!files) return nullptr;

    auto d = std::make_unique<SharedSimFocData>();
    d->files = files;
    std::vector<std::string> diag;
    const bool ok = d->db.load(*files, {}, &diag) && d->raw.load(*files) &&
                    d->types.build(d->raw, files, &diag) &&
                    galactic::load_galactic_rules(*files, d->db, d->types, d->rules, &diag) &&
                    galactic::load_conflict_rules(*files, d->db, d->types, d->rules, d->crules, &diag);
    ALAMO_CHECK(ok);
    if (!ok) return nullptr;
#ifdef ALAMO_SIM_HAVE_BATTLES
    d->catalog = std::make_unique<BattleCatalog>(d->types, files, &d->db.constants(), &diag);
#endif
    cached = std::move(d);
    return cached.get();
}

}  // namespace alamo::sim::testing
