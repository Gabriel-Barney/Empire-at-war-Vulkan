#include "alamo/game/tactical_hud_feed.hpp"
#ifdef ALAMO_GAME_HAVE_CONTROLS
#include <algorithm>
#include <bitset>
#include <cmath>
#include <cstring>
#include <memory_resource>

#include "alamo/core/ascii.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/sim/game_modes.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/abilities/special_weapons.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/ui/orders.hpp"
#ifdef ALAMO_UI_HAVE_ABILITIES
#include "alamo/ui/hud_abilities.hpp"
#endif

namespace alamo::game {
namespace {
// Count storage requested by the copy itself, including variable length text, without
// installing an allocator hook on the process or counting temporary queries in the live view.
struct Storage : std::pmr::memory_resource {
    size_t bytes = 0;
    size_t live_bytes = 0;
    void* do_allocate(size_t n, size_t a) override {
        bytes += n;
        live_bytes += n;
        return std::pmr::new_delete_resource()->allocate(n, a);
    }
    void do_deallocate(void* p, size_t n, size_t a) override {
        live_bytes -= n;
        std::pmr::new_delete_resource()->deallocate(p, n, a);
    }
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override { return this == &other; }
};

struct Unit {
    explicit Unit(Storage* s) : name(s), surface_icon(s), ability{std::pmr::string(s), std::pmr::string(s)} {}
    uint32_t id = 0, type = 0, team = 0, team_type = 0, surface = 0, contained_by = 0;
    int32_t owner = -1;
    ui::Vec3 position{}, team_position{};
    float health = 0, shield = -1, accuracy = 1, sight = 1;
    bool selected = false, hovered = false, shield_on = false, contained = false, background = false;
    bool jammed = false, stealth = false, script = false, fog = false, ghost = false;
    bool bribed = false, bomb = false, garrison = false, keep = false;
    int8_t group = -1;
    uint8_t slots = 0, used = 0;
    objects::ObjectId galactic_unit = objects::kNoObjectId;
    std::pmr::u32string name;
    std::pmr::string surface_icon, ability[2];
};

struct Order {
    uint32_t unit, target;  // target 0: none
    ui::Vec3 start;
    ui::HudQueuedStep step;
};

// One ability of a selected own unit. The state's text belongs to the battle, so it is copied beside it.
struct UnitAbility {
    uint32_t unit = 0;
    uint8_t type = 0;
    tactical::abilities::AbilityDisplay state;
    std::string icon, name, description;
};

struct AttackTarget {
    uint32_t id;
    AttackCursor cursor;
};

struct FullData {
    bool present = false;
    bool show_path_lines = false;
    TacticalHudMeta meta{};
    std::vector<AutofireCandidate> autofire;  // #2069
    bool has_galaxy_stats = false;
    int64_t credits = 0;
    int32_t tech = -1;
    int32_t pop = 0;
    int32_t pop_cap = -1;
    bool has_cohesion = false;
    bool cohesion_tight = false;
    float garrison_respawn = -1.0f;
    std::vector<int32_t> sidebar_completed;
    std::vector<std::pair<int32_t, float>> sidebar_building;
    bool sidebar_interdicted = false;
    ui::HudBombingRunButton bombing_run;
    ui::HudBombardSwitch bombard;
    ui::HudTswSwitch tsw;
    ui::HudCommandButtons command_buttons;
    std::vector<ui::HudWing> wings;
    bool fleet_groups_on = false;
    std::vector<ui::HudFleetGroup> fleet_groups;
    std::vector<HudHero> heroes;
    std::vector<ui::HudReinforcement> reinforcements;
    std::vector<ui::HudObjective> objectives;
    std::vector<ui::HudWaypointLine> waypoints;
    std::vector<uint32_t> waypoint_units;  // the unit each line starts at
    TacticalBuildList build_list;
    std::vector<ui::HudQueueEntry> build_queue;
    std::shared_ptr<const std::vector<UnitAbility>> abilities;  // by unit, then type
    uint32_t bribe_target = 0;
    std::vector<uint32_t> bribe_users;
    float bribe_cost = 0.0f;
    bool capture_attack_cursors = false;
    std::vector<AttackTarget> attacks;  // ascending target id
};

const HudObject* find_object(std::span<const HudObject> objects, uint32_t id) {
    const auto it = std::lower_bound(objects.begin(), objects.end(), id, [](const auto& o, uint32_t n) { return o.id < n; });
    return it != objects.end() && it->id == id ? &*it : nullptr;
}

std::shared_ptr<const std::vector<UnitAbility>> capture_abilities(const sim::BattleReadView& b, const TacticalHudView& view) {
    auto out = std::make_shared<std::vector<UnitAbility>>();
    for (const uint32_t id : view.selection) {
        const HudObject* o = find_object(view.objects, id);
        if (!o || o->owner != view.local_player) continue;
        for (uint8_t type = 1; type <= tactical::abilities::kMaxAbilityType; ++type)
            if (const auto state = b.ability_display(static_cast<objects::ObjectId>(id), type))
                out->push_back({id, type, *state, std::string(state->icon), std::string(state->name), std::string(state->description)});
    }
    return out;
}

bool same_position(ui::Vec3 a, ui::Vec3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

int8_t group_for(const TacticalHudView& view, const Unit& unit) {
    if (!view.control_group) return -1;
    // #1058: a team member reads its parent's group (obj +0x331 [H]); [port] its own when only the soldiers were grouped
    // (the port's selection holds the members).
    if (unit.team) {
        const int8_t group = view.control_group(unit.team);
        if (group >= 0) return group;
    }
    return view.control_group(unit.id);
}

std::u32string name_for(const TacticalHudView& view, const Unit& unit) {
    if (unit.selected && unit.owner == view.local_player && unit.owner >= 0 && view.unit_name)
        return view.unit_name(unit.id);
    return {};
}

// HUD_GAPS §9.2 / §9.3 (cu9g): the land b_special_weapon. Ready = !controls_locked && available; not ready: dial = the
// 0x495250 cooldown fraction, a 0 shown as a full dial (§9.3 rule 4: a skirmish before its first run); ready: no dial
// [port, §9.9 item 1].
ui::HudBombingRunButton make_bombing_run_button(bool controls_locked, bool available, float fraction) {
    ui::HudBombingRunButton b;
    b.present = true;
    const bool ready = !controls_locked && available;
    b.disabled = !ready;
    if (!ready) b.dial = fraction > 0.0f ? std::min(fraction, 1.0f) : 1.0f;
    return b;
}

// ui1 t04 (HUD_GAPS §9.1) / #431 (docs/re/SPACE_SPECIAL_WEAPON_UI.md, 0x317d00 [H]): the space b_special_weapon. `icon` =
// the local player's weapon (its Special_Weapon_Index, a station 2), < 0 = none, which draws `faction_icon`. Never
// hidden; ready = readiness >= 1, allowed and controls not locked. With no weapon, not allowed or locked it is disabled
// with a full dial; a weapon at readiness 0 also shows a full dial. [L] the tooltip: the icon, or 4 when not allowed
// (retail's rule, in 0x2e32f0, is not traced for this button).
ui::HudBombingRunButton make_space_weapon_button(int32_t icon, int32_t faction_icon, bool allowed, bool controls_locked, float readiness) {
    ui::HudBombingRunButton b;
    b.present = true;
    b.icon = icon >= 0 ? icon : faction_icon;
    b.hidden = false;
    b.tooltip = allowed ? b.icon : 4;
    const bool live = icon >= 0 && allowed && !controls_locked;
    b.disabled = !(live && readiness >= 1.0f);
    if (b.disabled) b.dial = live && readiness > 0.0f ? std::min(readiness, 1.0f) : 1.0f;
    return b;
}

// [port: Gabriel] The squadron wing buttons.
void capture_wings(const sim::BattleReadView& b, const TacticalHudView& v, std::vector<ui::HudWing>& wings) {
    wings.assign(2, ui::HudWing{});
    wings[0].label = U"FIGHTERS";
    wings[0].hotkey = U"F2";
    wings[1].label = U"BOMBERS";
    wings[1].hotkey = U"F3";
    if (!v.view_active || !v.types) return;
    const objects::GameObjectTypes& types = *v.types;
    struct Squad {
        size_t wing = 0;
        uint32_t count = 0, first = 0;
    };
    std::vector<Squad> squads;
    std::vector<std::pair<uint32_t, uint32_t>> members;
    std::unordered_map<objects::ObjectId, uint32_t> squad_of;
    const objects::EnumConverter& cat = types.enums().get(objects::EnumId::GameObjectCategory);
    const uint64_t fighter = static_cast<uint64_t>(cat.lookup("Fighter").value_or(0x1));
    const uint64_t bomber = static_cast<uint64_t>(cat.lookup("Bomber").value_or(0x2));
    for (const sim::BattleReadView::IconLink& l : b.icon_links()) {
        const HudObject* o = find_object(v.objects, static_cast<uint32_t>(l.unit));
        if (!o || o->owner != v.local_player) continue;
        const auto t = static_cast<objects::TypeIndex>(o->type);
        if (t >= types.size() || !types.squadron_member(t)) continue;
        const uint64_t mask = types.get_mask(t, "CategoryMask");
        const uint8_t tw = (mask & bomber) != 0 ? 1u : (mask & fighter) != 0 ? 0u : 2u;
        if (tw > 1u) continue;
        const auto [it, fresh] = squad_of.try_emplace(l.squad, static_cast<uint32_t>(squads.size()));
        if (fresh) squads.push_back(Squad{tw, 0, 0});
        ++squads[it->second].count;
        members.emplace_back(it->second, static_cast<uint32_t>(l.unit));
    }
    std::stable_sort(members.begin(), members.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
    uint32_t at = 0;
    for (Squad& s : squads) {
        s.first = at;
        at += s.count;
    }
    for (const Squad& s : squads) {
        ui::HudWing& w = wings[s.wing];
        ++w.squadrons;
        if (w.ids.size() + s.count <= ui::OrderTranslator::kMaxSelect)
            for (uint32_t k = s.first; k < s.first + s.count; ++k) w.ids.push_back(members[k].second);
    }
    std::vector<uint32_t> sel(v.selection.begin(), v.selection.end());
    std::sort(sel.begin(), sel.end());
    for (ui::HudWing& w : wings) {
        std::sort(w.ids.begin(), w.ids.end());
        w.selected = !w.ids.empty() && std::includes(sel.begin(), sel.end(), w.ids.begin(), w.ids.end());
    }
}

size_t full_data_bytes(const FullData& f) {
    if (!f.present) return 0;
    size_t n = sizeof(FullData);
    n += f.attacks.size() * sizeof(AttackTarget);
    n += f.bribe_users.size() * sizeof(uint32_t);
    n += f.heroes.size() * sizeof(HudHero);
    n += f.sidebar_completed.size() * sizeof(int32_t);
    n += f.sidebar_building.size() * sizeof(std::pair<int32_t, float>);
    for (const ui::HudWing& w : f.wings) n += sizeof(ui::HudWing) + w.ids.size() * sizeof(uint32_t);
    for (const ui::HudFleetGroup& g : f.fleet_groups) n += sizeof(ui::HudFleetGroup) + g.members.size() * sizeof(uint32_t);
    for (const ui::HudReinforcement& r : f.reinforcements) n += sizeof(ui::HudReinforcement) + r.icon.size();
    for (const ui::HudObjective& o : f.objectives) n += sizeof(ui::HudObjective) + o.text_key.size();
    for (const ui::HudWaypointLine& w : f.waypoints) n += sizeof(ui::HudWaypointLine) + w.points.size() * sizeof(ui::Vec3);
    n += f.waypoint_units.size() * sizeof(uint32_t);
    for (const ui::HudBuildOption& o : f.build_list.options) n += sizeof(ui::HudBuildOption) + o.icon.size();
    for (const ui::HudQueueEntry& q : f.build_queue) n += sizeof(ui::HudQueueEntry) + q.icon.size();
    if (f.abilities) n += f.abilities->size() * sizeof(UnitAbility);
    return n;
}

uint64_t fnv_mix(uint64_t h, uint64_t v) {
    h ^= v;
    h *= 1099511628211ull;
    return h;
}

uint64_t fnv_float(uint64_t h, float f) {
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    return fnv_mix(h, bits);
}

uint64_t fnv_bytes(uint64_t h, std::string_view s) {
    h = fnv_mix(h, s.size());
    for (const char c : s) h = fnv_mix(h, static_cast<uint8_t>(c));
    return h;
}

}  // namespace

struct TacticalHudCopy::Data {
    Storage storage;
    std::pmr::vector<Unit> units{&storage};
    std::pmr::vector<ui::UnitIconLink> icons{&storage};
    std::pmr::vector<Order> orders{&storage};
    std::pmr::vector<uint32_t> selection{&storage};
    std::pmr::string weather{&storage};
    std::bitset<sim::kMaxPlayers> enemies;
    ui::HudOrderButtons buttons;
    uint64_t tick = 0;
    int32_t me = -1;
    bool land = false;
    FullData full;
};

TacticalHudCopy::TacticalHudCopy() = default;
TacticalHudCopy::~TacticalHudCopy() = default;
TacticalHudCopy::TacticalHudCopy(TacticalHudCopy&&) noexcept = default;
TacticalHudCopy& TacticalHudCopy::operator=(TacticalHudCopy&&) noexcept = default;
size_t TacticalHudCopy::allocated_bytes() const { return data_ ? data_->storage.bytes : 0; }
size_t TacticalHudCopy::retained_bytes() const {
    return data_ ? sizeof(Data) + data_->storage.live_bytes + full_data_bytes(data_->full) : 0;
}
uint64_t TacticalHudCopy::tick() const { return data_ ? data_->tick : 0; }

bool TacticalHudCopy::is_enemy(int32_t owner) const {
    if (!data_ || data_->me < 0 || owner < 0 || static_cast<size_t>(owner) >= data_->enemies.size()) return false;
    return data_->enemies[static_cast<size_t>(owner)];
}

uint32_t TacticalHudCopy::container_of(uint32_t id) const {
    if (!data_) return 0;
    const auto it = std::lower_bound(data_->units.begin(), data_->units.end(), id,
                                     [](const Unit& u, uint32_t k) { return u.id < k; });
    return it != data_->units.end() && it->id == id ? it->team : 0;
}

uint32_t TacticalHudCopy::contained_by(uint32_t id) const {
    if (!data_) return 0;
    const auto it = std::lower_bound(data_->units.begin(), data_->units.end(), id,
                                     [](const Unit& u, uint32_t k) { return u.id < k; });
    return it != data_->units.end() && it->id == id ? it->contained_by : 0;
}

float TacticalHudCopy::bribe_cost(uint32_t target) const {
    return data_ && data_->full.present && target != 0 && target == data_->full.bribe_target ? std::max(0.0f, data_->full.bribe_cost) : 0.0f;
}

AttackCursor attack_cursor(const sim::BattleReadView& battle, int32_t player, std::span<const uint32_t> selection, uint32_t target) {
    using tactical::combat::CanHit;
    AttackCursor cursor;
    if (!target) return cursor;
    for (const uint32_t u : selection) {
        const auto id = static_cast<objects::ObjectId>(u);
        if (battle.combat_owner(id) != player) continue;
        const CanHit hit = battle.can_hit(id, static_cast<objects::ObjectId>(target));
        if (hit == CanHit::NoTarget) continue;
        cursor.can_attack = true;
        if (hit == CanHit::Yes || hit == CanHit::LineBlocked || battle.has_movement(id)) {
            cursor.in_range = true;
            break;
        }
    }
    return cursor;
}

AttackCursor TacticalHudCopy::attack_cursor(std::span<const uint32_t> selection, uint32_t target) const {
    if (!has_full_data() || !std::ranges::equal(data_->selection, selection)) return {};
    const auto& targets = data_->full.attacks;
    const auto it = std::ranges::lower_bound(targets, target, {}, &AttackTarget::id);
    return it != targets.end() && it->id == target ? it->cursor : AttackCursor{};
}

bool HudControlGroups::empty() const {
    return std::ranges::all_of(groups_, [](auto ids) { return ids.empty(); });
}

int8_t HudControlGroups::operator()(uint32_t id) const {
    for (const uint8_t key : std::array<uint8_t, 10>{1, 2, 3, 4, 5, 6, 7, 8, 9, 0}) {
        const auto ids = groups_[key];
        if (!ids.empty() && std::binary_search(ids.begin(), ids.end(), static_cast<objects::ObjectId>(id)))
            return static_cast<int8_t>(key);
    }
    return -1;
}

bool HudFocusChannel::set(HudFocus focus) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (focus == focus_) return false;
    focus_ = std::move(focus);
    return true;
}

HudFocus HudFocusChannel::focus() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return focus_;
}

void HudFocusChannel::post(std::shared_ptr<const TacticalHudCopy> copy) {
    std::lock_guard<std::mutex> lock(mutex_);
    copy_ = std::move(copy);
}

std::shared_ptr<const TacticalHudCopy> HudFocusChannel::newest(std::shared_ptr<const TacticalHudCopy> published) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return published && copy_ && copy_->tick() == published->tick() ? copy_ : published;
}

