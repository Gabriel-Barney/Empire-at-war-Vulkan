// alamo_sim_map1_tests (roadmap group map1): the battle's map load and start placement.
//   default (fast, synthetic data, battle_test_fixture.hpp):
//     * t03 a company placed on a land map is expanded into its members at the placement (Q6_T30 1, 0x2ab060), the
//       members carry the placement's hint and HINT;
//     * t04 a record's 0x4B7 extra behaviour (HINT) is attached and its 0x46E marker name kept;
//     * t05 a hangar placement with mini 0x29 = 0 has spawning off on a campaign / map battle too, one without the
//       mini keeps it on (BKG3 Q3.2);
//     * t06 a structure is placed on its remembered marker (pass 1) and the placement writes the galactic memory
//       (REMAINING_GAPS 3.2 step 4);
//     * t07 space start: the DUMMY_STAR_BASE of the battle's starbase level for the defender, the start units'
//       Space_Escort_Unit_Types, the defender's camera focus on the station marker (REMAINING_GAPS 3.2 steps 1 / 6).
//     * #44 t02 (R3G_ANIM_TIMED_RE §3; 0x594dc0 / 0x593960 read 2026-11-23): a land SPAWN_SQUADRON structure with
//       Spawned_Squadron_Location_Bones sends its unit along the spawn bone's x axis, not along the structure's facing;
//       a Spawn_Garrison_On_Load one creates its garrison at the fly-out point, facing along the bone, with no order.
//     * #57 t05: a map object that is a special weapon (LOBBING_SUPERWEAPON) keeps its SpecialWeaponSystem registration
//       after the battle setup.
//     * #334 t03 (0x42df80 [H]): a campaign pad whose map data (0x476/1 mini 2) names a pre-placed under-construction type
//       builds its finished type for the pad's owner at setup, the pad's child; a pad without one stays empty.
//     * #335: a placement's x / y rotation (mini 0x12 over 05) and mini 0x2B ALT are kept as its MapPlacementPose; a mover
//       keeps the ALT but no tilt.
//   --every-map (slow, ALAMO_FOC_DATA / ALAMO_EAW_DATA; skipped when unset): every retail .ted map (land and space) goes
//     through the TacticalBattle map load (start_map_battle, first battle tick): no crash, no unknown type, every company
//     placement expanded; per-map counts of companies, hangar-off placements, extra behaviours and marker names (t08).
#include "battle_test_fixture.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>
#include <functional>
#include <thread>

#include "alamo/tactical/hangar/hangar_system.hpp"
#include "alamo/vfs/vfs.hpp"
#include "tactical_battle_test_access.hpp"
#include "alamo/test/runner.hpp"

