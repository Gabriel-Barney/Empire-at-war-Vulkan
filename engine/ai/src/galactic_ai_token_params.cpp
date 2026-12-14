#include "galactic_ai_tokens_impl.hpp"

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
            if (!n.empty() && n[0] == '#') m |= std::strtoull(std::string(n.substr(1)).c_str(), nullptr, 16);
            else m |= ai_category_bit(n, categories);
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
    std::vector<std::string> parts;
    parts.reserve(params.size());
    for (const Param& p : params) {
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
        parts.push_back(std::move(k));
    }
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
                                  uint32_t* id = nullptr) {
    struct Entry {
        const Param* data = nullptr;
        size_t size = 0;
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
    const uint64_t h = (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(params.data())) ^ params.size()) * 0x9E3779B97F4A7C15ull;
    Entry& e = memo[static_cast<size_t>(h >> 52) % kSlots];  // the product's top 12 bits
    if (e.data == params.data() && e.size == params.size() && e.category_as_mask == category_as_mask && e.categories == categories &&
        std::equal(params.begin(), params.end(), e.copy.begin(), e.copy.end(), same)) {
        if (id) *id = e.id;
        return e.key;
    }
    e.key = param_key(params, category_as_mask, categories);
    e.id = GalacticSimTokenResolver::params_id(e.key);
    if (id) *id = e.id;
    e.copy.assign(params.begin(), params.end());
    e.data = params.data();
    e.size = params.size();
    e.category_as_mask = category_as_mask;
    e.categories = categories;
    return e.key;
}

}  // namespace token_detail

}  // namespace alamo::ai
