// Mod check, audit family "value census" (mod_check_detail.hpp, docs/MODS.md "Audit"): per (class, tag) of retail's
// descriptor tables, the XML values the mod sets against the values the base game sets, from a second load of
// the base game alone (a mod that replaces a whole file hides the base copy from the loaded database).
#include "mod_check_detail.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "alamo/core/ascii.hpp"
#include "alamo/core/atomic_file.hpp"
#include "alamo/core/bytes.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/data/xml_values.hpp"
#include "alamo/objects/behaviors.hpp"
#include "alamo/objects/coverage.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/objects/tag_ledger.hpp"
#include "alamo/objects/type_fields.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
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
    std::set<std::string> tokens;
};

// Keep a count and example per kind. A token finding is independent of the whole value's shape and length.
enum Kind : uint8_t { kBaseUnused, kUnusedToken, kOverflow, kShape, kSign, kZero, kListLength, kRange, kNoFinding };
constexpr std::string_view kKindNames[] = {"base_unused", "base_unused_token", "overflow", "shape", "sign", "zero", "list_length", "range"};

// A singleton database such as GameConstants has just one reference value. Other fields need repeated samples.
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

Verdict judge(const Base& b, const objects::FieldSchema& row, std::string_view text) {
    const auto conv = objects::conv_of_code(row.code);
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
        if ((b.numbers >= kMinBaseValues || (row.owner == "GameConstants" && b.numbers == 1)) && !in_base) {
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
    double score = 0;
};

// Preserve the raw database's schema indices. Unit_Ability.Type and a few database fields (including SpeechEvent)
// have named readers outside the descriptor tables. Compare these as text, without guessing a numeric converter.
struct CensusRows {
    std::vector<objects::FieldSchema> rows;
    uint32_t ability_type;
    CensusRows() {
        const auto schema = objects::field_schema();
        rows.assign(schema.begin(), schema.end());
        ability_type = static_cast<uint32_t>(rows.size());
        rows.push_back({"Type", 0x17, 0, "Unit_Ability", 0, {}});
        for (const XmlDatabase& db : xml_databases())
            for (std::string_view tag : db.port_tags)
                rows.push_back({tag, 0x17, 0, db.owners.empty() ? db.element : db.owners.front(), 0, {}});
    }
    uint32_t find(const XmlDatabase& db, std::string_view tag) const {
        for (std::string_view owner : db.owners) {
            const uint32_t i = objects::find_field_schema(tag, owner);
            if (i < rows.size() && rows[i].owner == owner) return i;
        }
        const auto owner = db.owners.empty() ? db.element : db.owners.front();
        for (uint32_t i = ability_type + 1; i < rows.size(); ++i)
            if (rows[i].owner == owner && iequals(rows[i].tag, tag)) return i;
        return objects::kNoSchema;
    }
};

struct Value {
    uint32_t row;
    std::string_view text, entry, element;  // element: ValueCensusFinding::element
    const std::string& file;
    uint32_t line;
};

// The XML element holding `field`: the ability when it is anywhere below an Abilities list, else its direct parent.
std::string_view holder(const objects::ObjectTypeDatabase& db, objects::FieldIndex field) {
    const objects::FieldColumns& f = db.fields();
    const auto parent = f.parent[field];
    if (parent == objects::kNone) return db.tags().name[db.types().element[f.type[field]]];
    for (auto e = parent; f.parent[e] != objects::kNone; e = f.parent[e])
        if (iequals(db.tag_name(f.parent[e]), "Abilities")) return db.tag_name(e);
    return db.tag_name(parent);
}

template <class Fn>
void for_each_value(const vfs::Vfs& tree, const objects::ObjectTypeDatabase& db, const CensusRows& schema, bool mod_only, Fn&& fn) {
    const auto include = [&](const std::string& path) { return !mod_only || from_mod(tree, path); };
    std::vector<bool> files;
    for (const auto& file : db.files()) files.push_back(include(file.path));
    const objects::FieldColumns& f = db.fields();
    for (objects::FieldIndex i = 0; i < f.size(); ++i) {
        const auto type = f.type[i];
        if (!files[db.types().file[type]]) continue;
        const auto parent = f.parent[i];
        uint32_t row = f.schema[i];
        std::string_view text = f.text[i];
        auto field = i;
        if (parent != objects::kNone && iequals(db.tag_name(parent), "Abilities")) {
            row = f.schema[parent];
            text = db.tag_name(i);
            field = parent;  // the value is a name in the Abilities list
        } else {
            if (f.child_count[i] || text.empty()) continue;
            if (parent != objects::kNone && iequals(db.tag_name(parent), "Unit_Ability") && iequals(db.tag_name(i), "Type"))
                row = schema.ability_type;
        }
        if (row < schema.rows.size()) fn(Value{row, text, db.types().name[type], holder(db, field), db.file_of(type), f.line[i]});
    }
    std::vector<uint8_t> bytes;
    for (const XmlDatabase& table : xml_databases()) {
        for (const std::string& path : database_files(tree, table)) {
            if (!include(path) || !tree.read(path, bytes)) continue;
            const data::XmlDocument doc = data::XmlDocument::parse(bytes, path);
            if (!doc.ok()) continue;
            for (const auto& [entry, field] : checked_elements(doc, table)) {
                const std::string_view text = field.text_trimmed();
                if (text.empty() || field.child_count()) continue;
                const uint32_t row = schema.find(table, field.name());
                if (row == objects::kNoSchema) continue;
                const auto name = ascii_trim(entry.attribute("Name"));
                fn(Value{row, text, name.empty() ? entry.name() : name, entry.name(), path, field.line()});
            }
        }
    }
}

// The base XML lists (including their order and duplicates), the files they name and every checked row determine
// the summary. It holds totals per schema row and no examples. Bump the prefix when changing the summary's meaning or encoding.
std::filesystem::path cache_path(const std::string& dir, const vfs::Vfs& tree, const CensusRows& schema) {
    if (dir.empty()) return {};
    ByteWriter key;
    for (const auto& row : schema.rows) key.str(row.owner).str(row.tag).u8(row.code);
    std::vector<uint8_t> bytes;
    const auto fingerprint = [&](const std::string& path) {
        key.str(path);
        if (tree.read(path, bytes)) key.u64(fnv1a64(bytes));
        else key.u64(0);
    };
    const auto include = [&](const XmlDatabase& db) {
        if (!db.list.empty()) fingerprint("Data\\XML\\" + std::string(db.list));
        for (const auto& path : database_files(tree, db)) fingerprint(path);
    };
    include({"object types", "GameObjectFiles.xml", {}, {}, {}, {}});
    for (const auto& db : xml_databases()) include(db);
    return path_from_utf8(dir) / ("base_census_v1_" + std::to_string(fnv1a64(key.bytes())) + ".bin");
}

bool read_summary(const std::filesystem::path& file, std::vector<Base>& base) {
    std::vector<uint8_t> bytes;
    if (!read_host_file(file, bytes) || bytes.size() < sizeof(uint64_t)) return false;
    ByteReader in(bytes);
    const auto check = in.u64();
    if (check != fnv1a64(std::span<const uint8_t>(bytes).subspan(sizeof(uint64_t)))) return false;
    for (Base& b : base) {
        b.values = in.u32();
        b.numbers = in.u32();
        b.max_items = in.u32();
        b.lo = in.f64();
        b.hi = in.f64();
        b.zero = in.boolean();
        b.shapes = in.u8();
        uint32_t count = 0;
        if (!in.count(count, sizeof(uint32_t))) return false;
        for (uint32_t i = 0; i < count && in.ok(); ++i) b.tokens.insert(in.str());
    }
    return in.ok() && in.done();
}

void save_summary(const std::filesystem::path& file, const std::vector<Base>& base) {
    ByteWriter data;
    for (const Base& b : base) {
        data.u32(b.values).u32(b.numbers).u32(b.max_items).f64(b.lo).f64(b.hi).boolean(b.zero).u8(b.shapes);
        data.u32(static_cast<uint32_t>(b.tokens.size()));
        for (const auto& token : b.tokens) data.str(token);
    }
    std::error_code ec;
    std::filesystem::create_directories(long_path(file.parent_path()), ec);
    if (!ec) {
        ByteWriter out;
        out.u64(fnv1a64(data.bytes())).raw(data.bytes());
        (void)write_file_atomic(file, out.bytes());
    }
}

bool token_field(const objects::FieldSchema& row) {
    const auto conv = objects::conv_of_code(row.code);
    return conv == objects::Conv::Enum || conv == objects::Conv::Mask || row.tag.ends_with("Behavior") ||
           row.tag == "Abilities" || (row.owner == "Unit_Ability" && row.tag == "Type") ||
           row.tag == "Damage_Type" || row.tag == "Armor_Type" || row.tag == "Shield_Armor_Type" ||
           row.tag == "Damage_Types" || row.tag == "Armor_Types";
}

bool known_token(const objects::FieldSchema& row, const std::string& token, const objects::EnumRegistry& enums,
                 const std::vector<Base>& base) {
    if (row.tag.ends_with("Behavior")) return objects::behavior_type_id(token) != objects::kNoBehavior;
    if (row.tag == "Abilities") return objects::is_sub_object_element(token);
    if (row.owner == "Unit_Ability" && row.tag == "Type") return tactical::abilities::ability_type_from_name(token) != 0;
    if (row.code == 0x17) {
        const auto types = objects::find_field_schema(row.tag == "Damage_Type" ? "Damage_Types" : "Armor_Types", "GameConstants");
        return types < base.size() && base[types].tokens.contains(token);
    }
    if (row.code == 0x32) return objects::ship_class_value(token).has_value();
    if (row.code == 0x4a) return objects::projectile_category_value(token) >= 0;
    if (row.code == 0x52) return objects::combat_mod_value(token).has_value();
    if (const auto id = objects::enum_of_type_field(row.tag)) return enums.get(*id).lookup(token).has_value();
    return false;
}

std::vector<Base> base_summary(const vfs::Vfs& tree, const CensusRows& schema, const std::string& cache_dir) {
    const auto file = cache_path(cache_dir, tree, schema);
    std::vector<Base> base(schema.rows.size());
    if (!file.empty()) {
        if (read_summary(file, base)) return base;
        base.assign(schema.rows.size(), {});
    }
    objects::ObjectTypeDatabase base_db;
    if (!base_db.load(tree)) throw std::runtime_error("the base game's object types did not load");
    for_each_value(tree, base_db, schema, false, [&](const Value& v) {
        const auto& row = schema.rows[v.row];
        const std::string_view text = v.text;
        Base& b = base[v.row];
        if (token_field(row))
            for (const auto token : objects::split_type_list(text, false, true)) b.tokens.insert(ascii_upper(token));
        ++b.values;
        const Form form = form_of(text);
        b.shapes |= form.shape;
        b.max_items = std::max(b.max_items, form.items);
        if (scalar_number(objects::conv_of_code(row.code)) && form.shape == kNumber) {
            const double x = objects::c_atof(text);
            b.lo = b.numbers ? std::min(b.lo, x) : x;
            b.hi = b.numbers ? std::max(b.hi, x) : x;
            b.zero = b.zero || x == 0;
            ++b.numbers;
        }
    });

    if (!file.empty()) save_summary(file, base);
    return base;
}

}  // namespace

