// alamo_assets - DDS / TGA texture loading into upload-ready mip levels.
//
// Supported DDS: DXT1 (BC1), DXT2/DXT3 (BC2), DXT4/DXT5 (BC3), uncompressed 32-bit BGRA/BGRX/RGBA,
// 24-bit RGB, 16-bit 565/1555/4444/X1555/X4444 (expanded to BGRA8), L8, A8, A8L8 (kept as R8 / R8G8
// with a component swizzle), legacy D3DFMT FourCC codes for those, mip chains (levels missing from the
// end of the file are generated, with a warning), and cubemaps (a partial cubemap keeps the faces it
// has, the others black, with a warning).
// Mod formats (docs/MODS.md "Asset salvage and GUI fallback"), converted on load:
// DX10-header DDS files are refused: retail's d3dx9_43 cannot read them, so retail shows them as missing.
//   ATI1 / BC4U -> R8 (R,0,0,1); ATI2 / BC5U -> R8G8 (R,G,0,1) (software decode; identity
//   mapping, Vulkan fills the missing components); V8U8 -> RGBA8_SNORM (U,V,1,1); Q8W8V8U8 -> RGBA8_SNORM;
//   CxV8U8 -> RGBA8_SNORM (U,V,sqrt(1-U^2-V^2),1):
//   the signed values D3D9 gave the effects that sample them;
//   A16B16G16R16 -> RGBA8; G16R16 -> RGBA8 (R,G,1,1); L16, A2B10G10R10, A2R10G10B10 -> RGBA8;
//   R16F / G16R16F / A16B16G16R16F -> RGBA16F, R32F / G32R32F / A32B32G32R32F
//   -> RGBA32F, missing components 1.0 (the D3D9 rule);
//   P8 (FourCC 41 or the PALETTEINDEXED8 flag; 256 PALETTEENTRYs after the header, flags = alpha, all-zero
//   flags = opaque) and A8P8 -> RGBA8;
//   volume textures -> slice 0 as a 2D texture [port], with a warning.
// Supported TGA: types 2/10 (true colour 15/16/24/32-bit, RLE or not) -> BGRA8, types 3/11
// (8-bit grey) -> R8 + luminance swizzle, types 1/9 (colour-mapped, 8- or 16-bit indices into a
// 15/16/24/32-bit map, RLE or not) -> BGRA8 (an index outside the map is opaque black [port]);
// bottom-up/right-to-left origins are flipped to top-left.
// Supported BMP: BITMAPCOREHEADER and BITMAPINFOHEADER..V5, uncompressed 16/24/32-bit BI_RGB and
// 16/32-bit BI_BITFIELDS / BI_ALPHABITFIELDS, bottom-up or top-down -> BGRA8. A 32-bit BI_RGB file
// keeps its fourth byte as alpha unless that byte is 0 everywhere (then opaque). Palettized and
// RLE BMPs are rejected.
// Mips: the levels a DDS ships are kept, and the chain is completed from the last one (generate_mips()).
// 32-bit TGA is always A8R8G8B8 (alpha kept even when the descriptor declares 0 alpha bits, as
// D3DX does; shipped MT_COMMANDBAR.TGA relies on that).
// Memory budget: a texture whose decoded data (all layers and mips) would exceed kMaxDecodedTextureBytes
// is rejected before anything is allocated. The generated levels count for a single level that is not
// block-compressed; any other file is judged by the levels it ships and keeps just those, with a warning,
// when the full chain would not fit.
//
// Colour space: the original is a D3D9 renderer without sRGB reads, so everything is UNORM.
//
// Thread safety: all functions are pure; safe to call concurrently.
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace alamo {
class FileProvider;
}

