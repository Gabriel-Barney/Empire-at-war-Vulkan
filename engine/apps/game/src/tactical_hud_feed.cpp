#include "alamo/tactical/abilities/special_weapons.hpp"
#include "alamo/game/tactical_hud_feed.hpp"
#include "alamo/game/hud_feeds.hpp"
#ifdef ALAMO_GAME_HAVE_CONTROLS
#include <algorithm>
#include <unordered_map>
#include <cmath>

#include "alamo/core/ascii.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/game/hud_feeds.hpp"  // special_weapon_pointer_index
#include "alamo/objects/object_store.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/ui/hud_buttons.hpp"
#include "alamo/ui/orders.hpp"
#ifdef ALAMO_UI_HAVE_ABILITIES
#include "alamo/ui/hud_abilities.hpp"
#endif

namespace alamo::game {
namespace {

bool reinforce_available(const sim::BattleReadView* b, const TacticalHudView& v, objects::ObjectId galactic_id) {
    return b && !v.controls_locked && b->reinforce_block(v.local_player, galactic_id) == commands::RejectReason::None;
}

}  // namespace

SpaceWeaponPick pick_space_weapon(const sim::BattleReadView& rv, const objects::ObjectStore& store, int32_t local_player,
                                  bool skip_stations) {
    SpaceWeaponPick best;
    if (local_player < 0) return best;
    const objects::GameObjectTypes& types = store.object_types();
    for (const objects::ObjectHandle h : store.owned_by(local_player)) {
        if (!store.active(h)) continue;
        const objects::ObjectId id = store.id(h);
        const objects::TypeIndex type = store.type(h);
        SpaceWeaponPick p;
        p.id = static_cast<uint32_t>(id);
        float r = -1.0f;
        if ((rv.special_weapon_kinds(id) & tactical::abilities::kSwSpecialWeapon) != 0) {
            p.icon = std::clamp(types.get_int(type, "Special_Weapon_Index"), 0, 2);
            p.pointer = special_weapon_pointer_index(types.get_int(type, "Special_Weapon_Target_Action_Index"));
            r = rv.special_weapon_readiness(id, rv.frame());
        } else if (const float sr = rv.station_weapon_readiness(id); sr >= 0.0f) {
            p.icon = 2;
            p.station = true;
            r = sr;
        }
        if (p.icon < 0 || (p.station && skip_stations)) continue;
        p.ready = r;
        const bool better = best.id == 0 || (best.ready < 1.0f && r >= 1.0f) ||
                            ((r >= 1.0f) == (best.ready >= 1.0f) && p.id < best.id);
        if (better) best = p;
    }
    return best;
}

void fill_retreat_button(const sim::BattleReadView& b, int32_t me, bool standalone, ui::HudCommandButtons& c) {
    c.retreat_enabled = !standalone && (b.retreat_block(me) == 0 || b.retreat_cancellable(me));  // the second click cancels
    const float running = b.retreat_countdown_progress();
    const float allowed = standalone ? 1.0f : b.retreat_allowed_progress(me);
    c.retreat_dial = running >= 0.0f ? running : allowed < 1.0f ? allowed : -1.0f;
}

std::vector<HudHero> tactical_heroes(const sim::BattleReadView& b, const objects::ObjectStore& store, int32_t me,
                                     std::span<const ui::HudTypeInfo> hud_types, std::span<const galactic::TypeInfo> types,
                                     const std::function<uint32_t(uint32_t object)>& company_type) {
    std::vector<HudHero> out;
    if (me < 0) return out;
    const auto shown = [&](uint32_t t) { return t < hud_types.size() && shows_hero_head(hud_types[t].is_hero, hud_types[t].show_hero_head); };
    const auto fraction = [&](objects::ObjectId id) { return b.max_health(id) > 0.0f ? b.health(id) / b.max_health(id) : 0.0f; };
    for (size_t i = 0; i < b.combat_unit_count(); ++i) {
        const objects::ObjectId id = b.combat_unit_at(i);
        const objects::ObjectHandle h = store.find(id);
        if (!store.alive(h) || b.health(id) <= 0.0f) continue;
        HudHero hero;
        hero.object = static_cast<uint32_t>(id);
        hero.type = static_cast<uint32_t>(store.type(h));
        hero.ally = b.is_ally(me, b.combat_owner(id));
        if (shown(hero.type)) {
            hero.health = fraction(id);
            if (const objects::ObjectId team = b.container_of(id); team != objects::kNoObjectId) {
                hero.container = static_cast<uint32_t>(team);
                const auto members = b.members_of(team);
                float sum = 0.0f;
                for (const objects::ObjectId m : members) sum += fraction(m);
                if (!members.empty()) hero.health = sum / static_cast<float>(members.size());
            }
            out.push_back(hero);
            continue;
        }
        const uint32_t company = company_type ? company_type(hero.object) : galactic::kNoIndex;
        if (company >= types.size() || types[company].company_transport != hero.type) continue;
        for (const uint32_t member : types[company].company_units)
            if (shown(member)) {
                hero.type = member;
                out.push_back(hero);
            }
    }
    return out;
}

std::vector<HudHero> tactical_heroes(const sim::BattleReadView& b, const objects::ObjectStore& store, int32_t me,
                                     std::span<const ui::HudTypeInfo> hud_types, const galactic::GalacticSim* galaxy) {
    if (!galaxy) return tactical_heroes(b, store, me, hud_types);
    return tactical_heroes(b, store, me, hud_types, galaxy->rules().types, [&](uint32_t object) {
        const objects::ObjectId unit = b.galactic_unit(static_cast<objects::ObjectId>(object));
        const objects::ObjectHandle h = unit == objects::kNoObjectId ? objects::ObjectHandle{} : galaxy->store().find(unit);
        return galaxy->store().alive(h) ? static_cast<uint32_t>(galaxy->store().type(h)) : galactic::kNoIndex;
    });
}

// #1483 (the reinforcement list fill 0x316260 [H], docs/re/REINFORCE_UNIT.md "The reinforcement list"): one entry per
// reserve TYPE, not per reserve. Retail counts the local player's reserve objects in a map keyed by type, then fills one
// r_RRCC button per key with the type's icon and, past one, the count as L"x%d".
// [M] key order: retail's map is ordered by the type object's address; the port takes the type index (load order).
// [port] the entry's Reinforce names the first reserve of its type that may come in now (else the first); its fleet group
// label (#645) is that reserve's.
std::vector<ui::HudReinforcement> reinforcement_pad(const sim::BattleReadView& b, const TacticalHudView& v,
                                                    std::span<const ui::HudTypeInfo> hud_types) {
    std::vector<ui::HudReinforcement> out;
    std::vector<uint32_t> types;  // the entries' types, parallel to out
    for (const auto& r : b.reserves(v.local_player)) {
        const auto unit = static_cast<uint32_t>(r.galactic_id);
        const bool available = reinforce_available(&b, v, r.galactic_id);
        const auto it = std::find(types.begin(), types.end(), r.type);
        if (it != types.end()) {
            ui::HudReinforcement& e = out[static_cast<size_t>(it - types.begin())];
            ++e.count;
            if (available && !e.available) {
                e.unit = unit;
                e.available = true;
            }
            continue;
        }
        ui::HudReinforcement e;
        e.unit = unit;
        e.icon = r.type < hud_types.size() ? hud_types[r.type].icon_name : std::string();
        e.count = 1;
        e.available = available;
        out.push_back(std::move(e));
        types.push_back(r.type);
    }
    std::vector<size_t> order(out.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) { return types[x] < types[y]; });
    std::vector<ui::HudReinforcement> sorted;
    sorted.reserve(out.size());
    for (const size_t i : order) sorted.push_back(std::move(out[i]));
    return sorted;
}

