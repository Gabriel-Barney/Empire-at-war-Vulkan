// Opens the FoC game data for the data-driven galactic tests (ALAMO_FOC_DATA).
//   1. A folder with loose Data\XML (e.g. extracted/foc_data_text.zip unzipped): read directly.
//   2. Otherwise, when the test exe is built with the vfs module (ALAMO_GALACTIC_TESTS_HAVE_VFS): the folder is treated as
//      a FoC install (<...>\corruption) and read through the VFS (MegaFiles.xml + patch MEGs, EaW fallback). A Steam
//      install keeps no loose XML, so before this the data-driven checks (and their goldens) skipped silently there.
// Both routes resolve the same text files for the campaigns the goldens use (checked: the apps/sim galactic HotM golden
// is identical on the Steam install and on the unzipped text data).
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/test/support.hpp"
#ifdef ALAMO_GALACTIC_TESTS_HAVE_VFS
#include "alamo/vfs/vfs.hpp"
#endif

namespace alamo::galactic::testing {

// `mod` is a mod folder to load over the game data; it needs the vfs route.
// nullptr when `root` is empty or neither route finds Data\XML. `how` names the route taken.
inline std::unique_ptr<FileProvider> open_foc_data(const std::string& root, std::string& how, const std::string& mod = {}) {
    how.clear();
    if (root.empty()) return nullptr;
    if (!mod.empty() && !DirectoryProvider(mod).exists("Data\\XML\\GameConstants.xml")) return nullptr;
    auto loose = std::make_unique<DirectoryProvider>(root);  // long paths OK
    if (mod.empty() && loose->exists(objects::ObjectTypeDatabase::kListPath)) {
        how = "loose Data\\XML";
        return loose;
    }
#ifdef ALAMO_GALACTIC_TESTS_HAVE_VFS
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    if (!mod.empty()) cfg.mod_search = {{vfs::ModSearchEntry::Kind::Path, mod}};
    std::string err;
    std::unique_ptr<vfs::Vfs> fs = vfs::Vfs::create(cfg, &err);
    if (fs && fs->exists(objects::ObjectTypeDatabase::kListPath)) {
        how = "VFS";
        return fs;
    }
#endif
    return nullptr;
}

// Process-scoped, read-only FoC galactic dataset shared across retail cases in alamo_galactic_unit_tests --cases.
struct FocGalacticData {
    std::string how;
    std::unique_ptr<FileProvider> provider;
    data::GameDatabase db;
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    GalacticRules rules;
    ConflictRules crules;
};

// Lazily loads FoC galactic rules & conflict rules once per process for ALAMO_FOC_DATA.
// Returns nullptr when ALAMO_FOC_DATA is unset / lacks Data\XML (`*missing_data = true`), or on load failure
// (`*missing_data = false`, recording ALAMO_CHECK failures).
inline const FocGalacticData* shared_foc_galactic_data(bool* missing_data = nullptr) {
    static std::string cached_root;
    static bool attempted = false;
    static bool cached_missing = false;
    static std::unique_ptr<FocGalacticData> cached;

    const std::string root = ::alamo::test::env_or_empty("ALAMO_FOC_DATA");
    if (attempted && cached_root == root) {
        if (missing_data) *missing_data = cached_missing;
        return cached.get();
    }

    cached_root = root;
    attempted = true;
    cached_missing = false;
    cached.reset();

    std::string how;
    std::unique_ptr<FileProvider> provider = open_foc_data(root, how);
    if (!provider) {
        cached_missing = true;
        if (missing_data) *missing_data = true;
        return nullptr;
    }

    auto d = std::make_unique<FocGalacticData>();
    d->how = std::move(how);
    d->provider = std::move(provider);
    std::vector<std::string> diag;
    const bool ok = d->db.load(*d->provider, {}, &diag) && d->raw.load(*d->provider, &diag) &&
                    d->types.build(d->raw, d->provider.get(), &diag) &&
                    load_galactic_rules(*d->provider, d->db, d->types, d->rules, &diag) &&
                    load_conflict_rules(*d->provider, d->db, d->types, d->rules, d->crules, &diag);
    ALAMO_CHECK(ok);
    if (!ok) {
        if (missing_data) *missing_data = false;
        return nullptr;
    }
    cached = std::move(d);
    if (missing_data) *missing_data = false;
    return cached.get();
}

}  // namespace alamo::galactic::testing
