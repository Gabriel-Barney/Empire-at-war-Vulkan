// Mod check, audit family "call shapes" (mod_check_detail.hpp, docs/MODS.md "Audit"): the mod's own calls of engine
// bindings whose argument count, literal type, receiver syntax or use of the result may differ from retail's argument
// contract, from the Lua static scan (lua::scan_script call sites) and the binding table's argument columns.
#include "mod_check_detail.hpp"
#include "mod_check_scripts.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "alamo/ai/ai_lua_runtime.hpp"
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

// A script sees its own definitions and those of its transitive literal requires.
using Scripts = std::map<std::string, Script>;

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

void resolve_bindings(Scripts& scripts) {
    const Rows rows;
    for (auto& [file, script] : scripts) {
        if (!script.mod) continue;
        const Definitions defined(scripts, script);
        for (auto& call : script.scan.sites) {
            if ((call.receiver ? defined.fields : defined.globals).contains(call.name)) continue;
            std::vector<const lua::BindingInfo*> reach;
            if (!call.receiver) {
                const auto it = rows.globals.find(call.name);
                if (it == rows.globals.end()) continue;
                reach = {it->second};
            } else {
                const auto it = rows.methods.find(call.name);
                if (it == rows.methods.end()) continue;
                reach = it->second;
                if (!call.receiver_class.empty()) {
                    std::erase_if(reach, [&](const auto* b) { return b->cls != call.receiver_class; });
                    if (reach.empty()) continue;
                }
            }
            const std::string name = reach.size() == 1 ? key_of(*reach.front()) : call.name;
            script.bindings.push_back({file, name, std::move(call), std::move(reach)});
        }
        script.scan.sites.clear();
    }
}

const char* use_name(lua::CallUse u) {
    return u == lua::CallUse::Indexed ? "indexed" : u == lua::CallUse::Used ? "used" : "dropped";
}

void add(CallShapes& out, const BindingSite& s, std::string kind, std::string binding, uint32_t args, std::string retail, std::string text) {
    out.findings.push_back(
        {s.file, s.call.line, std::move(kind), std::move(binding), args, std::move(retail), use_name(s.call.use), std::move(text)});
}

void judge(CallShapes& out, const BindingSite& s) {
    const auto& rows = s.rows;
    const auto& c = s.call;
    const auto& binding = s.name;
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

void ScriptGraph::load(const GameData& d, const ModCheckReport& r) {
    const auto& v = *d.vfs;
    const auto base = base_game_vfs(r);
    std::map<std::string, std::string> resolved;
    std::vector<uint8_t> bytes;
    const auto resolve = [&](const std::string& name) -> const std::string& {
        auto [it, inserted] = resolved.try_emplace(name);
        if (inserted) it->second = normalize_path(lua::read_script(v, name, bytes));
        return it->second;
    };
    auto pending = ai::list_plan_files([&](std::string_view glob) { return v.list(glob); });
    for (const auto& name : xml_script_roots(d)) pending.push_back(resolve(name));
    for (const std::string& path : v.list("Data\\Scripts\\**.lua")) {
        if (!under_script_root(path) || !v.read(path, bytes)) continue;
        const auto file = normalize_path(path);
        const bool mod = from_mod(v, path);
        const bool vanilla = !mod || (base && base->exists(file));
        const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        if (!vanilla && definition_stub(text)) continue;
        Script& s = scripts[file];
        s.mod = mod;
        if (vanilla || file.starts_with("DATA\\SCRIPTS\\EVALUATORS\\")) pending.push_back(file);
        if (lua::is_bytecode(bytes)) continue;
        s.scan.collect_sites = true;
        s.scan.object_context = file.starts_with("DATA\\SCRIPTS\\GAMEOBJECT\\");
        lua::scan_script(text, s.scan);
        for (const auto& name : s.scan.required_scripts)
            if (const auto& dep = resolve(name); !dep.empty()) s.dependencies.push_back(dep);
    }
    while (!pending.empty()) {
        const auto it = scripts.find(pending.back());
        pending.pop_back();
        if (it == scripts.end() || it->second.reachable) continue;
        Script& s = it->second;
        s.reachable = true;
        pending.insert(pending.end(), s.dependencies.begin(), s.dependencies.end());
    }
    resolve_bindings(scripts);
}

void check_call_shapes(const ScriptGraph& graph, ModCheckReport& r) {
    CallShapes& out = r.audit.call_shapes;
    out.ran = true;
    struct Called {
        const BindingSite* first = nullptr;
        uint32_t calls = 0;
    };
    std::map<std::string, Called> called;
    for (const auto& [file, script] : graph.scripts) {
        if (!script.mod) continue;
        ++out.scripts;
        for (const auto& site : script.bindings) {
            ++out.engine_calls;
            judge(out, site);
            auto& c = called[(site.call.receiver ? "." : "") + site.name];
            if (c.calls++ == 0) c.first = &site;
        }
    }
    for (const auto& [name, c] : called) {
        const auto& rows = c.first->rows;
        if (!std::all_of(rows.begin(), rows.end(), [](const auto* b) { return b->retail_known && !(b->args == b->retail_args); }))
            continue;
        const lua::BindingInfo& b = *rows[0];
        const auto& binding = c.first->name;
        add(out, *c.first, "range_differs", binding, 0, "differs",
            binding + ": the port takes " + range_text(b.args) + " arguments, retail's count message " + range_text(b.retail_args) +
                (rows.size() > 1 ? " (" + key_of(b) + "; " + std::to_string(rows.size()) + " classes)" : std::string()) + "; " +
                std::to_string(c.calls) + " calls in the mod");
    }
    std::stable_sort(out.findings.begin(), out.findings.end(), [](const CallShapeFinding& a, const CallShapeFinding& b) {
        return std::tie(a.file, a.line) < std::tie(b.file, b.line);
    });
}

}  // namespace alamo::game::mod_check_detail
