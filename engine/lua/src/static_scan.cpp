// Static scan of Lua 5.0 sources: called / defined names, classified against the binding table.
#include <algorithm>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "alamo/lua/bindings.hpp"
#include "alamo/lua/script_loader.hpp"

namespace alamo::lua {

namespace {

enum class Tok : uint8_t { Name, String, Number, Punct };

struct Token {
    Tok kind;
    std::string_view text;
};

bool is_ident_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool is_ident(char c) { return is_ident_start(c) || (c >= '0' && c <= '9'); }

// Lua 5.0 long bracket [[ ... ]] (nests in 5.0). `i` points at the first '['; returns the index
// after the closing "]]" (or the end).
size_t skip_long(std::string_view s, size_t i) {
    int depth = 0;
    while (i < s.size()) {
        if (s[i] == '[' && i + 1 < s.size() && s[i + 1] == '[') {
            ++depth;
            i += 2;
        } else if (s[i] == ']' && i + 1 < s.size() && s[i + 1] == ']') {
            i += 2;
            if (--depth == 0) return i;
        } else {
            ++i;
        }
    }
    return i;
}

std::vector<Token> lex(std::string_view s) {
    std::vector<Token> out;
    size_t i = 0;
    while (i < s.size()) {
        const char c = s[i];
        if (c == '-' && i + 1 < s.size() && s[i + 1] == '-') {
            if (i + 3 < s.size() && s[i + 2] == '[' && s[i + 3] == '[') {
                i = skip_long(s, i + 2);
            } else {
                while (i < s.size() && s[i] != '\n') ++i;
            }
        } else if (c == '[' && i + 1 < s.size() && s[i + 1] == '[') {
            const size_t start = i;
            i = skip_long(s, i);
            out.push_back({Tok::String, s.substr(start, i - start)});
        } else if (c == '"' || c == '\'') {
            const size_t start = i++;
            while (i < s.size() && s[i] != c && s[i] != '\n') i += (s[i] == '\\' && i + 1 < s.size()) ? 2 : 1;
            if (i < s.size()) ++i;
            out.push_back({Tok::String, s.substr(start, i - start)});
        } else if (is_ident_start(c)) {
            const size_t start = i;
            while (i < s.size() && is_ident(s[i])) ++i;
            out.push_back({Tok::Name, s.substr(start, i - start)});
        } else if (c >= '0' && c <= '9') {
            const size_t start = i;
            while (i < s.size() && (is_ident(s[i]) || s[i] == '.')) ++i;
            out.push_back({Tok::Number, s.substr(start, i - start)});
        } else if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            ++i;
        } else {
            size_t len = 1;
            if (i + 1 < s.size()) {
                const std::string_view two = s.substr(i, 2);
                if (two == "==" || two == "~=" || two == "<=" || two == ">=" || two == "..") len = 2;
                if (two == ".." && i + 2 < s.size() && s[i + 2] == '.') len = 3;
            }
            out.push_back({Tok::Punct, s.substr(i, len)});
            i += len;
        }
    }
    return out;
}

constexpr std::string_view kKeywords[] = {"and",   "break", "do",     "else", "elseif", "end",   "false",
                                          "for",   "function", "if",  "in",   "local",  "nil",   "not",
                                          "or",    "repeat", "return", "then", "true",  "until", "while"};
bool is_keyword(std::string_view s) {
    return std::find(std::begin(kKeywords), std::end(kKeywords), s) != std::end(kKeywords);
}

constexpr std::string_view kLibraries[] = {"coroutine", "debug", "io", "math", "os", "string", "table", "_G"};
bool is_library(std::string_view s) {
    return std::find(std::begin(kLibraries), std::end(kLibraries), s) != std::end(kLibraries);
}

constexpr std::string_view kBuiltins[] = {
    "assert", "collectgarbage", "dofile",   "error",  "gcinfo",   "getfenv", "getmetatable", "ipairs",
    "loadfile", "loadstring",   "newproxy", "next",   "pairs",    "pcall",   "print",        "rawequal",
    "rawget", "rawset",         "require",  "setfenv", "setmetatable", "tonumber", "tostring", "type",
    "unpack", "xpcall"};
bool is_builtin(std::string_view s) {
    return std::find(std::begin(kBuiltins), std::end(kBuiltins), s) != std::end(kBuiltins);
}

bool call_follows(const std::vector<Token>& t, size_t i) {
    if (i + 1 >= t.size()) return false;
    const Token& n = t[i + 1];
    return (n.kind == Tok::Punct && (n.text == "(" || n.text == "{")) || n.kind == Tok::String;
}

// Bare name or _G.name, excluding fields such as obj._G.name.
bool global_name(const std::vector<Token>& t, size_t i) {
    if (i >= 2 && t[i - 1].text == "." && t[i - 2].text == "_G") i -= 2;
    return i == 0 || (t[i - 1].text != "." && t[i - 1].text != ":");
}

// A quoted prefix of a concatenation does not identify a dependency. Set also needs a value.
std::string_view literal_argument(const std::vector<Token>& t, size_t i) {
    const bool parens = t[i + 1].text == "(";
    const size_t arg = i + (parens ? 2 : 1);
    if (arg >= t.size() || t[arg].kind != Tok::String) return {};
    if (t[i].text == "Set") {
        if (!parens || arg + 1 == t.size() || t[arg + 1].text != ",") return {};
    } else if (parens && (arg + 1 == t.size() || (t[arg + 1].text != "," && t[arg + 1].text != ")"))) {
        return {};
    }
    const std::string_view s = t[arg].text;
    if (s.starts_with("[[")) {
        if (!s.ends_with("]]")) return {};
        std::string_view value = s.substr(2, s.size() - 4);
        if (value.starts_with('\n')) value.remove_prefix(1);
        return value;
    }
    return s.size() >= 2 && s.front() == s.back() ? s.substr(1, s.size() - 2) : std::string_view{};
}

// Token i (a name after "." or ":") ends a dotted chain Name (. Name)* that follows the keyword "function": a field
// definition, not a call.
bool field_definition(const std::vector<Token>& t, size_t i) {
    size_t k = i;
    while (k >= 2 && t[k - 1].kind == Tok::Punct && (t[k - 1].text == "." || t[k - 1].text == ":") && t[k - 2].kind == Tok::Name)
        k -= 2;
    return k >= 1 && k != i && t[k - 1].kind == Tok::Name && t[k - 1].text == "function";
}

bool is_punct(const Token& t, std::string_view p) { return t.kind == Tok::Punct && t.text == p; }
bool opens(const Token& t) { return is_punct(t, "(") || is_punct(t, "{") || is_punct(t, "["); }
bool closes(const Token& t) { return is_punct(t, ")") || is_punct(t, "}") || is_punct(t, "]"); }

// Token i opens a bracket: the index of its match (or the last token).
size_t match_forward(const std::vector<Token>& t, size_t i) {
    int depth = 0;
    for (size_t k = i; k < t.size(); ++k) {
        if (opens(t[k])) ++depth;
        else if (closes(t[k]) && --depth == 0) return k;
    }
    return t.size() - 1;
}

// Token i closes a bracket: the index of its match (or 0).
size_t match_back(const std::vector<Token>& t, size_t i) {
    int depth = 0;
    for (size_t k = i + 1; k-- > 0;) {
        if (closes(t[k])) ++depth;
        else if (opens(t[k]) && --depth == 0) return k;
    }
    return 0;
}

// A token after which a '(' / '{' / string continues a prefix expression as call arguments.
bool ends_prefix(const Token& t) {
    return (t.kind == Tok::Name && !is_keyword(t.text)) || is_punct(t, ")") || is_punct(t, "]");
}

// The first token of the prefix expression (Name, field, index and call chain) that token i (a name) ends.
size_t prefix_start(const std::vector<Token>& t, size_t i) {
    size_t k = i;
    while (k >= 2 && (is_punct(t[k - 1], ".") || is_punct(t[k - 1], ":"))) {
        size_t p = k - 2;
        // the receiver ends in a name, an index or call arguments: step over the brackets to the name they follow
        while (is_punct(t[p], ")") || is_punct(t[p], "]") || is_punct(t[p], "}") || t[p].kind == Tok::String) {
            const size_t open = t[p].kind == Tok::String ? p : match_back(t, p);
            if (open == 0 || !ends_prefix(t[open - 1])) {  // a parenthesised expression or a table / string literal
                p = open;
                break;
            }
            p = open - 1;
        }
        if (!(t[p].kind == Tok::Name && !is_keyword(t[p].text)) && !opens(t[p]) && t[p].kind != Tok::String) break;
        k = p;
    }
    return k;
}

// Where the value of a call that starts at token `start` and whose arguments end at token `end` goes.
CallUse call_use(const std::vector<Token>& t, size_t start, size_t end) {
    if (end + 1 < t.size()) {
        const Token& n = t[end + 1];
        if (is_punct(n, ".") || is_punct(n, ":") || is_punct(n, "[") || is_punct(n, "(") || is_punct(n, "{") ||
            n.kind == Tok::String)
            return CallUse::Indexed;
    }
    if (start == 0) return CallUse::Discarded;
    const Token& p = t[start - 1];
    // a statement starts after a block keyword, ';' or the end of an expression (Lua needs no separator)
    if (p.kind == Tok::Name) {
        static constexpr std::string_view kStatementBefore[] = {"do", "then", "else", "end", "repeat", "break", "nil", "true", "false"};
        if (!is_keyword(p.text)) return CallUse::Discarded;
        return std::find(std::begin(kStatementBefore), std::end(kStatementBefore), p.text) != std::end(kStatementBefore)
                   ? CallUse::Discarded
                   : CallUse::Used;
    }
    if (p.kind == Tok::Number || p.kind == Tok::String || is_punct(p, ";") || is_punct(p, ")") || is_punct(p, "]") ||
        is_punct(p, "}") || is_punct(p, "..."))
        return CallUse::Discarded;
    return CallUse::Used;
}

std::string_view literal_type(const std::vector<Token>& t, size_t first, size_t end) {
    if (first >= end) return {};
    if (is_punct(t[first], "{") && match_forward(t, first) + 1 == end) return "table";
    if (first + 2 == end && is_punct(t[first], "-") && t[first + 1].kind == Tok::Number) return "number";
    if (first + 1 != end) return {};
    const Token& v = t[first];
    if (v.kind == Tok::String) return "string";
    if (v.kind == Tok::Number) return "number";
    if (v.text == "nil") return "nil";
    if (v.text == "true" || v.text == "false") return "boolean";
    return {};
}

std::string_view factory_class(std::string_view name) {
    if (name == "Find_Player") return "PlayerWrapper";
    if (name == "Find_First_Object") return "GameObjectWrapper";
    if (name == "Find_Object_Type") return "GameObjectTypeWrapper";
    return {};
}

// Evidence ends with a compound right-hand side, including chained lookups on the factory result.
std::string_view assigned_class(const std::vector<Token>& t, size_t i) {
    if (i + 3 >= t.size() || !is_punct(t[i + 3], "(")) return {};
    const auto cls = factory_class(t[i + 2].text);
    if (cls.empty()) return {};
    const size_t next = match_forward(t, i + 3) + 1;
    if (next == t.size() || is_punct(t[next], ";")) return cls;
    if (t[next].kind != Tok::Name || t[next].text == "and" || t[next].text == "or") return {};
    return cls;
}

// The arguments of the call whose name is token i: whether the last one expands, and the index of the token that
// ends them (the closing ')' or '}', or the string).
struct Arguments {
    bool variable = false;
    size_t end = 0;
};
Arguments call_arguments(const std::vector<Token>& t, size_t i, std::vector<std::string_view>& literals) {
    const Token& n = t[i + 1];
    if (n.kind == Tok::String) {
        literals.push_back("string");
        return {false, i + 1};
    }
    const size_t close = match_forward(t, i + 1);
    if (is_punct(n, "{")) {
        literals.push_back("table");
        return {false, close};
    }
    Arguments a{false, close};
    if (close == i + 2) return a;  // f()
    size_t last = i + 2;  // first token of the last argument
    int depth = 0;
    for (size_t k = i + 2; k < close; ++k) {
        if (opens(t[k])) ++depth;
        else if (closes(t[k])) --depth;
        else if (depth == 0 && is_punct(t[k], ",")) {
            literals.push_back(literal_type(t, last, k));
            last = k + 1;
        }
    }
    literals.push_back(literal_type(t, last, close));
    // the last argument expands when it is `...` or ends in a call: `g(x)`, `g "s"`, `g {..}` (not a parenthesised `(g(x))`)
    const Token& e = t[close - 1];
    if (is_punct(e, "...")) {
        a.variable = close - 1 == last;
    } else if (is_punct(e, ")") || is_punct(e, "}") || e.kind == Tok::String) {
        const size_t open = e.kind == Tok::String ? close - 1 : match_back(t, close - 1);
        // ...and the call is the whole argument: `a + g(y)` or `"s" .. g(y)` is one value
        a.variable = open > last && ends_prefix(t[open - 1]) && prefix_start(t, open - 1) == last;
    }
    return a;
}

}  // namespace

