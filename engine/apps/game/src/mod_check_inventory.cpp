// Mod check, audit input "run inventory" (mod_check_detail.hpp, docs/MODS.md "Audit", run coverage): the mod's own
// content a headless run can reach - its scripts with the lines each function holds code on, the engine bindings its
// scripts call, its unit, projectile and hardpoint types, and its story events. tools/modaudit/run_audit.py compares it
// with the alamo.run_coverage documents of the corpus runs; this file only lists.
#include "mod_check_detail.hpp"
#include "mod_check_scripts.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/core/ascii.hpp"
#include "alamo/data/xml_list.hpp"
#include "alamo/data/xml_values.hpp"
#include "alamo/objects/ability_element.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/vfs/vfs.hpp"

#include "alamo/lua/lua_vm.hpp"
#include "alamo/lua/script_loader.hpp"

namespace alamo::game::mod_check_detail {

namespace {

// Use the same resolved behaviors as the game. Tactical-only types can have no galactic kind.
std::string_view kind_of(const GameData& d, objects::TypeIndex i) {
    if (i >= d.types.size()) return {};
    const auto& bits = d.types.behavior_bits(i, objects::BehaviorSet::Union);
    if (bits.test(objects::beh::Projectile)) return "projectile";
    const auto kind = i < d.rules.types.size() ? d.rules.types[i].kind : galactic::UnitKind::Other;
    if (kind == galactic::UnitKind::Planet) return {};
    if (kind != galactic::UnitKind::Other || bits.test(objects::beh::Team) || bits.test(objects::beh::Weapon) ||
        bits.test(objects::beh::Locomotor)) return "unit";
    return {};
}

std::string_view line_text(std::string_view text, uint32_t line) {
    size_t at = 0;
    for (uint32_t l = 1; l < line && at != std::string_view::npos; ++l) {
        at = text.find('\n', at);
        if (at != std::string_view::npos) ++at;
    }
    if (at == std::string_view::npos || at >= text.size()) return {};
    const size_t end = text.find('\n', at);
    return text.substr(at, end == std::string_view::npos ? std::string_view::npos : end - at);
}

bool ident(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

// The name a function defined at `line` has in its source: `function A.b(` / `function A:b(` / `local function f(` or
// `A.b = function(`; "(anonymous)" otherwise.
std::string function_name(std::string_view src) {
    const auto name_at = [&](size_t i) {
        size_t e = i;
        while (e < src.size() && (ident(src[e]) || src[e] == '.' || src[e] == ':')) ++e;
        return std::string(src.substr(i, e - i));
    };
    for (size_t f = src.find("function"); f != std::string_view::npos; f = src.find("function", f + 8)) {
        if ((f > 0 && ident(src[f - 1])) || (f + 8 < src.size() && ident(src[f + 8]))) continue;
        size_t i = f + 8;
        while (i < src.size() && (src[i] == ' ' || src[i] == '\t')) ++i;
        if (i < src.size() && ident(src[i])) return name_at(i);  // function Name(
        size_t b = f;  // Name = function(
        while (b > 0 && (src[b - 1] == ' ' || src[b - 1] == '\t')) --b;
        if (b > 0 && src[b - 1] == '=') {
            --b;
            while (b > 0 && (src[b - 1] == ' ' || src[b - 1] == '\t')) --b;
            size_t s = b;
            while (s > 0 && (ident(src[s - 1]) || src[s - 1] == '.' || src[s - 1] == ':')) --s;
            if (s < b) return std::string(src.substr(s, b - s));
        }
        break;
    }
    return "(anonymous)";
}

void list_scripts(const GameData& d, RunInventory& inv, const ScriptGraph& graph) {
    lua::LuaHost host;
    host.files = d.files.get();
    host.types = &d.types;
    lua::LuaVm compiler(host);
    std::map<std::pair<std::string, bool>, InventoryCall> calls;  // (name, method): sorted, deterministic
    std::vector<uint8_t> bytes;
    std::vector<lua::ChunkFunction> functions;
    for (const auto& [path, script] : graph.scripts) {
        if (!script.mod || !d.files->read(path, bytes)) continue;
        const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        if (!compiler.compile_functions(text, path, functions)) continue;  // the Lua family reports it
        InventoryScript s;
        s.file = path;
        s.reachable = script.reachable;
        for (lua::ChunkFunction& f : functions) {
            InventoryFunction out;
            out.line = f.line;
            out.name = f.line == 0 ? "(main chunk)" : function_name(line_text(text, f.line));
            out.lines = std::move(f.lines);
            s.functions.push_back(std::move(out));
        }
        inv.scripts.push_back(std::move(s));
        if (!script.reachable) continue;
        for (const auto& site : script.bindings) {
            InventoryCall& c = calls[{site.name, site.call.receiver != 0}];
            if (c.sites++ == 0) {
                c.name = site.name;
                c.method = site.call.receiver != 0;
                c.file = path;
                c.line = site.call.line;
            }
        }
    }
    for (auto& [key, c] : calls) inv.calls.push_back(std::move(c));
    std::stable_sort(inv.calls.begin(), inv.calls.end(), [](const InventoryCall& a, const InventoryCall& b) { return a.sites > b.sites; });
}

// The mod's hardpoints that fire a projectile (theirs or a Variant_Of_Existing_Type parent's), from the HardPointDataFiles.xml
// list (the object type database does not hold them); the last definition of a name wins, as the loaders.
void list_hardpoints(const GameData& d, const std::map<std::string, uint32_t, std::less<>>& refs, RunInventory& inv) {
    struct Hardpoint {
        std::string name, variant, projectile, file;
        uint32_t line = 0;
        bool in_mod = false;
    };
    std::map<std::string, Hardpoint, std::less<>> by_name;  // upper-case name
    std::vector<std::string> order;                          // first definition order
    data::for_each_listed_xml(*d.files, "Data\\XML\\HardPointDataFiles.xml", [&](data::ListedXmlFile& file) {
        if (!file.doc || !file.doc->ok()) return;  // the load report's XML findings name it
        const bool in_mod = from_mod(*d.vfs, file.entry.path);
        for (const data::XmlNode hp : file.doc->root().children("HardPoint")) {
            const std::string_view name = ascii_trim(hp.attribute("Name"));
            if (name.empty()) continue;
            const std::string key = ascii_upper(name);
            if (!by_name.contains(key)) order.push_back(key);
            by_name[key] = {std::string(name), ascii_upper(data::xml_values::text(hp, "Variant_Of_Existing_Type")),
                            std::string(data::xml_values::text(hp, "Fire_Projectile_Type")), file.entry.path, hp.line(), in_mod};
        }
    });
    for (const std::string& key : order) {
        const Hardpoint& hp = by_name[key];
        if (!hp.in_mod) continue;
        const Hardpoint* at = &hp;
        for (int depth = 0; at && at->projectile.empty() && !at->variant.empty() && depth < 16; ++depth) {
            const auto it = by_name.find(at->variant);
            at = it == by_name.end() ? nullptr : &it->second;
        }
        if (!at || at->projectile.empty()) continue;  // fires nothing
        InventoryType out;
        out.name = hp.name;
        out.element = "HardPoint";
        out.kind = "hardpoint";
        out.file = hp.file;
        out.line = hp.line;
        if (const auto it = refs.find(key); it != refs.end()) out.refs = it->second;
        inv.types.push_back(std::move(out));
    }
}

void list_types(const GameData& d, RunInventory& inv) {
    const objects::ObjectTypeDatabase& db = d.raw;
    const objects::TypeColumns& t = db.types();
    const objects::FieldColumns& f = db.fields();
    std::vector<int8_t> file_in_mod(db.files().size(), -1);
    const auto mod_type = [&](objects::TypeIndex i) {
        const uint32_t fi = t.file[i];
        if (file_in_mod[fi] < 0) file_in_mod[fi] = static_cast<int8_t>(from_mod(*d.vfs, db.files()[fi].path) ? 1 : 0);
        return file_in_mod[fi] == 1;
    };
    // How many values of the mod's types name each type (squadron and company lists, projectile and hardpoint fields,
    // spawned units ...): how much of the mod depends on it.
    std::map<std::string, uint32_t, std::less<>> refs;  // upper-case name
    for (objects::FieldIndex i = 0; i < f.size(); ++i) {
        if (f.text[i].empty() || !mod_type(f.type[i])) continue;
        for (const std::string_view tok : data::xml_values::split_list(f.text[i], false, true)) ++refs[ascii_upper(tok)];
    }
    for (objects::TypeIndex i = 0; i < t.size(); ++i) {
        if (t.first_definition[i] != i || t.name[i].empty() || !mod_type(i)) continue;
        const std::string_view kind = kind_of(d, i);
        if (kind.empty()) continue;
        InventoryType out;
        out.name = std::string(t.name[i]);
        out.element = std::string(db.element_name(i));
        out.kind = std::string(kind);
        out.file = db.file_of(i);
        out.line = t.line[i];
        if (const auto it = refs.find(ascii_upper(t.name[i])); it != refs.end()) out.refs = it->second;
        if (kind == "unit") {  // resolved: a variant has its parent's lists
            const auto add_ability = [&](std::string_view name) {
                const auto a = ascii_upper(name);
                if (!a.empty() && std::find(out.abilities.begin(), out.abilities.end(), a) == out.abilities.end()) out.abilities.push_back(a);
            };
            for (const auto rec : d.types.get_sub_objects(i, "Unit_Abilities_Data"))
                add_ability(objects::AbilityElement(db, rec).first_text("Type"));
            for (const auto rec : d.types.get_sub_objects(i, "Abilities")) add_ability(db.tag_name(rec));
            for (const std::string_view hp : d.types.get_list(i, "HardPoints")) out.hardpoints.emplace_back(hp);
        }
        inv.types.push_back(std::move(out));
    }
    list_hardpoints(d, refs, inv);
}

void list_story_events(const GameData& d, RunInventory& inv) {
    std::vector<uint8_t> bytes;
    for (const std::string& path : d.vfs->list("Data\\XML\\**.xml")) {
        if (!from_mod(*d.vfs, path) || !d.files->read(path, bytes)) continue;
        const std::string lower = ascii_lower(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        if (lower.find("<event_type>") == std::string::npos) continue;
        const data::XmlDocument doc = data::XmlDocument::parse(bytes, path);
        if (!doc.ok()) continue;
        const size_t slash = path.find_last_of("\\/");
        const std::string plot = ascii_upper(std::string_view(path).substr(slash == std::string::npos ? 0 : slash + 1));
        for (const data::XmlNode ev : doc.root().children()) {
            if (!ascii_iequals(ev.name(), "Event")) continue;
            const std::string_view name = ascii_trim(ev.attribute("Name"));
            if (name.empty()) continue;
            inv.story_events.push_back({plot, std::string(name), path, ev.line()});
        }
    }
}

}  // namespace

void list_run_inventory(const GameData& d, ModCheckReport& r, const ScriptGraph& graph) {
    RunInventory& inv = r.audit.inventory;
    list_scripts(d, inv, graph);
    list_types(d, inv);
    list_story_events(d, inv);
    inv.ran = true;
}

}  // namespace alamo::game::mod_check_detail
