// The campaign's missions: story-linked battles (LINK_TACTICAL, legacy docs/re/BATTLE_TRANSITIONS.md = BT §2.7, §2.9) and
// corruption missions (legacy docs/re/L1_S4_REMAINING.md §4.5), from the order to the result. It knows the galaxy and its
// ConflictManager, never the tactical battle: CampaignBattles calls service() while no battle runs, reports each battle's
// start and end, and pushes what ConflictManager::start_battle hands it.
#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/commands/events.hpp"
#include "alamo/core/bytes.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/galactic/conflict_types.hpp"

namespace alamo::galactic {
class GalacticSim;
class ConflictManager;
struct ConflictRules;
}  // namespace alamo::galactic

namespace alamo::sim {
struct StoryLinkedTactical;
struct StoryTrigger;

class CampaignMissions {
public:
    // One record at most (GMM+0xf0), written by a LINK_TACTICAL reward (Reward_Param1..14, BT §2.9.1) or a corruption
    // mission (start_corruption), and started (0x28f590) right after it is written and at every service() until it starts or
    // is dropped.
    struct LinkedRecord {
        galactic::ConflictKind kind = galactic::ConflictKind::Land;  // P2 (GROUND / a word the keyword map lacks: land)
        PlanetIndex planet = kInvalidPlanet;                          // P1
        int32_t attacker = -1;                                        // P3 (player)
        std::string map;                                              // P4
        std::string defender;                                         // P5 faction name, resolved at the start (-1 unknown)
        uint32_t forced_type = galactic::kNoIndex;                    // P6 galactic type index (sandbox splits)
        std::string plots;                                            // P7 Story_Plots file
        bool sandbox = false;                                         // P8
        int32_t arrival = 1;                                          // P9 arrival options
        bool presentation_a = false, presentation_b = false;          // P10 / P11
        galactic::LinkedResolution resolution = galactic::LinkedResolution::DestroyAi;  // P12
        bool banner = true;                                           // P13: the pending banner first (+0x179)
        bool flagship_split = true;                                   // P14
        bool banner_shown = false;                                    // +0x178
        int8_t corruption_type = -1;                                  // the corruption mission's type (else -1)
    };
    // P9-P11 as 0x28f590 step 4 applies them (globals, kept until the next linked start; saved). Sim-side state only: the
    // arrival hold is read by the running battle (TacticalBattle::set_arrival_hold); the presentation overlays by
    // the UI (BT §2.9.9 item 1).
    struct LinkedPresentation {
        int32_t arrival = 0;              // GMM+0x30 = P9
        bool arrival_cinematic = false;   // 0x140b27d5e (P9 != 0) [M: arrival cinematic on]
        bool hyperspace_hold = false;     // 0x140b27d5f (P9 == 2): reinforcements wait in hyperspace until Resume_Hyperspace_In
        bool presentation_a = false;      // GMM+0x34 = P10: overlay +0xf = Fade_On at the start, 0x140a28c93 = !P10 [H, #998]
        // P10 and P9 != 1: 0x140b27ee0 = 0, 0x140b27ee4 = 6, 0x140a28c20 = 1 - a camera request, not the letterbox (#998:
        // the start's bars come from P11); the name is kept for the save layout.
        bool letterbox = false;
        bool presentation_b = false;      // P11: overlay +0xe = Letter_Box_On at the start, input block 0x140a28c91 [H, #998]
        bool skip_battle_dialog = false;  // 0x140b305ed: set by a record write, taken by the next battle end (0x87770)
        bool last_battle_skipped_dialog = false;  // the last battle end saw the flag: no battle-summary dialog
    };
    enum class CorruptionStart : uint8_t { Refused = 0, Applied = 1, MissionQueued = 2 };
    struct CorruptionMission {
        PlanetIndex planet = kInvalidPlanet;
        int32_t player = -1;
        int8_t type = -1;
        galactic::ConflictKind kind = galactic::ConflictKind::Land;
        std::string plots;
    };
    // #62 t05 (presentation feed: not saved, not hashed, nothing in the sim reads it): the corruption speech moments, in
    // order - a mission battle pushed (Commencing: retail Initiate_Space_Conflict 0x2af7c0 / Land_Invade 0x2b0520,
    // legacy docs/re/AUDIO.md §9.7), a mission's end (Success when the corrupter won, else Failure: 0x28bf10) and a direct
    // corruption (Success: 0x52bf50). Every player's; the host voices the local corrupter's and keeps its own read position.
    struct CorruptionSpeechNote {
        enum class Kind : uint8_t { Commencing, Success, Failure };
        Kind kind = Kind::Commencing;
        PlanetIndex planet = kInvalidPlanet;
        int32_t player = -1;
        int8_t type = -1;  // CorruptionTypeEnum
    };
    // What the running story asked for and routed (StorySession::linked_tactical / triggers).
    struct StoryFeed {
        const std::vector<StoryLinkedTactical>& links;
        const std::vector<StoryTrigger>& triggers;
        uint32_t triggers_dropped = 0;
    };
    struct FoughtBattle {
        int32_t winner = -1;
        // It had no conflict (CampaignBattles::start_map_battle), so the dialog-skip flag stays for the next one.
        bool direct = false;
        bool story_applies = false;  // a story session ran it and applied the corruption itself
    };
    struct BattleEnd {
        bool corruption = false;  // the battle was a corruption mission's
        galactic::LinkedResolution resolution = galactic::LinkedResolution::None;  // its record's Reward_Param12 (GOM+0x61c)
    };