std::vector<uint32_t> queue_marker_units(const sim::BattleReadView& battle, std::span<const uint32_t> selection) {
    std::vector<uint32_t> out(selection.begin(), selection.end());
    using Order = sim::BattleReadView::QueuedOrder;
    const auto same = [](const Order& a, const Order& b) {
        return a.kind == b.kind && a.target == b.target && a.hardpoint == b.hardpoint && a.x == b.x && a.y == b.y;
    };
    for (const sim::BattleReadView::IconLink& l : battle.icon_links()) {
        if (l.unit == l.squad || std::find(selection.begin(), selection.end(), static_cast<uint32_t>(l.squad)) == selection.end()) continue;
        const auto it = std::find(out.begin(), out.end(), static_cast<uint32_t>(l.unit));
        if (it == out.end()) continue;
        const std::vector<Order> own = battle.queued_orders(l.unit), lead = battle.queued_orders(l.squad);
        if (std::equal(own.begin(), own.end(), lead.begin(), lead.end(), same)) out.erase(it);
    }
    return out;
}

TacticalBuildList tactical_build_list(const sim::BattleReadView& battle, const objects::ObjectStore& store, const TacticalHudView& v) {
    TacticalBuildList list;
    for (const uint32_t id : v.selection) {
        if (id > 0x7FFFFFFFu) continue;
        const objects::ObjectHandle h = store.find(static_cast<objects::ObjectId>(id));
        const auto options = battle.station_build_options(store, v.local_player, static_cast<objects::ObjectId>(id));
        if (options.empty()) continue;
        const bool pad = store.has_behavior(h, objects::beh::TacticalBuildObjects);
        if (pad && list.builder != 0) continue;
        const Vec3 p = store.position(h);
        list = {id, pad, {p.x, p.y, p.z}, {}};
        for (const sim::BattleReadView::BuildOptionInfo& o : options) {
            const auto type = static_cast<size_t>(o.type);
            ui::HudBuildOption e;
            e.type_index = static_cast<uint16_t>(o.type);
            if (type < v.hud_types.size()) e.icon = v.hud_types[type].icon_name;
            e.cost = o.cost;
            e.queued = o.queued;
            e.block = static_cast<ui::HudBuildOption::Block>(o.block);
            list.options.push_back(std::move(e));
        }
        if (!pad) break;
    }
    return list;
}