namespace {

using namespace battle_fixture;

std::string map1_types(std::string t) {
    const std::string add =
        " <SpecialStructure Name=\"M1_Station\"><Base_Position>Orbital</Base_Position><Tactical_Health>500</Tactical_Health>"
        "<Layer_Z_Adjust>-150</Layer_Z_Adjust><CategoryMask>Structure</CategoryMask>"
        "<Behavior>DUMMY_ORBITAL_STRUCTURE, SELECTABLE</Behavior></SpecialStructure>\n"
        " <SpecialStructure Name=\"M1_Yard\"><Variant_Of_Existing_Type>M1_Station</Variant_Of_Existing_Type></SpecialStructure>\n"
        " <Marker Name=\"M1_Yard_Position\"><Behavior>MARKER</Behavior>"
        "<Marker_For_Specific_Object_Type>M1_Yard</Marker_For_Specific_Object_Type></Marker>\n"
        " <Marker Name=\"Team_00_Spawn_Point_Marker\"><Behavior>MARKER</Behavior></Marker>\n"
        " <Marker Name=\"Team_01_Spawn_Point_Marker\"><Behavior>MARKER</Behavior></Marker>\n"
        " <SpecialStructure Name=\"M1_Shield\"><Base_Position>In_Base</Base_Position><Tactical_Health>500</Tactical_Health>"
        "<CategoryMask>Structure</CategoryMask><Behavior>SELECTABLE</Behavior></SpecialStructure>\n"
        " <StarBase Name=\"M1_Star_Base_E\"><Variant_Of_Existing_Type>S10_Star_Base_1</Variant_Of_Existing_Type>"
        "<Affiliation>Empire</Affiliation><Behavior>DUMMY_STAR_BASE, SELECTABLE</Behavior></StarBase>\n"
        " <SpecialStructure Name=\"M1_Hangar\"><Tactical_Health>500</Tactical_Health><CategoryMask>Structure</CategoryMask>"
        "<Behavior>SELECTABLE, SPAWN_SQUADRON</Behavior><Starting_Spawned_Units_Tech_0>S10_Trooper, 1</Starting_Spawned_Units_Tech_0>"
        "</SpecialStructure>\n"
        " <SpecialStructure Name=\"M1_Bone_Hangar\"><Tactical_Health>500</Tactical_Health><CategoryMask>Structure</CategoryMask>"
        "<Land_Model_Name>M1_SpawnBone.alo</Land_Model_Name><Behavior>SELECTABLE, SPAWN_SQUADRON</Behavior>"
        "<Starting_Spawned_Units_Tech_0>S10_Trooper, 1</Starting_Spawned_Units_Tech_0>"
        "<Spawned_Squadron_Location_Bones>SPAWN_00</Spawned_Squadron_Location_Bones>"
        "<Spawned_Squadron_Location_Flyout_Distances>100.0</Spawned_Squadron_Location_Flyout_Distances></SpecialStructure>\n"
        " <SpecialStructure Name=\"M1_Bone_Garrison\"><Variant_Of_Existing_Type>M1_Bone_Hangar</Variant_Of_Existing_Type>"
        "<Spawn_Garrison_On_Load>True</Spawn_Garrison_On_Load></SpecialStructure>\n"
        " <SpecialStructure Name=\"M1_Lobber\"><Tactical_Health>500</Tactical_Health><CategoryMask>Structure</CategoryMask>"
        "<Behavior>SELECTABLE</Behavior><LandBehavior>LOBBING_SUPERWEAPON</LandBehavior></SpecialStructure>\n"
        " <SpecialStructure Name=\"M1_Pad\"><Behavior>TACTICAL_BUILD_OBJECTS</Behavior></SpecialStructure>\n"
        " <SpecialStructure Name=\"M1_UC_Turret\"><Behavior>TACTICAL_UNDER_CONSTRUCTION</Behavior><Tactical_Health>100</Tactical_Health>"
        "<Tactical_Buildable_Constructed>M1_Turret</Tactical_Buildable_Constructed></SpecialStructure>\n"
        " <SpecialStructure Name=\"M1_Turret\"><Tactical_Health>500</Tactical_Health><CategoryMask>Structure</CategoryMask>"
        "<Behavior>SELECTABLE</Behavior></SpecialStructure>\n"
        " <GroundCompany Name=\"M1_Door_Squad\"><Variant_Of_Existing_Type>S10_Squad</Variant_Of_Existing_Type>"
        "<Exit_Door_Distance>400.0</Exit_Door_Distance><Exit_Door_Angle_Degrees>90.0</Exit_Door_Angle_Degrees></GroundCompany>\n"
        " <SpecialStructure Name=\"M1_Side_D\"><Tactical_Health>500</Tactical_Health><Always_Side_With_Defender>true</Always_Side_With_Defender>"
        "</SpecialStructure>\n"
        " <SpecialStructure Name=\"M1_Side_A\"><Tactical_Health>500</Tactical_Health><Always_Side_With_Invader>Yes</Always_Side_With_Invader>"
        "</SpecialStructure>\n"
        " <SpecialStructure Name=\"M1_Side_Both\"><Tactical_Health>500</Tactical_Health><Always_Side_With_Defender>true</Always_Side_With_Defender>"
        "<Always_Side_With_Invader>true</Always_Side_With_Invader></SpecialStructure>\n"
        " <GroundInfantry Name=\"M1_Stay_Trooper\"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type>"
        "<MoveAttackWhileStopped>Yes</MoveAttackWhileStopped></GroundInfantry>\n"
        " <SpaceUnit Name=\"M1_Escorted\"><Variant_Of_Existing_Type>S10_Frigate</Variant_Of_Existing_Type>"
        "<Space_Escort_Unit_Types>S10_Corvette, S10_Corvette</Space_Escort_Unit_Types></SpaceUnit>\n";
    t.insert(t.rfind("</S10>"), add);
    return t;
}

terrain::ObjectPlacement place(const char* type, float x, float y, uint32_t owner, uint32_t object_id = 0) {
    terrain::ObjectPlacement p;
    p.type_crc = name_crc(type);
    p.owner = owner;
    p.object_id = object_id;
    p.position[0] = x;
    p.position[1] = y;
    return p;
}

std::vector<objects::ObjectHandle> galactic_of(const galactic::GalacticSim& gs, uint32_t type) {
    std::vector<objects::ObjectHandle> out;
    for (const objects::ObjectHandle h : gs.store().all_objects())
        if (gs.store().alive(h) && static_cast<uint32_t>(gs.store().type(h)) == type) out.push_back(h);
    return out;
}

uint32_t count_of(const objects::ObjectStore& st, uint32_t type, int32_t owner) {
    uint32_t n = 0;
    for (const objects::ObjectHandle h : st.all_objects())
        if (st.alive(h) && static_cast<uint32_t>(st.type(h)) == type && st.owner(h) == owner) ++n;
    return n;
}

// One map battle on `map` (start_map_battle), ticked until the battle's first frame; `check` sees the running battle.
template <class Check>
void run_map_battle(const Data& d, bool land, const terrain::MapData& map, galactic::GalacticSetup setup,
                    const std::function<void(galactic::GalacticSim&, galactic::BattleRequest&)>& prepare, const Check& check,
                    BattleConfig battle = {}) {
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, setup);
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.battle = std::move(battle);
    opt.battle.max_frames = 0;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [map](const std::string& name, terrain::MapData& m) {
                                if (name != "M1_Map") return false;
                                m = map;
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    galactic::BattleRequest r;
    r.info.kind = land ? galactic::ConflictKind::Land : galactic::ConflictKind::Space;
    r.info.planet = 1;
    r.info.defender = 0;
    r.info.attacker = 1;
    r.info.map = r.map = "M1_Map";
    prepare(*gs, r);
    CHECK(battles.start_map_battle(std::move(r)));
    for (uint64_t t = 0; t < 40; ++t) {
        host.tick_once();
        if (battles.battle() && host.tactical() && battles.battle()->frame() >= 1) {
            check(*gs, *battles.battle(), *host.tactical());
            return;
        }
    }
    CHECK(false);  // the battle never ran
}

void test_land(const Data& d) {
    const uint32_t trooper = type_of(d, "S10_Trooper"), shield = type_of(d, "M1_Shield");
    static const objects::BehaviorTypeId kHint = objects::behavior_type_id("HINT");
    terrain::MapData m = land_map();
    m.objects.push_back(place("Defending Forces Position", 600.0f, 600.0f, 0, 13));  // #70 t07: never matched by pass 1
    m.objects.push_back(place("Attacker Entry Position", 200.0f, 200.0f, 1));
    // #70 t07: an out-base marker with the in-base marker's id, first in map order: pass 1 still takes the in-base one
    m.objects.push_back(place("Out Base Special Structure Position", 1500.0f, 400.0f, 0, 12));
    m.objects.push_back(place("In Base Special Structure Position", 500.0f, 400.0f, 0, 11));
    m.objects.push_back(place("In Base Special Structure Position", 900.0f, 400.0f, 0, 12));
    terrain::ObjectPlacement squad = place("S10_Squad", 400.0f, 800.0f, 0);  // t03: a company with a hint
    squad.hint = "squadhint";
    terrain::ObjectPlacement::ExtraBehavior e;
    e.name_crc = name_crc("HINT");
    squad.extra_behaviors.push_back(e);  // the company object has HINT (its hint pack), as an editor-written hint implies
    m.objects.push_back(squad);
    terrain::ObjectPlacement one = place("S10_Trooper", 450.0f, 850.0f, 0);  // t04 / t05: extra HINT, marker name, byte 0
    one.extra_behaviors.push_back(e);
    one.has_marker_name = true;
    one.marker_name = "inf4";  // #70 t08: no MARKER, so no marker data pack: the name is not kept
    one.placement_raw.push_back(terrain::RawMini{0x29, {0}});
    m.objects.push_back(one);
    terrain::ObjectPlacement two = place("S10_Trooper", 470.0f, 870.0f, 0);  // #70 t08: HINT and MARKER from 0x4B7: kept
    two.extra_behaviors.push_back(e);
    terrain::ObjectPlacement::ExtraBehavior mk;
    mk.name_crc = name_crc("MARKER");
    two.extra_behaviors.push_back(mk);
    two.has_marker_name = true;
    two.marker_name = "inf5";
    m.objects.push_back(two);
    terrain::ObjectPlacement hangar = place("M1_Hangar", 1100.0f, 1100.0f, 0);  // t05: a hangar placement with byte 0
    hangar.placement_raw.push_back(terrain::RawMini{0x29, {0}});
    m.objects.push_back(hangar);
    m.objects.push_back(place("M1_Hangar", 1300.0f, 1100.0f, 0));  // t05: the same without the byte (creation value: on)
    galactic::GalacticSetup setup = make_setup(d, true);
    setup.forces.push_back({0, 1, shield});
    for (const int32_t remembered : {-1, 12, 13}) {
        objects::ObjectId shield_gid = objects::kNoObjectId;
        run_map_battle(
            d, true, m, setup,
            [&](galactic::GalacticSim& gs, galactic::BattleRequest& r) {
                const auto sh = galactic_of(gs, shield);
                CHECK(sh.size() == 1);
                if (sh.empty()) return;
                r.structures = sh;
                shield_gid = gs.store().id(sh[0]);
                if (remembered >= 0) gs.set_structure_slot(shield_gid, 1, remembered);
            },
            [&](galactic::GalacticSim& gs, TacticalBattle& b, TacticalMode& tm) {
                const objects::ObjectStore& st = tm.primary();
                const MapLoadStats& s = b.map_load_stats();
                std::printf("  land (remembered %d): placements %u, companies %u (%u members), extra behaviours %u, marker names %u "
                            "(%u skipped), hangar off %u, unknown %u, remembered markers %u\n",
                            remembered, s.placements, s.companies, s.company_members, s.extra_behaviors, s.marker_names,
                            s.marker_names_skipped, s.hangar_off, s.unknown_types, s.remembered_markers);
                CHECK(s.companies == 1 && s.company_members == 4 && s.extra_behaviors == 3 && s.marker_names == 1 &&
                      s.marker_names_skipped == 1 && s.hangar_off == 1 && s.unknown_types == 0);
                // t03: four troopers stand at the squad's placement with its hint and HINT; t04: the single one has HINT and the name
                uint32_t members = 0, hinted = 0, named = 0, unnamed = 0;
                for (const objects::ObjectHandle h : st.all_objects()) {
                    if (!st.alive(h) || static_cast<uint32_t>(st.type(h)) != trooper || st.owner(h) != 0) continue;
                    const Vec3 p = st.position(h);
                    const objects::ObjectId id = st.id(h);
                    if (std::fabs(p.x - 400.0f) < 10.0f && std::fabs(p.y - 800.0f) < 10.0f) {  // created at the placement; the first frame separates them
                        ++members;
                        hinted += b.map_hint(id) == "squadhint" && st.has_behavior(h, kHint) ? 1u : 0u;
                    }
                    if (p.x == 450.0f && p.y == 850.0f) unnamed += b.map_marker_name(id).empty() && st.has_behavior(h, kHint) ? 1u : 0u;
                    if (p.x == 470.0f && p.y == 870.0f) named += b.map_marker_name(id) == "inf5" && st.has_behavior(h, kHint) ? 1u : 0u;
                    if (std::getenv("MAP1_DEBUG"))
                        std::printf("    trooper %d at (%.2f, %.2f) hint '%s' HINT %d name '%s'\n", id, static_cast<double>(p.x),
                                    static_cast<double>(p.y), std::string(b.map_hint(id)).c_str(), st.has_behavior(h, kHint) ? 1 : 0,
                                    std::string(b.map_marker_name(id)).c_str());
                }
                CHECK(members == 4 && hinted == 4 && named == 1 && unnamed == 1);
                // q6 t31 (Q6_T30 §1-§2 [H]): the company object itself is not findable: it is removed after expansion
                const uint32_t squad_type = type_of(d, "S10_Squad");
                uint32_t squads = 0;
                for (const objects::ObjectHandle h : st.all_objects())
                    squads += st.exists(h) && static_cast<uint32_t>(st.type(h)) == squad_type ? 1u : 0u;
                CHECK(squads == 0);
                // t05: the byte-0 hangar spawns nothing (+0x3CB off); the one without the byte spawns
                const uint32_t hangar_type = type_of(d, "M1_Hangar");
                uint32_t hangars_off = 0, hangars_on = 0;
                for (const objects::ObjectHandle h : st.all_objects()) {
                    if (!st.alive(h) || static_cast<uint32_t>(st.type(h)) != hangar_type) continue;
                    const bool on = b.hangars() && b.hangars()->spawn_enabled(st.id(h));
                    const float x = st.position(h).x;
                    hangars_off += x == 1100.0f && !on ? 1u : 0u;
                    hangars_on += x == 1300.0f && on ? 1u : 0u;
                }
                CHECK(hangars_off == 1 && hangars_on == 1);
                // t06: the structure on the remembered marker (pass 1), else the first free in-base marker; the memory follows.
                // #70 t07 (0x2a1eb0 [H]): pass 1 searches the in-base and out-base markers only, so a memory of the Defending
                // Forces marker (13) is not matched and the structure takes the first free in-base marker.
                Vec3 at{};
                CHECK(count_of(st, shield, 0) == 1);
                for (const objects::ObjectHandle h : st.all_objects())
                    if (st.alive(h) && static_cast<uint32_t>(st.type(h)) == shield) at = st.position(h);
                const galactic::GalacticSim::StructureSlot* mem = gs.structure_slot(shield_gid);
                CHECK(mem != nullptr);
                const bool matched = remembered == 12;  // 13 is a Defending Forces marker: not matched
                if (!matched) {
                    CHECK(at.x == 500.0f && at.y == 400.0f && s.remembered_markers == 0 && mem && mem->marker == 11 && mem->slot == 0);
                } else {
                    CHECK(at.x == 900.0f && at.y == 400.0f && s.remembered_markers == 1 && mem && mem->marker == 12 && mem->slot == 1);
                }
            });
    }
}

// #334 t03 (0x42df80 [H]): pad A's map data names M1_UC_Turret, pad B's nothing. At setup pad A holds an M1_Turret of the
// pad's owner (player 0) at its build point; pad B is empty.
void test_land_preplaced_pad(const Data& d) {
    const uint32_t turret = type_of(d, "M1_Turret");
    terrain::MapData m = land_map();
    m.objects.push_back(place("Defending Forces Position", 600.0f, 600.0f, 0));
    m.objects.push_back(place("Attacker Entry Position", 200.0f, 200.0f, 1));
    terrain::ObjectPlacement a = place("M1_Pad", 1000.0f, 600.0f, 0);
    a.pad_raw = {terrain::mk_u32(0x00, 0), terrain::mk_u32(0x02, name_crc("M1_UC_Turret"))};
    m.objects.push_back(a);
    m.objects.push_back(place("M1_Pad", 1300.0f, 600.0f, 0));
    run_map_battle(
        d, true, m, make_setup(d, true), [](galactic::GalacticSim&, galactic::BattleRequest&) {},
        [&](galactic::GalacticSim&, TacticalBattle& b, TacticalMode& tm) {
            const objects::ObjectStore& st = tm.primary();
            uint32_t turrets = 0, on_a = 0, child_a = 0, empty_b = 0;
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h)) continue;
                const Vec3 p = st.position(h);
                if (static_cast<uint32_t>(st.type(h)) == turret) {
                    ++turrets;
                    on_a += st.owner(h) == 0 && std::fabs(p.x - 1000.0f) < 50.0f && std::fabs(p.y - 600.0f) < 50.0f ? 1u : 0u;
                }
                if (st.type(h) != d.types.resolve_name("M1_Pad")) continue;
                const objects::ObjectId c = b.pad_contents(st.id(h));
                if (p.x == 1000.0f) child_a += c != objects::kNoObjectId && static_cast<uint32_t>(st.type(st.find(c))) == turret ? 1u : 0u;
                if (p.x == 1300.0f) empty_b += c == objects::kNoObjectId ? 1u : 0u;
            }
            std::printf("  pre-placed pad: %u turret(s), %u on pad A for its owner, pad A's child %u, pad B empty %u, pre-placed %u\n",
                        turrets, on_a, child_a, empty_b, b.stats().pad_preplaced);
            CHECK(turrets == 1 && on_a == 1 && child_a == 1 && empty_b == 1 && b.stats().pad_preplaced == 1);
        });
}

