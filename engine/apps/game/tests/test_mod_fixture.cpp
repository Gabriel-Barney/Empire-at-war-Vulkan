// alamo_game_mod_fixture_tests: the synthetic mod of testdata/mod_fixture (README there) loaded through the real
// MODPATH= route - load_game_data -> vfs::parse_command_line (relative to the FoC folder) -> the VFS mod layer - with no
// game data. Checks the load report summary (mod_check.hpp, docs/MODS.md "Load report (alamo.mod_report)") with and without the mod, and that the
// mod's faction, unit, planet, campaign and Lua override reach the loaded data. Two more fixture mods cover the report's
// findings: FixtureChecks (unknown tags in the non-object databases; a main chunk that fails only for want of
// session state and one that really fails, t12) and FixtureSub (a submod of FixtureMod, t16; fake Steam library under
// testdata/mod_fixture/steamlib). Read only: nothing is written anywhere.
//   alamo_game_mod_fixture_tests <testdata/mod_fixture>
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "alamo/core/ascii.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/mod_check.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using alamo::game::ModCheckReport;

using ::alamo::test::g_fail;

namespace {

const alamo::game::ModFolderStats* folder(const ModCheckReport& r, const std::string& name) {
    for (const auto& f : r.mod_folders)
        if (f.folder == name) return &f;
    return nullptr;
}

bool contains(const std::string& text, const std::string& needle) { return text.find(needle) != std::string::npos; }
bool icontains(const std::string& text, const std::string& needle) {
    return contains(alamo::ascii_lower(text), alamo::ascii_lower(needle));
}

// What every clean load of the fixture shares: no errors, nothing missing, no unknown tags, every script compiles and
// every entry script's main chunk runs without an error.
void check_clean(const ModCheckReport& r) {
    CHECK(r.loaded);
    CHECK(r.error_count() == 0);
    CHECK(r.check_errors.empty());
    for (const auto& s : r.stages) CHECK(s.ok);
    CHECK(r.campaigns_without_planets.empty());
    CHECK(r.campaign_warnings.empty());
    CHECK(r.missing_files.empty());
    CHECK(r.unknown_xml_tags.empty());
    CHECK(r.lua_errors.empty());
    CHECK(r.lua_run_errors.empty());
    CHECK(r.lua_session_errors.empty());
    CHECK(r.submod.missing == 0 && !r.submod.likely && r.submod.parents.empty());
    if (g_fail) std::fputs(alamo::game::format_mod_report(r, true).c_str(), stdout);
}

void test_base(const std::string& foc) {
    const ModCheckReport r = alamo::game::check_mod_data(foc, {});
    check_clean(r);
    CHECK(r.mod_dirs.empty() && r.mod_folders.empty());
    CHECK(r.counts.factions == 2);
    CHECK(r.counts.planets == 2);
    CHECK(r.counts.object_types == 3);
    CHECK(r.counts.campaigns == 1);
    CHECK(r.lua_scripts == 2);
    CHECK(r.lua_run == 1);  // Base_Story; FixtureLib is a Library script (reached through require)
    const std::string js = alamo::game::format_mod_report_json(r);
    CHECK(contains(js, "\"result\": \"ok\""));
    CHECK(contains(js, "\"mod_dirs\": []"));
}

void test_mod(const std::string& foc) {
    // Retail spelling: relative to the FoC folder, either separator.
    for (const char* arg : {"MODPATH=Mods\\FixtureMod", "MODPATH=Mods/FixtureMod"}) {
        const ModCheckReport r = alamo::game::check_mod_data(foc, {arg});
        check_clean(r);
        CHECK(r.args == std::vector<std::string>{arg});
        CHECK(r.mod_dirs.size() == 1);
        CHECK(r.mod_dirs.size() == 1 && contains(r.mod_dirs[0], "FixtureMod"));
        CHECK(r.counts.factions == 3);      // + Mod_Alliance
        CHECK(r.counts.planets == 3);       // + Mod_Prime
        CHECK(r.counts.object_types == 6);  // + Mod_Prime, Mod_Corvette, Mod_Unfielded_Frigate
        CHECK(r.counts.campaigns == 2);     // + Mod_GC
        CHECK(r.campaigns_checked == 2);
        CHECK(r.lua_scripts == 3);          // FixtureLib once (the mod's copy), Base_Story, Mod_Story
        CHECK(r.lua_run == 2);              // the two story scripts (each requires FixtureLib)
        const auto* xml = folder(r, "XML");
        CHECK(xml && xml->added == 3 && xml->overrides == 3);  // Mod*.xml new; the three list files replaced
        const auto* scripts = folder(r, "SCRIPTS");
        CHECK(scripts && scripts->added == 1 && scripts->overrides == 1);  // Mod_Story new; FixtureLib replaced
        const auto* art = folder(r, "ART");
        CHECK(art && art->added == 1 && art->overrides == 0);
        CHECK(r.mod_folders.size() == 3);

        // The machine-readable summary.
        const std::string js = alamo::game::format_mod_report_json(r);
        CHECK(contains(js, "\"schema\": \"alamo.mod_report\""));
        CHECK(contains(js, "\"version\": 5"));
        CHECK(!contains(js, "\"vfs_warnings\""));  // version 5 drops files.vfs_warnings (the issues hold them)
        // every distinct loader diagnostic is a loader_diagnostic issue with its step; a line naming a file
        // that no layer has (the fixture's missing enum files) carries no layer.
        size_t loader = 0, unplaced = 0;
        for (const alamo::CompatIssue& i : r.issues.issues()) {
            if (i.kind != alamo::IssueKind::LoaderDiagnostic) continue;
            ++loader;
            CHECK(i.detail.rfind("loader step ", 0) == 0 && i.severity == alamo::IssueSeverity::Warning);
            if (contains(i.subject, "not found") && !i.source.empty()) unplaced += i.layer == alamo::kNoLayer ? 1u : 0u;
        }
        std::vector<std::string> distinct = r.diagnostics;
        std::sort(distinct.begin(), distinct.end());
        distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
        CHECK(loader == distinct.size() && loader > 0 && unplaced > 0);
        CHECK(contains(js, "\"kind\": \"loader_diagnostic\""));
        // the version 4 keys are there (FixtureChecks' story and binding findings: test_compat_checks).
        for (const char* k : {"\"honour_gaps\":", "\"retail_equivalent\":", "\"bindings\":", "\"story\":", "\"token_coverage\":",
                              "\"limits\":", "\"grade\":"})
            CHECK(contains(js, k));
        CHECK(r.grade.grade == "G1");
        // ModObjects.xml sets Walker_Acceleration_Magic_Number (a stored tag, ledger; #733 made Shield_Sub_Mesh consumed; mcx4 marked Size_Value retail-unused;
        // #687 marked Ignore_For_Reoptimization retail-unused, so it is no gap now): an honour gap from the mod's file that blocks G3's
        // static part; Fires_Forward = No is the default, so it is no gap.
        const auto gap = std::find_if(r.honour_gaps.begin(), r.honour_gaps.end(),
                                      [](const alamo::game::HonourGap& g) { return g.cls == "GameObjectType" && g.tag == "Walker_Acceleration_Magic_Number"; });
        CHECK(gap != r.honour_gaps.end() && gap->in_mod && gap->uses == 1 && gap->state == "stored");
        CHECK(gap != r.honour_gaps.end() && icontains(gap->first_file, "ModObjects.xml"));
        CHECK(std::none_of(r.honour_gaps.begin(), r.honour_gaps.end(),
                           [](const alamo::game::HonourGap& g) { return g.tag == "Fires_Forward" || g.tag == "Ignore_For_Reoptimization"; }));
        CHECK(!r.grade.g3_static && !r.grade.blocking.empty());
        CHECK(r.issues.find(alamo::IssueKind::HonourGap, "GameObjectType.Walker_Acceleration_Magic_Number", gap != r.honour_gaps.end() ? gap->first_file : "") != nullptr);
        // the audit's quirk comments (docs/MODS.md "Audit"): the two the mod's files carry, not its plain comment, not its
        // API doc comment (Mod_Story.lua's EmmyLua annotations) and not the base game's.
        CHECK(r.audit.ran && r.audit.quirk_comments.size() == 2);
        if (r.audit.quirk_comments.size() == 2) {
            const auto& in_lua = r.audit.quirk_comments[0];
            const auto& in_xml = r.audit.quirk_comments[1];
            CHECK(icontains(in_lua.file, "Mod_Story.lua") && in_lua.line == 2 && in_lua.kind == "constraint" && in_lua.phrase == "must be");
            CHECK(icontains(in_xml.file, "ModObjects.xml") && in_xml.line == 7 && in_xml.kind == "workaround");
        }
        CHECK(contains(js, "\"audit\": {") && contains(js, "\"kind\": \"workaround\""));
        // the value census: the one tag the base game never sets (Ignore_For_Reoptimization is retail-unused, Fires_Forward
        // its default, and a tag the base sets once has no range).
        CHECK(r.audit.value_census.size() == 1 && r.audit.value_census[0].tag == "Walker_Acceleration_Magic_Number" &&
              r.audit.value_census[0].kind == "base_unused" && icontains(r.audit.value_census[0].file, "ModObjects.xml"));
        // the ledger tags the mod's own files set (audit.tags_set, the reader-site family's input): Mod_Corvette's, citing
        // the mod's file; not Fires_Forward = No, the default.
        const auto set = [&](const char* tag) {
            return std::find_if(r.audit.tags_set.begin(), r.audit.tags_set.end(),
                                [&](const alamo::game::TagSet& t) { return t.cls == "GameObjectType" && t.tag == tag; });
        };
        for (const char* tag : {"Tactical_Health", "Build_Cost_Credits", "Walker_Acceleration_Magic_Number", "Ignore_For_Reoptimization"}) {
            const auto it = set(tag);
            CHECK(it != r.audit.tags_set.end() && icontains(it->first_file, "ModObjects.xml"));
        }
        CHECK(set("Tactical_Health") != r.audit.tags_set.end() && set("Tactical_Health")->uses == 2);  // the base frigate's too
        CHECK(set("Walker_Acceleration_Magic_Number") != r.audit.tags_set.end() && set("Walker_Acceleration_Magic_Number")->state == "stored");
        CHECK(set("Fires_Forward") == r.audit.tags_set.end());
        CHECK(contains(js, "\"tags_set\": ["));
        // the run inventory (audit.run_inventory, the run coverage family's input): the mod's scripts with their functions
        // and code lines, its unit types, not the base game's.
        const alamo::game::RunInventory& inv = r.audit.inventory;
        CHECK(inv.ran && inv.scripts.size() == 2);  // FixtureLib (the mod's copy), Mod_Story
        const auto lib = std::find_if(inv.scripts.begin(), inv.scripts.end(),
                                      [](const alamo::game::InventoryScript& s) { return icontains(s.file, "FixtureLib.lua"); });
        CHECK(lib != inv.scripts.end() && lib->functions.size() == 3);
        if (lib != inv.scripts.end() && lib->functions.size() == 3) {
            CHECK(lib->functions[0].line == 0 && lib->functions[0].name == "(main chunk)");
            CHECK(lib->functions[1].line == 5 && lib->functions[1].name == "Fixture_Lib_Reached");
            CHECK(lib->functions[2].line == 9 && lib->functions[2].name == "Fixture_Lib_Never_Called");
            CHECK((lib->functions[2].lines == std::vector<uint32_t>{10, 11}));
        }
        std::vector<std::string> unit_types;
        for (const alamo::game::InventoryType& t : inv.types) unit_types.push_back(t.name);
        CHECK((unit_types == std::vector<std::string>{"Mod_Corvette", "Mod_Unfielded_Frigate"}));
        CHECK(contains(js, "\"run_inventory\": {") && contains(js, "\"name\": \"Fixture_Lib_Never_Called\""));
        CHECK(contains(js, "\"result\": \"ok\""));
        CHECK(contains(js, "\"errors\": 0"));
        CHECK(contains(js, "\"added\": 5"));
        CHECK(contains(js, "\"replaced\": 4"));
        CHECK(contains(js, "\"factions\": 3"));
        CHECK(contains(js, "\"object_types\": 6"));
        CHECK(contains(js, "\"missing_files\": []"));
        CHECK(contains(js, "\"unknown_xml_tags\": []"));
        CHECK(contains(js, "\"compile_errors\": []"));
        CHECK(contains(js, "\"run_errors\": []"));
        CHECK(contains(js, "\"session_errors\": []"));
        CHECK(contains(js, "\"unused_scripts\": []"));  // modc t24
        CHECK(contains(js, "\"shaders\": {"));           // the fixture ships no effect
        CHECK(r.shaders.checked && r.shaders.effects == 0 && r.shaders.issues.empty());
        CHECK(contains(js, "\"likely\": false"));
        CHECK(contains(js, "\"chunks_run\": 2"));
        if (g_fail) std::fputs(js.c_str(), stdout);
    }

    // The mod's content in the loaded data itself.
    alamo::game::GameData d;
    std::string err;
    CHECK(alamo::game::load_game_data(foc, {"MODPATH=Mods\\FixtureMod"}, d, &err));
    bool faction = false;
    for (const auto& f : d.rules.factions) faction |= alamo::iequals(f.name, "Mod_Alliance");
    CHECK(faction);
    CHECK(d.raw.find("Mod_Corvette") != alamo::objects::kNone);
    CHECK(d.raw.find("Mod_Prime") != alamo::objects::kNone);
    std::vector<uint8_t> lib;
    CHECK(d.files->read("Data\\Scripts\\Library\\FixtureLib.lua", lib));
    CHECK(std::string(lib.begin(), lib.end()).find("Fixture_Lib_Version = 2") != std::string::npos);

    // A MODPATH that names no folder: nothing mounted, the base still loads, a VFS warning.
    const ModCheckReport none = alamo::game::check_mod_data(foc, {"MODPATH=Mods\\NoSuchMod"});
    CHECK(none.loaded && none.error_count() == 0 && none.counts.factions == 2);
    bool warned = false;
    for (const auto& w : none.vfs_warnings) warned |= contains(w, "no Data folder");
    CHECK(warned);
    // the same finding is a CompatIssue on the mod's layer (search position 0), listed in the JSON's issues,
    // and it changes no grade.
    const alamo::CompatIssue* nd = nullptr;
    for (const alamo::CompatIssue& i : none.issues.issues())
        if (i.kind == alamo::IssueKind::MissingFile && contains(i.detail, "no Data folder")) nd = &i;
    CHECK(nd && nd->layer == 0);
    const std::string njs = alamo::game::format_mod_report_json(none);
    CHECK(contains(njs, "\"issues\": [") && contains(njs, "\"kind\": \"missing_file\"") && contains(njs, "\"layer\": 0"));
    CHECK(none.grade.blocking.empty());
}

const alamo::game::UnknownXmlTag* unknown_tag(const ModCheckReport& r, const std::string& database, const std::string& tag) {
    for (const auto& t : r.unknown_xml_tags)
        if (t.database == database && t.tag == tag) return &t;
    return nullptr;
}

// FixtureChecks.
void test_checks(const std::string& foc) {
    const ModCheckReport r = alamo::game::check_mod_data(foc, {"MODPATH=Mods\\FixtureChecks"});
    CHECK(r.loaded && r.error_count() == 0);
    CHECK(r.missing_files.empty());
    CHECK(r.submod.missing == 0 && !r.submod.likely);
    // A campaign with no Locations next to ones with planets: a menu entry (retail lists it), a warning.
    CHECK(r.campaigns_checked == 3);
    CHECK(r.campaigns_without_planets == std::vector<std::string>{"Checks_Menu_Header"});
    CHECK(!r.no_startable_campaign());

    // t15: one unread tag per database, each in the mod; the tags the original's tables or the port's loaders read are
    // not listed (Is_Playable, Locations, Damage_Types, Ships_Per_Stack, Files, Volume_Percent).
    CHECK(r.unknown_xml_tags.size() == 4);
    const auto* faction = unknown_tag(r, "factions", "Checks_Unread_Faction_Tag");
    CHECK(faction && faction->in_mod && faction->occurrences == 1 && faction->types == 1);
    CHECK(faction && contains(faction->first_file, "ChecksFactions.xml"));
    const auto* campaign = unknown_tag(r, "campaigns", "Checks_Unread_Campaign_Tag");
    CHECK(campaign && campaign->in_mod && campaign->occurrences == 1);
    const auto* constant = unknown_tag(r, "game constants", "Checks_Unread_Constant");
    CHECK(constant && constant->in_mod && constant->types == 1);
    const auto* speech = unknown_tag(r, "speech events", "Checks_Unread_Speech_Tag");
    CHECK(speech && speech->in_mod && speech->occurrences == 2 && speech->types == 2);
    CHECK(!r.unknown_xml_tags.empty() && r.unknown_xml_tags.front().tag == "Checks_Unread_Speech_Tag");  // most uses first

    // t12: Checks_Session reads CHECKS_MOD_ID, which Checks_Scoring sets only in Base_Definitions (session state);
    // Checks_Broken reads a key no script sets.
    CHECK(r.lua_run == 4);  // Base_Story, Checks_Broken, Checks_Session, Checks_Scoring
    CHECK(r.lua_run_errors.size() == 1);
    CHECK(r.lua_run_errors.size() == 1 && contains(r.lua_run_errors[0].path, "CHECKS_BROKEN.LUA"));
    CHECK(r.lua_run_errors.size() == 1 && r.lua_run_errors[0].global_value.empty());
    CHECK(r.lua_session_errors.size() == 1);
    if (r.lua_session_errors.size() == 1) {
        const alamo::game::LuaIssue& e = r.lua_session_errors[0];
        CHECK(contains(e.path, "CHECKS_SESSION.LUA") && e.in_mod);
        CHECK(e.global_value == "CHECKS_MOD_ID");
        CHECK(contains(e.set_by, "MISCELLANEOUS\\CHECKS_SCORING.LUA"));
    }
    // Session-dependent errors are not counted as warnings.
    CHECK(r.warning_count() == r.vfs_warnings.size() + r.diagnostics.size() + r.campaigns_without_planets.size() +
                                   r.campaign_warning_count + r.unknown_xml_tags.size() + r.lua_run_errors.size());

    const std::string text = alamo::game::format_mod_report(r);
    CHECK(contains(text, "1 more fail only for session state"));
    CHECK(contains(text, "GlobalValue \"CHECKS_MOD_ID\" (set by DATA\\SCRIPTS\\MISCELLANEOUS\\CHECKS_SCORING.LUA): 1 scripts"));
    CHECK(contains(text, "speech events"));
    const std::string js = alamo::game::format_mod_report_json(r);
    CHECK(contains(js, "\"database\": \"factions\""));
    CHECK(contains(js, "\"global_value\": \"CHECKS_MOD_ID\""));
    CHECK(contains(js, "\"set_by\": \"DATA\\\\SCRIPTS\\\\MISCELLANEOUS\\\\CHECKS_SCORING.LUA\""));
    if (g_fail) std::fputs(text.c_str(), stdout);

    // Each check has its own GlobalValue store (not the process-wide one): a second check finds the same.
    const ModCheckReport again = alamo::game::check_mod_data(foc, {"MODPATH=Mods\\FixtureChecks"});
    CHECK(again.lua_run_errors.size() == 1 && again.lua_session_errors.size() == 1);
}

const alamo::game::RetailEquivalentFinding* retail_eq(const ModCheckReport& r, const std::string& kind, const std::string& subject) {
    for (const auto& f : r.retail_equivalent)
        if (f.kind == kind && f.subject == subject) return &f;
    return nullptr;
}

// the report version 4 findings of FixtureChecks - ChecksStory.xml (a reward the port lacks, an event type it
// dispatches partly, a reward retail does not know, a commented-out event) and Checks_Scoring.lua (a call to a binding
// whose effect the port partly guessed).
void test_compat_checks(const std::string& foc) {
    const ModCheckReport r = alamo::game::check_mod_data(foc, {"MODPATH=Mods\\FixtureChecks"});
    CHECK(r.loaded && r.error_count() == 0);
    CHECK(r.story.files == 1);
    CHECK(r.story.rewards_used == 2 && r.story.events_used == 2);  // the commented-out event is not counted
    // SWITCH_SIDES is implemented now (the story ledger has no missing reward left).
    CHECK(r.story.rewards_missing.empty());
    // WIN/LOSE_BATTLES' Param3 composition is retail's now (the orbit record): no event type is partial any more.
    CHECK(r.story.events_partial.empty());
    const auto* unknown = retail_eq(r, "unknown_reward", "CHECKS_NO_SUCH_REWARD");
    CHECK(unknown && unknown->in_mod);
    CHECK(retail_eq(r, "unread_tag", "factions: Checks_Unread_Faction_Tag") != nullptr);  // retail ignores it too

    const auto bg = std::find_if(r.binding_gaps.begin(), r.binding_gaps.end(),
                                 // StringCompare and EvaluateTypeList are Full now; Get_AI_Power_Vs_Unit is still Partial.
                                 [](const alamo::game::BindingGapCall& b) { return b.name == "GameObjectWrapper.Get_AI_Power_Vs_Unit"; });
    CHECK(bg != r.binding_gaps.end());
    if (bg != r.binding_gaps.end()) {
        CHECK(bg->effect == "partial" && bg->call_sites == 1 && bg->in_mod);
        CHECK(icontains(bg->first_script, "Checks_Scoring.lua"));  // the mod's file, not a base one
    }

    // Each finding from the mod's files is an issue record with the mod's layer, and blocks G3's static part.
    CHECK(r.issues.count(alamo::IssueKind::RewardMissing) == 0);
    CHECK(r.issues.count(alamo::IssueKind::BindingUnconsumed) >= 1);
    CHECK(r.issues.count(alamo::IssueKind::RetailEquivalent) == r.retail_equivalent.size());
    CHECK(r.grade.grade == "G1" && !r.grade.g3_static);
    const std::string js = alamo::game::format_mod_report_json(r);
    CHECK(contains(js, "\"CHECKS_NO_SUCH_REWARD\""));
    // the audit's call shapes (docs/MODS.md "Audit"): Checks_Scoring.lua's extra argument, the tested value retail's
    // Event_Object_In_Range returns and the port's does not, and the returned value of the port's Stop that retail's
    // lacks; not Game_Message's indexed nothing (retail returns nothing either).
    const alamo::game::CallShapes& shapes = r.audit.call_shapes;
    CHECK(shapes.ran && shapes.scripts == 3 && shapes.findings.size() == 3);
    if (shapes.findings.size() == 3) {
        const auto& extra = shapes.findings[0];
        const auto& nothing = shapes.findings[1];
        const auto& more = shapes.findings[2];
        CHECK(icontains(extra.file, "Checks_Scoring.lua") && extra.line == 17 && extra.kind == "rejected");
        CHECK(extra.binding == "Add_Objective" && extra.args == 3 && extra.retail == "rejects" && extra.use == "dropped");
        CHECK(nothing.file == extra.file && nothing.line == 19 && nothing.kind == "no_result" && nothing.retail == "returns");
        CHECK(nothing.binding == "GameObjectWrapper.Event_Object_In_Range" && nothing.use == "used");
        CHECK(more.line == 20 && more.kind == "extra_result" && more.binding == "GameObjectWrapper.Stop" && more.retail == "none");
    }
    for (const auto& f : shapes.findings) std::printf("  call shape: %s(%u) %s %s\n", f.file.c_str(), f.line, f.kind.c_str(), f.text.c_str());
    CHECK(contains(js, "\"call_shapes\": {") && contains(js, "\"kind\": \"no_result\""));
    if (g_fail) std::fputs(js.c_str(), stdout);

    // compat off: none of the version 4 lists.
    alamo::game::ModCheckOptions off;
    off.compat = false;
    const ModCheckReport quiet = alamo::game::check_mod_data(foc, {"MODPATH=Mods\\FixtureChecks"}, off);
    CHECK(quiet.loaded && quiet.story.rewards_missing.empty() && quiet.binding_gaps.empty());
    CHECK(quiet.retail_equivalent.empty() && quiet.honour_gaps.empty() && quiet.issues.empty());
}

// Data that does not load grades G0.
void test_failed_load(const std::string& fixture) {
    const ModCheckReport r = alamo::game::check_mod_data(fixture + "/no_such_game", {});
    CHECK(!r.loaded);
    CHECK(r.grade.grade == "G0");
}

// FixtureSub's lists name ModObjects.xml and ModFactions.xml, which FixtureMod has; workshop item 900000001
// (named in FixtureSub's modinfo.json) has ModFactions.xml only.
void test_submod(const std::string& fixture, const std::string& foc) {
    alamo::game::ModCheckOptions opt;
    opt.workshop_libraries = {fixture + "/steamlib"};
    const ModCheckReport r = alamo::game::check_mod_data(foc, {"MODPATH=Mods\\FixtureSub"}, opt);
    CHECK(r.loaded);
    const alamo::game::SubmodHint& h = r.submod;
    CHECK(h.missing == 2);
    CHECK(h.likely);
    CHECK(h.parents.size() == 2);  // FixtureChecks has neither file: not listed
    if (h.parents.size() == 2) {
        CHECK(h.parents[0].id == "FixtureMod" && !h.parents[0].workshop && h.parents[0].provides == 2);
        CHECK(h.parents[0].arg == "MODPATH=Mods\\FixtureMod" && !h.parents[0].mentioned);
        CHECK(h.parents[1].id == "900000001" && h.parents[1].workshop && h.parents[1].provides == 1);
        CHECK(h.parents[1].arg == "STEAMMOD=900000001" && h.parents[1].mentioned);
    }
    CHECK((h.stacked_args == std::vector<std::string>{"MODPATH=Mods\\FixtureSub", "MODPATH=Mods\\FixtureMod"}));
    const std::string text = alamo::game::format_mod_report(r);
    CHECK(contains(text, "likely a submod"));
    CHECK(contains(text, "check it stacked: MODPATH=Mods\\FixtureSub MODPATH=Mods\\FixtureMod"));
    const std::string js = alamo::game::format_mod_report_json(r);
    CHECK(contains(js, "\"likely\": true"));
    CHECK(contains(js, "\"missing_list_entries\": 2"));
    CHECK(contains(js, "\"kind\": \"workshop\""));
    CHECK(contains(js, "\"mentioned\": true"));
    if (g_fail) std::fputs(text.c_str(), stdout);

    // Without the workshop library only the local parent is considered.
    const ModCheckReport local = alamo::game::check_mod_data(foc, {"MODPATH=Mods\\FixtureSub"});
    CHECK(local.submod.likely && local.submod.parents.size() == 1);

    // Stacked as the hint says: nothing missing, no hint, the submod's unit loads.
    const ModCheckReport stacked = alamo::game::check_mod_data(foc, h.stacked_args, opt);
    CHECK(stacked.loaded && stacked.error_count() == 0);
    CHECK(stacked.missing_files.empty());
    CHECK(stacked.submod.missing == 0 && !stacked.submod.likely);
    CHECK(stacked.counts.object_types == 7);  // base 3 + Mod_Prime, Mod_Corvette, Mod_Unfielded_Frigate + Sub_Frigate
    if (g_fail) std::fputs(alamo::game::format_mod_report(stacked, true).c_str(), stdout);
}

// Campaigns without planets are an error only when no checked campaign has planets.
void test_campaign_levels() {
    ModCheckReport r;
    r.loaded = true;
    r.campaigns_checked = 2;
    r.campaigns_without_planets = {"Header_A", "Header_B"};
    CHECK(r.no_startable_campaign());
    CHECK(r.error_count() == 1 && r.warning_count() == 0);
    CHECK(contains(alamo::game::format_mod_report(r), "no campaign can be started"));
    r.campaigns_checked = 3;
    CHECK(!r.no_startable_campaign());
    CHECK(r.error_count() == 0 && r.warning_count() == 2);
    r.campaigns_checked = 0;
    r.campaigns_without_planets.clear();
    CHECK(!r.no_startable_campaign() && r.error_count() == 0);  // no campaigns at all (a skirmish-only mod)
}

}  // namespace

