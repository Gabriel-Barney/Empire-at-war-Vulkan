#include "alamo/ui/galactic_hud.hpp"

#include <algorithm>
#include <cmath>

#include "alamo/data/values.hpp"

namespace alamo::ui {

std::array<const GalacticPlanetStack*, kOrganiserPanes> galactic_map_slots(const GalacticPlanetInfo& p) {
    // Slot rule (§1.3): with the orbit not the local player's, enemy fleets take slot 0 and an own slot-0 fleet moves to
    // slot 2; otherwise fleets keep their slots. Fleets without a slot (or on a taken slot) take the first free one. The
    // slots are the sim's (playtest 3 t07: GalacticPlanetStack::slot = FleetState::slot); a drop only issues commands.
    std::array<const GalacticPlanetStack*, kOrganiserPanes> slot{};
    std::vector<const GalacticPlanetStack*> later;
    for (const GalacticPlanetStack& st : p.stacks) {
        if (st.land) continue;
        if (p.fogged) continue;  // fogged: the ovals only
        int32_t s = st.slot;
        if (!p.orbit_local) s = st.enemy ? 0 : (s == 0 ? 2 : s);
        const auto index = static_cast<size_t>(s);
        if (index < slot.size() && !slot[index]) slot[index] = &st;
        else later.push_back(&st);
    }
    for (const GalacticPlanetStack* st : later)
        for (auto& sl : slot)
            if (!sl) {
                sl = st;
                break;
            }
    return slot;
}

bool galactic_orbit_local(int32_t me, int32_t orbit_controller, bool foreign_fleet_visible) {
    return me >= 0 && !foreign_fleet_visible && orbit_controller == me;
}

void galactic_organiser_panes(std::span<const GalacticFleet> fleets, bool orbit_local, GalacticOrganiserPanes& panes) {
    for (auto& pane : panes) pane.clear();
    std::vector<const GalacticFleet*> later;
    for (const GalacticFleet& gf : fleets) {
        std::vector<const GalacticFleet*>* to = nullptr;
        if (orbit_local) {
            if (gf.enemy) continue;  // §7.2 first row: only the local player's fleets fill the panes
            if (gf.slot == 0) to = &panes[0];
            else if (gf.slot > 0 && gf.slot < 3 && panes[static_cast<size_t>(gf.slot)].empty()) to = &panes[static_cast<size_t>(gf.slot)];
        } else if (gf.enemy) {
            to = &panes[0];
        } else if (gf.slot == 0 || gf.slot == 2) {
            to = &panes[2];
        } else if (gf.slot == 1 && panes[1].empty()) {
            to = &panes[1];
        }
        if (to) to->push_back(&gf);
        else later.push_back(&gf);
    }
    for (const GalacticFleet* gf : later)
        for (auto& pane : panes)
            if (pane.empty()) {
                pane.push_back(gf);
                break;
            }
}

const GalacticFleetOrganiser::PadSlot* GalacticFleetOrganiser::pad_of(int32_t component) const {
    if (component < 0) return nullptr;
    for (const PadSlot& s : pads_)
        if (s.component == component) return &s;
    return nullptr;
}

const GalacticFleetOrganiser::StackHit* GalacticFleetOrganiser::stack_at(const HudCanvas& canvas, int32_t component, float px, float py) const {
    if (component < 0) return nullptr;
    const Vec2f c = canvas.pixel_to_canvas(px + 0.5f, py + 0.5f);
    const StackHit* best = nullptr;
    for (const StackHit& h : stack_hits_)  // last drawn wins (drawn on top)
        if (h.component == component && c.x >= h.min.x && c.x <= h.max.x && c.y >= h.min.y && c.y <= h.max.y) best = &h;
    return best;
}

bool GalacticFleetOrganiser::draggable(int32_t component) const {
    const PadSlot* p = pad_of(component);
    if (p) return p->draggable;
    for (const StackHit& h : stack_hits_)  // a map fleet button: any draggable instance (the press picks the one)
        if (h.component == component && h.draggable) return true;
    return false;
}

const GalacticFleetSlot* galactic_fleet_lead(std::span<const GalacticFleetSlot> units) {
    for (const GalacticFleetSlot& u : units)
        if (u.lead && u.object != 0) return &u;
    return nullptr;
}

void galactic_unit_stacks(std::span<const GalacticFleetSlot> units, std::vector<GalacticUnitStack>& out) {
    galactic_unit_stacks(units, nullptr, out);
}

void galactic_unit_stacks(std::span<const GalacticFleetSlot> units, const GalacticFleetSlot* lead, std::vector<GalacticUnitStack>& out) {
    const size_t first = out.size();
    for (const GalacticFleetSlot& u : units) {
        if (&u == lead) continue;
        GalacticUnitStack* into = nullptr;
        if (u.type != kNoSlotType && u.name.empty())  // [port] a named unit keeps a pad of its own
            for (size_t k = first; k < out.size(); ++k)
                if (out[k].slot.type == u.type && out[k].slot.name.empty()) into = &out[k];
        if (into) {
            into->slot.count += u.count;
            into->slot.selected = into->slot.selected || u.selected;
            into->members.push_back(u.object);
        } else {
            out.push_back({u, {u.object}});
        }
    }
}

void galactic_planet_screens(const GalacticHudFrame& f, std::vector<GalacticPlanetScreen>& out) {
    out.clear();
    for (size_t i = 0; i < f.planets.size(); ++i) {
        const GalacticPlanetInfo& p = f.planets[i];
        if (!p.visible) continue;
        float sx = 0, sy = 0, rx = 0, ry = 0;
        if (!project(f.view, p.position, sx, sy)) continue;
        const Vec3 edge{p.position.x + f.view.right.x * p.radius, p.position.y + f.view.right.y * p.radius,
                        p.position.z + f.view.right.z * p.radius};
        const float r = project(f.view, edge, rx, ry) ? std::hypot(rx - sx, ry - sy) : 0.0f;
        out.push_back({p.planet, i, sx, sy, r});
    }
}

int32_t galactic_planet_at(std::span<const GalacticPlanetScreen> planets, float px, float py) {
    int32_t best = -1;
    float best_d = 1e30f;
    for (size_t i = 0; i < planets.size(); ++i) {
        const GalacticPlanetScreen& p = planets[i];
        const float d = std::hypot(p.x - px, p.y - py);
        if (d <= std::max(p.r * 1.2f, 24.0f) && d < best_d) {
            best_d = d;
            best = static_cast<int32_t>(i);
        }
    }
    return best;
}

void GalacticFleetOrganiser::stack_ids(std::vector<uint32_t>& ids, uint32_t first, std::span<const uint32_t> merged) {
    ids.assign(1, first);
    ids.insert(ids.end(), merged.begin(), merged.end());
}

void GalacticFleetOrganiser::begin_frame(const GalacticHudFrame& f, uint32_t selected) {
    selected_id_ = selected;
    pads_.clear();
    stack_hits_.clear();
    ability_rows_.clear();
    drag_.landing = false;
    dragged_.clear();
    if (drag_.active) {
        // A garrison dragged from the map is named by its planet.
        stack_ids(dragged_, drag_.unit ? drag_.unit : drag_.fleet ? drag_.fleet : drag_.planet, drag_.merged_fleets);
    }
    galactic_planet_screens(f, planet_px_);
    map_planet_ = f.advanced_map_open && !f.planet_map.foreign ? f.planet_map.planet : 0;
    map_surface_full_ = f.planet_map.surface_full;
    if (drag_.active && drag_.fleet_index >= kMapOrbitIndex && map_pulse_start_ < 0.0) map_pulse_start_ = f.time;
    slot_sources_ = f.slot_sources;
    slot_order_button_ = f.alternate_mouse ? Button::Left : Button::Right;
    for (std::vector<uint32_t>& v : pane_leads_) v.clear();
    // #767 [port] (tier 1, presentation: docs/SIMULATION.md "Parity tiers") a move not seen on a pad within 5 s expires.
    std::erase_if(pops_, [&f](const PadPop& p) { return f.time - p.since > 5.0; });
}

bool GalacticFleetOrganiser::take_pop(uint32_t fleet, std::span<const uint32_t> units) {
    return std::erase_if(pops_, [&](const PadPop& pop) {
        return pop.from_fleet != fleet && std::find(units.begin(), units.end(), pop.unit) != units.end();
    }) != 0;
}

GalacticFleetOrganiser::Destinations GalacticFleetOrganiser::destinations(const GalacticProviders& providers, uint32_t planet) {
    const bool landing = drag_.active && drag_.fleet_index == kMapFleetIndex && planet == drag_.planet &&
                         providers.land_destination && providers.land_destination(dragged_, planet);
    if (planet == drag_.planet) drag_.landing = landing;
    const bool reachable = (drag_.active || !slot_sources_.empty()) &&
                           (!providers.fleet_destination || providers.fleet_destination(dragged_, planet));
    return {reachable, landing};
}

bool GalacticFleetOrganiser::highlight(const StackHit& target) {
    if (drag_.active) return drop(drag_, {.stack = &target}, ctrl_);
    return selected_order(target, nullptr);
}

GalacticFleetOrganiser::Hit GalacticFleetOrganiser::highlighted(const HudCanvas& canvas, int32_t component, Vec2f px) {
    if (component < 0) return {};
    const Hit hit = pick(canvas, component, px);
    if (hit.stack && highlight(*hit.stack)) return hit;
    if (hit.ability && drag_.active && drop(drag_, hit, ctrl_)) return hit;
    return {};
}

GalacticFleetOrganiser::MapPadState GalacticFleetOrganiser::add_map_pad(const GalacticMapPad& gp, int32_t ci, uint32_t planet,
                                                                       bool foreign, bool draggable) {
    PadSlot ps;
    ps.component = ci;
    ps.fleet_index = gp.unit_pad ? kMapUnitPadIndex : kMapBuildPadIndex;
    ps.unit = gp.object;
    ps.icon = gp.icon;
    ps.foreign = foreign;
    ps.map_tag = gp.tag;
    ps.map_marker = gp.marker;
    // §6.1: an enabled pad holding an object can be dragged - unit pads and build_pad00..32 (only In / Out pads, tag 1 /
    // 2, ever hold a structure object there; build_pad33..79 have no drag handler).
    const bool can_drag = gp.unit_pad || (gp.index <= 32 && (gp.tag == 1 || gp.tag == 2));
    ps.draggable = can_drag && !foreign && gp.object != 0 && draggable;
    ps.build_target = !gp.unit_pad && gp.index <= 32;
    ps.planet = planet;
    const bool dragging = drag_.active && drag_.fleet_index >= kMapOrbitIndex;
    const bool pulse = dragging && drop(drag_, {.pad = &ps}, ctrl_);
    const bool building = drag_.fleet_index == kMapBuildPadIndex;
    const bool other_group = dragging && (building ? gp.unit_pad : ps.build_target);
    const bool disabled = !pulse && (foreign || gp.object == 0 || other_group);
    add_pad(std::move(ps));
    return {disabled, pulse, map_pulse_start_};
}

bool GalacticFleetOrganiser::order_stack(const StackHit& sh, Button b, std::vector<commands::EventData>& out) {
    if (sh.land || !sh.destination || !orders_slot(b)) return false;
    selected_order(sh, &out);
    return true;  // A move click consumes the selection click even if no unit moves.
}

bool GalacticFleetOrganiser::selected_order(const StackHit& sh, std::vector<commands::EventData>* out) const {
    if (sh.land || !sh.destination) return false;
    bool valid = false;
    const auto target = sh.target();
    for (const auto& source : slot_sources_) {
        if (source.shared_slot) {
            if (target.planet == source.planet && target.slot == 0) continue;
            const auto same = [&](const auto& s) { return s.shared_slot && s.planet == source.planet; };
            if (&*std::find_if(slot_sources_.begin(), slot_sources_.end(), same) != &source) continue;
            if (!galactic_slot_drop(source, target, selected_id_, nullptr)) continue;
            if (!out) return true;
            for (const auto& other : slot_sources_)
                if (same(other) && other.fleet != source.fleet)
                    out->push_back(fleet_management_event(commands::kFleetMerge, source.fleet, other.fleet, commands::kNoObject));
        }
        if (galactic_slot_drop(source, target, selected_id_, out)) valid = true;
    }
    return valid;
}

GalacticFleetOrganiser::Hit GalacticFleetOrganiser::pick(const HudCanvas& canvas, int32_t component, Vec2f px) const {
    if (component < 0) {
        const int32_t i = galactic_planet_at(planet_px_, px.x, px.y);
        return {.world = true, .planet = i >= 0 ? &planet_px_[static_cast<size_t>(i)] : nullptr};
    }
    if (const auto* pad = pad_of(component)) return {.pad = pad};
    if (const auto* stack = stack_at(canvas, component, px.x, px.y)) return {.stack = stack};
    const Vec2f c = canvas.pixel_to_canvas(px.x + 0.5f, px.y + 0.5f);
    for (auto i = ability_rows_.rbegin(); i != ability_rows_.rend(); ++i)
        if (component == i->component && c.x >= i->min.x && c.x <= i->max.x && c.y >= i->min.y && c.y <= i->max.y)
            return {.ability = &*i};
    return {};
}

GalacticDrag GalacticFleetOrganiser::source(const Hit& hit, const ComponentTable& table, const HudButtons& buttons) const {
    GalacticDrag drag;
    if (const auto* p = hit.pad; p && p->draggable) {
        drag.origin = p->planet;
        drag.map_marker = p->map_marker;
        drag.map_tag = p->map_tag;
        drag.component = p->component;
        drag.fleet_index = p->fleet_index;
        drag.fleet = p->fleet;
        drag.unit = p->unit;
        drag.no_lead = p->no_lead;
        drag.icon = p->icon;
        // #763: the pad's units and its text (its count, as last drawn), and its Stackable flag (+0x3e1 bit 0x10).
        drag.stack = p->select;
        if (const ButtonRuntime* br = buttons.find_state(static_cast<uint32_t>(p->component))) drag.text = br->text;
        const CommandBarComponent& pc = table[static_cast<size_t>(p->component)];
        drag.stackable = data::parse_flag_char(pc.raw_value("STACKABLE"));
        drag.can_drag_stack = data::parse_flag_char(pc.raw_value("CAN_DRAG_STACK"));  // +0x3e4 bit 0x02
    } else if (const auto* stack = hit.stack; stack && stack->draggable) {
        drag.component = stack->component;
        const bool garrison = stack->land;
        drag.fleet_index = garrison ? -1 : kMapFleetIndex;
        drag.fleet = garrison ? 0 : stack->fleet;
        drag.unit = 0;
        drag.planet = stack->planet;
        drag.icon = stack->icon;
        drag.layers = stack->layers;
        drag.tint = stack->tint;
        drag.merged_fleets = stack->merged_fleets;
    }
    return drag;
}

bool GalacticFleetOrganiser::update(const RoutedInput& routed, bool ctrl, double now, const HudCanvas& canvas,
                                    const ComponentTable& table, const HudButtons& buttons,
                                    std::vector<commands::EventData>& out, std::vector<HudAction>* actions) {
    bool dropped = false;
    ctrl_ = ctrl;
    const Vec2f cur{static_cast<float>(routed.world.mouse_x), static_cast<float>(routed.world.mouse_y)};
    for (const HudPointerEvent& e : routed.hud) {
        if (e.button != Button::Left) continue;
        if (e.kind == HudPointerEvent::Kind::Press) {
            press_.px = {static_cast<float>(e.x), static_cast<float>(e.y)};
            press_.source = source(pick(canvas, e.component, press_.px), table, buttons);
        } else if (e.kind == HudPointerEvent::Kind::Release) {
            if (drag_.active) {
                drag_.cursor_px = {static_cast<float>(e.x), static_cast<float>(e.y)};
                drag_.over_component = e.component;
                const Hit hit = pick(canvas, e.component, drag_.cursor_px);
                const size_t sent = out.size();
                drop(drag_, hit, ctrl, &out, actions);
                dropped = true;
                // #767: every unit the drop moved pops in at its new pad (0x3cf7d0 and the organiser drops set record
                // +0x30 on each moved unit). Organiser and land-force drags only: a map pad drag is not traced.
                if (out.size() > sent && drag_.unit != 0 && drag_.fleet_index < kMapFleetIndex) {
                    const bool stack = ctrl_ && drag_.stackable;
                    for (const uint32_t u : stack && !drag_.stack.empty() ? drag_.stack : std::vector<uint32_t>{drag_.unit})
                        pops_.push_back({u, drag_.fleet, now});
                }
            }
            cancel_drag();
        }
    }
    if (press_.source.component >= 0 && !drag_.active && routed.owner[static_cast<size_t>(Button::Left)] == PointerTarget::Hud &&
        std::hypot(cur.x - press_.px.x, cur.y - press_.px.y) > static_cast<float>(kDragThresholdPx)) {
        drag_ = std::move(press_.source);
        drag_.active = true;
    }
    if (!drag_.active) return dropped;
    drag_.cursor_px = cur;
    drag_.over_component = routed.hover_component;
    // #763 0x2f6c30 / 0x2f6bc0 [H]: +0x7dd = Ctrl held && the dragged pad's Can_Drag_Stack (+0x3e4 bit 0x02).
    drag_.whole_stack = ctrl_ && drag_.can_drag_stack;
    const Hit hit = pick(canvas, drag_.over_component, cur);
    drag_.valid = drop(drag_, hit, ctrl);
    const auto* over = hit.pad;
    drag_.over_fleet = drag_.valid && over && over->fleet_index >= 0 && over->fleet_index < kMapFleetIndex &&
                       over->fleet != drag_.fleet;
    // #623 over_planet indexes the frame's planets (GalacticPlanetScreen::index), not planet_px_ (the planets on screen).
    drag_.over_planet = hit.planet ? static_cast<int32_t>(hit.planet->index) : -1;
    // Over a fleet slot (an empty oval or a fleet button): its planet counts as the planet under the cursor.
    drag_.over_slot = -1;
    drag_.over_slot_planet = drag_.over_slot_fleet = 0;
    if (const auto* sh = hit.stack) {
        drag_.over_slot = sh->slot;
        drag_.over_slot_planet = sh->planet;
        drag_.over_slot_fleet = sh->fleet;
        for (const GalacticPlanetScreen& s : planet_px_)
            if (s.planet == sh->planet) drag_.over_planet = static_cast<int32_t>(s.index);
    }
    return dropped;
}

bool GalacticFleetOrganiser::drop(const GalacticDrag& drag, const Hit& hit, bool ctrl,
                                  std::vector<commands::EventData>* out, std::vector<HudAction>* actions) {
    const size_t sent = out ? out->size() : 0;
    if (!resolve(drag, hit, ctrl, out, actions)) return false;
    // #1478 (0x3d02e0 / 0x3d1490 -> 0x3d5050 [H]): a slot-0 button's fleets merge into the dragged one before the
    // drop's order, so the whole slot moves. A landing (0x3d62a0) is the dragged fleet's alone.
    if (out && out->size() > sent && drag.unit == 0 && !(hit.stack && hit.stack->land)) {
        std::vector<commands::EventData> merges;
        for (const uint32_t f : drag.merged_fleets)
            if (f != 0 && f != drag.fleet)
                merges.push_back(fleet_management_event(commands::kFleetMerge, drag.fleet, f, commands::kNoObject));
        out->insert(out->begin() + static_cast<std::ptrdiff_t>(sent), merges.begin(), merges.end());
    }
    return true;
}

bool GalacticFleetOrganiser::resolve(const GalacticDrag& drag, const Hit& hit, bool ctrl,
                                     std::vector<commands::EventData>* out, std::vector<HudAction>* actions) {
    const PadSlot* over = hit.pad;
    if (drag.fleet_index >= kMapOrbitIndex) return map_drop(drag, over, out);
    if (drag.origin && drag.origin != selected_id_) return false;
    if (over && (over->planet != selected_id_ || over->fleet_index >= kMapFleetIndex || over->map_window)) return false;
    const bool from_fleet = drag.fleet_index >= 0;
    const bool garrison = !from_fleet && drag.unit == 0;  // #1822: from the map, onto fleet slots and planets only
    if (garrison && over) return false;
    // #613 the organiser rules (galactic_organiser_drop). #763 0x3d0790 [H]: with Ctrl held and the
    // dragged pad Stackable, the whole stack moves (Ctrl as it is now, +0x21a9); otherwise the one unit.
    GalacticOrganiserDrag source{from_fleet, drag.fleet, drag.unit, drag.planet, {}};
    if (ctrl && drag.stackable && drag.unit != 0) source.stack = drag.stack;
    using Target = GalacticDropTarget;
    if (over && over->fleet_index >= 0) {  // onto a fleet pad
        if (over->lead_pad) return lead_drop(drag, *over, out);  // #515
        if (!over->foreign && drag.fleet != 0 && drag.fleet_index == over->fleet_index &&
            (over->empty || over->fleet == drag.fleet))
            return reorder_stack(drag, *over, out != nullptr);
        // an empty pane k: a new fleet in slot k (legacy docs/re/UI.md §7.2, §7.3)
        if (!over->foreign && over->empty && over->fleet == 0) {
            const Target slot{Target::Kind::Slot, 0, false, false, over->planet, over->fleet_index};
            return galactic_slot_drop(source, slot, selected_id_, out);
        }
        if (!galactic_organiser_drop(source, Target{Target::Kind::Fleet, over->fleet, over->foreign}, selected_id_, out)) return false;
        if (out && over->empty && source.from_fleet && source.unit != 0) remember_transfer(*over, source);
        return true;
    }
    if (over) return galactic_organiser_drop(source, Target{Target::Kind::LandForces}, over->planet, out);
    if (const auto* sh = hit.stack) {
        if (!sh->destination) return false;
        if (sh->land) return galactic_organiser_drop(source, Target{Target::Kind::LandForces}, sh->planet, out);
        return galactic_slot_drop(source, sh->target(), selected_id_, out);
    }
    if (const auto* row = hit.ability) {
        if (drag.fleet_index != kMapFleetIndex) return false;
        if (row->planet != drag.planet) {
            if (out) out->push_back(commands::ev::move_object_to_object(drag.fleet, row->planet));
        } else if (out && actions) {
            actions->emplace_back(hud_act::FleetAbilityDrop{drag.fleet, row->planet}, row->component, row->name);
        }
        return true;
    }
    if (!hit.world || !(from_fleet || garrison)) return false;
    Target world{Target::Kind::World};
    if (hit.planet) {
        world.on_planet = true;
        world.planet = hit.planet->planet;
        if (drag.landing && world.planet == drag.planet) world.kind = Target::Kind::LandForces;
    }
    return galactic_organiser_drop(source, world, selected_id_, out);
}

// #515 (legacy docs/re/UI.md §7.4, header-pad drop 0x3d63f0): a unit dragged from an own pane onto an own pane's header pad
// becomes that fleet's lead. From another pane it first merges into the pad's fleet (0x3d0790); then every lead of the
// pad's pane is cleared (0x3ccdd0: GUI index 999 -> -1) and the unit gets index 999 (SetGUIIndex). Refused: a unit whose
// type has the always-deployed property (retail: a HUD message and sound; [port] no message: presentation only, the drop
// is refused either way, tier 3), a whole fleet, a land or map drag, the pad's own lead, and [port] a pane without a fleet
// (retail's empty header pad is not traced as a target; there is no fleet to lead, so no state changes).
bool GalacticFleetOrganiser::lead_drop(const GalacticDrag& drag, const PadSlot& over,
                                       std::vector<commands::EventData>* out) const {
    if (over.foreign || over.fleet == 0 || over.fleet_index < 0 || over.fleet_index >= 3) return false;
    if (drag.fleet_index < 0 || drag.fleet_index >= 3 || drag.unit == 0 || drag.no_lead || drag.unit == over.unit) return false;
    if (!out) return true;
    galactic_lead_events(drag.fleet, drag.unit, over.fleet, drag.fleet_index != over.fleet_index,
                         pane_leads_[static_cast<size_t>(over.fleet_index)], *out);
    return true;
}

void galactic_lead_events(uint32_t from, uint32_t unit, uint32_t to, bool merge, std::span<const uint32_t> leads,
                          std::vector<commands::EventData>& out) {
    if (merge) out.push_back(fleet_management_event(commands::kFleetMerge, to, from, unit));
    for (const uint32_t u : leads)
        if (u != unit) out.push_back(commands::ev::set_gui_index(u, commands::kNoGuiIndex));
    out.push_back(commands::ev::set_gui_index(unit, commands::kPathfinderGuiIndex));
}

bool GalacticFleetOrganiser::map_drop(const GalacticDrag& drag, const PadSlot* over,
                                      std::vector<commands::EventData>* out) const {
    if (!over || over->foreign || map_planet_ == 0 || drag.origin != map_planet_ || over->planet != map_planet_ ||
        drag.unit == 0 || over->component == drag.component) return false;
    constexpr uint32_t kNone = commands::kNoObject;
    const auto emit = [out](commands::EventData e) {
        if (out) out->push_back(std::move(e));
        return true;
    };
    const auto marker = [&](uint32_t object, int32_t m) { return emit(commands::ev::set_marker_id(object, m)); };
    // A launch into a new fleet at this planet (§6.2 rules 2 and 4: op 4 launch + op 0 form, one command here) that also
    // forgets the unit's marker.
    const auto launch = [&](uint32_t unit) {
        emit(fleet_management_event(commands::kFleetMoveNew, map_planet_, kNone, unit, map_planet_));
        return marker(unit, -1);
    };
    if (drag.fleet_index == kMapOrbitIndex) {  // rules 1 and 2: land the stack's representative
        const bool to_pad = over->fleet_index == kMapUnitPadIndex;
        if (!over->map_window && !to_pad) return false;
        bool any = false;
        if (to_pad) any = marker(drag.unit, over->map_marker);  // rule 2: the pad it is to stand on
        if (!map_surface_full_) any = emit(fleet_management_event(commands::kFleetLand, map_planet_, drag.fleet, drag.unit));
        if (to_pad && over->unit != 0) any = launch(over->unit);  // the pad's occupant goes to orbit
        return any;
    }
    if (drag.fleet_index == kMapUnitPadIndex) {
        if (over->fleet_index == kMapOrbitIndex) return launch(drag.unit);  // rule 4
        if (over->fleet_index != kMapUnitPadIndex) return false;
        marker(drag.unit, over->map_marker);  // rule 3: the units swap pads (an empty target just takes it)
        if (over->unit != 0) marker(over->unit, drag.map_marker);
        return true;
    }
    if (drag.fleet_index == kMapBuildPadIndex) {  // rule 5: In / Out structures swap or move, same tag 1 or 2 only
        if (over->fleet_index != kMapBuildPadIndex || over->map_tag != drag.map_tag || (drag.map_tag != 1 && drag.map_tag != 2))
            return false;
        if (!over->build_target) return false;
        marker(drag.unit, over->map_marker);
        if (over->unit != 0) marker(over->unit, drag.map_marker);
        return true;
    }
    return false;
}

}  // namespace alamo::ui