std::span<const AutofireCandidate> TacticalHudCopy::autofire() const {
    if (!data_ || !data_->full.present) return {};
    return data_->full.autofire;
}

bool TacticalHudCopy::fleet_groups_on() const { return data_ && data_->full.present && data_->full.fleet_groups_on; }

std::span<const ui::HudFleetGroup> TacticalHudCopy::fleet_groups() const {
    if (!data_ || !data_->full.present) return {};
    return data_->full.fleet_groups;
}

std::span<const HudHero> TacticalHudCopy::heroes() const {
    if (!data_ || !data_->full.present) return {};
    return data_->full.heroes;
}

std::span<const ui::UnitIconLink> TacticalHudCopy::icon_links() const {
    if (!data_) return {};
    return data_->icons;
}

TacticalHudMeta TacticalHudCopy::meta() const {
    if (!data_) return {};
    TacticalHudMeta m = data_->full.meta;
    if (!data_->full.present) m.controls_locked = data_->buttons.controls_locked;
    return m;
}

bool TacticalHudCopy::has_full_data() const { return data_ && data_->full.present; }

uint64_t TacticalHudCopy::digest() const {
    uint64_t h = 14695981039346656037ull;
    if (!data_) return h;
    const Data& d = *data_;
    h = fnv_mix(h, d.tick);
    h = fnv_mix(h, static_cast<uint64_t>(static_cast<int64_t>(d.me)));
    h = fnv_mix(h, d.land ? 1ull : 0ull);
    for (size_t i = 0; i < d.enemies.size(); ++i)
        if (d.enemies[i]) h = fnv_mix(h, i + 1);
    h = fnv_mix(h, (d.buttons.can_attack ? 1ull : 0ull) | (d.buttons.can_move ? 2ull : 0ull) |
                       (d.buttons.controls_locked ? 4ull : 0ull));
    h = fnv_bytes(h, std::string_view(d.weather.data(), d.weather.size()));
    h = fnv_mix(h, d.units.size());
    for (const Unit& u : d.units) {
        h = fnv_mix(h, u.id);
        h = fnv_mix(h, u.type);
        h = fnv_mix(h, static_cast<uint64_t>(static_cast<int64_t>(u.owner)));
        h = fnv_mix(h, u.team);
        h = fnv_mix(h, u.contained_by);
        h = fnv_float(h, u.health);
        h = fnv_float(h, u.shield);
        const uint64_t flags = (u.selected ? 1ull : 0ull) | (u.shield_on ? 2ull : 0ull) |
                               (u.contained ? 4ull : 0ull) | (u.background ? 8ull : 0ull) |
                               (u.jammed ? 16ull : 0ull) | (u.stealth ? 32ull : 0ull) |
                               (u.fog ? 64ull : 0ull) | (u.ghost ? 128ull : 0ull) |
                               (static_cast<uint64_t>(static_cast<uint8_t>(u.group)) << 8);
        h = fnv_mix(h, flags);
    }
    h = fnv_mix(h, d.icons.size());
    for (const ui::UnitIconLink& ic : d.icons) {
        h = fnv_mix(h, ic.unit);
        h = fnv_mix(h, ic.squad);
    }
    h = fnv_mix(h, d.orders.size());
    if (d.full.present) {
        const FullData& f = d.full;
        h = fnv_mix(h, static_cast<uint64_t>(f.credits));
        h = fnv_mix(h, static_cast<uint64_t>(static_cast<int64_t>(f.tech)));
        h = fnv_mix(h, static_cast<uint64_t>(static_cast<int64_t>(f.pop)));
        h = fnv_mix(h, static_cast<uint64_t>(static_cast<int64_t>(f.pop_cap)));
        h = fnv_mix(h, f.cohesion_tight ? 1ull : 0ull);
        h = fnv_mix(h, static_cast<uint64_t>(f.bombing_run.icon));
        h = fnv_mix(h, f.bombing_run.disabled ? 1ull : 0ull);
        h = fnv_float(h, f.bombing_run.dial);
        h = fnv_mix(h, (f.command_buttons.retreat_enabled ? 1ull : 0ull) |
                           (f.command_buttons.reinforce_enabled ? 2ull : 0ull) |
                           (static_cast<uint64_t>(f.command_buttons.reinforce_count) << 8));
        h = fnv_mix(h, f.wings.size());
        for (const ui::HudWing& w : f.wings) {
            h = fnv_mix(h, w.squadrons);
            h = fnv_mix(h, w.ids.size());
        }
        h = fnv_mix(h, f.heroes.size());
        for (const HudHero& hero : f.heroes) {
            h = fnv_mix(h, hero.object);
            h = fnv_mix(h, hero.type);
            h = fnv_float(h, hero.health);
        }
        h = fnv_mix(h, f.reinforcements.size());
        for (const ui::HudReinforcement& r : f.reinforcements) {
            h = fnv_mix(h, r.unit);
            h = fnv_mix(h, r.count);
            h = fnv_mix(h, r.available ? 1ull : 0ull);
        }
        h = fnv_mix(h, f.objectives.size());
        h = fnv_mix(h, (f.meta.paused ? 1ull : 0ull) | (f.meta.fast_forward ? 2ull : 0ull) |
                           (f.meta.end_hold_active ? 4ull : 0ull));
    }
    return h;
}

