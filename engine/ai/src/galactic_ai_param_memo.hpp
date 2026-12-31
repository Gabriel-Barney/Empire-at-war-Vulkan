#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "alamo/ai/galactic_ai_tokens.hpp"
#include "alamo/galactic/campaign.hpp"

namespace alamo::ai {

namespace token_detail {

struct ParamResolved {
    bool has_type = false;
    bool has_faction = false;
    double only_complete = 0.0;
    double attenuator = 0.0;
    double count = 1.0;
    double level = 1.0;
    uint64_t faction_mask = 0;
    std::vector<uint32_t> faction_ids_hi;
    uint32_t first_faction = galactic::kNoIndex;
    std::vector<uint32_t> type_ids_sorted;
    std::vector<uint32_t> type_ids_ordered;
    bool has_type_match(uint32_t t) const noexcept {
        if (type_ids_sorted.empty()) return false;
        if (type_ids_sorted.size() <= 8) {
            for (const uint32_t id : type_ids_sorted)
                if (id == t) return true;
            return false;
        }
        return std::binary_search(type_ids_sorted.begin(), type_ids_sorted.end(), t);
    }
    bool has_faction_id(uint32_t f) const noexcept {
        if (f == galactic::kNoIndex) return false;
        if (f < 64u) return (faction_mask & (uint64_t{1} << f)) != 0;
        return std::binary_search(faction_ids_hi.begin(), faction_ids_hi.end(), f);
    }
};

struct ParamKeyResult {
    const std::string* ptr = nullptr;  // non-null on memo hit (points into pointer-stable ParamMemo deque)
    std::string owned;                 // populated only on fallback miss (ptr == nullptr)
    uint32_t id = 0;
    std::string_view view() const noexcept { return ptr ? std::string_view(*ptr) : std::string_view(owned); }
};

struct ParamResolvedRef {
    const ParamResolved* ptr = nullptr;  // non-null on memo hit (points into pointer-stable ParamMemo deque or kEmpty)
    ParamResolved owned;                 // populated only on fallback miss (ptr == nullptr)
    const ParamResolved* operator->() const noexcept { return ptr ? ptr : &owned; }
    const ParamResolved& operator*() const noexcept { return ptr ? *ptr : owned; }
};

std::string param_key(std::span<const Param> params, bool category_as_mask, const objects::EnumConverter* categories);

}  // namespace token_detail

struct GalacticSimTokenResolver::ParamMemo {
    static constexpr size_t kChunkShift = 8;
    static constexpr size_t kChunkSize = size_t{1} << kChunkShift;  // 256 uids per chunk
    static constexpr size_t kChunkMask = kChunkSize - 1;
    // limit: dynamic chunk table size for direct-indexed param_uid fast path (falls back to stack build past this)
    static constexpr size_t kMaxChunks = 1024;

    struct KeyEntry {
        std::string key;
        uint32_t id = 0;
    };
    struct KeyChunk {
        std::array<std::array<std::atomic<const KeyEntry*>, 2>, kChunkSize> slots{};
    };
    struct ResolvedChunk {
        std::array<std::atomic<const token_detail::ParamResolved*>, kChunkSize> slots{};
    };
    struct MaskEntry {
        Param param;
        std::string key;
        uint32_t id = 0;
    };
    struct RulesFingerprint {
        const galactic::GalacticRules* rules = nullptr;
        const galactic::TypeInfo* types_data = nullptr;
        size_t types_size = 0;
        const galactic::FactionRules* factions_data = nullptr;
        size_t factions_size = 0;
        bool matches(const galactic::GalacticRules& r) const noexcept {
            return rules == &r && types_data == r.types.data() && types_size == r.types.size() &&
                   factions_data == r.factions.data() && factions_size == r.factions.size();
        }
        static RulesFingerprint of(const galactic::GalacticRules& r) noexcept {
            return RulesFingerprint{&r, r.types.data(), r.types.size(), r.factions.data(), r.factions.size()};
        }
    };
    struct RefreshJob {
        PlanetIndex planet = 0;
        uint16_t fog_idx = 0;
        uint8_t was_crc_ready = 0;
        uint8_t stored = 0;
        LeafCache::value_type* node = nullptr;
    };
    struct RefreshScratch {
        std::vector<uint8_t> owner_changed;
        std::vector<int32_t> now_surface;
        std::vector<uint8_t> landed;
        std::vector<std::vector<PlanetIndex>> per_player;
        std::vector<size_t> active_players;
        std::vector<LeafCache::value_type*> vis_nodes;
        CacheKey vis_lo;
        std::vector<std::vector<RefreshJob>> player_jobs;
        std::vector<LeafCache::value_type*> tmp_nodes;
        std::vector<uint8_t> seen_planet;
        std::vector<PlanetIndex> touched_planets;
        std::vector<size_t> active_idx;
        CacheKey batch_lo;
        void clear_and_shrink();
    };

    std::atomic<uint64_t> direct_set_id{0};

    std::mutex key_mu;
    std::array<std::atomic<KeyChunk*>, kMaxChunks> key_chunks{};
    std::deque<KeyEntry> key_storage;
    std::vector<std::unique_ptr<KeyChunk>> key_chunk_owners;

    std::mutex resolved_mu;
    std::array<std::atomic<ResolvedChunk*>, kMaxChunks> resolved_chunks{};
    std::deque<token_detail::ParamResolved> resolved_storage;
    std::vector<std::unique_ptr<ResolvedChunk>> resolved_chunk_owners;
    std::atomic<bool> rules_bound{false};
    RulesFingerprint bound_rules;

    std::shared_mutex id_mu;
    std::deque<std::string> id_strings;
    std::unordered_map<std::string_view, uint32_t> id_map;

    std::shared_mutex mask_mu;
    std::deque<MaskEntry> mask_storage;
    std::unordered_map<uint64_t, const MaskEntry*> mask_cache;

    RefreshScratch scratch;

    bool ensure_direct_set(uint64_t set_id) noexcept;
    token_detail::ParamKeyResult key_memo(const GalacticSimTokenResolver& r, std::span<const Param> params,
                                          bool category_as_mask, const objects::EnumConverter* categories,
                                          uint32_t param_uid, uint64_t param_set_id);
    token_detail::ParamResolvedRef resolved_memo(std::span<const Param> params, const galactic::GalacticRules& rules,
                                                 uint32_t param_uid, uint64_t param_set_id);
    const MaskEntry& mask_entry(const GalacticSimTokenResolver& r, uint64_t mask);
    void clear_keys();
    void clear_all();
};

}  // namespace alamo::ai
