#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "test_abilities_common.hpp"

namespace bo3split {

void test_oi_weapon_swap() {
    // ABILITIES_HARDPOINTS 2.5: SWAP_WEAPONS flips obj +0x324 (on and off) when the type has more than one weapon set
    // (Projectile_Types); TACTICAL_GAPS 2.3 Permanent_Weapon_Swap (Ground_Automatic) sets it to Weapon_Index at unit add.
    // The unit weapon then fires Projectile_Types[index].
    OiWorld w;
    ProjectileDesc pa, pb;
    pa.damage = 10.0f;
    pb.damage = 30.0f;
    w.cd.projectiles.push_back(pa);
    w.cd.projectiles.push_back(pb);
    AbilityObjectDesc sa;
    sa.unit_abilities = {rec(kSwapWeapons, 0.0f, 0.0f)};
    UnitDesc mal = oi_unit("MAL", 500.0f);
    mal.weapon_projectile = 0;
    mal.weapon_projectiles = {0, 1};
    const uint32_t md = push(w.cd, w.ad, mal, sa);
    UnitDesc one = oi_unit("Single", 500.0f);
    one.weapon_projectile = 0;
    one.weapon_projectiles = {0};
    const uint32_t od = push(w.cd, w.ad, one, sa);
    SpecialAbilityDesc ps = oi_special("Disruptor_Permanent_Swap", SpecialClass::WeaponSwap, ActivationStyle::GroundAutomatic);
    edit_fields<WeaponSwapFields>(ps).weapon_index = 1;
    const uint32_t psi = add_special(w.ad, ps);
    AbilityObjectDesc pa_desc;
    pa_desc.specials = {psi};
    UnitDesc merc = oi_unit("Disruptor_Merc", 100.0f);
    merc.weapon_projectile = 0;
    merc.weapon_projectiles = {0, 1};
    const uint32_t dd = push(w.cd, w.ad, merc, pa_desc);
    w.make(GameMode::Land);
    w.add(1, md, 0, {0, 0, 0});
    w.add(2, od, 0, {50, 0, 0});
    w.add(3, dd, 0, {100, 0, 0});
    CHECK(w.sys->weapon_index(1) == 0 && w.sys->current_weapon_projectile(1) == 0 && w.sys->weapon_set_count(1) == 2);
    CHECK(w.sys->weapon_index(3) == 1 && w.sys->current_weapon_projectile(3) == 1);  // permanent swap at add
    CHECK(w.ab->special_applied(3, name_crc("Disruptor_Permanent_Swap")));
    const ObjectId u1[] = {1}, u2[] = {2};
    CHECK(w.ab->set_unit_ability_mode(u1, kSwapWeapons, true, w.frame) == 1);
    CHECK(w.sys->weapon_index(1) == 1 && w.sys->current_weapon_projectile(1) == 1);
    CHECK(w.ab->set_unit_ability_mode(u1, kSwapWeapons, false, w.frame) == 1 && w.sys->weapon_index(1) == 0);
    w.ab->set_unit_ability_mode(u2, kSwapWeapons, true, w.frame);
    CHECK(w.sys->weapon_index(2) == 0);  // one weapon set: no flip
    // a Space mode world: Ground_Automatic is not applied
    OiWorld s;
    s.cd = w.cd;
    s.ad = w.ad;
    s.make(GameMode::Space);
    s.add(3, dd, 0, {0, 0, 0});
    CHECK(s.sys->weapon_index(3) == 0);
}
}  // namespace bo3split

namespace bo3split {

void test_oi_berserker_speed() {
    // TACTICAL_GAPS 2.3.2: the apply sets the locomotor speed override (+0x2a0 := Berserker_Speed, flag +0x29c); it is
    // read while the special is applied and cleared with it [inferred].
    OiWorld w;
    SpecialAbilityDesc b = oi_special("Berserk", SpecialClass::Berserker, ActivationStyle::UserInput);
    b.max_range = 500.0f;
    b.fields = BerserkerFields{7.5f, 1.0f, 1000.0f, 1.0f};  // 30 frames
    const uint32_t bs = add_special(w.ad, b);
    AbilityObjectDesc a;
    a.unit_abilities = {oi_gui(kBerserker, 0.0f, 60.0f, "Berserk")};
    a.specials = {bs};
    const uint32_t bd = push(w.cd, w.ad, oi_unit("Berserker", 1000.0f), a);
    const uint32_t td = push(w.cd, w.ad, oi_unit("Enemy", 1e6f), AbilityObjectDesc{});
    w.make(GameMode::Land);
    w.add(1, bd, 0, {0, 0, 0});
    w.add(2, td, 1, {100, 0, 0});
    CHECK(w.ab->speed_override(1) == -1.0f);
    const ObjectId one[] = {1};
    CHECK(w.ab->targeted_ability(one, kBerserker, 2, -1, w.frame) == 1);
    w.tick();
    CHECK(w.ab->special_applied(1, name_crc("Berserk")) && w.ab->speed_override(1) == 7.5f);
    CHECK(w.ab->speed_override(2) == -1.0f && w.ab->speed_override(99) == -1.0f);
    for (int i = 0; i < 60 && w.ab->special_applied(1, name_crc("Berserk")); ++i) w.tick();
    CHECK(!w.ab->special_applied(1, name_crc("Berserk")) && w.ab->speed_override(1) == -1.0f);
}
}  // namespace bo3split

namespace bo3split {

void test_oi_stun_over_water() {
    // trn1 t04 (ABILITIES_HARDPOINTS §4.12, RE reading 2026-11-15): Destroy_When_Stunned_Over_Water is tested by the stun
    // detonation (0x4d01c0) for every flagged enemy object in its radius, stunnable or not: water plane present and the
    // terrain more than 0.5 below it (host: under_water) -> Take_Damage kind 1, 999999, no source. A plain stun
    // (stun_unit: the Stun_Ability wave) never kills.
    for (const bool water_host : {true, false}) {
        OiWorld w;
        ProjectileDesc d;
        d.name = "Proj_Stun_Blast";
        d.max_speed = 10.0f;
        d.stun = true;
        d.stun_frames = 90;
        d.stun_radius = 200.0f;
        w.cd.projectiles = {d};
        UnitDesc u = oi_unit("MAL", 100.0f);
        u.stunnable = true;
        UnitDesc flagged = u;
        flagged.destroy_when_stunned_over_water = true;
        UnitDesc rigid = flagged;  // flagged but not STUNNABLE: still tested
        rigid.stunnable = false;
        const uint32_t fd = push(w.cd, w.ad, flagged, AbilityObjectDesc{});
        const uint32_t pd = push(w.cd, w.ad, u, AbilityObjectDesc{});
        const uint32_t rd = push(w.cd, w.ad, rigid, AbilityObjectDesc{});
        w.make(GameMode::Land);
        if (water_host) {
            SurfaceQueries q;
            q.under_water = [](float x, float) { return x < 0.0f; };
            w.sys->set_surface_queries(std::move(q));
        }
        w.add(1, fd, 1, {-50, 0, 0});  // flagged, over water
        w.add(2, fd, 1, {50, 0, 0});   // flagged, on land
        w.add(3, pd, 1, {-60, 0, 0});  // not flagged, over water
        w.add(4, rd, 1, {-70, 0, 0});  // flagged, not stunnable, over water
        w.add(5, fd, 1, {-80, 0, 0});  // flagged, over water: a plain stun only
        CHECK(w.sys->stun_unit(5, 30, w.frame));
        CHECK((w.sys->flags(5) & kUnitDead) == 0);
        ProjectileLaunch l;
        l.owner = 0;
        l.projectile = 0;
        l.from = Vec3{0, 0, 0};
        l.point = l.from;
        l.fuse_seconds = 0.0f;
        CHECK(w.sys->launch_projectile(l, w.frame));
        w.tick();  // spawned
        w.tick();  // detonates
        CHECK(!w.sys->alive(1) == water_host);  // a dead unit is dropped at the tick's end
        CHECK(!w.sys->alive(4) == water_host);
        CHECK(!w.sys->alive(5) == water_host);  // in the blast radius too
        CHECK(w.sys->alive(2) && w.sys->stunned(2, w.frame));
        CHECK(w.sys->alive(3) && w.sys->stunned(3, w.frame));
        CHECK(!w.sys->stunned(4, w.frame) || water_host);
    }
}
}  // namespace bo3split