    // `sim`, `conflicts`, `rules` and `log` must outlive this object. `battle_busy`: a tactical battle runs or waits for its push.
    CampaignMissions(galactic::GalacticSim& sim, galactic::ConflictManager& conflicts, const galactic::ConflictRules& rules,
                     std::vector<std::string>& log, std::function<bool()> battle_busy)
        : sim_(&sim), cm_(&conflicts), rules_(&rules), log_(&log), battle_busy_(std::move(battle_busy)) {}

    // ---- orders ----
    // S4 (engine/galactic special_data.hpp CorruptionChoiceDef; [inferred] rule there): `player` corrupts `planet` with
    // corruption `type` (CorruptionTypeEnum 0..7). The planet type's option of that type with a tactical mission
    // (L1_S4_REMAINING §4.5) writes the linked-battle record (queue_linked: the option's kind and map, attacker = `player`,
    // defender = the planet owner's faction, plots = Tactical_Script_Name, not sandbox: no galactic unit enters, the map and
    // the plots supply them) and starts it at once, so no ground unit has to be in orbit; `units`, when given, replace the
    // last-invade vector [port]. When that battle starts its tactical story is the option's Tactical_Script_Name and
    // StorySession::set_corruption_mission(player, type) is set (no story session: the corruption is applied by battle_ended
    // when `player` wins). An option without a mission corrupts the planet at once. Refused (cost refunded once charged):
    // unknown planet / player, the player owns the planet, the planet already has that corruption, no such option, a linked
    // record already waits, or the start is refused. The record may wait (banner, another active conflict): MissionQueued all
    // the same. Call between ticks (sim thread).
    CorruptionStart start_corruption(PlanetIndex planet, int32_t player, int8_t type, std::vector<objects::ObjectHandle> units = {});
    // Int-final: the human corruption command (SpecialAbility 13 kind 6, L1_S4_REMAINING §4.5 entry; layout below) is
    // decoded into start_corruption. The defiler must be a live galactic object of the issuing player (step 1; [port] owner
    // test); Refused -> NotAllowed, unknown planet -> InvalidTarget, another command -> Unhandled.
    commands::RejectReason corruption_command(uint8_t player, const commands::EventData& ev);
    CorruptionStart last_corruption_start() const { return last_corruption_; }
    // 0x28bd70: refused (false, nothing written) when a record is present, the planet / kind / attacker is invalid or the map
    // or defender name is empty. Sets GalacticSim::queue_linked_battle (0x140b30545) and skip_battle_dialog. `source` starts
    // the record's log lines (empty: "linked battle").
    bool queue_linked(LinkedRecord r, std::string source = {});
    // The banner's Begin (0x28c7e0; also ResumeGame 51 while the banner is up): the pause level is released and the record
    // starts at the next service(). False when no banner is up.
    bool linked_begin();
    // Lua Resume_Hyperspace_In (0x543570): clears the hold (the tactical story VMs' ScriptGapHooks::
    // resume_hyperspace_in; the running battle reads it through TacticalBattle::set_arrival_hold).
    void resume_hyperspace_in() { presentation_.hyperspace_hold = false; }

    // ---- the galaxy's conflicts ----
    // An invasion reached the conflict hooks. The last-invade vector 0x140a172b0 (InvadeEvent 0x48ff50, every id of the event;
    // human invades only: the AI's task-force invasions call Land_Invade directly) [port: any human invade reaching the
    // conflict hooks].
    void invaded(int32_t attacker, std::span<const objects::ObjectHandle> units);
    // 0x2b0350: `player` is attacker or defender of a record in either queue. a1j t05 [port]: a corruption mission's own
    // conflict does not count - it is the battle record, which the original keeps out of the queues until it starts
    // (0x52bf50 -> 0x28f590 clears the flag before queueing it), so it never feeds the story block.
    bool in_queued_conflict(int32_t player) const;
    // BT §1.4 step 2 (0x2be640): while the story block holds (GalacticSim::story_block: a linked battle record
    // waits and the local player is attacker or defender of a queued conflict) nothing of the conflict processing runs
    // this tick. [port] Not while a corruption mission's conflict is queued: the original starts that record at once,
    // the port runs it through the queue, so blocking would hold it forever.
    bool holds_conflicts() const;

