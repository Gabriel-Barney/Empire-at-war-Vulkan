// Fuzz targets for the readers of mod files and saves (docs/MODS.md "Fault containment and the no-abort rule"): TED maps,
// MasterTextFile DAT, MTD atlases, GUIDialogs.rc, animation clips, particle systems, precompiled Lua (.lc) chunks, WAV /
// MP3 audio, Bink headers, ALO models, MEG archives, textures, XML and save files. Each target runs one input through the
// same entry the game uses; a reader that crashes, hangs or lets an exception escape is the bug the fuzzer looks for.
// fuzz_smoke.cpp drives them; asset_targets.cpp holds the alo, meg and texture targets.
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace alamo::fuzz {

using Bytes = std::vector<uint8_t>;

struct Target {
    const char* name;        // "ted", "dat", ...
    const char* globs;       // ';'-separated VFS / mod-folder globs the real-file seeds come from ("": none)
    bool (*run)(std::span<const uint8_t> bytes);  // true when the reader accepted the input
    std::vector<Bytes> (*synthetic)();  // small valid inputs (seeds without game data)
};

// The targets this build has (a module that is not configured leaves its target out).
const std::vector<Target>& targets();
const Target* find_target(const std::string& name);
void add_asset_targets(std::vector<Target>& t);  // asset_targets.cpp

}  // namespace alamo::fuzz
