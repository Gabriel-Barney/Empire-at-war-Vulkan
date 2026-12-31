#include "tactical_battle_internal.hpp"
#include "alamo/sim/battle_tables.hpp"
#include "alamo/sim/reinforcement.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

// a1i t04 (A1_READINGS §35.1 / §35.3): the landing object of a land reserve drop. L = the company's
// Company_Transport_Unit[0], then its Landing_Transport_Variant when set; none -> no landing object (kNoObjectId). Created
// at (x, y), z = terrain + L's Hover_Offset [the +0xd8 vehicle-height term is [M]], facing = the side's entry-facing
// record, parent id = the reserve's galactic id; TRANSPORT_LANDING attached, carried type = the company type. Removal
// frame: the unload steps (one per team of min(Max_Squad_Size, n) Create_Team members or per other member) plus the finish
// step, each 2 s x (1 + s), s = the owner's Reinforcement_Deploy_Time_Multiplier list (0x4ad3a0: (int)(30 x seconds));
// [port] the Land / Takeoff clips take no time and there is no clearance wait (§35.2 state 4).
TacticalBattle::Landing TacticalBattle::spawn_landing(TacticalMode& mode, const Participant& p, float x, float y) {
    Landing out;
    const objects::GameObjectTypes& types = catalog_->types();
    if (p.type >= types.size()) return out;
    const std::vector<objects::TypeIndex> tr = types.get_type_refs(p.type, objects::tags::Company_Transport_Unit);
    objects::TypeIndex l = tr.empty() ? objects::kNone : tr.front();  // the first entry (0x400f30)
    if (l == objects::kNone || l >= types.size()) return out;
    std::string_view vname = types.get(l, objects::tags::Landing_Transport_Variant);  // one name (+0x1e68)
    while (!vname.empty() && std::isspace(static_cast<unsigned char>(vname.front())) != 0) vname.remove_prefix(1);
    while (!vname.empty() && std::isspace(static_cast<unsigned char>(vname.back())) != 0) vname.remove_suffix(1);
    if (const objects::TypeIndex v = vname.empty() ? objects::kNone : types.resolve_name(vname); v != objects::kNone && v < types.size())
        l = v;
    objects::SpawnParams sp;
    sp.type = l;
    sp.owner = p.owner;
    sp.position = {x, y, map_state_.map.terrain.sample_height(x, y) + types.get(l, objects::tags::Hover_Offset)};
    const Vec3 f = p.side < kMaxSides ? deployment_.drop_facing[p.side] : Vec3{};
    sp.facing = f.x == 0.0f && f.y == 0.0f ? facing_of_yaw(0.0f) : f;
    sp.parent_mode_id = p.built ? objects::kNoObjectId : p.galactic_id;  // tactical production pool entries
    const objects::ObjectHandle h = mode.spawn(sp, 1.0f);
    objects::ObjectStore& st = mode.primary();
    st.add_behavior(h, objects::beh::TransportLanding);
    st.set_carried_type(h, p.type);
    out.id = st.id(h);
    out.h = h;
    return out;
}

uint32_t TacticalBattle::landing_step_frames(int32_t player) const {
    const float s = abilities_ ? abilities_->player_list(player, tactical::abilities::PlayerList::ReinforcementDeploy) : 0.0f;
    const float secs = 2.0f * (1.0f + s);
    return secs > 0.0f ? static_cast<uint32_t>(frames_trunc(30.0f * secs)) : 0u;  // 0x4ad3a0: (int)(FPS x seconds)
}

void TacticalBattle::apply_elevated_vulnerability(objects::ObjectId id) {
    // 0x3a8550 (MCX4_T10_RE_ANSWERS §16 [H]): the land pair, or the space pair in a space mode (mode vf+0xe0 == 2); an
    // object with a modifier set gets one appended (0x38c850, not by source) Defense entry named "Elevated_Vulnerability",
    // category 0, value = factor (FoC land -2.0 / space -3.0: 3x / 4x damage taken, used as 1 - r), for the duration.
    if (!combat_ || !combat_->has_unit(id)) return;
    tc::ModifierSet* ms = combat_->unit_modifiers(id);
    if (!ms) return;
    static const uint32_t kElevatedCrc = name_crc("Elevated_Vulnerability");
    const float secs = catalog_->elevated_vulnerability_duration(space_);  // ledger: consumes GameConstants.Elevated_Vulnerability_Duration
    const float factor = catalog_->elevated_vulnerability_factor(space_);  // ledger: consumes GameConstants.Elevated_Vulnerability_Factor
    // ledger: consumes GameConstants.Space_Elevated_Vulnerability_Duration
    // ledger: consumes GameConstants.Space_Elevated_Vulnerability_Factor
    ms->insert(tc::ModList::Defense, 0, factor, tc::expiry_frame(frame_, secs, 30u), kElevatedCrc, static_cast<int32_t>(id));
}

