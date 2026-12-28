// Reads the stack and the values of a stopped script (debug_inspect.hpp).
#include "debug_inspect.hpp"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <tuple>
#include <utility>

#include "alamo/core/utf8.hpp"
#include "debug_expr.hpp"
#include "vm_internal.hpp"

// Lua internals (the patched copies in the build dir). Included last, as in vm_persist.cpp.
#include "ldebug.h"
#include "lfunc.h"
#include "lobject.h"
#include "lstate.h"
#include "ltable.h"

namespace alamo::lua::debug {

namespace {

// limit: guard a table list the client can still show; the rest is counted in one last entry
constexpr size_t kMaxFields = 5000;

const CallInfo& call_info(const Frame& f) { return f.L->base_ci[f.ci]; }

const LClosure* lua_function(const Frame& f) {
    if (f.ci == 0) return nullptr;  // lost to a tail call
    const Closure* c = ci_func(&call_info(f));
    return c->c.isC ? nullptr : &c->l;
}

std::string quoted(std::string_view s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\0') out += "\\0";
        else if (c == '"' || c == '\\') (out += '\\') += c;
        else out += c;
    }
    return out + '"';
}

std::string_view string_of(const TObject& o) { return {svalue(&o), tsvalue(&o)->tsv.len}; }

// Lists sort booleans, numbers and strings, then the other keys in the table's own (reproducible) order.
std::tuple<int, lua_Number, std::string_view> key_order(const TObject& key) {
    if (ttisboolean(&key)) return {0, static_cast<lua_Number>(bvalue(&key)), {}};
    if (ttisnumber(&key)) return {1, nvalue(&key), {}};
    if (ttisstring(&key)) return {2, 0, string_of(key)};
    return {3, 0, {}};
}

template <class Visit>
void each_field(const Table& t, Visit visit) {
    for (int i = 0; i < t.sizearray; ++i) {
        TObject key;
        setnvalue(&key, i + 1);
        if (!ttisnil(&t.array[i])) visit(key, t.array[i]);
    }
    for (int i = 0; i < sizenode(&t); ++i) {
        const Node* n = gnode(&t, i);
        if (!ttisnil(gval(n))) visit(*gkey(n), *gval(n));
    }
}

void add_lines(const Proto* p, std::vector<int>& lines) {
    lines.insert(lines.end(), p->lineinfo, p->lineinfo + p->sizelineinfo);
    for (int i = 0; i < p->sizep; ++i) add_lines(p->p[i], lines);
}

}  // namespace

bool code_lines(std::string_view script, std::vector<int>& lines, std::string& error) {
    lines.clear();
    detail::install_lua_hooks();
    lua_State* L = lua_open();  // a state of its own: called on the server's thread
    if (!L) return false;
    const bool compiled = luaL_loadbuffer(L, script.data(), script.size(), "@script") == 0;
    if (compiled) add_lines(clvalue(L->top - 1)->l.p, lines);
    else error = lua_tostring(L, -1);
    lua_close(L);
    std::ranges::sort(lines);
    return compiled;
}

std::string to_utf8(std::string_view text) {
    std::string out;
    for (size_t i = 0; i < text.size();) {
        const size_t n = utf8_sequence(text, i);
        if (n == 0) append_utf8(out, static_cast<uint8_t>(text[i]));
        else out += text.substr(i, n);
        i += n == 0 ? 1 : n;
    }
    return out;
}

Inspector::Inspector(std::span<const Running> running) {
    for (size_t r = running.size(); r-- > 0;) {
        const Running& entry = running[r];
        // A later entry on the same state (a binding that called back into Lua) owns the frames above its base.
        int top = INT_MAX;
        for (size_t later = r + 1; later < running.size() && top == INT_MAX; ++later)
            if (running[later].L == entry.L) top = running[later].base;
        bool listed = false;
        lua_Debug ar;
        for (int level = 0; lua_getstack(entry.L, level, &ar); ++level) {
            if (ar.i_ci == 0) {
                if (listed) frames_.push_back({entry.L, entry.vm, 0, "(tail call)", {}, 0});
                continue;
            }
            listed = ar.i_ci > entry.base && ar.i_ci <= top;
            if (!listed) continue;
            lua_getinfo(entry.L, "Snl", &ar);
            Frame f{entry.L, entry.vm, ar.i_ci, ar.name ? ar.name : "", {}, 0};
            if (f.name.empty()) f.name = *ar.what == 'm' ? "main chunk" : "(anonymous)";
            if (*ar.source == '@') f.script = ar.source + 1;
            if (ar.currentline > 0) f.line = ar.currentline;
            frames_.push_back(std::move(f));
        }
    }
}

int Inspector::add(List list) {
    lists_.push_back(std::move(list));
    return static_cast<int>(lists_.size());
}