std::shared_ptr<const TacticalHudCopy> TacticalHudCopy::clone_immutable() const {
    auto out = std::make_shared<TacticalHudCopy>();
    if (!data_) return out;
    out->data_ = std::make_unique<Data>();
    Data& dst = *out->data_;
    const Data& src = *data_;
    dst.storage.bytes += sizeof(Data);
    dst.tick = src.tick;
    dst.me = src.me;
    dst.land = src.land;
    dst.enemies = src.enemies;
    dst.buttons = src.buttons;
    dst.weather.assign(src.weather.data(), src.weather.size());
    dst.selection.assign(src.selection.begin(), src.selection.end());
    dst.icons.assign(src.icons.begin(), src.icons.end());
    dst.orders.assign(src.orders.begin(), src.orders.end());
    dst.units.reserve(src.units.size());
    for (const Unit& u : src.units) {
        Unit& c = dst.units.emplace_back(&dst.storage);
        c.id = u.id;
        c.type = u.type;
        c.owner = u.owner;
        c.team = u.team;
        c.team_type = u.team_type;
        c.surface = u.surface;
        c.contained_by = u.contained_by;
        c.position = u.position;
        c.team_position = u.team_position;
        c.health = u.health;
        c.shield = u.shield;
        c.accuracy = u.accuracy;
        c.sight = u.sight;
        c.selected = u.selected;
        c.hovered = u.hovered;
        c.shield_on = u.shield_on;
        c.contained = u.contained;
        c.background = u.background;
        c.jammed = u.jammed;
        c.stealth = u.stealth;
        c.script = u.script;
        c.fog = u.fog;
        c.ghost = u.ghost;
        c.bribed = u.bribed;
        c.bomb = u.bomb;
        c.garrison = u.garrison;
        c.keep = u.keep;
        c.group = u.group;
        c.slots = u.slots;
        c.used = u.used;
        c.galactic_unit = u.galactic_unit;
        c.name.assign(u.name.data(), u.name.size());
        c.surface_icon.assign(u.surface_icon.data(), u.surface_icon.size());
        c.ability[0].assign(u.ability[0].data(), u.ability[0].size());
        c.ability[1].assign(u.ability[1].data(), u.ability[1].size());
    }
    dst.full = src.full;
    return out;
}

