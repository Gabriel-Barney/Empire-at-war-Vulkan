// Space avoidance tree (GOM +0x558) and the precise model test 0x38f900 (legacy docs/re/SPACE_AVOIDANCE.md), the rules behind
// the fighter locomotor's obstacle-avoidance hook (FighterAvoidFn, fighter.hpp; FIGHTER_FLYING §3.5).
//
// Pure geometry on host-supplied data: the host builds one AvoidModel per type (from the ALO collision meshes, model
// space, bind pose) and, per tick, the member list (AvoidObstacle, ascending object id, committed transforms); the
// hook then calls space_avoid(). No assets dependency here.
//
// Object transform [port] (the battle host's object_to_world): world = P + s (m.x X + m.y Y + m.z Z) with the planar
// facing f = (fx, fy) normalised, X = (-fy, fx, 0) (model left), Y = (-fx, -fy, 0) (models face -Y), Z = up, s =
// Scale_Factor. No pitch / roll.
#pragma once
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "alamo/tactical/movement/common.hpp"
#include "alamo/tactical/movement/fighter.hpp"

namespace alamo::tactical::movement {

// Model-space collision data of one type's model (§3.2, §5.3, §5.4).
struct AvoidModel {
    // Collision bound (alHModel +0x120): the bind-pose union of the collision-enabled meshes' boxes (shield bubble
    // included); centre 0, half 1 when the model has no collision mesh.
    F3 bound_c{0.0f, 0.0f, 0.0f}, bound_h{1.0f, 1.0f, 1.0f};
    // COLLISIONBOX sub-object (ModelClass +0x8c / +0x90): when present the precise test is the box path only.
    bool has_collision_box = false;
    F3 cbox_c, cbox_h;
    // Collision-enabled meshes in ALO order: model-space box (broad phase) and triangles (3 points each).
    struct Mesh {
        F3 lo, hi;
        bool shield = false;  // the `SHIELD` sub-object (skipped for types with the shield behaviour: mask 2 / 0)
        std::string name;     // ALO mesh name, upper case: the struck sub-object (TACTICAL_COMBAT §2.9 Q1 step 1)
        // S8 t13 (MOVEMENT §1.3 "Ray mesh set"): the mesh's attach bone is visible (the renderable's hidden bit 1 =
        // !(bone visibility bit 2)); the model builder sets it from the ALO bone visibility flag. The file's own mesh
        // is_hidden flag does NOT clear it. Read by avoid_ray_any only.
        bool bone_visible = true;
        std::vector<F3> tris;
        // #111: a bounding volume hierarchy over `tris` (avoid_build_index), so avoid_precise and avoid_precise_segment
        // visit only the triangles whose node boxes, grown by a margin at query time, the segment crosses; none (the
        // default, and a mesh of a few triangles) = every triangle in order. Performance only: the tests are an OR or a
        // strict nearest-t minimum, which no visiting order changes, and the margin keeps every triangle the exact test
        // hits, save a rounding-noise "hit" of a segment lying in a triangle's plane (space_avoid.cpp visit_triangles).
        // avoid_build_index is the only writer: an index built before `tris` changed would be stale.
        struct Node {
            F3 lo, hi;               // the box of the node's triangles
            uint32_t first = 0;      // leaf: first entry of `order`; inner node: index of its first child (the second follows)
            uint32_t count = 0;      // leaf: triangle count; 0 = inner node
        };
        std::vector<Node> nodes;     // nodes[0] is the root
        std::vector<uint32_t> order;  // triangle numbers (index into tris / 3) in leaf order
        // #109: `tris` four triangles at a time for avoid_ray_any (avoid_build_index): per block of four, the corners a
        // (x, y, z) and the edges b - a and c - a, each as four floats; a short last block is padded with zero triangles
        // (never a hit). Empty: the plain loop. Performance only: the 4-wide test is the same float operations in the
        // same order, so the same answer.
        std::vector<float> ray_blocks;
        // #109: when set by avoid_enable_lazy_index, visit_triangles builds nodes/order on first call and avoid_ray_any
        // builds ray_blocks on first call, thread-safely via call_once (same acceleration data, skipped for models that
        // are never ray-tested).
        struct LazyIndex;
        std::shared_ptr<LazyIndex> lazy;
    };
    std::vector<Mesh> meshes;
};
// #111: builds Mesh::nodes / order for every mesh of more than a few triangles (the host calls it once per model, after
// the meshes are filled). Deterministic; results of the tests below are unchanged.
void avoid_build_index(AvoidModel& m);
// #109: defers avoid_build_index's BVH and ray-block work per mesh until the first query that uses each.
void avoid_enable_lazy_index(AvoidModel& m);

// One member of the avoidance tree at query time.
struct AvoidObstacle {
    ObjectId id = -1;
    F3 pos;                   // P (obj +0x78), committed
    V2 facing{1.0f, 0.0f};    // planar facing (normalised by avoid_place)
    float scale = 1.0f;       // Scale_Factor
    const AvoidModel* model = nullptr;  // null: no model (box [P, P + 0.1], never hit)
    bool skip_shield = false; // the type has the shield behaviour: its SHIELD mesh is not tested (§5.6)
    bool collide = true;      // model-level collide switch (§5.5; off while contained) - gates the mesh path only
    F3 box_c, box_h;          // world AABB (§3.1), set by avoid_place
};

// §3.1: normalise the facing and compute the world AABB (no model: [P, P + 0.1]; else the collision bound through the
// object transform, OBB -> AABB).
void avoid_place(AvoidObstacle& o);
// Model -> world / world -> model (the [port] transform above; inverse divides by s).
F3 avoid_to_world(const AvoidObstacle& o, F3 m);
F3 avoid_to_model(const AvoidObstacle& o, F3 w);

// 0x20c850 slab test of the segment o -> o + d against [lo, hi]: a start inside (inclusive, all axes) sets `inside`
// and returns true; else the largest per-axis plane fraction t (min plane when o < min, max when o > max; first
// maximum), a miss when t < 0 or the point on the other axes leaves [lo, hi] (inclusive), and a hit only when
// t < t_best.
bool avoid_segment_box(F3 o, F3 d, F3 lo, F3 hi, float t_best, bool& inside);
// 0x20c410 two-sided segment-triangle test: |det| >= 1e-4, u in [0, 1], v >= 0, u + v <= 1, 0 < t < t_best.
bool avoid_segment_triangle(F3 o, F3 d, F3 a, F3 b, F3 c, float t_best);
// §5.2 precise test 0x38f900 of the segment a -> b (world) against one obstacle. `inside` is the hit record's byte 1
// (shared across candidates, never reset). No model: false. COLLISIONBOX: box path. Else (when `collide`) the
// collision-enabled meshes (skip_shield drops the SHIELD mesh): broad phase vs the mesh box, then its triangles.
bool avoid_precise(const AvoidObstacle& o, F3 a, F3 b, bool& inside);
// avoid 0x5c8b70 steps 2-4 (§6): the members whose world AABB overlaps (inclusive) the query box (centre, half), in
// the given order (the host passes ascending object id [port]); the first whose precise test hits decides: byte 1
// clear -> true with its position in hit_pos; byte 1 set -> skipped, and every later hit is rejected (false).
bool space_avoid(std::span<const AvoidObstacle> members, F3 centre, F3 half, F3 a, F3 b, F3& hit_pos);

// An XY grid over members' boxes (grown by a margin), so space_avoid visits only the members near the query: the
// candidates of the query's cells, in member order, through the same tests - the same result. Built once per
// snapshot; off (the scan) for a few members or a non-finite box.
struct AvoidGrid {
    float x0 = 0.0f, y0 = 0.0f, inv = 0.0f;
    int32_t nx = 0, ny = 0;
    std::vector<uint32_t> start, items;
    void build(std::span<const AvoidObstacle> members);
    bool on() const { return !start.empty(); }
};
bool space_avoid(std::span<const AvoidObstacle> members, const AvoidGrid& grid, F3 centre, F3 half, F3 a, F3 b, F3& hit_pos);

// the precise test 0x38f900 as the projectile segment query calls it (0x2abcf0, TACTICAL_COMBAT §3.4 /
// §2.9 Q1). Query mask `mask` (7 with Projectile_Does_Shield_Damage, else 5); mesh masks (§5.6) are 1, except the
// SHIELD mesh of a type with the shield behaviour (o.skip_shield), whose mask is `shield_mask` (2 while shield points
// > 0, else 0). One hit record over the whole model (t starts at 1.0, a hit needs 0 < t < record.t), so the surviving
// hit is the nearest; `mesh` is its index in AvoidModel::meshes (first in ALO order on equal t). No model: false.
// COLLISIONBOX: the slab test only, mesh -1 (no sub-object); a start inside is a hit at t 0 [port: retail latches
// byte 1, §5.7; only EM11_HYPERVADER has the box]. Else, when o.collide (§5.5), per mesh whose mask meets the query:
// broad phase vs the mesh box (private record), then its triangles.
struct AvoidSegmentHit {
    float t = 1.0f;
    int32_t mesh = -1;
};
bool avoid_precise_segment(const AvoidObstacle& o, F3 a, F3 b, uint32_t mask, uint32_t shield_mask, AvoidSegmentHit& hit);

// S8 t13 (MOVEMENT §1.3 "Ray mesh set, proxy bits, missing model"): the model ray query vf +0x80 in mode 0, mask 1, as the
// Fine_Tune_Occupied_Passability stamper calls it (alHModel 0x12c9c0 ORs alRenderableMesh 0x14c520 over its meshes): any
// hit of the segment a -> b (world) on a collision-flagged mesh (AvoidModel::meshes; hidden-in-file meshes included)
// whose attach bone is visible (Mesh::bone_visible), after the mesh's world AABB pretest; every triangle of the mesh
// (0x13e900). The COLLISIONBOX path, the collide switch and the hit record are not involved; a SHIELD mesh is skipped only
// when o.skip_shield (its mask +0xc0 is then not 1). No model: false.
bool avoid_ray_any(const AvoidObstacle& o, F3 a, F3 b);

}  // namespace alamo::tactical::movement
