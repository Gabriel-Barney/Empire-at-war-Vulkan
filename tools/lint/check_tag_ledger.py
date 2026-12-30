"""Ledger lint (legacy docs/MOD_COMPAT_DESIGN.md §7.2 and §9.1).

Checks that the generated ledgers match the code, without writing anything:
  tag ledger      engine/objects/generated/tag_ledger.inc (engine/objects/tools/gen_tag_ledger.py)
                  - every row's state is what the code gives now (consumed / verified only with a consumer); the
                    consumer files are not compiled (the selftest shows that moving a read between
                    files leaves tag_ledger.inc unchanged), and the human view's counts refresh on regeneration;
                  - no row moves from consumed / verified to stored / unread (a reader was removed);
                  - every "// ledger: consumes|verifies <Class>.<Tag>" annotation names a row and sits next to code
                    (consumes) or in a test that names the tag (verifies);
                  - every RETAIL_UNUSED entry (roadmap mcx4) names a row nothing reads and cites an existing docs/re
                    page that names the tag; such a row is retail_unused, settled like a consumed one.
                  - every OUT_OF_SCOPE entry names a row nothing reads, is not also RETAIL_UNUSED and gives a
                    scope reason labelled in docs/MODS.md "Out-of-scope tag-ledger rows"; such a row is out_of_scope,
                    not a gap.
                  - every MISFILED entry (mcx4) names a row nothing reads under its class, is named Class.Tag in
                    docs/re/XML_FIELD_TABLE_SEGMENTS.md and gives an existing engine file that names the tag in a
                    literal (the real owner's reader); such a row is misfiled, not a gap.
  binding ledger  engine/lua/src/binding_table.inc (engine/lua/tools/gen_bindings.py): the effect and consumer
                  columns are what the code gives now.
A failure prints what differs and the command that regenerates the ledger. Runs as the ctest entry
alamo_objects_tag_ledger_lint (synthetic suite: dev.cmd suite synthetic).

Usage: check_tag_ledger.py [--selftest | --gaps [--group NAME] [--counts]]
  --gaps    list the base-FoC honour gaps still open (tier 1, base_uses > 0, state unread / stored: the mcx4 exit test
            needs none) from the committed ledger, and exit 1 when there are any
  --group   only the rows of one work group (GAP_GROUPS below: the mcx4 task that owns them)
  --counts  one line per work group instead of the rows
Exit: 0 in step, 1 differences or annotation errors, 2 a ledger file is missing.
"""
import importlib.util
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
import repo_cache  # noqa: E402

ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
GEN_TAGS = os.path.join(ROOT, "engine", "objects", "tools", "gen_tag_ledger.py")
GEN_BINDINGS = os.path.join(ROOT, "engine", "lua", "tools", "gen_bindings.py")


