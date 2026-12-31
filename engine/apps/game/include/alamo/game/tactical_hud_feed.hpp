// BattleCapture builds an owned copy after a tick or a change in local focus.
// TacticalHudReader combines that copy with the objects on screen and UI settings.
// Needs engine/ui's alamo_ui_hud (ALAMO_GAME_HAVE_CONTROLS).
#pragma once
#ifdef ALAMO_GAME_HAVE_CONTROLS
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "alamo/core/galaxy.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/ui/hud_buttons.hpp"
#include "alamo/ui/hud_markers.hpp"
#include "alamo/ui/hud_world.hpp"
#include "alamo/ui/tactical_hud.hpp"
#include "alamo/ui/upgrade_sidebar.hpp"

namespace alamo::terrain {
struct MapData;
}
namespace alamo::galactic {
class GalacticSim;
struct TypeInfo;
}

namespace alamo::game {

// One object the HUD draws (the host's render snapshot, ascending id), without the renderer.
struct HudObject {
    uint32_t id = 0;
    uint32_t type = 0;
    int32_t owner = -1;
    Vec3 position{};
};

// #1841: what the selected builder can produce. 0x31b590 [H]: the first selected builder that is not a build pad fills the
// command bar row; a build pad's options are the ring at the pad.
struct TacticalBuildList {
    uint32_t builder = 0;  // 0: none
    bool pad = false;
    ui::Vec3 position{};
    std::vector<ui::HudBuildOption> options;
};
// The selected units whose queued orders the HUD marks: one per squadron or company (#2274). A member is left out when the
// unit that stands for its icon (icon_links) is selected too and has the same queue.
std::vector<uint32_t> queue_marker_units(const sim::BattleReadView& battle, std::span<const uint32_t> selection);
struct TacticalHudView;
TacticalBuildList tactical_build_list(const sim::BattleReadView& battle, const objects::ObjectStore& store, const TacticalHudView& v);
// The player's orders at every builder, in queue order.
std::vector<ui::HudQueueEntry> tactical_build_queue(const sim::BattleReadView& battle, int32_t player,
                                                    std::span<const ui::HudTypeInfo> hud_types);
// Puts `list`, which must outlive the frame, into `frame`. False: a build pad behind the camera, whose ring is not shown.
bool show_build_list(const TacticalBuildList& list, ui::TacticalHudFrame& frame);

// #1058: the first matching Ctrl+N wins, with 0 after 9.
class HudControlGroups {
public:
    void add(uint8_t key, std::span<const objects::ObjectId> ids) {
        if (key < groups_.size()) groups_[key] = ids;
    }
    bool empty() const;
    int8_t operator()(uint32_t id) const;

private:
    std::array<std::span<const objects::ObjectId>, 10> groups_{};
};

// The state one capture reads beside the battle.
struct TacticalHudView {
    int32_t local_player = -1;
    bool space = true;                 // a space battle (else land)
    bool standalone = false;           // #1094: a battle with no galactic campaign behind it (skirmish)
    bool view_active = false;          // the battle view shows a battle (the wings read the drawn objects)
    std::span<const HudObject> objects;  // ascending id
    std::span<const uint32_t> selection;  // the synced selection (ascending)
    bool controls_locked = false;      // story LOCK_CONTROLS / Lua Lock_Controls
    bool fleet_groups_option = false;  // SessionSpec::fleet_groups
    bool show_path_lines = false;      // Camera and Controls > Show Unit Path Lines
    const terrain::MapData* ground = nullptr;  // land: the map (path line heights)
    const objects::GameObjectTypes* types = nullptr;
    std::span<const ui::HudTypeInfo> hud_types;
    // #1058: the Ctrl+N group (0..9) an object id is in, -1 none (the host's SimHost::control_group); empty: no digits.
    std::function<int8_t(uint32_t)> control_group;
    // [port: Gabriel 2026-12-04] #157: the local player's own name for the galactic unit a battle object came from (""
    // none); read for the selected own units (HudUnit::name). Empty: no names (a skirmish has no galactic units).
    std::function<std::u32string(uint32_t)> unit_name;
    // special weapons
    int32_t faction_icon = 3;          // space_weapon_faction_icon of the local faction
    int32_t space_weapon_icon = -1;    // the local player's space weapon (App::space_weapon), < 0 none
    float space_weapon_ready = 0.0f;
};

// #1483 (0x316260 [H]): the reinforcement pad - one entry per type of the local player's reserves (count = its reserves,
// shown "xN"), types ascending; `unit` = the first of them that may come in now, else the first; available when any may.
std::vector<ui::HudReinforcement> reinforcement_pad(const sim::BattleReadView& b, const TacticalHudView& v,
                                                    std::span<const ui::HudTypeInfo> hud_types);
// #2238 (0x312570 [H]): b_retreat. No dial when the story disabled `me`'s retreat; off, without a dial, in a skirmish.
void fill_retreat_button(const sim::BattleReadView& b, int32_t me, bool standalone, ui::HudCommandButtons& c);
// #1094 (0x31d360 from 0x30c3b0 [H]): the planet panel's tech level, -1 (no Tech row) in a standalone space battle
// (0x28afb0: the current mode has no galactic parent [M]; mode type 2, space). A campaign battle's string test is not
// traced [L]: it keeps the row.
inline int32_t tactical_tech_shown(int32_t tech_level, bool space, bool standalone) { return space && standalone ? -1 : tech_level; }

// Extra owner-side inputs for capturing full tactical HUD state into TacticalHudCopy (#1924 / Decision B).
// #2069: the battle's special weapons as App::space_weapon / tsw_press read them, for dedicated play.
struct SpaceWeaponPick {
    uint32_t id = 0;  // 0: none
    int32_t icon = -1;
    float ready = 0.0f;
    int32_t pointer = 0;
    bool station = false;
};
// The local player's space weapon as App::space_weapon picks it: the first ready one in id order, else the first. Read
// from the store: a planetary gun has no space model, so no snapshot object (#2262).
SpaceWeaponPick pick_space_weapon(const sim::BattleReadView& rv, const objects::ObjectStore& store, int32_t local_player, bool skip_stations);
struct TacticalHudWeapons {
    SpaceWeaponPick space;            // any space weapon (the button)
    SpaceWeaponPick space_no_station;  // the hotkey's (skip_stations)
    uint32_t tsw = 0;                 // the battle's first TSW (0: none)
    int32_t tsw_type = -1;
    bool tsw_local = false;  // owned by the local player
    bool tsw_ready = false;  // planet gate passed and kTswReady
};
// #2069: a local unit and the ability types it may autofire (IDC_ABILITIES_DEFAULT_TO_AUTOFIRE), from its first sight.
struct AutofireCandidate {
    uint32_t id = 0;
    std::vector<uint8_t> abilities;
};

struct AttackCursor {
    bool can_attack = false;
    bool in_range = false;
};
AttackCursor attack_cursor(const sim::BattleReadView& battle, int32_t player, std::span<const uint32_t> selection, uint32_t target);

// Input for the next HUD copy, including a refresh on a paused tick. The battle selection follows
// a tick later, and not at all while paused.
struct HudFocus {
    std::vector<uint32_t> selection;  // ascending
    uint32_t hovered = 0;
    bool show_path_lines = false;
    bool reward_locked = false;
    uint32_t bribe_target = 0;
    std::vector<uint32_t> bribe_users{};
    bool operator==(const HudFocus&) const = default;
};
class TacticalHudCopy;
class HudFocusChannel {
public:
    bool set(HudFocus focus);  // the main thread; false: unchanged
    HudFocus focus() const;
    // The owner's copy for a focus set after a tick was published; it stands for that tick's copy.
    void post(std::shared_ptr<const TacticalHudCopy> copy);
    std::shared_ptr<const TacticalHudCopy> newest(std::shared_ptr<const TacticalHudCopy> published) const;

private:
    mutable std::mutex mutex_;
    HudFocus focus_;
    std::shared_ptr<const TacticalHudCopy> copy_;
};

// #2282 (0x318720 [H]): the named heroes and Show_Hero_Head units of a battle, everybody's and whether seen or not. Also a hero
// aboard the ship that carries its company, when that ship has no portrait itself.
struct HudHero {
    uint32_t object = 0;     // the hero, or the ship that carries it
    uint32_t type = 0;       // the hero's
    uint32_t container = 0;  // its team container, 0: none
    float health = 1.0f;     // the team's (0x396df0 [M]); a carried hero's is not hurt with its ship
    bool ally = false;       // the local player's own or an ally's
};
// `company_type`: the galactic type a battle object came from (kNoIndex: none, a skirmish), an index into `types`.
std::vector<HudHero> tactical_heroes(const sim::BattleReadView& battle, const objects::ObjectStore& store, int32_t local_player,
                                     std::span<const ui::HudTypeInfo> hud_types, std::span<const galactic::TypeInfo> types = {},
                                     const std::function<uint32_t(uint32_t object)>& company_type = {});
std::vector<HudHero> tactical_heroes(const sim::BattleReadView& battle, const objects::ObjectStore& store, int32_t local_player,
                                     std::span<const ui::HudTypeInfo> hud_types, const galactic::GalacticSim* galaxy);

struct TacticalHudExtra {
    bool capture_attack_cursors = false;  // dedicated play, where the cursor cannot query the battle
    uint32_t bribe_target = 0;
    std::span<const uint32_t> bribe_users;
    bool reward_locked = false;
    const galactic::GalacticSim* galaxy = nullptr;
    std::span<const ui::HudObjective> objectives;
    bool paused = false;
    bool fast_forward = false;
    bool presentation_cinematic = false;
    bool tutorial_player = false;
    bool end_hold_active = false;
    uint32_t end_hold_frames_left = 0;
    TacticalHudWeapons weapons;                    // #2069
    std::span<const AutofireCandidate> autofire;  // #2069
};

// Published per-tick session/battle metadata carried inside TacticalHudCopy so presentation never touches GameSession.
struct TacticalHudMeta {
    bool paused = false;
    bool fast_forward = false;
    bool controls_locked = false;
    bool presentation_cinematic = false;
    bool tutorial_player = false;
    bool end_hold_active = false;
    uint32_t end_hold_frames_left = 0;
    TacticalHudWeapons weapons;  // #2069
};

// Static/UI-side inputs used by TacticalHudReader::fill_full without touching any live simulation state.
struct TacticalHudStaticInfo {
    bool standalone = false;
    std::span<const ui::Rgba8> selection_colors;
    std::span<const std::string> space_selection_blobs;
    std::span<const std::string> land_selection_blobs;
    std::span<const std::string> land_garrison_selection_blobs;
    const objects::GameObjectTypes* types = nullptr;
    std::span<const ui::HudTypeInfo> hud_types;
    bool interface_hidden = false;
    std::span<const uint32_t> owner_factions;
    uint32_t neutral_faction = UINT32_MAX;
    ui::Rgba8 radar_neutral_color{128, 128, 128, 255};
    uint32_t bribe_target = 0;
    std::function<std::optional<std::string_view>(uint32_t)> pending_name;
    bool reinforce_selected = false;
    bool beacon_ready = false;
    bool beacon_selected = false;
    bool movie_mode = false;
    bool tsw_pressed = false;
};

// Owned selection, orders, diplomacy and overhead records for a single battle.
// Never retains the view, its providers or UI resources. A paused tick reuses its data.
class TacticalHudCopy {
public:
    TacticalHudCopy();
    ~TacticalHudCopy();
    TacticalHudCopy(TacticalHudCopy&&) noexcept;
    TacticalHudCopy& operator=(TacticalHudCopy&&) noexcept;
    bool capture(uint64_t tick, const sim::BattleReadView& battle, const objects::ObjectStore* store,
                 const TacticalHudView& view, std::span<const ui::HudUnit> drawn);
    bool capture(uint64_t tick, const sim::BattleReadView& battle, const objects::ObjectStore* store,
                 const TacticalHudView& view, std::span<const ui::HudUnit> drawn, const TacticalHudExtra* extra);
    // New storage requested by the last capture, excluding temporary results from the view.
    size_t allocated_bytes() const;
    // Live owned storage retained by this copy (bytes).
    size_t retained_bytes() const;
    uint64_t tick() const;
    bool is_enemy(int32_t owner) const;
    uint32_t container_of(uint32_t id) const;
    uint32_t contained_by(uint32_t id) const;
    TacticalHudMeta meta() const;
    std::span<const ui::UnitIconLink> icon_links() const;  // ascending unit id
    float bribe_cost(uint32_t target) const;  // by the ability users, zero on refusal or a different target
    AttackCursor attack_cursor(std::span<const uint32_t> selection, uint32_t target) const;
    // #2069: the local units that may autofire, sorted by id (full data only)
    std::span<const AutofireCandidate> autofire() const;
    // #2069: the local player's fleet groups (fleet_groups_on: the option and the battle allow them)
    bool fleet_groups_on() const;
    std::span<const ui::HudFleetGroup> fleet_groups() const;
    std::span<const HudHero> heroes() const;  // #2282 (full data only)
    bool has_full_data() const;
    // Deterministic 64-bit digest of the copied HUD state (zero wall-clock or pointer inputs).
    uint64_t digest() const;
    // #1905: deep immutable snapshot that survives later captures into this TacticalHudCopy unchanged.
    std::shared_ptr<const TacticalHudCopy> clone_immutable() const;

private:
    friend class TacticalHudReader;
    struct Data;
    std::unique_ptr<Data> data_;
};

// One reader per battle. Remembers surface icons across changes of selection.
class TacticalHudReader {
public:
    void fill(const TacticalHudCopy& copy, const ui::HudConstants& constants, ui::TacticalHudFrame& frame);
    // Fills all tactical HUD fields strictly from an immutable TacticalHudCopy and static/UI inputs (zero live sim reads).
    void fill_full(const TacticalHudCopy& copy, const ui::HudConstants& constants, const TacticalHudStaticInfo& info,
                   std::span<ui::HudUnit> live_units, ui::TacticalHudFrame& frame);
    std::span<const ui::HudWing> wings() const { return wings_; }
    bool buy_bar_behind_camera() const { return buy_bar_behind_camera_; }
    std::vector<ui::HudUnit> units;
    const std::vector<ui::HudOrderQueue>& queues() const { return queues_; }
    const std::vector<ui::HudWaypointLine>& waypoints() const { return waypoints_; }

private:
    std::vector<ui::HudOrderQueue> queues_;
    std::unordered_map<uint32_t, std::pair<uint32_t, std::string>> surfaces_;
    ui::SidebarInput sidebar_;
    std::vector<ui::HudWing> wings_;
    std::vector<ui::HudFleetGroup> fleet_groups_;
    TacticalBuildList build_list_;
    std::vector<ui::HudWaypointLine> waypoints_;
    std::vector<ui::HudObjective> objectives_;
    std::vector<ui::Rgba8> selection_colors_;
    std::vector<std::string> space_blobs_;
    std::vector<std::string> land_blobs_;
    std::vector<std::string> land_garrison_blobs_;
    bool buy_bar_behind_camera_ = false;
};

}  // namespace alamo::game
#endif
