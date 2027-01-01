#include "alamo/ai/tactical/perception_world.hpp"

#include <algorithm>

namespace alamo::ai::tactical {

void PerceptionWorld::index() {
    id_index_.clear();
    id_index_.reserve(objects.size());
    for (uint32_t i = 0; i < objects.size(); ++i) id_index_.emplace_back(objects[i].id, i);
    std::sort(id_index_.begin(), id_index_.end());
    constexpr int32_t kRowTable = 1 << 22;  // limit: guard (larger ids take the binary search)
    int32_t top = -1;
    for (const auto& [id, i] : id_index_)
        if (id >= 0 && id < kRowTable) top = std::max(top, id);
    id_row_.assign(static_cast<size_t>(top + 1), -1);
    for (const auto& [id, i] : id_index_)  // ascending (id, index): the first is the lower_bound's
        if (id >= 0 && id < kRowTable && id_row_[static_cast<size_t>(id)] < 0) id_row_[static_cast<size_t>(id)] = static_cast<int32_t>(i);
    if (type_name_id_.size() != types.size()) {
        type_by_name_.clear();
        type_by_name_.reserve(types.size());
        type_name_id_.clear();
        type_name_id_.reserve(types.size());
        for (size_t t = 0; t < types.size(); ++t)
            type_name_id_.push_back(type_by_name_.try_emplace(types[t].name, static_cast<int32_t>(t)).first->second);
    }
}

const PerceptionObject* PerceptionWorld::object(int32_t id) const {
    if (id >= 0 && static_cast<size_t>(id) < id_row_.size()) {
        const int32_t r = id_row_[static_cast<size_t>(id)];
        return r >= 0 ? &objects[static_cast<size_t>(r)] : nullptr;
    }
    const auto it = std::lower_bound(id_index_.begin(), id_index_.end(), std::pair<int32_t, uint32_t>(id, 0u));
    if (it == id_index_.end() || it->first != id) return nullptr;
    return &objects[it->second];
}

int32_t PerceptionWorld::find_type(std::string_view name) const {
    if (type_name_id_.size() == types.size()) {
        const auto it = type_by_name_.find(name);
        return it != type_by_name_.end() ? it->second : -1;
    }
    for (size_t t = 0; t < types.size(); ++t)
        if (iequal(types[t].name, name)) return static_cast<int32_t>(t);
    return -1;
}

int32_t PerceptionWorld::type_name_id(int32_t t) const {
    if (t < 0 || static_cast<size_t>(t) >= types.size()) return -1;
    return type_name_id_.size() == types.size() ? type_name_id_[static_cast<size_t>(t)] : find_type(types[static_cast<size_t>(t)].name);
}

uint8_t PerceptionWorld::rel(int32_t a, int32_t b) const {
    if (a == b) return 0;
    if (!is_player(a) || !is_player(b)) return 1;
    const size_t n = players.size();
    if (relation.size() != n * n) return 1;
    return relation[static_cast<size_t>(a) * n + static_cast<size_t>(b)];
}

const PerceptionType* PerceptionWorld::type_of(const PerceptionObject& o) const {
    if (o.type < 0 || static_cast<size_t>(o.type) >= types.size()) return nullptr;
    return &types[static_cast<size_t>(o.type)];
}

const PerceptionType* PerceptionWorld::rep_type_of(const PerceptionObject& o) const {
    const int32_t t = o.rep_type >= 0 ? o.rep_type : o.type;
    if (t < 0 || static_cast<size_t>(t) >= types.size()) return nullptr;
    return &types[static_cast<size_t>(t)];
}

void PerceptionWorld::object_hard_points(const PerceptionObject& o, std::vector<PerceptionHardPoint>& out) const {
    out.clear();
    if (hard_points) {
        hard_points(o.id, out);
        return;
    }
    out = o.hard_points;
}

}  // namespace alamo::ai::tactical
