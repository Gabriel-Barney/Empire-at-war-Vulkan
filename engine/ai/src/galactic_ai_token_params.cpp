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

}  // namespace token_detail

// ================================================================ GalacticSimTokenResolver::ParamMemo

void GalacticSimTokenResolver::ParamMemo::RefreshScratch::clear_and_shrink() {
    auto release = [](auto& v) {
        v.clear();
        v.shrink_to_fit();
    };
    release(owner_changed);
    release(now_surface);
    release(landed);
    release(per_player);
    release(active_players);
    release(vis_nodes);
    vis_lo = CacheKey{};
    release(player_jobs);
    release(tmp_nodes);
    release(seen_planet);
    release(touched_planets);
    release(active_idx);
    batch_lo = CacheKey{};
}

bool GalacticSimTokenResolver::ParamMemo::ensure_direct_set(uint64_t set_id) noexcept {
    if (set_id == 0) return false;
    uint64_t cur = direct_set_id.load(std::memory_order_acquire);
    if (cur == set_id) return true;
    if (cur != 0) return false;
    return direct_set_id.compare_exchange_strong(cur, set_id, std::memory_order_acq_rel, std::memory_order_acquire) ||
           cur == set_id;
}

token_detail::ParamKeyResult GalacticSimTokenResolver::ParamMemo::key_memo(
    const GalacticSimTokenResolver& r, std::span<const Param> params, bool category_as_mask,
    const objects::EnumConverter* categories, uint32_t param_uid, uint64_t param_set_id) {
    const size_t chunk = static_cast<size_t>(param_uid) >> kChunkShift;
    const size_t slot = static_cast<size_t>(param_uid) & kChunkMask;
    const size_t mode = category_as_mask ? 1u : 0u;
    if (param_uid != 0 && param_set_id != 0 && chunk < kMaxChunks &&
        direct_set_id.load(std::memory_order_acquire) == param_set_id) {
        if (const KeyChunk* ch = key_chunks[chunk].load(std::memory_order_acquire)) {
            if (const KeyEntry* hit = ch->slots[slot][mode].load(std::memory_order_acquire)) {
                return token_detail::ParamKeyResult{&hit->key, {}, hit->id};
            }
        }
    }
    std::string k = token_detail::param_key(params, category_as_mask, categories);
    const uint32_t id = r.params_id(k);
    if (param_uid != 0 && chunk < kMaxChunks && ensure_direct_set(param_set_id)) {
        std::lock_guard<std::mutex> lock(key_mu);
        KeyChunk* ch = key_chunks[chunk].load(std::memory_order_relaxed);
        if (!ch) {
            auto fresh = std::make_unique<KeyChunk>();
            ch = fresh.get();
            key_chunk_owners.push_back(std::move(fresh));
            key_chunks[chunk].store(ch, std::memory_order_release);
        }
        if (const KeyEntry* existing = ch->slots[slot][mode].load(std::memory_order_relaxed)) {
            return token_detail::ParamKeyResult{&existing->key, {}, existing->id};
        }
        key_storage.push_back(KeyEntry{std::move(k), id});
        const KeyEntry* entry = &key_storage.back();
        ch->slots[slot][mode].store(entry, std::memory_order_release);
        return token_detail::ParamKeyResult{&entry->key, {}, entry->id};
    }
    return token_detail::ParamKeyResult{nullptr, std::move(k), id};
}

