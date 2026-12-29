#include "alamo/core/crc_dump.hpp"

#include <charconv>
#include <utility>

namespace alamo {

std::string crc_detail::value_text(float v) {
    const uint32_t bits = std::bit_cast<uint32_t>(v);
    if ((bits & 0x7F800000u) == 0x7F800000u) return "nonfinite(bits=" + std::to_string(bits) + ")";
    char buf[64];
    return {buf, std::to_chars(buf, buf + sizeof buf, v).ptr};
}

void CrcDump::item(std::string_view kind, int64_t id) {
    current_ = std::string(kind) + " " + std::to_string(id);
    occurrences_.clear();
}

void CrcDump::field(const char* name, std::string value) {
    auto [row, inserted] = rows.try_emplace(current_);
    if (inserted) order.push_back(current_);
    auto& fields = row->second;
    std::string key = name;
    if (fields.contains(key)) {
        auto& index = occurrences_[name];
        do {
            key = std::string(name) + "[" + std::to_string(++index) + "]";
        } while (fields.contains(key));
    }
    fields.emplace(std::move(key), std::move(value));
}

std::string CrcDump::text() const {
    std::string result;
    for (const auto& item : order) {
        result += item;
        for (const auto& [name, value] : rows.at(item)) result += " " + name + "=" + value;
        result += '\n';
    }
    return result;
}

CrcDump CrcRegistry::dump_system(std::string_view name) const {
    CrcDump result;
    for (const System& system : systems_) {
        if (name != system.name) continue;
        StateHasher h;
        h.set_dump(&result);
        system.fn(h);
        result.digest = h.digest();
        break;
    }
    return result;
}

std::string compare_dumps(const CrcDump& a, const CrcDump& b) {
    if (a.rows.empty() && b.rows.empty()) return "no dump yet for this system\n";
    std::string result;
    for (const auto& [item, left] : a.rows) {
        auto it = b.rows.find(item);
        if (it == b.rows.end()) {
            result += item + " missing on right\n";
            continue;
        }
        const auto& right = it->second;
        for (const auto& [name, value] : left) {
            auto other = right.find(name);
            if (other == right.end()) result += item + " " + name + " missing on right\n";
            else if (value != other->second) result += item + " " + name + ": " + value + " -> " + other->second + "\n";
        }
        for (const auto& [name, value] : right)
            if (!left.contains(name)) result += item + " " + name + " missing on left\n";
    }
    for (const auto& [item, fields] : b.rows)
        if (!a.rows.contains(item)) result += item + " missing on left\n";
    if (!result.empty()) return result;
    // Same items. Show the first reorder without a cascade of edits on an insertion or deletion.
    for (size_t i = 0; i < std::min(a.order.size(), b.order.size()); ++i)
        if (a.order[i] != b.order[i])
            return "item order at " + std::to_string(i) + ": " + a.order[i] + " -> " + b.order[i] + "\n";
    return "gap in dump: CRCs differ but fields match\n";
}

}  // namespace alamo
