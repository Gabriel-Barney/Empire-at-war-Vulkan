// N1 stage 2 save / load of a running battle (owner: n2-host): tactical_battle.hpp "N1 stage 2 save / load".
#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/sim/save_session.hpp"
#include "tactical_battle_common.hpp"
#include "save_io.hpp"
#include "tactical_battle_ledger.hpp"
#include "alamo/tactical/garrison/capture.hpp"
#include "alamo/tactical/garrison/garrison.hpp"

namespace alamo::sim {

namespace {

constexpr uint32_t kBattleStateVersion = 38;  // 38: #2147 the released contents' mark; 37: #2240 map placements face (cos yaw, sin yaw), so the facings and tilts of older battles do not fit their map; 36: #1778 cinematic arrivals; 35: #733 the turned / attached hit particles; 34: #1205 the structure turrets; 33: #1171 the hyperspace arrival's target, direction and start; 32: #1174 the participants' Reinforce_Unit block; 31: #335 map placement tilts and 0x2B ALTs; 30: #758 the contained units (their host, state, release transform); 29: #660 campaign-battle production (the _Campaign build lists join the type tables); 28: #510 the land formation records' state-6 wait; 27: #402 how far the combat event lists are consumed; 26: #488 land formation records hold the block stack; 25: #357 spin-away wrecks and the units' motion snapshots; 24: #84 land retreat list taken at the request; 23: #222 HgOrderCost::ai (AI production entries keep their price); 22: tru2 t01 INDIGENOUS_UNIT list and spawner homes; 21: aitac t05 space reinforcement arrivals (ArrivalRec::reinforce); 20: ref2 t01 save ledger (BOMBARD_DELAY reward, map hints, marker names, pad levels); 19: cmb2 t03 / t04 AttackBlock::retry / hp; 18: cmb1 t01 land formation records; 17: skm2 t02 skirmish sides 2..7 (anchors, facings, records); 16: r3g t01 landing Land / Takeoff clip timing; 15: skm1 t07 skirmish garrison re-delivery; 14: TRU1 t06 retreat flight, t05 / t07 spawners and debris; 13: [port] fleet cohesion per player; 2: S7 t22 fighter formations; 3: S7 t24 formation follow_next / a1i t04 landing objects (two branches); 4: S7 t37 follow_next dropped (the follow is in the movement layer); 5: both merged (formations + landing objects); 6: story t06 victory monitor (replaces the end-hold fields); 7: q6 attacks on TEAM containers / s78f t02 FighterFormationRecord::pushed dropped (the auto blocks are in the movement save) (two branches); 8: both merged; 9: ccpgt t02 domination timer; 10: cu8k t01 Saber_Throw thrower machines; 11: cu8l t03 start fleet arrivals; 12: s78n t20 land attack blocks (exact: older versions are refused)
constexpr uint32_t kBattlePartVersion = 3;  // 3: mcx4 t05 cash points in the Garrison part; 2: s78n t06 running hero clashes in
                                            // the Combat part (only the current version is read, #961)

// One module system in a part: presence flag + a section with its own write.
template <class T>
void put_system(ByteWriter& w, const T* s) {
    w.boolean(s != nullptr);
    if (s) put_section(w, [s](ByteWriter& sub) { write_system(*s, sub); });
}

template <class T>
bool get_system(ByteReader& r, T* s) {
    const bool has = r.boolean();
    if (!r.ok() || has != (s != nullptr)) return false;
    return !s || get_section(r, [s](ByteReader& sub) { return read_system(*s, sub); });
}

// an archive that moves no data and notes the bytes of each field state_io hands it (a record list: the
// vector object itself), for TacticalBattle::check_save_ledger.
class LedgerProbe {
public:
    struct Field {
        uintptr_t at = 0;
        size_t size = 0;
    };
    std::vector<Field> fields;