    // ---- the battles ----
    // Every tick without a battle, after the galaxy's: takes the story's landings and links (none: no story runs), starts the
    // waiting record, and once nothing starts forgets what the conflict queues dropped.
    void service(const std::optional<StoryFeed>& story);
    void battle_started(const galactic::ConflictInfo& conflict);  // before the story attaches its plots
    BattleEnd battle_ended(const FoughtBattle& battle);

    // ---- reads ----
    const LinkedRecord* linked_record() const { return record_ ? &*record_ : nullptr; }
    bool linked_banner_up() const { return banner_up_; }
    const LinkedPresentation& linked_presentation() const { return presentation_; }
    galactic::LinkedResolution linked_resolution() const { return resolution_; }  // GOM+0x61c (the running linked battle)
    // The running battle's corruption mission, null when it is not one.
    const CorruptionMission* running_corruption() const { return running_.player >= 0 ? &running_ : nullptr; }
    std::span<const CorruptionSpeechNote> corruption_speech() const { return speech_; }

    // ---- save and CRC ----
    // The "battles" chunk of CampaignBattles keeps its layout, in which these three parts are not adjacent. A read that fails
    // leaves this object half read: read into a copy and assign it.
    void write_last_corruption(ByteWriter& w) const;
    void write_corruption(ByteWriter& w) const;  // the missions and the story links consumed
    void write_linked(ByteWriter& w) const;
    void read_last_corruption(ByteReader& r);
    void read_corruption(ByteReader& r);
    void read_linked(ByteReader& r);
    void hash(StateHasher& h) const;  // no bytes while the linked state is at its defaults

private:
    // 0x28f590 (BT §2.9.3). The record waits while a battle is busy, a normal conflict's pending vote is open, or another
    // conflict is active and does not give way (a1j t05 story block rule) [port: the original takes over]. Banner (P13, first
    // pass): with a decide callback that answers Pending (the game's battle dialog) the banner is up, one galactic pause level
    // is raised and the record waits for linked_begin(); otherwise (headless) the banner is answered at once [port]. At the
    // start the record is consumed, GOM+0x61c := P12, P9-P11 applied, ConflictManager::start_linked (land units = the
    // last-invade vector, then cleared). False: consumed and dropped (invalid record, unknown defender, ConflictManager
    // refusal; logged).
    bool start_linked_record();
    bool waits_banner(const LinkedRecord& r) const;
    bool human(int32_t player) const;
    void take_landings(const std::vector<StoryTrigger>& triggers, uint32_t dropped);  // human UnitsLanded triggers -> last_invade_
    void take_links(const std::vector<StoryLinkedTactical>& links);
    void prune();
    bool queued_mission(const galactic::ConflictInfo& c) const;  // a queued conflict that is a corruption mission's battle record

    galactic::GalacticSim* sim_;
    galactic::ConflictManager* cm_;
    const galactic::ConflictRules* rules_;
    std::vector<std::string>* log_;
    std::function<bool()> battle_busy_;
    std::optional<LinkedRecord> record_;
    std::string source_;      // the record's log prefix ("story: LINK_TACTICAL <P1>" / "corruption: mission")
    bool banner_up_ = false;  // the banner waits for linked_begin() (one galactic pause level held)
    galactic::LinkedResolution resolution_ = galactic::LinkedResolution::None;  // GOM+0x61c
    LinkedPresentation presentation_;
    // The global last-invade vector 0x140a172b0: the units of the last human invade (invaded) or landing (a human UnitsLanded
    // routed by the story: the last `value` surface units, as StorySession maps it [port]).
    std::vector<objects::ObjectHandle> last_invade_;
    uint64_t triggers_seen_ = 0;  // story trigger log entries already scanned for UnitsLanded
    uint64_t links_seen_ = 0;     // linked_tactical() entries already consumed
    std::vector<CorruptionMission> queued_;  // started, battle not pushed yet (queue order)
    CorruptionMission running_;              // the running battle's mission (player -1: none)
    CorruptionStart last_corruption_ = CorruptionStart::Refused;  // Int-final: result of the last corruption command
    std::vector<CorruptionSpeechNote> speech_;
};

// Int-final: the corruption command (SpecialAbility, kind 6). [port] data layout (legacy docs/re/COMMANDS.md gives only "a per-kind
// layout"): u32 defiler galactic object id, u32 planet galactic object id, u8 corruption type (CorruptionTypeEnum
// 0..7), little-endian (9 bytes). read_corruption_command: false for other kinds / sizes.
inline constexpr uint32_t kSpecialAbilityCorrupt = 6;
commands::EventData corruption_command(uint32_t defiler_id, uint32_t planet_id, int8_t type);
bool read_corruption_command(const commands::EventData& ev, uint32_t& defiler_id, uint32_t& planet_id, int8_t& type);

}  // namespace alamo::sim
