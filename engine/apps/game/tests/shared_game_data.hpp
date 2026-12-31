// Process-scoped lazy read-only GameData cache for consolidated retail tests (#2442).
// Loads ALAMO_FOC_DATA or ALAMO_EAW_DATA at most once per process and returns a strictly const pointer so no test
// case can mutate shared data. When the environment variable is unset/empty, returns nullptr with *err_out cleared
// (callers treat that as a skip); when loading fails, returns nullptr with *err_out populated.
#pragma once

#include <memory>
#include <string>

#include "alamo/game/game_data.hpp"
#include "alamo/test/support.hpp"

namespace alamo::test {

namespace detail {

struct SharedGameDataCache {
    bool attempted = false;
    std::string root;
    std::string err;
    std::unique_ptr<game::GameData> data;
};

inline const game::GameData* load_shared_data(SharedGameDataCache& cache, const char* env_var, std::string* err_out) {
    const std::string root = env_or_empty(env_var);
    if (!cache.attempted || cache.root != root) {
        cache.attempted = true;
        cache.root = root;
        cache.err.clear();
        cache.data.reset();
        if (!root.empty()) {
            auto loaded = std::make_unique<game::GameData>();
            std::string err;
            if (game::load_game_data(root, {}, *loaded, &err)) {
                cache.data = std::move(loaded);
            } else {
                cache.err = err.empty() ? std::string("load_game_data failed") : std::move(err);
            }
        }
    }
    if (err_out) *err_out = cache.err;
    return cache.data.get();
}

}  // namespace detail

inline const game::GameData* shared_foc_data(std::string* err_out = nullptr) {
    static detail::SharedGameDataCache cache;
    return detail::load_shared_data(cache, "ALAMO_FOC_DATA", err_out);
}

inline const game::GameData* shared_eaw_data(std::string* err_out = nullptr) {
    static detail::SharedGameDataCache cache;
    return detail::load_shared_data(cache, "ALAMO_EAW_DATA", err_out);
}

}  // namespace alamo::test