bool TacticalBattle::reinforcement_vulnerability_disabled(int32_t player) const {
    // 0x527f00(player) = not the AND fold of the player's bool map +0x2c8; Battlefield_Modifier apply 0x6f02c0 inserts true
    // into it for each covered player (0x6f1130: the owner, or every ally with Apply_To_All_Allies) while
    // Disable_Reinforcement_Vulnerability (+0x194) is set, remove 0x6f13b0 erases it (MCX4_T10_RE_ANSWERS §15 [H]).
    if (!abilities_ || !tables_state_.data || tables_state_.data->special_disable_reinforcement_vulnerability.empty()) return false;
    const std::vector<uint8_t>& flag = tables_state_.data->special_disable_reinforcement_vulnerability;
    std::vector<objects::ObjectId> ids;
    abilities_->object_ids(ids);  // ascending id order
    std::vector<ta::AppliedSpecialView> views;
    for (const objects::ObjectId id : ids) {
        abilities_->applied_specials(id, views);
        for (const ta::AppliedSpecialView& v : views) {
            // ledger: consumes Battlefield_Modifier_Ability.Disable_Reinforcement_Vulnerability
            if (v.special >= flag.size() || flag[v.special] == 0) continue;
            const ta::SpecialAbilityDesc* s = abilities_->special_desc(v.special);
            const ta::ModifierReach reach = s ? ta::battlefield_modifier_reach(*s) : ta::ModifierReach::None;
            if (reach == ta::ModifierReach::None) continue;
            // [port] the owner as the combat system holds it (a team container, which is no combat unit, is not counted)
            const int32_t owner = combat_ && combat_->has_unit(id) ? combat_->owner(id) : -1;
            if (owner < 0) continue;
            if (owner == player || (reach == ta::ModifierReach::Allies && bt_allied(owner, player))) return true;
        }
    }
    return false;
}

uint32_t TacticalBattle::landing_clearance_delay(int32_t player) const {
    // 0x642ef0 (A1_READINGS §35.2 state 4, MCX4_T10_RE_ANSWERS §19 [H]): only when 0x28afb0 (a skirmish) and the landing is
    // not cinematic: D = the Plus fold of the player's int list +0x230 - the base entry Skirmish_Reinforcement_Delay_Frames
    // (player init 0x526890) plus each Battlefield_Modifier's int(F x m) - F (Reinforcement_Time_Multiplier) - then the
    // optional clamps +0x240 / +0x244 [port: their writers are not known; not applied].
    if (!cfg_.skirmish) return 0u;
    const int32_t f = catalog_->skirmish_reinforcement_delay_frames();  // ledger: consumes GameConstants.Skirmish_Reinforcement_Delay_Frames
    const float r = abilities_ ? abilities_->player_list(player, tactical::abilities::PlayerList::ReinforcementTime) : 0.0f;
    // [port] the reduced m - 1 of the float list stands for the per-entry deltas: int(F x (1 + r)) equals F + int(F x m) - F
    // for one entry.
    const auto d = static_cast<int32_t>(static_cast<float>(f) * (1.0f + r));
    return d > 0 ? static_cast<uint32_t>(d) : 0u;
}

bool TacticalBattle::landing_hidden(objects::ObjectId landing) const {
    for (const Landing& l : deployment_.landings)
        if (l.id == landing) return l.state == 4;
    return false;
}

uint32_t TacticalBattle::landings_in_flight(int32_t player) const {
    uint32_t n = 0;
    for (const Landing& l : deployment_.landings)
        if (l.timed && l.state != 3 && parts_[l.participant].owner == player) ++n;
    return n;
}

bool TacticalBattle::landing_locked(objects::ObjectId id) const {
    for (const Landing& l : deployment_.landings)
        if (l.timed && l.state == 2 && std::find(l.units.begin(), l.units.end(), id) != l.units.end()) return true;
    return false;
}