// #335 (MapPlacementPose): a structure placement keeps its x / y rotation as the tilt and its mini 0x2B ALT with the spawn
// health; mini 0x12 replaces the rotation when stored (0x39ce40 writes +0x90 from it); a mover keeps the ALT but no tilt
// (the locomotor body takes yaw alone); a placement with neither has no pose. Saved with the battle (state 31).
void test_land_placement_pose(const Data& d) {
    const uint32_t turret = type_of(d, "M1_Turret"), trooper = type_of(d, "S10_Trooper");
    terrain::MapData m = land_map();
    m.objects.push_back(place("Defending Forces Position", 600.0f, 600.0f, 0));
    m.objects.push_back(place("Attacker Entry Position", 200.0f, 200.0f, 1));
    const float rot[3] = {10.0f, -20.0f, 45.0f}, copy[3] = {3.0f, 4.0f, 45.0f};
    terrain::ObjectPlacement a = place("M1_Turret", 1000.0f, 600.0f, 0);  // tilt + ALT 2
    std::copy(rot, rot + 3, a.rotation_deg);
    a.placement_raw = {terrain::mk_f32x3(0x05, rot), terrain::mk_u32(0x2B, 2)};
    m.objects.push_back(a);
    terrain::ObjectPlacement b2 = place("M1_Turret", 1200.0f, 600.0f, 0);  // mini 0x12 wins, no 0x2B
    std::copy(rot, rot + 3, b2.rotation_deg);
    std::copy(copy, copy + 3, b2.rotation_copy);
    b2.placement_raw = {terrain::mk_f32x3(0x05, rot), terrain::mk_f32x3(0x12, copy)};
    m.objects.push_back(b2);
    m.objects.push_back(place("M1_Turret", 1400.0f, 600.0f, 0));  // neither: no pose
    terrain::ObjectPlacement u = place("S10_Trooper", 1000.0f, 1000.0f, 0);  // a mover: ALT 1, no tilt
    std::copy(rot, rot + 3, u.rotation_deg);
    u.placement_raw = {terrain::mk_f32x3(0x05, rot), terrain::mk_u32(0x2B, 1)};
    m.objects.push_back(u);
    run_map_battle(
        d, true, m, make_setup(d, true), [](galactic::GalacticSim&, galactic::BattleRequest&) {},
        [&](galactic::GalacticSim&, TacticalBattle& b, TacticalMode& tm) {
            const objects::ObjectStore& st = tm.primary();
            constexpr float k = 0.017453292f;
            auto near = [](float x, float y) { return std::fabs(x - y) < 1e-5f; };
            uint32_t ok_a = 0, ok_b = 0, none_c = 0, ok_u = 0;
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h)) continue;
                const Vec3 p = st.position(h);
                MapPlacementPose pose;
                const bool has = b.map_placement_pose(st.id(h), pose);
                if (static_cast<uint32_t>(st.type(h)) == turret) {
                    if (p.x == 1000.0f)
                        ok_a += has && near(pose.tilt_x, 10.0f * k) && near(pose.tilt_y, -20.0f * k) && pose.alt == 2 &&
                                pose.spawn_health == st.health(h) ? 1u : 0u;
                    if (p.x == 1200.0f) ok_b += has && near(pose.tilt_x, 3.0f * k) && near(pose.tilt_y, 4.0f * k) && pose.alt == -1 ? 1u : 0u;
                    if (p.x == 1400.0f) none_c += has ? 0u : 1u;
                }
                if (static_cast<uint32_t>(st.type(h)) == trooper && std::fabs(p.x - 1000.0f) < 50.0f && std::fabs(p.y - 1000.0f) < 50.0f)
                    ok_u += has && pose.tilt_x == 0.0f && pose.tilt_y == 0.0f && pose.alt == 1 ? 1u : 0u;
            }
            std::printf("  placement pose: tilt + ALT %u, mini 0x12 %u, none %u, mover %u\n", ok_a, ok_b, none_c, ok_u);
            CHECK(ok_a == 1 && ok_b == 1 && none_c == 1 && ok_u == 1);
        });
}

// #709 (0x2a00b0 [H]): a land campaign defender's start company stands at the Defending Forces marker and its members
// search from the carrier's door: the marker (yaw 270, facing -Y) + Exit_Door_Distance 400 along the facing turned by
// Exit_Door_Angle_Degrees 90, i.e. (900, 600). The plain S10_Squad (no door) stands at the marker itself.
void test_land_exit_door(const Data& d, bool door) {
    const uint32_t trooper = type_of(d, "S10_Trooper");
    terrain::MapData m = land_map();
    m.objects.push_back(place("Defending Forces Position", 500.0f, 600.0f, 0));
    m.objects.back().rotation_deg[2] = 270.0f;
    m.objects.push_back(place("Attacker Entry Position", 200.0f, 200.0f, 1));
    galactic::GalacticSetup setup = make_setup(d, true);
    const uint32_t company = type_of(d, door ? "M1_Door_Squad" : "S10_Squad");
    setup.forces.front().type = company;
    const float ex = door ? 900.0f : 500.0f, ey = 600.0f;
    run_map_battle(
        d, true, m, setup,
        [&](galactic::GalacticSim& gs, galactic::BattleRequest& r) {  // the defender's start list: its company at the planet
            galactic::BattleForces f;
            f.player = 0;
            for (const objects::ObjectHandle h : galactic_of(gs, company))
                if (gs.store().owner(h) == 0) f.start.push_back(h);
            CHECK(f.start.size() == 1);
            r.forces.push_back(f);
            galactic::BattleForces a;
            a.player = 1;
            r.forces.push_back(a);
        },
        [&](galactic::GalacticSim&, TacticalBattle&, TacticalMode& tm) {
            const objects::ObjectStore& st = tm.primary();
            uint32_t n = 0, near = 0;
            float far = 0.0f;
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h) || static_cast<uint32_t>(st.type(h)) != trooper || st.owner(h) != 0) continue;
                const Vec3 p = st.position(h);
                const float dd = std::sqrt((p.x - ex) * (p.x - ex) + (p.y - ey) * (p.y - ey));
                ++n;
                near += dd < 150.0f ? 1u : 0u;
                far = std::max(far, dd);
            }
            std::printf("  exit door (%s): %u defender troopers, %u within 150 of (%.0f, %.0f), farthest %.0f\n",
                        door ? "M1_Door_Squad" : "S10_Squad", n, near, static_cast<double>(ex), static_cast<double>(ey), static_cast<double>(far));
            CHECK(n == 4 && near == n);  // ledger: verifies GameObjectType.Exit_Door_Distance
        });  // ledger: verifies GameObjectType.Exit_Door_Angle_Degrees
}