std::string_view retail_argument_type(std::string_view binding, uint32_t position) {
    struct Contract {
        std::string_view binding;
        uint32_t position;
        std::string_view type;
    };
    static constexpr Contract contracts[] = {
#include "argument_types.inc"
    };
    auto it = std::lower_bound(std::begin(contracts), std::end(contracts), binding,
                               [](const Contract& c, std::string_view key) { return c.binding < key; });
    for (; it != std::end(contracts) && it->binding == binding; ++it)
        if (it->position == position) return it->type;
    return {};
}

void scan_script(std::string_view source, ScriptScan& scan) {
    ++scan.files;
    const std::vector<Token> t = lex(source);
    size_t counted = 0;  // lines are counted once, tokens come in order
    uint32_t line = 1;
    const auto line_of = [&](const Token& tok) {
        const size_t at = static_cast<size_t>(tok.text.data() - source.data());
        line += static_cast<uint32_t>(std::count(source.begin() + static_cast<std::ptrdiff_t>(counted),
                                                 source.begin() + static_cast<std::ptrdiff_t>(at), '\n'));
        counted = at;
        return line;
    };
    std::map<std::string_view, std::string_view> receivers;
    for (size_t i = 0; i < t.size(); ++i) {
        if (t[i].kind != Tok::Name) continue;
        if (is_keyword(t[i].text)) {
            // Retain only straight-line evidence. A local must not escape its lexical block.
            if (scan.collect_sites && (t[i].text == "function" || t[i].text == "end" || t[i].text == "until" ||
                                       t[i].text == "else" || t[i].text == "elseif")) receivers.clear();
            continue;
        }
        const Token* prev = i > 0 ? &t[i - 1] : nullptr;
        const bool after_dot = prev && prev->kind == Tok::Punct && (prev->text == "." || prev->text == ":");
        const bool after_function = prev && prev->kind == Tok::Name && prev->text == "function";
        const bool after_local = prev && prev->kind == Tok::Name && prev->text == "local";
        const std::string name(t[i].text);
        if (after_function) {
            // function Name(  (global) - `function A.B(` defines a field, not a global.
            const bool field = i + 1 < t.size() && t[i + 1].kind == Tok::Punct &&
                               (t[i + 1].text == "." || t[i + 1].text == ":");
            const bool is_local = i >= 2 && t[i - 2].kind == Tok::Name && t[i - 2].text == "local";
            if (!field && !is_local) scan.defined.insert(name);
            continue;
        }
        const bool assigned = i + 1 < t.size() && is_punct(t[i + 1], "=");
        if (scan.collect_sites && !after_dot && (assigned || after_local))
            receivers[t[i].text] = assigned ? assigned_class(t, i) : std::string_view{};
        if (!after_dot && !after_local && assigned) scan.defined.insert(name);
        if (scan.collect_sites && after_dot && assigned && i + 2 < t.size() && t[i + 2].kind == Tok::Name && t[i + 2].text == "function")
            scan.defined_fields.insert(name);  // A.B = function
        if (!call_follows(t, i)) continue;
        if (after_dot && field_definition(t, i)) {  // function A.B( / A.B.C( / A:B( defines the field
            if (scan.collect_sites) scan.defined_fields.insert(name);
            continue;
        }
        if (name == "require" && global_name(t, i)) {
            if (const auto script = literal_argument(t, i); !script.empty()) scan.required_scripts.emplace(script);
        }
        if (after_dot) {
            const Token* recv = i >= 2 ? &t[i - 2] : nullptr;
            const bool plain_recv =
                recv && recv->kind == Tok::Name && !(i >= 3 && t[i - 3].kind == Tok::Punct && t[i - 3].text == ".");
            if (name == "Set" && recv && recv->text == "GlobalValue" && global_name(t, i - 2)) {
                if (const auto key = literal_argument(t, i); !key.empty()) scan.global_value_sets.emplace(key);
            }
            if (plain_recv && is_library(recv->text)) {
                ++scan.library_calls[std::string(recv->text) + "." + name];
                continue;
            }
            ++scan.method_calls[name];
        } else {
            ++scan.global_calls[name];
        }
        if (!scan.collect_sites) continue;
        CallSite site;
        const Arguments a = call_arguments(t, i, site.literals);
        if (after_dot && i >= 2) {
            const size_t r = i - 2;
            if (t[r].kind == Tok::Name && global_name(t, r)) {
                if (const auto it = receivers.find(t[r].text); it != receivers.end()) site.receiver_class = it->second;
                else if (scan.object_context && t[r].text == "Object") site.receiver_class = "GameObjectWrapper";
            } else if (is_punct(t[r], ")")) {
                const size_t open = match_back(t, r);
                if (open > 0 && global_name(t, open - 1)) site.receiver_class = factory_class(t[open - 1].text);
            }
        }
        site.name = name;
        site.line = line_of(t[i]);
        site.args = static_cast<uint32_t>(site.literals.size());
        site.variable = a.variable;
        site.receiver = after_dot ? prev->text[0] : 0;
        site.use = call_use(t, prefix_start(t, i), a.end);
        scan.sites.push_back(std::move(site));
    }
}