// a1i t04 (A1_READINGS §35.2, timed mode): state 4 waits (hidden) until no other landing in state 1 / 2 overlaps its
// footprint (drop_half_extents box along the yaw [port: the footprint AABB with z +-100 of 0x38de80 as an oriented box; only
// this battle's landings are seen]); state 1 plays Land (anim 0x2b) at 1.15 and turns into state 2 with the step timer once
// the clip passes 98 % (§35.2 service; [port] a model without the clip passes at once);
// each expiry spawns one team chunk (min(k, members left)) or one vehicle at the landing position (deploy member range)
// and sends it on a group move to its exit target [port: no forced-move flag in the movement system], locked
// (landing_locked); after the last member the next expiry finishes: unlock, the signal 0x19 record (landings_unloaded),
// state 3 and the take-off: Takeoff (0x2c) at 1.15, removed once it passes 98 % ([port] no clip: at once; the dust
// particle that goes at 50 % is not simulated). Untimed landings are only removed at their frame.
// Clip progress p = n x rate / count, n = sim frames since the play, rate = clip fps / 30 x 1.15 (the sim animation's clock,
// as the cinematic transports read it) [port: not clamped at the one-shot's last frame count - 2; every shipped Land /
// Takeoff clip has >= 151 frames, where 98 % comes before that frame].
void TacticalBattle::landing_service(TacticalMode& mode, SimRng& rng) {
    objects::ObjectStore& store = mode.primary();
    const objects::GameObjectTypes& types = catalog_->types();
    auto footprint = [&](const Landing& l) {
        DropBox b;
        const Vec3 q = store.position(l.h), f = store.facing(l.h);
        b.cx = q.x;
        b.cy = q.y;
        b.yaw_deg = f.x == 0.0f && f.y == 0.0f ? 0.0f : yaw_of(f);
        sim::drop_half_extents(types, catalog_, store.type(l.h), b.hx, b.hy);
        return b;
    };
    auto unloaded = [&](const Landing& l) {  // 0x6438a0: the signal 0x19 record (ReinforcementsUnloadedDataClass)
        const Participant& P = parts_[l.participant];
        LandingUnload rec;
        rec.landing = l.id;
        rec.galactic_id = P.galactic_id;
        rec.owner = P.owner;
        rec.carried_type = P.type;
        rec.units = l.units;
        records_.landings_unloaded_.push_back(std::move(rec));
    };
    // start clip `anim` at 1.15 on the landing (0 count: none) and read its progress.
    constexpr float kLandingClipSpeed = 1.15f;
    const auto start_clip = [&](Landing& l, int32_t anim) {
        uint32_t count = 0;
        float fps = 0.0f;
        l.anim_start = frame_;
        l.anim_count = 0;
        l.anim_rate = 0.0f;
        if (!anim_clip_info(mode, l.id, anim, count, fps) || count == 0 || !(fps > 0.0f)) return;
        l.anim_count = count;
        l.anim_rate = fps / 30.0f * kLandingClipSpeed;
        (void)play_clip(mode, l.id, static_cast<uint8_t>(anim), 0.0f, kLandingClipSpeed, services_.tick.global_frame);
    };
    constexpr int32_t kAnimLand = 0x2b, kAnimTakeoff = 0x2c;
    for (size_t li = 0; li < deployment_.landings.size(); ++li) {
        Landing& l = deployment_.landings[li];
        if (!store.alive(l.h)) {
            // a1j t01 (A1_READINGS §36): a timed landing destroyed before its finish. Its behaviour's detach (vf15 0x6442d0,
            // run when the object is deleted) finishes the unload when a unit is out (+0xb0 != 0): unlock, signal 0x19 with
            // the units out so far. With none out the original sends nothing and the Reinforce status waits forever
            // [port: the record is sent with no units, so the status's in-flight count still reaches 0]. The members not
            // yet out are lost.
            if (l.timed && l.state != 3) unloaded(l);
            l.finish(0);
            continue;
        }
        if (!l.timed) continue;
        const Participant& P = parts_[l.participant];
        const auto blocked = [&] {
            const DropBox mine = footprint(l);
            for (size_t o = 0; o < deployment_.landings.size(); ++o)
                if (o != li && (deployment_.landings[o].state == 1 || deployment_.landings[o].state == 2) && store.alive(deployment_.landings[o].h) &&
                    drop_boxes_overlap(mine, footprint(deployment_.landings[o])))
                    return true;
            return false;
        };
        if (!l.unload_due(frame_, [&] { return landing_clearance_delay(P.owner); }, blocked,
                          [&] { start_clip(l, kAnimLand); }, [&] { return landing_step_frames(P.owner); }))
            continue;
        const std::vector<uint32_t> members = spawn_types(P);
        const auto n = static_cast<uint32_t>(members.size());
        if (l.unloaded >= n) {  // 0x6438a0: finish
            unloaded(l);
            l.finish(frame_);
            start_clip(l, kAnimTakeoff);  // 0x644330 plays Takeoff at 1.15; removed past 98 %
            continue;
        }
        // 0x644330: one team chunk or one vehicle at the landing position.
        const int32_t mss = types.get(P.type, objects::tags::Max_Squad_Size);
        const uint32_t k = std::min(mss > 0 ? static_cast<uint32_t>(mss) : 10u, std::max(n, 1u));
        const uint32_t i = l.unloaded;
        const uint32_t cnt = members[i] < types.size() && types.get(members[i], objects::tags::Create_Team) ? std::min(k, n - i) : 1u;
        const Vec3 at = store.position(l.h);
        deployment_.drop_pos.assign(n, Vec3{at.x, at.y, 0.0f});
        // s78j t01 (TACTICAL_COMBAT §3.1.1 "Units leaving a land landing object") [H]: step j's units are created at the
        // landing centre facing along the step's offset O_j (0x20acd0((0, 0, 0), O_j)); a team's step 0 takes the
        // landing's own facing instead (vehicles have no step-0 override). O_j = the unload layout's step offset before the
        // passable-cell snap, rebuilt here from the landing position and the side's drop yaw (as order_reinforce built it).
        const Vec3 psi = store.facing(l.h);
        const bool team = cnt > 1 || (members[i] < types.size() && types.get(members[i], objects::tags::Create_Team));
        {
            const LandDropLayout lay = land_drop_layout(land_drop_shape(P.type), at.x, at.y, drop_yaw(P.side), 3.0f);
            const uint32_t j = l.next_offset;
            Vec3 f = psi;
            if (lay.ok && j < lay.group_x.size() && !(team && j == 0)) f = offset_facing(lay.group_x[j] - at.x, lay.group_y[j] - at.y);
            deployment_.drop_face.assign(n, f);
        }
        const size_t first = units_.size();
        const uint32_t pi = l.participant;  // deploy may grow parts_-held state; keep the index
        // #128: with the Landing stream on, a landing's unload step (its deploy and exit move) draws from its own stream.
        SimRng own;
        SimRng& srng = svc_rng(static_cast<uint32_t>(tactical::services::StreamId::Landing),
                               static_cast<uint64_t>(static_cast<uint32_t>(l.id)), rng, own);
        deploy(mode, pi, srng, i, cnt);
        deployment_.drop_pos.clear();
        deployment_.drop_face.clear();
        Landing& lr = deployment_.landings[li];
        // mcx4 tac2 (MCX4_T10_RE_ANSWERS §16a / §15 [H], 0x644330): each member of a team step gets Elevated_Vulnerability
        // unless the landing owner's player has a Disable_Reinforcement_Vulnerability entry; a single-object step always.
        const bool vuln = !team || !reinforcement_vulnerability_disabled(parts_[lr.participant].owner);
        mv::MoveOrder o;
        // #84: the cargo of a landing on the land retreat list counts as listed (retail lists transported units).
        const bool listed_cargo =
            !retreat_.land.empty() &&
            std::find(retreat_.land.begin(), retreat_.land.end(), lr.id) != retreat_.land.end();
        for (size_t u = first; u < units_.size(); ++u) {
            lr.units.push_back(units_[u].id);
            if (listed_cargo) retreat_.land.push_back(units_[u].id);
            if (units_[u].movable) o.units.push_back(units_[u].id);
            if (vuln) apply_elevated_vulnerability(units_[u].id);
        }
        if (!o.units.empty() && lr.next_offset < lr.targets.size()) {
            o.destination = {lr.targets[lr.next_offset].x, lr.targets[lr.next_offset].y};
            // s78k t01 (TACTICAL_COMBAT §3.1.1 "Units leaving a land landing object", MOVEMENT §6.1 / §3.5.1) [H]: the exit
            // move has flags 0x20 (a straight 2-point path without passability checks); a vehicle's block carries the
            // landing's yaw as its final facing (+0x5c = 1), so it turns to psi on arrival when more than 10 degrees off;
            // a team's block has none (+0x5c = 0) and keeps its travel heading.
            o.flags = mv::kMoveFlagSkipValidation;
            if (!team) o.final_facing_deg = yaw_of(psi);
            movement_->move(o, srng, frame_);
            ++stats_.orders;
        }
        lr.unloaded += cnt;
        ++lr.next_offset;
        lr.timer_start = frame_;
        lr.timer_len = landing_step_frames(P.owner);
    }
    // Take-off: removed at the frame (untimed: after the steps' timers; timed: r3g t01, once the Takeoff clip passes 98 %).
    size_t w = 0;
    for (size_t i = 0; i < deployment_.landings.size(); ++i) {
        const Landing& l = deployment_.landings[i];
        if (l.state == 3 && frame_ >= l.remove_frame && (!l.timed || !store.alive(l.h) || l.clip_passed(frame_))) {
            if (store.alive(deployment_.landings[i].h)) mode.destroy(deployment_.landings[i].h);
            continue;
        }
        if (w != i) deployment_.landings[w] = std::move(deployment_.landings[i]);
        ++w;
    }
    deployment_.landings.resize(w);
}

}  // namespace alamo::sim
