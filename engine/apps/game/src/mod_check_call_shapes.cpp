// Mod check, audit family "call shapes" (mod_check_detail.hpp, docs/MODS.md "Audit"): the mod's own calls of engine
// bindings whose argument count, literal type, receiver syntax or use of the result may differ from retail's argument
// contract, from the Lua static scan (lua::scan_script call sites) and the binding table's argument columns.
#include "mod_check_detail.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "alamo/core/ascii.hpp"
#include "alamo/vfs/vfs.hpp"

#include "alamo/lua/bindings.hpp"
#include "alamo/lua/script_loader.hpp"

namespace alamo::game::mod_check_detail {

bool under_script_root(std::string_view path) {
    return std::any_of(lua::script_roots().begin(), lua::script_roots().end(), [&](std::string_view root) {
        return path.size() > root.size() && iequals(path.substr(0, root.size()), root);
    });
}

namespace {

std::string key_of(const lua::BindingInfo& b) {
    return b.kind == lua::BindingKind::Global ? std::string(b.name) : std::string(b.cls) + "." + b.name;
}

std::string range_text(lua::ArgRange r) {
    if (r.max == lua::kArgsAny) return std::to_string(r.min) + " or more";
    return r.min == r.max ? std::to_string(r.min) : std::to_string(r.min) + " to " + std::to_string(r.max);
}

bool from_mod(const vfs::Vfs& v, const std::string& path) {
    const auto res = v.resolve(path);  // the copy the game reads
    const vfs::Layer* layer = res ? v.layer_of(*res) : nullptr;
    return layer && layer->from_mod();
}

// A script sees its own definitions and those of its transitive literal requires. Resolve once along LUA_PATH.
struct Script {
    lua::ScriptScan scan;
    std::vector<std::string> dependencies;
    bool mod = false;
};
using Scripts = std::map<std::string, Script>;

Scripts scan_scripts(const vfs::Vfs& v) {
    Scripts scripts;
    std::map<std::string, std::string> resolved;
    std::vector<uint8_t> bytes;
    for (const std::string& path : v.list("Data\\Scripts\\**.lua")) {
        if (!under_script_root(path) || !v.read(path, bytes) || lua::is_bytecode(bytes)) continue;
        const auto file = normalize_path(path);
        Script& s = scripts[file];
        s.mod = from_mod(v, path);
        s.scan.collect_sites = true;
        s.scan.object_context = file.starts_with("DATA\\SCRIPTS\\GAMEOBJECT\\");
        lua::scan_script(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), s.scan);
        for (const auto& name : s.scan.required_scripts) {
            auto [it, inserted] = resolved.try_emplace(name);
            if (inserted) it->second = normalize_path(lua::read_script(v, name, bytes));
            if (!it->second.empty()) s.dependencies.push_back(it->second);
        }
    }
    return scripts;
}

struct Definitions {
    std::set<std::string_view> globals, fields;
    Definitions(const Scripts& scripts, const Script& root) {
        std::set<const Script*> seen;
        std::vector<const Script*> pending{&root};
        while (!pending.empty()) {
            const auto* s = pending.back();
            pending.pop_back();
            if (!seen.insert(s).second) continue;
            globals.insert(s->scan.defined.begin(), s->scan.defined.end());
            fields.insert(s->scan.defined_fields.begin(), s->scan.defined_fields.end());
            for (const auto& file : s->dependencies)
                if (const auto it = scripts.find(file); it != scripts.end()) pending.push_back(&it->second);
        }
    }
};

// The rows a call can reach before filtering by the receiver class.
struct Rows {
    std::map<std::string, const lua::BindingInfo*, std::less<>> globals;
    std::map<std::string, std::vector<const lua::BindingInfo*>, std::less<>> methods;
    Rows() {
        for (const lua::BindingInfo& b : lua::binding_table()) {
            if (!lua::binding_implemented(b)) continue;
            if (b.kind == lua::BindingKind::Method) methods[b.name].push_back(&b);
            else if (!lua::is_host_value_global(b.name)) globals.emplace(b.name, &b);
        }
    }
};

// On `n` arguments, over every row: "accepts" / "rejects" when retail's count messages of all rows agree, else "unknown".
std::string retail_on(const std::vector<const lua::BindingInfo*>& rows, uint32_t n) {
    bool accepts = true, rejects = true;
    for (const lua::BindingInfo* b : rows) {
        if (!b->retail_known) return "unknown";
        (b->retail_args.accepts(n) ? rejects : accepts) = false;
    }
    return accepts ? "accepts" : rejects ? "rejects" : "unknown";
}

// Retail's result over every row (lua_api.json `returns`): "none" when every row returns no value, "returns" when every
// row returns one or more, else "unknown".
std::string retail_result(const std::vector<const lua::BindingInfo*>& rows) {
    bool none = true, some = true;
    for (const lua::BindingInfo* b : rows) {
        if (b->retail_returns == lua::kRetailReturnsUnknown) return "unknown";
        (b->retail_returns ? none : some) = false;
    }
    return none ? "none" : some ? "returns" : "unknown";
}

struct Shape {
    std::string file;
    lua::CallSite site;
};

const char* use_name(lua::CallUse u) {
    return u == lua::CallUse::Indexed ? "indexed" : u == lua::CallUse::Used ? "used" : "dropped";
}

void add(CallShapes& out, const Shape& s, std::string kind, std::string binding, uint32_t args, std::string retail, std::string text) {
    out.findings.push_back(
        {s.file, s.site.line, std::move(kind), std::move(binding), args, std::move(retail), use_name(s.site.use), std::move(text)});
}

void judge(CallShapes& out, const Shape& s, const std::vector<const lua::BindingInfo*>& rows) {
    const lua::CallSite& c = s.site;
    const std::string binding = rows.size() == 1 ? key_of(*rows[0]) : c.name;
    const bool colon = c.receiver == ':';
    const uint32_t n = c.args + (colon ? 1 : 0) - (c.variable ? 1 : 0);
    const char* receiver_note = colon ? "; called with ':', so the receiver is argument 1" : "";
    if (c.variable) {
        // The last argument may supply zero results. Only an exceeded upper bound proves a rejection.
        const bool port = std::all_of(rows.begin(), rows.end(), [&](const auto* b) {
            return b->args.max != lua::kArgsAny && n > b->args.max;
        });
        const bool retail = std::all_of(rows.begin(), rows.end(), [&](const auto* b) {
            return b->retail_known && b->retail_args.max != lua::kArgsAny && n > b->retail_args.max;
        });
        if (port || retail)
            add(out, s, port ? "rejected" : "retail_rejects", binding, n, retail ? "rejects" : "unknown",
                binding + " with at least " + std::to_string(n) + " arguments exceeds " +
                    (port ? "the port's" : "retail's") + " maximum" + receiver_note);
    } else {
        const bool rejected = std::all_of(rows.begin(), rows.end(), [&](const auto* b) { return !b->args.accepts(n); });
        const bool ignored = std::all_of(rows.begin(), rows.end(), [&](const auto* b) {
            return b->args.accepts(n) && b->args_read != lua::kArgsAny && n > b->args_read && b->retail_known && b->retail_args.accepts(n);
        });
        const std::string retail = retail_on(rows, n);
        if (rejected) {
            add(out, s, "rejected", binding, n, retail,
                binding + " with " + std::to_string(n) + " arguments: the port takes " + range_text(rows[0]->args) + ", retail's count " +
                    (retail == "unknown" ? std::string("is not recovered") : retail == "accepts" ? "accepts it" : "rejects it too") +
                    receiver_note);
        } else if (retail == "rejects" && std::all_of(rows.begin(), rows.end(), [&](const auto* b) { return b->args.accepts(n); })) {
            add(out, s, "retail_rejects", binding, n, retail,
                binding + " with " + std::to_string(n) + " arguments: the port runs it, retail's count " +
                    range_text(rows[0]->retail_args) + " stops the script" + receiver_note);
        } else if (ignored) {
            add(out, s, "ignored", binding, n, retail,
                binding + " with " + std::to_string(n) + " arguments: the port reads " + std::to_string(rows[0]->args_read) +
                    ", retail's count admits " + std::to_string(n) + receiver_note);
        }
    }
    for (uint32_t i = 0; i < c.literals.size(); ++i) {
        if (c.literals[i].empty()) continue;
        const uint32_t position = i + (colon ? 2 : 1);
        const auto expected = lua::retail_argument_type(key_of(*rows.front()), position);
        if (expected.empty() || expected == c.literals[i]) continue;
        if (std::all_of(rows.begin() + 1, rows.end(), [&](const auto* b) {
                return lua::retail_argument_type(key_of(*b), position) == expected;
            })) {
            add(out, s, "literal_type", binding, n, "rejects",
                binding + " argument " + std::to_string(position) + " is " + std::string(c.literals[i]) +
                    ", retail expects " + std::string(expected) + receiver_note);
            break;
        }
    }
    if (c.use == lua::CallUse::Discarded) return;
    const std::string retail = retail_result(rows);
    const std::string value = std::string("the value of ") + binding + " is " +
                              (c.use == lua::CallUse::Indexed ? "indexed or called" : "used");
    if (std::none_of(rows.begin(), rows.end(), [](const auto* b) { return b->returns; }) && retail != "none")
        add(out, s, "no_result", binding, n, retail,
            value + "; the port binding returns nothing (nil), " +
                (retail == "returns" ? "retail's returns a value" : "retail's return count is not recovered"));
    else if (std::all_of(rows.begin(), rows.end(), [](const auto* b) { return b->traced && b->returns; }) && retail == "none")
        add(out, s, "extra_result", binding, n, retail, value + "; the port binding returns a value, retail's returns nothing (nil)");
}

}  // namespace

