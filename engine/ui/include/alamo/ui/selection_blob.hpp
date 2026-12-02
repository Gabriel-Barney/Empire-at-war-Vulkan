// alamo_ui_draw - selection circles as 3D scene primitives (legacy docs/re/UI.md §1.3): the only world-space UI
// element that is not a projected 2D quad.
//   * Space (alBlob, flat): a unit quad ModelAsset in the XY plane with the ShadowBlobMaterials.xml material's
//     effect (Shader_Name, BlobStencilMasked.fx: render_phase Transparent) and textures Texture0 = Texture_Name
//     (i_selection_cutout_space.tga) / Texture1 = Texture_Name_2 (i_selection_<faction>.tga). Uploaded once per
//     material through Renderer::upload_model; each selected unit is one render::Instance (transform = scale
//     radius, translation = blob centre) appended to the frame's main instance list, so the renderer sorts it
//     into the Transparent bucket like any other transparent mesh.
//   * Land (#315): a terrain shadow blob (selection_ground_blob), as the original's alTerrainShadowBlob: the decoration
//     path builds its mesh over every terrain grid vertex under the circle (terrain::build_blob_geometry, heights =
//     terrain::Terrain::sample_height + kBlobLift) and draws the material's Shader_Name effect pass by pass (render
//     decorations.cpp; BlobStencilMasked.fx: the cutout into stencil bit 128, then the colour where it is not set), so
//     the circle drapes over ridges instead of clipping into them.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "alamo/assets/model.hpp"
#include "alamo/render/renderer.hpp"
#include "alamo/terrain/decorations.hpp"
#include "alamo/ui/hud_world.hpp"

namespace alamo::ui {

inline constexpr float kSpaceBlobLift = 0.5f;  // [port] z offset above the unit's plane (z-fighting guard)

// Unit quad (+-1 in X / Y, z = 0, normal +Z, uv (0,0) top-left) with `material`'s effect and textures; a material
// without Shader_Name gets the effect-less unlit stand-in with Texture_Name as BaseTexture.
std::shared_ptr<assets::ModelAsset> selection_blob_model(const terrain::ShadowBlobMaterial& material);
// Instance of an uploaded blob model for one blob (space).
render::Instance selection_blob_instance(const render::GpuModel& model, const SelectionBlob& blob);
// land - the terrain shadow blob of a selection circle: square 2 radius (the blob half-size) at the centre, not rotated,
// white, intensity = the blob's alpha, `material` = its index in the scene's ShadowBlobMaterials table.
terrain::ShadowBlob selection_ground_blob(const SelectionBlob& blob, uint32_t material);

}  // namespace alamo::ui
