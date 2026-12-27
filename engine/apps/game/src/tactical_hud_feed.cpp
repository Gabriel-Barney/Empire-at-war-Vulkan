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

const HudObject* object_of(std::span<const HudObject> objs, uint32_t id) {
    const auto it = std::lower_bound(objs.begin(), objs.end(), id, [](const HudObject& x, uint32_t v) { return x.id < v; });
    return it != objs.end() && it->id == id ? &*it : nullptr;
}

// HUD_GAPS §5: c_button00..05 enable inputs from the local player's OWN selected units (attack behaviour, locomotor);
// controls locked (story LOCK_CONTROLS / Lua Lock_Controls) disables all and skips the scan (§5.1).
ui::HudOrderButtons order_buttons(const sim::BattleReadView* b, const TacticalHudView& v) {
    ui::HudOrderButtons o;
    o.controls_locked = v.controls_locked;
    if (v.controls_locked || v.local_player < 0) return o;
    for (const uint32_t id : v.selection) {
        const HudObject* x = object_of(v.objects, id);
        if (!x || x->owner != v.local_player) continue;  // enemy / allied units in the selection are ignored
        o.can_attack = o.can_attack || (b && b->can_attack(static_cast<objects::ObjectId>(id)));
        o.can_move = o.can_move || (b && b->has_movement(static_cast<objects::ObjectId>(id)));
    }
    return o;
}