// #699 (0x4261f0 -> 0x397160 / 0x39bcb0 [H]): the coordinator-system stop leaves every coordinator; a unit whose type has
// MoveAttackWhileStopped is adopted again at once (held by a coordinator, one draw), a plain one is not.
// ledger: verifies GameObjectType.MoveAttackWhileStopped
void test_land_move_attack_while_stopped(const Data& d) {
    const uint32_t stay = type_of(d, "M1_Stay_Trooper"), plain = type_of(d, "S10_Trooper");
    terrain::MapData m = land_map();
    m.objects.push_back(place("Defending Forces Position", 600.0f, 600.0f, 0));
    m.objects.push_back(place("Attacker Entry Position", 200.0f, 200.0f, 1));
    m.objects.push_back(place("M1_Stay_Trooper", 1000.0f, 1000.0f, 0));
    m.objects.push_back(place("S10_Trooper", 1100.0f, 1000.0f, 0));
    run_map_battle(
        d, true, m, make_setup(d, true), [](galactic::GalacticSim&, galactic::BattleRequest&) {},
        [&](galactic::GalacticSim&, TacticalBattle& b, TacticalMode& tm) {
            using TA = TacticalBattleTestAccess;
            using Hold = tactical::movement::MovementSystem::CoordinatorHold;
            const objects::ObjectStore& st = tm.primary();
            objects::ObjectId a = objects::kNoObjectId, p = objects::kNoObjectId;
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h) || std::fabs(st.position(h).y - 1000.0f) > 20.0f) continue;
                if (static_cast<uint32_t>(st.type(h)) == stay) a = st.id(h);
                if (static_cast<uint32_t>(st.type(h)) == plain) p = st.id(h);
            }
            CHECK(a != objects::kNoObjectId && p != objects::kNoObjectId);
            CHECK(TA::stop_leave(b, tm, a) && TA::stop_leave(b, tm, p));
            const Hold ha = b.movement().coordinator_hold(a), hp = b.movement().coordinator_hold(p);
            std::printf("  move-attack while stopped: flagged hold %d, plain hold %d\n", static_cast<int>(ha), static_cast<int>(hp));
            CHECK(ha == Hold::NoFormation && hp == Hold::None);
        });
}

// #70 t07 (0x2a1eb0 [H]): pass 1 reads no used flag, so two structures that remember the same in-base marker both stand
// on it (the second does not fall over to the next free marker).
void test_land_shared_memory(const Data& d) {
    const uint32_t shield = type_of(d, "M1_Shield");
    terrain::MapData m = land_map();
    m.objects.push_back(place("Defending Forces Position", 600.0f, 600.0f, 0));
    m.objects.push_back(place("Attacker Entry Position", 200.0f, 200.0f, 1));
    m.objects.push_back(place("In Base Special Structure Position", 500.0f, 400.0f, 0, 11));
    m.objects.push_back(place("In Base Special Structure Position", 900.0f, 400.0f, 0, 12));
    galactic::GalacticSetup setup = make_setup(d, true);
    setup.forces.push_back({0, 1, shield});
    setup.forces.push_back({0, 1, shield});
    run_map_battle(
        d, true, m, setup,
        [&](galactic::GalacticSim& gs, galactic::BattleRequest& r) {
            const auto sh = galactic_of(gs, shield);
            CHECK(sh.size() == 2);
            r.structures = sh;
            for (const objects::ObjectHandle h : sh) gs.set_structure_slot(gs.store().id(h), 1, 12);
        },
        [&](galactic::GalacticSim&, TacticalBattle& b, TacticalMode& tm) {
            const objects::ObjectStore& st = tm.primary();
            uint32_t on_12 = 0, n = 0;
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h) || static_cast<uint32_t>(st.type(h)) != shield) continue;
                ++n;
                on_12 += st.position(h).x == 900.0f && st.position(h).y == 400.0f ? 1u : 0u;
            }
            std::printf("  shared memory: %u shields, %u on the remembered marker, remembered markers %u\n", n, on_12,
                        b.map_load_stats().remembered_markers);
            CHECK(n == 2 && on_12 == 2 && b.map_load_stats().remembered_markers == 2);
        });
}

// #70 follow-up (0x2a1eb0 LAB_1402a3d19 [H]): a structure whose memory matches no in-base / out-base marker still takes its
// group marker in pass 1, ahead of the structures without a memory. Shield A (first, no memory) and shield B (second,
// remembers the Defending Forces marker 13): B takes the first free in-base marker (11) in pass 1, A the next one (12).
void test_land_unmatched_memory(const Data& d) {
    const uint32_t shield = type_of(d, "M1_Shield");
    terrain::MapData m = land_map();
    m.objects.push_back(place("Defending Forces Position", 600.0f, 600.0f, 0, 13));
    m.objects.push_back(place("Attacker Entry Position", 200.0f, 200.0f, 1));
    m.objects.push_back(place("In Base Special Structure Position", 500.0f, 400.0f, 0, 11));
    m.objects.push_back(place("In Base Special Structure Position", 900.0f, 400.0f, 0, 12));
    galactic::GalacticSetup setup = make_setup(d, true);
    setup.forces.push_back({0, 1, shield});
    setup.forces.push_back({0, 1, shield});
    objects::ObjectId a = objects::kNoObjectId, b = objects::kNoObjectId;
    run_map_battle(
        d, true, m, setup,
        [&](galactic::GalacticSim& gs, galactic::BattleRequest& r) {
            const auto sh = galactic_of(gs, shield);
            CHECK(sh.size() == 2);
            if (sh.size() != 2) return;
            r.structures = sh;
            a = gs.store().id(sh[0]);
            b = gs.store().id(sh[1]);
            gs.set_structure_slot(b, 0, 13);
        },
        [&](galactic::GalacticSim& gs, TacticalBattle& bt, TacticalMode&) {
            const galactic::GalacticSim::StructureSlot* ma = gs.structure_slot(a);
            const galactic::GalacticSim::StructureSlot* mb = gs.structure_slot(b);
            std::printf("  unmatched memory: A on marker %d, B on marker %d, remembered markers %u\n", ma ? ma->marker : -1,
                        mb ? mb->marker : -1, bt.map_load_stats().remembered_markers);
            CHECK(ma && mb && mb->marker == 11 && mb->slot == 0 && ma->marker == 12 && ma->slot == 1);
            CHECK(bt.map_load_stats().remembered_markers == 0);  // B's memory matched nothing
        });
}