namespace bo3split {

// ticks from the order to the Hack's owner change; count > 0: animation 0x5a has `count` frames at `fps`.
int oi_hack_timing(uint32_t count, float fps) {
    OiWorld w;
    SpecialAbilityDesc hk = oi_special("Hack", SpecialClass::Hack, ActivationStyle::UserInput);
    hk.max_range = 1000.0f;
    hk.look.target_particle_effect = "Force_Lightning_Smoke";  // vis1 t06
    const uint32_t hs = add_special(w.ad, hk);
    AbilityObjectDesc a;
    a.unit_abilities = {oi_gui(kTargetedHack, 0.0f, 10.0f, "Hack")};
    a.specials = {hs};
    const uint32_t ad = push(w.cd, w.ad, oi_unit("A", 100.0f), a);
    const uint32_t td = push(w.cd, w.ad, oi_unit("T", 100.0f), AbilityObjectDesc{});
    w.make(GameMode::Land);
    if (count > 0) {
        ::alamo::test::fake_world(*w.ab).clip_fn = [count, fps](ObjectId id, int32_t type, std::string_view, uint32_t, uint32_t& n, float& f) {
            if (id != 1 || type != 0x5a) return false;
            n = count;
            f = fps;
            return true;
        };
    }
    w.add(1, ad, 0, {0, 0, 0});
    w.add(2, td, 1, {300, 0, 0});
    const ObjectId one[] = {1};
    CHECK(w.ab->targeted_ability(one, kTargetedHack, 2, -1, w.frame) == 1);
    for (int i = 1; i <= 100; ++i) {
        w.tick();
        // vis1 t06 (ABILITY_PARTICLES §2.4): the target particle once per apply, on the hacked object.
        if (!w.ab->visual_events().empty())
            CHECK(w.ab->visual_events().size() == 1 && w.ab->visual_events()[0].target == 2 && w.ab->visual_events()[0].owner == 1 &&
                  w.ab->visual_events()[0].serial == 1 && w.ab->visual_events()[0].special == hs);
        if (w.sys->owner(2) == 0) {
            CHECK(w.ab->visual_events().size() == 1);
            return i;
        }
    }
    return -1;
}

// r3g t04 (CableAttackAbility 0x6f2d50 / 0x6f3180 / 0x6f3800): a snowspeeder cables a walker (Drop 110, Pull 140,
// Paralyze `paralyze`). After Drop + Pull services the wrapping starts; past 30 more services a walker still walking takes
// a kind-8 (Damage_Cable_Attack) kill for its hull health, credited to the speeder; a stopped one is stopped and locked for
// max(Paralyze, 70) services, then released. Returns the tick of the kill / lock (relative to the order) and the release.
// `leave` (#44 t03, 0x6f3180 read 2026-11-23 [H]): from that tick on the speeder's locomotor is no longer circling (state
// 0x26); during the drop / pull phase that ends the cable at once (0x6f2a30): no trip and no hold. -1: it keeps circling.
struct CableRun {
    int order_tick = 0, hit = -1, released = -1;
    bool died = false;
    uint8_t kind = 0;
    ObjectId killer = kNoObject;
};
CableRun oi_cable_run(bool walker_moving, float paralyze, int leave = -1) {
    OiWorld w;
    SpecialAbilityDesc cb = oi_special("Cable", SpecialClass::Cable, ActivationStyle::UserInput);
    cb.min_range = 0.0f;
    cb.max_range = 1000.0f;
    edit_fields<CableFields>(cb).drop_phase = 110.0f;
    edit_fields<CableFields>(cb).pull_phase = 140.0f;
    edit_fields<CableFields>(cb).paralyze_phase = paralyze;
    const uint32_t cs = add_special(w.ad, cb);
    AbilityObjectDesc a;
    a.unit_abilities = {oi_gui(kCableAttack, 0.0f, 10.0f, "Cable")};
    a.specials = {cs};
    const uint32_t sd = push(w.cd, w.ad, oi_unit("Speeder", 100.0f), a);
    UnitDesc wd = oi_unit("Walker", 5000.0f);
    wd.has_locomotor = true;
    const uint32_t td = push(w.cd, w.ad, wd, AbilityObjectDesc{});
    w.make(GameMode::Land);
    AbilityHost h;
    h.moving = [walker_moving](ObjectId id) { return id == 2 && walker_moving; };
    int tick = 0;
    h.circling = [&tick, leave](ObjectId id) { return id != 1 || leave < 0 || tick < leave; };
    w.ab->set_host(std::move(h));
    w.add(1, sd, 0, {0, 0, 0});
    w.add(2, td, 1, {50, 0, 0});
    const ObjectId one[] = {1};
    CHECK(w.ab->targeted_ability(one, kCableAttack, 2, -1, w.frame) == 1);
    CableRun r;
    for (int i = 1; i <= 800 && r.released < 0 && !r.died; ++i) {
        tick = i;
        w.tick();
        for (const DeathEvent& d : w.sys->deaths())
            if (d.id == 2) {
                r.died = true;
                r.kind = d.kind;
                r.killer = d.killer;
                r.hit = i;
            }
        if (r.hit < 0 && w.count(AbilityEventKind::Immobilised, 2) > 0) r.hit = i;
        if (r.hit >= 0 && !r.died && w.count(AbilityEventKind::Released, 2) > 0) r.released = i;
    }
    return r;
}

// r3g t02 (REMAINING_GAPS §5.2, 0x591a90): the timed DEPLOY_TROOPERS machine with clip data - Drop Rope 31 frames, Deploy
// Troopers 16, Lift Rope 31 on the walker, Rope Land 13 on each trooper (30 fps), bones at height 20 over flat ground 0
// (5 slide services). Ticks from the order: Drop Rope finishes after 29 (state 4 at that service), the troopers spawn at
// the next service (30); Deploy Troopers finishes 14 later (44): both troopers are released, each slides for its 5
// slide services and the landing service (the slide ends at 50: TrooperReleased's value) and is unlocked after Rope Land's
// 11 frames (61); Lift Rope finishes 29 after the release (73): the ability recharges and the walker is released. Without
// clip data the spawn stays instant (test_gaps_deploy_troopers).
// #57 t02 (0x591a90 / 0x590730 / 0x58fb80 / 0x630fe0): the clips are played for the host - Drop Rope at the deployed
// service (0), Deploy Troopers at the spawn (30), Lift Rope at the release (44), all blend 0; Rope Land on each trooper at
// its slide end (50), blend 0.1; one-shots at speed 1, index 0xFFFF (variant 0: one variant each, no draw).
// `cut` (review follow-up, [port]): 1 turns the ability off at tick 35 (troopers hanging), 2 kills the walker then; both
// release the hanging troopers at their next rope service (TrooperReleased, unlocked there: no slide); 1 also unlocks
// the walker at once.
// `turn` (#44 t04, R3G_ANIM_TIMED_RE §2 step 1 [H]): the walker is still turning in place (speed 0, not moving) for the
// first `turn` ticks; state 1 waits until it no longer moves or turns, so every time shifts by `turn`.
// `variants` (#57 t02): Drop Rope has two variants, 31 and 61 frames; the play draws one (index 0xFFFF) and the machine
// is timed on it: the troopers spawn at 30 after variant 0, at 60 after variant 1 (61 frames finish after 59).
void r3g_troopers_run(int cut, int turn = 0, bool variants = false) {
    OiWorld w;
    AbilityObjectDesc a;
    UnitAbilityRecord dt = rec(kDeployTroopers, 0.0f, 20.0f);
    dt.spawned_object_type = "Squad";
    dt.spawned_type = 7;
    dt.max_spawned_objects = 9;
    dt.owner_attachment_bones = {"B_Trooper_00", "B_Trooper_01"};
    a.unit_abilities = {dt};
    const uint32_t ud = push(w.cd, w.ad, oi_unit("AT_AT", 1000.0f), a);
    const uint32_t trd = push(w.cd, w.ad, oi_unit("Trooper", 50.0f), AbilityObjectDesc{});
    w.make(GameMode::Land);
    AbilityHost h;
    h.company_members = [](int32_t type, std::vector<int32_t>& m) {
        if (type != 7) return false;
        m = {100, 101};
        return true;
    };
    h.bone_position = [](ObjectId, std::string_view bone, Vec3& p) {
        p = Vec3{bone == "B_Trooper_00" ? 10.0f : 30.0f, 5.0f, 20.0f};
        return 1;
    };
    h.moving = [](ObjectId) { return false; };
    const uint32_t order_frame = w.frame;
    h.turning = [&w, order_frame, turn](ObjectId id) { return id == 1 && w.frame < order_frame + static_cast<uint32_t>(turn); };
    ::alamo::test::fake_world(*w.ab).clip_fn = [](ObjectId id, int32_t type, std::string_view, uint32_t variant, uint32_t& n, float& f) {
        f = 30.0f;
        n = 0;
        if (id == 1) n = type == 0x61 ? (variant == 1 ? 61u : 31u) : type == 0x5e ? 16u : type == 0x62 ? 31u : 0u;
        else if (type == 0x60) n = 13u;
        return n > 0;
    };
    if (variants)
        ::alamo::test::fake_world(*w.ab).clip_variants_fn = [](ObjectId id, int32_t type) -> uint32_t {
            if (id == 1) return type == 0x61 ? 2u : (type == 0x5e || type == 0x62) ? 1u : 0u;
            return type == 0x60 ? 1u : 0u;
        };
    w.ab->set_host(std::move(h));
    w.add(1, ud, 0, {0, 0, 0}, {0, 1, 0});
    const ObjectId one[] = {1};
    CHECK(w.ab->set_unit_ability_mode(one, kDeployTroopers, true, w.frame) == 1);
    CHECK(w.ab->spawn_requests().empty());  // nothing at the order
    int spawn = -1, released = -1, unlocked = -1, done = -1;
    int32_t rope_end = -1;
    const uint32_t f0 = w.frame;
    std::string plays;  // "type@tick:id/variant/loop/blend" per play, in order
    std::vector<AbilityAnimPlay> taken;
    for (int i = 0; i < 120; ++i) {
        // OiWorld::tick with the host's spawn pass between the ability tick and the event collection (which clears
        // the requests).
        const int at = static_cast<int>(w.frame - f0);
        w.collect();
        if (at == 35 && cut == 1) CHECK(w.ab->set_unit_ability_mode(one, kDeployTroopers, false, w.frame) == 1);
        if (at == 35 && cut == 2) w.sys->kill_unit(1, kNoObject, kKindNormal, w.frame);
        w.ab->tick(w.frame, w.trees, w.rng, serial_for);
        if (spawn < 0 && !w.ab->spawn_requests().empty()) {
            spawn = at;
            ObjectId tid = 50;
            const std::vector<SpawnRequest> reqs(w.ab->spawn_requests().begin(), w.ab->spawn_requests().end());
            for (const SpawnRequest& q : reqs) {
                CHECK(q.purpose == SpawnPurpose::Troopers && q.position.z == 20.0f);
                w.add(tid, trd, 0, q.position);
                CHECK(w.ab->bind_spawn(q.serial, tid));
                ++tid;
            }
        }
        w.collect();
        w.ab->take_anim_plays(taken);
        for (const AbilityAnimPlay& p : taken) {
            char b[64];
            std::snprintf(b, sizeof b, "%s%x@%d:%d/%u/%u/%.1f", plays.empty() ? "" : " ", static_cast<unsigned>(p.type),
                          static_cast<int>(p.frame - f0), static_cast<int>(p.id), p.variant, static_cast<unsigned>(p.loop), p.blend);
            if (p.speed != 1.0f) std::snprintf(b + std::strlen(b), sizeof b - std::strlen(b), "!speed");
            plays += b;
        }
        taken.clear();
        ++w.frame;
        if (released < 0 && w.count(AbilityEventKind::TrooperReleased) == 2) {
            released = at;
            rope_end = w.last(AbilityEventKind::TrooperReleased)->value - static_cast<int32_t>(f0);
        }
        if (unlocked < 0 && w.count(AbilityEventKind::Released, 50) > 0 && w.count(AbilityEventKind::Released, 51) > 0) unlocked = at;
        if (done < 0 && w.count(AbilityEventKind::Released, 1) > 0) done = at;
    }
    std::printf("r3g deploy troopers (cut %d, turn %d): spawn %d, released %d (rope end %d), unlocked %d, done %d; plays %s\n", cut,
                turn, spawn, released, rope_end, unlocked, done, plays.c_str());
    if (variants) {
        const bool v1 = plays.rfind("61@0:1/1/", 0) == 0;
        CHECK(v1 || plays.rfind("61@0:1/0/", 0) == 0);
        CHECK(spawn == (v1 ? 60 : 30) && released == spawn + 14);
        return;
    }
    if (turn > 0) {
        CHECK(spawn == 30 + turn && released == 44 + turn && rope_end == 50 + turn && unlocked == 61 + turn &&
              done == 73 + turn);
        return;
    }
    if (cut == 1) {  // released at once: no Rope Land
        CHECK(spawn == 30 && released == 35 && rope_end == 35 && unlocked == 35 && done == 35);
        CHECK(plays == "61@0:1/0/0/0.0 5e@30:1/0/0/0.0");
        CHECK(!w.ab->is_active(1, kDeployTroopers) && w.ab->countdown_counter(1, kDeployTroopers) > 0);
        return;
    }
    if (cut == 2) {
        CHECK(spawn == 30 && released == 35 && rope_end == 35 && unlocked == 35);
        return;
    }
    CHECK(spawn == 30 && released == 44 && rope_end == 50 && unlocked == 61 && done == 73);
    const std::string walker_plays = "61@0:1/0/0/0.0 5e@30:1/0/0/0.0 62@44:1/0/0/0.0 ";  // the troopers' plays in either order
    CHECK(plays == walker_plays + "60@50:50/0/0/0.1 60@50:51/0/0/0.1" || plays == walker_plays + "60@50:51/0/0/0.1 60@50:50/0/0/0.1");
    CHECK(w.count(AbilityEventKind::Immobilised, 50) == 1 && w.count(AbilityEventKind::Immobilised, 1) == 1);
    CHECK(!w.ab->is_active(1, kDeployTroopers) && w.ab->countdown_counter(1, kDeployTroopers) > 0);
    CHECK(w.ab->troopers_deployed(1) == 2);
}

void test_r3g_deploy_troopers_timed() {
    r3g_troopers_run(0);
    r3g_troopers_run(1);
    r3g_troopers_run(2);
    r3g_troopers_run(0, 5);  // #44 t04: a walker turning in place for 5 ticks deploys 5 ticks later
    r3g_troopers_run(0, 0, true);  // #57 t02: timed on the drawn Drop Rope variant
}

// ticks from the order to the Repair's heal; the model has HACKING 0x5a (`hack` frames) and REPAIRING 0x5b
// (`repair` frames, 0 = missing), both 30 fps. Repair times on 0x5b only (RepairAbility 0x70c580 / 0x70cb90).
int oi_repair_timing(uint32_t hack, uint32_t repair) {
    OiWorld w;
    SpecialAbilityDesc rp = oi_special("Repair", SpecialClass::Repair, ActivationStyle::UserInput);
    rp.max_range = 1000.0f;
    const uint32_t rs = add_special(w.ad, rp);
    AbilityObjectDesc a;
    a.unit_abilities = {oi_gui(kTargetedRepair, 0.0f, 10.0f, "Repair")};
    a.specials = {rs};
    const uint32_t ad = push(w.cd, w.ad, oi_unit("R", 100.0f), a);
    const uint32_t td = push(w.cd, w.ad, oi_unit("V", 100.0f), AbilityObjectDesc{});
    w.make(GameMode::Land);
    ::alamo::test::fake_world(*w.ab).clip_fn = [hack, repair](ObjectId id, int32_t type, std::string_view, uint32_t, uint32_t& n, float& f) {
        const uint32_t c = id != 1 ? 0u : type == 0x5a ? hack : type == 0x5b ? repair : 0u;
        if (c == 0) return false;
        n = c;
        f = 30.0f;
        return true;
    };
    w.add(1, ad, 0, {0, 0, 0});
    w.add(2, td, 0, {300, 0, 0});
    w.sys->set_health(2, 40.0f);
    const ObjectId one[] = {1};
    CHECK(w.ab->targeted_ability(one, kTargetedRepair, 2, -1, w.frame) == 1);
    for (int i = 1; i <= 200; ++i) {
        w.tick();
        if (w.sys->health(2) == 100.0f) return i;
    }
    return -1;
}
}  // namespace bo3split

