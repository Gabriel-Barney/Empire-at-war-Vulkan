// The model, archive and image targets (#2075): alo, meg, texture.
#include <algorithm>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <utility>

#include "seed_bytes.hpp"

#if defined(ALAMO_FUZZ_HAVE_ASSETS) && defined(ALAMO_FUZZ_HAVE_ANIM)
#include "alamo/anim/clip.hpp"
#include "alamo/assets/model.hpp"
#include "alamo/formats/alo.hpp"
#endif
#if defined(ALAMO_FUZZ_HAVE_ASSETS)
#include "alamo/assets/texture.hpp"
#endif
#if defined(ALAMO_FUZZ_HAVE_MEG)
#include "alamo/meg/meg.h"
#endif

namespace alamo::fuzz {

namespace {

#if defined(ALAMO_FUZZ_HAVE_ASSETS) && defined(ALAMO_FUZZ_HAVE_ANIM)
// ---------------------------------------------------------------- alo

// The game's readers (salvaging render model, sim model, skeleton) report failure; the strict one the tools use throws
// FormatError and nothing else.
bool run_alo(std::span<const uint8_t> b) {
    std::string err;
    assets::ModelAsset model;
    const bool ok = assets::build_model(b, "FUZZ.ALO", model, &err);
    assets::SimModel sim;
    (void)assets::build_sim_model(b, "FUZZ.ALO", sim, &err);
    anim::Skeleton skeleton;
    (void)anim::skeleton_from_alo(b, skeleton, &err);
    try {
        (void)alo::parse(b);
    } catch (const FormatError&) {
    }
    return ok;
}

Bytes alo_bone(std::string_view name, uint32_t parent, bool billboard) {
    Bytes info = cat({u32b(parent), u32b(1)});
    if (billboard) put32(info, 2);
    put_floats(info, {1, 0, 0, 5, 0, 1, 0, 0, 0, 0, 1, 0});
    return chunk(0x202, cat({chunk(0x203, zstr(name), false), chunk(billboard ? 0x206 : 0x205, info, false)}), true);
}

// A two-triangle submesh: 144-byte vertices, or the 128-byte ones of EaW's 0x10005 chunk.
Bytes alo_submesh(std::string_view format, bool legacy, bool skinned, bool collision) {
    Bytes info = cat({u32b(4), u32b(2)});
    info.resize(128, 0);
    Bytes verts;
    for (uint32_t v = 0; v < 4; ++v) {
        const float x = static_cast<float>(v & 1u), y = static_cast<float>(v >> 1);
        put_floats(verts, {x, y, 0, 0, 0, 1, x, y, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 0.5f, 0.25f, 0.75f});
        if (!legacy) put_floats(verts, {1, 1, 1, 1});
        for (const uint32_t bone : {v & 1u, 1u, 0u, 0u}) put32(verts, bone);
        put_floats(verts, {0.75f, 0.25f, 0, 0});
    }
    Bytes indices;
    for (const int i : {0, 1, 2, 2, 1, 3}) put16(indices, static_cast<uint16_t>(i));
    Bytes body = cat({chunk(0x10001, info, false), chunk(0x10002, zstr(format), false),
                      chunk(legacy ? 0x10005 : 0x10007, verts, false), chunk(0x10004, indices, false)});
    if (skinned) body = cat({body, chunk(0x10006, cat({u32b(0), u32b(1)}), false)});
    if (collision) {  // a root with two one-triangle leaves
        Bytes lo, hi;
        put_floats(lo, {0, 0, 0});
        put_floats(hi, {1, 1, 0});
        Bytes nodes;
        for (const auto& [count, index] : {std::pair{0, 1}, std::pair{1, 0}, std::pair{1, 1}}) {
            nodes.insert(nodes.end(), {0, 0, 0, 255, 255, 255});
            put16(nodes, static_cast<uint16_t>(count));
            put16(nodes, static_cast<uint16_t>(index));
        }
        body = cat({body, chunk(0x1200, cat({chunk(0x1201, cat({mini(0, lo), mini(1, hi), mini(2, u32b(3)), mini(3, u32b(2))}), false),
                                             chunk(0x1202, nodes, false), chunk(0x1203, {0, 0, 1, 0}, false)}), true)});
    }
    return chunk(0x10000, body, true);
}

Bytes alo_mesh(std::string_view name, const Bytes& submesh) {
    Bytes info = u32b(1);
    put_floats(info, {0, 0, 0, 1, 1, 0});
    for (const uint32_t v : {0u, 0u, 1u}) put32(info, v);  // unknown, hidden, collision
    info.resize(128, 0);
    Bytes f1, f3, f4;
    put_floats(f1, {32});
    put_floats(f3, {1, 0.5f, 0.25f});
    put_floats(f4, {1, 0.5f, 0.25f, 1});
    const auto param = [](uint32_t id, std::string_view key, const Bytes& value) {
        return chunk(id, cat({mini(1, zstr(key)), mini(2, value)}), false);
    };
    const Bytes material =
        chunk(0x10100, cat({chunk(0x10101, zstr("MeshBumpColorize.fx"), false), param(0x10102, "Mode", u32b(1)),
                            param(0x10103, "Shininess", f1), param(0x10104, "Specular", f3),
                            param(0x10105, "BaseTexture", zstr("W_A.TGA")), param(0x10106, "Diffuse", f4)}), true);
    return chunk(0x400, cat({chunk(0x401, zstr(name), false), chunk(0x402, info, false), material, submesh}), true);
}

std::vector<Bytes> seeds_alo() {
    Bytes count = u32b(2);
    count.resize(128, 0);
    const Bytes skeleton =
        chunk(0x200, cat({chunk(0x201, count, false), alo_bone("Root", 0xFFFFFFFFu, false), alo_bone("B_01", 0, true)}), true);
    Bytes light_info = u32b(2);
    put_floats(light_info, {1, 1, 1, 0.5f, 100, 50, 0.5f, 1});
    const Bytes light = chunk(0x1300, cat({chunk(0x1301, zstr("Spot"), false), chunk(0x1302, light_info, false)}), true);
    const auto link = [](uint32_t object, uint32_t bone) {
        return chunk(0x602, cat({mini(2, u32b(object)), mini(3, u32b(bone))}), false);
    };
    const Bytes one_mesh = chunk(0x600, cat({chunk(0x601, cat({mini(1, u32b(1)), mini(4, u32b(0))}), false), link(0, 1)}), true);
    const Bytes full = chunk(0x600, cat({chunk(0x601, cat({mini(1, u32b(2)), mini(4, u32b(1)), mini(9, u32b(0))}), false), link(0, 0),
                                         link(1, 1),
                                         chunk(0x603, cat({mini(5, zstr("P_Smoke")), mini(6, u32b(1)), mini(7, u32b(0)), mini(8, u32b(1))}), false)}),
                             true);
    return {cat({skeleton, alo_mesh("Hull_LOD0", alo_submesh("alD3dVertNU2U3U3C", false, false, true)), light, full}),
            cat({skeleton, alo_mesh("Skin", alo_submesh("alD3dVertB4I4NU2U3U3", false, true, false)), one_mesh}),
            cat({skeleton, alo_mesh("Old", alo_submesh("alD3dVertRSkinNU2", true, true, true)), one_mesh})};
}

#endif

#if defined(ALAMO_FUZZ_HAVE_ASSETS)
// ---------------------------------------------------------------- texture

bool run_texture(std::span<const uint8_t> b) {
    assets::TextureAsset t;
    std::string err;
    if (!assets::decode_texture(Bytes(b.begin(), b.end()), t, &err)) return false;
    // The upload copies every level by these offsets.
    for (const assets::TextureLevel& l : t.levels)
        if (l.size > t.data.size() || l.offset > t.data.size() - l.size) throw std::logic_error("texture level outside its data");
    return true;
}

Bytes dds(uint32_t w, uint32_t h, uint32_t mips, uint32_t pf_flags, uint32_t four_cc, uint32_t bits,
          std::initializer_list<uint32_t> masks, uint32_t caps2, size_t data_bytes) {
    Bytes b = {'D', 'D', 'S', ' '};
    for (const uint32_t v : {124u, 0x1007u, h, w, 0u, caps2 & 0x200000u ? 2u : 0u, mips}) put32(b, v);
    b.resize(b.size() + 44, 0);
    for (const uint32_t v : {32u, pf_flags, four_cc, bits}) put32(b, v);
    for (const uint32_t v : masks) put32(b, v);
    b.resize(108, 0);
    for (const uint32_t v : {0x1000u, caps2, 0u, 0u, 0u}) put32(b, v);
    for (size_t i = 0; i < data_bytes; ++i) b.push_back(static_cast<uint8_t>(i * 37 + 11));
    return b;
}
constexpr uint32_t four_cc(const char (&s)[5]) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(static_cast<uint8_t>(s[i])) << (8 * i);
    return v;
}

Bytes tga(uint8_t type, uint16_t w, uint16_t h, uint8_t bits, const Bytes& map, const Bytes& pixels) {
    Bytes b = {0, static_cast<uint8_t>(map.empty() ? 0 : 1), type, 0, 0};
    put16(b, static_cast<uint16_t>(map.size() / 3));
    b.push_back(map.empty() ? 0 : 24);
    b.insert(b.end(), {0, 0, 0, 0});
    put16(b, w);
    put16(b, h);
    b.insert(b.end(), {bits, 0x20});
    return cat({b, map, pixels});
}

Bytes bmp(uint32_t w, uint32_t h, uint16_t bits, uint32_t compression, const Bytes& masks, const Bytes& pixels) {
    Bytes b = {'B', 'M'};
    const auto offset = static_cast<uint32_t>(54 + masks.size());
    for (const uint32_t v : {static_cast<uint32_t>(offset + pixels.size()), 0u, offset, 40u, w, h}) put32(b, v);
    put16(b, 1);
    put16(b, bits);
    for (const uint32_t v : {compression, static_cast<uint32_t>(pixels.size()), 2835u, 2835u, 0u, 0u}) put32(b, v);
    return cat({b, masks, pixels});
}

Bytes png(uint32_t w, uint32_t h, uint8_t depth, uint8_t colour, uint8_t interlace, const Bytes& palette, const Bytes& alpha,
          const Bytes& zlib) {
    Bytes b = {137, 80, 78, 71, 13, 10, 26, 10};
    const auto be32 = [](Bytes& o, uint32_t v) {
        for (int i = 3; i >= 0; --i) o.push_back(static_cast<uint8_t>(v >> (8 * i)));
    };
    const auto put = [&](std::string_view type, const Bytes& d) {
        be32(b, static_cast<uint32_t>(d.size()));
        b.insert(b.end(), type.begin(), type.end());
        b.insert(b.end(), d.begin(), d.end());
        be32(b, 0);  // the reader does not check the CRC
    };
    Bytes header;
    be32(header, w);
    be32(header, h);
    header.insert(header.end(), {depth, colour, 0, 0, interlace});
    put("IHDR", header);
    if (!palette.empty()) put("PLTE", palette);
    if (!alpha.empty()) put("tRNS", alpha);
    put("IDAT", zlib);
    put("IEND", {});
    return b;
}
// Deflate streams of a made-up pattern through all five row filters: a 9x9 4-bit Adam7 image with the fixed codes, and a
// 64x16 8-bit one with its own codes.
constexpr uint8_t kFixedAdam7[] = {
    0x78, 0x01, 0x63, 0x60, 0x64, 0xE4, 0x67, 0x62, 0x66, 0x16, 0x64, 0x61, 0xE5, 0x61, 0x60, 0x63, 0x14, 0x61,
    0x52, 0x62, 0xE6, 0x14, 0x10, 0x67, 0x11, 0x97, 0x53, 0x65, 0xE0, 0x16, 0x62, 0x94, 0x54, 0x60, 0x52, 0xD7,
    0x63, 0x36, 0xB5, 0x61, 0x71, 0xF6, 0x62, 0x10, 0x00, 0x8A, 0xE9, 0x30, 0x02, 0xB1, 0xB1, 0x15, 0x13, 0x10,
    0x3B, 0x7A, 0x30, 0x03, 0xB1, 0x7F, 0x18, 0x00, 0x8B, 0x55, 0x06, 0xC5};
constexpr uint8_t kDynamic64x16[] = {
    0x78, 0xDA, 0xED, 0x90, 0xA9, 0x11, 0x00, 0x00, 0x0C, 0xC2, 0xF8, 0xF6, 0x9F, 0xB9, 0x43, 0xC4, 0x56, 0x20,
    0xC3, 0x41, 0x24, 0xA7, 0x24, 0x86, 0xBC, 0x02, 0x79, 0x17, 0xF2, 0x19, 0x75, 0xF0, 0x49, 0x47, 0x3B, 0x44,
    0x37, 0x98, 0x7E, 0x08, 0x75, 0x50, 0xEA, 0x60, 0xD4, 0x81, 0xA8, 0x83, 0x03, 0x71, 0xB4, 0x06, 0x1F};

std::vector<Bytes> seeds_texture() {
    const Bytes palette = {0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255};
    const Bytes stored = {0x78, 0x01, 0x01, 0x09, 0x00, 0xF6, 0xFF, 1, 10, 20, 30, 255, 5, 5, 5, 0, 0, 0, 0, 0};  // 2x1 RGBA
    return {
        dds(8, 8, 4, 0x4, four_cc("DXT1"), 0, {}, 0, 56),
        dds(4, 4, 1, 0x4, four_cc("DXT5"), 0, {}, 0xFE00, 96),                          // cubemap
        dds(4, 4, 1, 0x4, four_cc("ATI2"), 0, {}, 0, 16),
        dds(4, 2, 1, 0x20, 0, 8, {}, 0, 1024 + 8),                                      // P8
        dds(4, 4, 1, 0x20000, 0, 8, {0xFF}, 0x200000, 32),                              // L8 volume, two slices
        dds(3, 3, 2, 0x41, 0, 16, {0x7C00, 0x3E0, 0x1F, 0x8000}, 0, 20),                // A1R5G5B5
        dds(2, 2, 1, 0x4, 111, 0, {}, 0, 8),                                            // R16F
        tga(10, 4, 2, 32, {}, {0x82, 1, 2, 3, 4, 0x04, 9, 8, 7, 6, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4}),
        tga(9, 4, 1, 8, {10, 20, 30, 40, 50, 60}, {0x81, 1, 0x01, 0, 1}),               // colour-mapped, RLE
        tga(1, 2, 2, 8, {10, 20, 30, 40, 50, 60}, {0, 1, 1, 0}),
        tga(3, 2, 2, 8, {}, {1, 2, 3, 4}),
        bmp(3, 2, 24, 0, {}, Bytes(24, 0x55)),
        bmp(2, 2, 16, 3, cat({u32b(0xF800), u32b(0x7E0), u32b(0x1F)}), Bytes(8, 0x55)),
        png(9, 9, 4, 3, 1, palette, {255, 128}, Bytes(std::begin(kFixedAdam7), std::end(kFixedAdam7))),
        png(64, 16, 8, 3, 0, palette, {}, Bytes(std::begin(kDynamic64x16), std::end(kDynamic64x16))),
        png(2, 1, 8, 6, 0, {}, {}, stored),
    };
}
#endif

#if defined(ALAMO_FUZZ_HAVE_MEG)
// ---------------------------------------------------------------- meg

bool run_meg(std::span<const uint8_t> b) {
    std::string err;
    const auto archive = meg::Archive::open(meg::Source::from_memory(Bytes(b.begin(), b.end())), &err);
    if (!archive) return false;
    (void)archive->table_issues();
    (void)archive->verify();
    size_t budget = size_t{16} << 20;  // damaged records can all claim the whole file
    Bytes out;
    for (const meg::Entry& e : archive->entries()) {
        (void)archive->find(e.name);
        const meg::Entry* hit = archive->lookup(e.name);
        for (const meg::Entry* r : {&e, hit}) {
            if (!r || r->size > budget || !archive->read(*r, out)) continue;
            budget -= r->size;
            const std::span<const uint8_t> view = archive->view(*r);
            if (!std::equal(out.begin(), out.end(), view.begin(), view.end())) throw std::logic_error("meg read and view differ");
        }
    }
    return true;
}

std::vector<Bytes> seeds_meg() {
    struct File {
        std::string_view name, data;
    };
    std::vector<File> files = {{"DATA\\XML\\A.XML", "<a/>"}, {"DATA\\SCRIPTS\\B.LUA", "-- b"}, {"DATA\\C.TXT", "ccc"}};
    std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return meg::name_crc(a.name) < meg::name_crc(b.name); });
    std::vector<Bytes> out;
    for (const int version : {1, 2, 3}) {
        Bytes names;
        for (const File& f : files) {
            put16(names, static_cast<uint16_t>(f.name.size()));
            names.insert(names.end(), f.name.begin(), f.name.end());
        }
        const auto count = static_cast<uint32_t>(files.size());
        const uint32_t header = version == 1 ? 8u : version == 2 ? 20u : 24u;
        const auto data_start = static_cast<uint32_t>(header + names.size() + files.size() * 20);
        Bytes b;
        if (version > 1)
            for (const uint32_t v : {0xFFFFFFFFu, 0x3F7D70A4u, data_start}) put32(b, v);
        put32(b, count);
        put32(b, count);
        if (version == 3) put32(b, static_cast<uint32_t>(names.size()));
        b.insert(b.end(), names.begin(), names.end());
        uint32_t offset = data_start;
        for (uint32_t i = 0; i < count; ++i) {
            const auto size = static_cast<uint32_t>(files[i].data.size());
            if (version == 3) put16(b, 0);  // flags
            for (const uint32_t v : {meg::name_crc(files[i].name), i, size, offset}) put32(b, v);
            if (version == 3) put16(b, static_cast<uint16_t>(i));
            else put32(b, i);
            offset += size;
        }
        for (const File& f : files) b.insert(b.end(), f.data.begin(), f.data.end());
        out.push_back(std::move(b));
    }
    return out;
}
#endif

}  // namespace

void add_asset_targets([[maybe_unused]] std::vector<Target>& t) {
#if defined(ALAMO_FUZZ_HAVE_ASSETS) && defined(ALAMO_FUZZ_HAVE_ANIM)
    t.push_back({"alo", "Data\\Art\\Models\\*.ALO", run_alo, seeds_alo});
#endif
#if defined(ALAMO_FUZZ_HAVE_MEG)
    // Not the game's own Data\*.MEG: those are hundreds of megabytes.
    t.push_back({"meg", "Data\\Megs\\*.MEG;Data\\XML\\*.MEG", run_meg, seeds_meg});
#endif
#if defined(ALAMO_FUZZ_HAVE_ASSETS)
    t.push_back({"texture", "Data\\Art\\Textures\\*.DDS;Data\\Art\\Textures\\*.TGA", run_texture, seeds_texture});
#endif
}

}  // namespace alamo::fuzz