void test_space(const Data& d) {
    const uint32_t fr = type_of(d, "S10_Frigate"), co = type_of(d, "S10_Corvette"), sb = type_of(d, "S10_Star_Base_1"),
                   picked = type_of(d, "M1_Star_Base_E"), esc = type_of(d, "M1_Escorted");
    terrain::MapData m = space_map();
    m.objects.push_back(place("Space Station Position", 1000.0f, 0.0f, 0));
    m.objects.push_back(place("Defending Forces Position", 800.0f, 0.0f, 0));
    m.objects.push_back(place("Attacker Entry Position", -2000.0f, 0.0f, 1));
    galactic::GalacticSetup setup = make_setup(d, false);
    const auto yard = type_of(d, "M1_Yard"), fort = type_of(d, "M1_Station");
    m.objects.push_back(place("Orbital Special Structure Position", -350.0f, -500.0f, 0, 63));
    m.objects.push_back(place("M1_Yard_Position", 1200.0f, 100.0f, 0, 62));
    m.objects.push_back(place("Orbital Special Structure Position", 350.0f, 500.0f, 0, 61));
    setup.forces = {{0, 1, esc}, {0, 1, sb}, {1, 2, fr}, {0, 1, yard}, {0, 1, fort}};
    run_map_battle(
        d, false, m, setup,
        [&](galactic::GalacticSim& gs, galactic::BattleRequest& r) {
            const auto s0 = galactic_of(gs, esc), sbase = galactic_of(gs, sb), s1 = galactic_of(gs, fr);
            CHECK(s0.size() == 1 && sbase.size() == 1 && s1.size() == 1);
            galactic::BattleForces f0, f1;
            f0.player = 0;
            f0.start = s0;
            f1.player = 1;
            f1.start = s1;
            r.forces = {f0, f1};
            if (!sbase.empty()) r.starbase = sbase[0];
            r.structures = galactic_of(gs, yard);
            const auto defenses = galactic_of(gs, fort);
            r.structures.insert(r.structures.end(), defenses.begin(), defenses.end());
            CHECK(r.structures.size() == 2);
            r.base_level = 1;
        },
        [&](galactic::GalacticSim&, TacticalBattle& b, TacticalMode& tm) {
            const objects::ObjectStore& st = tm.primary();
            const MapLoadStats& s = b.map_load_stats();
            Vec3 focus{}, other{};
            const bool f0 = b.start_camera_focus(0, focus), f1 = b.start_camera_focus(1, other);
            std::printf("  space: starbase picked %d (M1_Star_Base_E %u, S10_Star_Base_1 %u), escorts %u (corvettes of the defender %u), "
                        "focus %d (%.0f, %.0f), attacker focus %d\n",
                        s.starbase_picked ? 1 : 0, count_of(st, picked, 0), count_of(st, sb, 0), s.escorts, count_of(st, co, 0), f0 ? 1 : 0,
                        static_cast<double>(focus.x), static_cast<double>(focus.y), f1 ? 1 : 0);
            CHECK(s.starbase_picked && count_of(st, picked, 0) == 1 && count_of(st, sb, 0) == 0);
            // #1777: the yard takes its own marker and the fort takes the last orbital in map order.
            CHECK(count_of(st, yard, 0) == 1 && count_of(st, fort, 0) == 1);
            for (auto h : st.all_objects()) {
                if (!st.alive(h)) continue;
                const auto pos = st.position(h);
                if (st.type(h) == yard) CHECK(pos.x == 1200.0f && pos.y == 100.0f && pos.z == -150.0f);
                if (st.type(h) == fort) CHECK(pos.x == 350.0f && pos.y == 500.0f && pos.z == -150.0f);
            }
            CHECK(s.escorts == 2 && count_of(st, co, 0) == 2 && count_of(st, esc, 0) == 1);
            // #2182: the Defending Forces marker wins over the station's; the attacker starts at its entry marker.
            CHECK(f0 && focus.x == 800.0f && focus.y == 0.0f && f1 && other.x == -2000.0f && other.y == 0.0f);
            CHECK(!b.start_camera_focus(2, other));
            const Vec3 look0 = b.start_look_at(tm, 0), look1 = b.start_look_at(tm, 1);
            std::printf("  start look-at: defender (%.0f, %.0f), attacker (%.0f, %.0f)\n", static_cast<double>(look0.x),
                        static_cast<double>(look0.y), static_cast<double>(look1.x), static_cast<double>(look1.y));
            CHECK(look0.x == 800.0f && look0.y == 0.0f && look0.z == 0.0f);
            CHECK(look1.x == -2000.0f && look1.y == 0.0f && look1.z == 0.0f);
        });
}

// #2182 (0x2a4fc0 [H]): a space skirmish side starts at the last of its team's spawn-point markers in map order.
void test_space_skirmish_spawn_marker(const Data& d) {
    const uint32_t fr = type_of(d, "S10_Frigate");
    terrain::MapData m = space_map();
    // #1419: campaign anchors must not displace a skirmish squadron from its marker.
    m.objects.push_back(place("Defending Forces Position", 800.0f, 0.0f, 0));
    m.objects.push_back(place("Attacker Entry Position", -2000.0f, 0.0f, 1));
    m.objects.push_back(place("Team_00_Spawn_Point_Marker", 1000.0f, 0.0f, 2));
    m.objects.push_back(place("Team_01_Spawn_Point_Marker", -1000.0f, 0.0f, 2));
    m.objects.push_back(place("Team_01_Spawn_Point_Marker", -1000.0f, 500.0f, 2));
    m.objects.push_back(place("Team_00_Spawn_Point_Marker", 1500.0f, 500.0f, 2));
    galactic::GalacticSetup setup = make_setup(d, false);
    setup.forces = {{0, 1, fr}, {1, 2, fr}};
    BattleConfig battle;
    battle.skirmish = battle.skirmish_map = true;
    run_map_battle(
        d, false, m, setup,
        [&](galactic::GalacticSim& gs, galactic::BattleRequest& r) {
            r.forces.resize(2);
            for (const objects::ObjectHandle h : galactic_of(gs, fr)) {
                const int32_t owner = gs.store().owner(h);
                r.forces[static_cast<size_t>(owner)].player = owner;
                r.forces[static_cast<size_t>(owner)].start.push_back(h);
            }
        },
        [&](galactic::GalacticSim&, TacticalBattle& b, TacticalMode&) {
            const BattleStats& s = b.stats();
            std::printf("  space skirmish: side 0 starts at (%.0f, %.0f), side 1 at (%.0f, %.0f)\n", static_cast<double>(s.skirmish_marker[0].x),
                        static_cast<double>(s.skirmish_marker[0].y), static_cast<double>(s.skirmish_marker[1].x),
                        static_cast<double>(s.skirmish_marker[1].y));
            CHECK(s.skirmish_marked[0] && s.skirmish_marker[0].x == 1500.0f && s.skirmish_marker[0].y == 500.0f);
            CHECK(s.skirmish_marked[1] && s.skirmish_marker[1].x == -1000.0f && s.skirmish_marker[1].y == 500.0f);
            CHECK(s.first_start[0].x > 1400.0f && s.first_start[1].y > 400.0f);  // the start units stand there
        },
        std::move(battle));
}

// ---- t08: every retail map through the TacticalBattle map load ----

struct EveryMapTotals {
    uint32_t maps = 0, land = 0, space = 0, failed = 0, placements = 0, unknown = 0, unknown_maps = 0, companies = 0, members = 0;
    uint32_t hangar_off = 0, extra = 0, names = 0, names_skipped = 0, picks = 0, allowed = 0, hinted = 0, hinted_no_beh = 0,
             hints_skipped = 0;

    void add(const EveryMapTotals& o) {
        maps += o.maps;
        land += o.land;
        space += o.space;
        failed += o.failed;
        placements += o.placements;
        unknown += o.unknown;
        unknown_maps += o.unknown_maps;
        companies += o.companies;
        members += o.members;
        hangar_off += o.hangar_off;
        extra += o.extra;
        names += o.names;
        names_skipped += o.names_skipped;
        picks += o.picks;
        allowed += o.allowed;
        hinted += o.hinted;
        hinted_no_beh += o.hinted_no_beh;
        hints_skipped += o.hints_skipped;
    }
};

struct EveryMapOutcome {
    EveryMapTotals delta;
    int checks = 0;
    int fails = 0;
    std::vector<std::string> logs;
};

// Placements whose type is in no shipped XML or script of FoC or EaW (searched 2026-11-17: the CRCs match no name in the
// extracted data text), so retail cannot create them either: pre-release (_PM*), benchmark / testbed maps, the Alderaan
// skirmish demo maps and four types on UM08 (10 placements). Map -> the number of such placements (both data sets).
uint32_t unknown_allowance(std::string_view map) {
    static const std::pair<const char*, uint32_t> kAllow[] = {
        {"BENCHMARK_SPACE", 3}, {"SKIRMISH_DEMO_LAND_ALDERAAN", 1}, {"SKIRMISH_LAND_ALDERAAN_(SHIELD)", 1}, {"SPACE_UNIT_TESTBED", 3},
        {"UM08_REBEL_EVICTION", 10}, {"_PM1_REBEL_SPACE_PLANET_DANTOOINE_", 1}, {"_PM2_EMPIRE_SPACE_PLANET_FONDOR_", 1},
        {"_PM6_EMPIRE_LAND_PLANET_ILUM_", 1}, {"_PM9_EMPIRE_LAND_PLANET_ANAXES_", 15}};
    for (const auto& [n, c] : kAllow)
        if (ascii_iequals(map, n)) return c;
    return 0;
}