namespace bo3split {

// enemy health lost to a 2 s Berserker (Damage 10 per pass); count > 0: animation 0x68 has `count` frames (30 fps).
float oi_berserker_damage(uint32_t count) {
    OiWorld w;
    SpecialAbilityDesc b = oi_special("Berserk", SpecialClass::Berserker, ActivationStyle::UserInput);
    b.max_range = 500.0f;
    b.fields = BerserkerFields{5.0f, 10.0f, 1000.0f, 2.0f};  // 60 frames
    const uint32_t bs = add_special(w.ad, b);
    AbilityObjectDesc a;
    a.unit_abilities = {oi_gui(kBerserker, 0.0f, 60.0f, "Berserk")};
    a.specials = {bs};
    const uint32_t bd = push(w.cd, w.ad, oi_unit("Berserker", 1000.0f), a);
    UnitDesc e = oi_unit("Enemy", 1000.0f);
    e.has_locomotor = true;
    const uint32_t td = push(w.cd, w.ad, e, AbilityObjectDesc{});
    w.make(GameMode::Land);
    if (count > 0) {
        ::alamo::test::fake_world(*w.ab).clip_fn = [count](ObjectId id, int32_t type, std::string_view, uint32_t, uint32_t& n, float& f) {
            if (id != 1 || type != 0x68) return false;
            n = count;
            f = 30.0f;
            return true;
        };
    }
    w.add(1, bd, 0, {0, 0, 0});
    w.add(2, td, 1, {100, 0, 0});
    const ObjectId one[] = {1};
    CHECK(w.ab->targeted_ability(one, kBerserker, 2, -1, w.frame) == 1);
    for (int i = 0; i < 80; ++i) w.tick();
    CHECK(!w.ab->special_applied(1, name_crc("Berserk")));
    return 1000.0f - w.sys->health(2);
}
}  // namespace bo3split

