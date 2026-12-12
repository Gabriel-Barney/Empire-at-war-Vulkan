// Mod check, audit family "value census" (mod_check_detail.hpp, docs/MODS.md "Audit"): per (class, tag) of retail's
// descriptor tables, the object-type values the mod sets against the values the base game sets, from a second load of
// the base game alone (a mod that replaces a whole file hides the base copy from the loaded database).
#include "mod_check_detail.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "alamo/core/ascii.hpp"
#include "alamo/data/xml_values.hpp"
#include "alamo/objects/coverage.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/objects/tag_ledger.hpp"
#include "alamo/objects/type_fields.hpp"
#include "alamo/vfs/vfs.hpp"

namespace alamo::game::mod_check_detail {

std::unique_ptr<vfs::Vfs> base_game_vfs(const ModCheckReport& r) {
    std::vector<std::string> rest;
    for (const std::string& a : r.args)
        if (!(a.size() >= 8 && iequals(std::string_view(a).substr(0, 8), "MODPATH=")) &&
            !(a.size() >= 9 && iequals(std::string_view(a).substr(0, 9), "STEAMMOD=")))
            rest.push_back(a);
    vfs::VfsConfig cfg;
    cfg.foc_root = r.game;
    return vfs::parse_command_line(rest, cfg) ? vfs::Vfs::create(cfg, nullptr) : nullptr;
}

namespace {

// A value's shape, with Int / Float one shape and a bool word a name (objects::ValueShape is finer than retail's
// converters care about).
enum Shape : uint8_t { kNumber = 1, kNumbers = 2, kName = 4, kNames = 8, kText = 16 };

struct Form {
    Shape shape = kText;
    uint32_t items = 0;  // list tokens
};

// The shape and length of a value on retail's list tokens (split at blanks, commas and '|': "A | B" and "A," are lists of
// names, not text).
Form form_of(std::string_view text) {
    const std::vector<std::string_view> tokens = data::xml_values::split_list(text, false, true);
    std::string joined;
    for (const std::string_view t : tokens) {
        if (!joined.empty()) joined += ", ";
        joined += t;
    }
    Form out{kText, static_cast<uint32_t>(tokens.size())};
    switch (objects::shape_of(joined)) {
        case objects::ValueShape::Int:
        case objects::ValueShape::Float: out.shape = kNumber; break;
        case objects::ValueShape::NumberList: out.shape = kNumbers; break;
        case objects::ValueShape::BoolWord:
        case objects::ValueShape::Name: out.shape = kName; break;
        case objects::ValueShape::NameList: out.shape = kNames; break;
        default: break;
    }
    return out;
}

std::string shape_names(uint8_t mask) {
    static constexpr std::pair<Shape, std::string_view> kShapeNames[] = {
        {kNumber, "number"}, {kNumbers, "numbers"}, {kName, "name"}, {kNames, "names"}, {kText, "text"}};
    std::string out;
    for (const auto& [bit, name] : kShapeNames)
        if (mask & bit) {
            if (!out.empty()) out += ", ";
            out += name;
        }
    return out;
}

bool scalar_number(objects::Conv c) {
    return c == objects::Conv::Int32 || c == objects::Conv::Int8 || c == objects::Conv::UIntClamp100 || c == objects::Conv::Float ||
           c == objects::Conv::Float01 || c == objects::Conv::Double || c == objects::Conv::Double01;
}

// True when retail's converter for `c` cannot hold `v` (objects/type_fields.hpp Conv): it clamps or truncates.
bool overflows(objects::Conv c, double v) {
    switch (c) {
        case objects::Conv::Int32: return v < INT32_MIN || v > INT32_MAX;
        case objects::Conv::Int8: return v < INT8_MIN || v > INT8_MAX;
        case objects::Conv::UIntClamp100: return v < 0 || v > 100;  // unsigned compare: a negative clamps to 100 too
        case objects::Conv::Float: return std::fabs(v) > FLT_MAX;
        case objects::Conv::Float01:
        case objects::Conv::Double01: return v < 0 || v > 1;
        default: return false;
    }
}

// How far `v` lies outside [lo, hi], as a ratio of magnitudes (> 1); 0 when inside, or on the other side of zero (a
// sign or zero finding).
double range_factor(double v, double lo, double hi) {
    if (v > hi) return hi > 0 ? v / hi : (v < 0 ? hi / v : 0);
    if (v < lo) return lo < 0 ? v / lo : (v > 0 ? lo / v : 0);
    return 0;
}

// What the base game sets for one schema row (one (class, tag)).
struct Base {
    uint32_t values = 0, numbers = 0, max_items = 0;
    double lo = 0, hi = 0;
    bool zero = false;
    uint8_t shapes = 0;
};

// The kinds, heaviest first (docs/MODS.md "Audit"): one finding per (class, tag) under the heaviest kind its values have.
enum Kind : uint8_t { kBaseUnused, kOverflow, kShape, kSign, kZero, kListLength, kRange, kNoFinding };
constexpr std::string_view kKindNames[] = {"base_unused", "overflow", "shape", "sign", "zero", "list_length", "range"};

// A base value set only once is no range: below this many base values only base_unused and overflow are reported.
constexpr uint32_t kMinBaseValues = 2;
constexpr size_t kMaxValueText = 80;  // limit: guard report text of one value (the full value is in the mod file)

// `text` on one line (each blank run one space), cut after kMaxValueText characters.
std::string one_line(std::string_view text) {
    std::string out;
    for (const char c : text) {
        if (out.size() == kMaxValueText) return out + "...";
        const bool blank = c == ' ' || c == '\t' || c == '\r' || c == '\n';
        if (!blank) out.push_back(c);
        else if (out.back() != ' ') out.push_back(' ');  // the text is trimmed: out is not empty here
    }
    return out;
}

struct Verdict {
    Kind kind = kNoFinding;
    double score = 0;   // within a kind, the larger is the example: range / list factor, overflow magnitude
    double factor = 0;  // the finding's factor (range, list_length)
    uint32_t items = 0;
};

Verdict judge(const Base& b, objects::Conv conv, std::string_view text) {
    Verdict out;
    const auto take = [&](Kind k, double score, double factor) {
        if (k < out.kind) out = {k, score, factor, out.items};
    };
    const Form form = form_of(text);
    const Shape s = form.shape;
    out.items = form.items;
    if (scalar_number(conv) && s == kNumber) {
        const double v = objects::c_atof(text);
        const bool in_base = b.numbers && v >= b.lo && v <= b.hi;
        if (overflows(conv, v) && !in_base) take(kOverflow, std::fabs(v), 0);
        if (b.numbers >= kMinBaseValues && !in_base) {
            if ((v < 0 && b.lo >= 0) || (v > 0 && b.hi <= 0)) take(kSign, std::fabs(v), 0);
            else if (v == 0 && !b.zero) take(kZero, 0, 0);
            else if (const double f = range_factor(v, b.lo, b.hi); f > 1) take(kRange, f, f);
        }
    }
    if (b.values < kMinBaseValues) return out;
    // one number or name where the base game writes lists of them is a list of one
    const bool fits = (b.shapes & s) || (s == kNumber && (b.shapes & kNumbers)) || (s == kName && (b.shapes & kNames));
    if (!fits) take(kShape, 0, 0);
    if (b.max_items >= 2 && out.items > b.max_items) {
        const double f = static_cast<double>(out.items) / b.max_items;
        take(kListLength, f, f);
    }
    return out;
}

struct Acc {
    ValueCensusFinding f;
    Kind kind = kNoFinding;
    double score = 0;
};

// The leaf fields with text of `db`, with their schema row: what a value of the census is.
template <class Fn>
void for_each_value(const objects::ObjectTypeDatabase& db, size_t rows, Fn&& fn) {
    const objects::FieldColumns& f = db.fields();
    for (size_t i = 0; i < f.size(); ++i)
        if (f.schema[i] < rows && f.child_count[i] == 0 && !f.text[i].empty()) fn(i, f.schema[i]);
}

}  // namespace

void check_value_census(const GameData& d, ModCheckReport& r) {
    if (!d.vfs || !vfs::has_mod_layer(*d.vfs)) return;
    const vfs::Vfs& v = *d.vfs;
    const auto rows = objects::field_schema();

    std::unique_ptr<vfs::Vfs> base_tree = base_game_vfs(r);
    objects::ObjectTypeDatabase base_db;
    if (!base_tree || !base_db.load(*base_tree)) throw std::runtime_error("the base game's object types did not load");
    std::vector<Base> base(rows.size());
    for_each_value(base_db, rows.size(), [&](size_t i, uint32_t sr) {
        const std::string_view text = base_db.fields().text[i];
        Base& b = base[sr];
        ++b.values;
        const Form form = form_of(text);
        b.shapes |= form.shape;
        b.max_items = std::max(b.max_items, form.items);
        if (scalar_number(objects::conv_of_code(rows[sr].code)) && form.shape == kNumber) {
            const double x = objects::c_atof(text);
            b.lo = b.numbers ? std::min(b.lo, x) : x;
            b.hi = b.numbers ? std::max(b.hi, x) : x;
            b.zero = b.zero || x == 0;
            ++b.numbers;
        }
    });

    std::map<std::string, std::string_view, std::less<>> defaults;  // lower tag -> constructor default text
    for (const auto& [tag, value] : objects::type_field_defaults()) defaults.emplace(ascii_lower(tag), value);
    const objects::ObjectTypeDatabase& db = d.raw;
    const objects::FieldColumns& f = db.fields();
    std::vector<int8_t> file_in_mod(db.files().size(), -1);
    std::vector<const objects::TagLedgerRow*> ledger(rows.size(), nullptr);
    std::vector<int8_t> settled(rows.size(), -1);  // -1: not looked up yet
    std::map<uint32_t, Acc> found;                 // by schema row
    for_each_value(db, rows.size(), [&](size_t i, uint32_t sr) {
        const objects::TypeIndex t = f.type[i];
        const uint32_t fi = db.types().file[t];
        if (file_in_mod[fi] < 0) {  // the copy the game reads comes from a mod (loose or in a MEG the mod mounts)
            const auto res = v.resolve(db.files()[fi].path);
            const vfs::Layer* layer = res ? v.layer_of(*res) : nullptr;
            file_in_mod[fi] = static_cast<int8_t>(layer && layer->from_mod() ? 1 : 0);
        }
        if (!file_in_mod[fi]) return;
        const objects::FieldSchema& row = rows[sr];
        if (settled[sr] < 0) {
            ledger[sr] = objects::find_tag_ledger(row.owner, row.tag);
            const auto st = ledger[sr] ? ledger[sr]->state : objects::LedgerState::Unread;
            settled[sr] = static_cast<int8_t>(st == objects::LedgerState::RetailUnused || st == objects::LedgerState::OutOfScope ||
                          st == objects::LedgerState::Misfiled);
        }
        if (settled[sr]) return;
        const std::string_view text = f.text[i];
        const Base& b = base[sr];
        Verdict verdict;
        if (b.values == 0) {
            std::string_view def;
            if (const auto it = defaults.find(ascii_lower(row.tag)); it != defaults.end() && object_type_owner(row.owner)) def = it->second;
            if (default_value(text, row.code, def)) return;  // a type that leaves the tag out has it: the tag is in use
            verdict.kind = kBaseUnused;
        } else if (objects::kind_of_code(row.code) != objects::FieldKind::Bool) verdict = judge(b, objects::conv_of_code(row.code), text);
        if (verdict.kind == kNoFinding) return;
        Acc& a = found[sr];
        ++a.f.values;
        if (verdict.kind > a.kind || (verdict.kind == a.kind && verdict.score <= a.score)) return;
        a.kind = verdict.kind;
        a.score = verdict.score;
        a.f.kind = kKindNames[verdict.kind];
        a.f.factor = verdict.factor;
        a.f.mod_items = verdict.items;
        a.f.mod_value = one_line(text);
        a.f.type = db.types().name[t].empty() ? "(unnamed)" : std::string(db.types().name[t]);
        a.f.file = db.files()[fi].path;
        a.f.line = f.line[i];
    });
    for (auto& [sr, a] : found) {
        const Base& b = base[sr];
        a.f.cls = rows[sr].owner;
        a.f.tag = rows[sr].tag;
        a.f.state = ledger[sr] ? objects::to_string(ledger[sr]->state) : "";
        a.f.base_values = b.values;
        a.f.base_numbers = b.numbers;
        a.f.base_min = b.lo;
        a.f.base_max = b.hi;
        a.f.base_shapes = shape_names(b.shapes);
        a.f.base_max_items = b.max_items;
        r.audit.value_census.push_back(std::move(a.f));
    }
    std::stable_sort(r.audit.value_census.begin(), r.audit.value_census.end(), [](const ValueCensusFinding& a, const ValueCensusFinding& b) {
        return std::tie(a.cls, a.tag) < std::tie(b.cls, b.tag);
    });
}

}  // namespace alamo::game::mod_check_detail