// the file a loader diagnostic names (its issue's source, which gives the layer).
void test_diagnostic_file() {
    using alamo::game::loader_diagnostic_file;
    CHECK(loader_diagnostic_file("Data\\XML\\TradeRoutes.xml(1765): duplicate trade route", nullptr) == "DATA\\XML\\TRADEROUTES.XML");
    CHECK(loader_diagnostic_file("galactic: unable to open data/xml/Foo.xml.", nullptr) == "DATA\\XML\\FOO.XML");
    CHECK(loader_diagnostic_file("enum file 'Data\\XML\\Enum\\A.xml' not found", nullptr) == "DATA\\XML\\ENUM\\A.XML");
    CHECK(loader_diagnostic_file("read C:\\Games\\FoC\\Data\\XML\\B.xml failed", nullptr) == "DATA\\XML\\B.XML");
    CHECK(loader_diagnostic_file("MetaData\\x.xml and nothing else", nullptr).empty());  // "Data" inside a word
    CHECK(loader_diagnostic_file("story: no galactic campaign running", nullptr).empty());
    CHECK(loader_diagnostic_file("Units.xml: bad tag", nullptr).empty());  // a bare name needs a Vfs that has it
}

ALAMO_TEST_MAIN_ARGS("alamo_game_mod_fixture_tests") {
    test_diagnostic_file();
    if (argc < 2) {
        std::printf("usage: alamo_game_mod_fixture_tests <testdata/mod_fixture>\n");
        return 2;
    }
    const std::string foc = std::string(argv[1]) + "/corruption";
    test_base(foc);
    test_mod(foc);
    test_checks(foc);
    test_compat_checks(foc);
    test_failed_load(argv[1]);
    test_campaign_levels();
    test_submod(argv[1], foc);
    std::printf(g_fail ? "alamo_game_mod_fixture_tests: %d FAILED\n" : "alamo_game_mod_fixture_tests: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