namespace bo3split {

void test_oi_anim_timings() {
    // OI t03 (ABILITIES_HARDPOINTS §4.13 [port]): clip position = sim frames since the start x (fps / 30) x speedup;
    // "at frame N" = first update with position >= N, "at the end" = position >= max(count - 2, 0); no clip: rate 1 and
    // the fixed fallbacks (removal with the last event, Hack 60 frames, Berserker window open).
    const std::array<int, 2> base = oi_generic_timing(0, 0.0f, 1.0f);
    CHECK(base[0] > 0 && base[1] == base[0]);  // no clip: hit and removal in the same update
    const std::array<int, 2> c30 = oi_generic_timing(20, 30.0f, 1.0f);
    CHECK(c30[0] == base[0] && c30[1] == base[0] + 8);  // end frame 18: held 8 frames past the hit at 10
    const std::array<int, 2> c15 = oi_generic_timing(20, 15.0f, 1.0f);
    CHECK(c15[0] == base[0] + 10 && c15[1] == base[0] + 26);  // half rate: hit at 20 sim frames, end at 36
    const std::array<int, 2> fast = oi_generic_timing(20, 30.0f, 2.0f);
    CHECK(fast[0] == base[0] - 5 && fast[1] == base[0] - 1);  // speedup 2: hit at 5 sim frames, end at 9
    const std::array<int, 2> short_clip = oi_generic_timing(5, 30.0f, 1.0f);
    CHECK(short_clip[0] == base[0] && short_clip[1] == base[0]);  // clip ends before the hit: removed with it
    // Hack: animation 0x5a end = ceil(max(count - 2, 0) / rate) sim frames, else kActionFrames (60).
    const int hack60 = oi_hack_timing(0, 0.0f);
    CHECK(hack60 > 60);
    CHECK(oi_hack_timing(32, 30.0f) == hack60 - 30);
    CHECK(oi_hack_timing(32, 60.0f) == hack60 - 45);
    CHECK(oi_hack_timing(33, 60.0f) == hack60 - 44);  // 31 / 2 rounds up to 16
    // Repair reads REPAIRING (0x5b), never HACKING: a 92-frame 0x5a changes nothing, the 0x5b length does.
    const int rep60 = oi_repair_timing(92, 0);  // no 0x5b clip: the 60-frame fallback
    CHECK(rep60 > 60);
    CHECK(oi_repair_timing(92, 32) == rep60 - 30);
    CHECK(oi_repair_timing(0, 32) == rep60 - 30);
    // the tow cable. Drop + Pull = 250 services, then 31 wrapping services: a walking walker dies (kind 8, the
    // speeder's kill) at the same service where a stopped one is locked; that lock lasts max(Paralyze, 70) services.
    const CableRun trip = oi_cable_run(true, 300.0f);
    const CableRun hold = oi_cable_run(false, 300.0f);
    const CableRun short_hold = oi_cable_run(false, 20.0f);
    std::printf("r3g cable: trip at %d (kind %u), hold %d..%d, short hold %d..%d\n", trip.hit, static_cast<unsigned>(trip.kind), hold.hit,
                hold.released, short_hold.hit, short_hold.released);
    CHECK(trip.died && trip.kind == 8 && trip.killer == 1 && trip.hit >= 281 && trip.hit <= 283);
    CHECK(!hold.died && hold.hit == trip.hit && hold.released - hold.hit == 300);
    CHECK(!short_hold.died && short_hold.hit == trip.hit && short_hold.released - short_hold.hit == 70);
    // #44 t03: a speeder that stops circling while the cable drops / pulls (tick 100 < 250) lets the walker go: no trip and
    // no hold by tick 800. Once the wrapping has started (tick 260) the check is gone (0x6f3800 has none): it still trips.
    const CableRun let_go = oi_cable_run(true, 300.0f, 100);
    const CableRun late = oi_cable_run(true, 300.0f, 260);
    std::printf("r3g cable: left circling at 100: hit %d died %d; at 260: hit %d died %d\n", let_go.hit, let_go.died ? 1 : 0, late.hit,
                late.died ? 1 : 0);
    CHECK(!let_go.died && let_go.hit < 0);
    CHECK(late.died && late.hit == trip.hit);
    test_r3g_deploy_troopers_timed();  // r3g t02
    // Berserker: passes on counters 55, 50, ... 5 (n = 5 .. 55); a 50-frame clip loops at 49, window (10, 40) strict:
    // n = 15, 20, 25, 30, 35 only.
    CHECK(oi_berserker_damage(0) == 110.0f);
    CHECK(oi_berserker_damage(50) == 50.0f);
}
}  // namespace bo3split