namespace alamo::assets {

// Per-texture decoded-size budget (bytes, all layers and mips). The largest shipped texture is far
// below it (see test_assets' real-data scan); 256 MiB still admits e.g. a 4096^2 RGBA8 2D texture
// with mips (~85 MiB) or a 2048^2 RGBA8 cubemap with mips (~128 MiB).
inline constexpr std::uint64_t kMaxDecodedTextureBytes = std::uint64_t(256) << 20;

// TextureFormat -> VkFormat (Vulkan 1.3 core names; no vulkan headers included here):
//   BC1_RGBA   -> VK_FORMAT_BC1_RGBA_UNORM_BLOCK   (DXT1, 8 bytes / 4x4 block, 1-bit alpha kept)
//   BC2        -> VK_FORMAT_BC2_UNORM_BLOCK        (DXT2/DXT3, 16 bytes / block)
//   BC3        -> VK_FORMAT_BC3_UNORM_BLOCK        (DXT4/DXT5, 16 bytes / block)
//   RGBA8      -> VK_FORMAT_R8G8B8A8_UNORM
//   BGRA8      -> VK_FORMAT_B8G8R8A8_UNORM         (mandatory sampled format in Vulkan)
//   R8         -> VK_FORMAT_R8_UNORM               (L8, A8; see swizzle)
//   R8G8       -> VK_FORMAT_R8G8_UNORM             (A8L8: r = L, g = A; see swizzle)
//   R8G8_SNORM -> VK_FORMAT_R8G8_SNORM             (no producer since t11 refuses DX10 DDS; kept for the upload path)
//   RGBA8_SNORM-> VK_FORMAT_R8G8B8A8_SNORM         (V8U8, Q8W8V8U8, CxV8U8)
//   RGBA16F    -> VK_FORMAT_R16G16B16A16_SFLOAT    (16-bit float DDS)
//   RGBA32F    -> VK_FORMAT_R32G32B32A32_SFLOAT    (32-bit float DDS)
// DXT2/DXT4 (premultiplied) are uploaded as BC2/BC3; `premultiplied` is set.
enum class TextureFormat : std::uint8_t {
    Unknown = 0, BC1_RGBA, BC2, BC3, RGBA8, BGRA8, R8, R8G8, R8G8_SNORM, RGBA8_SNORM, RGBA16F, RGBA32F
};

// Swizzle -> VkComponentSwizzle: R/G/B/A -> VK_COMPONENT_SWIZZLE_R/G/B/A, Zero -> _ZERO,
// One -> _ONE. Identity for colour formats; L8 = (R,R,R,One), A8 = (Zero,Zero,Zero,R),
// A8L8 = (R,R,R,G).
enum class Swizzle : std::uint8_t { R, G, B, A, Zero, One };
struct ComponentMapping {
    Swizzle r = Swizzle::R, g = Swizzle::G, b = Swizzle::B, a = Swizzle::A;
};

const char* texture_format_name(TextureFormat f);
const char* texture_format_vk_name(TextureFormat f);  // e.g. "VK_FORMAT_BC3_UNORM_BLOCK"
// Bytes of one tightly packed mip level.
std::uint64_t texture_level_size(TextureFormat f, std::uint32_t width, std::uint32_t height);

struct TextureLevel {
    std::uint32_t layer = 0;   // array layer / cube face (+X,-X,+Y,-Y,+Z,-Z = Vulkan layer order)
    std::uint32_t mip = 0;
    std::uint32_t width = 0, height = 0;
    std::uint64_t offset = 0;  // into TextureAsset::data
    std::uint64_t size = 0;    // tightly packed (bufferRowLength = 0 in VkBufferImageCopy)
};

struct TextureAsset {
    std::string name;  // resolved path, or "<fallback>"
    TextureFormat format = TextureFormat::Unknown;
    ComponentMapping swizzle;
    std::uint32_t width = 0, height = 0;
    std::uint32_t mip_levels = 0;
    std::uint32_t layers = 1;  // 6 for a cubemap
    bool cubemap = false;
    bool premultiplied = false;
    bool is_fallback = false;
    std::vector<std::uint8_t> data;     // owns every level's bytes
    std::vector<TextureLevel> levels;   // layer-major: layer 0 mips 0..n-1, layer 1 ...
    std::vector<std::string> warnings;

