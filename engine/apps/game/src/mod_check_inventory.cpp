// Mod check, audit input "run inventory" (mod_check_detail.hpp, docs/MODS.md "Audit", run coverage): the mod's own
// content a headless run can reach - its scripts with the lines each function holds code on, the engine bindings its
// scripts call, its unit, projectile and hardpoint types, and its story events. tools/modaudit/run_audit.py compares it
// with the alamo.run_coverage documents of the corpus runs; this file only lists.
#include "mod_check_detail.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/core/ascii.hpp"
#include "alamo/data/xml_list.hpp"
#include "alamo/data/xml_values.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/vfs/vfs.hpp"

#ifdef ALAMO_GAME_HAVE_LUA_VM
#include "alamo/lua/bindings.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/lua/script_loader.hpp"
#endif

namespace alamo::game::mod_check_detail {

namespace {

// The copy the game reads comes from a mod (loose, or in a MEG the mod mounts).
bool from_mod(const vfs::Vfs& v, std::string_view path) {
    const auto res = v.resolve(path);
    const vfs::Layer* layer = res ? v.layer_of(*res) : nullptr;
    return layer && layer->from_mod();
}

// The object kinds a run fields; the other elements (planets, props, markers, factions ...) are not listed.
constexpr std::string_view kUnitElements[] = {"SpaceUnit",  "UniqueUnit",     "HeroUnit",       "Squadron",
                                              "StarBase",   "GroundInfantry", "GroundVehicle",  "GroundCompany",
                                              "HeroCompany", "TransportUnit", "GroundStructure", "SpecialStructure"};

std::string_view kind_of(std::string_view element) {
    if (ascii_iequals(element, "Projectile")) return "projectile";
    for (const std::string_view e : kUnitElements)
        if (ascii_iequals(element, e)) return "unit";
    return {};
}

uint32_t line_of(std::string_view text, size_t at) {
    return static_cast<uint32_t>(1 + std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(at), '\n'));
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

#ifdef ALAMO_GAME_HAVE_LUA_VM
// The first line of `text` where `name` is called (`name(`, `name "`, `name {`, after a word boundary), else 0. A plain
// text search: a call inside a comment can be the one found.
uint32_t first_call_line(std::string_view text, std::string_view name) {
    for (size_t at = text.find(name); at != std::string_view::npos; at = text.find(name, at + 1)) {
        if (at > 0 && ident(text[at - 1])) continue;
        size_t i = at + name.size();
        if (i < text.size() && ident(text[i])) continue;
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
        if (i < text.size() && (text[i] == '(' || text[i] == '"' || text[i] == '\'' || text[i] == '{')) return line_of(text, at);
    }
    return 0;
}

void list_scripts(const GameData& d, RunInventory& inv) {
    lua::LuaHost host;
    host.files = d.files.get();
    host.types = &d.types;
    lua::LuaVm compiler(host);
    std::set<std::string, std::less<>> globals, methods;  // the names of the engine's bindings
    for (const lua::BindingInfo& b : lua::binding_table()) (b.kind == lua::BindingKind::Global ? globals : methods).emplace(b.name);
    std::map<std::pair<std::string, bool>, InventoryCall> calls;  // (name, method): sorted, deterministic
    std::vector<uint8_t> bytes;
    std::vector<lua::ChunkFunction> functions;
    for (const std::string& path : d.vfs->list("Data\\Scripts\\**.lua")) {
        if (!from_mod(*d.vfs, path) || !d.files->read(path, bytes)) continue;
        const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        if (!compiler.compile_functions(text, path, functions)) continue;  // the Lua family reports it
        InventoryScript s;
        s.file = path;
        for (lua::ChunkFunction& f : functions) {
            InventoryFunction out;
            out.line = f.line;
            out.name = f.line == 0 ? "(main chunk)" : function_name(line_text(text, f.line));
            out.lines = std::move(f.lines);
            s.functions.push_back(std::move(out));
        }
        inv.scripts.push_back(std::move(s));
        if (lua::is_bytecode({bytes.data(), bytes.size()})) continue;
        lua::ScriptScan scan;
        lua::scan_script(text, scan);
        for (const bool method : {false, true})
            for (const auto& [name, sites] : method ? scan.method_calls : scan.global_calls) {
                if (!(method ? methods : globals).contains(name)) continue;
                InventoryCall& c = calls[{name, method}];
                if (c.sites == 0) {
                    c.name = name;
                    c.method = method;
                    c.file = path;
                    c.line = first_call_line(text, name);
                }
                c.sites += sites;
            }
    }
    for (auto& [key, c] : calls) inv.calls.push_back(std::move(c));
    std::stable_sort(inv.calls.begin(), inv.calls.end(), [](const InventoryCall& a, const InventoryCall& b) { return a.sites > b.sites; });
}
#endif

// The text of the direct child `tag` of field `rec` ("" if none).
std::string_view child_text(const objects::ObjectTypeDatabase& db, objects::FieldIndex rec, std::string_view tag) {
    const objects::FieldColumns& f = db.fields();
    for (objects::FieldIndex i = rec + 1; i < f.size() && f.depth[i] > f.depth[rec]; ++i)
        if (f.parent[i] == rec && ascii_iequals(db.tag_name(i), tag)) return ascii_trim(f.text[i]);
    return {};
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
        const std::string_view kind = kind_of(db.element_name(i));
        if (kind.empty()) continue;
        InventoryType out;
        out.name = std::string(t.name[i]);
        out.element = std::string(db.element_name(i));
        out.kind = std::string(kind);
        out.file = db.file_of(i);
        out.line = t.line[i];
        if (const auto it = refs.find(ascii_upper(t.name[i])); it != refs.end()) out.refs = it->second;
        if (kind == "unit" && i < d.types.size()) {  // resolved: a variant has its parent's lists
            for (const objects::FieldIndex rec : d.types.get_sub_objects(i, "Unit_Abilities_Data")) {
                const std::string a = ascii_upper(child_text(db, rec, "Type"));
                if (!a.empty() && std::find(out.abilities.begin(), out.abilities.end(), a) == out.abilities.end()) out.abilities.push_back(a);
            }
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

void list_run_inventory(const GameData& d, ModCheckReport& r) {
    if (!d.vfs || !d.files || !vfs::has_mod_layer(*d.vfs)) return;
    RunInventory& inv = r.audit.inventory;
#ifdef ALAMO_GAME_HAVE_LUA_VM
    list_scripts(d, inv);
#endif
    list_types(d, inv);
    list_story_events(d, inv);
    inv.ran = true;
}

}  // namespace alamo::game::mod_check_detail