namespace bo3split {

void test_battle(const char* golden, const char* write_golden) {
    const uint32_t kTicks = 900;
    Battle a;
    const CrcLog serial = a.run(kTicks, serial_for);
    const CombatStats& st = a.w.sys->stats();
    std::printf("battle: %u ticks, shots %llu, hits %llu, deaths %llu, hardpoint kills %llu, ability events %llu, "
                "activations %llu, units left %zu\n",
                kTicks, static_cast<unsigned long long>(st.shots), static_cast<unsigned long long>(st.hits),
                static_cast<unsigned long long>(st.deaths), static_cast<unsigned long long>(a.hp_kills),
                static_cast<unsigned long long>(a.ability_events), static_cast<unsigned long long>(a.activations),
                a.w.sys->unit_count());
    CHECK(st.shots > 100 && st.hits > 50);
    CHECK(a.hp_kills > 0);  // hardpoints were targeted and destroyed
    CHECK(a.activations > 5);
    const unsigned hw = std::max(2u, std::thread::hardware_concurrency());
    for (unsigned threads : {1u, 4u, hw}) {
        Battle b;
        const CrcLog par = b.run(kTicks, alamo::test::make_thread_parallel_for(threads));
        const CrcDivergence dv = first_divergence(serial, par);
        if (dv.diverged) std::printf("threads %u: %s\n", threads, dv.message.c_str());
        CHECK(!dv.diverged);
    }
    if (write_golden) {
        std::string err;
        CHECK(serial.save(write_golden, &err));
        std::printf("golden written: %s\n", write_golden);
    }
    if (golden) {
        CrcLog g;
        std::string err;
        if (!CrcLog::load(golden, g, &err)) {
            std::printf("FAIL golden %s: %s (generate with --write-golden)\n", golden, err.c_str());
            ++g_fail;
        } else {
            const CrcDivergence dv = first_divergence(g, serial);
            if (dv.diverged) std::printf("golden: %s\n", dv.message.c_str());
            CHECK(!dv.diverged);
        }
    }
    std::printf("battle final combined crc %016llx\n",
                static_cast<unsigned long long>(serial.records.empty() ? 0 : serial.records.back().combined));
}
}  // namespace bo3split

namespace bo3split {

void test_allocations() {
    Battle b;
    b.run(60, serial_for, false);
    uint64_t in_tick = 0;
    for (uint32_t i = 0; i < 540; ++i) {
        const uint32_t f = b.w.frame;
        b.script(f);
        g_allocs = 0;
        g_count = true;
        b.w.sys->tick(f, b.w.trees, b.w.rng, serial_for);
        g_count = false;
        if (g_allocs.load()) std::printf("  tick %u: %llu allocation(s)\n", f, static_cast<unsigned long long>(g_allocs.load()));
        in_tick += g_allocs.load();
        for (const DeathEvent& d : b.w.sys->deaths()) b.w.trees.remove(static_cast<EntityHandle>(d.id));
        b.w.ab->clear_events();
        ++b.w.frame;
    }
    std::printf("allocations in 540 steady-state ticks (combat + abilities): %llu\n", static_cast<unsigned long long>(in_tick));
    CHECK(in_tick == 0);
}
}  // namespace bo3split

namespace bo3split {

SavedBattle save_battle(const CombatSystem& c, const AbilitySystem& a, const SimRng& rng) {
    SavedBattle s;
    ByteWriter wc, wa, wr;
    c.write(wc);
    a.write(wa);
    rng.write(wr);
    s.combat = wc.bytes();
    s.abilities = wa.bytes();
    s.rng = wr.bytes();
    return s;
}
}  // namespace bo3split

namespace bo3split {

bool load_battle(CombatSystem& c, AbilitySystem& a, SimRng& rng, const SavedBattle& s) {
    ByteReader rc(s.combat), ra(s.abilities), rr(s.rng);
    return c.read(rc) && a.read(ra) && rng.read(rr);
}
}  // namespace bo3split

namespace bo3split {

// Every hash of both systems (abilities, combat incl. the S9 extension) and the synced RNG.
uint64_t battle_digest(const CombatSystem& c, const AbilitySystem& a, const SimRng& rng) {
    StateHasher h;
    a.hash(h);
    c.hash_units(h);
    c.hash_projectiles(h);
    c.hash_modifiers(h);
    c.hash_delayed(h);
    c.hash_extended(h);
    rng.hash(h);
    return h.digest();
}
}  // namespace bo3split

namespace bo3split {

void test_save_load_battle() {
    const uint32_t kBefore = 270, kAfter = 630;
    Battle a;
    a.run(kBefore, serial_for, false);
    // Mid-battle: abilities active / recharging (tractor beams, ion shot, stealth, laser defense, concentrate fire ...).
    uint32_t counting = 0, active = 0;
    for (ObjectId id = 1; id <= 13; ++id)
        for (uint8_t t = 1; t <= kMaxAbilityType; ++t) {
            if (a.w.ab->countdown_counter(id, t) > 0) ++counting;
            if (a.w.ab->is_active(id, t)) ++active;
        }
    CHECK(counting > 0);
    CHECK(a.w.sys->projectile_count() > 0);
    const SavedBattle saved = save_battle(*a.w.sys, *a.w.ab, a.w.rng);

    Battle b;
    CHECK(load_battle(*b.w.sys, *b.w.ab, b.w.rng, saved));
    b.w.frame = a.w.frame;
    for (const Battle::Mover& m : b.movers)
        if (!b.w.sys->has_unit(m.id)) b.w.trees.remove(static_cast<EntityHandle>(m.id));
    const SavedBattle again = save_battle(*b.w.sys, *b.w.ab, b.w.rng);
    CHECK(again.combat == saved.combat && again.abilities == saved.abilities);  // write -> read -> write
    CHECK(battle_digest(*a.w.sys, *a.w.ab, a.w.rng) == battle_digest(*b.w.sys, *b.w.ab, b.w.rng));
    CHECK(a.registry.capture(a.w.frame).combined == b.registry.capture(b.w.frame).combined);

    const ParallelFor pf4 = alamo::test::make_thread_parallel_for(4);
    uint32_t diverged = 0, events = 0, activations = 0;
    for (uint32_t i = 0; i < kAfter; ++i) {
        const uint32_t f = a.w.frame;
        a.script(f);
        a.w.tick();
        b.script(f);
        b.w.tick(pf4);
        events += static_cast<uint32_t>(a.w.ab->events().size());
        bool same = a.w.ab->events().size() == b.w.ab->events().size();
        for (size_t k = 0; same && k < a.w.ab->events().size(); ++k) {
            const AbilityEvent& x = a.w.ab->events()[k];
            const AbilityEvent& y = b.w.ab->events()[k];
            same = x.kind == y.kind && x.type == y.type && x.id == y.id && x.target == y.target && x.frame == y.frame;
            if (x.kind == AbilityEventKind::Activated) ++activations;
        }
        a.w.ab->clear_events();
        b.w.ab->clear_events();
        if (!same || battle_digest(*a.w.sys, *a.w.ab, a.w.rng) != battle_digest(*b.w.sys, *b.w.ab, b.w.rng)) {
            if (diverged == 0) std::printf("abilities save/load: diverged at frame %u\n", f);
            ++diverged;
        }
    }
    CHECK(diverged == 0);
    CHECK(events > 0 && activations > 0);  // the continuation used abilities (frames 400 / 450)
    const SavedBattle end_a = save_battle(*a.w.sys, *a.w.ab, a.w.rng), end_b = save_battle(*b.w.sys, *b.w.ab, b.w.rng);
    CHECK(end_a.combat == end_b.combat && end_a.abilities == end_b.abilities && end_a.rng == end_b.rng);
    std::printf("abilities save: %zu + %zu bytes at frame %u (%u counting slots, %u active), %u ticks continued identically "
                "(%u events)\n",
                saved.abilities.size(), saved.combat.size(), kBefore, counting, active, kAfter, events);
}
}  // namespace bo3split

