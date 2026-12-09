// G0-3 command model: every order (player UI, network peers, replays; AI/Lua via the direct path) is
// one Command = header (issuer, source, arrival sequence, scheduled tick) + EventData (one of the
// original's event types, event_types.hpp, with its field values). Commands are queued by the
// scheduler (scheduler.hpp) and applied at their scheduled tick: a sim run is a pure function of
// (initial state, seed, drained command batches) - the lockstep model.
//
// Floats are stored as their quantizer codes (legacy docs/re/COMMANDS.md §3.2), so a value is canonical from the
// moment it is set: issuer, receivers and replays see bit-identical numbers (the original gets the
// same by re-quantizing in Execute). Object references are 32-bit wire ids (kNoObject = none).
//
// Serialization: canonical v2 (recordings, saves, the batch CRC): byte-aligned little-endian, no padding
//       command := u16 type | u8 player | u8 source | u32 sequence | u64 issue_tick | u64 scheduled_tick
//                  | u32 payload_len | payload                                         (28-byte header)
//       player byte: bits 0-7 of the player id
//       source byte: bits 0-1 CommandSource, bits 2-6 player id bits 8-12 (0 for every id below 256, so
//                    streams written before keep their bytes), bit 7 EventData::queued() [port: Gabriel, queueable actions]
//       payload := for each present field, in wire order:
//                  Bits/Id/Player/Quant -> u32 | List/CountedIds -> u32 count, u32 ids
//                  Str/Opaque -> u32 len, bytes | WStr -> u32 len, u16 units
// The original's bit-packed network wire format (legacy docs/re/COMMANDS.md §1.2) is not ported: multiplayer is out of
// scope (docs/DECISIONS.md "Multiplayer code removed").
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/commands/event_types.hpp"

namespace alamo::commands {

inline constexpr uint16_t kWireVersion = 2;  // canonical format (v1 = stage-1 typed orders, retired)
inline constexpr size_t kCommandHeaderBytes = 28;
// PlayerList id bound of the command wire (the original keeps a vector with no fixed cap, legacy docs/MODS.md §10.4). a
// guard far above any real mod (Age of Legends' sandbox campaigns have 50 players): 13 id bits, the player byte plus
// bits 2-6 of the source byte. Sessions size their per-player state from the player count, not from this.
inline constexpr uint16_t kMaxPlayerSlots = 8192;  // limit: guard (13-bit wire id)
inline constexpr uint8_t kSourceMask = 0x03;          // source byte bits 0-1: CommandSource
inline constexpr uint8_t kPlayerHighShift = 2;        // source byte bits 2-6: player id bits 8-12
// limit: guard command decode: payload bytes, refuses (TooLarge)
inline constexpr uint32_t kMaxPayloadBytes = 1u << 20;  // decode guard

// Who produced the order. Player goes through the scheduler (Network: the original's peer source, kept as a
// canonical value; multiplayer is not ported, CU7); AI/Script use the direct path
// (CommandPipeline::execute_direct) like the original (legacy docs/re/COMMANDS.md §5).
enum class CommandSource : uint8_t { Player = 0, AI = 1, Script = 2, Network = 3 };
inline constexpr uint8_t kCommandSourceCount = 4;
inline constexpr uint8_t kCommandQueuedBit = 0x80;  // [port: Gabriel] canonical source byte: EventData::queued()
// The canonical source byte (above) of a header, and its inverse; split_source_byte returns false for a source value or
// player id out of range. Used by the command wire and the EventBus save.
uint8_t source_byte(CommandSource source, uint16_t player, bool queued) noexcept;
bool split_source_byte(uint8_t byte, uint8_t player_low, CommandSource& source, uint16_t& player, bool& queued) noexcept;

struct FieldValue {
    uint32_t u = 0;                // Bits / Id / Player / Quant code
    std::vector<uint32_t> ids;     // List / CountedIds
    std::string bytes;             // Str / Opaque
    std::u16string wide;           // WStr
    friend bool operator==(const FieldValue&, const FieldValue&) = default;
};

class EventData {
public:
    EventData() : EventData(EventType::StopMovement) {}
    explicit EventData(EventType t);  // all fields zero / empty; Id fields kNoObject