EveryMapOutcome run_one_retail_map(const char* label, const vfs::Vfs& files, const Data& d,
                                   const galactic::GalacticSetup& setup, const std::string& path,
                                   objects::BehaviorTypeId hint_beh) {
    EveryMapOutcome out;
    char buf[1024];
    auto local_check = [&](bool cond, const char* expr, int line) {
        ++out.checks;
        if (!cond) {
            std::snprintf(buf, sizeof buf, "FAIL %s:%d: %s\n", ALAMO_TEST_FILE(), line, expr);
            out.logs.emplace_back(buf);
            ++out.fails;
        }
    };

    std::string name = path.substr(path.find_last_of("\\/") + 1);
    name = name.substr(0, name.size() - 4);
    terrain::MapData map;
    std::string err;
    if (!terrain::load_map(files, name, map, &err)) {
        std::snprintf(buf, sizeof buf, "FAIL %s %s: %s\n", label, name.c_str(), err.c_str());
        out.logs.emplace_back(buf);
        ++out.delta.failed;
        ++out.fails;
        return out;
    }
    const bool land = !map.is_space();
    bool ran = false;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = session_players(setup.players.size());
    SimHost host(d.types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, setup);
    local_check(gs != nullptr, "gs != nullptr", __LINE__);
    if (!gs) return out;
    CampaignBattleOptions opt;
    opt.battle.max_frames = 0;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [&map](const std::string&, terrain::MapData& m) {
                                m = map;
                                return true;
                            },
                            opt);
    local_check(battles.attach(nullptr), "battles.attach(nullptr)", __LINE__);
    galactic::BattleRequest r;
    r.info.kind = land ? galactic::ConflictKind::Land : galactic::ConflictKind::Space;
    r.info.planet = 0;
    r.info.defender = 0;
    r.info.attacker = 1;
    r.info.map = r.map = name;
    r.base_level = 5;  // [port] every map object (no base-level drop)
    local_check(battles.start_map_battle(std::move(r)), "battles.start_map_battle(std::move(r))", __LINE__);
    for (uint64_t t = 0; t < 40 && !ran; ++t) {
        host.tick_once();
        const TacticalBattle* b = battles.battle();
        if (!b || b->frame() < 1) continue;
        ran = true;
        const MapLoadStats& s = b->map_load_stats();
        ++out.delta.maps;
        out.delta.land += land ? 1u : 0u;
        out.delta.space += land ? 0u : 1u;
        out.delta.placements += s.placements;
        out.delta.unknown += s.unknown_types;
        const uint32_t allow = unknown_allowance(name);
        if (s.unknown_types > allow) {
            std::snprintf(buf, sizeof buf, "FAIL %s %s: %u unknown types (allowance %u)\n", label, name.c_str(), s.unknown_types, allow);
            out.logs.emplace_back(buf);
            ++out.fails;
        }
        out.delta.allowed += std::min(s.unknown_types, allow);
        out.delta.unknown_maps += s.unknown_types ? 1u : 0u;
        out.delta.companies += s.companies;
        out.delta.members += s.company_members;
        out.delta.hangar_off += s.hangar_off;
        out.delta.extra += s.extra_behaviors;
        out.delta.names += s.marker_names;
        out.delta.names_skipped += s.marker_names_skipped;
        out.delta.picks += s.spawn_table_picks;
        if (s.unknown_types || s.companies || s.hangar_off) {
            std::snprintf(buf, sizeof buf,
                          "    %s %s: %u placements, unknown %u, companies %u (%u members), hangar off %u, HINT %u, names %u\n", label,
                          name.c_str(), s.placements, s.unknown_types, s.companies, s.company_members, s.hangar_off, s.extra_behaviors,
                          s.marker_names);
            out.logs.emplace_back(buf);
        }
        // Find_Hint walks HINT objects only (Q6_T30 §2 [H]) and the reader keeps a 0x482 hint only on an object
        // with HINT (§3), so every object that got a map hint has HINT; the skipped hints are counted (FoC: 2, on
        // _SPACE_PLANET_AETENII_PIRACY: a Star_Destroyer and a Calamari_Cruiser hinted "pointguard").
        out.delta.hints_skipped += s.hints_skipped;
        if (const TacticalMode* tm = host.tactical()) {
            uint32_t bad = 0;
            for (const objects::ObjectHandle h : tm->primary().all_objects()) {
                if (!tm->primary().exists(h) || b->map_hint(tm->primary().id(h)).empty()) continue;
                ++out.delta.hinted;
                if (tm->primary().has_behavior(h, hint_beh)) continue;
                ++bad;
                const objects::TypeIndex ty = tm->primary().type(h);
                std::snprintf(buf, sizeof buf, "    %s %s: hint '%s' on %s without HINT\n", label, name.c_str(),
                              std::string(b->map_hint(tm->primary().id(h))).c_str(),
                              static_cast<size_t>(ty) < d.types.size() ? std::string(d.types.raw().types().name[static_cast<size_t>(ty)]).c_str()
                                                                       : "?");
                out.logs.emplace_back(buf);
            }
            out.delta.hinted_no_beh += bad;
            if (bad) {
                std::snprintf(buf, sizeof buf, "FAIL %s %s: %u objects with a map hint but no HINT\n", label, name.c_str(), bad);
                out.logs.emplace_back(buf);
                ++out.fails;
            }
        }
        if (s.companies && s.company_members < s.companies) {  // a company that spawned nothing is a dropped placement
            std::snprintf(buf, sizeof buf, "FAIL %s %s: %u companies spawned %u members\n", label, name.c_str(), s.companies,
                          s.company_members);
            out.logs.emplace_back(buf);
            ++out.fails;
        }
    }
    if (!ran) {
        std::snprintf(buf, sizeof buf, "FAIL %s %s: no battle frame\n", label, name.c_str());
        out.logs.emplace_back(buf);
        ++out.delta.failed;
        ++out.fails;
    }
    return out;
}