std::string scan_report(const ScriptScan& scan, ScanSummary* summary) {
    ScanSummary s;
    const auto table = binding_table();
    auto global_status = [&](const std::string& n) -> const char* {
        for (const BindingInfo& b : table) {
            if (b.kind != BindingKind::Global || n != b.name) continue;
            if (is_host_value_global(b.name)) return "host-value";
            return binding_implemented(b) ? "engine-implemented" : "engine-UNBOUND";
        }
        if (is_builtin(n)) return "lua-builtin";
        if (scan.defined.count(n)) return "script-defined";
        return "unknown";
    };
    auto method_status = [&](const std::string& n) -> const char* {
        bool known = false, impl = false;
        for (const BindingInfo& b : table) {
            if (b.kind != BindingKind::Method || n != b.name) continue;
            known = true;
            impl = impl || binding_implemented(b);
        }
        if (!known) return "script/other";
        return impl ? "engine-implemented" : "engine-UNBOUND";
    };
    using Row = std::pair<std::string, uint32_t>;
    auto sorted = [](const std::map<std::string, uint32_t>& m) {
        std::vector<Row> v(m.begin(), m.end());
        std::stable_sort(v.begin(), v.end(), [](const Row& a, const Row& b) { return a.second > b.second; });
        return v;
    };
    std::string body;
    char line[256];
    body += "\n== global calls (name, call sites, status)\n";
    for (const Row& r : sorted(scan.global_calls)) {
        const std::string st = global_status(r.first);
        if (st == "engine-implemented") {
            ++s.engine_globals_implemented;
            s.implemented_call_sites += r.second;
        } else if (st == "engine-UNBOUND") {
            ++s.engine_globals_unbound;
            s.unbound_call_sites += r.second;
        } else if (st == "unknown") {
            ++s.unknown_globals;
        }
        std::snprintf(line, sizeof line, "%-44s %6u  %s\n", r.first.c_str(), r.second, st.c_str());
        body += line;
    }
    body += "\n== method calls (name, call sites on any receiver, status)\n";
    for (const Row& r : sorted(scan.method_calls)) {
        const std::string st = method_status(r.first);
        if (st == "engine-implemented") {
            ++s.engine_methods_implemented;
            s.implemented_call_sites += r.second;
        } else if (st == "engine-UNBOUND") {
            ++s.engine_methods_unbound;
            s.unbound_call_sites += r.second;
        }
        std::snprintf(line, sizeof line, "%-44s %6u  %s\n", r.first.c_str(), r.second, st.c_str());
        body += line;
    }
    body += "\n== standard library calls\n";
    for (const Row& r : sorted(scan.library_calls)) {
        std::snprintf(line, sizeof line, "%-44s %6u\n", r.first.c_str(), r.second);
        body += line;
    }
    std::snprintf(line, sizeof line,
                  "files scanned %u, names defined or assigned by scripts (approx.) %zu\n"
                  "engine globals referenced: %u implemented, %u unbound; engine methods referenced: %u implemented, "
                  "%u unbound\n"
                  "engine call sites: %llu implemented, %llu unbound; unknown globals called: %u\n",
                  scan.files, scan.defined.size(), s.engine_globals_implemented, s.engine_globals_unbound,
                  s.engine_methods_implemented, s.engine_methods_unbound,
                  static_cast<unsigned long long>(s.implemented_call_sites),
                  static_cast<unsigned long long>(s.unbound_call_sites), s.unknown_globals);
    if (summary) *summary = s;
    return std::string(line) + body;
}

}  // namespace alamo::lua
