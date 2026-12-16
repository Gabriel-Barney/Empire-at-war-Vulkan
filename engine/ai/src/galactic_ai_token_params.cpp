#include "galactic_ai_tokens_impl.hpp"

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace alamo::ai {

namespace token_detail {

std::vector<std::string_view> param_texts(std::span<const Param> params, std::string_view name) {
    std::vector<std::string_view> out;
    for (const Param& p : params)
        if (ai_iequal(p.name, name)) {
            if (p.value.kind == ParamValue::Kind::Enum)
                for (const std::string& e : p.value.enum_values) out.emplace_back(e);
            else if (p.value.kind != ParamValue::Kind::Number)
                out.emplace_back(p.value.text);
        }
    return out;
}
bool has_param(std::span<const Param> params, std::string_view name) {
    for (const Param& p : params)
        if (ai_iequal(p.name, name)) return true;
    return false;
}
bool param_number(std::span<const Param> params, std::string_view name, double& out) {
    for (const Param& p : params)
        if (ai_iequal(p.name, name) && p.value.kind == ParamValue::Kind::Number) {
            out = p.value.number;
            return true;
        }
    return false;
}
// Parameter_Category as a GameObjectCategoryType mask, read with 0x5f4780 (a raw qword) [H]: a `Type[...]` literal carries
// the value its converter gave when the equation was built (A2I_TOKENS_RE §3.1; with A2J t07 that converter may come from
// Data\XML\Enum), so it is used as is; a "#<hex>" text is a raw mask (the binding 0x5f2430 makes,
// GalacticSimTokenResolver::enemy_force); any other text is looked up by name in `categories`. Numbers add nothing.
// No Parameter_Category = every bit.
uint64_t category_mask_of(std::span<const Param> params, const objects::EnumConverter* categories) {
    if (!has_param(params, "Parameter_Category")) return kAllCategories;
    uint64_t m = 0;
    for (const Param& p : params) {
        if (!ai_iequal(p.name, "Parameter_Category")) continue;
        if (p.value.kind == ParamValue::Kind::Enum) {
            m |= static_cast<uint64_t>(p.value.enum_value);
        } else if (p.value.kind != ParamValue::Kind::Number) {
            const std::string_view n = p.value.text;
            if (!n.empty() && n[0] == '#') {
                uint64_t parsed = 0;
                if (std::from_chars(n.data() + 1, n.data() + n.size(), parsed, 16).ec == std::errc{}) m |= parsed;
            } else m |= ai_category_bit(n, categories);
        }
    }
    return m;
}
std::string mask_text(uint64_t m) {
    char b[24];
    std::snprintf(b, sizeof b, "#%llx", static_cast<unsigned long long>(m));
    return b;
}
// The cache key of a parameter set (AI_GALACTIC_TOKENS §9.9 [H]: equality 0x5f3990 = the same number of bindings, each with
// an equal binding of the same token; order-free): one "NAME=value" part per parameter, sorted. Numbers exactly (%.17g);
// texts upper-case [port: the original compares strings byte by byte]. `category_as_mask`: Parameter_Category is the 64-bit
// mask value (type 10, read by the force leaves), so an equation's {Parameter_Category = ...} and 0x5f2430's mask are the
// same key when the masks are equal.
std::string param_key(std::span<const Param> params, bool category_as_mask, const objects::EnumConverter* categories) {
    auto format_one = [&](const Param& p) {
        std::string k = ai_upper_copy(p.name);
        k += '=';
        if (category_as_mask && ai_iequal(p.name, "Parameter_Category")) {
            k += mask_text(category_mask_of(std::span<const Param>(&p, 1), categories));
        } else {
            switch (p.value.kind) {
                case ParamValue::Kind::Number: {
                    char b[40];
                    std::snprintf(b, sizeof b, "%.17g", p.value.number);
                    k += b;
                    break;
                }
                case ParamValue::Kind::Enum:
                    k += ai_upper_copy(p.value.text);
                    for (const std::string& e : p.value.enum_values) (k += '|') += ai_upper_copy(e);
                    break;
                default: k += ai_upper_copy(p.value.text); break;
            }
        }
        return k;
    };
    if (params.size() == 1) {
        std::string out = format_one(params[0]);
        out += ';';
        return out;
    }
    std::vector<std::string> parts;
    parts.reserve(params.size());
    for (const Param& p : params) parts.push_back(format_one(p));
    std::sort(parts.begin(), parts.end());
    std::string out;
    for (const std::string& s : parts) (out += s) += ';';
    return out;
}

// param_key behind a per-thread memo: a perception equation hands the same parameter span to its leaf on every
// evaluation, and building the key (upper-case copies, %.17g, a sort) was most of a leaf-cache hit (Thrawn's Revenge:
// ~170 IsConnectedTo leaves per Is_Connected_To_Enemy, a free-store burst of seconds). An entry is used only when the
// span, the mode and the converter match and the parameters still equal the copy it was built from, so a reused span
// with other contents builds its own key. Pure function of the parameters: the key, the cache and its CRC are unchanged.
// `id` (when given): the key's number (GalacticSimTokenResolver::params_id).
const std::string& param_key_memo(std::span<const Param> params, bool category_as_mask, const objects::EnumConverter* categories,
                                  uint32_t* id, uint32_t param_uid) {
    // limit: guard (direct-indexed param_uid fast path; >= falls back to hash memo)
    constexpr uint32_t kMaxDirectUid = 65536;
    if (param_uid != 0 && param_uid < kMaxDirectUid) {
        struct DirectKeyEntry {
            bool category_as_mask = false;
            bool ready = false;
            const objects::EnumConverter* categories = nullptr;
            uint32_t id = 0;
            std::string key;
        };
        thread_local std::vector<DirectKeyEntry> direct;
        const auto uid = static_cast<size_t>(param_uid);
        if (uid >= direct.size()) direct.resize(uid + 1u);
        DirectKeyEntry& d = direct[uid];
        if (d.ready && d.category_as_mask == category_as_mask && d.categories == categories) {
            if (id) *id = d.id;
            return d.key;
        }
        d.key = param_key(params, category_as_mask, categories);
        d.id = GalacticSimTokenResolver::params_id(d.key);
        if (id) *id = d.id;
        d.category_as_mask = category_as_mask;
        d.categories = categories;
        d.ready = true;
        return d.key;
    }
    struct Entry {
        const Param* data = nullptr;
        size_t size = 0;
        uint32_t uid = 0;
        bool category_as_mask = false;
        const objects::EnumConverter* categories = nullptr;
        std::vector<Param> copy;
        std::string key;
        uint32_t id = 0;
    };
    // limit: guard memo slots per thread for parameter keys; a collision only recomputes the key. Sized for a large
    // mod's working set (Thrawn's Revenge: ~170 spans in Is_Connected_To_Enemy alone): at 256 the slots evicted each
    // other and most leaves rebuilt their key.
    constexpr size_t kSlots = 4096;
    thread_local std::vector<Entry> memo(kSlots);
    const auto same = [](const Param& a, const Param& b) {
        return a.name == b.name && a.value.kind == b.value.kind && std::bit_cast<uint64_t>(a.value.number) == std::bit_cast<uint64_t>(b.value.number) &&
               a.value.text == b.value.text && a.value.enum_values == b.value.enum_values && a.value.enum_value == b.value.enum_value;
    };
    const uint64_t h = (param_uid != 0 ? static_cast<uint64_t>(param_uid)
                                       : (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(params.data())) ^ params.size())) *
                       0x9E3779B97F4A7C15ull;
    Entry& e = memo[static_cast<size_t>(h >> 52) % kSlots];  // the product's top 12 bits
    if (e.size == params.size() && e.category_as_mask == category_as_mask && e.categories == categories &&
        (param_uid != 0
             ? (e.uid == param_uid)
             : (e.uid == 0 && e.data == params.data() && std::equal(params.begin(), params.end(), e.copy.begin(), e.copy.end(), same)))) {
        if (id) *id = e.id;
        return e.key;
    }
    e.key = param_key(params, category_as_mask, categories);
    e.id = GalacticSimTokenResolver::params_id(e.key);
    if (id) *id = e.id;
    e.uid = param_uid;
    if (param_uid == 0) e.copy.assign(params.begin(), params.end());
    else e.copy.clear();
    e.data = params.data();
    e.size = params.size();
    e.category_as_mask = category_as_mask;
    e.categories = categories;
    return e.key;
}

static ParamResolved build_param_resolved(std::span<const Param> params, const gal::GalacticRules& rules) {
    ParamResolved r;
    auto add_type = [&](std::string_view name) {
        const uint32_t t = rules.find_type(name);
        r.type_ids_ordered.push_back(t);
        if (t != gal::kNoIndex) r.type_ids_sorted.push_back(t);
    };
    auto add_faction = [&](std::string_view name) {
        for (uint32_t fi = 0; fi < rules.factions.size(); ++fi) {
            if (!ai_iequal(rules.factions[fi].name, name)) continue;
            if (r.first_faction == gal::kNoIndex) r.first_faction = fi;
            if (fi < 64u) r.faction_mask |= uint64_t{1} << fi;
            else r.faction_ids_hi.push_back(fi);
        }
    };
    bool set_only_complete = false, set_attenuator = false, set_count = false, set_level = false;
    for (const Param& p : params) {
        if (ai_iequal(p.name, "Parameter_Type")) {
            r.has_type = true;
            if (p.value.kind == ParamValue::Kind::Enum) {
                for (const std::string& ev : p.value.enum_values) add_type(ev);
            } else if (p.value.kind != ParamValue::Kind::Number) {
                add_type(p.value.text);
            }
        } else if (ai_iequal(p.name, "Parameter_Faction")) {
            r.has_faction = true;
            if (p.value.kind == ParamValue::Kind::Enum) {
                for (const std::string& ev : p.value.enum_values) add_faction(ev);
            } else if (p.value.kind != ParamValue::Kind::Number) {
                add_faction(p.value.text);
            }
        } else if (!set_only_complete && p.value.kind == ParamValue::Kind::Number &&
                   ai_iequal(p.name, "Parameter_Only_Consider_Complete")) {
            r.only_complete = p.value.number;
            set_only_complete = true;
        } else if (!set_attenuator && p.value.kind == ParamValue::Kind::Number &&
                   ai_iequal(p.name, "Parameter_Attenuator")) {
            r.attenuator = p.value.number;
            set_attenuator = true;
        } else if (!set_count && p.value.kind == ParamValue::Kind::Number &&
                   ai_iequal(p.name, "Parameter_Count")) {
            r.count = p.value.number;
            set_count = true;
        } else if (!set_level && p.value.kind == ParamValue::Kind::Number &&
                   ai_iequal(p.name, "Parameter_Level")) {
            r.level = p.value.number;
            set_level = true;
        }
    }
    if (r.type_ids_sorted.size() > 1) {
        std::sort(r.type_ids_sorted.begin(), r.type_ids_sorted.end());
        r.type_ids_sorted.erase(std::unique(r.type_ids_sorted.begin(), r.type_ids_sorted.end()), r.type_ids_sorted.end());
    }
    if (r.faction_ids_hi.size() > 1) {
        std::sort(r.faction_ids_hi.begin(), r.faction_ids_hi.end());
        r.faction_ids_hi.erase(std::unique(r.faction_ids_hi.begin(), r.faction_ids_hi.end()), r.faction_ids_hi.end());
    }
    return r;
}

const ParamResolved& param_resolved_memo(std::span<const Param> params, const gal::GalacticRules& rules, uint32_t param_uid) {
    if (params.empty()) {
        static const ParamResolved kEmpty{};
        return kEmpty;
    }
    // limit: guard (direct-indexed param_uid fast path; >= falls back to hash memo)
    constexpr uint32_t kMaxDirectUid = 65536;
    if (param_uid != 0 && param_uid < kMaxDirectUid) {
        struct DirectResolvedEntry {
            const gal::GalacticRules* rules = nullptr;
            const gal::TypeInfo* types_data = nullptr;
            size_t type_count = 0;
            const gal::FactionRules* factions_data = nullptr;
            size_t faction_count = 0;
            ParamResolved resolved;
        };
        thread_local std::vector<DirectResolvedEntry> direct;
        const auto uid = static_cast<size_t>(param_uid);
        if (uid >= direct.size()) direct.resize(uid + 1u);
        DirectResolvedEntry& d = direct[uid];
        if (d.rules == &rules && d.types_data == rules.types.data() && d.type_count == rules.types.size() &&
            d.factions_data == rules.factions.data() && d.faction_count == rules.factions.size()) {
            return d.resolved;
        }
        d.resolved = build_param_resolved(params, rules);
        d.rules = &rules;
        d.types_data = rules.types.data();
        d.type_count = rules.types.size();
        d.factions_data = rules.factions.data();
        d.faction_count = rules.factions.size();
        return d.resolved;
    }
    struct Entry {
        const Param* data = nullptr;
        size_t size = 0;
        uint32_t uid = 0;
        const gal::GalacticRules* rules = nullptr;
        const gal::TypeInfo* types_data = nullptr;
        size_t type_count = 0;
        const gal::FactionRules* factions_data = nullptr;
        size_t faction_count = 0;
        std::vector<Param> copy;
        ParamResolved resolved;
    };
    // limit: guard per-thread memo slots for pre-resolved token parameters; collisions only recompute the entry.
    constexpr size_t kSlots = 4096;
    thread_local std::vector<Entry> memo(kSlots);
    const auto same = [](const Param& a, const Param& b) {
        return a.name == b.name && a.value.kind == b.value.kind &&
               std::bit_cast<uint64_t>(a.value.number) == std::bit_cast<uint64_t>(b.value.number) &&
               a.value.text == b.value.text && a.value.enum_values == b.value.enum_values &&
               a.value.enum_value == b.value.enum_value;
    };
    const uint64_t h = (param_uid != 0 ? static_cast<uint64_t>(param_uid)
                                       : (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(params.data())) ^ params.size())) *
                       0x9E3779B97F4A7C15ull;
    Entry& e = memo[static_cast<size_t>(h >> 52) % kSlots];
    if (e.size == params.size() && e.rules == &rules &&
        e.types_data == rules.types.data() && e.type_count == rules.types.size() &&
        e.factions_data == rules.factions.data() && e.faction_count == rules.factions.size() &&
        (param_uid != 0
             ? (e.uid == param_uid)
             : (e.uid == 0 && e.data == params.data() && std::equal(params.begin(), params.end(), e.copy.begin(), e.copy.end(), same)))) {
        return e.resolved;
    }
    e.resolved = build_param_resolved(params, rules);
    e.uid = param_uid;
    if (param_uid == 0) e.copy.assign(params.begin(), params.end());
    else e.copy.clear();
    e.data = params.data();
    e.size = params.size();
    e.rules = &rules;
    e.types_data = rules.types.data();
    e.type_count = rules.types.size();
    e.factions_data = rules.factions.data();
    e.faction_count = rules.factions.size();
    return e.resolved;
}

}  // namespace token_detail

}  // namespace alamo::ai