bool TacticalHudCopy::capture(uint64_t tick, const sim::BattleReadView& b, const objects::ObjectStore* store,
                              const TacticalHudView& view, std::span<const ui::HudUnit> drawn) {
    return capture(tick, b, store, view, drawn, nullptr);
}

bool TacticalHudCopy::capture(uint64_t tick, const sim::BattleReadView& b, const objects::ObjectStore* store,
                              const TacticalHudView& source, std::span<const ui::HudUnit> drawn,
                              const TacticalHudExtra* extra) {
    // A story reward locks the displayed controls independently of the script lock in the published session facts.
    std::optional<TacticalHudView> locked;
    if (extra && extra->reward_locked) locked.emplace(source).controls_locked = true;
    const TacticalHudView& view = locked ? *locked : source;
    if (!data_) {
        data_ = std::make_unique<Data>();
        data_->storage.bytes += sizeof(Data);
    } else {
        data_->storage.bytes = 0;
        // Local input and the displayed units can change while the simulation is paused.
        const bool same_extra = !extra ? !data_->full.present
                                       : (data_->full.present &&
                                          data_->full.show_path_lines == view.show_path_lines &&
                                          data_->full.capture_attack_cursors == extra->capture_attack_cursors &&
                                          data_->full.bribe_target == extra->bribe_target &&
                                          std::ranges::equal(data_->full.bribe_users, extra->bribe_users) &&
                                          data_->full.meta.controls_locked == source.controls_locked &&
                                          data_->full.meta.paused == extra->paused &&
                                          data_->full.meta.tutorial_player == extra->tutorial_player &&
                                          data_->full.meta.fast_forward == extra->fast_forward &&
                                          data_->full.meta.end_hold_active == extra->end_hold_active &&
                                          data_->full.meta.end_hold_frames_left == extra->end_hold_frames_left);
        if (same_extra && data_->tick == tick && data_->me == view.local_player && data_->land == !view.space &&
            data_->buttons.controls_locked == view.controls_locked && std::ranges::equal(data_->selection, view.selection) &&
            std::ranges::equal(data_->units, drawn, [&view](const Unit& x, const ui::HudUnit& u) {
                return x.id == u.id && x.type == u.type && x.owner == u.owner && x.health == u.health &&
                       x.selected == u.selected && x.hovered == u.hovered && same_position(x.position, u.position) &&
                       x.contained == u.contained && x.background == u.background && x.shield_on == u.shield_on &&
                       x.jammed == u.jammed && x.stealth == u.stealthed && x.script == u.script_hidden &&
                       x.fog == u.fog_hidden && x.ghost == u.fog_ghost && x.group == group_for(view, x) &&
                       std::u32string_view(x.name) == name_for(view, x);
            })) return false;
    }
    Data& d = *data_;
    d.tick = tick;
    d.land = !view.space;
    d.me = view.local_player;
    d.selection.assign(view.selection.begin(), view.selection.end());
    // #536: hostile by the battle's diplomacy (CombatSystem::is_enemy), as retail's allied test for the overhead record
    // (0x39a2c0 -> 0x2823e0, relation 0): an ally's units are not hostile, nor is a neutral owner (< 0).
    for (size_t i = 0; i < d.enemies.size(); ++i)
        d.enemies[i] = d.me >= 0 && static_cast<int32_t>(i) != d.me && b.is_enemy(d.me, static_cast<int32_t>(i));
    d.icons.clear();
    const auto links = b.icon_links();
    d.icons.reserve(links.size());
    for (const auto& link : links) d.icons.push_back({static_cast<uint32_t>(link.unit), static_cast<uint32_t>(link.squad)});
    sim::BattleReadView::SidebarFeed sidebar;
    b.sidebar_feed(d.me, sidebar);
    d.weather = sidebar.weather_icon;
    // Keep text capacity in each slot. The next drawn unit at this index may have a different id.
    while (d.units.size() > drawn.size()) d.units.pop_back();
    d.units.reserve(drawn.size());
    for (size_t index = 0; index < drawn.size(); ++index) {
        const auto& u = drawn[index];
        auto& x = index < d.units.size() ? d.units[index] : d.units.emplace_back(&d.storage);
        x.id = u.id;
        x.type = u.type;
        x.owner = u.owner;
        x.health = u.health;
        x.position = u.position;
        x.selected = u.selected;
        x.hovered = u.hovered;
        x.contained = u.contained;
        x.background = u.background;
        x.jammed = u.jammed;
        x.stealth = u.stealthed;
        x.script = u.script_hidden;
        x.fog = u.fog_hidden;
        x.ghost = u.fog_ghost;
        const auto id = static_cast<objects::ObjectId>(x.id);
        x.shield_on = u.shield_on;
        x.contained_by = 0u;
        if (u.contained) {
            const auto holder = b.contained_by(id);
            if (holder > 0 && holder != objects::kNoObjectId) x.contained_by = static_cast<uint32_t>(holder);
        }
        x.name = name_for(view, x);
        x.galactic_unit = x.selected && x.owner == d.me && view.unit_name ? b.galactic_unit(id) : objects::kNoObjectId;
        // #1081: a member's TEAM container, from the store (it has no model, so no snapshot record): WorldHud draws the
        // squad's one selection blob from it. #1057: every member, selected or not, so the squad's one status record has
        // all its members' health.
        x.team = x.team_type = 0;
        x.team_position = {};
        if (store && !u.contained) {
            const auto parent = b.container_of(id);
            if (parent > 0 && parent != objects::kNoObjectId) {
                const auto h = store->find(parent);
                if (store->exists(h)) {
                    x.team = static_cast<uint32_t>(parent);
                    x.team_type = store->type(h);
                    const auto p = store->position(h);
                    x.team_position = {p.x, p.y, p.z};
                }
            }
        }
        x.group = group_for(view, x);
        const bool status_shown = x.selected || x.hovered;
        // The full copy may be drawn with a newer selection or hover than it was captured with: keep every unit's values.
        if (!status_shown && !extra) continue;
        // #1121 (the record's shield slot, 0x2ddac0 / 0x3976f0 [H]): shield / max shield over the health bar; an object
        // without shields keeps no shield bar. [port] Shielded_Only_When_Deployed not read.
        x.shield = -1;
        if (b.has_combat_unit(id)) {
            const auto di = b.combat_desc_index(id);
            const auto& desc = b.combat_data().units;
            if (di < desc.size() && desc[di].shield_points > 0) x.shield = b.shield_fraction(id);
        }
        if (!status_shown) continue;
        // #475: the overhead status icons; #476: st_ability_icon, the active abilities of slots 0 / 1.
        const auto status = b.unit_hud_status(id);
        x.bribed = status.bribed;
        x.bomb = status.bombs > 0;
        x.garrison = status.garrison_flag;
        x.slots = static_cast<uint8_t>(std::clamp(status.garrison_slots, 0, 255));
        x.used = static_cast<uint8_t>(std::clamp(status.garrison_used, 0, 255));
        x.accuracy = status.weather_accuracy;
        x.sight = status.weather_sight;
        x.surface = status.surface;
        x.keep = status.surface_icon_keep;
        x.surface_icon = status.surface_icon;
#ifdef ALAMO_UI_HAVE_ABILITIES
        std::string icons[2];
        ui::overhead_ability_icons([&b](int32_t unit, uint8_t type) { return b.ability_display(unit, type); }, x.id, icons);
        for (size_t i = 0; i < 2; ++i) x.ability[i] = icons[i];
#endif
    }
    d.buttons = {};
    d.buttons.controls_locked = view.controls_locked;
    for (const uint32_t id : d.selection) {
        const auto* o = find_object(view.objects, id);
        if (!o || view.controls_locked || d.me < 0 || o->owner != d.me) continue;
        const auto oid = static_cast<objects::ObjectId>(id);
        d.buttons.can_attack |= b.can_attack(oid);
        d.buttons.can_move |= b.has_movement(oid);
    }
    d.orders.clear();
    const std::vector<uint32_t> marked = queue_marker_units(b, view.selection);
    for (const uint32_t id : marked) {
        const auto* o = find_object(view.objects, id);
        if (!o) continue;
        const auto oid = static_cast<objects::ObjectId>(id);
        for (const auto& order : b.queued_orders(oid)) {
            using Kind = sim::BattleReadView::QueuedOrder::Kind;
            using Step = ui::HudQueuedStep;
            Order entry{id, 0, {o->position.x, o->position.y, o->position.z}, {}};
            auto& step = entry.step;
            if (order.kind == Kind::Move) step.point = {order.x, order.y, o->position.z};
            else {
                step.kind = order.kind == Kind::Attack ? Step::Kind::Attack :
                            order.kind == Kind::Ability ? Step::Kind::Ability : Step::Kind::Other;
                const auto* target = find_object(view.objects, static_cast<uint32_t>(order.target));
                step.has_point = target != nullptr;
                if (target) {
                    entry.target = target->id;
                    step.point = {target->position.x, target->position.y, target->position.z};
                }
            }
            d.orders.push_back(entry);
        }
    }
    if (!extra) {
        d.full.present = false;
        return true;
    }

    FullData& f = d.full;
    f.present = true;
    f.show_path_lines = view.show_path_lines;
    f.meta.paused = extra->paused;
    f.meta.fast_forward = extra->fast_forward;
    f.meta.controls_locked = source.controls_locked;
    f.meta.presentation_cinematic = extra->presentation_cinematic;
    f.meta.tutorial_player = extra->tutorial_player;
    f.meta.end_hold_active = extra->end_hold_active;
    f.meta.end_hold_frames_left = extra->end_hold_frames_left;
    f.meta.weapons = extra->weapons;
    f.autofire.assign(extra->autofire.begin(), extra->autofire.end());

    f.has_galaxy_stats = extra->galaxy != nullptr && d.me >= 0 &&
                         static_cast<size_t>(d.me) < extra->galaxy->players().size();
    if (f.has_galaxy_stats) {
        f.credits = static_cast<int64_t>(extra->galaxy->credits(d.me));
        f.tech = tactical_tech_shown(extra->galaxy->players()[static_cast<size_t>(d.me)].tech_level, view.space, view.standalone);
        f.pop = static_cast<int32_t>(std::lround(b.population_used(d.me)));
        f.has_cohesion = view.space;
        if (view.space) f.cohesion_tight = b.fleet_cohesion(static_cast<uint8_t>(d.me));
        const float cap = b.population_cap(d.me);
        f.pop_cap = cap >= 0.0f ? static_cast<int32_t>(std::lround(cap)) : -1;
    } else {
        f.credits = 0;
        f.tech = -1;
        f.pop = 0;
        f.pop_cap = -1;
        f.has_cohesion = false;
        f.cohesion_tight = false;
    }
    f.garrison_respawn = b.garrison_respawn(d.me);
    f.sidebar_completed.assign(sidebar.completed.begin(), sidebar.completed.end());
    f.sidebar_building.clear();
    f.sidebar_building.reserve(sidebar.building.size());
    for (const auto& [t, p] : sidebar.building) f.sidebar_building.emplace_back(static_cast<int32_t>(t), p);
    f.sidebar_interdicted = sidebar.interdicted;

    if (!view.space) {
        f.bombing_run = make_bombing_run_button(view.controls_locked, b.bombing_run_available(d.me),
                                                b.bombing_run_cooldown_fraction(d.me));
    } else {
        f.bombing_run = make_space_weapon_button(view.space_weapon_icon, view.faction_icon,
                                                 b.special_weapons_allowed(d.me), view.controls_locked,
                                                 view.space_weapon_ready);
    }
    // #717 (0x314360): pb_switch is always driven in a battle; space hides it; ready needs it shown.
    f.bombard = {};
    f.bombard.present = true;
    f.bombard.shown = !view.space && b.bombardment_shown(d.me);
    f.bombard.ready = f.bombard.shown && b.bombardment_available(d.me);
    f.bombard.recharge = b.bombardment_recharge(d.me);

    // #718 (0x31acd0): deathstar_switch - space, the HUD's Empire, the battle's first TSW (any owner); ready = state 4.
    const objects::ObjectId tsw = b.first_tsw();
    f.tsw = {};
    f.tsw.present = true;
    f.tsw.shown = view.space && view.faction_icon == 1 && tsw != objects::kNoObjectId;
    f.tsw.ready = f.tsw.shown && b.tsw_state(tsw) == tactical::abilities::kTswReady;

    ui::HudCommandButtons& c = f.command_buttons;
    c = {};
    c.present = true;
    c.controls_locked = view.controls_locked;
    fill_retreat_button(b, d.me, view.standalone, c);
    for (const sim::BattleReadView::Reserve& r : b.reserves(d.me)) {
        ++c.reinforce_count;
        if (!view.controls_locked && b.reinforce_block(d.me, r.galactic_id) == commands::RejectReason::None)
            c.reinforce_enabled = true;
    }
    const float cap = b.population_cap(d.me);
    if (cap >= 0.0f) {
        c.pop_used = static_cast<int32_t>(std::lround(b.population_used(d.me)));
        c.pop_cap = static_cast<int32_t>(std::lround(cap));
    }

    capture_wings(b, view, f.wings);
    f.heroes.clear();
    if (store) f.heroes = tactical_heroes(b, *store, d.me, view.hud_types, extra->galaxy);
    f.fleet_groups.clear();
    f.fleet_groups_on = view.fleet_groups_option && b.fleet_groups_enabled();
    if (f.fleet_groups_on) {
        for (const sim::FleetGroup& fg : b.fleet_groups()) {
            if (static_cast<int32_t>(fg.owner) != d.me) continue;
            ui::HudFleetGroup h;
            h.id = fg.id;
            h.name = ui::utf8_to_utf32(fg.name);
            h.locked = fg.locked;
            for (const sim::FleetMember& m : fg.members) h.members.push_back(static_cast<uint32_t>(m.id));
            f.fleet_groups.push_back(std::move(h));
        }
    }
    f.reinforcements = reinforcement_pad(b, view, view.hud_types);
    f.objectives.assign(extra->objectives.begin(), extra->objectives.end());

    // [port] A plain move draws no line (playtest video R1: with a whole fleet selected, one 3 px dotted line per fighter
    // covered the battle and read as laser fire); the original's waypoint line belongs to the Alt-queued path
    // (legacy docs/re/UI.md 1.5): the unit, its goal, then the queued move points, at the unit's height.
    // [port: Gabriel, 2026-11-13] With Camera and Controls > Show Unit Path Lines on, every moving unit of the local
    // player, selected or not, gets a thin solid line along its planned path (land: at terrain height; space: the flown
    // curve; no path yet: straight to the goal), then its queued move points. One line per squadron / company: only the
    // unit standing for its marker (icon_links, unit == squad).
    f.waypoints.clear();
    f.waypoint_units.clear();
    const auto add_line = [&f](uint32_t unit, ui::HudWaypointLine line) {
        f.waypoints.push_back(std::move(line));
        f.waypoint_units.push_back(unit);
    };
    std::vector<uint32_t> line_units;
    if (view.show_path_lines) {
        for (const sim::BattleReadView::IconLink& k : links)
            if (k.unit == k.squad) line_units.push_back(static_cast<uint32_t>(k.unit));
    } else {
        line_units = marked;
    }
    const terrain::MapData* ground = !view.space ? view.ground : nullptr;
    for (const uint32_t id : line_units) {
        const auto oid = static_cast<objects::ObjectId>(id);
        const HudObject* o = find_object(view.objects, id);
        if (!o || o->owner != d.me) continue;
        const auto movement = b.movement(oid);
        if (!movement || !movement->has_goal || movement->arrived) continue;
        const auto& mv = *movement;
        ui::HudWaypointLine l;
        const ui::Vec3 here{o->position.x, o->position.y, o->position.z};
        if (view.show_path_lines) {
            auto at = [&](float x, float y) {
                return ui::Vec3{x, y, ground ? ground->terrain.sample_height(x, y) + 1.0f : o->position.z};
            };
            std::vector<ui::Vec3> path;
            for (const tactical::movement::V2 p : b.land_path(oid)) path.push_back(at(p.x, p.y));
            if (path.empty())
                for (const tactical::movement::V2 p : tactical::movement::sample_space_path(b.space_path(oid), 40.0f))
                    path.push_back(at(p.x, p.y));
            l.points = ui::remaining_route(here, path, at(mv.goal.x, mv.goal.y));
            l.color = mv.atk_target >= 0 ? ui::kPathLineAttack : ui::kPathLineMove;
            l.width_px = ui::kPathLineWidthPx;
            for (const sim::BattleReadView::QueuedOrder& e : b.queued_orders(oid)) {
                if (e.kind != sim::BattleReadView::QueuedOrder::Kind::Move) continue;
                const ui::Vec3 p = at(e.x, e.y);
                if (p.x != l.points.back().x || p.y != l.points.back().y) l.points.push_back(p);
            }
            if (l.points.size() > 1) add_line(id, std::move(l));
            continue;
        }
        // #727 0x3e240 [H]: on land the reader dashes this line.
        l.points.push_back(here);
        l.points.push_back({mv.goal.x, mv.goal.y, o->position.z});
        for (const sim::BattleReadView::QueuedOrder& e : b.queued_orders(oid)) {
            if (e.kind != sim::BattleReadView::QueuedOrder::Kind::Move) continue;
            const ui::Vec3 p{e.x, e.y, o->position.z};
            if (p.x != l.points.back().x || p.y != l.points.back().y) l.points.push_back(p);
        }
        if (l.points.size() > 2) add_line(id, std::move(l));
    }

    f.build_list = {};
    if (store && b.production_enabled()) f.build_list = tactical_build_list(b, *store, view);
    f.build_queue = tactical_build_queue(b, d.me, view.hud_types);
    f.abilities = capture_abilities(b, view);
    // #2403: publish one result per enemy for this selection. A new hover must work before the next owner refresh.
    f.capture_attack_cursors = extra->capture_attack_cursors;
    f.attacks.clear();
    if (f.capture_attack_cursors && !d.selection.empty()) {
        f.attacks.reserve(view.objects.size());
        for (const auto& o : view.objects)
            if (is_enemy(o.owner)) f.attacks.push_back({o.id, game::attack_cursor(b, d.me, d.selection, o.id)});
    }
    f.bribe_target = extra->bribe_target;
    f.bribe_users.assign(extra->bribe_users.begin(), extra->bribe_users.end());
    f.bribe_cost = f.bribe_target ? b.bribe_cost(f.bribe_users, static_cast<objects::ObjectId>(f.bribe_target)) : 0.0f;
    return true;
}

