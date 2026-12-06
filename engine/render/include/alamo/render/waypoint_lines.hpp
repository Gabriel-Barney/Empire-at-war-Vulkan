// alamo_render - tactical waypoint lines (WaypointLineSubClass, legacy docs/re/UI.md 1.5), drawn in the 3D scene with the ability
// beams (Transparent bucket, main scene only). StarWarsG.exe x64 [H]:
//   * 0x3e240 (HUD waypoint draw, from the frame draw): one line per segment of a unit's waypoint list, walked from the LAST
//     point back to the first; the dash phase starts at the HUD's scroll (+0x920, + WaypointLineLandDashVelocity a frame) and
//     grows by each segment's length. With each segment it places the WaypointFlagModelName model (FoC
//     w_waypoint_beacon.alo, loaded once) at the segment's later point: identity rotation, scale 1 (#1247,
//     waypoint_flag_transforms; docs/re/WAYPOINT_FLAG.md).
//   * 0x3e9e0: the segment's ends; on land each end goes to the terrain height + 1. Colour = a static (255, 128, 128, 128)
//     (0x1f93e0 RGBA), texture = WaypointLineTextureName (w_generic_white.tga), render mode 2 = Engine\PrimAlpha; a dashed
//     line passes WaypointLineLandDashLength / GapLength and the phase to 0x428db0.
//   * 0x428db0: the dashes as distances from the segment's start: the pattern coordinate (s + phase) mod (dash + gap) is in
//     the dash for coordinates below `dash` (phase outside [0, period] clamps; phase == period counts as 0).
//   * 0x428ff0 (WaypointLineSubClass render): the dash ends as a LINE LIST (prim type 3), vertex colour = the line colour, UV 0.
// [port] the fixed-function path here draws triangles: each dash is a camera-facing quad kWaypointLinePixels wide on screen,
// which covers the pixels the original's 1-pixel line does.
#pragma once
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "alamo/render/camera.hpp"
#include "alamo/render/lasers.hpp"  // PrimVertex

namespace alamo::render {

inline constexpr uint8_t kWaypointLineColor[4] = {255, 128, 128, 128};  // 0x3e9e0 (R, G, B, A)
inline constexpr const char* kWaypointLineTexture = "w_generic_white.tga";  // FoC WaypointLineTextureName (Renderer::set_waypoint_texture)
inline constexpr float kWaypointLineLift = 1.0f;                            // land: terrain height + 1 (0x3e9e0)
inline constexpr float kWaypointLinePixels = 1.0f;                          // the D3D line's width [port: as a quad]
inline constexpr size_t kMaxWaypointLineDashes = 4096;                      // per segment (a mod's tiny period on a long line)

// One unit's waypoint line: its points in order (the unit first), the heights already final (land: terrain + kWaypointLineLift).
struct WaypointLine {
    std::vector<Float3> points;
    float dash = 0.0f, gap = 0.0f;  // dash <= 0: one solid line per segment
    float phase = 0.0f;             // the scroll at the last segment's start (0x3e240's HUD +0x920)
    uint8_t color[4] = {kWaypointLineColor[0], kWaypointLineColor[1], kWaypointLineColor[2], kWaypointLineColor[3]};
};

// 0x428db0: the dashes of a segment `length` long as [start, end] distances from its start, for the phase at that start.
// Empty for dash or gap <= 0 or length <= 0 (the caller then draws the whole segment).
std::vector<std::pair<float, float>> waypoint_segment_dashes(float length, float dash, float gap, float phase);

// The pieces (world segments) a line draws, in 0x3e240's order: segment by segment from the last point back to the first,
// each segment from its later point towards its earlier one, the phase carried over by the segment lengths.
void waypoint_line_pieces(const WaypointLine& line, std::vector<std::pair<Float3, Float3>>& out);

// #1247 0x3e240 [H]: the waypoint flag models of a line, appended to `out` in 0x3e240's order: one per point after the
// first (the unit's), from the last point back, each a translation to the point `drop` lower (the line's lift, so the flag
// stands on the ground the line floats over). Nothing for a line of fewer than 2 points.
void waypoint_flag_transforms(const WaypointLine& line, float drop, std::vector<Mat3x4>& out);

struct WaypointLineGeometry {
    std::vector<PrimVertex> vertices;
    std::vector<uint32_t> indices;
    uint32_t lines = 0, pieces = 0;
    // Camera-facing quads `pixels` wide on the `view`'s screen (4 vertices, 6 indices per piece), UV 0, vertex colour = the line's.
    void build(std::span<const WaypointLine> lines_in, const ViewMatrices& view, float pixels = kWaypointLinePixels);
};

}  // namespace alamo::render