    EventType type() const noexcept { return type_; }
    uint8_t type_id() const noexcept { return static_cast<uint8_t>(type_); }
    const EventDef& def() const noexcept { return *event_def(type_); }
    size_t field_count() const noexcept { return values_.size(); }
    const FieldValue& value(size_t i) const { return values_.at(i); }
    FieldValue& value(size_t i) { return values_.at(i); }

    // By field name (throws std::out_of_range for an unknown name). Setters return *this.
    uint32_t u(std::string_view field) const { return values_[index(field)].u; }
    float f(std::string_view field) const;  // dequantized
    const std::vector<uint32_t>& ids(std::string_view field) const { return values_[index(field)].ids; }
    const std::string& str(std::string_view field) const { return values_[index(field)].bytes; }
    const std::u16string& wstr(std::string_view field) const { return values_[index(field)].wide; }
    EventData& set(std::string_view field, uint32_t v);
    EventData& set_f(std::string_view field, float v);  // quantizes
    EventData& set_ids(std::string_view field, std::vector<uint32_t> v);  // CountedIds also sets the count
    EventData& set_str(std::string_view field, std::string v);
    EventData& set_wstr(std::string_view field, std::u16string v);
    // Opaque / Str as raw bytes.
    EventData& set_bytes(std::string_view field, std::span<const uint8_t> v);
    std::span<const uint8_t> bytes_view(std::string_view field) const;

    // Field present in this instance (conditional fields)?
    bool present(size_t i) const;
    // Every present field fits its wire width (Bits/List counts/CountedIds count, Quant code range)
    // and every absent conditional field holds its default (0 / empty / kNoObject).
    // Player fields are not range-checked here (the scheduler checks the issuing player).
    bool valid() const;

    // [port: Gabriel] Queueable unit actions (legacy docs/PHASE4.md): true = the order runs after the units' current
    // orders instead of replacing them (shift+click). Not a payload field of the original: the canonical
    // format carries it as bit 7 of the header's source byte (kCommandQueuedBit; unqueued commands encode
    // byte-identically to before).
    bool queued() const noexcept { return queued_; }
    EventData& set_queued(bool q) noexcept {
        queued_ = q;
        return *this;
    }

