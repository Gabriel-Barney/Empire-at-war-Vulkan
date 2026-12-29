// The questions the tactical systems ask about the battle they run in: who fights whom, what stands on a build pad, who
// holds a garrisoned unit, how high the ground is and which clips a model has. The battle host (TacticalBattle) answers
// each one once for movement, combat, abilities, garrisons and capture points (combat's damage rules ask their build pad
// question through BattleHooks). EngagementQueries adds the questions only movement and combat ask; commands and questions of a single
// system stay in that system's own host structure.
//
// The defaults are the answers of a system without a host (unit tests, synthetic worlds). Combat and movement
// ask from their parallel phases, so every query is read-only, except the clip queries: serial phases only (the host loads
// a model on first use).
#pragma once
#include <cstdint>
#include <string_view>

namespace alamo::tactical {

class WorldQueries {
public:
    virtual ~WorldQueries() = default;

    // ---- relations (the player relation table: 0 allied, 1 enemy, 2 neutral) ----
    // The relation is enemy. Its negation is not `allied`: a neutral player and an owner outside the table are neither.
    // Default: two different owners, both >= 0.
    virtual bool hostile(int32_t a, int32_t b) const { return a >= 0 && b >= 0 && a != b; }
    // 0x39a230 / 0x39a2c0 (AI_TACTICAL §7.5.1): the relation a -> b is 0, own player included. Default: the same owner.
    virtual bool allied(int32_t a, int32_t b) const { return a == b; }
    // The player's faction is Is_Neutral (faction +0x108). Default: no player is.
    virtual bool neutral_player(int32_t /*player*/) const { return false; }

    // ---- build pads ----
    // `id` is a build pad whose under-construction or finished object is alive (0x42e3b0 / 0x42e3d0, HERO_CLASH §7.1).
    // Default: no build pads.
    virtual bool pad_occupied(int32_t /*id*/) const { return false; }

    // ---- garrisons ----
    static constexpr int32_t kNoHolder = 0x3FFFFF;  // = objects::kNoObjectId
    // The host a garrisoned unit is inside (obj +0x2b0: the parent, the grandparent for a team member), kNoHolder when it
    // is not inside one. Default: kNoHolder.
    virtual int32_t garrison_holder(int32_t /*unit*/) const { return kNoHolder; }

    // ---- terrain ----
    // The z an object lands on: the terrain or the water above it, 0 in space, -3e38 on a land map without terrain.
    // Default: 0.
    virtual float ground_height(float /*x*/, float /*y*/) const { return 0.0f; }

    // ---- clips (static model data, never a playing clock; serial phases only) ----
    // Whether a host has clip data at all: without it a rule timed by a clip takes its fixed fallback.
    virtual bool has_clips() const { return false; }
    // Frame count and fps of clip `type` (a ModelAnimType id; < 0: the XML name `name`) of `id`'s model. False when the
    // object has no model or the model lacks the clip. Default: no clips.
    virtual bool clip(int32_t /*id*/, int32_t /*type*/, std::string_view /*name*/, uint32_t /*variant*/, uint32_t& /*frames*/,
                      float& /*fps*/) const {
        return false;
    }
    // The number of variants of clip `type` on `id`'s model, 0 = no clip. Default: one when `clip` finds variant 0.
    virtual uint32_t clip_variants(int32_t id, int32_t type) const {
        uint32_t frames = 0;
        float fps = 0.0f;
        return clip(id, type, {}, 0, frames, fps) && frames > 0 && fps > 0.0f ? 1u : 0u;
    }
};

// The answers of a system without a host.
inline const WorldQueries& no_world() {
    static const WorldQueries q;
    return q;
}

}  // namespace alamo::tactical
