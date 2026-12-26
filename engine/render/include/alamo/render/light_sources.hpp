// alamo_render - LightSources.xml (docs/re/LENS_FLARES_AND_LIGHT_SOURCES.md 2).
//
// Startup (0x4b250) loads Data\XML\LightSources.xml through 0x488ec0: one alLightSource per <LightSource Name="...">,
// parsed by 0x489340 from the nine-entry descriptor table at 0x140a40570 (defaults in parentheses):
//   Intensity (1)  Diffuse (1, 1, 1)  Radius (40)  Falloff_Start (20)  Auto_Destruct_Time (1)  Auto_Destruct_Fade_Time (1)
//   Blob_Radius (0)  Blob_Color (1, 1, 1)  Blob_Intensity (1).
// Blob_Color and Blob_Intensity are parsed but never copied into the light (retail-unused), so they are not read here.
// Intensity, Diffuse and Radius sit in the table run the field-table export filed under the tactical camera
// (docs/re/XML_FIELD_TABLE_SEGMENTS.md).
//
// A light is cloned by name (0x488e00) for two GameObjectType fields: Explosion_Light_Source_Name (at the spawn
// position, 0x29f810) and Muzzle_Light_Source_Name (copied onto the model's <Muzzle_Bone>_NN_LIGHT lights, 0x54cb00).
// No FoC type sets either field. Models carry lights too (chunk 0x1300), which light their object only where
// GraphicDetails.xml turns DynamicLighting on (no stock setting does). The port draws neither and does not load the file.
// What a live light does, for when a mod reaches it (0x12be50 / 0x14b660 / 0x14ac20): colour Intensity x Diffuse folded
// into each object's light set with a linear falloff (full to Falloff_Start, zero at Radius); a ground blob of
// Blob_Radius when it is above 0; removed after Auto_Destruct_Time seconds, fading over the last Auto_Destruct_Fade_Time
// (a time of 0 never destructs).
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/render/camera.hpp"

namespace alamo::render {

struct LightSourceDef {
    std::string name;
    float intensity = 1.0f;
    Float3 diffuse{1.0f, 1.0f, 1.0f};
    float radius = 40.0f;
    float falloff_start = 20.0f;
    float auto_destruct_time = 1.0f;
    float auto_destruct_fade_time = 1.0f;
    float blob_radius = 0.0f;  // > 0: a ground blob
};

// The light's strength at `distance` from it: 1 up to Falloff_Start, linear to 0 at Radius.
float light_source_falloff(const LightSourceDef& l, float distance);
// Its fade at `age` seconds: 1, then linear to 0 over the last Auto_Destruct_Fade_Time of Auto_Destruct_Time; a time of
// 0 never fades.
float light_source_fade(const LightSourceDef& l, float age);

class LightSourceLibrary {
public:
    // LightSources.xml bytes (a later entry of the same name replaces the earlier one). False: not parseable.
    bool load(std::span<const uint8_t> xml);
    const LightSourceDef* find(std::string_view name) const;  // case-insensitive
    size_t size() const { return lights_.size(); }

private:
    std::vector<LightSourceDef> lights_;
};

}  // namespace alamo::render
