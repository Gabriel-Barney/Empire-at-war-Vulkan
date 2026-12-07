#include "alamo/objects/type_remap.hpp"

#include <string_view>
#include <unordered_map>

namespace alamo::objects {

namespace {
thread_local const std::span<const uint32_t>* g_active = nullptr;
}

std::vector<uint32_t> build_type_remap(std::span<const std::string> saved, std::span<const std::string> current) {
    std::unordered_map<std::string_view, uint32_t> now;
    now.reserve(current.size());
    for (size_t i = 0; i < current.size(); ++i) now.emplace(current[i], static_cast<uint32_t>(i));  // the first of a name
    std::vector<uint32_t> map(saved.size(), kRemapGone);
    for (size_t i = 0; i < saved.size(); ++i)
        if (const auto it = now.find(saved[i]); it != now.end()) map[i] = it->second;
    return map;
}

TypeRemapScope::TypeRemapScope(std::span<const uint32_t> map) noexcept : prev_(g_active), map_(map) { g_active = &map_; }

TypeRemapScope::~TypeRemapScope() { g_active = prev_; }

const std::span<const uint32_t>* active_type_remap() noexcept { return g_active; }

uint32_t remap_type_index(uint32_t saved) noexcept {
    if (saved == kNone || !g_active) return saved;
    return saved < g_active->size() ? (*g_active)[saved] : kRemapGone;
}

}  // namespace alamo::objects