void TacticalHudReader::fill(const TacticalHudCopy& copy, const ui::HudConstants& constants, ui::TacticalHudFrame& frame) {
    units.clear();
    if (!copy.data_) return;
    const auto& d = *copy.data_;
    units.reserve(d.units.size());
    for (const auto& x : d.units) {
        auto& u = units.emplace_back();
        u.id = x.id;
        u.type = x.type;
        u.owner = x.owner;
        u.health = x.health;
        u.position = x.position;
        u.selected = x.selected;
        u.hovered = x.hovered;
        u.contained = x.contained;
        u.background = x.background;
        u.jammed = x.jammed;
        u.stealthed = x.stealth;
        u.script_hidden = x.script;
        u.fog_hidden = x.fog;
        u.fog_ghost = x.ghost;
    }
    fill_full(copy, constants, {}, units, frame);
}

void TacticalHudReader::fill_full(const TacticalHudCopy& copy, const ui::HudConstants& constants,
                                  const TacticalHudStaticInfo& info, std::span<ui::HudUnit> live_units,
                                  ui::TacticalHudFrame& frame) {
    if (!copy.data_) return;
    const auto& d = *copy.data_;
    frame.world.local_player = d.me;
    frame.world.land = d.land;
    frame.world.interface_hidden = info.interface_hidden;
    frame.world.health_bar_spacing_px = constants.health_bar_spacing;
    frame.world.team_healthbar_offset = constants.team_healthbar_offset;
    frame.world.hostile = {};
    if (d.me >= 0) {
        frame.world.hostile = [enemies = d.enemies](int32_t owner) {
            return owner >= 0 && static_cast<size_t>(owner) < enemies.size() && enemies[static_cast<size_t>(owner)];
        };
    }
    // #731 0x3c1f90 / 0x3c19c0 [H]: the selection and highlight blobs take the owner faction's Selection_Blob_RGBA (FoC
    // 0,255,0,255; Hutts 255,128,0,255). Retail's network-game player colour branch (0x28af60) does not apply here.
    if (!info.selection_colors.empty()) {
        selection_colors_.assign(info.selection_colors.begin(), info.selection_colors.end());
        frame.world.selection_color = [colors = &selection_colors_](int32_t owner) {
            if (owner < 0 || static_cast<size_t>(owner) >= colors->size()) return ui::Rgba8{255, 255, 255, 255};
            return (*colors)[static_cast<size_t>(owner)];
        };
    }
    if (!info.space_selection_blobs.empty() || !info.land_selection_blobs.empty()) {
        space_blobs_.assign(info.space_selection_blobs.begin(), info.space_selection_blobs.end());
        land_blobs_.assign(info.land_selection_blobs.begin(), info.land_selection_blobs.end());
        land_garrison_blobs_.assign(info.land_garrison_selection_blobs.begin(), info.land_garrison_selection_blobs.end());
        frame.world.selection_material = [this](int32_t owner, bool land, bool, bool garrison) -> std::string {
            if (owner < 0) return {};
            const auto idx = static_cast<size_t>(owner);
            // #1081 0x33e4d0 [H]: a flagged land object takes the garrison material (FoC Selection_Garrison_Land: the band
            // without the outer arcs); space ignores the flag (0x33e6f0).
            if (land && garrison) return idx < land_garrison_blobs_.size() ? land_garrison_blobs_[idx] : std::string();
            const auto& table = land ? land_blobs_ : space_blobs_;
            return idx < table.size() ? table[idx] : std::string();
        };
    }

    // Merge published unit metadata onto main-interpolated live_units (both ascending by id).
    size_t k = 0;
    for (ui::HudUnit& u : live_units) {
        while (k < d.units.size() && d.units[k].id < u.id) ++k;
        if (k >= d.units.size() || d.units[k].id != u.id) continue;
        const Unit& x = d.units[k];
        u.shield_on = x.shield_on;
        u.team = x.team;
        u.team_type = x.team_type;
        u.team_position = x.team_position;
        u.control_group = x.group;
        u.name = x.name;
        if (x.galactic_unit != objects::kNoObjectId && info.pending_name)
            if (const auto pending = info.pending_name(static_cast<uint32_t>(x.galactic_unit))) u.name = ui::utf8_to_utf32(*pending);
        if (!u.selected && !u.hovered) continue;
        u.shield = x.shield;
        u.bribed = x.bribed;
        u.bomb = x.bomb;
        u.garrison_flag = x.garrison;
        u.garrison_slots = x.slots;
        u.garrison_used = x.used;
        u.weather_icon = ui::weather_status_icon(d.weather, x.accuracy, x.sight, constants.min_accuracy_for_icon,
                                                 constants.min_sight_range_for_icon);
        // #296 surface_mod_icon (0x5ee820 writes the string on a surface change, 0x31de70 shows it [H]): the step applies
        // when the surface under the unit differs from the one last seen; first seen, the previous string is "". [port] a
        // unit is followed only while it has the status record; a change in between is applied when it is next shown.
        if (!x.surface) surfaces_.erase(u.id);
        else {
            auto& [surface, icon] = surfaces_[u.id];
            if (surface != x.surface && !x.keep) icon = x.surface_icon;
            surface = x.surface;
            u.surface_icon = icon;
        }
        for (size_t i = 0; i < 2; ++i) u.ability_icon[i] = x.ability[i];
    }
    ui::assign_unit_icons(live_units, d.icons);

    frame.order_buttons = d.buttons;
    // The copy has its tick's positions; markers and lines meet the objects where this frame draws them.
    const auto drawn_at = [live_units](uint32_t id) -> const ui::Vec3* {
        const auto it = std::ranges::lower_bound(live_units, id, {}, &ui::HudUnit::id);
        return id != 0 && it != live_units.end() && it->id == id ? &it->position : nullptr;
    };
    queues_.clear();
    for (const auto& entry : d.orders) {
        if (queues_.empty() || queues_.back().unit != entry.unit) queues_.push_back({entry.unit, entry.start, {}});
        queues_.back().steps.push_back(entry.step);
        if (const ui::Vec3* p = drawn_at(entry.target)) queues_.back().steps.back().point = *p;
    }
    for (ui::HudOrderQueue& q : queues_)
        if (const ui::Vec3* p = drawn_at(q.unit)) q.position = *p;
    frame.order_queues = queues_;
    frame.icons_per_column = constants.icons_per_column;

    if (!d.full.present) return;
    const FullData& f = d.full;
    if (f.has_galaxy_stats) {
        frame.credits = f.credits;
        frame.tech = f.tech;
        frame.pop = f.pop;
        frame.pop_cap = f.pop_cap;
        if (f.has_cohesion) frame.cohesion_text = f.cohesion_tight ? U"Fleet cohesion: Tight (O)" : U"Fleet cohesion: Loose (O)";
    }
    frame.garrison_respawn = f.garrison_respawn;
    sidebar_.completed = f.sidebar_completed;
    sidebar_.building.clear();
    sidebar_.building.reserve(f.sidebar_building.size());
    for (const auto& [t, p] : f.sidebar_building) sidebar_.building.push_back({t, p});
    sidebar_.weather_icon.assign(d.weather.data(), d.weather.size());
    sidebar_.interdicted = f.sidebar_interdicted;
    const objects::GameObjectTypes* st = info.types;
    const std::span<const ui::HudTypeInfo> ht = info.hud_types;
    sidebar_.type = [st, ht](int32_t t) {
        ui::SidebarType o;
        if (!st || t < 0 || static_cast<size_t>(t) >= st->size()) return o;
        const auto ti = static_cast<objects::TypeIndex>(t);
        o.tray = st->get_bool(ti, objects::tags::Show_In_Sidebar_Tray);
        const auto level = [st, ti](const auto& tag) {
            const objects::TypeIndex x = st->resolve_name(ascii_trim(st->get_string(ti, tag)));
            return x == objects::kNone ? -1 : static_cast<int32_t>(x);
        };
        o.previous = level(objects::tags::Previous_Upgrade_Level_Type);
        o.next = level(objects::tags::Next_Upgrade_Level_Type);
        o.icon = ti < ht.size() ? ht[ti].icon_name : std::string();
        return o;
    };
    frame.sidebar = &sidebar_;

    waypoints_ = f.waypoints;
    for (size_t i = 0; i < waypoints_.size(); ++i)
        if (const ui::Vec3* p = drawn_at(f.waypoint_units[i])) waypoints_[i].points.front() = *p;
    if (d.land) {
        for (ui::HudWaypointLine& l : waypoints_) {
            if (l.width_px > 0.0f) continue;
            // #727 0x3e240 [H]: dashes in world units, scrolling by DashVelocity a frame. [port] (tier 1, presentation:
            // docs/SIMULATION.md "Parity tiers"): a frame is 1/30 s of wall time.
            l.dash_world = constants.waypoint_dash_length;
            l.gap_world = constants.waypoint_gap_length;
            if (const double period = ui::waypoint_dash_period(l.dash_world, l.gap_world); period > 0.0)
                l.phase_world = static_cast<float>(
                    std::fmod(frame.time * 30.0 * static_cast<double>(constants.waypoint_dash_velocity), period));
        }
    }
    frame.waypoints = waypoints_;

    frame.bombing_run = f.bombing_run;
    frame.bombard = f.bombard;
    frame.tsw = f.tsw;
    frame.tsw.pressed = info.tsw_pressed;
    frame.command_buttons = f.command_buttons;
    frame.command_buttons.reinforce_selected = info.reinforce_selected;
    frame.command_buttons.beacon_enabled = info.beacon_ready && info.standalone;  // #2180 (0x312570, 0x28afb0 [H]): only in skirmish
    frame.command_buttons.beacon_selected = info.beacon_selected;
    frame.command_buttons.movie_mode = info.movie_mode;
    frame.command_buttons.story_enabled = !f.objectives.empty();

    wings_ = f.wings;
    frame.wings = wings_;
    frame.fleet_groups_on = f.fleet_groups_on;
    fleet_groups_ = f.fleet_groups;
    frame.fleet_groups = fleet_groups_;

    frame.providers.reinforcements = [reinf = f.reinforcements](std::vector<ui::HudReinforcement>& out) { out = reinf; };

    build_list_ = f.build_list;
    // The copy can be a few frames older than the selection on the screen (HudFocusChannel).
    if (std::ranges::any_of(live_units, [&](const ui::HudUnit& u) { return u.id == build_list_.builder && !u.selected; })) build_list_ = {};
    buy_bar_behind_camera_ = !show_build_list(build_list_, frame);
    frame.providers.build_queue = [q = f.build_queue](std::vector<ui::HudQueueEntry>& out) { out = q; };
#ifdef ALAMO_UI_HAVE_ABILITIES
    frame.providers.abilities = [all = f.abilities](const ui::SelectedGroup& group, std::vector<ui::HudAbility>& out) {
        const auto query = [&all](int32_t unit, uint8_t type) -> std::optional<tactical::abilities::AbilityDisplay> {
            const auto key = std::pair(static_cast<uint32_t>(unit), type);
            const auto it = std::ranges::lower_bound(*all, key, {}, [](const UnitAbility& a) { return std::pair(a.unit, a.type); });
            if (it == all->end() || it->unit != key.first || it->type != type) return std::nullopt;
            auto state = it->state;
            state.icon = it->icon;
            state.name = it->name;
            state.description = it->description;
            return state;
        };
        ui::group_abilities(query, group, out);
    };
#endif

    objectives_ = f.objectives;
    frame.objectives = objectives_;
    frame.paused = f.meta.paused;
}

}  // namespace alamo::game
#endif
