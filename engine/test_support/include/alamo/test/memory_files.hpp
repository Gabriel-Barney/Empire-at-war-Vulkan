#pragma once
// Game files held in memory, by path.
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/core/file_provider.hpp"

namespace alamo::test {

class MemoryFiles final : public FileProvider {
public:
    void add(std::string_view path, std::string_view text) { files_[normalize_path(path)] = {text.begin(), text.end()}; }
    // A GameObjectFiles.xml that names one file holding `xml`, and an empty FactionFiles.xml.
    void add_object_types(std::string_view xml) {
        add("Data\\XML\\GameObjectFiles.xml", "<GameObjectFiles><File>Objects.xml</File></GameObjectFiles>");
        add("Data\\XML\\FactionFiles.xml", "<Faction_Files></Faction_Files>");
        add("Data\\XML\\Objects.xml", xml);
    }
    bool read(std::string_view path, std::vector<uint8_t>& out) const override {
        const auto it = files_.find(normalize_path(path));
        if (it == files_.end()) return false;
        out = it->second;
        return true;
    }
    bool exists(std::string_view path) const override { return files_.count(normalize_path(path)) != 0; }
    std::string origin(std::string_view path) const override { return exists(path) ? "mem:" + std::string(path) : ""; }

private:
    std::map<std::string, std::vector<uint8_t>> files_;
};

}  // namespace alamo::test
