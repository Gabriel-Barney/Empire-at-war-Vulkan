// The three runtime libraries in dependency order (avutil, avcodec, avformat).
#pragma once
#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace alamo::video::detail {

struct LibName {
    const char* key;
    std::string file;
};
using LibNames = std::array<LibName, 3>;

struct UnloadLibrary {
    void operator()(void* handle) const noexcept;
};
using Libraries = std::array<std::unique_ptr<void, UnloadLibrary>, std::tuple_size_v<LibNames>>;

LibNames lib_names();
std::filesystem::path exe_dir();
std::optional<Libraries> open_libraries(const std::filesystem::path& dir, const LibNames& names, std::string& err);

}  // namespace alamo::video::detail
