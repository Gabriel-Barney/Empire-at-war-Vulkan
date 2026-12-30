#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "alamo/galactic/galactic_ids.hpp"
#include "alamo/objects/object_store.hpp"

namespace alamo::sim {

class TacticalMode;

struct BattlePads {
    struct PadState {
        objects::ObjectId pad = objects::kNoObjectId;
        objects::ObjectId uc = objects::kNoObjectId, built = objects::kNoObjectId;
        int32_t builder = -1;
        uint32_t uc_end = 0, cooldown_start = 0, cooldown_end = 0;
        bool locked = false;
        objects::TypeIndex built_type = objects::kNone;  // §6.5: the built child's type (persistence removal)
    };

    using PadRecord = galactic::PersistedBuiltObject;
    bool build_sfx = false;                     // set by tactical_build around its pad_build call
    // Non-zero map base levels, sorted by pad id. Loaded ids replace the rebuild's map table (state v20).
    std::vector<std::pair<objects::ObjectId, int32_t>> levels;
    std::vector<PadState> states;  // ascending pad id
    bool used = false;
    TacticalMode* mode = nullptr;
    std::vector<PadRecord>* records = nullptr;  // §9.4 galactic persistence (GalacticSim::built_objects of the planet)
    bool restore = true;                         // §9.4 recreate at setup (false while a save is loaded)
    std::vector<uint32_t> start_types;           // #916: the record types setup added to the tables (pad_start_types)

    bool has_activity() const { return used; }
    void bind_mode(TacticalMode& current) { mode = &current; }
    void set_build_sound(bool enabled) { build_sfx = enabled; }
    const std::vector<PadState>& all() const { return states; }

    PadState* find_by_child(objects::ObjectId child) { return find_child(std::span{states}, child); }
    const PadState* find_by_child(objects::ObjectId child) const { return find_child(std::span{states}, child); }

    const PadState* find(objects::ObjectId id) const {
        const auto it = std::lower_bound(states.begin(), states.end(), id, before);
        return it != states.end() && it->pad == id ? &*it : nullptr;
    }

    PadState* lookup(objects::ObjectId id, bool create) {
        auto it = std::lower_bound(states.begin(), states.end(), id, before);
        if (it != states.end() && it->pad == id) return &*it;
        if (!create) return nullptr;
        PadState state;
        state.pad = id;
        used = true;
        return &*states.insert(it, state);
    }

    void record_level(objects::ObjectId id, int32_t value) {
        const auto it = std::lower_bound(levels.begin(), levels.end(), id, level_before);
        if (it == levels.end() || it->first != id) levels.insert(it, {id, value});
    }

    int32_t level(objects::ObjectId id) const {
        const auto it = std::lower_bound(levels.begin(), levels.end(), id, level_before);
        return it != levels.end() && it->first == id ? it->second : 0;
    }

    void bind_records(std::vector<PadRecord>* source, bool restore_children) {
        records = source;
        restore = restore_children;
    }
    bool restoring() const { return restore; }
    std::span<const PadRecord> saved_children() const {
        return records ? std::span<const PadRecord>(*records) : std::span<const PadRecord>{};
    }

    // #916: on load the caller already supplied the saved list of types.
    const std::vector<uint32_t>& setup_types(std::size_t count) {
        if (records && restore) {
            start_types.clear();
            for (const PadRecord& r : *records)
                if (r.type < count && std::find(start_types.begin(), start_types.end(), r.type) == start_types.end())
                    start_types.push_back(r.type);
        }
        return start_types;
    }

private:
    template <class State>
    static State* find_child(std::span<State> pads, objects::ObjectId child) {
        if (child == objects::kNoObjectId) return nullptr;
        // Sale and refund preview both use the last matching pad in id order.
        for (auto it = pads.rbegin(); it != pads.rend(); ++it)
            if (it->built == child) return &*it;
        return nullptr;
    }

    static bool before(const PadState& state, objects::ObjectId id) { return state.pad < id; }
    static bool level_before(const std::pair<objects::ObjectId, int32_t>& entry, objects::ObjectId id) {
        return entry.first < id;
    }
};

}  // namespace alamo::sim
