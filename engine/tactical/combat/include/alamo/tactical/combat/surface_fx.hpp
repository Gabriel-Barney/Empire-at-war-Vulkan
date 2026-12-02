// SurfaceFX terrain modifiers (legacy docs/re/TRN1_TERRAIN_GAMEPLAY.md §2): the sim part of SURFACEFX.XML. A unit
// type with the SURFACE_FX land behaviour gets one instance per SurfaceFX_Name entry; each instance follows the surface
// type under the unit and, when it changes, takes the old surface's ModifierSet entries off and puts the new one's on:
//   good ground (12)          Defense_Mod -> list 0, Damage_Mod -> list 1
//   high ground (13)          FOW_Reveal_Range_Mod -> list 7, Fire_Range_Mod -> list 8
//   slow ground (14), water (4)  Speed_Mod -> list 5 (mud's Speed_Mod is parsed but never applied [H])
//   damage ground (15), lava (8) Terrain_Damage every Terrain_Damage_Delay seconds (Take_Damage kind 0x13)
// Entries: category 0, permanent, source = the unit + name_crc("Persistent_SurfaceFX_Unique_ID_" + SurfaceFX name).
// Ground colour tints and particles are presentation (render's SurfaceFxLibrary), not modelled here. The Status_Icon_Name
// is parsed for the HUD's surface_mod_icon (surface_status_icon below); it never reaches the simulation.
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace alamo::data {
class XmlNode;
}

namespace alamo::tactical::combat {

// Surface type ids (Surface_Settings names, parser 0x356f60; TEM mini 14). 9-11 have no name (the cover cells of
// Get_Damage_Multiplier), 17 is a presentation-only id, 18 = space.
inline constexpr uint32_t kSurfaceTypeCount = 19;
inline constexpr uint32_t kSurfaceWater = 4, kSurfaceLava = 8, kSurfaceGoodGround = 12, kSurfaceHighGround = 13,
                          kSurfaceSlowGround = 14, kSurfaceDamageGround = 15;
inline constexpr uint32_t kSurfaceCoverFirst = 9, kSurfaceCoverLast = 11;
inline constexpr uint32_t kSurfaceInfantryGround = 16;
// -1 for an unknown name (ASCII case-insensitive).
int32_t surface_type_from_name(std::string_view name);

struct SurfaceSettings {
    float defense = 0.0f;               // Defense_Mod
    float damage = 0.0f;                // Damage_Mod
    float reveal_range = 0.0f;          // FOW_Reveal_Range_Mod
    float fire_range = 0.0f;            // Fire_Range_Mod
    float speed = 0.0f;                 // Speed_Mod
    float terrain_damage = 0.0f;        // Terrain_Damage
    float terrain_damage_delay = 0.0f;  // Terrain_Damage_Delay (seconds)
    std::string status_icon;            // Status_Icon_Name (presentation: surface_mod_icon)
};

struct SurfaceFxDef {
    std::string name;
    uint32_t key_crc = 0;  // name_crc("Persistent_SurfaceFX_Unique_ID_" + upper-cased name): the entries' source key
    std::array<SurfaceSettings, kSurfaceTypeCount> by_surface{};
    // Any sim term on a surface the update reads (4, 8, 12-15): the defs without one need no instance.
    bool affects_sim() const;
};

// Every <SurfaceFX name="..."> of the SurfaceEffects root, document order; a later definition of a name replaces it.
std::vector<SurfaceFxDef> load_surface_fx(const data::XmlNode& root);
// #296 surface_mod_icon (docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md "surface_mod_icon" [H]): the string 0x5ee820 writes into
// the object's TacticalCombatantDataPackClass (+0xf0, +0x168) when an instance of `def` enters `surface`. Set to that
// surface's Status_Icon_Name when the surface has an effect - good ground: Defense_Mod or Damage_Mod (not for a converted
// object, obj +0x3a2 & 4); high ground: FOW_Reveal_Range_Mod or Fire_Range_Mod (same); slow ground / water: Speed_Mod;
// damage ground / lava: Terrain_Damage > 0; infantry ground: a non-empty Status_Icon_Name. Otherwise cleared, unless the
// surface is one of 4, 6, 8, 12, 13, 14, 15 (mask 0xf150): then the previous string stays.
// Returns the string after the step: `previous` kept, or the new value.
std::string_view surface_status_icon(const SurfaceFxDef& def, uint32_t surface, bool converted, std::string_view previous);
// Index of `name` (ASCII case-insensitive, trimmed) in `defs`, -1 when absent.
int32_t find_surface_fx(const std::vector<SurfaceFxDef>& defs, std::string_view name);

}  // namespace alamo::tactical::combat
