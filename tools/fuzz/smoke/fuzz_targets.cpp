#include "fuzz_targets.hpp"

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string_view>

#include "alamo/core/bytes.hpp"
#include "alamo/core/compress.hpp"
#include "alamo/core/save_file.hpp"
#include "alamo/core/sim_crc.hpp"
#include "seed_bytes.hpp"

#if defined(ALAMO_FUZZ_HAVE_TERRAIN)
#include "alamo/terrain/ted.hpp"
#include "synthetic_map.hpp"
#endif
#if defined(ALAMO_FUZZ_HAVE_DATA)
#include "alamo/data/xml.hpp"
#endif
#if defined(ALAMO_FUZZ_HAVE_UI)
#include "alamo/ui/gui_resource.hpp"
#include "alamo/ui/hud_components.hpp"
#endif
#if defined(ALAMO_FUZZ_HAVE_ANIM)
#include "alamo/anim/clip.hpp"
#endif
#if defined(ALAMO_FUZZ_HAVE_PARTICLES)
#include "alamo/render/particles/particle_data.hpp"
#endif
#if defined(ALAMO_FUZZ_HAVE_LUA)
#include <lauxlib.h>
#include <lua.h>
#endif
#if defined(ALAMO_FUZZ_HAVE_AUDIO)
#include "alamo/audio/decode.hpp"
#endif
#if defined(ALAMO_FUZZ_HAVE_VIDEO)
#include "alamo/video/bink_header.hpp"
#endif

