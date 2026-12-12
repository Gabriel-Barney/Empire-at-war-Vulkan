#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace alamo::lua { class LuaVm; }
namespace alamo::objects { class ObjectStore; }

namespace alamo::ai::tactical {
class TacticalFreeStore;

// The world retains the clock, snapshot and cursor. Each dispatch reads the live store.
struct FreeStoreUnitService {
    const TacticalFreeStore& fs;
    const objects::ObjectStore& store;
    lua::LuaVm& vm;
    std::vector<std::string>& errors;
    int32_t player;

    void dispatch(int32_t id) const;
};
}  // namespace alamo::ai::tactical