    const TextureLevel* level(std::uint32_t layer, std::uint32_t mip) const;
    std::span<const std::uint8_t> level_bytes(const TextureLevel& l) const {
        return std::span<const std::uint8_t>(data).subspan(static_cast<std::size_t>(l.offset),
                                                            static_cast<std::size_t>(l.size));
    }
};

// Decoders take ownership of the file bytes (DDS data in a native format is kept in place, no copy).
bool decode_dds(std::vector<std::uint8_t> file, TextureAsset& out, std::string* error = nullptr);
bool decode_tga(std::vector<std::uint8_t> file, TextureAsset& out, std::string* error = nullptr);
bool decode_bmp(std::vector<std::uint8_t> file, TextureAsset& out, std::string* error = nullptr);
// The format comes from the file's content, never its extension (the original loads image files by
// content: Thrawn's Revenge ships a BMP named MT_Commandbar.tga): "DDS " -> DDS, "BM" -> BMP, else
// TGA (which has no magic; a TGA's second byte, the colour-map type, is 0 or 1, never 'M').
// PNG (mcx2): retail loads textures through D3DX, which picks the decoder by content, so a PNG named .tga or .dds draws
// (Thrawn's Revenge icons). Decoded to BGRA8 with a generated mip chain, like BMP.
bool decode_png(std::vector<std::uint8_t> file, TextureAsset& out, std::string* error = nullptr);
// Same as decode_png() but leaves out mip generation (mip_levels == 1) for offline tools such as ab_tool.
// Runtime textures use decode_png() / decode_texture() (docs/decisions/graphics.md "Every texture gets a full mip chain").
bool decode_png_no_mips(std::vector<std::uint8_t> file, TextureAsset& out, std::string* error = nullptr);
enum class TextureFileKind : std::uint8_t { Dds, Bmp, Tga, Png };
TextureFileKind sniff_texture_file(std::span<const std::uint8_t> bytes);
bool decode_texture(std::vector<std::uint8_t> file, TextureAsset& out, std::string* error = nullptr);

// Completes the mip chain of every layer down to 1x1 from the last level it has. Each texel of level k+1 is the mean of
// the 2x2 texels of level k it covers, per channel, alpha not weighted: a 1-wide / 1-high level averages 2 texels, and an
// odd dimension drops its last row/column (dst = max(1, src >> 1)). 8-bit formats round the integer mean ((sum + n/2) / n;
// SNORM half away from zero); a block-compressed level is decoded and encoded again in the same format.
// Retail loads 2D textures with D3DXCreateTextureFromFileInMemoryEx, MipLevels = D3DX_DEFAULT (a full chain), Format = the
// file's, MipFilter = D3DX_FILTER_BOX (FoC 0x18d9f0). Its texture lookup 0x1427f0 can ask for one level instead (argument
// 4 = 0), and 4 of its some 45 callers do: the w_shadow_blob / w_light_blob textures (0x14e810), a material list
// (0x427e20) and a background (0xfacb0). [port] Those get the full chain too. D3DX's block encoder is not reproduced, so
// generated BC levels are not bit-identical to it.
// Returns false (texture untouched) when the chain is already full or would exceed kMaxDecodedTextureBytes.
bool generate_mips(TextureAsset& t);

// Texture lookup (legacy docs/re/SPACE_AND_OPEN.md B.2, alGraphicsDriver::Load_Texture). On the
// normalised name (alamo::normalize_path: upper-case, '\\' separators; VFS reads are
// case-insensitive):
//   AsNamed       : the name as written (mod paths, loose files, MEGs - whatever the VFS resolves)
//   TextureDir    : "Data\Art\Textures\" + the part after the last '\'
//   DdsAsNamed    : the name cut at its first '.' (or whole if none) + ".DDS"
//   DdsTextureDir : "Data\Art\Textures\" + the part after the last '\' of that .DDS name
// So the named extension is tried first and .dds second; no other extension is tried. Duplicate
// candidates (e.g. a name already ending in .dds) are dropped, keeping the earliest step. The
// first candidate that exists wins; if it then fails to decode, the lookup fails (no further
// candidates), as the original only checks existence before loading.
enum class TextureLookupStep : std::uint8_t { AsNamed = 0, TextureDir, DdsAsNamed, DdsTextureDir };
const char* texture_lookup_step_name(TextureLookupStep s);
struct TextureCandidate {
    std::string path;
    TextureLookupStep step = TextureLookupStep::AsNamed;
};
std::vector<TextureCandidate> texture_lookup(std::string_view name);
// Paths of texture_lookup(), in order.
std::vector<std::string> texture_candidates(std::string_view name);
// Try texture_lookup() in order. On failure out is untouched and *error lists the reason
// ("not found: <name>" when no candidate exists).
bool load_texture(const FileProvider& files, std::string_view name, TextureAsset& out,
                  std::string* error = nullptr, std::string* resolved_path = nullptr,
                  TextureLookupStep* resolved_step = nullptr);

// Fallbacks for missing/broken textures (RGBA8):
//   Color  : the original returns one shared 256x256 texture built from an image embedded in the
//            exe (legacy docs/re/SPACE_AND_OPEN.md B.2 step 5); its contents are not recovered. Here: 256x256
//            magenta/black checker of 32x32-texel squares, alpha 255, full box-filtered mip
//            chain (9 levels) [inferred content].
//   Normal : 4x4 flat tangent-space normal (128,128,255) with alpha 0 (no specular mask), 1 mip
//   White  : 4x4 opaque white, 1 mip
// Normal and White are engine additions (the original has the single fallback above).
enum class TextureRole : std::uint8_t { Color, Normal, White };
TextureAsset make_fallback_texture(TextureRole role);
// Role guess from a material parameter name: "*Normal*" / "*Bump*" -> Normal, else Color.
TextureRole texture_role_for_param(std::string_view param_name);

}  // namespace alamo::assets
