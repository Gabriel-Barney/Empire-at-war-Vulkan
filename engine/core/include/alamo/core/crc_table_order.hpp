#pragma once
#include <cstdint>
#include <span>
#include <vector>

namespace alamo {

// Original MSVC hash table traversal for name CRC keys inserted in sequence.
// Returns input indices. Only the first occurrence of a duplicate key is retained.
std::vector<uint32_t> crc_table_order(std::span<const uint32_t> keys);

}  // namespace alamo