void every_map(const char* label, vfs::VfsConfig vc, EveryMapTotals& tot, unsigned jobs) {
    std::string err;
    auto files = vfs::Vfs::create(vc, &err);
    CHECK(files != nullptr);
    if (!files) return;
    auto d = std::make_unique<Data>();
    std::vector<std::string> diag;
    CHECK(d->db.load(*files, {}, &diag) && d->raw.load(*files) && d->types.build(d->raw, files.get(), &diag));
    CHECK(galactic::load_galactic_rules(*files, d->db, d->types, d->rules, &diag));
    CHECK(galactic::load_conflict_rules(*files, d->db, d->types, d->rules, d->crules, &diag));
    d->catalog = std::make_unique<BattleCatalog>(d->types, files.get(), &d->db.constants(), &diag);
    // The campaign with the most players (every faction a player, so map owners resolve as in a campaign battle).
    galactic::GalacticSetup setup;
    std::string campaign;
    for (const data::CampaignDef& c : d->db.campaigns()) {
        std::vector<std::string> cd;
        galactic::GalacticSetup s = galactic::build_campaign_setup(d->db, d->rules, c.name, {}, &cd);
        if (s.map.planets.size() > 0 && s.players.size() > setup.players.size()) {
            setup = std::move(s);
            campaign = c.name;
        }
    }
    CHECK(setup.players.size() >= 3);
    if (setup.players.size() < 3) return;
    const auto maps = files->list("Data\\Art\\Maps\\*.ted");
    const unsigned hw = std::thread::hardware_concurrency();
    const unsigned requested = jobs > 0 ? jobs : std::clamp(hw ? hw : 1u, 1u, 8u);
    const unsigned workers = maps.empty() ? 1u : static_cast<unsigned>(std::min<size_t>(requested, maps.size()));
    std::printf("  %s: %zu maps, campaign %s (%zu players, %u jobs)\n", label, maps.size(), campaign.c_str(),
                setup.players.size(), workers);
    const auto t0 = std::chrono::steady_clock::now();
    const objects::BehaviorTypeId kHint = objects::behavior_type_id("HINT");
    std::vector<EveryMapOutcome> outcomes(maps.size());
    if (workers <= 1u) {
        for (size_t i = 0; i < maps.size(); ++i)
            outcomes[i] = run_one_retail_map(label, *files, *d, setup, maps[i], kHint);
    } else {
        std::atomic<size_t> next{0};
        std::vector<std::thread> pool;
        pool.reserve(workers);
        for (unsigned w = 0; w < workers; ++w) {
            pool.emplace_back([&] {
                for (;;) {
                    const size_t i = next.fetch_add(1, std::memory_order_relaxed);
                    if (i >= maps.size()) break;
                    outcomes[i] = run_one_retail_map(label, *files, *d, setup, maps[i], kHint);
                }
            });
        }
        for (std::thread& th : pool) th.join();
    }
    for (const EveryMapOutcome& o : outcomes) {
        for (const std::string& line : o.logs) std::printf("%s", line.c_str());
        tot.add(o.delta);
        alamo::test::g_checks += o.checks;
        g_fail += o.fails;
    }
    std::printf("  %s: %.1f s\n", label, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
}

int run_every_map(unsigned jobs) {
    const std::string foc = alamo::test::env_or_empty("ALAMO_FOC_DATA"), eaw = alamo::test::env_or_empty("ALAMO_EAW_DATA");
    if (foc.empty() && eaw.empty()) {
        std::printf("every map: ALAMO_FOC_DATA / ALAMO_EAW_DATA not set, skipped\n");
        return 0;
    }
    EveryMapTotals tot;
    if (!foc.empty()) {  // FoC (its EaW base layer is mounted too, as the game does)
        vfs::VfsConfig vc;
        vc.foc_root = foc;
        every_map("FoC", vc, tot, jobs);
    }
    if (!eaw.empty()) {  // EaW alone: its own data and maps
        vfs::VfsConfig vc;
        vc.foc_root = eaw;
        vc.eaw_root = std::string();
        every_map("EaW", vc, tot, jobs);
    }
    std::printf("every map: %u maps (%u land, %u space), %u failed; %u placements, %u unknown types in %u maps, %u companies -> %u "
                "members, %u hangar-off placements, %u extra behaviours, %u marker names (%u skipped: no MARKER), %u spawn-table "
                "picks, %u hinted objects (%u without HINT), %u hints skipped (no HINT)\n",
                tot.maps, tot.land, tot.space, tot.failed, tot.placements, tot.unknown, tot.unknown_maps, tot.companies, tot.members,
                tot.hangar_off, tot.extra, tot.names, tot.names_skipped, tot.picks, tot.hinted, tot.hinted_no_beh, tot.hints_skipped);
    CHECK(tot.maps > 300 && tot.failed == 0 && tot.unknown == tot.allowed);
    CHECK(tot.names_skipped == 0);  // #70 t08: every shipped 0x46E name (36) is on an object with MARKER
    std::printf(g_fail ? "alamo_sim_map1_tests --every-map: %d failure(s)\n" : "alamo_sim_map1_tests --every-map: OK\n", g_fail);
    return g_fail ? 1 : 0;
}

// #57 t05 (L1_S4_REMAINING special weapons; the map1 t03 follow-up): a map object that is a special weapon is
// registered with the battle's SpecialWeaponSystem when the map load deploys it (l1_register), and that registration is
// still there once the battle runs: the system is created before the map load, not again after it.
void test_land_special_weapon(const Data& d) {
    const uint32_t lobber_t = type_of(d, "M1_Lobber");
    terrain::MapData m = land_map();
    m.objects.push_back(place("Defending Forces Position", 600.0f, 600.0f, 0));
    m.objects.push_back(place("Attacker Entry Position", 200.0f, 200.0f, 1));
    m.objects.push_back(place("M1_Lobber", 900.0f, 900.0f, 0));
    run_map_battle(
        d, true, m, make_setup(d, true), [](galactic::GalacticSim&, galactic::BattleRequest&) {},
        [&](galactic::GalacticSim&, TacticalBattle& b, TacticalMode& tm) {
            const objects::ObjectStore& st = tm.primary();
            objects::ObjectId lobber = objects::kNoObjectId;
            for (const objects::ObjectHandle h : st.all_objects())
                if (st.alive(h) && static_cast<uint32_t>(st.type(h)) == lobber_t) lobber = st.id(h);
            const bool registered = lobber != objects::kNoObjectId && b.special_weapons().has(lobber);
            std::printf("  map lobber %d: registered %d\n", lobber, registered ? 1 : 0);
            CHECK(lobber != objects::kNoObjectId && registered);
        });
}

// WorldPatches::data_extra: M1_Bone_Hangar's model, a root and SPAWN_00 (bind matrix rows: x axis column (0.6, -0.8, 0), at (0, -30, 0))
void write_spawn_bone_model(const fs::path& root) {
    const std::vector<uint8_t> alo = skeleton_alo({{"Root", {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}},
                                                   {"SPAWN_00", {0.6f, 0.8f, 0, 0, -0.8f, 0.6f, 0, -30.0f, 0, 0, 1, 0}}});
    std::error_code ec;
    fs::create_directories(root / "Data/Art/Models", ec);
    std::ofstream f(root / "Data/Art/Models/M1_SpawnBone.alo", std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(alo.data()), static_cast<std::streamsize>(alo.size()));
}

// #44 t02 (R3G_ANIM_TIMED_RE §3 [H]; 0x594dc0 and 0x593960 read 2026-11-23): with Spawned_Squadron_Location_Bones the
// spawn facing is the bone's world x axis (matrix column 0) and the fly-out point is spawn point + that facing x the bone's
// fly-out distance. M1_Bone_Hangar faces +x; its SPAWN_00 bone sits 30 in front of the nose (model
// (0, -30, 0); ALO model space: nose -Y, left +X) with its x axis at model (0.6, -0.8): 0.8 forward and 0.6 to the left.
// In the world: spawn point = hangar + (30, 0), facing (0.8, 0.6), fly-out point hangar + (110, 60); along the structure's
// facing (the port before t02) it was hangar + (130, 0).
//   * the launch (0x594dc0, `garrison` false): the unit starts at the spawn point and is ordered to the fly-out point;
//   * Spawn_Garrison_On_Load (0x593960, M1_Bone_Garrison): the unit is created at the fly-out point itself, facing along
//     the bone, with no order.
void test_land_spawn_bone(const Data& d, bool garrison) {
    const uint32_t trooper = type_of(d, "S10_Trooper"), bone_hangar = type_of(d, garrison ? "M1_Bone_Garrison" : "M1_Bone_Hangar");
    terrain::MapData m = land_map();
    m.objects.push_back(place("Defending Forces Position", 600.0f, 600.0f, 0));
    m.objects.push_back(place("Attacker Entry Position", 200.0f, 200.0f, 1));
    terrain::ObjectPlacement hp = place(garrison ? "M1_Bone_Garrison" : "M1_Bone_Hangar", 1000.0f, 1000.0f, 0);
    m.objects.push_back(hp);
    // the battle as run_map_battle, ticked until the hangar's trooper shows up (the launch: ordered; the garrison: at the
    // fly-out point)
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, make_setup(d, true));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.battle.max_frames = 0;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [m](const std::string& name, terrain::MapData& out) {
                                if (name != "M1_Map") return false;
                                out = m;
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    galactic::BattleRequest r;
    r.info.kind = galactic::ConflictKind::Land;
    r.info.planet = 1;
    r.info.defender = 0;
    r.info.attacker = 1;
    r.info.map = r.map = "M1_Map";
    CHECK(battles.start_map_battle(std::move(r)));
    uint32_t hangars = 0, found = 0, right = 0;
    for (uint64_t t = 0; t < 200 && found == 0; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 1) continue;
        const objects::ObjectStore& st = tm->primary();
        Vec3 at{}, hf{};
        hangars = 0;
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && static_cast<uint32_t>(st.type(h)) == bone_hangar) {
                at = st.position(h);
                hf = st.facing(h);
                ++hangars;
            }
        for (const objects::ObjectHandle h : st.all_objects()) {
            if (!st.alive(h) || static_cast<uint32_t>(st.type(h)) != trooper || st.owner(h) != 0) continue;
            const objects::ObjectId id = st.id(h);
            if (!b->movement().has_unit(id)) continue;
            const tactical::movement::UnitView v = b->movement().view(id);
            const bool near_hangar = std::fabs(v.pos.x - at.x) < 200.0f && std::fabs(v.pos.y - at.y) < 200.0f;
            if (!near_hangar || (!garrison && !v.has_goal)) continue;
            ++found;
            const Vec3 uf = st.facing(h);
            std::printf("  %s at (%.1f, %.1f): trooper %d at (%.2f, %.2f) facing (%.3f, %.3f) goal %d (%.2f, %.2f), frame %u\n",
                        garrison ? "bone garrison" : "bone hangar", static_cast<double>(at.x), static_cast<double>(at.y), id,
                        static_cast<double>(v.pos.x), static_cast<double>(v.pos.y), static_cast<double>(uf.x),
                        static_cast<double>(uf.y), v.has_goal ? 1 : 0, static_cast<double>(v.goal.x), static_cast<double>(v.goal.y),
                        b->frame());
            const bool facing_ok = std::fabs(uf.x - 0.8f) < 0.01f && std::fabs(uf.y - 0.6f) < 0.01f;
            if (garrison) {
                right += hf.x > 0.999f && facing_ok && !v.has_goal && std::fabs(v.pos.x - (at.x + 110.0f)) < 0.5f &&
                                 std::fabs(v.pos.y - (at.y + 60.0f)) < 0.5f
                             ? 1u
                             : 0u;
            } else {
                right += hf.x > 0.999f && std::fabs(v.pos.x - (at.x + 30.0f)) < 0.5f && std::fabs(v.pos.y - at.y) < 0.5f &&
                                 std::fabs(v.goal.x - (at.x + 110.0f)) < 0.5f && std::fabs(v.goal.y - (at.y + 60.0f)) < 0.5f
                             ? 1u
                             : 0u;
            }
        }
    }
    CHECK(hangars == 1 && found == 1 && right == 1);
}

