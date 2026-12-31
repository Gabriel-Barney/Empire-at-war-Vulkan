// alamo_game_mod_check_tests (Q5 mod diagnostics, mod_check.hpp): the report on a fake FoC install with a mod folder in its
// own temp folder (new and replaced files, a campaign with an unknown planet, a campaign without planets, a script that
// does not compile); and, with ALAMO_FOC_DATA, on the shipped data (loads, no errors).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "alamo/game/game_data.hpp"
#include "alamo/game/mod_check.hpp"
#include "../src/mod_check_detail.hpp"  // check_token_coverage (#692)
#include "alamo/test/meg_fixture.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

namespace fs = std::filesystem;
using alamo::game::ModCheckReport;

using ::alamo::test::g_fail;

namespace {

using ::alamo::test::write_file;

bool has(const std::vector<std::string>& v, const std::string& needle) {
    for (const auto& s : v)
        if (s.find(needle) != std::string::npos) return true;
    return false;
}
bool has(const std::vector<alamo::game::LuaIssue>& v, const std::string& needle) {
    for (const auto& e : v)
        if (e.text().find(needle) != std::string::npos) return true;
    return false;
}

std::string upper(std::string s) {
    for (char& c : s)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return s;
}

const alamo::game::ModFolderStats* folder(const ModCheckReport& r, const std::string& name) {
    for (const auto& f : r.mod_folders)
        if (f.folder == name) return &f;
    return nullptr;
}

// Base install: two planets, one campaign, one script.
void write_base(const fs::path& root) {
    const fs::path x = root / "Data/XML";
    write_file(x / "GameObjectFiles.xml", "<GameObjectFiles><File>MCPlanets.xml</File></GameObjectFiles>\n");
    write_file(x / "MCPlanets.xml",
               "<Planets><Planet Name=\"MC_A\"><Galactic_Position>0, 0, 0</Galactic_Position></Planet>\n"
               "<Planet Name=\"MC_B\"><Galactic_Position>100, 0, 0</Galactic_Position></Planet></Planets>\n");
    write_file(x / "FactionFiles.xml", "<FactionFiles><File>MCFactions.xml</File></FactionFiles>\n");
    write_file(x / "MCFactions.xml",
               "<Factions><Faction Name=\"Empire\"><Is_Playable>Yes</Is_Playable></Faction>"
               "<Faction Name=\"Neutral\"><Is_Neutral>Yes</Is_Neutral></Faction></Factions>\n");
    write_file(x / "TradeRouteFiles.xml", "<TradeRouteFiles></TradeRouteFiles>\n");
    write_file(x / "CampaignFiles.xml", "<CampaignFiles><File>MCCampaigns.xml</File></CampaignFiles>\n");
    write_file(x / "MCCampaigns.xml", "<Campaigns><Campaign Name=\"Base_GC\"><Locations>MC_A, MC_B</Locations></Campaign></Campaigns>\n");
    write_file(x / "GameConstants.xml", "<GameConstants><Damage_Types>Damage_Default</Damage_Types></GameConstants>\n");
    write_file(root / "Data/Scripts/Story/Base_Story.lua", "function Base_Story() return 1 end\n");
}

// Mod: replaces the campaign list and a script, adds a campaign file, two scripts (one broken) and a texture.
void write_mod(const fs::path& mod) {
    const fs::path x = mod / "Data/XML";
    write_file(x / "CampaignFiles.xml",
               "<CampaignFiles><File>MCCampaigns.xml</File><File>ModCampaigns.xml</File></CampaignFiles>\n");
    write_file(x / "ModCampaigns.xml",
               "<Campaigns><Campaign Name=\"Mod_GC\"><Locations>MC_A, MC_Missing</Locations></Campaign>\n"
               "<Campaign Name=\"Empty_GC\"><Locations>MC_Nowhere</Locations></Campaign></Campaigns>\n");
    write_file(mod / "Data/Scripts/Story/Base_Story.lua", "function Base_Story() return 2 end\n");
    write_file(mod / "Data/Scripts/Story/Mod_Story.lua", "function Mod_Story() return 3 end\n");
    write_file(mod / "Data/Scripts/Story/Mod_Broken.lua", "function Mod_Broken( return end\n");
    write_file(mod / "Data/Art/Textures/MC_Mod.tga", "x");
}

void test_lua_dependencies(const fs::path& foc, const fs::path& mod) {
    const fs::path story = mod / "Data/Scripts/Story";
    write_file(story / "ReadMissing.lua", "x = GlobalValue.Get('Missing') + 1");
    write_file(story / "ReadDot.lua", "x = GlobalValue.Get('Dot') + 1");
    write_file(story / "ReadColon.lua", "x = GlobalValue.Get('Colon') + 1");
    write_file(story / "ReadExplicit.lua", "x = GlobalValue.Get('Explicit') + 1");
    for (const char* name : {"Unused.lua", "Named.lua", "Bare.lua", "Explicit.lua"})
        write_file(story / name, "require('NoSuchLibrary')");
    const fs::path library = mod / "Data/Scripts/Library";
    write_file(library / "First.lua", R"lua(
        local s = "--" GlobalValue.Set("Dot", 1)
        GlobalValue:Set('Colon', 2)
        local t = "--" require("dir/named")
        require 'dir\\Bare'
        _G.GlobalValue:Set("Explicit", 3)
        _G.require "Explicit"
    )lua");
    write_file(library / "Last.lua", "GlobalValue.Set('Dot', 2) require 'Named'");
    const auto categories = [&] {
        const ModCheckReport r = alamo::game::check_mod_data(foc.string(), {"MODPATH=" + mod.string()});
        CHECK(r.loaded && r.lua_errors.empty());
        CHECK(r.lua_session_errors.size() == 3);
        for (const auto& e : r.lua_session_errors) {
            CHECK(e.global_value == "Dot" || e.global_value == "Colon" || e.global_value == "Explicit");
            CHECK(e.set_by == "DATA\\SCRIPTS\\LIBRARY\\FIRST.LUA");
        }
        CHECK(r.lua_run_errors.size() == 4 && has(r.lua_run_errors, "READMISSING.LUA"));
        CHECK(has(r.lua_run_errors, "\\EXPLICIT.LUA"));
        CHECK(has(r.lua_run_errors, "NAMED.LUA") && has(r.lua_run_errors, "BARE.LUA"));
        for (const auto& e : r.lua_run_errors)
            if (!e.missing_require.empty()) CHECK(e.named_by == "require in DATA\\SCRIPTS\\LIBRARY\\FIRST.LUA");
        CHECK(r.lua_unused_scripts.size() == 1 && has(r.lua_unused_scripts, "UNUSED.LUA"));
        const std::string json = alamo::game::format_mod_report_json(r);
        const size_t begin = json.find("\"run_errors\"");
        const size_t end = json.find("\"unbound_calls\"");
        CHECK(begin < end && end != std::string::npos);
        return json.substr(begin, end - begin);
    };
    const std::string baseline = categories();
    write_file(library / "Examples.lua", R"lua(
        local example = 'GlobalValue.Set("Missing", 1) require("Unused")'
        --[[
            GlobalValue:Set('Colon', 1)
            require 'Bare'
        ]]
        MyGlobalValue.Set("Dot", 3)
        GlobalValue.Set 'Missing'
        obj._G.require 'Unused'
        obj._G.GlobalValue:Set('Missing', 1)
        local text = [[require 'Named']]
    )lua");
    CHECK(categories() == baseline);
}

void test_fake_install() {
    const fs::path root = fs::temp_directory_path() / "alamo_game_mod_check_tests";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path foc = root / "corruption", mod = root / "Mods" / "MC";
    write_base(foc);
    write_mod(mod);
    test_lua_dependencies(foc, root / "Mods" / "Dependencies");

    {  // base game alone: loads, no errors, no mod section
        const ModCheckReport r = alamo::game::check_mod_data(foc.string(), {});
        CHECK(r.loaded);
        CHECK(r.mod_dirs.empty());
        CHECK(r.counts.campaigns == 1);
        CHECK(r.counts.planets == 2);
        CHECK(r.campaigns_checked == 1);
        CHECK(r.campaigns_without_planets.empty() && r.campaign_warnings.empty());
        CHECK(r.lua_scripts == 1);
        CHECK(r.lua_errors.empty());
        CHECK(r.error_count() == 0);
        CHECK(!r.stages.empty() && r.stages.front().name == "game database");
        for (const auto& s : r.stages) CHECK(s.ok);
        const std::string text = alamo::game::format_mod_report(r);
        CHECK(text.find("mod dirs: none") != std::string::npos);
        CHECK(text.find("== result: OK") != std::string::npos);
    }
    {  // with the mod
        const ModCheckReport r = alamo::game::check_mod_data(foc.string(), {"MODPATH=" + mod.string()});
        CHECK(r.loaded);
        CHECK(r.mod_dirs.size() == 1);
        const auto* xml = folder(r, "XML");
        CHECK(xml && xml->added == 1 && xml->overrides == 1);  // ModCampaigns.xml new, CampaignFiles.xml replaced
        const auto* scripts = folder(r, "SCRIPTS");
        CHECK(scripts && scripts->added == 2 && scripts->overrides == 1);
        const auto* art = folder(r, "ART");
        CHECK(art && art->added == 1 && art->overrides == 0);
        CHECK(r.counts.campaigns == 3);
        CHECK(r.campaigns_checked == 3);
        CHECK(r.campaigns_without_planets == std::vector<std::string>{"Empty_GC"});  // a warning: two others have planets
        CHECK(!r.no_startable_campaign());
        CHECK(has(r.campaign_warnings, "MC_Missing"));  // unknown planet skipped: a warning, one line per message
        CHECK(has(r.campaign_warnings, "(1 campaign: Mod_GC)"));
        CHECK(!has(r.campaign_warnings, "Base_GC"));
        CHECK(r.campaign_warning_count >= 1);
        CHECK(r.lua_scripts == 3);
        CHECK(r.lua_errors.size() == 1 && has(r.lua_errors, "MOD_BROKEN.LUA"));  // a warning
        CHECK(r.lua_errors.size() == 1 && r.lua_errors[0].in_mod);
        CHECK(r.lua_run == 2 && r.lua_run_errors.empty());  // the two story scripts that compile
        CHECK(r.error_count() == 0);  // Empty_GC is a menu entry only
        CHECK(r.warning_count() >= 2);
        const std::string text = alamo::game::format_mod_report(r);
        CHECK(text.find("mod files: 4 new, 2 replace") != std::string::npos);
        CHECK(text.find("== result: OK, 0 errors") != std::string::npos);
        CHECK(text.find("1 without planets (warnings: menu entries") != std::string::npos);
    }
    {  // options off
        alamo::game::ModCheckOptions o;
        o.campaigns = o.lua = false;
        const ModCheckReport r = alamo::game::check_mod_data(foc.string(), {"MODPATH=" + mod.string()}, o);
        CHECK(r.loaded && r.campaigns_checked == 0 && r.lua_scripts == 0 && r.error_count() == 0);
    }
    {  // a second mod with the report's other warnings - missing files, an unknown tag, Lua load errors
        const fs::path mod2 = root / "Mods" / "MC2";
        const fs::path x = mod2 / "Data/XML";
        write_file(x / "GameObjectFiles.xml",
                   "<GameObjectFiles><File>MCPlanets.xml</File><File>MC2Units.xml</File><File>MC2Ghost.xml</File></GameObjectFiles>\n");
        write_file(x / "MC2Units.xml",
                   "<Units><SpaceUnit Name=\"MC2_Ship\"><Space_Model_Name>MC2_Missing.alo</Space_Model_Name>"
                   "<MC2_Not_A_Real_Tag>1</MC2_Not_A_Real_Tag></SpaceUnit>\n"
                   "<SpaceUnit Name=\"MC2_Ship_B\"><Space_Model_Name>mc2_missing.ALO</Space_Model_Name>"
                   "<MC2_Not_A_Real_Tag>2</MC2_Not_A_Real_Tag></SpaceUnit>\n"
                   "<SpaceUnit Name=\"MC2_Ok\"><Land_Model_Name>MC2_Present</Land_Model_Name><Toggle>Yes</Toggle>"
                   "<Lua_Script>MC2_Named</Lua_Script></SpaceUnit></Units>\n");
        write_file(mod2 / "Data/Art/Models/MC2_Present.alo", "x");  // no extension in the XML: .ALO tried
        // command bar components (every root child is an entry; tags match case-insensitively) and the
        // walked RadarMap.xml (known tags at any depth, containers without text skipped).
        write_file(x / "CommandBarComponentFiles.xml", "<CommandBar_Component_Files><File>MC2Bar.xml</File></CommandBar_Component_Files>\n");
        write_file(x / "MC2Bar.xml",
                   "<CommandBarComponents><mc2_button><Type>Button</Type><BASE_LAYER>3</BASE_LAYER><Drag_And_Drop>Yes</Drag_And_Drop>"
                   "<MC2_Bar_Tag>1</MC2_Bar_Tag></mc2_button></CommandBarComponents>\n");
        write_file(x / "RadarMap.xml",
                   "<RadarMap><RadarMapEvents><Radar_Map_Event name=\"E\"><Event_Duration>1</Event_Duration></Radar_Map_Event>"
                   "</RadarMapEvents><RadarMapSettings><Use_Event_System>Yes</Use_Event_System><MC2_Radar_Tag>1</MC2_Radar_Tag>"
                   "<Passability_Color_Settings name=\"Default\"><Color name=\"passability_steep\">1,2,3,4</Color>"
                   "</Passability_Color_Settings></RadarMapSettings></RadarMap>\n");
        // The message carries a byte that is not UTF-8 (Lua \233 = 0xE9, Latin-1 e acute): the JSON must stay valid.
        write_file(mod2 / "Data/Scripts/Story/MC2_Errors.lua", "error(\"MC2 load error caf\\233\")\n");
        // a require of a script no layer has. MC2_Requires is the mod's own story script and nothing names it:
        // an unused-script lead (info). MC2_Named is a type's Lua_Script: loaded, so a warning.
        write_file(mod2 / "Data/Scripts/Story/MC2_Requires.lua", "require(\"MC2_No_Such_Library\")\n");
        write_file(mod2 / "Data/Scripts/GameObject/MC2_Named.lua", "-- comment\nrequire \"MC2_No_Such_Library\"\n");
        // .fx sources without a compiled .fxo (source_only), one model effect and one terrain effect.
        write_file(mod2 / "Data/Art/Shaders/MC2Glow.fx", "// source only\n");
        write_file(mod2 / "Data/Art/Shaders/Terrain/MC2Ground.fx", "// source only\n");
        alamo::game::ModCheckOptions own_cache;
        own_cache.fx_cache_dir = (root / "fx_cache_mc2").string();  // the .fx prebuild writes here, not to %LOCALAPPDATA%
        const ModCheckReport r = alamo::game::check_mod_data(foc.string(), {"MODPATH=" + mod2.string()}, own_cache);
        CHECK(r.loaded && r.error_count() == 0);
        CHECK(r.shaders.fx_prebuild.ran && r.shaders.fx_prebuild.sources.size() == 2);
        for (const auto& f : r.shaders.fx_prebuild.sources) CHECK(!f.ok && !f.error.empty());  // no technique: fxc fails
        CHECK(r.missing_files.size() == 2);
        if (r.missing_files.size() == 2) {  // sorted by path
            CHECK(r.missing_files[0].path == "DATA\\ART\\MODELS\\MC2_MISSING.ALO");
            CHECK(r.missing_files[0].references == 2);
            CHECK(r.missing_files[0].referenced_by == "MC2_Ship (Space_Model_Name)");
            CHECK(r.missing_files[0].in_mod && r.missing_files[1].in_mod);
            CHECK(r.missing_files[1].path == "DATA\\XML\\MC2GHOST.XML");
            CHECK(r.missing_files[1].referenced_by.find("GAMEOBJECTFILES.XML") != std::string::npos);
        }
        // Toggle has rows only for CommandBarComponent, so on an object type it is not read (owner-strict).
        CHECK(r.unknown_xml_tags.size() == 4);
        const auto unknown_in = [&](std::string_view db, std::string_view tag) {
            for (const auto& t : r.unknown_xml_tags)
                if (t.database == db && t.tag == tag) return t.occurrences == 1 && t.types == 1 && t.in_mod;
            return false;
        };
        CHECK(unknown_in("command bar components", "MC2_Bar_Tag"));
        CHECK(unknown_in("radar map", "MC2_Radar_Tag"));
        CHECK(unknown_in("object types", "Toggle"));
        if (!r.unknown_xml_tags.empty()) {
            CHECK(r.unknown_xml_tags[0].tag == "MC2_Not_A_Real_Tag");
            CHECK(r.unknown_xml_tags[0].occurrences == 2 && r.unknown_xml_tags[0].types == 2);
            CHECK(r.unknown_xml_tags[0].first_file.find("MC2Units.xml") != std::string::npos);
            CHECK(r.unknown_xml_tags[0].in_mod);
        }
        CHECK(r.lua_scripts == 4 && r.lua_run == 4);
        CHECK(r.lua_run_errors.size() == 2);
        CHECK(has(r.lua_run_errors, "MC2_ERRORS.LUA") && has(r.lua_run_errors, "MC2 load error"));
        CHECK(has(r.lua_run_errors, "MC2_NAMED.LUA") && !has(r.lua_run_errors, "MC2_REQUIRES.LUA"));
        for (const auto& e : r.lua_run_errors) {
            CHECK(e.in_mod);
            const bool named = e.path.find("MC2_NAMED") != std::string::npos;
            CHECK(e.missing_require == (named ? "MC2_No_Such_Library" : ""));
            CHECK(named == (e.named_by.find("MC2UNITS.XML (LUA_SCRIPT)") != std::string::npos));
        }
        CHECK(r.lua_unused_scripts.size() == 1 && has(r.lua_unused_scripts, "MC2_REQUIRES.LUA"));
        if (!r.lua_unused_scripts.empty())
            CHECK(r.lua_unused_scripts[0].missing_require == "MC2_No_Such_Library" && r.lua_unused_scripts[0].named_by.empty());
        CHECK(r.shaders.checked && r.shaders.effects == 2 && r.shaders.mod_effects == 2 && r.shaders.loaded == 0);
        CHECK(r.shaders.issues.size() == 2);
        if (r.shaders.issues.size() == 2) {  // by effect name
            const auto& glow = r.shaders.issues[0];
            const auto& ground = r.shaders.issues[1];
            CHECK(glow.effect == "MC2GLOW" && glow.kind == "source_only" && glow.in_mod && glow.drawn_by == "models");
            CHECK(glow.models == 0 && glow.first_model.empty());
            CHECK(ground.effect == "MC2GROUND" && ground.kind == "source_only" && ground.drawn_by == "terrain");
        }
        CHECK(r.warning_count() >= 5);
        const std::string text = alamo::game::format_mod_report(r);
        CHECK(text.find("== missing files\n2 files") != std::string::npos);
        CHECK(text.find("MC2_Not_A_Real_Tag") != std::string::npos);
        const std::string js = alamo::game::format_mod_report_json(r);
        CHECK(js.find("\"path\": \"DATA\\\\ART\\\\MODELS\\\\MC2_MISSING.ALO\"") != std::string::npos);
        CHECK(js.find("\"tag\": \"MC2_Not_A_Real_Tag\"") != std::string::npos);
        CHECK(js.find("\"error\": ") != std::string::npos);
        CHECK(js.find("MC2 load error caf\\u00e9") != std::string::npos);
        CHECK(js.find('\xE9') == std::string::npos);
        CHECK(js.find("\"missing_require\": \"MC2_No_Such_Library\"") != std::string::npos);
        CHECK(js.find("\"unused_scripts\": [\n") != std::string::npos);
        CHECK(js.find("\"kind\": \"source_only\"") != std::string::npos && js.find("\"drawn_by\": \"terrain\"") != std::string::npos);
        CHECK(text.find("== shaders\n2 effects (2 from mods)") != std::string::npos);
        CHECK(text.find("(terrain effect)") != std::string::npos && text.find("(no object type's model names it)") != std::string::npos);
        CHECK(text.find("1 more fail on a require of a missing script") != std::string::npos);
        alamo::game::ModCheckOptions o;
        o.files = o.xml_tags = o.lua_run = false;
        o.fx_cache_dir = own_cache.fx_cache_dir;
        const ModCheckReport q = alamo::game::check_mod_data(foc.string(), {"MODPATH=" + mod2.string()}, o);
        CHECK(q.missing_files.empty() && q.unknown_xml_tags.empty() && q.lua_run == 0 && q.lua_run_errors.empty());
        CHECK(q.lua_scripts == 4);
    }
    {  // a mounted mod's .fx sources are compiled before the audit; the report lists each with its result
        const fs::path mod3 = root / "Mods" / "MC3";
        write_file(mod3 / "Data/Art/Shaders/MC3Good.fx",
                   "float4 PS() : COLOR { return float4(1, 0, 0, 1); }\n"
                   "technique T { pass P { PixelShader = compile ps_2_0 PS(); } }\n");
        write_file(mod3 / "Data/Art/Shaders/MC3Bad.fx",
                   "float4 PS() : COLOR { return mc3_undeclared; }\n"
                   "technique T { pass P { PixelShader = compile ps_2_0 PS(); } }\n");
        alamo::game::ModCheckOptions o;
        o.campaigns = o.files = o.xml_tags = o.lua = o.submod = false;
        o.shader_compile = false;
        o.fx_cache_dir = (root / "fx_cache_mc3").string();
        const std::vector<std::string> args{"MODPATH=" + mod3.string()};
        const ModCheckReport r = alamo::game::check_mod_data(foc.string(), args, o);
        const alamo::game::FxPrebuild& fp = r.shaders.fx_prebuild;
        CHECK(r.loaded && r.error_count() == 0 && fp.ran && fp.sources.size() == 2);
        const std::string js = alamo::game::format_mod_report_json(r);
        CHECK(js.find("\"fx_prebuild\": {") != std::string::npos);
        const std::string text = alamo::game::format_mod_report(r);
        CHECK(text.find(".fx prebuild: 2 sources") != std::string::npos);
        if (fp.sources.size() == 2 && fp.fxc.empty()) {
            std::printf("  fxc.exe not found: fx prebuild compile checked as 'not compiled' only\n");
            for (const auto& f : fp.sources) CHECK(!f.ok && f.error.find("fxc.exe not found") != std::string::npos);
        } else if (fp.sources.size() == 2) {  // by path: MC3BAD, MC3GOOD
            const auto& bad = fp.sources[0];
            const auto& good = fp.sources[1];
            CHECK(upper(bad.path).find("MC3BAD.FX") != std::string::npos && !bad.ok && !bad.cached);
            CHECK(bad.error.find("X3004") != std::string::npos && bad.error.find("mc3_undeclared") != std::string::npos);
            CHECK(upper(good.path).find("MC3GOOD.FX") != std::string::npos && good.ok && !good.cached && good.error.empty());
            CHECK(r.shaders.fx_sources == 2 && r.shaders.fx_sources_compiled == 1);  // the audit loads the compiled one
            // Second run: both come from the cache, nothing is compiled again.
            const ModCheckReport again = alamo::game::check_mod_data(foc.string(), args, o);
            CHECK(again.shaders.fx_prebuild.sources.size() == 2);
            for (const auto& f : again.shaders.fx_prebuild.sources) CHECK(f.cached);
            // Without fxc (a test build without fxc\fxc.exe): the cached results still count; a new source says why.
            write_file(mod3 / "Data/Art/Shaders/MC3New.fx", "// new\n");
            _putenv_s("ALAMO_FXC", (root / "no_such_fxc.exe").string().c_str());
            const ModCheckReport nofxc = alamo::game::check_mod_data(foc.string(), args, o);
            _putenv_s("ALAMO_FXC", "");
            const alamo::game::FxPrebuild& np = nofxc.shaders.fx_prebuild;
            CHECK(np.sources.size() == 3 && np.fxc.empty());
            if (np.sources.size() == 3) {
                CHECK(upper(np.sources[1].path).find("MC3GOOD.FX") != std::string::npos && np.sources[1].ok && np.sources[1].cached);
                CHECK(upper(np.sources[2].path).find("MC3NEW.FX") != std::string::npos && !np.sources[2].ok);
                CHECK(np.sources[2].error.find("fxc.exe not found") != std::string::npos);
            }
            CHECK(nofxc.shaders.fx_sources_compiled == 1);
        }
        alamo::game::ModCheckOptions off = o;
        off.fx_prebuild = false;
        CHECK(!alamo::game::check_mod_data(foc.string(), args, off).shaders.fx_prebuild.ran);
        CHECK(!alamo::game::check_mod_data(foc.string(), {}, o).shaders.fx_prebuild.ran);  // no mod: no prebuild
    }
    {  // a main chunk that never ends is stopped by the runaway guard: a run error and a ScriptRunaway issue
        const fs::path mod4 = root / "Mods" / "MC4";
        write_file(mod4 / "Data/Scripts/Story/MC4_Spin.lua", "mc4_spins = 0\nwhile true do mc4_spins = mc4_spins + 1 end\n");
        alamo::game::ModCheckOptions o;
        o.campaigns = o.files = o.xml_tags = o.submod = o.shaders = false;
        o.lua_script_budget = 100000;
        const ModCheckReport r = alamo::game::check_mod_data(foc.string(), {"MODPATH=" + mod4.string()}, o);
        CHECK(r.loaded && has(r.lua_run_errors, "MC4_SPIN.LUA") && has(r.lua_run_errors, "script_runaway"));
        size_t runaways = 0;
        for (const alamo::CompatIssue& i : r.issues.issues())
            if (i.kind == alamo::IssueKind::ScriptRunaway) {
                ++runaways;
                CHECK(upper(i.subject).find("MC4_SPIN.LUA") != std::string::npos && i.layer == 0 &&
                      i.severity == alamo::IssueSeverity::Warning);
            }
        CHECK(runaways == 1 && r.issues.count(alamo::IssueKind::ScriptRunaway) == 1);
    }
    {  // not a folder: load fails, reported as one error
        const ModCheckReport r = alamo::game::check_mod_data((root / "no_such_dir").string(), {});
        CHECK(!r.loaded && !r.error.empty() && r.error_count() == 1);
        CHECK(alamo::game::format_mod_report(r).find("LOAD FAILED") != std::string::npos);
    }
    fs::remove_all(root, ec);
}

void test_shipped_data() {
    const char* foc = std::getenv("ALAMO_FOC_DATA");
    if (!foc || !fs::exists(fs::path(foc) / "Data")) {
        std::printf("shipped data: skipped (ALAMO_FOC_DATA not set)\n");
        return;
    }
    alamo::game::ModCheckOptions o;
    o.lua = false;  // the script compile pass is covered above; FoC's are shipped as source in MEGs and take a while
    const ModCheckReport r = alamo::game::check_mod_data(foc, {}, o);
    CHECK(r.loaded);
    CHECK(r.counts.campaigns > 0 && r.counts.object_types > 1000);
    CHECK(r.counts.official_maps == 48);
    CHECK(r.error_count() == 0);
    if (r.error_count()) std::fputs(alamo::game::format_mod_report(r).c_str(), stdout);
}

// The audit's quirk comments (docs/MODS.md "Audit"): only the mod's own XML and Lua, loose or in a MEG the mod mounts; a
// comment is found by its phrase on word boundaries, wherever the file's strings and commented-out markup leave it. API
// documentation comments and definition stubs are skipped.
void test_quirk_comments() {
    const fs::path root = fs::temp_directory_path() / "alamo_game_mod_check_quirks";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path foc = root / "corruption", mod = root / "Mods" / "Quirks";
    write_base(foc);
    write_file(foc / "Data/XML/BaseNotes.xml", "<Notes><!-- engine bug: the base game's own note --></Notes>\n");
    write_file(mod / "Data/XML/Notes.xml",
               "<Notes>\n"
               "<!-- an ordinary note about shacks and debugging -->\n"
               "<!-- <Old_Tag>hack</Old_Tag> -->\n"
               "<A>1</A> <!-- Must be 1,\n"
               "     or the game crashes -->\n"
               "</Notes>\n");
    write_file(mod / "Data/Scripts/Story/Notes.lua",
               "local a = \"-- hack inside a string\"\n"
               "local b = [[ -- workaround inside a long string ]]\n"
               "-- plain remark\n"
               "\n"
               "-- This is needed as a\n"
               "-- work\n"
               "-- around for the engine.\n"
               "local c = 1 --[[ block: hardcoded\n"
               "in the exe ]] local d = 2\n"
               "---@param name string must be an XML faction name (API documentation, not a quirk)\n"
               "---@return boolean\n"
               "local function f(name) end\n"
               "-- @param object crashes if nil (Petroglyph's doc style)\n");
    // definition stubs: a file of empty declarations for an editor, and a script outside every script root, which the
    // game never loads; neither is scanned.
    write_file(mod / "Data/Scripts/Library/Defs.lua", "-- workaround: the engine's functions, for completion\n"
                                                      "local GameObject = {}\n"
                                                      "function GameObject.Get_Owner() end\n"
                                                      "function Find_Player(name, ...)\nend;\nreturn GameObject\n");
    // a base script the mod empties is still the game's: its note is a quirk comment
    write_file(foc / "Data/Scripts/AI/Plan.lua", "function Definitions() Category = \"X\" end\n");
    write_file(mod / "Data/Scripts/AI/Plan.lua", "-- emptied: the engine crashes when this plan runs\nfunction Definitions() end\n");
    write_file(mod / "Data/Scripts/eaw-types-emmyluadoc.lua", "-- hack: never loaded\nprint(1)\n");
    // a file the mod replaces: the comment the base game's copy already has is not the mod's.
    write_file(foc / "Data/XML/Shared.xml", "<S><!-- a hack the base game ships --></S>\n");
    write_file(mod / "Data/XML/Shared.xml", "<S><!-- a hack the base game ships -->\n<!-- a hack the mod adds --></S>\n");
    write_file(mod / "Data/MegaFiles.xml", "<Mega_Files><File>Data\\Packed.meg</File></Mega_Files>\n");
    alamo::test::write_meg(mod / "Data/Packed.meg", {{"DATA\\XML\\PACKED.XML", "<P>\n\n<!-- desync if changed -->\n</P>\n"},
                                                     {"DATA\\ART\\NOTE.TXT", "-- hack"}});
    const ModCheckReport r = alamo::game::check_mod_data(foc.string(), {"MODPATH=" + mod.string()});
    CHECK(r.loaded && r.audit.ran && r.audit.files_scanned == 6);  // MegaFiles.xml, Notes.xml, Shared.xml, Notes.lua, Plan.lua, PACKED.XML
    const auto& q = r.audit.quirk_comments;
    CHECK(q.size() == 6);
    if (q.size() == 6) {
        CHECK(q[0].file == "DATA\\SCRIPTS\\AI\\PLAN.LUA" && q[0].line == 1 && q[0].kind == "failure" && q[0].phrase == "crashes");
        CHECK(q[1].file == "DATA\\SCRIPTS\\STORY\\NOTES.LUA" && q[1].line == 6 && q[1].kind == "workaround" && q[1].phrase == "work around");
        CHECK(q[1].text == "This is needed as a work around for the engine.");
        CHECK(q[2].file == q[1].file && q[2].line == 8 && q[2].kind == "hardcoded" && q[2].text == "block: hardcoded in the exe");
        CHECK(q[3].file == "DATA\\XML\\NOTES.XML" && q[3].line == 5 && q[3].kind == "failure" && q[3].phrase == "crashes");
        CHECK(q[4].file == "DATA\\XML\\PACKED.XML" && q[4].line == 3 && q[4].phrase == "desync");
        CHECK(q[5].file == "DATA\\XML\\SHARED.XML" && q[5].line == 2 && q[5].text == "a hack the mod adds");
        CHECK(q[0].reachable && !q[1].reachable && q[4].context == "P");
    }
    CHECK(r.audit.inventory.scripts.size() == 2);  // neither editor file enters the inventory
    const size_t errors = r.error_count(), warnings = r.warning_count();
    const std::string js = alamo::game::format_mod_report_json(r);
    CHECK(js.find("\"audit\": {") != std::string::npos && js.find("\"phrase\": \"desync\"") != std::string::npos);
    CHECK(alamo::game::format_mod_report(r).find("== audit (info): 6 quirk comments in 6 mod files") != std::string::npos);

    alamo::game::ModCheckOptions off;
    off.audit = false;
    const ModCheckReport none = alamo::game::check_mod_data(foc.string(), {"MODPATH=" + mod.string()}, off);
    CHECK(!none.audit.ran && none.audit.quirk_comments.empty());
    CHECK(none.error_count() == errors && none.warning_count() == warnings && none.grade.grade == r.grade.grade);  // diagnostics only
    CHECK(!alamo::game::check_mod_data(foc.string(), {}).audit.ran);  // no mod mounted: nothing to audit
    fs::remove_all(root, ec);
}

// The audit's value census (docs/MODS.md "Audit"): a mod that replaces the whole base unit file, whose new type has one
// number outside the base range, one tag the base game never sets and one list longer than any base list, and sets a
// retail-unused tag and in-range values besides. The new behaviour also exercises a token the base file never sets.
void test_value_census() {
    const fs::path root = fs::temp_directory_path() / "alamo_game_mod_check_values";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path foc = root / "corruption", mod = root / "Mods" / "Values";
    write_base(foc);
    write_file(foc / "Data/XML/GameObjectFiles.xml", "<GameObjectFiles><File>MCPlanets.xml</File><File>MCUnits.xml</File></GameObjectFiles>\n");
    const std::string base_units =
        "<SpaceUnit Name=\"U_A\"><Tactical_Health>100</Tactical_Health><Max_Speed>1</Max_Speed>"
        "<Behavior>SELECTABLE, UNIT_AI</Behavior></SpaceUnit>\n"
        "<SpaceUnit Name=\"U_B\"><Tactical_Health>300</Tactical_Health><Max_Speed>4</Max_Speed>"
        "<Behavior>SELECTABLE</Behavior></SpaceUnit>\n";
    write_file(foc / "Data/XML/MCUnits.xml", "<Units>\n" + base_units + "</Units>\n");
    write_file(mod / "Data/XML/MCUnits.xml",
               "<Units>\n" + base_units +
                   "<SpaceUnit Name=\"U_Mod\">\n"
                   "  <Tactical_Health>3000</Tactical_Health>\n"
                   "  <Max_Speed>2.5</Max_Speed>\n"
                   "  <Shield_Points>50</Shield_Points>\n"
                   "  <Behavior>SELECTABLE, UNIT_AI, HIDE_WHEN_FOGGED</Behavior>\n"
                   "  <Ignore_For_Reoptimization>Yes</Ignore_For_Reoptimization>\n"
                   "</SpaceUnit>\n"
                   "</Units>\n");
    const ModCheckReport r = alamo::game::check_mod_data(foc.string(), {"MODPATH=" + mod.string()});
    CHECK(r.loaded && r.audit.check_errors.empty());
    const auto& v = r.audit.value_census;
    CHECK(v.size() == 4);
    if (v.size() == 4) {
        CHECK(v[0].tag == "Behavior" && v[0].kind == "base_unused_token" && v[0].mod_value == "HIDE_WHEN_FOGGED");
        CHECK(v[1].tag == "Behavior" && v[1].kind == "list_length" && v[1].mod_items == 3 && v[1].base_max_items == 2 &&
              v[1].factor == 1.5 && v[1].base_shapes == "name, names");
        CHECK(v[2].tag == "Shield_Points" && v[2].kind == "base_unused" && v[2].base_values == 0 && v[2].state == "consumed");
        CHECK(v[3].cls == "GameObjectType" && v[3].tag == "Tactical_Health" && v[3].kind == "range" && v[3].factor == 10 &&
              v[3].base_min == 100 && v[3].base_max == 300 && v[3].base_numbers == 2 && v[3].mod_value == "3000");
        CHECK(v[3].type == "U_Mod" && v[3].file == "Data\\XML\\MCUnits.xml" && v[3].line == 5 && v[3].values == 1);
    }
    const std::string js = alamo::game::format_mod_report_json(r);
    CHECK(js.find("\"value_census\": [") != std::string::npos && js.find("\"kind\": \"list_length\"") != std::string::npos);
    CHECK(alamo::game::format_mod_report(r).find("value census: 4 findings") != std::string::npos);

    // zero, which the base game never writes for Max_Speed, although it is the tag's default; a sign the base never has
    // (the more negative value is the example).
    write_file(mod / "Data/XML/MCUnits.xml",
               "<Units>\n" + base_units +
                   "<SpaceUnit Name=\"U_Zero\"><Max_Speed>0</Max_Speed><Tactical_Health>-5</Tactical_Health></SpaceUnit>\n"
                   "<SpaceUnit Name=\"U_Neg\"><Tactical_Health>-50</Tactical_Health></SpaceUnit>\n"
                   "<SpaceUnit Name=\"U_Bad\"><Tactical_Health>bogus</Tactical_Health></SpaceUnit>\n"
                   "</Units>\n");
    const auto z = alamo::game::check_mod_data(foc.string(), {"MODPATH=" + mod.string()}).audit.value_census;
    CHECK(z.size() == 3);
    if (z.size() == 3) {
        CHECK(z[0].tag == "Max_Speed" && z[0].kind == "zero" && z[0].type == "U_Zero");
        CHECK(z[1].tag == "Tactical_Health" && z[1].kind == "shape" && z[1].values == 1);
        CHECK(z[2].tag == "Tactical_Health" && z[2].kind == "sign" && z[2].values == 2 && z[2].mod_value == "-50");
    }
    write_file(foc / "Data/XML/GameConstants.xml", "<GameConstants><Production_Speed_Factor>1</Production_Speed_Factor></GameConstants>");
    write_file(mod / "Data/XML/GameConstants.xml", "<GameConstants><Production_Speed_Factor>3</Production_Speed_Factor></GameConstants>");
    write_file(foc / "Data/XML/HardPointDataFiles.xml", "<Files><File>MCGuns.xml</File></Files>");
    write_file(foc / "Data/XML/MCGuns.xml",
               "<Guns><HardPoint Name='A'><Fire_Range_Distance>20</Fire_Range_Distance></HardPoint>"
               "<HardPoint Name='B'><Fire_Range_Distance>40</Fire_Range_Distance></HardPoint></Guns>");
    write_file(mod / "Data/XML/MCGuns.xml",
               "<Guns><HardPoint Name='C'><Fire_Range_Distance>200</Fire_Range_Distance></HardPoint></Guns>");
    const auto extra = alamo::game::check_mod_data(foc.string(), {"MODPATH=" + mod.string()}).audit.value_census;
    CHECK(extra.size() == 5);
    if (extra.size() == 5) {
        CHECK(extra[0].cls == "GameConstants" && extra[0].tag == "Production_Speed_Factor" && extra[0].factor == 3);
        CHECK(extra[4].cls == "HardPoint" && extra[4].type == "C" && extra[4].factor == 5);
    }
    alamo::game::ModCheckOptions opt;
    const auto cache = root / "cache";
    opt.assets = false;
    opt.asset_cache_dir = cache.string();
    const auto cached = [&] { return alamo::game::check_mod_data(foc.string(), {"MODPATH=" + mod.string()}, opt).audit.value_census; };
    CHECK(cached() == extra);
    const bool saved = fs::is_directory(cache) && !fs::is_empty(cache);
    CHECK(saved);
    if (saved) {
        const auto file = fs::directory_iterator(cache)->path();
        fs::last_write_time(file, fs::file_time_type::clock::now() - std::chrono::hours(1));
        const auto written = fs::last_write_time(file);
        CHECK(cached() == extra && fs::last_write_time(file) == written);
        write_file(file, "truncated");
        CHECK(cached() == extra && fs::file_size(file) > 9);
        write_file(foc / "Data/XML/GameConstants.xml", "<GameConstants><Production_Speed_Factor>3</Production_Speed_Factor></GameConstants>");
        CHECK(cached().size() == 4);
    }
    write_file(mod / "Data/XML/MCUnits.xml",
               "<Units><SpaceUnit Name='U'><Unit_Abilities_Data><Unit_Ability><Type>DEPLOY</Type></Unit_Ability></Unit_Abilities_Data>"
               "<Abilities><Combat_Bonus_Ability/></Abilities><CategoryMask>Infantry</CategoryMask>"
               "<Behavior>selectable, NONEXISTENT</Behavior></SpaceUnit></Units>");
    std::vector<std::string> tokens;
    for (const auto& finding : cached())
        if (finding.kind == "base_unused_token") tokens.push_back(finding.cls + "." + finding.tag + ":" + finding.mod_value);
    CHECK((tokens == std::vector<std::string>{"GameObjectType.Abilities:Combat_Bonus_Ability", "GameObjectType.CategoryMask:Infantry",
                                              "Unit_Ability.Type:DEPLOY"}));
    fs::remove_all(root, ec);
}

// The census groups by schema owner. An ability class without its own descriptor row shares the first owner's slot, so
// the example also names the XML element that holds it (#2534).
void test_value_census_element() {
    const fs::path root = fs::temp_directory_path() / "alamo_game_mod_check_census_element";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path foc = root / "corruption", mod = root / "Mods" / "Elements";
    write_base(foc);
    write_file(foc / "Data/XML/GameObjectFiles.xml", "<GameObjectFiles><File>MCPlanets.xml</File><File>MCUnits.xml</File></GameObjectFiles>\n");
    write_file(foc / "Data/XML/HardPointDataFiles.xml", "<Files><File>MCGuns.xml</File></Files>");
    write_file(foc / "Data/XML/MCGuns.xml",
               "<Guns><HardPoint Name='A'><Fire_Range_Distance>20</Fire_Range_Distance></HardPoint>"
               "<HardPoint Name='B'><Fire_Range_Distance>40</Fire_Range_Distance></HardPoint></Guns>");
    write_file(foc / "Data/XML/MCUnits.xml",
               "<Units>\n"
               "<SpaceUnit Name='U_A'><Tactical_Health>100</Tactical_Health><Abilities>"
               "<Absorb_Blaster_Ability><Damage_Range>50</Damage_Range></Absorb_Blaster_Ability></Abilities></SpaceUnit>\n"
               "<SpaceUnit Name='U_B'><Variant_Of_Existing_Type>U_A</Variant_Of_Existing_Type><Tactical_Health>300</Tactical_Health><Abilities>"
               "<Force_Whirlwind_Ability><Damage_Range>100</Damage_Range></Force_Whirlwind_Ability></Abilities></SpaceUnit>\n"
               "</Units>\n");
    write_file(mod / "Data/XML/MCGuns.xml",
               "<Guns><HardPoint Name='C'><Fire_Range_Distance>200</Fire_Range_Distance></HardPoint></Guns>");
    const auto units = [&](const std::string& body) { write_file(mod / "Data/XML/MCUnits.xml", "<Units>\n" + body + "</Units>\n"); };
    alamo::game::ModCheckOptions opt;
    opt.assets = false;
    opt.asset_cache_dir = (root / "cache").string();
    const auto check = [&] { return alamo::game::check_mod_data(foc.string(), {"MODPATH=" + mod.string()}, opt); };

    units("<SpaceUnit Name='U_Absorb'><Tactical_Health>3000</Tactical_Health><Abilities>\n"
          "<Absorb_Blaster_Ability><Damage_Range>200</Damage_Range></Absorb_Blaster_Ability></Abilities></SpaceUnit>\n"
          "<GroundInfantry Name='U_Whirl'><Variant_Of_Existing_Type>U_Absorb</Variant_Of_Existing_Type><Abilities>\n"
          "<Force_Whirlwind_Ability><Damage_Range>400</Damage_Range></Force_Whirlwind_Ability>\n"
          "<Combat_Bonus_Ability/></Abilities></GroundInfantry>\n");
    const ModCheckReport r = check();
    CHECK(r.audit.check_errors.empty());
    const auto& v = r.audit.value_census;
    CHECK(v.size() == 4);
    if (v.size() == 4) {
        // One finding for both abilities. The class stays the slot's owner and the example is the larger value.
        CHECK(v[0].cls == "Absorb_Blaster_Ability" && v[0].tag == "Damage_Range" && v[0].kind == "range" && v[0].values == 2 &&
              v[0].base_values == 2 && v[0].factor == 4 && v[0].type == "U_Whirl" && v[0].line == 5);
        CHECK(v[0].element == "Force_Whirlwind_Ability");
        // The example of an Abilities token is the child's name. Its holder is the type, not a sibling ability.
        CHECK(v[1].tag == "Abilities" && v[1].mod_value == "Combat_Bonus_Ability" && v[1].element == "GroundInfantry");
        CHECK(v[2].tag == "Tactical_Health" && v[2].cls == "GameObjectType" && v[2].element == "SpaceUnit");
        CHECK(v[3].cls == "HardPoint" && v[3].element == "HardPoint");
    }
    const std::string js = alamo::game::format_mod_report_json(r), text = alamo::game::format_mod_report(r);
    CHECK(js.find("\"element\": \"Force_Whirlwind_Ability\"") != std::string::npos);
    CHECK(text.find("Absorb_Blaster_Ability.Damage_Range = 400 (in <Force_Whirlwind_Ability>, U_Whirl, ") != std::string::npos);
    CHECK(text.find("HardPoint.Fire_Range_Distance = 200 (C, ") != std::string::npos);

    // The cached base summary holds no examples, so the element follows the mod's own XML on a hit.
    units("<SpaceUnit Name='U_Absorb'><Abilities>\n"
          "<Absorb_Blaster_Ability><Damage_Range>400</Damage_Range></Absorb_Blaster_Ability></Abilities></SpaceUnit>\n");
    const auto hit = check().audit.value_census;
    CHECK(hit.size() == 2 && hit[0].cls == "Absorb_Blaster_Ability" && hit[0].values == 1 && hit[0].element == "Absorb_Blaster_Ability");

    // A field in a container inside an ability still belongs to the ability.
    units("<SpaceUnit Name='U_Nested'><Abilities>\n"
          "<Force_Whirlwind_Ability><Group><Damage_Range>400</Damage_Range></Group></Force_Whirlwind_Ability></Abilities></SpaceUnit>\n");
    const auto nested = check().audit.value_census;
    CHECK(nested.size() == 2 && nested[0].tag == "Damage_Range" && nested[0].element == "Force_Whirlwind_Ability");

    // Outside Abilities the holder is the direct parent.
    units("<SpaceUnit Name='U_Slot'><Unit_Abilities_Data><Unit_Ability><Type>DEPLOY</Type></Unit_Ability></Unit_Abilities_Data></SpaceUnit>\n");
    const auto slot = check().audit.value_census;
    CHECK(slot.size() >= 1 && std::any_of(slot.begin(), slot.end(), [](const auto& f) {
        return f.cls == "Unit_Ability" && f.tag == "Type" && f.element == "Unit_Ability";
    }));
    fs::remove_all(root, ec);
}

void test_call_shapes() {
    const auto root = fs::temp_directory_path() / "alamo_game_mod_check_shapes";
    std::error_code ec;
    fs::remove_all(root, ec);
    const auto foc = root / "corruption", mod = root / "Mods/Shapes", scripts = mod / "Data/Scripts";
    write_base(foc);
    write_file(foc / "Data/Scripts/Library/Helper.lua", "function Find_Player() return nil end\nT={}\nfunction T.Invade() return nil end");
    write_file(scripts / "Library/Nested.lua", "require('Helper')");
    write_file(scripts / "Story/Dependent.lua", "require('Nested')\nfunction F(p) Find_Player(3) p.Invade(1) end");
    write_file(scripts / "GameObject/Probe.lua",
               "function F(x)\n"
               "  Find_Player(1)\n"
               "  Add_Objective('A', true, 3, g())\n"
               "  Add_Objective('A', g())\n"
               "  local unit = Find_First_Object('Y')\n"
               "  unit.Invade(1)\n"
               "  Object.Invade(2)\n"
               "  x.Invade(1)\n"
               "  Find_Player('Empire')\n"
               "end\n");
    const auto r = alamo::game::check_mod_data(foc.string(), {"MODPATH=" + mod.string()});
    const auto& f = r.audit.call_shapes.findings;
    CHECK(r.loaded && r.audit.call_shapes.ran && f.size() == 4);
    if (f.size() == 4) {
        CHECK(f[0].kind == "literal_type" && f[0].binding == "Find_Player" && f[0].line == 2);
        CHECK(f[1].kind == "rejected" && f[1].args == 3 && f[1].line == 3 && f[1].retail == "rejects");
        CHECK(f[2].binding == "GameObjectWrapper.Invade" && f[2].kind == "rejected" && f[2].line == 6);
        CHECK(f[3].binding == f[2].binding && f[3].line == 7);
    }
    fs::remove_all(root, ec);
}

void test_run_inventory() {
    const auto root = fs::temp_directory_path() / "alamo_game_mod_check_inventory";
    std::error_code ec;
    fs::remove_all(root, ec);
    const auto foc = root / "corruption", mod = root / "Mods/Inventory", xml = mod / "Data/XML", scripts = mod / "Data/Scripts";
    write_base(foc);
    write_file(foc / "Data/XML/Old.xml", "<Root><!-- engine hack from vanilla --></Root>");
    write_file(foc / "Data/Scripts/Library/Old.lua", "-- vanilla workaround\nlocal v = 1");
    write_file(xml / "GameObjectFiles.xml", "<Files><File>MCPlanets.xml</File><File>Fleet.xml</File></Files>");
    write_file(xml / "HardPointDataFiles.xml", "<Files><File>ModGuns.xml</File></Files>");
    write_file(xml / "ModGuns.xml",
               "<HardPoints><HardPoint Name='HP_Base'><Fire_Projectile_Type>Proj_A</Fire_Projectile_Type></HardPoint>"
               "<HardPoint Name='HP_Variant'><Variant_Of_Existing_Type>HP_Base</Variant_Of_Existing_Type></HardPoint></HardPoints>");
    write_file(xml / "Fleet.xml",
               "<Units><!-- engine hack from vanilla --><!-- <Lua_Script>Backup</Lua_Script> -->"
               "<ModHull Name='Ship'><Behavior>DUMMY_STARSHIP</Behavior><SpaceBehavior>WEAPON</SpaceBehavior>"
               "<Lua_Script>ShipBrain</Lua_Script><!-- workaround to keep the shields -->"
               "<Abilities SubObjectList='Yes'><Combat_Bonus_Ability/></Abilities>"
               "<Unit_Abilities_Data SubObjectList='Yes'><Unit_Ability><Type>DEPLOY</Type></Unit_Ability></Unit_Abilities_Data></ModHull>"
               "<SpaceUnit Name='Marker'><Behavior>MARKER</Behavior></SpaceUnit></Units>");
    write_file(scripts / "GameObject/ShipBrain.lua", "require('FleetLib')\nfunction F() Object.Get_Name() end");
    write_file(scripts / "Library/FleetLib.lua", "require('Shared')");
    write_file(scripts / "Library/Shared.lua", "-- vanilla workaround\nfunction Owner()\n"
               "  -- engine bug here\n  local p = Find_Player('Empire')\n  return p.Get_Name()\nend");
    write_file(scripts / "Story/Backup.lua", "-- engine workaround in a backup\nFind_Object_Type('X')");
    write_file(scripts / "AI/Plan.lua", "function Definitions()\n-- workaround in plan\nCategory = 'X'\nend");
    write_file(scripts / "AI/Old/Backup.lua", "Find_Object_Type('X')");
    write_file(scripts / "AI/SpaceMode/Current.lua", "Category = 'X'");
    const auto r = alamo::game::check_mod_data(foc.string(), {"MODPATH=" + mod.string()});
    const auto& inv = r.audit.inventory;
    CHECK(r.loaded && inv.ran && inv.types.size() == 2 && inv.scripts.size() == 7);
    if (inv.types.size() == 2) {
        CHECK(inv.types[0].name == "Ship" && inv.types[0].kind == "unit");
        CHECK((inv.types[0].abilities == std::vector<std::string>{"DEPLOY", "COMBAT_BONUS_ABILITY"}));
        CHECK(inv.types[1].name == "HP_Base" && inv.types[1].kind == "hardpoint");
    }
    bool saw_hp_variant_issue = false;
    for (const auto& issue : r.issues.issues()) {
        if (issue.kind == alamo::IssueKind::LoaderDiagnostic && issue.source == "DATA\\XML\\MODGUNS.XML" &&
            issue.subject.find("HP_Variant") != std::string::npos && issue.layer == 0)
            saw_hp_variant_issue = true;
    }
    CHECK(saw_hp_variant_issue);
    for (const auto& s : inv.scripts) CHECK(s.reachable == !s.file.ends_with("BACKUP.LUA"));
    std::set<std::string> calls;
    for (const auto& c : inv.calls) calls.insert(c.name);
    CHECK((calls == std::set<std::string>{"Find_Player", "PlayerWrapper.Get_Name", "GameObjectWrapper.Get_Name"}));
    const auto& q = r.audit.quirk_comments;
    CHECK(q.size() == 4);
    if (q.size() == 4) {
        CHECK(q[0].reachable && q[0].context == "Definitions");
        CHECK(q[1].reachable && q[1].context == "Find_Player");
        CHECK(!q[2].reachable && q[2].file.ends_with("BACKUP.LUA"));
        CHECK(q[3].context == "ModHull");
    }
    const auto js = alamo::game::format_mod_report_json(r);
    CHECK(js.find("\"reachable\": false") != std::string::npos && js.find("\"context\": \"ModHull\"") != std::string::npos);
    fs::remove_all(root, ec);
}

// #692: token coverage. AverageStarbase / AverageGroundbase / IsBuilding are evaluated (no token_missing), and
// Location.Force, which retail's location evaluators do not register, is retail-equivalent rather than a port gap.
void test_token_coverage_location_leaf() {
    alamo::game::GameData d;
    d.ai = std::make_shared<alamo::game::AiData>();
    alamo::ai::EquationSet& e = d.ai->equations;
    e.add("Unit_Isolation_Location",
          "Variable_Target.Location.Force / (Variable_Target.Location.EnemyForce + Variable_Target.Location.Force)");
    e.add("GCInfrastructureBudget", "(1 - Variable_Self.AverageGroundbase) + (1 - Variable_Self.AverageStarbase)");
    e.add("Is_Building", "Variable_Target.IsBuilding");
    e.link();
    alamo::game::ModCheckReport r;
    alamo::game::mod_check_detail::check_token_coverage(d, r);
    CHECK(r.token_coverage.checked && r.token_coverage.equations == 3);
    for (const alamo::game::TokenGap& g : r.token_coverage.missing) std::printf("token gap: %s\n", g.token.c_str());
    CHECK(r.token_coverage.missing.empty());
    size_t location = 0;
    for (const alamo::game::RetailEquivalentFinding& f : r.retail_equivalent) {
        CHECK(f.subject == "Variable_Target.Location.Force");
        location += f.kind == "unregistered_token" && f.uses == 1 ? 1u : 0u;
    }
    CHECK(location == 1 && r.retail_equivalent.size() == 1);  // Location.EnemyForce is evaluated: no finding
}

}  // namespace

ALAMO_TEST_MAIN("alamo_game_mod_check_tests") {
    if (alamo::test::run_synthetic_part()) {
        test_token_coverage_location_leaf();
        test_fake_install();
        test_quirk_comments();
        test_value_census();
        test_value_census_element();
        test_call_shapes();
        test_run_inventory();
    }
    if (alamo::test::run_retail_part()) {
        test_shipped_data();
    }
    std::printf(g_fail ? "alamo_game_mod_check_tests: %d FAILED\n" : "alamo_game_mod_check_tests: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
