#include "alamo/game/tactical_hud_feed.hpp"
#ifdef ALAMO_GAME_HAVE_CONTROLS
#include <algorithm>
#include <bitset>
#include <memory_resource>

#include "alamo/objects/object_store.hpp"
#include "alamo/sim/game_modes.hpp"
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
    uint32_t id = 0, type = 0, team = 0, team_type = 0, surface = 0;
    int32_t owner = -1;
    ui::Vec3 position{}, team_position{};
    float health = 0, shield = -1, accuracy = 1, sight = 1;
    bool selected = false, hovered = false, shield_on = false, contained = false, background = false;
    bool jammed = false, stealth = false, script = false, fog = false, ghost = false;
    bool bribed = false, bomb = false, garrison = false, keep = false;
    int8_t group = -1;
    uint8_t slots = 0, used = 0;
    std::pmr::u32string name;
    std::pmr::string surface_icon, ability[2];
};

struct Order {
    uint32_t unit;
    ui::Vec3 start;
    ui::HudQueuedStep step;
};

const HudObject* find_object(std::span<const HudObject> objects, uint32_t id) {
    const auto it = std::lower_bound(objects.begin(), objects.end(), id, [](const auto& o, uint32_t n) { return o.id < n; });
    return it != objects.end() && it->id == id ? &*it : nullptr;
}

bool same_position(ui::Vec3 a, ui::Vec3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

int8_t group_for(const TacticalHudView& view, const Unit& unit) {
    if (!view.control_group) return -1;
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
};

TacticalHudCopy::TacticalHudCopy() = default;
TacticalHudCopy::~TacticalHudCopy() = default;
TacticalHudCopy::TacticalHudCopy(TacticalHudCopy&&) noexcept = default;
TacticalHudCopy& TacticalHudCopy::operator=(TacticalHudCopy&&) noexcept = default;
size_t TacticalHudCopy::allocated_bytes() const { return data_ ? data_->storage.bytes : 0; }
size_t TacticalHudCopy::retained_bytes() const { return data_ ? sizeof(Data) + data_->storage.live_bytes : 0; }
uint64_t TacticalHudCopy::tick() const { return data_ ? data_->tick : 0; }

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
        c.name.assign(u.name.data(), u.name.size());
        c.surface_icon.assign(u.surface_icon.data(), u.surface_icon.size());
        c.ability[0].assign(u.ability[0].data(), u.ability[0].size());
        c.ability[1].assign(u.ability[1].data(), u.ability[1].size());
    }
    return out;
}

