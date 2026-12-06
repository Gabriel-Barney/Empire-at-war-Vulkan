// alamo_render - lens flares (LensFlares.xml; docs/re/LENS_FLARES_AND_LIGHT_SOURCES.md 1).
//
// LensFlareTypeManager (0x4b250) loads Data\XML\LensFlares.xml: one alLensFlare per <LensFlare Name="...">, registered as
// a render-object prototype by name. Each <Flare> child (fresh defaults per Flare, 0x4831a0) is one quad:
//   Diffuse (1, 1, 1)  Radius 10  Fraction 0.5  Slot_X 0  Slot_Y 0  Num_Slots 4.
// No XML tag names a flare: an ALO proxy of that name does (0x12b920 -> 0x142d70, case-insensitive). In FoC only the
// space star domes (W_STARS_LOW / MEDIUM / HIGH / CINE / CINE_LUA) carry one, LENSFLARE0 = Lensflare0.
//
// Drawing (alLensFlareTask, one per frame in the Transparent bucket of the background scene):
//   * the light (the proxy bone's world position) is projected and unprojected onto the near plane, and so is the
//     screen centre; each Flare's centre is lerp(light, centre, Fraction), pushed one unit along the view direction;
//   * the quad is +-Radius along the camera's right and up there, on cell (Slot_X, Slot_Y) of a Num_Slots x Num_Slots
//     grid of lensflare.tga, colour Diffuse x intensity, Engine\PrimAdditive (ONE / ONE, no Z write, cull none);
//   * intensity: with c = cos(view direction, direction to the light) and T = 0.5, cut to 0 at once below T, else
//     smoothstep((c - T) / (1 - T)), which it rises to at once and falls to by 2 x dt per update (0x7abd10).
// [port] Retail also scales the intensity by (4 - blocked) / 4 from four ray tests into the background scene; the port
// has no background-scene ray query, so the flare is never occluded. Retail's Z test is ALWAYS; the port keeps
// PrimAdditive's LESSEQUAL, which passes the same way (the quads sit at near + 1, in front of every background object).
#pragma once
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/render/camera.hpp"
#include "alamo/render/lasers.hpp"  // PrimVertex

namespace alamo::render {

struct Flare {
    Float3 diffuse{1.0f, 1.0f, 1.0f};
    float radius = 10.0f;
    float fraction = 0.5f;
    int slot_x = 0, slot_y = 0;
    int num_slots = 4;
};

struct LensFlareType {
    std::string name;
    std::vector<Flare> flares;
};

class LensFlareLibrary {
public:
    // LensFlares.xml bytes; adds every <LensFlare Name> (a later one of the same name replaces it). False: not parseable.
    bool load(std::span<const uint8_t> xml);
    void add(LensFlareType t);
    // Case-insensitive, like the model manager's prototype lookup.
    const LensFlareType* find(std::string_view name) const;
    size_t size() const { return types_.size(); }

private:
    std::vector<LensFlareType> types_;
};

inline constexpr const char* kLensFlareTexture = "lensflare.tga";
inline constexpr float kLensFlareConeCos = 0.5f;   // T: a 60 degree cone around the view direction
inline constexpr float kLensFlareFadeRate = 2.0f;  // intensity per second while fading out

// The visibility of a light at `light` for the camera (0 outside the cone).
float lens_flare_visibility(const ViewMatrices& view, const Float3& light);
// The faded intensity: `target` at once when it is not below `current`, else down by kLensFlareFadeRate x dt.
float lens_flare_fade(float current, float target, float dt);

// One flare quad (vertices top-left, top-right, bottom-right, bottom-left; indices kLaserKiteIndices) for a light at
// `light`, seen through `view` with near plane `znear`. False: the light is behind the camera or the Flare is empty.
bool lens_flare_vertices(const Flare& f, const Float3& light, const ViewMatrices& view, float znear, float intensity,
                         PrimVertex (&out)[4]);

// A light of the frame: a flare type at a world position, keyed for the fade (owner x proxy).
struct LensFlareSource {
    const LensFlareType* type = nullptr;
    Float3 position{0, 0, 0};
    uint64_t key = 0;
};

// All flares of a frame in one batch. build() fades each source's intensity (dt seconds since the last build); a source
// that leaves the list (its owner gone) is dropped.
struct LensFlareGeometry {
    std::vector<PrimVertex> vertices;
    std::vector<uint32_t> indices;
    uint32_t sources = 0, quads = 0, hidden = 0;
    void build(std::span<const LensFlareSource> lights, const ViewMatrices& view, float znear, float dt);
    float intensity(uint64_t key) const {
        const auto it = fade_.find(key);
        return it == fade_.end() ? 0.0f : it->second;
    }

private:
    std::map<uint64_t, float> fade_;
};

}  // namespace alamo::render