    template <class... T>
    LedgerProbe& operator()(const T&... x) {
        (note(x), ...);
        return *this;
    }
    template <class T, class F>
    void seq(const std::vector<T>& s, F&&) {
        note(s);
    }
    template <class K, class T, class F>
    void map(const std::map<K, T>& s, F&&) {
        note(s);
    }

private:
    template <class T>
    void note(const T& x) {
        fields.push_back({reinterpret_cast<uintptr_t>(std::addressof(x)), sizeof(T)});
    }
    template <class T>
    void note(const save_io::TypeField<T>& f) {  // #144: the type field it marks, not the marker
        note(*f.p);
    }
};

}  // namespace

const char* TacticalBattle::save_part_name(SavePart p) {
    switch (p) {
        case SavePart::State: return "battle.state";
        case SavePart::Movement: return "battle.movement";
        case SavePart::Combat: return "battle.combat";
        case SavePart::Abilities: return "battle.abilities";
        case SavePart::Garrison: return "battle.garrison";
        case SavePart::Hangar: return "battle.hangar";
        case SavePart::Fog: return "battle.fog";
        case SavePart::Damage: return "battle.damage";
        case SavePart::Count: break;
    }
    return "battle.?";
}

// The host state of the battle, one field list for both directions (save_io.hpp). Self = TacticalBattle or const.
template <class Ar, class Self>
void TacticalBattle::state_io(Ar& a, Self& b) {
    // #144: type(field) marks a saved object type index (save_io.hpp): read through the active remap
    a(save_io::type(b.tables_state_.types_used), b.tables_state_.descs);  // checked against the rebuilt battle by read_part
    a.seq(b.parts_, [](auto& x, auto& p) {
        x(p.galactic, p.galactic_id, p.owner, save_io::type(p.type), p.side, p.reserve, p.starbase, p.structure, p.deployed, p.built);
        x(p.pop, p.power, p.spawned, p.alive, p.map, p.third, p.unplaced, save_io::type(p.other_type), p.spots);
        x(p.script_block);  // #1174 (state version 32)
        x(p.released);      // #2147 (state version 37)
    });
    // #758 (state version 30): the contained units, after the participants their releases created
    a.seq(b.contained_, [](auto& x, auto& c) { x(c.galactic, c.flagship, c.owner, save_io::type(c.type), c.state, c.at, c.face, c.participant); });
    a.seq(b.units_, [](auto& x, auto& u) {
        x(u.id, u.h, u.participant, save_io::type(u.type), u.side, u.movable, u.alive, u.retreated, u.tracked, u.engines_offline);
        x(u.dt_next, u.container, u.power, u.range, u.attached_to, u.attach_bone, u.flags_3a2, u.fighter_seen);
        x(u.snap0, u.snap1, u.snapped);  // #357 (25)
    });
    a.seq(b.teams_.containers, [](auto& x, auto& c) { x(c.id, c.h, c.alive, c.removed, c.team, save_io::type(c.type), c.owner, save_io::type(c.squad_type)); });
    auto timed = [](auto& x, auto& t) { x(t.id, t.h, t.frame); };
    a.seq(b.visuals_.particles, timed);
    a.seq(b.visuals_.hit_particles, [](auto& x, auto& r) { x(r.id, r.h, r.host, r.offset, r.facing, r.normal_local, r.normal); });  // #733 (35)
    a.seq(b.visuals_.dummies, timed);
    a.seq(b.visuals_.death_clones, timed);  // refixf t04
    a.seq(b.visuals_.spin_wrecks, [](auto& x, auto& w) { x(w.id, w.h, w.v, w.pts, w.dist, w.acc, w.roll, w.pitch, w.yaw, w.born); });  // #357 (25)
    a.seq(b.visuals_.structure_turrets, [](auto& x, auto& r) {  // #1205 (34)
        x(r.id, r.on, r.s.cur[0], r.s.cur[1], r.s.cur[2], r.s.tgt[0], r.s.tgt[1], r.s.tgt[2], r.s.idle, r.s.hold, r.s.aim);
        x(r.speed, r.extent, r.rest_delay, r.rest[0], r.rest[1], r.rest[2]);
    });
    a.seq(b.visuals_.effects, [](auto& x, auto& e) { x(e.id, e.asset, e.percent, e.frame); });
    a(b.deployment_.anchor[0], b.deployment_.anchor[1], b.deployment_.facing[0], b.deployment_.facing[1], b.deployment_.placed[0], b.deployment_.placed[1]);
    a(b.deployment_.drop_facing[0], b.deployment_.drop_facing[1]);  // a1h t06
    for (size_t s = 2; s < TacticalBattle::kMaxSides; ++s) a(b.deployment_.anchor[s], b.deployment_.facing[s], b.deployment_.placed[s], b.deployment_.drop_facing[s]);  // skm2 t02 (17)
    a.seq(b.deployment_.landings, [](auto& x, auto& l) {  // landing objects (state version 3)
        x(l.id, l.h, l.participant, l.state, l.timed, l.timer_start, l.timer_len, l.unloaded, l.next_offset, l.remove_frame);
        x(l.anim_start, l.anim_count, l.anim_rate);  // r3g t01 (state version 16)
        x(l.targets, l.units);
    });
    a(b.frame_, b.story_state_.retreat_allowed_frame, b.retreat_.side, b.retreat_.deadline, b.retreat_.complete, b.finished_);
    a(b.events_.consumed.hardpoints, b.events_.consumed.deaths, b.events_.consumed.survivors);  // #402 (state version 27)
    a(b.retreat_.land);  // #84 (state version 24)
    // victory monitor
    a(b.victory_.declared, b.victory_.declaration.type, b.victory_.declaration.player,
      b.victory_.declaration.countdown, b.victory_.declaration.silent, b.victory_.countdown, b.victory_.hold);
    a(b.victory_.queue, b.victory_.tsw_seen, b.victory_.declared_frame);
    a(b.victory_.cp_armed, b.victory_.cp_timer, b.victory_.cp_player);  // ccpgt t02 (state version 9)
    a.seq(b.victory_.records, [](auto& x, auto& r) { x(r.type, r.player, r.countdown, r.silent); });
    a.seq(b.victory_.tracked, [](auto& x, auto& t) { x(t.id, t.owner, t.base); });
    a(b.result_.winner, b.result_.victory, b.result_.retreated, b.result_.destroyed, b.result_.starbase_destroyed);
    {
        auto& s = b.stats_;
        a(s.frames, s.spawned, s.reinforcements, s.deaths, s.orders, s.shots, s.hits, s.containers, s.ability_events);
        a(s.activations, s.ability_commands, s.hardpoints_destroyed, s.particles, s.props, s.death_clones, s.smoke, s.dummies,
          s.anim_plays, s.death_clones_removed);
    }
    // [port: Gabriel] order queues
    a.seq(b.fleet_state_.queues, [](auto& x, auto& q) {
        x(q.id);
        x.seq(q.orders, [](auto& y, auto& o) {
            y(o.kind, o.player, o.group, o.target, o.hardpoint, o.x, o.y, o.facing, o.attack_move, o.flags, o.ability);
        });
        x(q.has_current, q.current);
    });
    a(b.fleet_state_.queue_group, b.fleet_state_.queue_used);
    a.seq(b.teams_.team_attacks, [](auto& x, auto& r) { x(r.attacker, r.container, r.member, r.goal); });  // q6 (state version 7)
    a(b.capture_.used);
    a(b.fog_state_.pings, b.fog_state_.enabled, b.fog_state_.global_active, b.fog_state_.global_render);
    // L1 systems
    a(save_io::type(b.l1_.desc_cache), b.l1_.in_asteroid, b.weather_.started, b.fog_state_.weather_dirty);
    a.seq(b.l1_.trackers, [](auto& x, auto& t) { x(t.id, t.acc, t.rate, t.next); });
    a(b.l1_.final_blow);
    a.seq(b.l1_.bombard, [](auto& x, auto& s) {
        x(s.player, s.faction, s.enabled, s.available, s.in_progress, s.timer_only, s.disabled);
        x(s.ready, s.interval, s.start, s.next_shot, s.cursor, s.deferred, s.shot, s.salvo, s.target);
    });
    a.seq(b.l1_.runs, [](auto& x, auto& s) {
        x(s.player, s.enabled, s.available, s.in_progress, s.disabled, s.ready, s.interval, s.last_start, save_io::type(s.bomber_type));
        x.seq(s.bombers, [](auto& y, auto& m) {
            y(m.id, m.marker, m.pos, m.dir, m.exit, m.speed, m.next_fire, m.projectile, m.range, m.recharge);
        });
        x(s.total);
    });
    a(b.l1_.used, b.l1_.planet_destroyed, b.l1_.tsw_story_winner);
    a.seq(b.l1_.tsw_debris, [](auto& x, auto& d) { x(d.tsw, save_io::type(d.type), d.pos, d.facing); });
    // Int-final: build pads
    a.seq(b.pads_.states, [](auto& x, auto& p) {
        x(p.pad, p.uc, p.built, p.builder, p.uc_end, p.cooldown_start, p.cooldown_end, p.locked, save_io::type(p.built_type));
    });
    a(b.pads_.used);
    // battle host (BT pass)
    a.seq(b.bt_.markers, [](auto& x, auto& m) { x(m.id, save_io::type(m.type), m.kind, m.owner, m.pos, m.facing, m.specific, m.used); });
    a.seq(b.bt_.removals, [](auto& x, auto& r) { x(r.owner, save_io::type(r.object_type), save_io::type(r.original_type), r.survived); });
    a(b.bt_.landing, b.bt_.shields, b.bt_.attrition_ids, b.bt_.attrition_kills, b.bt_.lead, b.bt_.lead_participant);
    a(b.bt_.raid, b.bt_.sw_killed, b.bt_.used, b.bt_.have_ds, b.bt_.ds_pos);
    a.seq(b.bt_.ramps, [](auto& x, auto& r) { x(r.id, r.rate); });
    // OI abilities
    a.seq(b.events_.oi_respawns, [](auto& x, auto& r) { x(r.due, save_io::type(r.type), r.owner, r.pos, r.facing); });
    a(b.events_.oi_global_frame);
    // hangars / station upgrade / production
    a.seq(b.hg_.order_cost, [](auto& x, auto& c) { x(c.order, c.player, c.cost, c.ai); });
    a.seq(b.hg_.upgrade_objs, [](auto& x, auto& u) { x(u.id, u.h); });
    a(b.hg_.orphans, b.hg_.prod_used, b.hg_.tech_bonus);
    a.seq(b.hg_.upgrades, [](auto& x, auto& u) { x(u.old_station, u.new_station, u.owner); });
    a(b.hg_.launches, b.hg_.used);
    // fighter formations
    a.seq(b.fighters_.records, [](auto& x, auto& f) { x(f.key, f.flags, f.goal, f.goal_object); });  // no `pushed` (v6)
    // Saber_Throw thrower machines (state version 10)
    a.seq(b.hg_.sabers, [](auto& x, auto& t) { x(t.thrower, t.target, t.aim, t.throw_frame, t.serial, t.projectile, t.catch_dist, t.end_frame); });
    a(b.deployment_.cancelled_reinforcements);  // #1778: signal 0x19 pending the next service
    // the start fleet's hyperspace arrivals (state version 11; a version 10 battle has none)
    a.seq(b.deployment_.arrivals, [](auto& x, auto& r) {
        x(r.id, r.container, r.timer, r.composes, r.reinforce);                                   // reinforce: v21
        x(r.target.x, r.target.y, r.target.z, r.dir.x, r.dir.y, r.dir.z, r.started, r.hide35);  // #1171: v33
        x(r.cinematic, r.reveal_suspended);  // #1778: v36
    });
    // s78n t20 stage A: the land attack blocks (state version 12)
    a.seq(b.teams_.attack_blocks, [](auto& x, auto& r) { x(r.mover, r.target, r.flags, r.next, r.gx, r.gy, r.ox, r.oy, r.oz, r.retry, r.hp); });  // ox..oz: v18, retry / hp: v19
    // [port] fleet cohesion per player (state version 13)
    for (auto& c : b.fleet_state_.cohesion) a(c);
    // the space retreat jump-out flight (state version 14)
    a(b.retreat_.flight.state, b.retreat_.flight.counter, b.retreat_.flight.release, b.retreat_.flight.sound,
      b.retreat_.flight.wait, b.retreat_.flight.dir, b.retreat_.flight.list);
    // indigenous spawners and debris pieces (state version 14)
    a.seq(b.spawners_.sources, [](auto& x, auto& s) { x(s.id, s.state, s.next, s.spawned); });
    a.seq(b.spawners_.debris, [](auto& x, auto& d) { x(d.id, d.particle, d.expiry, d.roll, d.pitch, d.yaw); });
    a(b.spawners_.scanned, b.spawners_.used);
    a(b.spawners_.indigenous);  // tru2 t01
    a.seq(b.spawners_.homes, [](auto& x, auto& e) { x(e.id, e.home, e.leash); });
    // the skirmish slots' start-force re-delivery (state version 15)
    a.seq(b.production_state_.sk_garrisons, [](auto& x, auto& g) { x(g.player, save_io::type(g.types), g.ids, g.timer, g.pending); });
    // the land formation records (state version 18; `locked` is derived each tick)
    a.seq(b.land_formations_.records, [](auto& x, auto& r) {  // #488 (state 26): the block stack
        x(r.mover);
        x.seq(r.blocks, [](auto& y, auto& k) {
            y(k.kind, k.object, k.hard_point, k.point.x, k.point.y, k.facing, k.threat, k.flags, k.pushed, k.own_speed, k.loop);
        });
        x(r.goal_z, r.next, r.seen, r.wait, r.deadline);  // #510 (state 28): the state-6 wait
    });
    // ref2 t01 (state version 20): STY1 t06 BOMBARD_DELAY, a story reward on the running battle; the map load's lookups by
    // object id - q6 t28 hints (Find_Hint), map1 t04 marker names, AI_GALACTIC_TOKENS 9.4 pad base levels - which a
    // rebuilt battle did not have again (the save-and-continue test's land_records fixture)
    a(b.story_state_.bombard_delay_override);
    a(b.map_state_.map_hints, b.map_state_.map_marker_names, b.pads_.levels);
    a.seq(b.map_state_.map_poses, [](auto& x, auto& p) { x(p.id, p.tilt_x, p.tilt_y, p.alt, p.spawn_health); });  // #335 (state 31)
}

bool TacticalBattle::check_save_ledger(std::string* err) const {
    struct Saved {
        const char* name;
        uintptr_t at;
        size_t size;
        bool walked;
    };
    std::vector<Saved> saved;
    // Each ledger name must be a member (a stale entry does not compile); the SAVED(.., state) ones are the ranges
    // state_io may write.
    const auto note = [&saved](const char* name, std::string_view how, const void* at, size_t size) {
        if (how == "state") saved.push_back({name, reinterpret_cast<uintptr_t>(at), size, false});
    };
#define ALAMO_LEDGER_SAVED(m, how, crc) note(#m, #how, std::addressof(m), sizeof(m));
#define ALAMO_LEDGER_OTHER(m, why) static_assert(sizeof(m) > 0, #m);
    ALAMO_TACTICAL_BATTLE_LEDGER(ALAMO_LEDGER_SAVED, ALAMO_LEDGER_OTHER, ALAMO_LEDGER_OTHER)
    ALAMO_TACTICAL_BATTLE_LEDGER_ANIM(ALAMO_LEDGER_SAVED, ALAMO_LEDGER_OTHER, ALAMO_LEDGER_OTHER)
    ALAMO_TACTICAL_BATTLE_LEDGER_AI(ALAMO_LEDGER_SAVED, ALAMO_LEDGER_OTHER, ALAMO_LEDGER_OTHER)
#undef ALAMO_LEDGER_SAVED
#undef ALAMO_LEDGER_OTHER
    LedgerProbe probe;
    state_io(probe, *this);
    const uintptr_t self = reinterpret_cast<uintptr_t>(this);
    for (const LedgerProbe::Field& f : probe.fields) {
        Saved* in = nullptr;
        for (Saved& s : saved)
            if (f.at >= s.at && f.at + f.size <= s.at + s.size) in = &s;
        if (!in) {
            const bool inside = f.at >= self && f.at < self + sizeof(TacticalBattle);
            if (err)
                *err = "state_io writes a field (" + (inside ? "byte " + std::to_string(f.at - self) : std::string("outside the battle object")) +
                       ", size " + std::to_string(f.size) + ") which no SAVED(.., state) member of the ledger holds";
            return false;
        }
        in->walked = true;
    }
    for (const Saved& s : saved)
        if (!s.walked) {
            if (err) *err = std::string("SAVED(") + s.name + ", state) is not written by state_io";
            return false;
        }
    return true;
}

void TacticalBattle::write_part(SavePart p, ByteWriter& w) const {
    w.u32(p == SavePart::State ? kBattleStateVersion : kBattlePartVersion);
    switch (p) {
        case SavePart::State: {
            save_io::Out o(w);
            state_io(o, *this);
            break;
        }
        case SavePart::Movement:
            put_system(w, movement_.get());
            put_system(w, &l1_.jumps);
            put_system(w, &l1_.engines);
            break;
        case SavePart::Combat:
            put_system(w, combat_.get());
            put_system(w, &weather_.system);
            put_system(w, &clash_.manager);  // s78n t06 (part version 2)
            break;
        case SavePart::Abilities:
            put_system(w, abilities_.get());
            put_system(w, &l1_.weapons);
            put_system(w, &l1_.fields);
            break;
        case SavePart::Garrison:
            w.boolean(true);
            put_system(w, &garrison_);
            put_system(w, capture_.points.get());
            put_system(w, capture_.cash && capture_.cash->point_count() > 0 ? capture_.cash.get() : nullptr);  // mcx4 t05 (part version 3)
            break;
        case SavePart::Hangar:
            put_system(w, hangars_.get());
            put_system(w, contents_.get());
            put_system(w, production_.get());
            put_system(w, &engine_loops_);
            break;
        case SavePart::Fog:
            w.boolean(true);
            put_system(w, &fog_state_.system);
            break;
        case SavePart::Damage:
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
            w.boolean(true);
            put_system(w, &damage_tracking_);
#else
            w.boolean(false);
#endif
            break;
        case SavePart::Count: break;
    }
}

void TacticalBattle::write_types(ByteWriter& w) const {
    w.u32(static_cast<uint32_t>(tables_state_.types_used.size()));
    for (const uint32_t t : tables_state_.types_used) w.u32(t);
}

bool TacticalBattle::read_types(ByteReader& r) {
    uint32_t n = 0;
    if (!r.count(n, 4)) return false;
    std::vector<uint32_t> saved(n);
    for (uint32_t& t : saved) t = objects::read_type_index(r);  // #144
    if (!r.ok() || !r.done() || saved.size() < tables_state_.types_used.size() ||
        !std::equal(tables_state_.types_used.begin(), tables_state_.types_used.end(), saved.begin()))
        return false;
    if (saved.size() > tables_state_.types_used.size())
        script_add_types(std::span<const uint32_t>(saved.data() + tables_state_.types_used.size(), saved.size() - tables_state_.types_used.size()));
    return tables_state_.types_used == saved;
}

bool TacticalBattle::read_part(SavePart p, ByteReader& r) {
    const uint32_t version = r.u32();
    if (!r.ok()) return false;
    // docs/DECISIONS.md "Save versions: only the current one until 1.0" (#961: part versions 1 and 2 were read before)
    if (!save_version_current(std::string(save_part_name(p)) + (p == SavePart::State ? " (TacticalBattle state)" : " (TacticalBattle part)"),
                              version, {p == SavePart::State ? kBattleStateVersion : kBattlePartVersion}))
        return false;
    switch (p) {
        case SavePart::State: {
            // Parsed into a scratch copy of the record lists via a backup: the current state is written first and read
            // back when the saved bytes do not fit (the read is all-or-nothing).
            ByteWriter backup;
            {
                save_io::Out o(backup);
                state_io(o, *this);
            }
            const std::vector<uint32_t> types_used = tables_state_.types_used, descs = tables_state_.descs;
            save_io::In in(r);
            deployment_.arrivals.clear();  // not in a version 10 state
            state_io_version_ = version;
            state_io(in, *this);
            state_io_version_ = 0;
            // types a game-object script added mid-battle (script_add_types) follow the rebuilt setup's list; they
            // are built onto the rebuilt tables again (same append order -> the same descriptor indices).
            const bool same = tables_state_.types_used == types_used && tables_state_.descs == descs;
            const bool extended = !same && tables_state_.types_used.size() > types_used.size() && tables_state_.descs.size() == tables_state_.types_used.size() &&
                                  std::equal(types_used.begin(), types_used.end(), tables_state_.types_used.begin()) &&
                                  std::equal(descs.begin(), descs.end(), tables_state_.descs.begin());
            bool ok = r.ok() && r.done() && (same || extended);
            for (const Unit& u : units_)
                if (u.participant >= parts_.size() || (u.container != 0xFFFFFFFFu && u.container >= teams_.containers.size())) ok = false;
            for (size_t i = 1; i < teams_.attack_blocks.size(); ++i)  // s78n t20 review: one block per mover, ascending (lower_bound)
                if (!(teams_.attack_blocks[i - 1].mover < teams_.attack_blocks[i].mover)) ok = false;
            for (size_t i = 1; i < land_formations_.records.size(); ++i)  // one record per mover, ascending
                if (!(land_formations_.records[i - 1].mover < land_formations_.records[i].mover)) ok = false;
            if (ok && extended) {
                const std::vector<uint32_t> saved_descs = tables_state_.descs;
                tables_state_.descs = descs;
                tables_extend();
                ok = tables_state_.descs == saved_descs;
            }
            if (!ok) {
                ByteReader br(backup.bytes());
                save_io::In restore(br);
                state_io(restore, *this);
                rebuild_spin_paths();
                return false;
            }
            rebuild_spin_paths();  // #357: the load 0x58c030 rebuilds each wreck's spline from its points
            map_state_.map_unit_ai_stamps.clear();  // #414: discard rebuild-time map-load stamps so post-load spawns cannot collide
            // cu8g t02 (CU8G_T02_ENV_PICK_RE §2): the environment is not saved; a loaded battle shows the map's start
            // environment (mini 25 through vf25's clamp), without a draw. [port] The saved weather state is kept and counts
            // as bound to it (no restart at the next land tick); retail's forced weather rebinds on load (2 + 2 synced
            // draws and one advance [M]) are not modelled.
            if (!set_environment(static_cast<int32_t>(map_state_.map.environments.start_index))) weather_.index = 0;
            weather_.bound = weather_.index;
            weather_.saved = 0xFFFFFFFFu;  // a Set_Cinematic_Environment(true) of the saving run is not remembered
            // The combat hooks' tick context (the synced RNG + the global frame of the last battle tick) is used by
            // command-phase hooks before the next battle tick: as in the saving run.
            resume_tick_context();
            return true;  // the host-fed pair gates are set in finalize_load (#952)
        }
        case SavePart::Movement:
            return get_system(r, movement_.get()) && get_system(r, &l1_.jumps) && get_system(r, &l1_.engines) && r.done();
        case SavePart::Combat:
            weather_.system.set_data(weather_.data.get());  // the saved scenario resolves in it (weather starts on the first service)
            if (!(get_system(r, combat_.get()) && get_system(r, &weather_.system))) return false;
            // the running hero clashes. The manager's entries and resolved types are the host's (set_hero_clash_data),
            // so the saved entry indices resolve against them.
            clash_.manager.clear();
            if (!get_system(r, &clash_.manager)) return false;
            if (!r.done()) return false;
            (void)clash_.manager.take_changed();  // the pairs reach the combat in finalize_load (#952)
            attach_rocket_terrain();  // the host terrain is not part of the save
            return true;
        case SavePart::Abilities:
            return get_system(r, abilities_.get()) && get_system(r, &l1_.weapons) && get_system(r, &l1_.fields) && r.done();
        case SavePart::Garrison: {
            const bool has = r.boolean();
            if (!has) return false;
            if (!get_system(r, &garrison_)) return false;
            // s78n t12 review: the saved battle had the capture system (its first garrison use made it) but this
            // rebuilt battle's setup made none - that first use came mid-battle (a reinforcement with GARRISON_UNIT, a
            // vehicle theft). Create the systems now, as the first use would have (relation callbacks, the capture
            // system the saved one loads into). The state part, read after the module parts, restores capture_.used.
            const bool has_captures = r.boolean();
            if (!r.ok()) return false;
            if (has_captures && !capture_.points) s4_init();
            if (has_captures != (capture_.points != nullptr)) return false;
            if (capture_.points && !get_section(r, [this](ByteReader& sub) { return read_system(*capture_.points, sub); })) return false;
            {  // the cash points
                const bool has_cash = r.boolean();
                if (!r.ok() || (has_cash && !capture_.cash)) return false;
                if (has_cash && !get_section(r, [this](ByteReader& sub) { return read_system(*capture_.cash, sub); })) return false;
            }
            return r.done();
        }
        case SavePart::Hangar:
            return get_system(r, hangars_.get()) && get_system(r, contents_.get()) && get_system(r, production_.get()) &&
                   get_system(r, &engine_loops_) && r.done();
        case SavePart::Fog: {
            const bool has = r.boolean();
            if (!has) return false;
            return get_system(r, &fog_state_.system) && r.done();
        }
        case SavePart::Damage: {
            const bool has = r.boolean();
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
            if (!has) return false;
            return get_system(r, &damage_tracking_) && r.done();
#else
            return r.ok() && !has && r.done();
#endif
        }
        case SavePart::Count: break;
    }
    return false;
}

// #951: the battle's load finalize step (CampaignBattles registers it on "battle.state"; SimHost::load runs it once after
// every chunk is read). The host-fed state derived from more than one part is synced here, after all of them, rather
// than in whichever part read came last, so a command before the next tick meets it as in the saving run:
//   #915 the squadron share groups (the units and containers of State, Movement's squads, Combat's units);
//   #952 the movement pair gates / "hidden" (s78n t18 review: State's units and containers, Garrison's holders, set on
//        Movement's units) and the running hero clash pairs (the HeroClashManager read with Combat -> CombatSystem).
void TacticalBattle::finalize_load() {
    teams_.index_containers();
    share_groups_sync();
    feed_pair_gates();
    hero_clash_sync();
}

}  // namespace alamo::sim
