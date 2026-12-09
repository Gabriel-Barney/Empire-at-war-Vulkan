#pragma once
// #144 (Design B on the issue): Load anyway across a changed object type list. A save stores type indices of the data it
// was made with; when the current data orders its types differently, every saved index must be read through a map from
// the saved list to the current one, by name. While a TypeRemapScope is alive on a thread, the save readers that take a
// type index (read_type_index) map it; with no scope an index reads as itself, so a normal load is unchanged.
//
// In alamo_core so that the tactical systems, which see object types only as their host's indices, read them through
// the same map; alamo/objects/type_remap.hpp names it in alamo::objects.
//
// Readers are converted one chunk at a time; until all of them are, SimHost refuses a moved list
// (SessionDescriptor::type_list_change) and nothing opens a scope outside tests.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "alamo/core/bytes.hpp"

namespace alamo {

// "No type" in a saved index field (objects::kNone, galactic kNoIndex, -1 in an i32 field): read as itself.
inline constexpr uint32_t kTypeIndexNone = 0xFFFFFFFFu;
// A saved type the current data lacks: an index past every type list, so a reader's range check refuses it.
inline constexpr uint32_t kRemapGone = 0xFFFFFFFEu;

// The saved -> current map of two type-name lists (type-index order): current index, or kRemapGone.
std::vector<uint32_t> build_type_remap(std::span<const std::string> saved, std::span<const std::string> current);

class TypeRemapScope {
public:
    // `map` (saved index -> current index) must outlive the scope. Scopes nest; the innermost one maps.
    explicit TypeRemapScope(std::span<const uint32_t> map) noexcept;
    ~TypeRemapScope();
    TypeRemapScope(const TypeRemapScope&) = delete;
    TypeRemapScope& operator=(const TypeRemapScope&) = delete;

private:
    const std::span<const uint32_t>* prev_;
    std::span<const uint32_t> map_;
};

// The active scope's map (null: none on this thread).
const std::span<const uint32_t>* active_type_remap() noexcept;
// A saved type index as the current data numbers it: kTypeIndexNone stays itself; with a scope, the map (an index past
// the saved list -> kRemapGone); without one, unchanged.
uint32_t remap_type_index(uint32_t saved) noexcept;
// Reads a saved type index through the active map. A type the current data lacks fails the reader (it reads as
// kRemapGone), so a save that names one is refused wherever the field sits.
inline uint32_t read_type_index(ByteReader& r) noexcept {
    const uint32_t t = remap_type_index(r.u32());
    if (t == kRemapGone) r.fail();
    return t;
}
// The same for a type saved as an i32 (-1 = none).
inline int32_t read_type_index_i32(ByteReader& r) noexcept { return static_cast<int32_t>(read_type_index(r)); }

}  // namespace alamo