def load(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def check_tags(gen):
    if not os.path.isfile(gen.OUT_INC):
        print(f"tag ledger: {os.path.relpath(gen.OUT_INC, ROOT)} is missing; run python engine/objects/tools/gen_tag_ledger.py")
        return 2
    committed = gen.parse_inc(repo_cache.read_text(gen.OUT_INC, encoding="utf-8", errors="strict"))
    ledger, problems = gen.build(with_extras=False)
    errors = [f"annotation: {p}" for p in problems]
    errors += [f"regression: {b}" for b in gen.regressions(committed, ledger, set())]
    # A cited spec page that no longer exists (renamed or deleted): the sticky pick would keep a dead path.
    for key, c in sorted(committed.items()):
        page = c["spec"].split(" ", 1)[0]
        if page and c["state"] not in gen.SETTLED_UNREAD and not os.path.isfile(os.path.join(ROOT, page)):
            errors.append(f"{c['class']}.{c['tag']}: spec {page} does not exist (regenerate)")
    # A consumed / verified state comes from the scan, so a committed state that matches the code has a consumer.
    now = {(r["class"], r["tag"].lower()): r for r in ledger}
    stale = []
    for key in sorted(set(now) | set(committed)):
        r, c = now.get(key), committed.get(key)
        if r is None or c is None:
            stale.append(f"{key[0]}.{key[1]}: {'no longer a descriptor row' if r is None else 'new row'}")
        elif r["state"] != c["state"]:
            stale.append(f"{r['class']}.{r['tag']}: ledger {c['state']}, code {r['state']} ({r['consumers']} files)")
    for e in errors:
        print("tag ledger: " + e)
    for s in stale[:40]:
        print("tag ledger: stale: " + s)
    if len(stale) > 40:
        print(f"tag ledger: ... {len(stale) - 40} more stale rows")
    if stale and not errors:
        print("tag ledger: regenerate with: python engine/objects/tools/gen_tag_ledger.py")
    if errors or stale:
        return 1
    print(f"tag ledger: {len(ledger)} rows in step with the code")
    return 0


# the open gap rows split into work groups, one roadmap task each (first match on "Class.Tag" wins; the
# task text names the group: "rows: check_tag_ledger.py --gaps --group render"). A row that moves out of the gaps
# (consumed, verified, retail_unused) leaves its group by itself; a new row lands in the first group that matches.
GAP_GROUPS = [
    # t01-t07: the named tags of the group's first tasks.
    ("named", r"^Campaign\.(Special_Case_Production|Is_Listed|Is_Autoresolve_Allowed|Autoresolve_Exclusion_Locations"
              r"|Corruption_Level_Override)$"
              r"|^GameConstants\.(MaximumSpecialStructures\w*|MaximumStarbaseLevel|MaximumGroundbaseLevel|Progressive_Taxation"
              r"|Income_Redistribution|TradeRouteMovementFactor|Skirmish_Buy_Credits|Max_Remote_Bombs_Per_Player"
              r"|First_Strike_Extra_Damage_Percent)$"
              r"|^Faction\.(Credits_Accumulation_Factor|Corruption_Tactical_\w+_Multipliers)$"
              r"|^GameObjectType\.(Turret_Targets_\w+|\w+_Turret_Target|Fires_Forward|Projectile_Max_Scan_Range"
              r"|Projectile_Blast_Area_Dropoff(_Tiers)?|Size_Value|Tactical_Production_Queue|Required_Timeline|Can_Be_Only_One"
              r"|Build_Limit_Lifetime_For_All_Allies|Tactical_Build_Increments_Tech_Level"
              r"|Tactical_Destruction_Decrements_Tech_Level|Cheap_Bribe_Cost|Expensive_Bribe_Cost|Cash_Point_\w+"
              r"|Disallows_Hyperspace_Retreat|Respawn_Whole_Team_When_Killed|Is_Indigenous_Unit_Corruptible)$"
              r"|^(Income_Stream_Mod_Ability\.(Affects_All_Allied_Sources|Interval_Multiplier)|Absorb_Blaster_Ability\."
              r"Damage_Absorb_\w+|Ability_Base\.Unit_Strength_Category|Siphon_Credits_Ability\.Evade_Detection_Chance"
              r"|Income_Stream_Ability\.Split_Income_With_Allies|Spawn_Ability\.Recharge_Time_In_Seconds)$"),
    # Multiplayer-named rows that a skirmish or single player reads in retail (retail runs skirmish as a
    # multiplayer game type), and three rows docs/re/xml_field_tables.md files under HardwareConfiguration that are an
    # ability's fields (offsets 0x18 / 0x178 / 0x180): not out of scope, so they stay with the group that reads them.
    ("galactic", r"^(GameConstants\.Default_Bounty_By_Category_MP|GameObjectType\.Override_Bounty_MP)$"),
    ("tactical", r"^(Faction\.Create_Player_In_Multiplayer_Games"
                 r"|HardwareConfiguration\.(Type|Apply_To_All_Allies|Additional_Garrison_Units))$"),
    ("ui", r"^(Campaign\.Is_Multiplayer|GameObjectType\.MP_Encyclopedia_Text"
           r"|GameConstants\.(MP_Default_\w+|Multiplayer_Losing_Team_Bonus_Credit_Percentage))$"),
    # Out of the port's scope: the rows of OUT_OF_SCOPE in gen_tag_ledger.py
    # (docs/MODS.md "Out-of-scope tag-ledger rows": multiplayer, hardware detection, graphic detail levels, debug keys,
    # localised splash / credits). Rows in that table are out_of_scope, not gaps; a new row matching here is a
    # candidate for it.
    ("scope", r"(^|\.)(MP_|Multiplayer|Quickmatch|Debug_|Message_Of_The_Day|Create_Player_In_Multiplayer|Is_Multiplayer"
              r"|Is_Quickmatch|Default_Bounty_By_Category_MP|Override_Bounty_MP|MP_Encyclopedia|AutoResolveVote"
              r"|Distribute_Credit_Quantum|SyncedFrameInterval|ShouldDisplay|ShowUnitAIPlanAttachment|SFXEvent_Debug"
              r"|Japanese_|Localized_|Credits_Logo)|Player_Taunt$|^HardwareConfiguration\.|^GraphicDetailLevel\."),
    ("ai", r"^GameConstants\.(AI_|Saliency_)|Unit_Command_Rankings|^GameObjectType\.(Harass_Enemy_Exclusion_Range"
           r"|Avoid_Enemy_Exclusion_Range|Ignore_For_Reoptimization)$"),
    ("galactic", r"^GameConstants\.(Fleet_Maintenance_Update_Delay_Seconds|MaximumPoliticalControl"
                 r"|Indigenous_Spawn_Destruction_Reward|Bribery_Fleet_Reveal_Range|AutomaticAutoResolve|AlwaysBypassAutoResolve"
                 r"|Battle_Pending_Timeout_Seconds|Activated_\w+)$|^GameObjectType\.(Hyperspace_Fleet_Reveal_Range"
                 r"|Corruption_\d_Success_Credit_Bonus|Prevents_Story_Campaign_Autoresolve|SpaceAutoResolve\w+"
                 r"|Build_Countdown_Timer)$|^Difficulty_Adjustment\.Bribe_Cost_Multiplier$"),
    ("audio", r"SFX|Speech|Music_Event|^DynamicTrack\.|_Cough_"),
    ("render", r"^(Decal|Flare|LightSource|LightningEffect|TacticalCamera|Cable_Ability)\.|^TradeRoute\.(Color|Render_Mode"
               r"|Texture_Name|Width)$|Reflection|Refraction|Distance_Fade|Silhouette|Terrain_Texture|Wind_Disturbance"
               r"|Dynamic_Transform|Light_Effect|Lighting|Pre_Lit|Camera_Aligned|_Effect(_Small)?$|Effect_Z_Offset"
               r"|_Particle$|Particle_Attach|Bone_Name|Bone_Translation|Spawn_Bone|Tread_Scroll|Shield_\w*Color"
               r"|Shield_Sub_Mesh|Water_|Nebula_Effect|Earthquake_(Shake|Transition)|Death_Explosions_End|Explosion"
               r"|Model_Name|Blob|Telekinesis|Cinematic_Anim|Glory_Cinematics|Pause_During_Cinematic|In_Mid(fore)?ground"
               r"|Terrain_Resurface|Zoomed_Terrain|Land_Terrain_Model|Texture|Color|RGBA|Render|Flame_Emitter"
               r"|Should_Death_Clone_Play_Idle|Apply_\w_Turret_Rotate|Grid_Cull|SpaceFOWHeight|Camera_|Rotation_Base"
               r"|Start_Lightning_Frame"),
    ("movement", r"Blend|Crouch|Walk|Idle|Formation|Formup|^Move_Action\.|[Pp]ush|Obstacle|Locomotor|Facing|Reevaluation"
                 r"|CanCellStack|LateralAcceleration|Begin_Turn_Towards|Full_Stop|Snap_Movement|Gripper|Approximation"
                 r"|LandObjectTracking|LinearCollision|Animation|Needs_To_Rotate|Exit_Door|Max_Distance_From_Spawner"
                 r"|Attach_To_Flagship|Shoot_Anim"),
    ("ui", r"^(CommandBarComponent|MousePointer|RadarMapSettings|Movie)\.|^TradeRoute\.\w+_Position_LeftTop$"
           r"|^Campaign\.(Markup_Filename|Show_Completed_Tab|Is_Story_Campaign)$|Icon|Font|GUI_|Encyclopedia|Text|Tooltip"
           r"|Health_?[Bb]ar|Radar_|Highlight|Message|Name$|Name_Adjust|Show_|Coin_Stack|Queue_Tint|Splash|Overlay|Image"
           r"|Win_Lose|Countdown|Flash|Hilite|Darken|Cycle|Map_Preview|Include_In_UI|Describe_Wildlife|Build_Tab_"
           r"|Beacon|Planet_Ability|Zoom|Tint|Mouse_Over|Min_Accuracy_For_Icon|Min_Sight_Range|Briefing|Hologram"
           r"|Corruption_(Choice|Line)|Num_Structures_For|Battle_Load_Planet|Not_Really_Selectable|Waypoint|SetupPhase"
           r"|Secondary_Objective|Alternate_|GMC_|Animate_During|Display_Bink|Destroyed_Space_Tactical_Map"
           r"|Minimum_Visible_Base_Level|Use_Neutral_UI|Auto_Rotate_For_Space_Targeting|Tactical_Camera_Locked"
           r"|Hero_Ability$|Visible_To_Enemies_When_Empty|Hides_When_Built_On|Tactical_Build_Start_Lower_Z"
           r"|Use_Special_Submit_Rules|User_Bound|Easily_Bribed|Standalone_Space_Maps|Space_Retreat_Off_Map"
           r"|Health_Critical|Fade_|Transition_Time_In_Secs|Required_Corruption_Level|Apply_To_All_Allies"
           r"|Affects_All_Allies|Shield_Flash|TSW_|ReinforceFeedback|Reveal_Rate|Movie"),
    # Everything else: tactical rules (combat, abilities, actions, hard points, spawning).
    ("tactical", r"."),
]
GAP_GROUPS = [(name, re.compile(rx)) for name, rx in GAP_GROUPS]


def gap_group(cls, tag):
    name = f"{cls}.{tag}"
    return next(g for g, rx in GAP_GROUPS if rx.search(name))


def gaps(gen, group=None, counts=False):
    """The mcx4 exit test's open rows, from the committed ledger (tag_ledger.inc carries tier and base uses)."""
    if not os.path.isfile(gen.OUT_INC):
        print("tag ledger: tag_ledger.inc is missing")
        return 2
    open_rows = []
    with open(gen.OUT_INC, encoding="utf-8") as f:
        committed = gen.parse_inc(f.read())
    for r in committed.values():
        if r["state"] in ("unread", "stored") and r["base_uses"] > 0 and r["tier"] == 1:
            open_rows.append((-r["base_uses"], r["class"], r["tag"], r["state"], r["spec"]))
    if group is not None:
        if group not in {g for g, _ in GAP_GROUPS}:
            print(f"tag ledger: no gap group '{group}' (groups: {', '.join(g for g, _ in GAP_GROUPS)})")
            return 2
        open_rows = [r for r in open_rows if gap_group(r[1], r[2]) == group]
    if counts:
        per = {g: [0, 0] for g, _ in GAP_GROUPS}  # a name listed twice (an exception above a pattern) counts once
        for uses, cls, tag, _, _ in open_rows:
            c = per[gap_group(cls, tag)]
            c[0] += 1
            c[1] -= uses
        for g, (n, u) in per.items():
            print(f"group {g}: {n} rows, {u} base uses")
    else:
        for uses, cls, tag, state, spec in sorted(open_rows):
            print(f"gap: {cls}.{tag} ({state}, base uses {-uses}, group {gap_group(cls, tag)}, spec {spec or '-'})")
    print(f"tag ledger: {len(open_rows)} base-FoC honour gaps open (tier 1, base_uses > 0, unread / stored)"
          + (f" in group {group}" if group else ""))
    return 1 if open_rows else 0


def check_bindings(gen):
    if not hasattr(gen, "render"):
        return 0
    if not os.path.isfile(gen.OUT):
        print("binding ledger: engine/lua/src/binding_table.inc is missing")
        return 2
    committed = repo_cache.read_text(gen.OUT, encoding="utf-8", errors="strict")
    text, problems = gen.render()
    for p in problems:
        print("binding ledger: annotation: " + p)
    if text != committed:
        old, new = committed.splitlines(), text.splitlines()
        diff = [f"- {a}\n  + {b}" for a, b in zip(old, new) if a != b][:20]
        for d in diff:
            print("binding ledger: stale:\n  " + d)
        print("binding ledger: regenerate with: python engine/lua/tools/gen_bindings.py")
        return 1
    if not gen.TYPES_OUT.is_file() or repo_cache.read_text(gen.TYPES_OUT, encoding="utf-8", errors="strict") != gen.render_types():
        print("binding ledger: engine/lua/src/argument_types.inc is stale: regenerate with: python engine/lua/tools/gen_bindings.py")
        return 1
    if hasattr(gen, "render_hooks"):  # the hook list of the three hook structs
        if repo_cache.read_text(gen.HOOKS_OUT, encoding="utf-8", errors="strict") != gen.render_hooks():
            print("binding ledger: engine/lua/src/bridge_hooks.inc is stale: regenerate with: python engine/lua/tools/gen_bindings.py")
            return 1
    if problems:
        return 1
    print("binding ledger: in step with the code")
    return 0


def selftest_move_only(gen):
    """ref1 t01: a commit that only moves a tag read between files, or adds a second reader, leaves tag_ledger.inc
    unchanged (the scan's consumer files are not compiled); a new docs/re page that sorts first moves no spec. Runs
    the real scan (find_consumers) on small source trees."""
    bad = 0
    rows = [("GameObjectType", "Max_Speed", 0x8), ("GameObjectType", "Mass", 0x8)]
    key = ("GameObjectType", "max_speed")
    trees = {
        "before": [("engine/a/src/a.cpp", 'f(t.get("Max_Speed"));\n'), ("engine/b/src/b.cpp", "int x = 0;\n")],
        "moved": [("engine/a/src/a.cpp", "int y = 0;\n"), ("engine/b/src/b.cpp", 'g(t.get("Max_Speed"));\n')],
        "two readers": [("engine/a/src/a.cpp", 'f(t.get("Max_Speed"));\n'),
                        ("engine/b/src/b.cpp", '// ledger: consumes GameObjectType.Max_Speed\nfloat s = t.speed;\n')],
        "removed": [("engine/a/src/a.cpp", "int y = 0;\n"), ("engine/b/src/b.cpp", "int x = 0;\n")],
    }
    docs = {"MOVEMENT.md": "`Max_Speed` and `Mass`", "A_RE_QUESTIONS.md": "`Max_Speed`"}

    def scan(src, pages, committed=None):
        cons, ver, probs = gen.find_consumers(rows, sources=src)
        states = gen.compute_states(rows, cons, ver)
        ledger = gen.assemble(rows, cons, states, gen.spec_index(pages), {"max_speed": 3}, committed or {})
        return gen.render_inc(ledger), gen.render_md(ledger), cons, probs

    out = {name: scan(src, docs) for name, src in trees.items()}
    if any(o[3] for o in out.values()):
        print("selftest: move-only trees gave annotation problems", [o[3] for o in out.values()])
        bad += 1
    seen = {name: sorted(o[2].get(key, ())) for name, o in out.items()}
    if seen != {"before": ["engine/a/src/a.cpp"], "moved": ["engine/b/src/b.cpp"],
                "two readers": ["engine/a/src/a.cpp", "engine/b/src/b.cpp"], "removed": []}:
        print("selftest: move-only scan did not see the reads", seen)
        bad += 1
    for name in ("moved", "two readers"):
        if out[name][0] != out["before"][0]:
            print(f"selftest: tag_ledger.inc changed when the read was {name}")
            bad += 1
    if out["two readers"][1] == out["before"][1]:
        print("selftest: the human view lost the consumer count")
        bad += 1
    if out["removed"][0] == out["before"][0]:
        print("selftest: tag_ledger.inc did not change when the only read was removed (consumed -> stored)")
        bad += 1
    # Sticky spec: the committed page stays while it names the tag; a page that sorts first does not take the row.
    committed = gen.parse_inc(out["before"][0])
    if committed.get(key, {}).get("spec") != "docs/re/MOVEMENT.md":
        print("selftest: spec of the move-only ledger", committed.get(key))
        bad += 1
    newer = dict(docs, **{"AAA_NEW.md": "`Max_Speed`"})
    if scan(trees["before"], newer, committed)[0] != out["before"][0]:
        print("selftest: a new docs/re page that sorts first rewrote a row's spec")
        bad += 1
    if gen.parse_inc(scan(trees["before"], newer)[0])[key]["spec"] != "docs/re/AAA_NEW.md":  # doc-ref-ok
        print("selftest: an unpinned row does not take the first page")
        bad += 1
    if (gen.pick_spec(["docs/re/A.md", "docs/re/B.md"], "docs/re/B.md"), gen.pick_spec(["docs/re/A.md"], "docs/re/B.md"),  # doc-ref-ok
            gen.pick_spec([], "docs/re/B.md")) != ("docs/re/B.md", "docs/re/A.md", ""):  # doc-ref-ok
        print("selftest: pick_spec")
        bad += 1
    # parse_inc reads both row shapes (the nine-column one written before ref1 t01) and C escapes.
    old_row = '{"Faction", "Fleet_Icon_Name", 0x17, LedgerState::Stored, 0, "", "docs/re/X.md \\"Q\\"", 4, 1},\n'  # doc-ref-ok
    new_row = '{"Faction", "Fleet_Icon_Name", 0x17, LedgerState::Stored, "docs/re/X.md \\"Q\\"", 4, 1},\n'  # doc-ref-ok
    want = {"class": "Faction", "tag": "Fleet_Icon_Name", "code": 0x17, "state": "stored", "spec": 'docs/re/X.md "Q"',  # doc-ref-ok
            "base_uses": 4, "tier": 1}
    for text in (old_row, new_row):
        if gen.parse_inc(text).get(("Faction", "fleet_icon_name")) != want:
            print("selftest: parse_inc", gen.parse_inc(text))
            bad += 1
    return bad


def selftest_bindings(gen):
    lines = r"""
constexpr const char* TYPE = "Fleet";
// [inferred]
int test(Call& c) {
    return c.bridge->is_enemy();
}
{G, "", "Global", test}, {M, "Player", "Literal", test},
{M, TYPE, "Constant", test},
#define REGISTER(K) \
    {M, K, "First", test}, \
    {M, K, "Second", test}
REGISTER("Ship")
REGISTER("Unit")
{M, UNKNOWN, "Unresolved", test}
""".splitlines()
    sources = {"fixture.cpp": lines}
    entries = {"fixture.cpp": list(gen.registrations(lines))}
    sites, unresolved, claimed = gen.inferred_sites(sources, entries)
    reads = gen.binding_hook_reads(sources, entries)
    keys = ["Global", "Player.Literal", "Fleet.Constant", "Ship.First", "Unit.First", "Ship.Second", "Unit.Second"]
    if list(sites) != keys or claimed != set(keys) or unresolved != {"Unresolved": "fixture.cpp:3"}:
        print("selftest: registration provenance", sites, unresolved, claimed)
        return 1
    if list(reads) != keys or any(hooks != ["ObjectBridge.is_enemy"] for hooks in reads.values()):
        print("selftest: registration hooks", reads)
        return 1
    # Split bindings register in one source and implement in another. Other families can reuse the name.
    header = '#include "bind_fixture_internal.hpp"'
    split = {"bind_fixture.cpp": [header, '{G, "", "Global", test}'],
             "bind_fixture_topic.cpp": [header, "// [inferred]", "int test(Call& c) { return 0; }"],
             "other.cpp": ['{G, "", "Other", test}', "int test(Call& c) { return 1; }"]}
    sites, _, _ = gen.inferred_sites(split, {f: list(gen.registrations(src)) for f, src in split.items()})
    if sites != {"Global": "bind_fixture_topic.cpp:2"}:
        print("selftest: split registration provenance", sites)
        return 1
    return selftest_binding_args(gen)


def selftest_binding_args(gen):
    """The call-shape columns: count guards (also through a Call& helper with a literal count, and on exclusive mode
    branches), the highest argument read, and whether a value is returned."""
    lines = r"""
bool need(Call& c, const char* who, int n) {
    if (c.nargs != n) {
        c.script_error_stop("%s", who);
        return false;
    }
    return true;
}
int exact(Call& c) { if (!need(c, "X", 2)) return 0; return push_num(c, c.number(2)); }
int range(Call& k) {
    if (k.nargs < 1 || k.nargs > 3 || !k.is_string(1)) return k.script_error_stop("bad");
    if (k.nargs == 2) return 0;
    k.vm->log(k.string(1));
    return 0;
}
int modes(Call& c) {
    if (galactic(c)) {
        if (c.nargs != 1) return c.script_error_stop("one");
        return 0;
    }
    if (c.nargs != 2) return c.script_warning("two");
    return 1;
}
int loop(Call& c) { for (int i = 1; i <= c.nargs; ++i) use(c, i); return exact(c); }
""".splitlines()
    funcs = gen.call_functions({"f.cpp": lines})
    got = {name: gen.count_shape(funcs, "f.cpp", name) for name in ("exact", "range", "modes", "loop")}
    got = {k: (gen.args_range(v[0]), v[1], v[2]) for k, v in got.items()}
    want = {"exact": ((2, 2), 2, True), "range": ((1, 3), 1, False), "modes": ((1, 2), 0, True),
            "loop": ((2, 2), gen.ARGS_ANY, True)}
    if got != want:
        print("selftest: binding call shapes", got)
        return 1
    copies = gen.call_functions({"a.cpp": ["int push_num(Call& c, double d) { return 1; }"],
                                 "b.cpp": ["int push_num(Call& c, double d) { return 1; }"],
                                 "c.cpp": ["int get(Call& c) { if (c.nargs != 1) return c.script_error_stop(\"x\"); return push_num(c, c.number(1)); }"]})
    if gen.count_shape(copies, "c.cpp", "get") != ({n for n in range(gen.ARGS_PROBE) if n != 1}, 1, True):
        print("selftest: file-local helper copies", gen.count_shape(copies, "c.cpp", "get"))
        return 1
    retail = [gen.retail_args(["X -- invalid number of parameters. Expected 2, got %d."]),
              gen.retail_args(["X - Invalid number of parameters - expected 1 or 2, got %d.", "X -- Expected float parameter 3"]),
              gen.retail_args(["X -- invalid number of parameters. Expected at least 3, got %d."]),
              gen.retail_args(["X -- Invalid number of parameters: %d should be 4."]),
              gen.retail_args(["X -- invalid type for parameter 1. Expected string."])]
    if retail != [(2, 2), (1, 2), (3, gen.ARGS_ANY), (4, 4), None]:
        print("selftest: retail argument counts", retail)
        return 1
    return 0


def selftest(gen):
    bad = selftest_bindings(load(GEN_BINDINGS, "gen_bindings"))
    lits, comments, code = gen.scan_source('x = get("Max_Speed"); // "Mass" in a comment\n/* "Tactical_Health" */ R"(\"Damage\")";\n'
                                           "// ledger: consumes GameObjectType.Mass\ny = c.mass;\n")
    names = [s for _, s in lits]
    if names != ["Max_Speed"]:
        print("selftest: literals", names)
        bad += 1
    if not any("ledger: consumes" in c for _, c in comments) or 4 not in code:
        print("selftest: comments / code lines", comments, sorted(code))
        bad += 1
    old = {("GameObjectType", "mass"): {"state": "consumed"}}
    reg = gen.regressions(old, [{"class": "GameObjectType", "tag": "Mass", "state": "stored"}], set())
    if len(reg) != 1:
        print("selftest: regression not found", reg)
        bad += 1
    if gen.regressions(old, [{"class": "GameObjectType", "tag": "Mass", "state": "stored"}], {"gameobjecttype.mass"}):
        print("selftest: --allow-regress ignored")
        bad += 1
    bad += selftest_move_only(gen)
    # RETAIL_UNUSED (mcx4): a listed row nothing reads becomes retail_unused; a read one, an unknown row or a citation
    # that is no docs/re page naming the tag is an error.
    rows = [("GameConstants", "Progressive_Taxation", 0), ("GameConstants", "Income_Redistribution", 0)]
    page = "docs/re/GALACTIC_ECONOMY.md"
    st = gen.compute_states(rows, {}, {}, {("GameConstants", "progressive_taxation"): page})
    if st.get(("GameConstants", "progressive_taxation")) != "retail_unused" or \
            st.get(("GameConstants", "income_redistribution")) != "stored":
        print("selftest: retail_unused state", st)
        bad += 1
    if gen.retail_unused_problems(rows, {}, {("GameConstants", "Progressive_Taxation"): page + " Q2.2"}):
        print("selftest: a good RETAIL_UNUSED entry was refused")
        bad += 1
    probs = gen.retail_unused_problems(rows, {("GameConstants", "income_redistribution"): {"engine/x.cpp"}}, {
        ("GameConstants", "Income_Redistribution"): page,
        ("GameConstants", "No_Such_Tag"): page,
        ("GameConstants", "Progressive_Taxation"): "docs/re/NO_SUCH_PAGE.md",  # doc-ref-ok
    })
    if len(probs) != 3:
        print("selftest: RETAIL_UNUSED problems", probs)
        bad += 1
    # OUT_OF_SCOPE: a listed row nothing reads becomes out_of_scope; a read row, an unknown row, a row also
    # in RETAIL_UNUSED, a reason not in SCOPE_REASONS or one the record does not label is an error.
    record = "## " + gen.SCOPE_SECTION + " (Gabriel)\n- **multiplayer**: x\n## Next\n- **debug keys**: y\n"
    scope = {("GameConstants", "Income_Redistribution"): "multiplayer"}
    st = gen.compute_states(rows, {}, {}, {}, scope)
    if st.get(("GameConstants", "income_redistribution")) != "out_of_scope":
        print("selftest: out_of_scope state", st)
        bad += 1
    if gen.out_of_scope_problems(rows, {}, scope, {}, record):
        print("selftest: a good OUT_OF_SCOPE entry was refused")
        bad += 1
    probs = gen.out_of_scope_problems(rows, {("GameConstants", "income_redistribution"): {"engine/x.cpp"}}, {
        ("GameConstants", "Income_Redistribution"): "multiplayer",
        ("GameConstants", "No_Such_Tag"): "multiplayer",
        ("GameConstants", "Progressive_Taxation"): "debug keys",
    }, {("GameConstants", "Progressive_Taxation"): page}, record)
    if len(probs) != 4:  # read; no row; also retail-unused; "debug keys" labelled only outside the section
        print("selftest: OUT_OF_SCOPE problems", probs)
        bad += 1
    if len(gen.out_of_scope_problems(rows, {}, scope, {}, "no section\n")) != 1:
        print("selftest: a missing scope section was not reported")
        bad += 1
    # MISFILED (mcx4): a listed row nothing reads becomes misfiled; a read row, an unknown row, a row also settled
    # elsewhere, a page that does not name Class.Tag and a reader without the literal are errors.
    mis = {("GameConstants", "Income_Redistribution"): ("x", "engine/a.cpp")}
    seg_page = "GameConstants.Income_Redistribution GameConstants.Progressive_Taxation"
    files = {"engine/a.cpp": 'get("Income_Redistribution")', "engine/b.cpp": "nothing"}
    st = gen.compute_states(rows, {}, {}, {}, {}, mis)
    if st.get(("GameConstants", "income_redistribution")) != "misfiled":
        print("selftest: misfiled state", st)
        bad += 1
    if gen.misfiled_problems(rows, {}, mis, frozenset(), seg_page, files.get):
        print("selftest: a good MISFILED entry was refused")
        bad += 1
    probs = gen.misfiled_problems(rows, {("GameConstants", "income_redistribution"): {"engine/x.cpp"}}, {
        ("GameConstants", "Income_Redistribution"): ("x", "engine/a.cpp"),   # read under its class
        ("GameConstants", "No_Such_Tag"): ("x", "engine/a.cpp"),            # no row
        ("GameConstants", "Progressive_Taxation"): ("x", "engine/b.cpp"),   # settled elsewhere; reader lacks the literal
    }, frozenset({("GameConstants", "progressive_taxation")}), seg_page, files.get)
    if len(probs) != 4:
        print("selftest: MISFILED problems", probs)
        bad += 1
    if len(gen.misfiled_problems(rows, {}, {("GameConstants", "Income_Redistribution"): ("x", "engine/none.cpp")},
                                 frozenset(), "", files.get)) != 2:  # page does not name it; reader missing
        print("selftest: MISFILED page / reader problems not reported")
        bad += 1
    for (cls, tag), want in {("Campaign", "Special_Case_Production"): "named", ("GameConstants", "Message_Of_The_Day_URL"):
                             "scope", ("Faction", "SFXEvent_Player_Taunt"): "scope", ("Decal", "Category"): "render",
                             ("GameObjectType", "SFXEvent_Attack_Hardpoint"): "audio", ("GameObjectType", "Is_Escort"):
                             "tactical", ("CommandBarComponent", "Stackable"): "ui",
                             ("GameObjectType", "Override_Bounty_MP"): "galactic", ("Campaign", "Is_Multiplayer"): "ui",
                             ("HardwareConfiguration", "CPUSpeed"): "scope"}.items():
        if gap_group(cls, tag) != want:
            print(f"selftest: {cls}.{tag} in gap group {gap_group(cls, tag)}, want {want}")
            bad += 1
    print("selftest:", "ok" if not bad else f"{bad} failed")
    return 1 if bad else 0


def main(argv):
    gen = load(GEN_TAGS, "gen_tag_ledger")
    if "--selftest" in argv:
        return selftest(gen)
    if "--gaps" in argv:
        group = None
        if "--group" in argv:
            k = argv.index("--group") + 1
            if k >= len(argv) or argv[k].startswith("--"):
                print("tag ledger: --group needs a group name (" + ", ".join(g for g, _ in GAP_GROUPS) + ")")
                return 2
            group = argv[k]
        return gaps(gen, group, "--counts" in argv)
    rc = check_tags(gen)
    rc_b = check_bindings(load(GEN_BINDINGS, "gen_bindings"))
    return max(rc, rc_b)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