// HUD_GAPS §9.2 / §9.3 (cu9g): the land b_special_weapon. Ready = !controls_locked && available; not ready: dial = the
// 0x495250 cooldown fraction, a 0 shown as a full dial (§9.3 rule 4: a skirmish before its first run); ready: no dial
// [port, §9.9 item 1].
ui::HudBombingRunButton bombing_run_button(bool controls_locked, bool available, float fraction) {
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
ui::HudBombingRunButton space_weapon_button(int32_t icon, int32_t faction_icon, bool allowed, bool controls_locked, float readiness) {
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

void fill_wings(const sim::BattleReadView* b, const TacticalHudView& v, std::vector<ui::HudWing>& wings,
                std::vector<uint8_t>& type_wing, uint64_t& cached_types,
                uint64_t& cached_fighter, uint64_t& cached_bomber) {
    wings.assign(2, ui::HudWing{});
    wings[0].label = U"FIGHTERS";
    wings[0].hotkey = U"F2";
    wings[1].label = U"BOMBERS";
    wings[1].hotkey = U"F3";
    if (!b || !v.view_active || !v.types) return;
    const objects::GameObjectTypes& types = *v.types;
    // Squads in first-seen order (ascending member id), each with its members in that order: one flat list of
    // (squad, unit) pairs, stably grouped by squad below (no vector per squad). A type's wing is cached on the
    // feed across frames for the active immutable GameObjectTypes table.
    struct Squad {
        objects::ObjectId lead = objects::kNoObjectId;
        size_t wing = 0;
        uint32_t count = 0, first = 0;
    };
    thread_local std::vector<Squad> squads;
    thread_local std::vector<std::pair<uint32_t, uint32_t>> members;  // (squad index, unit id)
    thread_local std::unordered_map<objects::ObjectId, uint32_t> squad_of;
    squads.clear();
    members.clear();
    squad_of.clear();
    const objects::EnumConverter& cat = types.enums().get(objects::EnumId::GameObjectCategory);
    if (cached_types != cat.id.value() || type_wing.size() != types.size()) {
        cached_types = cat.id.value();
        cached_fighter = static_cast<uint64_t>(cat.lookup("Fighter").value_or(0x1));
        cached_bomber = static_cast<uint64_t>(cat.lookup("Bomber").value_or(0x2));
        type_wing.assign(types.size(), 3u);
    }
    const uint64_t fighter = cached_fighter;
    const uint64_t bomber = cached_bomber;
    for (const sim::BattleReadView::IconLink& l : b->icon_links()) {
        const HudObject* o = object_of(v.objects, static_cast<uint32_t>(l.unit));
        if (!o || o->owner != v.local_player) continue;
        const auto t = static_cast<objects::TypeIndex>(o->type);
        if (t >= types.size()) continue;
        uint8_t& tw = type_wing[t];
        if (tw == 3u) {
            if (!types.squadron_member(t)) {
                tw = 2u;
            } else {
                const uint64_t mask = types.get_mask(t, "CategoryMask");
                tw = (mask & bomber) != 0 ? 1u : (mask & fighter) != 0 ? 0u : 2u;
            }
        }
        if (tw > 1) continue;
        const auto [it, fresh] = squad_of.try_emplace(l.squad, static_cast<uint32_t>(squads.size()));
        if (fresh) squads.push_back(Squad{l.squad, tw, 0, 0});
        ++squads[it->second].count;
        members.emplace_back(it->second, static_cast<uint32_t>(l.unit));
    }
    std::stable_sort(members.begin(), members.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
    {
        uint32_t at = 0;
        for (Squad& s : squads) {
            s.first = at;
            at += s.count;
        }
    }
    for (const Squad& s : squads) {
        ui::HudWing& w = wings[s.wing];
        ++w.squadrons;
        if (w.ids.size() + s.count <= ui::OrderTranslator::kMaxSelect)
            for (uint32_t k = s.first; k < s.first + s.count; ++k) w.ids.push_back(members[k].second);
    }
    thread_local std::vector<uint32_t> sel;
    sel.assign(v.selection.begin(), v.selection.end());
    std::sort(sel.begin(), sel.end());
    for (ui::HudWing& w : wings) {
        std::sort(w.ids.begin(), w.ids.end());
        w.selected = !w.ids.empty() && std::includes(sel.begin(), sel.end(), w.ids.begin(), w.ids.end());
    }
}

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

namespace {

void fill_command_buttons(const sim::BattleReadView* b, const TacticalHudView& v, ui::TacticalHudFrame& hf) {
    hf.world.interface_hidden = v.interface_hidden;
    if (v.consts) hf.world.health_bar_spacing_px = v.consts->health_bar_spacing;  // Health_Bar_Spacing
    if (v.consts) hf.world.team_healthbar_offset = v.consts->team_healthbar_offset;  // #1057 Team_Healthbar_Offset
    hf.objectives_hidden = v.objectives_hidden;  // ENABLE_OBJECTIVE_DISPLAY writes it too (story_present_frame)
    if (!b) return;
    ui::HudCommandButtons& c = hf.command_buttons;
    c.present = true;
    c.controls_locked = v.controls_locked;
    const int32_t me = v.local_player;
    fill_retreat_button(*b, me, v.standalone, c);
    for (const sim::BattleReadView::Reserve& r : b->reserves(me)) {
        ++c.reinforce_count;
        if (reinforce_available(b, v, r.galactic_id)) c.reinforce_enabled = true;
    }
    c.reinforce_selected = v.reinforce_selected;
    c.beacon_enabled = v.beacon_ready && v.standalone;  // #2180 (0x312570, 0x28afb0 [H]): off in a campaign's battle
    c.beacon_selected = v.beacon_selected;
    c.movie_mode = v.movie_mode;
    const float cap = b->population_cap(me);
    if (cap >= 0.0f) {
        c.pop_used = static_cast<int32_t>(std::lround(b->population_used(me)));
        c.pop_cap = static_cast<int32_t>(std::lround(cap));
    }
}

}  // namespace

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
    const auto add = [&](uint32_t type, uint32_t unit, bool available) {
        const auto it = std::find(types.begin(), types.end(), type);
        if (it != types.end()) {
            ui::HudReinforcement& e = out[static_cast<size_t>(it - types.begin())];
            ++e.count;
            if (available && !e.available) {
                e.unit = unit;
                e.available = true;
            }
            return;
        }
        ui::HudReinforcement e;
        e.unit = unit;
        e.icon = type < hud_types.size() ? hud_types[type].icon_name : std::string();
        e.count = 1;
        e.available = available;
        out.push_back(std::move(e));
        types.push_back(type);
    };
    for (const auto& r : b.reserves(v.local_player))
        add(r.type, static_cast<uint32_t>(r.galactic_id), reinforce_available(&b, v, r.galactic_id));
    // Cargo has no tactical unit id, drop command or fleet group. Use only spare slots.
    for (const uint32_t type : v.orbit_cargo_types)
        if (out.size() < ui::kReinforceRows * ui::kReinforceColumns || std::find(types.begin(), types.end(), type) != types.end())
            add(type, 0, false);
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

void TacticalHudFeed::fill(const sim::BattleReadView* b, const galactic::GalacticSim* g, const objects::ObjectStore* store,
                           const TacticalHudView& v, std::span<ui::HudUnit> units, ui::TacticalHudFrame& hf) {
    const int32_t me = v.local_player;
    const std::span<const HudObject> objs = v.objects;
    hf.world.land = !v.space;
    hf.world.local_player = me;
    // #1058: a squad member's digit is replaced by its container's below.
    for (ui::HudUnit& u : units) u.control_group = v.control_group ? v.control_group(u.id) : int8_t{-1};
    if (v.unit_name)  // [port] #157: a selected own unit's name (its own selection portrait, the name as the tooltip)
        for (ui::HudUnit& u : units)
            if (u.selected && u.owner == me && me >= 0) u.name = v.unit_name(u.id);
    // #536: hostile by the battle's diplomacy (CombatSystem::is_enemy), as retail's allied test for the overhead record
    // (0x39a2c0 -> 0x2823e0, relation 0): an ally's units are not hostile, nor is a neutral owner (< 0). Without a battle
    // or a local player, WorldHud's default (any other owner) stays.
    if (b && me >= 0) hf.world.hostile = [b, me](int32_t owner) { return owner >= 0 && owner != me && b->is_enemy(me, owner); };
    // legacy docs/re/UI.md selection circle: the owner faction's Land_ / Space_Mode_Selection_Blob_Material_Name (by data).
    if (g)
        hf.world.selection_material = [g](int32_t owner, bool land, bool, bool garrison) {
            if (owner < 0 || static_cast<size_t>(owner) >= g->players().size()) return std::string();
            const uint32_t f = g->players()[static_cast<size_t>(owner)].faction;
            if (f >= g->rules().factions.size()) return std::string();
            const galactic::FactionRules& fr = g->rules().factions[f];
            // #1081 0x33e4d0 [H]: a flagged land object takes the garrison material (FoC Selection_Garrison_Land: the band
            // without the outer arcs); space ignores the flag (0x33e6f0).
            if (land && garrison) return fr.land_garrison_selection_blob;
            return land ? fr.land_selection_blob : fr.space_selection_blob;
        };
    // #731 0x3c1f90 / 0x3c19c0 [H]: the selection and highlight blobs take the owner faction's Selection_Blob_RGBA (FoC
    // 0,255,0,255; Hutts 255,128,0,255). Retail's network-game player colour branch (0x28af60) does not apply here.
    if (g) {
        const auto& players = g->players();
        if (selection_colors_galaxy_ != g || selection_colors_.size() != players.size()) {
            const auto& factions = g->rules().factions;
            selection_colors_.resize(players.size());
            for (size_t pi = 0; pi < players.size(); ++pi) {
                ui::Rgba8 c{255, 255, 255, 255};
                const uint32_t f = players[pi].faction;
                if (f < factions.size()) ui::parse_rgba8(factions[f].xml_text("Selection_Blob_RGBA"), c);
                selection_colors_[pi] = c;
            }
            selection_colors_galaxy_ = g;
        }
        hf.world.selection_color = [colors = &selection_colors_](int32_t owner) {
            if (owner < 0 || static_cast<size_t>(owner) >= colors->size()) return ui::Rgba8{255, 255, 255, 255};
            return (*colors)[static_cast<size_t>(owner)];
        };
    }
    if (g) {
        hf.credits = static_cast<int64_t>(g->credits(me));
        // ui ask 7: tech level and population (used / space unit cap); the host adds the planet name.
        hf.tech = tactical_tech_shown(g->players()[static_cast<size_t>(me)].tech_level, v.space, v.standalone);
        if (b) {
            hf.pop = static_cast<int32_t>(std::lround(b->population_used(me)));
            // [port: Gabriel 2026-11-13] fleet cohesion: the battle's setting (space only; O toggles it)
            if (v.space) hf.cohesion_text = b->fleet_cohesion(static_cast<uint8_t>(me)) ? U"Fleet cohesion: Tight (O)" : U"Fleet cohesion: Loose (O)";
            const float cap = b->population_cap(me);
            hf.pop_cap = cap >= 0.0f ? static_cast<int32_t>(std::lround(cap)) : -1;
        }
    }
    if (b) {
        icons_.clear();  // QA U7: one marker per squadron, at its centre
        const auto links = b->icon_links();
        icons_.reserve(links.size());
        for (const sim::BattleReadView::IconLink& l : links)
            icons_.push_back({static_cast<uint32_t>(l.unit), static_cast<uint32_t>(l.squad)});
        ui::assign_unit_icons(units, icons_);
        // #1081: a member's TEAM container, from the store (it has no model, so no snapshot record): WorldHud draws the
        // squad's one selection blob from it. #1057: every member, selected or not, so the squad's one status record has
        // all its members' health.
        for (ui::HudUnit& u : units) {
            if (!store || u.contained) continue;
            const objects::ObjectId c = b->container_of(static_cast<objects::ObjectId>(u.id));
            if (c == objects::kNoObjectId || c <= 0) continue;
            const objects::ObjectHandle h = store->find(c);
            if (!store->exists(h)) continue;
            u.team = static_cast<uint32_t>(c);
            u.team_type = static_cast<uint32_t>(store->type(h));
            const auto p = store->position(h);
            u.team_position = {p.x, p.y, p.z};
            // #1058: a team member reads its parent's group (obj +0x331 [H]); [port] its own when only the soldiers
            // were grouped (the port's selection holds the members).
            if (v.control_group) {
                const int8_t pg = v.control_group(u.team);
                if (pg >= 0) u.control_group = pg;
            }
        }
        // #1121 (the record's shield slot, 0x2ddac0 / 0x3976f0 [H]): an object with shields shows its shield fraction (shield /
        // max shield) over the health bar; one without keeps no shield bar. [port] Shielded_Only_When_Deployed not read.
        {
            const tactical::combat::CombatData& cd = b->combat_data();
            for (ui::HudUnit& u : units) {
                if (!u.selected && !u.hovered) continue;
                const auto id = static_cast<objects::ObjectId>(u.id);
                if (!b->has_combat_unit(id)) continue;
                const uint32_t di = b->combat_desc_index(id);
                if (di < cd.units.size() && cd.units[di].shield_points > 0.0f) u.shield = b->shield_fraction(id);
            }
        }
        // #478 skirmish_upgrade: the local player's and its allies' upgrades (the view's sidebar_feed); its weather
        // icon name is #296's lt_weather_icon source too.
        sim::BattleReadView::SidebarFeed feed;
        b->sidebar_feed(me, feed);
        const std::string feed_weather_icon = feed.weather_icon;
        // #475: the overhead status icons of the units WorldHud draws a record for (selected or hovered).
        for (ui::HudUnit& u : units) {
            if (!u.selected && !u.hovered) continue;
            const sim::BattleReadView::UnitHudStatus s = b->unit_hud_status(static_cast<objects::ObjectId>(u.id));
            u.bribed = s.bribed;
            u.bomb = s.bombs > 0;
            u.garrison_flag = s.garrison_flag;
            u.garrison_slots = static_cast<uint8_t>(std::clamp(s.garrison_slots, 0, 255));
            u.garrison_used = static_cast<uint8_t>(std::clamp(s.garrison_used, 0, 255));
            // #296 surface_mod_icon (0x5ee820 writes the string on a surface change, 0x31de70 shows it [H]): the step applies
            // when the surface under the unit differs from the one last seen; first seen, the previous string is "".
            // [port] a unit is followed only while it has the status record (selected or hovered); a change in between is
            // applied when it is next shown, from the string it had then.
            if (s.surface == 0) {
                surface_icons_.erase(u.id);
            } else {
                const auto [it, fresh] = surface_icons_.try_emplace(u.id);
                if (fresh || it->second.surface != s.surface) {
                    it->second.surface = s.surface;
                    if (!s.surface_icon_keep) it->second.icon = s.surface_icon;
                }
                u.surface_icon = it->second.icon;
            }
            if (v.consts)
                u.weather_icon = ui::weather_status_icon(feed_weather_icon, s.weather_accuracy, s.weather_sight,
                                                         v.consts->min_accuracy_for_icon, v.consts->min_sight_range_for_icon);
#ifdef ALAMO_UI_HAVE_ABILITIES
            // #476: st_ability_icon, the active abilities of slots 0 / 1 (WorldHud draws them for allied units only).
            ui::overhead_ability_icons([b](int32_t id, uint8_t type) { return b->ability_display(id, type); },
                                       u.id, u.ability_icon);
#endif
        }
        hf.garrison_respawn = b->garrison_respawn(me);  // #474: the local player's re-delivery fill, -1 = none
        sidebar_.completed.assign(feed.completed.begin(), feed.completed.end());
        sidebar_.building.clear();
        for (const auto& [t, p] : feed.building) sidebar_.building.push_back({static_cast<int32_t>(t), p});
        sidebar_.weather_icon = std::move(feed.weather_icon);
        sidebar_.interdicted = feed.interdicted;
        const objects::GameObjectTypes* st = v.types;
        const std::span<const ui::HudTypeInfo> ht = v.hud_types;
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
        hf.sidebar = &sidebar_;
        if (v.consts) hf.icons_per_column = v.consts->icons_per_column;
    }
    // Queue markers of the selected units (sim queued_orders, const reads).
    queues_.clear();
    const std::vector<uint32_t> marked = b ? queue_marker_units(*b, v.selection) : std::vector<uint32_t>{};
    if (b)
        for (const uint32_t id : marked) {
            const auto q = b->queued_orders(static_cast<objects::ObjectId>(id));
            const HudObject* o = object_of(objs, id);
            if (q.empty() || !o) continue;
            ui::HudOrderQueue hq;
            hq.unit = id;
            hq.position = {o->position.x, o->position.y, o->position.z};
            using QK = sim::BattleReadView::QueuedOrder::Kind;
            for (const sim::BattleReadView::QueuedOrder& e : q) {
                ui::HudQueuedStep s;
                s.kind = e.kind == QK::Attack ? ui::HudQueuedStep::Kind::Attack
                         : e.kind == QK::Ability ? ui::HudQueuedStep::Kind::Ability
                         : e.kind == QK::Move    ? ui::HudQueuedStep::Kind::Move
                                                 : ui::HudQueuedStep::Kind::Other;
                if (e.kind == QK::Move) {
                    s.point = {e.x, e.y, o->position.z};
                } else if (const HudObject* tg = object_of(objs, static_cast<uint32_t>(e.target))) {
                    s.point = {tg->position.x, tg->position.y, tg->position.z};
                } else {
                    s.has_point = false;
                }
                hq.steps.push_back(s);
            }
            queues_.push_back(std::move(hq));
        }
    hf.order_queues = queues_;
    // Movement path lines (HudWaypointLine dots): every selected local unit with queued move points - its position, its
    // current movement goal, then those points (sim const reads between ticks). [port] goal height = the unit's.
    // [port] A plain move draws no line (playtest video R1: with a whole fleet selected, one 3 px dotted line per fighter
    // covered the battle and read as laser fire); the original's waypoint line belongs to the Alt-queued path (legacy docs/re/UI.md 1.5).
    // [port: Gabriel, 2026-11-13] With Camera and Controls > Show Unit Path Lines on, every moving unit of the local
    // player, selected or not, gets a line along its planned path (land: the walked path at terrain height; space: the
    // flown curve of its waypoint track at the unit's height; no path yet: straight to the goal), then its queued move
    // points: a thin solid line, no destination marker (Gabriel's EaW Remake screenshots, 2026-11-13). One line per
    // squadron / company: only the unit standing for its marker (icon_links, unit == squad).
    waypoints_.clear();
    const bool path_lines = v.show_path_lines;
    const terrain::MapData* ground = !v.space ? v.ground : nullptr;
    std::vector<uint32_t> line_units;
    if (b && path_lines) {
        for (const sim::BattleReadView::IconLink& k : b->icon_links())
            if (k.unit == k.squad) line_units.push_back(static_cast<uint32_t>(k.unit));
    } else {
        line_units = marked;
    }
    if (b)
        for (const uint32_t id : line_units) {
            const auto oid = static_cast<objects::ObjectId>(id);
            const HudObject* o = object_of(objs, id);
            if (!o || o->owner != me) continue;
            const auto movement = b->movement(oid);
            if (!movement || !movement->has_goal || movement->arrived) continue;
            const auto& mv = *movement;
            ui::HudWaypointLine l;
            const ui::Vec3 here{o->position.x, o->position.y, o->position.z};
            if (path_lines) {
                auto at = [&](float x, float y) {
                    return ui::Vec3{x, y, ground ? ground->terrain.sample_height(x, y) + 1.0f : o->position.z};
                };
                std::vector<ui::Vec3> path;
                for (const tactical::movement::V2 p : b->land_path(oid)) path.push_back(at(p.x, p.y));
                // Space: the flown Hermite curve (turns included), sampled every 40 units / 10 degrees at most.
                if (path.empty())
                    for (const tactical::movement::V2 p : tactical::movement::sample_space_path(b->space_path(oid), 40.0f))
                        path.push_back(at(p.x, p.y));
                l.points = ui::remaining_route(here, path, at(mv.goal.x, mv.goal.y));
                l.color = mv.atk_target >= 0 ? ui::kPathLineAttack : ui::kPathLineMove;
                l.width_px = ui::kPathLineWidthPx;
                for (const sim::BattleReadView::QueuedOrder& e : b->queued_orders(oid)) {
                    if (e.kind != sim::BattleReadView::QueuedOrder::Kind::Move) continue;
                    const ui::Vec3 p = at(e.x, e.y);
                    if (p.x != l.points.back().x || p.y != l.points.back().y) l.points.push_back(p);
                }
                if (l.points.size() > 1) waypoints_.push_back(std::move(l));
                continue;
            }
            // #727 0x3e240 [H]: on land the line is dashed in world units, the dashes scrolling by DashVelocity a frame
            // [port] (tier 1, presentation: docs/SIMULATION.md "Parity tiers"): a frame is 1/30 s of wall time.
            if (!v.space && v.consts) {
                l.dash_world = v.consts->waypoint_dash_length;
                l.gap_world = v.consts->waypoint_gap_length;
                if (const double period = ui::waypoint_dash_period(l.dash_world, l.gap_world); period > 0.0)
                    l.phase_world = static_cast<float>(
                        std::fmod(v.now_s * 30.0 * static_cast<double>(v.consts->waypoint_dash_velocity), period));
            }
            l.points.push_back(here);
            l.points.push_back({mv.goal.x, mv.goal.y, o->position.z});
            for (const sim::BattleReadView::QueuedOrder& e : b->queued_orders(oid)) {
                if (e.kind != sim::BattleReadView::QueuedOrder::Kind::Move) continue;
                const ui::Vec3 p{e.x, e.y, o->position.z};
                if (p.x != l.points.back().x || p.y != l.points.back().y) l.points.push_back(p);
            }
            if (l.points.size() > 2) waypoints_.push_back(std::move(l));
        }
    hf.waypoints = waypoints_;
    // Reinforcement pad: the local player's undeployed reserves (the view's reserves, const read between ticks), one entry
    // per type (reinforcement_pad).
    const std::span<const ui::HudTypeInfo> htypes = v.hud_types;
    hf.providers.reinforcements = [b, view = v, htypes](std::vector<ui::HudReinforcement>& out) {
        if (!b) return;
        out = reinforcement_pad(*b, view, htypes);
    };
    build_list_ = b && store && b->production_enabled() ? tactical_build_list(*b, *store, v) : TacticalBuildList{};
    buy_bar_behind_camera_ = !show_build_list(build_list_, hf);
    // Build queue: the local player's skirmish station production orders (queue order); index = the order's position
    // among the player's orders at its builder (the Production cancel index).
    hf.providers.build_queue = [b, me, htypes](std::vector<ui::HudQueueEntry>& out) {
        if (b) out = tactical_build_queue(*b, me, htypes);
    };
    // HUD_GAPS §5: order buttons from the local player's own selected units; story / Lua Lock_Controls disables all.
    hf.order_buttons = order_buttons(b, v);
    if (b) {
        // cu9g t03 (HUD_GAPS §9): the land b_special_weapon = the bombing-run button (disabled, icon 3, tooltip 3, cooldown dial).
        if (!v.space) hf.bombing_run = bombing_run_button(v.controls_locked, b->bombing_run_available(me), b->bombing_run_cooldown_fraction(me));
        // #717 (0x314360): pb_switch is always driven in a battle; space or no record hides it; ready needs it shown.
        ui::HudBombardSwitch& bs = hf.bombard;
        bs.present = true;
        bs.shown = !v.space && b->bombardment_shown(me);
        bs.ready = bs.shown && b->bombardment_available(me);
        bs.recharge = b->bombardment_recharge(me);
        // #718 (0x31acd0): deathstar_switch - space, the HUD's Empire, the battle's first TSW (any owner); ready = state 4;
        // pressed = the host's once-per-battle latch.
        const objects::ObjectId tsw = b->first_tsw();
        ui::HudTswSwitch& ts = hf.tsw;
        ts.present = true;
        ts.shown = v.space && v.faction_icon == 1 && tsw != objects::kNoObjectId;
        ts.ready = ts.shown && b->tsw_state(tsw) == tactical::abilities::kTswReady;
        ts.pressed = v.tsw_pressed;
        if (v.space)  // ui1 t04 (HUD_GAPS §9.1): the space special-weapon button
            hf.bombing_run = space_weapon_button(v.space_weapon_icon, v.faction_icon, b->special_weapons_allowed(me), v.controls_locked,
                                                 v.space_weapon_ready);
    }
    fill_wings(b, v, wings_, wing_type_cache_, wing_cached_types_, wing_fighter_mask_, wing_bomber_mask_);  // [port: Gabriel] squadron wing buttons
    hf.wings = wings_;
    // [port: Gabriel, 2026-11-22, #174] Fleet groups: the local player's groups (creation order) for the selected-unit
    // bar, only while fleet groups are on in this session and battle.
    fleet_groups_.clear();
    hf.fleet_groups_on = v.fleet_groups_option && b && b->fleet_groups_enabled();
    if (hf.fleet_groups_on)
        for (const sim::FleetGroup& fg : b->fleet_groups()) {
            if (static_cast<int32_t>(fg.owner) != me) continue;
            ui::HudFleetGroup h;
            h.id = fg.id;
            h.name = ui::utf8_to_utf32(fg.name);
            h.locked = fg.locked;
            for (const sim::FleetMember& m : fg.members) h.members.push_back(static_cast<uint32_t>(m.id));  // ascending id
            fleet_groups_.push_back(std::move(h));
        }
    hf.fleet_groups = fleet_groups_;
    fill_command_buttons(b, v, hf);  // b_retreat / b_reinforcement / beacon / movie mode, reinforcement texts
}

}  // namespace alamo::game
#endif