namespace alamo::fuzz {

namespace {

#if defined(ALAMO_FUZZ_HAVE_TERRAIN)
bool run_ted(std::span<const uint8_t> b) {
    terrain::MapData m;
    std::string err;
    return terrain::parse_ted(b, m, &err);
}
std::vector<Bytes> seeds_ted() { return {terrain::write_ted(terrain::testing::make_map(1, 9))}; }
#endif

#if defined(ALAMO_FUZZ_HAVE_UI)
bool run_dat(std::span<const uint8_t> b) {
    ui::TextDatabase d;
    std::string err;
    if (!d.parse(b, &err)) return false;
    (void)d.text("TEXT_BUTTON_BEGIN");
    return true;
}
std::vector<Bytes> seeds_dat() {
    Bytes b;
    put32(b, 2);
    const char* keys[2] = {"TEXT_A", "TEXT_BB"};
    put32(b, 0x1234u);
    put32(b, 2);
    put32(b, 6);
    put32(b, 0x5678u);
    put32(b, 3);
    put32(b, 7);
    for (char16_t c : std::u16string_view(u"hiabc")) put16(b, static_cast<uint16_t>(c));
    for (const char* k : keys) b.insert(b.end(), k, k + std::strlen(k));
    return {b};
}
bool run_mtd(std::span<const uint8_t> b) {
    ui::TextureAtlas a;
    std::string err;
    if (!a.parse(b, &err)) return false;
    (void)a.find("i_button_ok");
    return true;
}
std::vector<Bytes> seeds_mtd() {
    Bytes b;
    put32(b, 1);
    Bytes rec(81, 0);
    std::memcpy(rec.data(), "i_button_ok", 11);
    rec[72] = 16;
    rec[76] = 16;
    b.insert(b.end(), rec.begin(), rec.end());
    return {b};
}
bool run_rc(std::span<const uint8_t> b) {
    ui::DialogScript s;
    std::string err;
    return s.parse(std::string_view(reinterpret_cast<const char*>(b.data()), b.size()), &err);
}
std::vector<Bytes> seeds_rc() {
    const std::string_view rc =
        "IDD_TEST DIALOGEX 0, 0, 200, 100\r\nSTYLE DS_SETFONT | WS_POPUP\r\nFONT 8, \"MS Sans Serif\"\r\nBEGIN\r\n"
        "    PUSHBUTTON \"OK\",IDC_OK,10,10,50,14\r\n    LTEXT \"Text\",IDC_STATIC,10,30,100,8\r\n"
        "    CONTROL \"\",IDC_LIST,\"ListBox\",LBS_NOTIFY,10,50,100,40\r\nEND\r\n";
    return {Bytes(rc.begin(), rc.end())};
}
#endif

#if defined(ALAMO_FUZZ_HAVE_ANIM)
bool run_clip(std::span<const uint8_t> b) {
    anim::Clip c;
    std::string err;
    return anim::parse_clip(b, "FUZZ_IDLE_00.ALA", c, &err);
}
// Block-layout ALA: 2 frames, 1 bone with a rotation track (index 0) in a rotation block of 4.
std::vector<Bytes> seeds_clip() {
    const Bytes info = chunk(0x1001, cat({mini(1, u32b(2)), mini(2, u32b(0x41F00000u)), mini(3, u32b(1)),
                                          mini(0x0B, u32b(4)), mini(0x0C, u32b(0)), mini(0x0D, u32b(0))}),
                             false);
    Bytes name = {'R', 'o', 'o', 't', 0};
    Bytes zero12(12, 0), one12;
    for (int i = 0; i < 3; ++i) put32(one12, 0x3F800000u);
    const Bytes bone = chunk(0x1002, chunk(0x1003, cat({mini(4, name), mini(5, u32b(0)), mini(6, zero12), mini(7, zero12),
                                                        mini(8, one12), mini(9, one12), mini(0x0E, {0xFF, 0xFF}),
                                                        mini(0x0F, {0xFF, 0xFF}), mini(0x10, {0, 0}),
                                                        mini(0x11, {0, 0, 0, 0, 0, 0, 0xFF, 0x7F})}),
                                                   false),
                             true);
    Bytes rot;
    for (int f = 0; f < 2; ++f) {
        put16(rot, 0);
        put16(rot, 0);
        put16(rot, 0);
        put16(rot, 0x7FFF);
    }
    return {chunk(0x1000, cat({info, bone, chunk(0x1009, rot, false)}), true)};
}
#endif

#if defined(ALAMO_FUZZ_HAVE_PARTICLES)
bool run_particle(std::span<const uint8_t> b) {
    render::particles::SystemDef d;
    std::string err;
    return render::particles::is_particle_file(b) && render::particles::load_system(b, "P_FUZZ.ALO", d, &err);
}
std::vector<Bytes> seeds_particle() {
    const Bytes props = chunk(0x02, cat({mini(0x04, u32b(1)), mini(0x05, u32b(1)), mini(0x09, u32b(0x3F800000u))}), false);
    const Bytes emitter = chunk(0x700, cat({chunk(0x16, {'e', 0}, false), props}), true);
    return {chunk(0x900, cat({chunk(0x0, {'P', '_', 'F', 0}, false), chunk(0x800, emitter, true)}), true)};
}
#endif

#if defined(ALAMO_FUZZ_HAVE_LUA)
// Lua 5.0 chunk loading (luaL_loadbuffer: lundump for "\033Lua" bytecode, the parser for source), as LuaVm::compile.
bool run_lc(std::span<const uint8_t> b) {
    lua_State* L = lua_open();
    if (!L) return false;
    const bool ok = luaL_loadbuffer(L, reinterpret_cast<const char*>(b.data()), b.size(), "@fuzz.lc") == 0;
    lua_close(L);
    return ok;
}
int dump_writer(lua_State*, const void* p, size_t n, void* ud) {
    auto* out = static_cast<Bytes*>(ud);
    out->insert(out->end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n);
    return 1;
}
std::vector<Bytes> seeds_lc() {
    std::vector<Bytes> out;
    const char* src[] = {"local a = 1 return a + 2", "function F(x) if x then return {x, 'y'} end return nil end",
                         "for i = 1, 3 do local t = {} t[i] = i * 2.5 end"};
    for (const char* s : src) {
        lua_State* L = lua_open();
        if (!L) continue;
        Bytes b;
        if (luaL_loadbuffer(L, s, std::strlen(s), "=seed") == 0) lua_dump(L, dump_writer, &b);
        lua_close(L);
        if (!b.empty()) out.push_back(std::move(b));
    }
    // Header test numbers that lundump's (long) compare cannot take (UBSan, nightly gate 2026-11-20): NaN and
    // 1e300 over TEST_NUMBER, which starts at byte 14 ("\033Lua", version, endianness, 8 size bytes). Both are refused.
    constexpr size_t kTestNumberAt = 14;
    if (!out.empty() && out[0].size() >= kTestNumberAt + sizeof(double)) {
        for (const double bad : {std::numeric_limits<double>::quiet_NaN(), 1e300}) {
            Bytes b = out[0];
            std::memcpy(b.data() + kTestNumberAt, &bad, sizeof bad);
            out.push_back(std::move(b));
        }
    }
    return out;
}
#endif

#if defined(ALAMO_FUZZ_HAVE_AUDIO)
bool run_wav(std::span<const uint8_t> b) {
    std::string err;
    if (!audio::probe_audio(b, &err)) return false;
    if (b.size() > (1u << 20)) return true;  // decoding cost grows with the claimed length; headers are the target
    audio::PcmBuffer pcm;
    return audio::decode_audio(b, pcm, &err);
}
Bytes wav(uint16_t fmt, uint16_t channels, uint32_t rate, uint16_t bits, uint16_t block, const Bytes& extra,
          const Bytes& data) {
    Bytes f;
    put16(f, fmt);
    put16(f, channels);
    put32(f, rate);
    put32(f, rate * block);
    put16(f, block);
    put16(f, bits);
    f.insert(f.end(), extra.begin(), extra.end());
    Bytes b = {'R', 'I', 'F', 'F'};
    put32(b, static_cast<uint32_t>(4 + 8 + f.size() + 8 + data.size()));
    b.insert(b.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put32(b, static_cast<uint32_t>(f.size()));
    b.insert(b.end(), f.begin(), f.end());
    b.insert(b.end(), {'d', 'a', 't', 'a'});
    put32(b, static_cast<uint32_t>(data.size()));
    b.insert(b.end(), data.begin(), data.end());
    return b;
}
// Four MPEG-1 Layer III frames (32 kbit/s, 44.1 kHz, mono: 104 bytes each). The side information gives both granules
// coded values, and the made-up main data runs through the Huffman, stereo and synthesis stages.
Bytes mp3() {
    Bytes out;
    uint32_t noise = 0x2545F491u;
    for (int frame = 0; frame < 4; ++frame) {
        Bytes f = {0xFF, 0xFB, 0x10, 0xC0};
        uint64_t acc = 0;
        int have = 0;
        const auto bits = [&](uint32_t v, int n) {  // most significant bit first
            acc = (acc << n) | v;
            for (have += n; have >= 8; have -= 8) f.push_back(static_cast<uint8_t>(acc >> (have - 8)));
        };
        bits(0, 9 + 5 + 4);  // main_data_begin, private bits, scfsi
        for (const uint32_t window : {0u, 1u}) {
            bits(300, 12);  // part2_3_length
            bits(24, 9);    // big_values
            bits(170, 8);   // global_gain
            bits(5, 4);     // scalefac_compress
            bits(window, 1);
            if (window) {  // block type 2 (short), not mixed, two tables, three subblock gains
                bits(2, 2);
                bits(0, 1);
                bits(7, 5);
                bits(24, 5);
                bits(0x4A, 9);
            } else {  // three tables, two region counts
                bits(1, 5);
                bits(13, 5);
                bits(24, 5);
                bits(5, 4);
                bits(3, 3);
            }
            bits(1, 3);  // preflag, scalefac_scale, count1table
        }
        while (f.size() < 104) {
            noise ^= noise << 13;
            noise ^= noise >> 17;
            noise ^= noise << 5;
            f.push_back(static_cast<uint8_t>(noise));
        }
        out.insert(out.end(), f.begin(), f.end());
    }
    return out;
}
std::vector<Bytes> seeds_wav() {
    Bytes pcm;
    for (int i = 0; i < 64; ++i) put16(pcm, static_cast<uint16_t>(i * 512));
    Bytes adpcm_extra;
    put16(adpcm_extra, 2);
    put16(adpcm_extra, 505);  // samples per block of 256 bytes, mono
    return {wav(1, 1, 22050, 16, 2, {}, pcm), wav(0x11, 1, 22050, 4, 256, adpcm_extra, Bytes(256, 0x11)), mp3()};
}
#endif

#if defined(ALAMO_FUZZ_HAVE_VIDEO)
bool run_bink(std::span<const uint8_t> b) {
    const auto h = video::probe_bink_header(b);
    if (h) (void)video::bink_unsupported_reason(*h);
    return h.has_value();
}
std::vector<Bytes> seeds_bink() {
    Bytes b = {'B', 'I', 'K', 'i'};
    for (uint32_t v : {1000u, 25u, 4096u, 25u, 640u, 480u, 15u, 1u, 0u, 1u}) put32(b, v);
    b.resize(256, 0);
    Bytes k = b;
    k[0] = 'K';
    k[1] = 'B';
    k[2] = '2';
    k[3] = 'j';
    return {b, k};
}
#endif

#if defined(ALAMO_FUZZ_HAVE_DATA)
// Parses and visits every node, as the loaders do.
bool run_xml(std::span<const uint8_t> b) {
    const data::XmlDocument d = data::XmlDocument::parse(b, "fuzz.xml");
    std::vector<data::XmlNode> open;
    if (d.root()) open.push_back(d.root());
    size_t visited = 0;
    while (!open.empty()) {
        const data::XmlNode n = open.back();
        open.pop_back();
        if (++visited > d.node_count()) throw std::logic_error("XML tree has a cycle");
        (void)n.text_trimmed();
        (void)n.line();
        (void)n.attribute("Name");
        (void)n.child_text(n.name());
        for (const data::XmlNode c : n.children()) open.push_back(c);
    }
    return d.ok();
}
std::vector<Bytes> seeds_xml() {
    const std::string_view broken =
        "\xEF\xBB\xBF<?xml version=\"1.0\"?><!DOCTYPE x><R a='1' b=\"&amp;&#x41;\" c=d/><R2><![CDATA[q]]>"
        "<!-- c --><A>x &lt; y</A><B><C/></X></B> < <D e=\"unterminated";
    const std::string_view units =
        "<?xml version=\"1.0\" ?>\r\n<Units>\r\n  <SpaceUnit Name=\"X_Wing\">\r\n    <Text_ID>TEXT_X</Text_ID>\r\n"
        "    <Tactical_Health>1200</Tactical_Health> <!-- hull -->\r\n    <Color> 255, 0, 0, 255 </Color>\r\n"
        "    a &#65; b<Empty/>c<![CDATA[<raw>]]>d\r\n  </SpaceUnit>\r\n</Units>\r\n";
    return {Bytes(broken.begin(), broken.end()), Bytes(units.begin(), units.end())};
}
#endif

// ---------------------------------------------------------------- save

Bytes with_digest(Bytes b) {
    StateHasher h;
    h.bytes(b.data(), b.size());
    const uint64_t digest = h.digest();
    put32(b, static_cast<uint32_t>(digest));
    put32(b, static_cast<uint32_t>(digest >> 32));
    return b;
}
// A save around `body` with sizes that match it.
Bytes wrap_body(std::span<const uint8_t> body, bool packed, uint32_t body_size) {
    ByteWriter w;
    w.u32(kSaveMagic).u32(kSaveFormatVersion).u64(1).str("fuzz").u8(packed ? 1 : 0).u32(body_size);
    w.u32(static_cast<uint32_t>(body.size())).raw(body);
    return with_digest(w.bytes());
}
// The digest would refuse every damaged save, so each input is given a valid one. It is read as a whole file without its
// digest, then as a chunk list and as a packed body, whose size fields few mutations would keep right.
bool run_save(std::span<const uint8_t> b) {
    std::string err;
    SaveFile f;
    const bool file = SaveFile::decode(with_digest(Bytes(b.begin(), b.end())), f, &err);
    const bool chunks = SaveFile::decode(wrap_body(b, false, static_cast<uint32_t>(b.size())), f, &err);
    const uint64_t unpacked = std::min<uint64_t>(lz_max_unpacked_size(b.size()), 4096);
    const bool packed = SaveFile::decode(wrap_body(b, true, static_cast<uint32_t>(unpacked)), f, &err);
    return file || chunks || packed;
}
std::vector<Bytes> seeds_save() {
    SaveFile f;
    f.tick = 64;
    f.description = "fuzz";
    Bytes state;
    for (uint32_t i = 0; i < 400; ++i) state.push_back(static_cast<uint8_t>(i % 7 ? i / 16 : i * 29));
    f.add("galactic.state", 3, state);
    f.add("story", 1, Bytes{});
    Bytes file = f.encode();
    file.resize(file.size() - 8);  // run_save adds the digest

    ByteWriter body;
    body.u32(2);
    for (const std::string_view name : {"a", "tactical.objects"}) body.str(name).u32(1).u32(5).raw(Bytes(5, 0x5A));
    // One chunk that makes the body the 4096 bytes run_save claims for a packed one.
    ByteWriter exact;
    exact.u32(1).str("ai").u32(1);
    exact.u32(static_cast<uint32_t>(4096 - exact.size() - 4));
    for (uint32_t i = 0; exact.size() < 4096; ++i) exact.u8(static_cast<uint8_t>((i * i) >> 9));
    return {file, body.bytes(), lz_compress(exact.bytes())};
}

std::vector<Target> make_targets() {
    std::vector<Target> t;
#if defined(ALAMO_FUZZ_HAVE_TERRAIN)
    t.push_back({"ted", "Data\\Art\\Maps\\*.TED", run_ted, seeds_ted});
#endif
#if defined(ALAMO_FUZZ_HAVE_UI)
    t.push_back({"dat", "Data\\Text\\*.DAT", run_dat, seeds_dat});
    t.push_back({"mtd", "Data\\Art\\Textures\\*.MTD", run_mtd, seeds_mtd});
    t.push_back({"rc", "Data\\Resources\\GUIDialog\\*.RC", run_rc, seeds_rc});
#endif
#if defined(ALAMO_FUZZ_HAVE_ANIM)
    t.push_back({"clip", "Data\\Art\\Models\\*.ALA", run_clip, seeds_clip});
#endif
#if defined(ALAMO_FUZZ_HAVE_PARTICLES)
    t.push_back({"particle", "Data\\Art\\Models\\P_*.ALO", run_particle, seeds_particle});
#endif
#if defined(ALAMO_FUZZ_HAVE_LUA)
    t.push_back({"lc", "Data\\Scripts\\**\\*.LC;Data\\Scripts\\Library\\*.LUA", run_lc, seeds_lc});
#endif
#if defined(ALAMO_FUZZ_HAVE_AUDIO)
    t.push_back({"wav", "Data\\Audio\\SFX\\*.WAV;Data\\Audio\\Units\\*.WAV", run_wav, seeds_wav});
#endif
#if defined(ALAMO_FUZZ_HAVE_VIDEO)
    t.push_back({"bink", "Data\\Art\\Movies\\Binked\\*.BIK", run_bink, seeds_bink});
#endif
    add_asset_targets(t);
#if defined(ALAMO_FUZZ_HAVE_DATA)
    t.push_back({"xml", "Data\\XML\\*.XML;Data\\XML\\AI\\**\\*.XML", run_xml, seeds_xml});
#endif
    t.push_back({"save", "", run_save, seeds_save});
    return t;
}

}  // namespace

const std::vector<Target>& targets() {
    static const std::vector<Target> t = make_targets();
    return t;
}

const Target* find_target(const std::string& name) {
    for (const auto& t : targets())
        if (name == t.name) return &t;
    return nullptr;
}

}  // namespace alamo::fuzz