namespace bo3split {

// OI follow-up t01 / t03 (ABILITIES_HARDPOINTS §4.14, A1_READINGS §28.9): a Sith with Force_Lightning (FL_Attack 0x28: a
// 32-frame 30 fps clip when `clips`), FORCE_SIGHT and HUNT; troopers 2, 3 in range. `script_lock` is the host's share.
void oi_gate_world(OiWorld& w, bool clips, const bool* script_lock) {
    SpecialAbilityDesc l = oi_special("Lightning", SpecialClass::ForceLightning, ActivationStyle::UserInput);
    l.max_range = 300.0f;
    edit_fields<ForceLightningFields>(l).victims.max = 1;
    edit_fields<ForceLightningFields>(l).victims.radius = 10.0f;
    const uint32_t ls = add_special(w.ad, l);
    AbilityObjectDesc a;
    a.unit_abilities = {oi_gui(kForceLightning, 0.0f, 30.0f, "Lightning"), rec(kForceSight, 0.0f, 0.0f), rec(kHunt, 0.0f, 0.0f)};
    a.specials = {ls};
    const uint32_t ud = push(w.cd, w.ad, oi_unit("Sith", 100.0f), a);
    const uint32_t td = push(w.cd, w.ad, oi_unit("Trooper", 100.0f), AbilityObjectDesc{});
    w.make(GameMode::Land);
    AbilityHost h;
    if (clips)
        ::alamo::test::fake_world(*w.ab).clip_fn = [](ObjectId, int32_t type, std::string_view, uint32_t, uint32_t& n, float& f) {
            if (type != 0x28) return false;
            n = 32;
            f = 30.0f;
            return true;
        };
    h.movement_locked = [script_lock](ObjectId id) { return id == 1 && script_lock && *script_lock; };
    h.map_rect = [](Vec3& lo, Vec3& hi) {
        lo = Vec3{-1000.0f, -1000.0f, 0.0f};
        hi = Vec3{1000.0f, 1000.0f, 0.0f};
        return true;
    };
    w.ab->set_host(std::move(h));
    w.add(1, ud, 0, {0, 0, 0});
    w.add(2, td, 1, {150, 0, 0});
    w.add(3, td, 1, {150, 100, 0});
}
}  // namespace bo3split

namespace bo3split {

void test_oi_anim_gates_and_locks() {
    const ObjectId one[] = {1};
    // §4.14: the cast records FL_Attack for the clip's length (end = 32 - 2 = 30 frames, then idle). While it runs a
    // second Lightning is refused and FORCE_SIGHT is busy (Can_Activate 0x34); afterwards both pass.
    {
        OiWorld w;
        oi_gate_world(w, true, nullptr);
        CHECK(w.ab->anim_type_at(1, w.frame) == -1 && w.ab->can_activate(1, kForceSight, false, false, w.frame));
        CHECK(w.ab->targeted_ability(one, kForceLightning, 2, -1, w.frame) == 1);
        w.tick();
        CHECK(!w.sys->alive(2) && w.ab->anim_type_at(1, w.frame) == 0x28);
        // #1294 the clip position (0x395550): it advances with the frames; none for an object without a clip
        CHECK(w.ab->anim_clip_frame(1, w.frame) >= 0.0f && w.ab->anim_clip_frame(1, w.frame + 10) > w.ab->anim_clip_frame(1, w.frame));
        CHECK(w.ab->anim_clip_frame(2, w.frame) == -1.0f && w.ab->anim_clip_frame(99, w.frame) == -1.0f);
        CHECK(!w.ab->can_activate(1, kForceSight, false, false, w.frame));
        CHECK(w.ab->force_recharge(1, kForceLightning, 0.0f));
        w.ab->targeted_ability(one, kForceLightning, 3, -1, w.frame);
        w.tick();
        CHECK(w.sys->alive(3));  // refused: FL_Attack still runs
        int idle = 0;
        for (int i = 1; i <= 40 && idle == 0; ++i) {
            w.tick();
            if (w.ab->anim_type_at(1, w.frame) == -1) idle = i;
        }
        CHECK(idle == 28);  // played at frame F; idle from F + 30 (two ticks already passed)
        CHECK(!w.ab->can_activate(1, kForceSight, false, false, w.frame));  // the gates read the previous frame's advance
        w.tick();
        CHECK(w.ab->can_activate(1, kForceSight, false, false, w.frame));
        CHECK(w.ab->force_recharge(1, kForceLightning, 0.0f));
        CHECK(w.ab->targeted_ability(one, kForceLightning, 3, -1, w.frame) == 1);
        w.tick();
        w.tick();
        CHECK(!w.sys->alive(3));
    }
    // No clip data: no record, every gate passes (the headless runs).
    {
        OiWorld w;
        oi_gate_world(w, false, nullptr);
        CHECK(w.ab->targeted_ability(one, kForceLightning, 2, -1, w.frame) == 1);
        w.tick();
        CHECK(!w.sys->alive(2) && w.ab->anim_type_at(1, w.frame) == -1 && w.ab->can_activate(1, kForceSight, false, false, w.frame));
    }
    // §28.9: HUNT cannot be switched on while movement is locked - by this system's share or by the host's (script lock).
    {
        bool script_lock = false;
        OiWorld w;
        oi_gate_world(w, false, &script_lock);
        CHECK(w.ab->lock_movement(1, true, w.frame) && w.ab->immobilize_count(1) == 1);
        w.ab->set_unit_ability_mode(one, kHunt, true, w.frame);
        CHECK(!w.ab->is_active(1, kHunt));
        CHECK(w.ab->lock_movement(1, false, w.frame) && w.ab->immobilize_count(1) == 0);
        script_lock = true;
        w.ab->set_unit_ability_mode(one, kHunt, true, w.frame);
        CHECK(!w.ab->is_active(1, kHunt));
        script_lock = false;
        CHECK(w.ab->set_unit_ability_mode(one, kHunt, true, w.frame) == 1 && w.ab->is_active(1, kHunt));
    }
    // Save v2: the animation record round-trips (write -> read -> write, same hash, same view).
    {
        OiWorld a, b;
        oi_gate_world(a, true, nullptr);
        oi_gate_world(b, true, nullptr);
        CHECK(a.ab->targeted_ability(one, kForceLightning, 2, -1, a.frame) == 1);
        for (int i = 0; i < 5; ++i) a.tick();
        const SavedBattle saved = save_battle(*a.sys, *a.ab, a.rng);
        CHECK(load_battle(*b.sys, *b.ab, b.rng, saved));
        b.frame = a.frame;
        const SavedBattle again = save_battle(*b.sys, *b.ab, b.rng);
        CHECK(again.abilities == saved.abilities);
        CHECK(battle_digest(*a.sys, *a.ab, a.rng) == battle_digest(*b.sys, *b.ab, b.rng));
        CHECK(b.ab->anim_type_at(1, b.frame) == 0x28 && b.ab->anim_type_at(1, b.frame + 30) == -1);
    }
}
}  // namespace bo3split