    friend bool operator==(const EventData&, const EventData&) = default;

private:
    size_t index(std::string_view field) const;
    EventType type_;
    std::vector<FieldValue> values_;
    bool queued_ = false;  // [port: Gabriel]
};

using CommandPayload = EventData;

struct CommandHeader {
    uint16_t player = 0;                         // issuing player id (PlayerList index, < kMaxPlayerSlots)
    CommandSource source = CommandSource::Player;
    uint32_t sequence = 0;                       // per-player arrival order (the original has none on the wire)
    uint64_t issue_tick = 0;                     // tick the issuer was in when submitting
    uint64_t scheduled_tick = 0;                 // execute frame: drained + applied at the start of this tick
    friend bool operator==(const CommandHeader&, const CommandHeader&) = default;
};

struct Command {
    CommandHeader header;
    EventData payload;
    friend bool operator==(const Command&, const Command&) = default;
};

enum class DecodeError : uint8_t { None = 0, Truncated, UnknownType, BadField, TrailingBytes, TooLarge };
std::string_view decode_error_name(DecodeError e) noexcept;

// Canonical payload / command (appended to `out`).
void encode_payload(const EventData& p, std::vector<uint8_t>& out);
DecodeError decode_payload(uint16_t type, std::span<const uint8_t> bytes, EventData& out);
void encode_command(const Command& c, std::vector<uint8_t>& out);
std::vector<uint8_t> encode_command(const Command& c);
DecodeError decode_command(std::span<const uint8_t> in, size_t& pos, Command& out);
// #144: a saved payload's object type index (Production / TacticalBuild type_index) through the active TypeRemapScope
// (alamo/core/type_remap.hpp); false when the current data lacks the type. Without a scope it changes nothing. The save
// readers that hold commands call it after decoding.
bool remap_payload_types(EventData& p);

// Canonical drain order: scheduled tick, then player id (PlayerList index), then arrival sequence.
// Matches the original executor (legacy docs/re/COMMANDS.md §4.5).
inline bool drain_order_less(const CommandHeader& a, const CommandHeader& b) noexcept {
    if (a.scheduled_tick != b.scheduled_tick) return a.scheduled_tick < b.scheduled_tick;
    if (a.player != b.player) return a.player < b.player;
    return a.sequence < b.sequence;
}

// ---- builders for common orders (fields as legacy docs/re/COMMANDS.md §2; "Sel" = issuer's selection) ----------
namespace ev {
EventData move_to_position(float x, float y, float z, uint8_t flags = 0);  // moves Sel
EventData move_to_object(ObjectId target, std::vector<ObjectId> movers = {});  // empty = Sel
EventData attack(ObjectId target, std::vector<ObjectId> attackers);
EventData escort(ObjectId target, uint32_t option = 0);  // guard
EventData stop();                                         // stops Sel
EventData select(std::vector<ObjectId> ids);              // max 127
EventData select_all();
EventData control_group(uint8_t group, bool assign, bool add = false);
EventData production(uint16_t type_index, ObjectId location, bool cancel = false, uint8_t queue = 0, uint8_t index = 0);
EventData tactical_build(ObjectId pad, uint16_t type_index, uint16_t player);
EventData tactical_sell(ObjectId object);  // 34 TacticalSell {object} (#477: the tactical_sell button)
EventData ability(std::vector<ObjectId> users, uint8_t ability_type, ObjectId target);
EventData move_object_to_object(ObjectId object, ObjectId target);  // galactic fleet hop
EventData retreat(bool request);
// COMMANDS kind 53 (galactic only): object +0x3b0 := marker, the UI marker the object stands on in the planet map / its
// next land battle (-1 = none). Execute 0x5b0660 sets it on any object found by id: no owner or type check.
EventData set_marker_id(ObjectId object, int32_t marker);
// COMMANDS kind 56 SetGUIIndex (galactic only; ctor 0x5b1170, execute 0x5b12a0): the object's organiser GUI index (12 bits);
// index == kPathfinderGuiIndex makes the unit its fleet's lead ("pathfinder", legacy docs/re/UI.md §7.4), any other value
// clears it (commands::kPathfinderGuiIndex / kNoGuiIndex, event_types.hpp).
EventData set_gui_index(ObjectId object, uint32_t index);
// Port-only event (id 63): engine test hooks / features without an original event.
EventData port_extension(uint16_t subtype, std::span<const uint8_t> data);
}  // namespace ev

// FleetManagement (id 8): target / fleet / unit as the op needs them (galactic campaign.hpp), `a` = the extra id (+0x54:
// ops 6 / 7 destination planet, op 8 arrival planet), `slot` = +0x5C (op 8). The defaults are the fields' own defaults
// (kNoObject / 0), so leaving them out gives the same payload. The galactic sim, the AI and the galactic HUD all use this.
EventData fleet_management_event(FleetOp op, ObjectId target, ObjectId fleet, ObjectId unit, ObjectId a = kNoObject,
                                 uint32_t slot = 0);

// [port: Gabriel, 2026-11-13] Fleet and ship names (docs/DECISIONS.md "Fleet and ship names"; retail has none). A port-only
// PortExtension event, subtype kRenameSubtype, data = u32 object id (little-endian) + the name's UTF-8 bytes. An empty
// name (after normalisation) clears the name: the object shows its default name again. GalacticSim::execute applies it.
inline constexpr uint16_t kRenameSubtype = port_subtype::kRename;  // "RN"
// limit: guard [port] fleet / ship name length (retail has no names)
inline constexpr size_t kMaxObjectNameChars = 32;    // code points after normalisation
// limit: guard rename wire: 32 code points are at most 128 UTF-8 bytes
inline constexpr size_t kMaxObjectNameBytes = 128;   // wire guard (32 code points are at most 128 UTF-8 bytes)
// The name as it is stored: leading / trailing spaces dropped, runs of spaces kept. False when `raw` is not well-formed
// UTF-8, holds a control character (U+0000..U+001F, U+007F..U+009F), or has more than kMaxObjectNameChars code points
// after trimming; `out` is then unchanged. An empty result is valid (= clear the name).
bool normalize_object_name(std::string_view raw, std::string& out);
EventData rename_object_event(ObjectId object, std::string_view name);
// False when `e` is not a rename event or its data is malformed (shorter than the id, or longer than the guard). The name
// is returned as sent (not normalised).
bool read_rename_event(const EventData& e, ObjectId& object, std::string& name);

}  // namespace alamo::commands
