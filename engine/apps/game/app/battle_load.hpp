#pragma once
#include <string>
#include <string_view>

#include "alamo/assets/texture.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/game/skirmish_rules.hpp"
#include "alamo/ui/gui_screens.hpp"

namespace alamo::game {

inline std::string available_map_icon(const FileProvider& files, std::string map) {
    if (map.empty()) return {};
    for (const std::string& candidate : assets::texture_candidates(map))
        if (files.exists(candidate)) return map;
    return {};
}

// The preview of a map a battle names itself (0x8f6c0 [H]: a skirmish or a mission): the file with extension .dds, hidden if
// missing, never the planet's own.
inline std::string named_map_icon(const FileProvider& files, std::string_view map) {
    return available_map_icon(files, battle_load_map_icon(map));
}

inline void apply_skirmish_map(ui::PlanetInfoData& d, const FileProvider& files, std::string_view map) {
    // #1040 (the fill 0x8f6c0 [H]): IDC_LIST_TACTICAL and IDC_LIST_ADVANTAGE are for galactic battles only.
    d.tactical.clear();
    d.advantages.clear();
    d.map_icon = named_map_icon(files, map);
}

}  // namespace alamo::game
