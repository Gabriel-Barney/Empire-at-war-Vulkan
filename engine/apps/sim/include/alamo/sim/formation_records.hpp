#pragma once

#include <algorithm>
#include <utility>
#include <vector>

#include "alamo/objects/object_store.hpp"

namespace alamo::sim {

// Both formation lists stay sorted by their movement key, including when an order replaces an existing one.
template <class Records, class Key>
auto find_formation(Records& records, objects::ObjectId id, Key key) {
    const auto it = std::ranges::lower_bound(records, id, {}, key);
    return it != records.end() && (*it).*key == id ? &*it : nullptr;
}

template <class Record, class Key>
void replace_formation(std::vector<Record>& records, Record&& record, Key key) {
    const auto id = record.*key;
    const auto it = std::ranges::lower_bound(records, id, {}, key);
    if (it != records.end() && (*it).*key == id)
        *it = std::move(record);
    else
        records.insert(it, std::move(record));
}

}  // namespace alamo::sim
