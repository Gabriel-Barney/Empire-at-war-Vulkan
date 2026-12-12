// Mod check, audit family "quirk comments" (mod_check_detail.hpp, docs/MODS.md "Audit"): the comments of the mod's own
// XML and Lua files that describe engine behaviour the mod relies on. Comments are read from the raw bytes: the XML
// parser drops them.
#include "mod_check_detail.hpp"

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
};

bool blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
bool word(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || c == '_'; }

std::vector<Comment> xml_comments(std::string_view s) {
    std::vector<Comment> out;
    for (size_t at = s.find("<!--"); at != std::string_view::npos;) {
        const size_t body = at + 4;
        const size_t close = s.find("-->", body);
        const size_t end = close == std::string_view::npos ? s.size() : close;
        size_t first = body;
        while (first < end && blank(s[first])) ++first;
        if (first < end && s[first] != '<') out.push_back({body, end});  // text starting with '<' is commented-out markup
        if (close == std::string_view::npos) break;
        at = s.find("<!--", close + 3);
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

// The first table phrase `lower` holds on word boundaries; its offset in `where`.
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

// The flattened comments of the base game's copy of a file.
std::set<std::string> comment_texts(std::string_view text, bool lua) {
    std::set<std::string> out;
    std::string flat;
    std::vector<size_t> at;
    for (const Comment& c : lua ? lua_comments(text) : xml_comments(text)) {
        flatten(text, c, flat, at);
        out.insert(flat);
    }
    return out;
}

// `inherited`: comments the base game's copy of the file already has are the base game's, not the mod's.
void scan_file(const std::string& path, std::string_view text, bool lua, const std::set<std::string>& inherited,
               std::vector<QuirkComment>& out) {
    std::string flat, lower;
    std::vector<size_t> at;
    size_t line = 1, counted = 0;  // comments come in file order: lines are counted once
    for (const Comment& c : lua ? lua_comments(text) : xml_comments(text)) {
        flatten(text, c, flat, at);
        if (inherited.count(flat)) continue;
        lower = ascii_lower(flat);
        size_t where = 0;
        const Phrase* p = find_phrase(lower, where);
        if (!p) continue;
        line += static_cast<size_t>(std::count(text.begin() + static_cast<std::ptrdiff_t>(counted), text.begin() + static_cast<std::ptrdiff_t>(at[where]), '\n'));
        counted = at[where];
        QuirkComment q;
        q.file = path;
        q.line = static_cast<uint32_t>(line);
        q.kind = p->kind;
        q.phrase = p->text;
        q.text = flat.size() > kMaxText ? flat.substr(0, kMaxText) + "..." : flat;
        out.push_back(std::move(q));
    }
}

}  // namespace

void check_quirk_comments(const GameData& d, ModCheckReport& r) {
    if (!d.vfs || !vfs::has_mod_layer(*d.vfs)) return;
    const vfs::Vfs& v = *d.vfs;
    r.audit.ran = true;
    std::set<std::string> seen;
    std::vector<uint8_t> bytes, base_bytes;
    for (const vfs::Layer& layer : v.layers()) {
        if (!layer.from_mod()) continue;  // loose mod folders and the MEGs a mod mounts
        for (const std::string& path : v.layer_files(layer)) {
            const bool lua = has_extension(path, ".lua");
            if (!lua && !has_extension(path, ".xml")) continue;
            if (!seen.insert(path).second) continue;
            const auto res = v.resolve(path);  // the copy the game reads; a base file that wins is not the mod's
            const vfs::Layer* winner = res ? v.layer_of(*res) : nullptr;
            if (!winner || !winner->from_mod() || !v.read(path, bytes)) continue;
            ++r.audit.files_scanned;
            std::set<std::string> inherited;
            const std::vector<vfs::Vfs::Resolution> copies = v.resolve_all(path);
            for (size_t n = 1; n < copies.size(); ++n) {  // the first copy below the mods
                const vfs::Layer* below = v.layer_of(copies[n]);
                if (!below || below->from_mod()) continue;
                if (v.read_nth(path, n, base_bytes)) inherited = comment_texts(as_text(base_bytes), lua);
                break;
            }
            scan_file(path, as_text(bytes), lua, inherited, r.audit.quirk_comments);
        }
    }
    std::stable_sort(r.audit.quirk_comments.begin(), r.audit.quirk_comments.end(),
              [](const QuirkComment& a, const QuirkComment& b) { return std::tie(a.file, a.line) < std::tie(b.file, b.line); });
}

}  // namespace alamo::game::mod_check_detail