namespace bo3split {

// A mine and a buzz-droid cloud whose user has left the battle are saved, loaded and served as in the battle that went on.
void test_save_load_ownerless_mine_and_cloud() {
    struct Scene {
        OiWorld w;
        uint32_t cloud = 0;
        Scene() {
            SpecialAbilityDesc m = oi_special("Mines", SpecialClass::ProximityMines, ActivationStyle::UserInput);
            m.max_range = 200.0f;
            m.spawn_type = 9;
            m.fields = ProximityMinesFields{1, 0.5f, 60.0f};
            SpecialAbilityDesc b = oi_special("Buzz", SpecialClass::BuzzDroids, ActivationStyle::UserInput);
            b.max_range = 200.0f;
            b.spawn_type = 77;
            b.fields = BuzzDroidsFields{0.0f, 50.0f, 300.0f, 3.0f, 30.0f};
            AbilityObjectDesc a;
            a.unit_abilities = {oi_gui(kProximityMines, 0.0f, 30.0f, "Mines"), oi_gui(kTargetedHack, 0.0f, 30.0f, "Buzz")};
            a.specials = {add_special(w.ad, m), add_special(w.ad, b)};
            const uint32_t user = push(w.cd, w.ad, oi_unit("Sapper", 100.0f), a);
            const uint32_t dummy = push(w.cd, w.ad, oi_unit("Dummy", 1.0f), AbilityObjectDesc{});
            const uint32_t fighter = push(w.cd, w.ad, oi_unit("Fighter", 100.0f, 5.0f, kCatFighter), AbilityObjectDesc{});
            AbilityObjectDesc cd;
            cd.special_weapon_valid_targets = kCatFighter;
            cloud = push(w.cd, w.ad, oi_unit("Cloud", 20.0f, 5.0f, kCatCorvette), cd);
            w.make();
            w.add(1, user, 0, {0, 0, 0});
            w.add(2, dummy, 1, {100, 0, 0}, {1, 0, 0}, kNoObject, kUnitSkipTargeting | kUnitInvulnerable);
            w.add(3, fighter, 1, {120, 0, 0});
        }
    };
    Scene a;
    const ObjectId one[] = {1};
    CHECK(a.w.ab->targeted_ability(one, kProximityMines, 2, -1, a.w.frame) == 1);
    a.w.tick();
    CHECK(a.w.ab->targeted_ability(one, kTargetedHack, 2, -1, a.w.frame) == 1);
    a.w.ab->tick(a.w.frame, a.w.trees, a.w.rng, serial_for);
    CHECK(a.w.ab->mine_count() == 1 && a.w.ab->spawn_requests().size() == 1);
    if (a.w.ab->spawn_requests().size() != 1) return;
    const SpawnRequest q = a.w.ab->spawn_requests()[0];
    a.w.add(50, a.cloud, 0, q.position);
    CHECK(a.w.ab->bind_spawn(q.serial, 50));
    a.w.collect();
    ++a.w.frame;
    a.w.ab->remove(1);
    CHECK(!a.w.sys->has_unit(1));
    const SavedBattle saved = save_battle(*a.w.sys, *a.w.ab, a.w.rng);

    Scene b;
    CHECK(load_battle(*b.w.sys, *b.w.ab, b.w.rng, saved));
    b.w.frame = a.w.frame;
    CHECK(ability_bytes(*b.w.ab) == saved.abilities && !b.w.sys->has_unit(1) && b.w.ab->mine_count() == 1);
    uint32_t diverged = 0;
    for (uint32_t i = 0; i < 40; ++i) {
        a.w.tick();
        b.w.tick();
        if (battle_digest(*a.w.sys, *a.w.ab, a.w.rng) != battle_digest(*b.w.sys, *b.w.ab, b.w.rng)) ++diverged;
    }
    CHECK(diverged == 0 && b.w.count(AbilityEventKind::MineTriggered) == 1 && b.w.ab->mine_count() == 0);
    CHECK(std::fabs(b.w.sys->health(3) - 60.0f) < 1e-3f && std::fabs(b.w.sys->health(50) - 16.0f) < 1e-3f);  // 40 frames of the cloud
}

void test_save_load_mines() {
    MineScene a;
    const ObjectId one[] = {1};
    CHECK(a.w.ab->targeted_ability(one, kProximityMines, 2, -1, a.w.frame) == 1);
    a.w.ab->tick(a.w.frame, a.w.trees, a.w.rng, serial_for);  // spawn requests + mines of this tick, not consumed yet
    ++a.w.frame;
    CHECK(a.w.ab->spawn_requests().size() == 3 && a.w.ab->mine_count() == 3 && !a.w.ab->events().empty());
    const SavedBattle saved = save_battle(*a.w.sys, *a.w.ab, a.w.rng);

    MineScene b;
    CHECK(load_battle(*b.w.sys, *b.w.ab, b.w.rng, saved));
    b.w.frame = a.w.frame;
    CHECK(ability_bytes(*b.w.ab) == saved.abilities);
    CHECK(b.w.ab->spawn_requests().size() == 3 && b.w.ab->mine_count() == 3);
    for (size_t i = 0; i < 3 && i < b.w.ab->spawn_requests().size(); ++i) {
        const SpawnRequest& x = a.w.ab->spawn_requests()[i];
        const SpawnRequest& y = b.w.ab->spawn_requests()[i];
        CHECK(x.serial == y.serial && x.purpose == y.purpose && x.position.x == y.position.x && x.position.y == y.position.y);
    }
    // Both drive the tank onto the first mine and run until it triggered.
    const Vec3 mine = a.w.ab->spawn_requests()[0].position;
    for (MineScene* s : {&a, &b}) {
        s->w.collect();
        s->w.move(3, Vec3{mine.x + 1.0f, mine.y, 0.0f});
    }
    uint32_t diverged = 0;
    for (uint32_t i = 0; i < 40; ++i) {
        a.w.tick();
        b.w.tick();
        if (battle_digest(*a.w.sys, *a.w.ab, a.w.rng) != battle_digest(*b.w.sys, *b.w.ab, b.w.rng)) ++diverged;
    }
    CHECK(diverged == 0);
    CHECK(a.w.count(AbilityEventKind::MineTriggered) == 1 && b.w.count(AbilityEventKind::MineTriggered) == 1);
    CHECK(a.w.ab->mine_count() == 2 && b.w.ab->mine_count() == 2);
    CHECK(a.w.log.size() == b.w.log.size());

    // Rejected data leaves the system unchanged: truncation, trailing bytes, version, descriptor counts, a bad slot record.
    MineScene c;
    const std::vector<uint8_t> before = ability_bytes(*c.w.ab);
    const auto rejected = [&c](const std::vector<uint8_t>& bytes) {
        ByteReader r(bytes);
        return !c.w.ab->read(r);
    };
    uint32_t accepted = 0;
    for (size_t len = 0; len < saved.abilities.size(); len += (len < 300 ? 1 : 37))
        if (!rejected(std::vector<uint8_t>(saved.abilities.begin(), saved.abilities.begin() + static_cast<std::ptrdiff_t>(len))))
            ++accepted;
    CHECK(accepted == 0);
    std::vector<uint8_t> bad = saved.abilities;
    bad.push_back(1);
    CHECK(rejected(bad));
    bad = saved.abilities;
    bad[0] = static_cast<uint8_t>(bad[0] + 1);  // version (one past the current)
    CHECK(rejected(bad));
    bad = saved.abilities;
    bad[4] = static_cast<uint8_t>(bad[4] + 1);  // AbilityData object count
    CHECK(rejected(bad));
    // The first object's slot record 0: version, 3 counts, spawn serial, context byte, object count, id / desc / owner /
    // container, 3 flag bytes, member count (0).
    const size_t rec0 = 4 + 12 + 4 + 1 + 4 + 16 + 3 + 4;
    bad = saved.abilities;
    bad[rec0] = 0x7F;  // record index 127: past the type's Unit_Abilities_Data
    bad[rec0 + 1] = 0;
    CHECK(rejected(bad));
    CHECK(ability_bytes(*c.w.ab) == before);
    ByteReader ok(saved.abilities);
    CHECK(c.w.ab->read(ok));
    CHECK(ability_bytes(*c.w.ab) == saved.abilities);
}
}  // namespace bo3split

namespace bo3split {

// ================================================================================================
// FoC data (ALAMO_FOC_DATA)
// ================================================================================================

void walk(const data::XmlNode& n, const std::function<void(const data::XmlNode&)>& fn) {
    for (data::XmlNode c = n.first_child(); c; c = c.next_sibling()) {
        fn(c);
        walk(c, fn);
    }
}
}  // namespace bo3split

