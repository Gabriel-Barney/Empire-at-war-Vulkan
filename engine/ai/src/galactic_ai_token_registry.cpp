#include "galactic_ai_token_specs.hpp"

#include <algorithm>
#include "alamo/ai/ai_types.hpp"

namespace alamo::ai {

namespace token_detail {
const TokenSpec* spec_of(TokenScope scope, std::string_view path) {
    const auto* it = std::lower_bound(std::begin(kTokenSpecs), std::end(kTokenSpecs), std::pair(scope, path),
                                      [](const TokenSpec& t, const std::pair<TokenScope, std::string_view>& v) {
                                          return t.scope < v.first || (t.scope == v.first && t.path < v.second);
                                      });
    return it != std::end(kTokenSpecs) && it->scope == scope && it->path == path ? it : nullptr;
}
}  // namespace token_detail
using namespace token_detail;

namespace {
bool target_path_registered(std::string_view k) {
    if (spec_of(TokenScope::Target, k)) return true;
    if (k.substr(0, 11) == "ENEMYFORCE.") return spec_of(TokenScope::Force, k.substr(11)) != nullptr;
    if (k.substr(0, 14) == "FRIENDLYFORCE.") return spec_of(TokenScope::Force, k.substr(14)) != nullptr;
    return false;
}
}  // namespace

bool GalacticSimTokenResolver::path_registered(Root root, std::string_view k) {
    switch (root) {
        case Root::Self:
        case Root::Human:
        case Root::Enemy:
            if (k.substr(0, 11) == "HOMEPLANET.") return target_path_registered(k.substr(11));
            return spec_of(TokenScope::Player, k) != nullptr;
        case Root::Target:
        case Root::Location: return target_path_registered(k);
        case Root::Game: return spec_of(TokenScope::Game, k) != nullptr;
    }
    return false;
}

std::vector<std::pair<Root, std::string>> GalacticSimTokenResolver::registered_paths() {
    std::vector<std::pair<Root, std::string>> out;
    auto add = [&out](TokenScope scope, Root root, std::string_view prefix) {
        for (const TokenSpec& t : kTokenSpecs)
            if (t.scope == scope) out.emplace_back(root, std::string(prefix) + std::string(t.path));
    };
    add(TokenScope::Player, Root::Self, "");
    add(TokenScope::Target, Root::Target, "");
    add(TokenScope::Force, Root::Target, "ENEMYFORCE.");
    add(TokenScope::Force, Root::Target, "FRIENDLYFORCE.");
    add(TokenScope::Game, Root::Game, "");
    return out;
}

std::vector<GalacticSimTokenResolver::FoggedLeaf> GalacticSimTokenResolver::fogged_leaves() {
    std::vector<FoggedLeaf> out;
    for (const TokenSpec& t : kTokenSpecs) {
        if (t.fog == 0) continue;
        if (t.scope == TokenScope::Force) {
            out.push_back({"ENEMYFORCE." + std::string(t.path), std::string(t.key), t.fog});
            out.push_back({"FRIENDLYFORCE." + std::string(t.path), std::string(t.key_f), t.fog});
        } else {
            out.push_back({std::string(t.path), std::string(t.key), t.fog});
        }
    }
    return out;
}

bool GalacticSimTokenResolver::cache_holds(std::string_view leaf, int32_t inst, int32_t self) const {
    CacheKey lo;
    lo.leaf = std::string(leaf);
    lo.inst = inst;
    lo.self = self;
    lo.rehash();  // no parameters: the node's first entry or later
    CacheShard& sh = cache_.shards[shard_of(lo.leaf_hash)];
    std::lock_guard<std::mutex> lock(sh.mu);
    const LeafCache& shard = sh.entries;
    const auto it = shard.lower_bound(lo);
    return it != shard.end() && it->first.leaf == leaf && it->first.inst == inst && it->first.self == self;
}

}  // namespace alamo::ai
