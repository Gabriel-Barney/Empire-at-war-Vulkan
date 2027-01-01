#include "alamo/sim/battle_ai.hpp"

#include <cassert>
#include <map>

#include "alamo/core/sim_crc.hpp"
#include "alamo/sim/save_session.hpp"
#include "save_io.hpp"

namespace alamo::sim {

namespace cmd = alamo::commands;

// ---- N1 stage 2 save / load (owner: n2-host): chunk "battle.ai" ---------------------------------------------------
namespace {
// 2: UnitAI re-projection stamps; 3: a1h t02 object-goal follow records; 4: s78n t25.4 ObjectFollow::guard; 5 (lane on):
// + the AI lane's queued orders; 6 (lane on, sp3 slice 4e): + the movement-lock facts (published, job); 7 (lane off) /
// 8 (lane on): + the UnitAI attack-positioning stamps (unit_ai_second_) after the follow records; 9 (lane on, #633): + the
// queued pushes, the published danger copy and Prevent_AI_Usage answers; 10 (lane on, #634): + the published
// attack-positioning copy; 8 (lane off) / 11 (lane on, #1529): ObjectFollow::kind (FollowKind) replaces bool guard;
// 12 (lane on, #2585): lua::Diversion::Pending in the bridge and the lock facts, the DivertApplied push.
// Only the current lane-off / lane-on pair is read (docs/DECISIONS.md "Save versions: only the current one until 1.0";
// #960); both are current writes.
constexpr uint32_t kBattleAiSaveVersion = 8;
constexpr uint32_t kBattleAiLaneSaveVersion = 12;
bool get_locks(ByteReader& r, std::vector<lua::ScriptLockFact>& v) {
    uint32_t n = 0;
    if (!r.count(n, 18)) return false;
    v.resize(n);
    for (lua::ScriptLockFact& f : v) {
        f.id = r.i32();
        f.locked = r.u8();
        const uint8_t diversion = r.u8();
        if (diversion > static_cast<uint8_t>(lua::Diversion::Pending)) return false;
        f.diversion = static_cast<lua::Diversion>(diversion);
        f.goal = Vec3{r.f32(), 0.0f, 0.0f};
        f.goal.y = r.f32();
        f.goal.z = r.f32();
    }
    return r.ok();
}
template <class A, class F>
void follow_fields(A& a, F& f) {
    a(f.units, f.target, f.gx, f.gy, f.r, f.threat, f.next, f.kind);
}
template <class A, class P>
void push_fields(A& a, P& p) {  // BattleAi::LanePush (#633)
    a(p.kind, p.id, p.owner, p.on, p.x, p.y);
}
}

// one field list for the save (save_io::Out) and the CRC (save_io::Hash). Before, hash() kept its own list and
// left out ai_side_, opp_prev_, unit_ai_stamps_ and unit_ai_second_ (opportunity filtering, attack positioning).
template <class A>
void BattleAi::visit_saved(A& a) const {
    a(ai_side_);
    a.save_only(stale_, executed_);  // statistics (summary())
    a(opp_prev_, unit_ai_stamps_);
    a.seq(follows_.records, [](A& x, const ObjectFollow& f) { follow_fields(x, f); });
    a(unit_ai_second_);
    if (!world_->ai_lane()) return;
    // the host waited for the running job (lane_sync); a finished job not yet collected is saved as it is
    const auto command = [](A& x, const cmd::Command& c) { x.blob(cmd::encode_command(c)); };
    const auto lock = [](A& x, const lua::ScriptLockFact& f) { x(f.id, f.locked, f.diversion, f.goal); };
    a.save_only(lane_digest_);  // hash() takes it in the world's place
    a(lane_seq_);
    a.seq(lane_batch_, command);
    a.save_only(lane_job_.pending, lane_job_.frame, lane_job_.digest);
    a.save_only_seq(lane_job_.batch, command);
    a.seq(lane_locks_, lock);
    a.save_only_seq(lane_job_.locks, lock);
    a.seq(lane_pushes_, [](A& x, const LanePush& p) { push_fields(x, p); });  // #633
    a.save_only(lane_danger_, lane_prevent_answer_);  // copies of the world state its digest covers
    a.save_only(lane_attack_pos_);  // #634
}

void BattleAi::write(ByteWriter& w) const {
    assert(!lane_wait_ && "#636: lane_sync() before a save");
    w.u32(world_->ai_lane() ? kBattleAiLaneSaveVersion : kBattleAiSaveVersion);
    put_section(w, [this](ByteWriter& sub) { write_system(*world_, sub); });
    save_io::Out o(w);
    visit_saved(o);
}

void BattleAi::hash(StateHasher& h) const {
    if (world_->ai_lane()) h.u64(lane_digest_);  // the last collected job's world digest
    else world_->hash(h);
    save_io::Hash a(h);
    visit_saved(a);
}

bool BattleAi::read(ByteReader& r) {
    lane_sync();  // #636: a running job finishes before the loaded state replaces it
    // the lane-on version (lane block) only into an AI-lane world; the lane-off version into either (an AI-lane world then
    // starts with an empty batch)
    const uint32_t version = r.u32();
    const bool current = world_->ai_lane() ? save_version_current("battle.ai (BattleAi)", version, {kBattleAiSaveVersion, kBattleAiLaneSaveVersion})
                                           : save_version_current("battle.ai (BattleAi)", version, {kBattleAiSaveVersion});
    if (!r.ok() || !current) return false;
    const bool lane_version = version == kBattleAiLaneSaveVersion;
    const std::span<const uint8_t> world = r.raw(r.u32());
    std::vector<uint8_t> side;
    uint32_t stale = 0;
    std::map<std::string, std::pair<uint32_t, uint32_t>> executed;
    std::vector<std::pair<uint64_t, int32_t>> opp;
    std::map<objects::ObjectId, int32_t> stamps;
    save_io::In in(r);
    in(side, stale, executed, opp, stamps);
    std::vector<ObjectFollow> follows;
    in.seq(follows, [](save_io::In& a, ObjectFollow& f) { follow_fields(a, f); });
    std::map<objects::ObjectId, int32_t> seconds;
    in(seconds);
    uint32_t lane_seq = 0;
    uint64_t lane_digest = 0;
    std::vector<cmd::Command> lane_batch;
    LaneJob job;
    std::vector<lua::ScriptLockFact> lane_locks;
    std::vector<LanePush> pushes;
    std::vector<std::pair<uint32_t, float>> danger;
    std::vector<lua::PreventAiResult> prevent_answer;
    std::vector<int32_t> attack_pos;
    if (lane_version) {
        const auto get_batch = [&r](std::vector<cmd::Command>& out) {
            uint32_t n = 0;
            if (!r.count(n, 4)) return false;
            for (uint32_t i = 0; i < n && r.ok(); ++i) {
                const std::span<const uint8_t> bytes = r.raw(r.u32());
                size_t pos = 0;
                cmd::Command c;
                if (!r.ok() || cmd::decode_command(bytes, pos, c) != cmd::DecodeError::None || pos != bytes.size()) return false;
                if (!cmd::remap_payload_types(c.payload)) return false;  // #144
                out.push_back(std::move(c));
            }
            return r.ok();
        };
        lane_digest = r.u64();
        lane_seq = r.u32();
        if (!get_batch(lane_batch)) return false;
        job.pending = r.boolean();
        job.frame = r.u64();
        job.digest = r.u64();
        if (!get_batch(job.batch)) return false;
        if (!get_locks(r, lane_locks) || !get_locks(r, job.locks)) return false;
        save_io::In pin(r);
        pin.seq(pushes, [](save_io::In& x, LanePush& p) { push_fields(x, p); });
        pin(danger, prevent_answer);
        pin(attack_pos);
    }
    if (!r.ok() || !r.done() || side != ai_side_) return false;  // the AI players are rebuilt by start()
    const std::map<objects::ObjectId, int32_t> stamps_before = unit_ai_stamps_, seconds_before = unit_ai_second_;
    unit_ai_stamps_ = std::move(stamps);  // before relink(): its fill() must find every listed object stamped (no draws)
    unit_ai_second_ = std::move(seconds);
    const auto restore_stamps = [&] {
        unit_ai_stamps_ = stamps_before;
        unit_ai_second_ = seconds_before;
    };
    ByteReader wr(world);
    if (!read_system(*world_, wr) || !wr.ok() || !wr.done()) {
        restore_stamps();
        return false;
    }
    // battle.ai is the last battle chunk (CampaignBattles registers it after the battle parts): every other battle
    // system is restored, so the world takes its types / host callbacks now (tactical_ai.hpp relink).
    if (!world_->relink()) {
        restore_stamps();
        return false;
    }
    stale_ = stale;
    follows_.records = std::move(follows);
    executed_ = std::move(executed);
    opp_prev_ = std::move(opp);
    lane_seq_ = lane_seq;
    lane_batch_ = std::move(lane_batch);
    lane_digest_ = lane_digest;
    lane_job_ = std::move(job);
    lane_job_.seq0 = lane_seq_;  // #632: lane_seq_ does not move while a job is pending
    lane_job_.open = lane_job_.pending;
    // slice 4e: a lane-off save loaded into a lane-on world (no facts) takes the loaded bridge's
    lane_locks_ = lane_version ? std::move(lane_locks) : world_->object_bridge().script_lock_facts();
    lane_pushes_ = std::move(pushes);
    lane_danger_ = std::move(danger);
    lane_prevent_answer_ = std::move(prevent_answer);
    lane_attack_pos_ = std::move(attack_pos);
    // #633: a lane-off save loaded into a lane-on world takes the loaded world's copies
    if (world_->ai_lane() && !lane_version) lane_publish_copies();
    if (world_->ai_lane()) {
        lane_rebuild_difficulty();  // #634
        if (lane_version) lane_hidden_ = world_->object_bridge().hidden_sub_object_map();  // presentation only, not saved
    }
    view_.map_hints.clear();  // #634: captured again (the loaded battle's lists)
    view_.ship_names.clear();
    view_.valid = false;  // captured again at the next AI slot
    view_.grid_valid = false;  // the grid copy too (a loaded grid may have another state at the same version)
    hg_cand_used_ = static_cast<size_t>(-1);  // #646: the production candidates too (the loaded battle's type list)
    world_->object_bridge().lane_abilities = nullptr;  // sp3 slice 4b: likewise the ability records
    lane_unloaded_.clear();  // sp3 slice 4d: consumed within the tick of its apply
    if (world_->ai_lane()) publish_counts();  // #636: the loaded world's
    set_build_time_multipliers();  // #911: the loaded world's difficulties (a Set_Difficulty after the start)
    return true;
}

}  // namespace alamo::sim