namespace bo3split {

void test_foc_data() {
    const char* root = std::getenv("ALAMO_FOC_DATA");
    if (!root || !*root) {
        std::printf("foc data: skipped (ALAMO_FOC_DATA unset)\n");
        return;
    }
#ifdef ALAMO_ABILITIES_TESTS_HAVE_VFS
    // The shipped game keeps Data\XML inside Config.meg: every FoC XML through the VFS (FoC MEGs + loose files,
    // no EaW layer, so the counts below are FoC's own).
    vfs::VfsConfig vcfg;
    vcfg.foc_root = root;
    vcfg.eaw_root = std::string();
    std::string verr;
    const std::unique_ptr<vfs::Vfs> vfs_ptr = vfs::Vfs::create(vcfg, &verr);
    if (!vfs_ptr) {
        std::printf("FAIL foc data: VFS on %s: %s\n", root, verr.c_str());
        ++g_fail;
        return;
    }
    const std::vector<std::string> files = vfs_ptr->list("Data\\XML\\*.XML");
    auto read_file = [&vfs_ptr](const std::string& p, std::string& out) {
        std::vector<uint8_t> b;
        if (!vfs_ptr->read(p, b)) return false;
        out.assign(b.begin(), b.end());
        return true;
    };
    auto file_name = [](const std::string& p) { return p.substr(p.find_last_of('\\') + 1); };
#else
    namespace fs = std::filesystem;
    fs::path xml_dir;
    for (const char* d : {"Data", "DATA", "data"})
        for (const char* x : {"XML", "xml"})
            if (xml_dir.empty() && fs::is_directory(fs::path(root) / d / x)) xml_dir = fs::path(root) / d / x;
    if (xml_dir.empty()) {
        std::printf("FAIL foc data: no Data\\XML under %s\n", root);
        ++g_fail;
        return;
    }
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(xml_dir))
        if (e.is_regular_file()) {
            std::string ext = e.path().extension().string();
            for (char& ch : ext) ch = static_cast<char>(ch >= 'a' && ch <= 'z' ? ch - 32 : ch);
            if (ext == ".XML") files.push_back(e.path());
        }
    std::sort(files.begin(), files.end());
    auto read_file = [](const fs::path& p, std::string& out) {
        std::ifstream in(p, std::ios::binary);  // fs::path: wide-character open (long \\?\ roots work)
        if (!in) return false;
        out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        return true;
    };
    auto file_name = [](const fs::path& p) { return p.filename().string(); };
#endif
    CHECK(!files.empty());
    std::array<uint32_t, kAbilitySlots> per_type{};
    uint32_t records = 0, bad = 0, gui = 0, specials = 0, unknown_style = 0, deploy_bad = 0;
    std::map<std::string, uint32_t> classes;
    std::vector<std::string> diag;
    AbilityResolvers r;
    AbilityData ad;
    for (const auto& p : files) {
        std::string bytes;
        if (!read_file(p, bytes)) continue;
        const data::XmlDocument doc = data::XmlDocument::parse(bytes, file_name(p));
        if (!doc.ok()) continue;
        walk(doc.root(), [&](const data::XmlNode& e) {
            if (iequals(e.name(), "Unit_Ability")) {
                UnitAbilityRecord u;
                if (parse_unit_ability(e, u, r, &diag)) {
                    ++records;
                    ++per_type[u.type];
                    if (u.gui_name_crc) ++gui;
                    // REMAINING_GAPS §5.2: every DEPLOY_TROOPERS user lists B_Trooper_00..02
                    if (u.type == kDeployTroopers &&
                        !(u.owner_attachment_bones.size() == 3 && u.owner_attachment_bones[0] == "B_Trooper_00" &&
                          u.owner_attachment_bones[2] == "B_Trooper_02"))
                        ++deploy_bad;
                } else {
                    ++bad;
                }
            } else if (iequals(e.name(), "Abilities")) {
                for (data::XmlNode c = e.first_child(); c; c = c.next_sibling()) {
                    const SpecialAbilityDesc s = parse_special_ability(c, r, nullptr);
                    ++specials;
                    ++classes[s.class_tag];
                    if (s.style == ActivationStyle::None && !c.child_text("Activation_Style").empty()) ++unknown_style;
                }
            }
        });
    }
    uint32_t mod_diag = 0;
    for (const std::string& d : diag)
        if (d.find("Mod_") != std::string::npos) ++mod_diag;
    std::printf("foc data: %zu xml files, %u Unit_Ability (%u unknown Type), %u with GUI_Activated_Ability_Name, %u special "
                "abilities in %zu classes, %u with an unknown Activation_Style, %u Mod_* diagnostics\n",
                files.size(), records, bad, gui, specials, classes.size(), unknown_style, mod_diag);
    std::printf("foc data: per type DEFEND %u P2W %u SPREAD_OUT %u HUNT %u TRACTOR %u ION %u STEALTH %u LUCKY %u MISSILE_SHIELD %u\n",
                per_type[kDefend], per_type[kPowerToWeapons], per_type[kSpreadOut], per_type[kHunt], per_type[kTractorBeam],
                per_type[kIonCannonShot], per_type[kStealth], per_type[kLuckyShot], per_type[kMissileShield]);
    CHECK(bad == 0);
    CHECK(mod_diag == 0);
    CHECK(records == 329);
    // Vanilla FoC counts of legacy docs/re/ABILITIES_HARDPOINTS.md 2.1, except DEFEND / TRACTOR_BEAM: the doc says 9 / 10,
    // the vanilla XML has 8 / 8 <Unit_Ability> elements (outside comments) of these types.
    CHECK(per_type[kDefend] == 8 && per_type[kPowerToWeapons] == 21 && per_type[kSpreadOut] == 29);
    CHECK(per_type[kHunt] == 25 && per_type[kTractorBeam] == 8 && per_type[kIonCannonShot] == 10);
    CHECK(per_type[kStealth] == 14 && per_type[kLuckyShot] == 7 && per_type[kMissileShield] == 5);
    CHECK(classes["Tractor_Beam_Attack_Ability"] > 0 && classes["Stealth_Ability"] > 0 && classes["Laser_Defense_Ability"] > 0);
    CHECK(unknown_style == 0);  // every written Activation_Style parses (incl. COMBAT_AUTOMATIC)
    std::printf("foc data: DEPLOY_TROOPERS %u, JET_PACK %u, EJECT_VEHICLE_THIEF %u\n", per_type[kDeployTroopers],
                per_type[kJetPack], per_type[kEjectVehicleThief]);
    CHECK(per_type[kDeployTroopers] > 0 && deploy_bad == 0);
}
}  // namespace bo3split

namespace bo3split {

void test_hero_clash_accepts() {
    // s78n t06 (HERO_CLASH §5.2): the accepts that read +0x3b4 apply the pairing rule - a unit in a hero clash can only be
    // acted on by, and only act on, its clash partner. Hack (0x6fd610) and TractorBeam (0x710540).
    constexpr uint64_t kCatInf = 16;  // Infantry (as test_bribe_hack_accept)
    auto hack = [](uint32_t user_flags, uint32_t target_flags, bool paired) {
        OiWorld w;
        SpecialAbilityDesc hk = oi_special("Hack", SpecialClass::Hack, ActivationStyle::UserInput);
        hk.applicable_categories = kCatInf;
        hk.max_range = 1000.0f;
        const uint32_t hs = add_special(w.ad, hk);
        AbilityObjectDesc a;
        a.unit_abilities = {oi_gui(kTargetedHack, 0.0f, 10.0f, "Hack")};
        a.specials = {hs};
        const uint32_t ad = push(w.cd, w.ad, oi_unit("R2", 100.0f), a);
        const uint32_t td = push(w.cd, w.ad, oi_unit("Turret", 100.0f, 5.0f, kCatInf), AbilityObjectDesc{});
        w.make(GameMode::Land);
        w.add(1, ad, 0, {0, 0, 0});
        w.add(2, td, 1, {300, 0, 0});
        if (user_flags) w.sys->set_flag(1, user_flags, true);
        if (target_flags) w.sys->set_flag(2, target_flags, true);
        if (paired) w.sys->set_hero_clashes({{1, 2}});
        const ObjectId one[] = {1};
        return w.ab->targeted_ability(one, kTargetedHack, 2, -1, w.frame);
    };
    CHECK(hack(0, 0, false) == 1);
    CHECK(hack(0, kUnitHeroClash, false) == 0);  // the target is in a clash
    CHECK(hack(kUnitHeroClash, 0, false) == 0);  // the user is in a clash
    CHECK(hack(kUnitHeroClash, kUnitHeroClash, false) == 0);  // both flagged, not the same clash
    CHECK(hack(kUnitHeroClash, kUnitHeroClash, true) == 1);   // clash partners
    {  // Tractor beam on a target in a clash: refused
        SpecialWorld w;
        w.add(1, w.sd, 0, {0, 0, 0});
        w.add(2, w.corvette, 1, {500, 0, 0});
        w.sys->set_flag(2, kUnitHeroClash, true);
        const ObjectId sd[] = {1};
        CHECK(w.ab->targeted_ability(sd, kTractorBeam, 2, -1, w.frame) == 0);
        w.sys->set_flag(2, kUnitHeroClash, false);
        CHECK(w.ab->targeted_ability(sd, kTractorBeam, 2, -1, w.frame) == 1);
    }
}
}  // namespace bo3split