void check_value_census(const GameData& d, ModCheckReport& r, const std::string& cache_dir) {
    std::unique_ptr<vfs::Vfs> base_tree = base_game_vfs(r);
    if (!base_tree) throw std::runtime_error("the base game did not mount");
    const CensusRows schema;
    const auto& rows = schema.rows;
    const auto base = base_summary(*base_tree, schema, cache_dir);
    objects::EnumRegistry enums;
    enums.load_dynamic(*base_tree);
    std::map<std::string, std::string_view, std::less<>> defaults;  // lower tag -> constructor default text
    for (const auto& [tag, value] : objects::type_field_defaults()) defaults.emplace(ascii_lower(tag), value);
    std::vector<const objects::TagLedgerRow*> ledger(rows.size(), nullptr);
    std::vector<int8_t> settled(rows.size(), -1);  // -1: not looked up yet
    std::map<std::pair<uint32_t, Kind>, Acc> found;
    for_each_value(*d.vfs, d.raw, schema, true, [&](const Value& v) {
        const uint32_t sr = v.row;
        const objects::FieldSchema& row = rows[sr];
        if (settled[sr] < 0) {
            ledger[sr] = objects::find_tag_ledger(row.owner, row.tag);
            const auto st = ledger[sr] ? ledger[sr]->state : objects::LedgerState::Unread;
            settled[sr] = static_cast<int8_t>(st == objects::LedgerState::RetailUnused || st == objects::LedgerState::OutOfScope ||
                          st == objects::LedgerState::Misfiled);
        }
        if (settled[sr]) return;
        const std::string_view text = v.text;
        const Base& b = base[sr];
        const auto record = [&](Verdict verdict, std::string_view example) {
            Acc& a = found[{sr, verdict.kind}];
            if (++a.f.values > 1 && verdict.score <= a.score) return;
            a.score = verdict.score;
            a.f.kind = kKindNames[verdict.kind];
            a.f.factor = verdict.factor;
            a.f.mod_items = verdict.items;
            a.f.mod_value = one_line(example);
            a.f.element = v.element;
            a.f.type = v.entry.empty() ? "(unnamed)" : std::string(v.entry);
            a.f.file = v.file;
            a.f.line = v.line;
        };
        if (token_field(row)) {
            for (const auto part : objects::split_type_list(text, false, true)) {
                const std::string token = ascii_upper(part);
                if (b.tokens.contains(token) || !known_token(row, token, enums, base)) continue;
                record({kUnusedToken}, part);
                break;
            }
        }
        Verdict verdict;
        if (b.values == 0) {
            std::string_view def;
            if (const auto it = defaults.find(ascii_lower(row.tag)); it != defaults.end() && object_type_owner(row.owner)) def = it->second;
            if (default_value(text, row.code, def)) return;  // a type that leaves the tag out has it: the tag is in use
            verdict.kind = kBaseUnused;
        } else if (row.kind() != objects::FieldKind::Bool) verdict = judge(b, row, text);
        if (verdict.kind != kNoFinding) record(verdict, text);
    });
    for (auto& [key, a] : found) {
        const uint32_t sr = key.first;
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
