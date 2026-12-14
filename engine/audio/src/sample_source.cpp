#include "alamo/audio/sample_source.hpp"
#include "alamo/core/host_fs.hpp"

#include <filesystem>

#include "alamo/core/hash.hpp"
#include "alamo/meg/meg.h"
#include "alamo/vfs/vfs.hpp"

namespace alamo::audio {
namespace {
// Event XML may already include the SFX root. Preserve subdirectories in both lookup paths.
std::string_view sfx_name(std::string_view name) {
    constexpr std::string_view root = "DATA\\AUDIO\\SFX\\";
    if (name.size() >= root.size() && normalize_name(name.substr(0, root.size())) == root) name.remove_prefix(root.size());
    return name;
}
}  // namespace

GameSampleSource::GameSampleSource(const FileProvider& files, GameSampleConfig cfg)
    : files_(&files), cfg_(std::move(cfg)) {
    for (const std::string& p : cfg_.sfx_megs) {
        std::string err;
        auto a = meg::Archive::open(p, meg::Source::Mode::Auto, &err);
        if (!a) {
            warnings_.push_back("sfx archive " + p + ": " + err);
            continue;
        }
        archives_.push_back(std::move(a));
    }
}

GameSampleSource::~GameSampleSource() = default;

std::string GameSampleSource::path_for(const SampleRef& ref) const {
    switch (ref.bus) {
        case Bus::Music: return "Data\\Audio\\Music\\" + ref.file;
        case Bus::Speech: return "Data\\Audio\\Speech\\" + cfg_.language + "\\" + ref.file;
        case Bus::Sfx2D:
        case Bus::Sfx3D: break;
    }
    return std::string("Data\\Audio\\SFX\\").append(sfx_name(ref.file));
}

// SFX (legacy docs/re/AUDIO.md §5): the archives store bare leaf names and the original resolves them through the normal file
// layer, where loose files override archives: the loose Data\Audio\SFX\<name> first (mod, then FoC, through the VFS),
// then the SFX archives by leaf name. Music and speech: streamed through the normal file layer only (legacy docs/re/AUDIO.md §5), so a
// speech event naming a file that only exists in an SFX archive does not play, as in the original.
const meg::Entry* GameSampleSource::find_in_archives(std::string_view name, const meg::Archive** owner) const {
    name = sfx_name(name);
    for (const auto& a : archives_) {
        if (const meg::Entry* e = a->find(name)) {
            *owner = a.get();
            return e;
        }
    }
    return nullptr;
}

bool GameSampleSource::read(const SampleRef& ref, std::vector<uint8_t>& out) const {
    out.clear();
    if (files_->read(path_for(ref), out)) return true;
    out.clear();
    if (ref.bus == Bus::Sfx2D || ref.bus == Bus::Sfx3D) {
        const meg::Archive* a = nullptr;
        if (const meg::Entry* e = find_in_archives(ref.file, &a)) return a->read(*e, out);
    }
    return false;
}

bool GameSampleSource::exists(const SampleRef& ref) const {
    std::string key(1, static_cast<char>('0' + static_cast<int>(ref.bus)));
    key.reserve(ref.file.size() + 1);
    for (const char c : ref.file) key.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
    {
        std::lock_guard lk(exists_mutex_);
        if (const auto it = exists_cache_.find(key); it != exists_cache_.end()) return it->second;
    }
    bool found = files_->exists(path_for(ref));
    if (!found) {
        const meg::Archive* a = nullptr;
        found = (ref.bus == Bus::Sfx2D || ref.bus == Bus::Sfx3D) && find_in_archives(ref.file, &a);
    }
    std::lock_guard lk(exists_mutex_);
    exists_cache_.emplace(std::move(key), found);
    return found;
}

std::string GameSampleSource::origin(const SampleRef& ref) const {
    const std::string loose = files_->origin(path_for(ref));
    if (!loose.empty()) return loose;
    const meg::Archive* a = nullptr;
    if (ref.bus == Bus::Sfx2D || ref.bus == Bus::Sfx3D)
        if (const meg::Entry* e = find_in_archives(ref.file, &a)) return a->path() + "#" + e->name;
    return {};
}

std::vector<std::string> GameSampleSource::default_sfx_megs(const vfs::Vfs& vfs, std::string_view language) {
    const std::string names[3] = {"sfx2d_" + std::string(language) + ".meg", "sfx2d_non_localized.meg",
                                  "sfx3d_non_localized.meg"};
    std::vector<std::string> out;
    auto add = [&out](const std::filesystem::path& p) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(p, ec)) return;
        const std::string s = path_to_utf8(p);
        for (const std::string& o : out)
            if (iequals(o, s)) return;
        out.push_back(s);
    };
    // a mod's own copy of an SFX archive layers over FoC's instead of replacing it (the original mounts the
    // archive both at the install prefix and through the normal mod-first file open, 0x227b90): every loose copy, mod
    // search order first, then FoC's. A MEG inside a MEG is not a host file. ums0: the copies come from the VFS's own
    // resolution order (Vfs::resolve_all), not from paths built from the mod folders.
    using R = vfs::Vfs::Resolution;
    for (const std::string& n : names) {
        const std::vector<R> copies = vfs.resolve_all("Data\\Audio\\SFX\\" + n);
        for (const R& c : copies)
            if (c.layer == R::Mod || c.layer == R::Base) add(path_from_utf8(c.location));
        // A FALLBACKPATH copy when no mod, FoC folder or MEG has one.
        if (!copies.empty() && copies.front().layer == R::Fallback) add(path_from_utf8(copies.front().location));
    }
    if (!vfs.eaw_root().empty()) {
        for (const std::string& n : names) {
            std::filesystem::path p = path_from_utf8(vfs.eaw_root()) / "Data" / "Audio" / "SFX" / n;
            std::error_code ec;
            if (std::filesystem::exists(p, ec)) {
                const std::string s = path_to_utf8(p);
                bool dup = false;
                for (const std::string& o : out) dup = dup || iequals(o, s);
                if (!dup) out.push_back(s);
            }
        }
    }
    return out;
}

}  // namespace alamo::audio