// #44 t01 (STATION_HANGARS_SOUND §2.5 "Land" / §2.7, R3G_ANIM_TIMED_RE §3): M1_Bone_Hangar's cycle through the battle
// host with Structure Open (20 frames), Hold and Close (20 frames) clips at 30 fps. The services run every 30 frames:
// state 1 (opening) at the first service; at the first service where Open has finished the trooper is launched at the
// bone and ordered to the fly-out point (hg_land_launch), state 2; the trooper's move finishing (signal 10, hg_move_done:
// the host calls unit_left that frame, 0x593760) plays Close at once, state 3; the first service at least Close's 20
// frames later finds it finished, state 0. The trooper stays counted (live 1), so nothing launches again.
// #57 t02 (0x594880, index 0xFFFF, loop): Structure Hold (two variants here) is still the spawner's clip, looping, more than
// its 30 frames after the launch, and its variant is one of the two.
void test_land_spawner_cycle(const Data& d) {
    const uint32_t trooper = type_of(d, "S10_Trooper"), bone_hangar = type_of(d, "M1_Bone_Hangar");
    const auto model = synth_model("M1_SPAWNBONE", {{anim::kAnimIdle, 30u}, {68, 20u}, {69, 30u}, {69, 30u}, {70, 20u}});
    SimAnimation animation(d.types, *d.files);
    animation.set_model(static_cast<objects::TypeIndex>(bone_hangar), objects::ModeKind::Land, model.get());
    terrain::MapData m = land_map();
    m.objects.push_back(place("Defending Forces Position", 600.0f, 600.0f, 0));
    m.objects.push_back(place("Attacker Entry Position", 200.0f, 200.0f, 1));
    terrain::ObjectPlacement hp = place("M1_Bone_Hangar", 1000.0f, 1000.0f, 0);
    // It faces +x: the fly-out point is hangar + (110, 60) (test_land_spawn_bone).
    m.objects.push_back(hp);
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, make_setup(d, true));
    CHECK(gs != nullptr);
    if (!gs) return;
    animation.attach(host, false);
    CampaignBattleOptions opt;
    opt.battle.max_frames = 0;
    opt.animation = &animation;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [m](const std::string& name, terrain::MapData& out) {
                                if (name != "M1_Map") return false;
                                out = m;
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    galactic::BattleRequest r;
    r.info.kind = galactic::ConflictKind::Land;
    r.info.planet = 1;
    r.info.defender = 0;
    r.info.attacker = 1;
    r.info.map = r.map = "M1_Map";
    CHECK(battles.start_map_battle(std::move(r)));
    std::vector<std::pair<uint32_t, uint8_t>> states;  // (frame, new state)
    objects::ObjectId hangar = objects::kNoObjectId, unit = objects::kNoObjectId;
    std::vector<objects::ObjectId> present;
    uint32_t arrived = 0, launched = 0;
    bool at_flyout = false;
    int32_t live = -1;
    int hold = -1;  // the spawner's clip 40 frames after the launch: 1 Hold looping (variant 0 / 1), 0 anything else
    for (uint64_t t = 0; t < 600; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 1 || !b->hangars()) continue;
        const objects::ObjectStore& st = tm->primary();
        Vec3 at{};
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && static_cast<uint32_t>(st.type(h)) == bone_hangar) {
                hangar = st.id(h);
                at = st.position(h);
            }
        if (hangar == objects::kNoObjectId) continue;
        if (states.empty())  // the troopers already on the map (start forces) are not the hangar's
            for (const objects::ObjectHandle h : st.all_objects())
                if (st.alive(h) && static_cast<uint32_t>(st.type(h)) == trooper) present.push_back(st.id(h));
        const uint8_t s = b->hangars()->state(hangar);
        if (states.empty() || states.back().second != s) states.push_back({b->frame(), s});
        if (unit == objects::kNoObjectId)
            for (const objects::ObjectHandle h : st.all_objects())
                if (st.alive(h) && static_cast<uint32_t>(st.type(h)) == trooper && st.owner(h) == 0 &&
                    std::find(present.begin(), present.end(), st.id(h)) == present.end() &&
                    b->movement().has_unit(st.id(h)) && b->movement().view(st.id(h)).has_goal) {
                    unit = st.id(h);
                    launched = b->frame();
                }
        if (hold < 0 && launched != 0 && b->frame() == launched + 40) {
            const anim::AnimWorld* w = animation.find_world(*tm);
            const anim::SlotView sv = w && w->contains(hangar) ? w->slot(hangar) : anim::SlotView{};
            hold = sv.type == 69 && sv.mode == anim::SlotMode::Loop && sv.variant < 2 ? 1 : 0;
        }
        if (unit != objects::kNoObjectId && arrived == 0 && !b->movement().view(unit).has_goal) {
            arrived = b->frame();
            const tactical::movement::UnitView v = b->movement().view(unit);
            at_flyout = std::fabs(v.pos.x - (at.x + 110.0f)) < 2.0f && std::fabs(v.pos.y - (at.y + 60.0f)) < 2.0f;
        }
        if (states.size() >= 4 && states.back().second == 0) {
            live = b->hangars()->live(hangar, 0);
            break;
        }
    }
    animation.detach(host);
    std::printf("  #44 t01 spawner cycle: states");
    for (const auto& [f, s] : states) std::printf(" %u@%u", static_cast<unsigned>(s), f);
    std::printf("; launched %u, arrived %u (at the fly-out point %d), live %d, Hold looping %d\n", launched, arrived, at_flyout ? 1 : 0,
                live, hold);
    CHECK(states.size() >= 4);
    if (states.size() < 4) return;
    const size_t k = states.size() - 4;  // the last four: 1 opening, 2 out, 3 closing, 0
    CHECK(states[k].second == 1 && states[k + 1].second == 2 && states[k + 2].second == 3 && states[k + 3].second == 0);
    const uint32_t open = states[k].first, out = states[k + 1].first, close = states[k + 2].first, idle = states[k + 3].first;
    CHECK(out - open == 30 && launched == out);                   // Open (20) has finished at the next service
    CHECK(at_flyout && arrived > out && close == arrived);  // signal 10 closes at once
    // the first service (30-frame steps from the first) at least 20 frames after Close started
    CHECK((idle - open) % 30 == 0 && idle - close >= 20 && idle - close < 50 && live == 1);
    CHECK(arrived > launched + 40 && hold == 1);
}

// #699 (0x3952e0 [H]): in a campaign battle the post-load pass gives a map object with Always_Side_With_Defender to the
// conflict's defender (player 0) and one with Always_Side_With_Invader to the invader (player 1); with both, the invader
// check runs second and wins. A plain map object keeps its map owner (the neutral player 2).
// ledger: verifies GameObjectType.Always_Side_With_Defender
// ledger: verifies GameObjectType.Always_Side_With_Invader
void test_land_always_side(const Data& d) {
    const uint32_t side_d = type_of(d, "M1_Side_D"), side_a = type_of(d, "M1_Side_A"), both = type_of(d, "M1_Side_Both"),
                   plain = type_of(d, "M1_Turret");
    terrain::MapData m = land_map();
    m.objects.push_back(place("Defending Forces Position", 600.0f, 600.0f, 0));
    m.objects.push_back(place("Attacker Entry Position", 200.0f, 200.0f, 1));
    m.objects.push_back(place("M1_Side_D", 900.0f, 600.0f, 2));
    m.objects.push_back(place("M1_Side_A", 1000.0f, 600.0f, 2));
    m.objects.push_back(place("M1_Side_Both", 1100.0f, 600.0f, 2));
    m.objects.push_back(place("M1_Side_D", 1000.0f, 900.0f, 0));  // already the defender's
    m.objects.push_back(place("M1_Turret", 1200.0f, 600.0f, 2));
    run_map_battle(
        d, true, m, make_setup(d, true), [](galactic::GalacticSim&, galactic::BattleRequest&) {},
        [&](galactic::GalacticSim&, TacticalBattle&, TacticalMode& tm) {
            const objects::ObjectStore& st = tm.primary();
            std::printf("  always side: defender-flagged %u/2, invader-flagged %u, both %u, plain neutral %u\n", count_of(st, side_d, 0),
                        count_of(st, side_a, 1), count_of(st, both, 1), count_of(st, plain, 2));
            CHECK(count_of(st, side_d, 0) == 2 && count_of(st, side_a, 1) == 1 && count_of(st, both, 1) == 1 && count_of(st, plain, 2) == 1);
        });
}

}  // namespace

ALAMO_TEST_MAIN_ARGS("alamo_sim_map1_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    bool every = false;
    unsigned jobs = 0;  // 0 = default clamp(hardware_concurrency, 1, 8)
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--every-map") {
            every = true;
        } else if (arg == "--jobs" && i + 1 < argc) {
            const long v = std::strtol(argv[++i], nullptr, 10);
            if (v >= 1) jobs = static_cast<unsigned>(v);
        }
    }
    if (every) return run_every_map(jobs);
    g_temp_prefix = "alamo_sim_map1_tests";
    auto d = make_data({}, {.types = map1_types, .data_extra = write_spawn_bone_model});
    std::printf("map1: land map load (companies, record data, hangar byte, structure memory)\n");
    test_land(*d);
    test_land_shared_memory(*d);  // #70 t07
    test_land_unmatched_memory(*d);  // #70 follow-up
    test_land_preplaced_pad(*d);     // #334 t03
    test_land_placement_pose(*d);    // #335
    test_land_exit_door(*d, false);  // #709
    test_land_exit_door(*d, true);
    test_land_always_side(*d);       // #699
    std::printf("map1: space start (starbase pick, escorts, camera focus)\n");
    test_space(*d);
    test_space_skirmish_spawn_marker(*d);  // #2182
    std::printf("map1: a map special weapon stays registered (#57 t05)\n");
    test_land_special_weapon(*d);
    std::printf("map1: land spawner fly-out along the spawn bone (#44 t02)\n");
    test_land_spawn_bone(*d, false);
    test_land_spawn_bone(*d, true);
    std::printf("map1: land spawner Open / launch / Close cycle (#44 t01)\n");
    test_land_spawner_cycle(*d);
    std::printf("map1: MoveAttackWhileStopped re-adopts after the coordinator-system stop (#699)\n");
    test_land_move_attack_while_stopped(*d);
    std::printf(g_fail ? "alamo_sim_map1_tests: %d failure(s)\n" : "alamo_sim_map1_tests: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