bool TacticalHudCopy::capture(uint64_t tick, const sim::BattleReadView& b, const objects::ObjectStore* store,
                              const TacticalHudView& view, std::span<const ui::HudUnit> drawn) {
    if (!data_) {
        data_ = std::make_unique<Data>();
        data_->storage.bytes += sizeof(Data);
    } else {
        data_->storage.bytes = 0;
        // Local input and the displayed units can change while the simulation is paused.
        if (data_->tick == tick && data_->me == view.local_player && data_->land == !view.space &&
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
        x.name = name_for(view, x);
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
        if (!x.selected && !x.hovered) continue;
        x.shield = -1;
        if (b.has_combat_unit(id)) {
            const auto di = b.combat_desc_index(id);
            const auto& desc = b.combat_data().units;
            if (di < desc.size() && desc[di].shield_points > 0) x.shield = b.shield_fraction(id);
        }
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
    d.orders.clear();
    for (const uint32_t id : d.selection) {
        const auto* o = find_object(view.objects, id);
        if (!o) continue;
        const auto oid = static_cast<objects::ObjectId>(id);
        if (!view.controls_locked && d.me >= 0 && o->owner == d.me) {
            d.buttons.can_attack |= b.can_attack(oid);
            d.buttons.can_move |= b.has_movement(oid);
        }
        for (const auto& order : b.queued_orders(oid)) {
            using Kind = sim::BattleReadView::QueuedOrder::Kind;
            using Step = ui::HudQueuedStep;
            Order entry{id, {o->position.x, o->position.y, o->position.z}, {}};
            auto& step = entry.step;
            if (order.kind == Kind::Move) step.point = {order.x, order.y, o->position.z};
            else {
                step.kind = order.kind == Kind::Attack ? Step::Kind::Attack :
                            order.kind == Kind::Ability ? Step::Kind::Ability : Step::Kind::Other;
                const auto* target = find_object(view.objects, static_cast<uint32_t>(order.target));
                step.has_point = target != nullptr;
                if (target) step.point = {target->position.x, target->position.y, target->position.z};
            }
            d.orders.push_back(entry);
        }
    }
    return true;
}

void TacticalHudReader::fill(const TacticalHudCopy& copy, const ui::HudConstants& constants, ui::TacticalHudFrame& frame) {
    const auto& d = *copy.data_;
    frame.world.local_player = d.me;
    frame.world.land = d.land;
    frame.world.hostile = {};
    if (d.me >= 0) frame.world.hostile = [enemies = d.enemies](int32_t owner) {
        return owner >= 0 && static_cast<size_t>(owner) < enemies.size() && enemies[static_cast<size_t>(owner)];
    };
    frame.order_buttons = d.buttons;
    units.clear();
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
        u.shield_on = x.shield_on;
        u.team = x.team;
        u.team_type = x.team_type;
        u.team_position = x.team_position;
        u.control_group = x.group;
        u.name = x.name;
        if (!x.selected && !x.hovered) continue;
        u.shield = x.shield;
        u.bribed = x.bribed;
        u.bomb = x.bomb;
        u.garrison_flag = x.garrison;
        u.garrison_slots = x.slots;
        u.garrison_used = x.used;
        u.weather_icon = ui::weather_status_icon(d.weather, x.accuracy, x.sight, constants.min_accuracy_for_icon, constants.min_sight_range_for_icon);
        if (!x.surface) surfaces_.erase(x.id);
        else {
            auto& [surface, icon] = surfaces_[x.id];
            if (surface != x.surface && !x.keep) icon = x.surface_icon;
            surface = x.surface;
            u.surface_icon = icon;
        }
        for (size_t i = 0; i < 2; ++i) u.ability_icon[i] = x.ability[i];
    }
    ui::assign_unit_icons(units, d.icons);
    queues_.clear();
    for (const auto& entry : d.orders) {
        if (queues_.empty() || queues_.back().unit != entry.unit) queues_.push_back({entry.unit, entry.start, {}});
        queues_.back().steps.push_back(entry.step);
    }
    frame.order_queues = queues_;
}

bool TacticalHudReader::matches(const TacticalHudCopy& copy, std::span<const ui::HudUnit> live,
                                const ui::TacticalHudFrame& frame, const ui::HudConstants& constants) {
    ui::TacticalHudFrame out;
    fill(copy, constants, out);
    const auto& a = frame.order_buttons;
    const auto& b = out.order_buttons;
    if (frame.world.local_player != out.world.local_player || frame.world.land != out.world.land ||
        a.can_attack != b.can_attack || a.can_move != b.can_move || a.controls_locked != b.controls_locked ||
        frame.order_queues.size() != out.order_queues.size() || units.size() != live.size() ||
        static_cast<bool>(frame.world.hostile) != static_cast<bool>(out.world.hostile)) return false;
    if (frame.world.hostile)
        for (int32_t owner = -1; owner < static_cast<int32_t>(sim::kMaxPlayers); ++owner)
            if (frame.world.hostile(owner) != out.world.hostile(owner)) return false;
    for (size_t i = 0; i < live.size(); ++i) {
        const auto& x = live[i];
        const auto& y = units[i];
        if (x.id != y.id || x.owner != y.owner || x.type != y.type || x.health != y.health || !same_position(x.position, y.position) ||
            x.selected != y.selected || x.hovered != y.hovered || x.jammed != y.jammed || x.stealthed != y.stealthed ||
            x.fog_hidden != y.fog_hidden || x.script_hidden != y.script_hidden || x.fog_ghost != y.fog_ghost || x.contained != y.contained ||
            x.background != y.background || x.name != y.name || x.control_group != y.control_group || x.shield != y.shield ||
            x.shield_on != y.shield_on || x.team != y.team || x.team_type != y.team_type || !same_position(x.team_position, y.team_position) ||
            x.bribed != y.bribed || x.bomb != y.bomb || x.garrison_flag != y.garrison_flag || x.garrison_slots != y.garrison_slots ||
            x.garrison_used != y.garrison_used || x.weather_icon != y.weather_icon || x.surface_icon != y.surface_icon ||
            x.ability_icon[0] != y.ability_icon[0] || x.ability_icon[1] != y.ability_icon[1] || x.unit_icon != y.unit_icon ||
            x.icon_anchored != y.icon_anchored || x.icon_health != y.icon_health || !same_position(x.icon_anchor, y.icon_anchor) ||
            (frame.world.hostile && frame.world.hostile(x.owner) != out.world.hostile(y.owner))) return false;
    }
    for (size_t i = 0; i < frame.order_queues.size(); ++i) {
        const auto& x = frame.order_queues[i];
        const auto& y = out.order_queues[i];
        if (x.unit != y.unit || !same_position(x.position, y.position) || x.steps.size() != y.steps.size()) return false;
        for (size_t k = 0; k < x.steps.size(); ++k) {
            const auto& p = x.steps[k];
            const auto& q = y.steps[k];
            if (p.kind != q.kind || p.has_point != q.has_point || !same_position(p.point, q.point)) return false;
        }
    }
    return true;
}

}  // namespace alamo::game
#endif
