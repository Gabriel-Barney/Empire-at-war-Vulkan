#include "alamo/core/crc_table_order.hpp"
#include "alamo/core/hash.hpp"

#include "alamo/core/sim_crc.hpp"  // crc32_raw: the one CRC-32 table

namespace alamo {
namespace {
inline char up(char c) {
    if (c >= 'a' && c <= 'z') return static_cast<char>(c - 'a' + 'A');
    if (c == '/') return '\\';
    return c;
}
}  // namespace

uint32_t crc32(const void* data, size_t len, uint32_t seed) {
    return ~crc32_raw(data, len, ~seed);
}

std::string normalize_name(std::string_view name) {
    std::string s(name);
    for (auto& c : s) c = up(c);
    return s;
}

uint32_t name_crc(std::string_view name) {
    const std::string n = normalize_name(name);
    return crc32(n.data(), n.size());
}

bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (up(a[i]) != up(b[i])) return false;
    return true;
}

uint64_t fnv1a64(const void* data, size_t len, uint64_t seed) {
    return fnv1a64(std::span<const uint8_t>(static_cast<const uint8_t*>(data), len), seed);
}

// STORY §4.2. Bucket of a key: Park-Miller of (crc ^ 0xDEADBEEF) & 0x7FFFFFFF ([M] multiplier 16807, the
// "minimal standard"), ANDed with the bucket mask.
static uint32_t table_hash(uint32_t crc) {
    const uint64_t x = (crc ^ 0xDEADBEEFu) & 0x7FFFFFFFu;
    return static_cast<uint32_t>((x * 16807u) % 0x7FFFFFFFu);
}

// Item indices in the list order of a table built by inserting keys[i] in index order: 8 buckets,
// max load 1.0, growth to round_pow2(max(8, n, buckets x8 below 512 / x2 above)) BEFORE the insert that
// exceeds the load, rehash = stable regroup by bucket (MSVC _Forced_rehash), insert into an empty bucket
// = append, into a non-empty bucket = ascending key order inside the bucket. Equal keys: first wins.
std::vector<uint32_t> crc_table_order(std::span<const uint32_t> keys) {
    constexpr size_t kNpos = static_cast<size_t>(-1);
    struct Node {
        uint32_t key, item;
    };
    std::vector<Node> list;
    size_t buckets = 8;
    auto bucket_of = [&buckets](uint32_t key) { return static_cast<size_t>(table_hash(key)) & (buckets - 1); };
    for (uint32_t i = 0; i < keys.size(); ++i) {
        bool dup = false;
        for (const Node& n : list) dup = dup || n.key == keys[i];
        if (dup) continue;
        if (list.size() + 1 > buckets) {
            size_t nb = list.size() + 1 > 8 ? list.size() + 1 : 8;
            const size_t grown = buckets < 512 ? buckets * 8 : buckets * 2;
            if (grown > nb) nb = grown;
            size_t pow2 = 8;
            while (pow2 < nb) pow2 *= 2;
            buckets = pow2;
            std::vector<Node> regrouped;
            for (const Node& n : list) {
                const size_t b = bucket_of(n.key);
                size_t last = kNpos;
                for (size_t k = 0; k < regrouped.size(); ++k)
                    if (bucket_of(regrouped[k].key) == b) last = k;
                if (last == kNpos) regrouped.push_back(n);
                else regrouped.insert(regrouped.begin() + static_cast<std::ptrdiff_t>(last + 1), n);
            }
            list.swap(regrouped);
        }
        const size_t b = bucket_of(keys[i]);
        size_t first = kNpos, end = kNpos, pos = kNpos;
        for (size_t k = 0; k < list.size(); ++k)
            if (bucket_of(list[k].key) == b) {
                if (first == kNpos) first = k;
                end = k + 1;
                if (pos == kNpos && list[k].key > keys[i]) pos = k;
            }
        const Node node{keys[i], i};
        if (first == kNpos) list.push_back(node);
        else list.insert(list.begin() + static_cast<std::ptrdiff_t>(pos != kNpos ? pos : end), node);
    }
    std::vector<uint32_t> out;
    out.reserve(list.size());
    for (const Node& n : list) out.push_back(n.item);
    return out;
}

}  // namespace alamo