token_detail::ParamResolvedRef GalacticSimTokenResolver::ParamMemo::resolved_memo(
    std::span<const Param> params, const galactic::GalacticRules& rules, uint32_t param_uid, uint64_t param_set_id) {
    if (params.empty()) {
        static const token_detail::ParamResolved kEmpty{};
        return token_detail::ParamResolvedRef{&kEmpty, {}};
    }
    const size_t chunk = static_cast<size_t>(param_uid) >> kChunkShift;
    const size_t slot = static_cast<size_t>(param_uid) & kChunkMask;
    if (param_uid != 0 && param_set_id != 0 && chunk < kMaxChunks &&
        direct_set_id.load(std::memory_order_acquire) == param_set_id &&
        rules_bound.load(std::memory_order_acquire) && bound_rules.matches(rules)) {
        if (const ResolvedChunk* ch = resolved_chunks[chunk].load(std::memory_order_acquire)) {
            if (const token_detail::ParamResolved* hit = ch->slots[slot].load(std::memory_order_acquire)) {
                return token_detail::ParamResolvedRef{hit, {}};
            }
        }
    }
    token_detail::ParamResolved built = token_detail::build_param_resolved(params, rules);
    if (param_uid != 0 && chunk < kMaxChunks && ensure_direct_set(param_set_id)) {
        std::lock_guard<std::mutex> lock(resolved_mu);
        if (!rules_bound.load(std::memory_order_relaxed)) {
            bound_rules = RulesFingerprint::of(rules);
            rules_bound.store(true, std::memory_order_release);
        } else if (!bound_rules.matches(rules)) {
            return token_detail::ParamResolvedRef{nullptr, std::move(built)};
        }
        ResolvedChunk* ch = resolved_chunks[chunk].load(std::memory_order_relaxed);
        if (!ch) {
            auto fresh = std::make_unique<ResolvedChunk>();
            ch = fresh.get();
            resolved_chunk_owners.push_back(std::move(fresh));
            resolved_chunks[chunk].store(ch, std::memory_order_release);
        }
        if (const token_detail::ParamResolved* existing = ch->slots[slot].load(std::memory_order_relaxed)) {
            return token_detail::ParamResolvedRef{existing, {}};
        }
        resolved_storage.push_back(std::move(built));
        const token_detail::ParamResolved* entry = &resolved_storage.back();
        ch->slots[slot].store(entry, std::memory_order_release);
        return token_detail::ParamResolvedRef{entry, {}};
    }
    return token_detail::ParamResolvedRef{nullptr, std::move(built)};
}

const GalacticSimTokenResolver::ParamMemo::MaskEntry& GalacticSimTokenResolver::ParamMemo::mask_entry(
    const GalacticSimTokenResolver& r, uint64_t mask) {
    const bool need_lock = r.cache_.locking_needed();
    {
        std::shared_lock<std::shared_mutex> lock(mask_mu, std::defer_lock);
        if (need_lock) lock.lock();
        if (const auto it = mask_cache.find(mask); it != mask_cache.end()) return *it->second;
    }
    Param p;
    p.name = "Parameter_Category";
    p.value.kind = ParamValue::Kind::Identifier;
    p.value.text = token_detail::mask_text(mask);
    std::string k = token_detail::param_key(std::span<const Param>(&p, 1), true, nullptr);
    const uint32_t id = r.params_id(k);
    std::unique_lock<std::shared_mutex> lock(mask_mu, std::defer_lock);
    if (need_lock) lock.lock();
    if (const auto it = mask_cache.find(mask); it != mask_cache.end()) return *it->second;
    mask_storage.push_back(MaskEntry{std::move(p), std::move(k), id});
    const MaskEntry* ptr = &mask_storage.back();
    mask_cache.emplace(mask, ptr);
    return *ptr;
}

void GalacticSimTokenResolver::ParamMemo::clear_keys() {
    std::lock_guard<std::mutex> lock(key_mu);
    for (auto& slot : key_chunks) slot.store(nullptr, std::memory_order_relaxed);
    key_chunk_owners.clear();
    key_storage.clear();
}

void GalacticSimTokenResolver::ParamMemo::clear_all() {
    clear_keys();
    {
        std::lock_guard<std::mutex> lock(resolved_mu);
        for (auto& slot : resolved_chunks) slot.store(nullptr, std::memory_order_relaxed);
        resolved_chunk_owners.clear();
        resolved_storage.clear();
        rules_bound.store(false, std::memory_order_relaxed);
        bound_rules = {};
    }
    direct_set_id.store(0, std::memory_order_relaxed);
    {
        std::unique_lock<std::shared_mutex> lock(mask_mu);
        mask_cache.clear();
        mask_storage.clear();
    }
    {
        std::unique_lock<std::shared_mutex> lock(id_mu);
        id_map.clear();
        id_strings.clear();
    }
}

}  // namespace alamo::ai