void check_call_shapes(const GameData& d, ModCheckReport& r) {
    if (!d.vfs || !vfs::has_mod_layer(*d.vfs)) return;
    const vfs::Vfs& v = *d.vfs;
    CallShapes& out = r.audit.call_shapes;
    out.ran = true;
    Scripts scripts = scan_scripts(v);
    std::vector<Shape> sites;
    for (auto& [file, script] : scripts) {
        if (!script.mod) continue;
        ++out.scripts;
        const Definitions defined(scripts, script);
        for (auto& c : script.scan.sites) {
            if ((c.receiver ? defined.fields : defined.globals).contains(c.name)) continue;
            sites.push_back({file, std::move(c)});
        }
    }
    const Rows rows;
    struct Called {
        const Shape* first = nullptr;
        uint32_t calls = 0;
        std::vector<const lua::BindingInfo*> rows;
    };
    std::map<std::string, Called> called;  // by Lua name and receiver kind: sorted, deterministic
    for (const Shape& s : sites) {
        std::vector<const lua::BindingInfo*> reach;
        if (s.site.receiver == 0) {
            const auto it = rows.globals.find(s.site.name);
            if (it == rows.globals.end()) continue;
            reach = {it->second};
        } else {
            const auto it = rows.methods.find(s.site.name);
            if (it == rows.methods.end()) continue;
            reach = it->second;
            if (!s.site.receiver_class.empty()) {
                std::erase_if(reach, [&](const auto* b) { return b->cls != s.site.receiver_class; });
                if (reach.empty()) continue;
            }
        }
        ++out.engine_calls;
        judge(out, s, reach);
        Called& c = called[reach.size() == 1 ? key_of(*reach.front()) : "." + s.site.name];
        if (c.calls++ == 0) c.first = &s, c.rows = reach;
    }
    for (const auto& [name, c] : called) {
        if (!std::all_of(c.rows.begin(), c.rows.end(), [](const auto* b) { return b->retail_known && !(b->args == b->retail_args); }))
            continue;
        const lua::BindingInfo& b = *c.rows[0];
        const std::string binding = c.rows.size() == 1 ? key_of(b) : std::string(b.name);
        add(out, *c.first, "range_differs", binding, 0, "differs",
            binding + ": the port takes " + range_text(b.args) + " arguments, retail's count message " + range_text(b.retail_args) +
                (c.rows.size() > 1 ? " (" + key_of(b) + "; " + std::to_string(c.rows.size()) + " classes)" : std::string()) + "; " +
                std::to_string(c.calls) + " calls in the mod");
    }
    std::stable_sort(out.findings.begin(), out.findings.end(), [](const CallShapeFinding& a, const CallShapeFinding& b) {
        return std::tie(a.file, a.line) < std::tie(b.file, b.line);
    });
}

}  // namespace alamo::game::mod_check_detail
