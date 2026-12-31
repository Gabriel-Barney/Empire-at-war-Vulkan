// Mod check, audit family "quirk comments" (mod_check_detail.hpp, docs/MODS.md "Audit"): the comments of the mod's own
// XML and Lua files that describe engine behaviour the mod relies on. Comments are read from the raw bytes: the XML
// parser drops them.
#include "mod_check_detail.hpp"
#include "mod_check_scripts.hpp"

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "alamo/core/ascii.hpp"
#include "alamo/vfs/vfs.hpp"

namespace alamo::game::mod_check_detail {

namespace {

struct Phrase {
    std::string_view text;  // lower case, single spaces; matched on word boundaries
    std::string_view kind;
};
// Heaviest kind first (docs/MODS.md "Audit"): a comment is reported once, under the first phrase of this table it contains.
constexpr Phrase kPhrases[] = {
    {"engine bug", "engine"},         {"engine limit", "engine"},        {"engine limitation", "engine"},
    {"engine quirk", "engine"},       {"engine issue", "engine"},        {"game engine", "engine"},
    {"by the engine", "engine"},      {"in the engine", "engine"},       {"vanilla bug", "engine"},
    {"workaround", "workaround"},     {"work around", "workaround"},     {"work-around", "workaround"},
    {"hack", "workaround"},           {"hacky", "workaround"},           {"kludge", "workaround"},
    {"hardcoded", "hardcoded"},       {"hard coded", "hardcoded"},       {"hard-coded", "hardcoded"},
    {"hardcode", "hardcoded"},
    {"crash", "failure"},             {"crashes", "failure"},            {"crashing", "failure"},
    {"desync", "failure"},            {"desyncs", "failure"},            {"doesn't work", "failure"},
    {"doesnt work", "failure"},       {"does not work", "failure"},      {"won't work", "failure"},
    {"wont work", "failure"},         {"broken", "failure"},             {"breaks", "failure"},
    {"glitch", "failure"},            {"bugged", "failure"},             {"buggy", "failure"},
    {"must be", "constraint"},        {"must not", "constraint"},
    {"do not change", "constraint"},  {"don't change", "constraint"},
    {"do not remove", "constraint"},  {"don't remove", "constraint"},    {"do not delete", "constraint"},
    {"don't delete", "constraint"},   {"do not touch", "constraint"},    {"don't touch", "constraint"},
    {"otherwise the game", "constraint"}, {"or the game", "constraint"}, {"or else the game", "constraint"},
};

constexpr size_t kMaxText = 240;  // limit: guard report text of one comment (the full comment is in the mod file)

struct Comment {
    size_t begin = 0, end = 0;  // the comment's body in the file text (delimiters excluded)
    std::string_view element = {};
};

bool blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
bool word(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || c == '_'; }

std::vector<Comment> xml_comments(std::string_view s) {
    std::vector<Comment> out;
    std::vector<std::string_view> stack;
    for (size_t at = s.find('<'); at != std::string_view::npos;) {
        if (s.substr(at, 4) != "<!--") {
            const size_t close = s.find('>', at + 1);
            if (close == std::string_view::npos) break;
            const auto element = ascii_trim(s.substr(at + 1, close - at - 1));
            if (element.starts_with('/')) {
                if (!stack.empty()) stack.pop_back();
            } else if (!element.empty() && !element.ends_with('/') && !element.starts_with('!') && !element.starts_with('?')) {
                stack.push_back(element.substr(0, element.find_first_of(" \t\r\n")));
            }
            at = s.find('<', close + 1);
            continue;
        }
        const size_t body = at + 4;
        const size_t close = s.find("-->", body);
        const size_t end = close == std::string_view::npos ? s.size() : close;
        size_t first = body;
        while (first < end && blank(s[first])) ++first;
        if (first < end && s[first] != '<')  // text starting with '<' is commented-out markup
            out.push_back({body, end, stack.empty() ? std::string_view{} : stack.back()});
        if (close == std::string_view::npos) break;
        at = s.find('<', close + 3);
    }
    return out;
}

// The end of a Lua 5.0 long bracket opened at `at` ("[[", which nests): the offset of its closing "]]", or the text's end.
size_t long_bracket_end(std::string_view s, size_t at) {
    int depth = 1;
    for (size_t i = at + 2; i + 1 < s.size(); ++i) {
        if (s[i] == '[' && s[i + 1] == '[') {
            ++depth;
            ++i;
        } else if (s[i] == ']' && s[i + 1] == ']') {
            if (--depth == 0) return i;
            ++i;
        }
    }
    return s.size();
}

// Block comments, and runs of line comments that each start their line, on consecutive lines, as one comment (its body keeps the inner "--" leaders;
// flatten() drops them).
std::vector<Comment> lua_comments(std::string_view s) {
    std::vector<Comment> out;
    const auto starts = [&](size_t i, std::string_view what) { return s.substr(i, what.size()) == what; };
    for (size_t i = 0; i < s.size();) {
        const char c = s[i];
        if (c == '"' || c == '\'') {
            for (++i; i < s.size() && s[i] != c && s[i] != '\n'; ++i)
                if (s[i] == '\\') ++i;
            ++i;
        } else if (starts(i, "[[")) {
            i = long_bracket_end(s, i) + 2;
        } else if (starts(i, "--[[")) {
            const size_t end = long_bracket_end(s, i + 2);
            out.push_back({i + 4, end});
            i = end + 2;
        } else if (starts(i, "--")) {
            const size_t body = i + 2;
            size_t end = std::min(s.find('\n', body), s.size());
            size_t line_begin = s.rfind('\n', i);
            line_begin = line_begin == std::string_view::npos ? 0 : line_begin + 1;
            const bool own_line = s.substr(line_begin, i - line_begin).find_first_not_of(" \t") == std::string_view::npos;
            while (own_line) {  // the next line is another line comment: one run
                size_t next = end < s.size() ? end + 1 : end;
                while (next < s.size() && (s[next] == ' ' || s[next] == '\t')) ++next;
                if (!starts(next, "--") || starts(next, "--[[")) break;
                end = std::min(s.find('\n', next), s.size());
            }
            out.push_back({body, end});
            i = end;
        } else {
            ++i;
        }
    }
    return out;
}

// The comment as one lower-case line: blank runs become one space, and after a line break the "-" and "*" leaders of the
// next line are dropped. `at[i]` is the file offset flat[i] came from.
void flatten(std::string_view s, const Comment& c, std::string& flat, std::vector<size_t>& at) {
    flat.clear();
    at.clear();
    bool gap = false, line_start = true;
    for (size_t i = c.begin; i < c.end; ++i) {
        const char ch = s[i];
        if (ch == '\n') line_start = true;
        if (blank(ch) || (line_start && (ch == '-' || ch == '*'))) {
            gap = true;
            continue;
        }
        line_start = false;
        if (gap && !flat.empty()) {
            flat.push_back(' ');
            at.push_back(i);
        }
        gap = false;
        flat.push_back(ch);
        at.push_back(i);
    }
}

// EmmyLua annotations (and the `@param` / `@return` / `@since` of the base game's own doc comments): a comment that has
// one is API documentation for an editor, never a note on engine behaviour.
constexpr std::string_view kDocTags[] = {"param",   "return", "public",  "private",    "protected", "package", "class",
                                         "field",   "type",   "alias",   "overload",   "generic",   "vararg",  "see",
                                         "meta",    "module", "enum",    "deprecated", "nodiscard", "async",   "since"};

bool api_doc(std::string_view lower) {
    for (size_t at = lower.find('@'); at != std::string_view::npos; at = lower.find('@', at + 1)) {
        if (at > 0 && lower[at - 1] != ' ') continue;
        size_t end = at + 1;
        while (end < lower.size() && word(lower[end])) ++end;
        const std::string_view tag = lower.substr(at + 1, end - at - 1);
        if (std::find(std::begin(kDocTags), std::end(kDocTags), tag) != std::end(kDocTags)) return true;
    }
    return false;
}

}  // namespace

// A definition stub has only empty functions and tables, optionally followed by a module return.
bool definition_stub(std::string_view s) {
    std::vector<std::string_view> tokens;  // names, "...", and single punctuation characters; comments dropped
    if (s.substr(0, 3) == "\xEF\xBB\xBF") s.remove_prefix(3);  // a UTF-8 byte order mark
    for (size_t i = 0; i < s.size();) {
        if (blank(s[i])) {
            ++i;
        } else if (s.substr(i, 4) == "--[[") {
            i = long_bracket_end(s, i + 2) + 2;
        } else if (s.substr(i, 2) == "--") {
            i = std::min(s.find('\n', i), s.size());
        } else if (word(s[i])) {
            const size_t b = i;
            while (i < s.size() && word(s[i])) ++i;
            tokens.push_back(s.substr(b, i - b));
        } else {
            const size_t n = s.substr(i, 3) == "..." ? 3 : 1;
            tokens.push_back(s.substr(i, n));
            i += n;
        }
    }
    size_t i = 0, functions = 0;
    const auto take = [&](std::string_view t) {
        if (i >= tokens.size() || tokens[i] != t) return false;
        ++i;
        return true;
    };
    const auto name = [&] {
        if (i >= tokens.size() || !word(tokens[i][0])) return false;
        ++i;
        return true;
    };
    const auto dotted = [&] {  // A, A.b or A:b
        if (!name()) return false;
        while (take(".") || take(":"))
            if (!name()) return false;
        return true;
    };
    while (i < tokens.size()) {
        if (take("return")) return name() && i == tokens.size() && functions > 0;  // a module stub returns its table
        take("local");
        if (take("function")) {
            if (!dotted() || !take("(")) return false;
            while (!take(")"))
                if (!name() && !take(",") && !take("...")) return false;
            if (!take("end")) return false;
            ++functions;
        } else if (!dotted() || !take("=") || !take("{") || !take("}")) {
            return false;
        }
        take(";");
    }
    return functions > 0;
}

namespace {

// The first table phrase in the flattened comment and its offset.
const Phrase* find_phrase(std::string_view lower, size_t& where) {
    for (const Phrase& p : kPhrases)
        for (size_t f = lower.find(p.text); f != std::string_view::npos; f = lower.find(p.text, f + 1)) {
            const size_t after = f + p.text.size();
            if ((f == 0 || !word(lower[f - 1])) && (after == lower.size() || !word(lower[after]))) {
                where = f;
                return &p;
            }
        }
    return nullptr;
}

bool has_extension(std::string_view path, std::string_view ext) {
    return path.size() > ext.size() && iequals(path.substr(path.size() - ext.size()), ext);
}

std::string_view as_text(const std::vector<uint8_t>& bytes) { return {reinterpret_cast<const char*>(bytes.data()), bytes.size()}; }

// A mod can copy a base file to a new path, or copy just one object's definition.
std::set<std::string> comment_texts(const ModCheckReport& r) {
    const auto tree = base_game_vfs(r);
    std::set<std::string> out;
    if (!tree) return out;
    std::vector<uint8_t> bytes;
    std::string flat;
    std::vector<size_t> at;
    for (const auto pattern : {"Data\\**.xml", "Data\\**.lua"}) {
        for (const auto& file : tree->list(pattern)) {
            if (!tree->read(file, bytes)) continue;
            const auto text = as_text(bytes);
            for (const Comment& c : has_extension(file, ".lua") ? lua_comments(text) : xml_comments(text)) {
                flatten(text, c, flat, at);
                out.insert(flat);
            }
        }
    }
    return out;
}

std::string lua_context(const Script& script, const RunInventory& inv, const std::string& path, uint32_t line) {
    for (const auto& site : script.bindings)
        if (site.call.line + 1 >= line && site.call.line <= line + 1) return site.name;
    const auto it = std::lower_bound(inv.scripts.begin(), inv.scripts.end(), path,
                                     [](const auto& s, const auto& file) { return s.file < file; });
    if (it == inv.scripts.end() || it->file != path) return {};
    for (auto f = it->functions.rbegin(); f != it->functions.rend(); ++f)
        if (f->line && f->line <= line && !f->lines.empty() && line <= f->lines.back()) return f->name;
    return {};
}

void scan_file(const std::string& path, std::string_view text, const Script* script, const std::set<std::string>& inherited,
               ModCheckReport& r) {
    const bool lua = script != nullptr;
    std::string flat, lower;
    std::vector<size_t> at;
    size_t line = 1, counted = 0;  // comments come in file order: lines are counted once
    for (const Comment& c : lua ? lua_comments(text) : xml_comments(text)) {
        flatten(text, c, flat, at);
        if (inherited.count(flat)) continue;
        lower = ascii_lower(flat);
        size_t where = 0;
        const Phrase* p = find_phrase(lower, where);
        if (!p || (lua && api_doc(lower))) continue;
        line += static_cast<size_t>(std::count(text.begin() + static_cast<std::ptrdiff_t>(counted), text.begin() + static_cast<std::ptrdiff_t>(at[where]), '\n'));
        counted = at[where];
        QuirkComment q;
        q.file = path;
        q.line = static_cast<uint32_t>(line);
        q.kind = p->kind;
        q.phrase = p->text;
        q.text = flat.size() > kMaxText ? flat.substr(0, kMaxText) + "..." : flat;
        q.context = script ? lua_context(*script, r.audit.inventory, path, q.line) : std::string(c.element);
        q.reachable = !script || script->reachable;
        r.audit.quirk_comments.push_back(std::move(q));
    }
}

}  // namespace

void check_quirk_comments(const GameData& d, ModCheckReport& r, const ScriptGraph& graph) {
    const vfs::Vfs& v = *d.vfs;
    const auto inherited = comment_texts(r);
    std::set<std::string> seen;
    std::vector<uint8_t> bytes;
    for (const vfs::Layer& layer : v.layers()) {
        if (!layer.from_mod()) continue;  // loose mod folders and the MEGs a mod mounts
        for (const std::string& path : v.layer_files(layer)) {
            const bool lua = has_extension(path, ".lua");
            if (!lua && !has_extension(path, ".xml")) continue;
            if (!seen.insert(path).second) continue;
            const auto script = lua ? graph.scripts.find(path) : graph.scripts.end();
            if (lua && script == graph.scripts.end()) continue;
            if (!from_mod(v, path) || !v.read(path, bytes)) continue;
            ++r.audit.files_scanned;
            scan_file(path, as_text(bytes), lua ? &script->second : nullptr, inherited, r);
        }
    }
    std::stable_sort(r.audit.quirk_comments.begin(), r.audit.quirk_comments.end(),
              [](const QuirkComment& a, const QuirkComment& b) { return std::tie(a.file, a.line) < std::tie(b.file, b.line); });
}

}  // namespace alamo::game::mod_check_detail