std::vector<ui::HudQueueEntry> tactical_build_queue(const sim::BattleReadView& battle, int32_t player,
                                                    std::span<const ui::HudTypeInfo> hud_types) {
    std::vector<ui::HudQueueEntry> queue;
    if (!battle.production_enabled()) return queue;
    const auto orders = battle.production_queue(player);
    for (size_t i = 0; i < orders.size(); ++i) {
        const tactical::hangar::BuildOrder& o = orders[i];
        if (o.type < 0) continue;
        const auto type = static_cast<size_t>(o.type);
        ui::HudQueueEntry& e = queue.emplace_back();
        e.type_index = static_cast<uint16_t>(o.type);
        if (type < hud_types.size()) e.icon = hud_types[type].icon_name;
        e.progress = o.built_fraction();
        e.location = static_cast<uint32_t>(o.builder);
        e.queue = o.queue;
        e.index = static_cast<uint8_t>(std::ranges::count(orders.first(i), o.builder, &tactical::hangar::BuildOrder::builder));
        e.cost = battle.tactical_price(static_cast<objects::TypeIndex>(o.type));
    }
    return queue;
}

bool show_build_list(const TacticalBuildList& list, ui::TacticalHudFrame& frame) {
    frame.builder = commands::kNoObject;
    frame.build_options = {};
    frame.has_build_anchor = false;
    if (list.builder == 0) return true;
    if (list.pad) {
        // q6 [port]: the ring is the i_build_buttons model at the pad in the world, so it is not shown for a pad behind the
        // camera.
        float x = 0.0f, y = 0.0f;
        if (!ui::project(frame.world.view, list.position, x, y)) return false;
        frame.has_build_anchor = true;
        frame.build_anchor_px = {x, y};
    }
    frame.builder = list.builder;
    frame.build_options = list.options;
    return true;
}

}  // namespace alamo::game
#endif