std::vector<Scope> Inspector::scopes(int frame) {
    const Frame& f = frames_.at(static_cast<size_t>(frame));
    const LClosure* function = lua_function(f);
    if (!function) return {};
    return {{"Locals", add([this, &f] { return locals(f); })},
            {"Upvalues", add([this, &f] { return upvalues(f); })},
            {"Globals", add([this, &f, function] { return fields(*hvalue(&function->g), *f.vm); })}};
}

std::vector<Variable> Inspector::variables(int reference) {
    const List list = lists_.at(static_cast<size_t>(reference) - 1);  // a copy: listing adds the children's lists
    return list();
}

Variable Inspector::evaluate(int frame, const std::string& expression) {
    const Frame& f = frames_.at(static_cast<size_t>(std::max(frame, 0)));
    const Value v = Expression(expression).evaluate({f.L, frame < 0 ? 0 : f.ci});
    if (v.object) return describe({}, *v.object, *f.vm);
    if (v.type() == LUA_TSTRING) return {{}, quoted(v.string()), "string", 0};
    TObject computed;
    v.store(computed);
    return describe({}, computed, *f.vm);
}

Variable Inspector::describe(std::string name, const TObject& value, LuaVm::Impl& vm) {
    Variable v{std::move(name), {}, lua_typename(vm.L, ttype(&value)), 0};
    switch (ttype(&value)) {
    case LUA_TNIL: v.value = "nil"; break;
    case LUA_TBOOLEAN: v.value = bvalue(&value) ? "true" : "false"; break;
    case LUA_TNUMBER: v.value = number_text(nvalue(&value)); break;
    case LUA_TSTRING: v.value = quoted(string_of(value)); break;
    case LUA_TTABLE: {
        const Table* t = hvalue(&value);
        size_t n = 0;
        each_field(*t, [&](const TObject&, const TObject&) { ++n; });
        v.value = n == 0 ? "{}" : "{" + std::to_string(n) + (n == 1 ? " field}" : " fields}");
        if (n > 0) v.children = add([this, t, &vm] { return fields(*t, vm); });
        break;
    }
    case LUA_TFUNCTION: {
        const Closure* c = clvalue(&value);
        v.value = "engine function";
        if (!c->c.isC) {
            const Proto* p = c->l.p;
            const char* source = getstr(p->source);
            v.value = "function";
            if (*source == '@') v.value += " " + std::string(source + 1) + ":" + std::to_string(p->lineDefined);
        }
        break;
    }
    case LUA_TUSERDATA: {
        char buf[320] = "userdata";
        const Udata* u = uvalue(&value);
        if (u->uv.len == sizeof(detail::Ud)) detail::describe_userdata(vm, *reinterpret_cast<const detail::Ud*>(u + 1), buf, sizeof buf);
        v.value = buf;
        break;
    }
    default: v.value = v.type;
    }
    return v;
}

std::vector<Variable> Inspector::locals(const Frame& f) {
    std::vector<Variable> out;
    const CallInfo& ci = call_info(f);
    const Proto* p = lua_function(f)->p;
    const int pc = current_pc(ci);
    for (int n = 1; const char* name = luaF_getlocalname(p, n, pc); ++n) {
        if (*name == '(') continue;  // a loop's internal state
        std::erase_if(out, [&](const Variable& v) { return v.name == name; });  // hidden by this one
        out.push_back(describe(name, ci.base[n - 1], *f.vm));
    }
    return out;
}

std::vector<Variable> Inspector::upvalues(const Frame& f) {
    std::vector<Variable> out;
    const LClosure* function = lua_function(f);
    for (int i = 0; i < function->nupvalues; ++i) {
        const bool named = i < function->p->sizeupvalues;
        out.push_back(describe(named ? getstr(function->p->upvalues[i]) : "(upvalue " + std::to_string(i + 1) + ")",
                               *function->upvals[i]->v, *f.vm));
    }
    return out;
}

std::vector<Variable> Inspector::fields(const Table& table, LuaVm::Impl& vm) {
    std::vector<std::pair<TObject, const TObject*>> found;
    each_field(table, [&](const TObject& key, const TObject& value) { found.emplace_back(key, &value); });
    std::ranges::stable_sort(found, {}, [](const auto& field) { return key_order(field.first); });
    std::vector<Variable> out;
    for (const auto& [key, value] : found) {
        if (out.size() == kMaxFields) {
            out.push_back({"...", std::to_string(found.size() - kMaxFields) + " more", {}, 0});
            break;
        }
        std::string name = ttisstring(&key) ? std::string(string_of(key)) : "[" + describe({}, key, vm).value + "]";
        out.push_back(describe(std::move(name), *value, vm));
    }
    if (table.metatable && table.metatable != hvalue(defaultmeta(vm.L))) {
        TObject metatable;
        sethvalue(&metatable, table.metatable);
        out.push_back(describe("(metatable)", metatable, vm));
    }
    return out;
}

}  // namespace alamo::lua::debug
