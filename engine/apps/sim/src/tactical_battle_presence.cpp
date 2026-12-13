#include "tactical_battle_internal.hpp"
#include "alamo/core/frames.hpp"

namespace alamo::sim {

const TacticalBattle::PresenceTypeInfo& TacticalBattle::presence_info(uint32_t type) {
    // Presence_Induced_Animations entries ("<anim type>, <type>, <type>, ..."). [port] repeated tags reach the
    // port as one flat token list, so a token naming a ModelAnimType starts the next entry.
    if (queries_.presence_cache.size() < catalog_->types().size()) queries_.presence_cache.resize(catalog_->types().size());
    static const PresenceTypeInfo kNone{};
    if (type >= queries_.presence_cache.size()) return kNone;
    PresenceTypeInfo& info = queries_.presence_cache[type];
    if (info.parsed) return info;
    info.parsed = true;
#ifdef ALAMO_SIM_HAVE_ANIM
    const objects::GameObjectTypes& ty = catalog_->types();
    const auto t = static_cast<objects::TypeIndex>(type);
    info.range = ty.get(t, objects::tags::Presence_Range);
    for (std::string_view tok : ty.get(t, objects::tags::Presence_Induced_Animations)) {
        while (!tok.empty() && std::isspace(static_cast<unsigned char>(tok.front()))) tok.remove_prefix(1);
        while (!tok.empty() && std::isspace(static_cast<unsigned char>(tok.back()))) tok.remove_suffix(1);
        if (tok.empty()) continue;
        const int32_t a = anim::find_anim_type(tok);
        if (a >= 0) {
            info.anims.push_back({a, {}});
        } else if (!info.anims.empty()) {
            const objects::TypeIndex r = ty.resolve_name(tok);
            if (r != objects::kNone) info.anims.back().second.push_back(static_cast<uint32_t>(r));
        }
    }
#endif
    return info;
}

void TacticalBattle::imposing_presence(objects::ObjectStore& store, const std::vector<uint8_t>& gated) {
#ifdef ALAMO_SIM_HAVE_ANIM
    // s78l t03 (TACTICAL_COMBAT slot 47 "s78l t03" (c), TACTICAL_GAPS 6.2): IMPOSING_PRESENCE 0x624ab0 on its interval-30
    // schedule (the store's: first due frame drawn at the attach, TACTICAL_GAPS 6.4). Each due presence object P (alive,
    // the behaviour enabled; death clones keep it) refreshes, for every battle unit R with IDLE that the cube of half size
    // P's Presence_Range around P finds, not dying, whose type lists P's type in Presence_Induced_Animations, R's record of P
    // to int(FPS x Unit_Presence_Relaxation_Time). #365 (R3f t06 [H], parked branch ANIM_PARTICLES §A.11): the cube is a
    // Query_AABB 0x20e780 over the projectile-collidable tree GOM +0xd8 - every object whose TREE BOX overlaps it, no
    // centre re-test. Skipped for an R with a target (TARGETING, a team member: its container's; suspended or not) or that
    // the moving gate stops. No draws; the order of the writes does not change the result.
    // [port] R is a battle unit (the gates read the unit tables); the tree's other objects with IDLE get no record.
    const GameMode* gm = hooks_ ? hooks_->anim_mode() : nullptr;
    if (!anim_ || !gm || &gm->primary() != &store || !services_.tick.mode || &services_.tick.mode->primary() != &store) return;
    const float fr = static_cast<float>(anim::kSimTicksPerSecond) * cfg_.presence_relaxation_seconds;  // #365: GameConstants when set
    const int32_t frames = fr >= 1.0f ? (fr < 1.0e9f ? static_cast<int32_t>(fr) : 1000000000) : 0;  // frame-cast-ok: range-guarded above
    if (frames < 1) return;
    anim::AnimBehaviors& beh = anim_->behaviors(*gm);
    const tactical::SpatialTree& tree = services_.tick.mode->trees().all();  // GOM +0xd8
    tactical::QueryContext& ctx = queries_.presence_query;
    const uint32_t mf = store.mode_frame();
    const objects::BehaviorTypeId kImposingPresence = 0x40;
    for (const objects::ObjectHandle p : store.all_objects()) {
        if (!store.alive(p)) continue;
        const uint32_t bi = store.behavior_index(p, kImposingPresence);
        if (bi == objects::kNone || !store.behavior_enabled(p, bi) || store.behavior_next_service(p, bi) > mf) continue;
        store.set_behavior_next_service(p, bi, mf + std::max<uint32_t>(1u, store.behavior_interval(p, bi)));
        const uint32_t pt = store.type(p);
        const float range = presence_info(pt).range;
        const Vec3 pp = store.position(p);
        const objects::ObjectId pid = store.id(p);
        tactical::Aabb cube;
        cube.min = {pp.x - range, pp.y - range, pp.z - range};
        cube.max = {pp.x + range, pp.y + range, pp.z + range};
        for (const tactical::EntityHandle hit : tree.query_aabb(cube, tactical::kSkipDead, ctx)) {
            const Unit* up = unit_by_id(static_cast<objects::ObjectId>(hit));
            if (!up) continue;
            const Unit& u = *up;
            const size_t i = static_cast<size_t>(up - units_.data());
            if (!u.alive || u.retreated || !store.active(u.h) || !store.has_behavior(u.h, objects::beh::Idle)) continue;
            if (i < gated.size() && gated[i]) continue;
            if (combat_->has_unit(u.id) && combat_->current_target(u.id) != tc::kNoObject) continue;
            bool listed = false;
            for (const auto& e : presence_info(store.type(u.h)).anims)
                listed = listed || std::find(e.second.begin(), e.second.end(), pt) != e.second.end();
            if (listed) beh.presence_refresh(u.id, pid, frames);
        }
    }
#else
    (void)store, (void)gated;
#endif
}

int32_t TacticalBattle::presence_pick(const objects::ObjectStore& st, int32_t unit, const anim::IdleRecord* records, size_t count) {
#ifdef ALAMO_SIM_HAVE_ANIM
    // The default idle type's presence step (0x395920 step 2): among the records whose object still exists the largest
    // value wins; on <= an allied record (0x2823e0) replaces a non-allied best (ascending presence id); the idle = the
    // first Presence_Induced_Animations entry of the unit's type listing the winner's type, else none (the plain idle).
    const objects::ObjectHandle uh = st.find(unit);
    if (!st.exists(uh)) return anim::kNoAnimType;
    const int32_t uo = st.owner(uh);
    bool have = false, best_allied = false;
    int32_t best_frames = 0;
    objects::TypeIndex best_type = objects::kNone;
    for (const anim::IdleRecord& r : std::span<const anim::IdleRecord>(records, count)) {
        const objects::ObjectHandle ph = st.find(r.presence);
        if (!st.exists(ph)) continue;
        const int32_t po = st.owner(ph);
        // 0x2823e0: relation == 0 (self or Ally); a neutral (not an enemy) presence owner is not allied.
        const bool allied = po == uo || (galaxy_ && galaxy_->allied(po, uo));
        if (!have || r.frames > best_frames || (allied && !best_allied)) {
            have = true;
            best_frames = r.frames;
            best_allied = allied;
            best_type = st.type(ph);
        }
    }
    if (!have) return anim::kNoAnimType;
    for (const auto& e : presence_info(st.type(uh)).anims)
        if (std::find(e.second.begin(), e.second.end(), static_cast<uint32_t>(best_type)) != e.second.end()) return e.first;
    return anim::kNoAnimType;
#else
    (void)st, (void)unit, (void)records, (void)count;
    return -1;
#endif
}

}  // namespace alamo::sim
