// A made-up land map with every part the .ted reader handles: environments, terrain, passability, objects, zones and
// cameras. Shared by alamo_terrain_tests and the ted fuzz seed (tools/fuzz).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "alamo/core/hash.hpp"
#include "alamo/terrain/terrain.hpp"

namespace alamo::terrain::testing {

struct Lcg {
    uint64_t s;
    explicit Lcg(uint64_t seed) : s(seed) {}
    uint32_t next() {
        s = s * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<uint32_t>(s >> 33);
    }
    uint32_t below(uint32_t n) { return n ? next() % n : 0; }
};

inline MapData make_map(uint32_t patches, uint64_t seed) {
    MapData m;
    Lcg rng(seed);
    m.info.present = true;
    m.info.format = 513;
    m.info.map_type = 1;
    m.info.counts = {6, 5, 3, 3, 3, 0};
    m.info.name_key = "TEXT_MAP_NAME_TEST";
    m.info.planet_name = "Testworld";
    m.info.text_0a = "control";
    const uint32_t n = patches * kPatchQuads + 1;
    m.info.world_width = m.info.world_height = static_cast<float>(n - 1) * kVertexSpacing;
    m.info.flag_12 = 1;
    m.start_positions = {{100.0f, 200.0f}, {300.5f, 400.25f}};
    m.preview_objects = {{7, 0x1234u, {0.25f, 0.75f}}};

    Environment e;
    e.name = "Sunrise_Clear";
    e.light_color[0][1] = 0.729f;
    e.intensity[0] = 0.646f;
    e.yaw[0] = 3.83972f;
    e.elevation[0] = 0.576133f;
    e.fog_enabled = true;
    e.fog_start = 0;
    e.fog_end = 3500;
    e.clear_color[2] = 0.85f;
    e.shadow_color[0] = 0.505f;
    e.skydome[0] = "DAY_STORM_SKY";
    e.skydome_scale[0] = 2.0f;
    e.skydome_angle_deg[0][1] = 128.0f;
    e.bloom_strength = 0.6f;
    e.bloom_cutoff = 0.8f;
    e.bloom_size = 1.0f;
    e.wind_direction_deg = 90.0f;
    e.wind_speed = 3.0f;
    e.cloud_scale = 1000.0f;
    e.cloud_speed = 30.0f;
    e.weather_effect = "RAIN";
    e.lightning_intensity = 0.25f;
    m.environments.environments.push_back(e);
    Environment e2;
    e2.name = "Noon";
    m.environments.environments.push_back(e2);
    m.environments.start_index = 1;
    m.environments.scene_fog_present = true;
    m.environments.scene_fog_enabled = true;
    m.environments.scene_fog_end = 3500;

    Terrain& t = m.terrain;
    t.present = true;
    t.width = t.height = n;
    t.header.width = t.header.height = n;
    t.header.vertex_count = n * n;
    t.header.cloud_texture = "W_Clouds00.tga";
    t.header.cloud_scale = 1000;
    t.header.water_height = 0.0f;
    t.header.water_type = WaterType::Water;
    t.header.water_type_raw = 1;
    t.header.reflection_fraction = 0.34f;
    t.header.water_color[1] = 0.88f;
    t.header.water_texture[0] = "W_WaterBump00.tga";
    t.header.water_texture[1] = "w_water_fallback_blue.tga";
    t.header.water_alpha = 0.9f;
    t.header.shore_fade_depth = 10.0f;
    t.header.shore_min_alpha = 0.001f;
    t.heights.resize(static_cast<size_t>(n) * n);
    t.material.resize(t.heights.size());
    t.brightness.assign(t.heights.size(), 0xFF);
    for (uint32_t y = 0; y < n; ++y)
        for (uint32_t x = 0; x < n; ++x) {
            const size_t i = static_cast<size_t>(y) * n + x;
            t.heights[i] = static_cast<int16_t>(static_cast<int32_t>(rng.below(4000)) - 1000);
            t.material[i] = static_cast<uint8_t>(rng.below(5));
        }
    for (uint32_t s = 0; s < kMaterialSlots; ++s) {
        TerrainMaterial& tm = t.materials[s];
        tm.present = true;
        if (s < 5) {
            tm.diffuse_texture = "W_Grnd0" + std::to_string(s) + ".tga";
            tm.normal_texture = s == 2 ? "" : "W_Grnd_B.tga";
            tm.tile_size = 100.0f + 10.0f * static_cast<float>(s);
            tm.rotation_z = 0.1f * static_cast<float>(s);
            tm.surface_type = s;
        }
    }
    t.materials[3].full_coverage = true;
    t.water_scroll[0] = {true, 112.0f, 0.0f, 0.05f, 0.0f};
    t.water_scroll[1] = {true, 150.0f, 0.2f, 0.05f, 1.0f};

    m.passability_present = true;
    m.passability.resize(static_cast<size_t>(n) * n);
    for (size_t i = 0; i < m.passability.size(); ++i) m.passability[i] = 1u << rng.below(9);

    for (uint32_t i = 0; i < 5; ++i) {
        ObjectPlacement o;
        o.list_id[0] = 1000 + i;
        o.list_id[1] = 2000 + i;
        o.object_id = 45000 + i;
        o.type_crc = alamo::name_crc(i % 2 ? "Skirmish_Build_Pad" : "Team_01_Power_Generator");
        o.owner = i;
        if (i == 2) o.health_fraction = 0.5f;
        o.position[0] = 100.0f * static_cast<float>(i + 1);
        o.position[1] = 50.0f * static_cast<float>(i + 1);
        o.position[2] = 12.5f;
        o.rotation_deg[2] = 30.0f * static_cast<float>(i);
        o.rotation_copy[2] = o.rotation_deg[2];
        o.has_secondary = i == 2;
        o.secondary[0] = 5.0f;
        o.attachment_slots = 3;
        if (i == 1) o.attachments = {"HP_A"};
        o.pad_raw = {mk_u32(0, i), mk_u32(3, 0xFFFFFFFFu)};
        m.objects.push_back(o);
    }
    m.playable.present = true;
    m.playable.has_box = true;
    m.playable.box_min[0] = 300.0f;
    m.playable.box_max[0] = 1000.0f;
    AiZone z;
    z.id = 77;
    z.name = "New Zone 1";
    z.stored_cells = 2;
    z.center[0] = 468.8f;
    z.links = {{78, 2}};
    z.cells = {{38, 59, 1}, {39, 59, 1}};
    m.zones.push_back(z);
    m.tactical_camera.present = true;
    m.tactical_camera.raw = {mk_f32(0x03, 1250.0f), mk_f32(0x08, 55.0f)};
    return m;
}

}  // namespace alamo::terrain::testing
