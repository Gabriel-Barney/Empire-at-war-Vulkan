// The orders a galactic drop issues (galactic_organiser.hpp, "Drop rules" and "Fleet-slot drops").
#include "alamo/ui/galactic_organiser.hpp"

#include <utility>
#include <vector>

namespace alamo::ui {

// The slot a new fleet should take (payload `b`, galactic campaign.hpp "kFleetSlot").
static commands::EventData with_slot_request(commands::EventData e, int32_t slot) {
    if (slot >= 0) e.set("b", static_cast<uint32_t>(slot));
    return e;
}

// The order a drop on a fleet slot issues (rules: galactic_organiser.hpp, "Fleet-slot drops"); out = nullptr only tests it.
bool galactic_slot_drop(const GalacticOrganiserDrag& d, const GalacticDropTarget& sh, uint32_t selected,
                        std::vector<commands::EventData>* out) {
    constexpr uint32_t kNone = commands::kNoObject;
    const bool land = !d.from_fleet;
    const uint32_t home = d.planet != 0 ? d.planet : selected;  // the dragged fleet's / unit's planet
    const uint32_t unit = d.unit != 0 ? d.unit : kNone;
    const bool empty = sh.fleet == 0 || sh.fleet == kNone;
    if (sh.planet == 0 || home == 0) return false;
    if (land && d.unit == 0 && d.planet == 0) return false;  // a map garrison (#1822) names its planet, not a unit
    if (sh.planet == home) {
        if (!empty) {
            if (sh.foreign || sh.fleet == d.fleet) return false;
            if (!out) return true;
            // #763: a Ctrl drop of a Stackable pad merges / launches every unit of its stack (0x3e0eb0 into that fleet).
            const std::vector<uint32_t> one{unit};
            for (const uint32_t u : d.unit != 0 && !d.stack.empty() ? d.stack : one)
                out->push_back(land ? fleet_management_event(commands::kFleetLaunch, sh.fleet, kNone, u)
                                    : fleet_management_event(commands::kFleetMerge, sh.fleet, d.fleet, u));
            return true;
        }
        if (!land && d.unit == 0) {  // re-slot the whole fleet
            if (out) out->push_back(fleet_management_event(commands::kFleetSlot, home, d.fleet, kNone, kNone, static_cast<uint8_t>(sh.slot)));
            return true;
        }
        if (out) {
            // The unit becomes a new fleet in that slot: detach from its fleet, or launch from the surface (op 6 with the
            // destination = its own planet); the slot rides in the payload's `b` and the sim gives it to the new fleet.
            out->push_back(with_slot_request(land ? fleet_management_event(commands::kFleetMoveNew, home, kNone, unit, home)
                                                  : fleet_management_event(commands::kFleetDetach, home, d.fleet, unit),
                                             sh.slot));
        }
        return true;
    }
    // Another planet: a move order through the command stream (the sim splits a unit off its fleet).
    if (out) {
        // [inferred] the slot chosen (an empty one, or an own fleet's: merge on arrival) is the sim's to apply on arrival;
        // an enemy fleet's slot is no choice.
        const bool choose = sh.slot >= 0 && (empty || !sh.foreign);
        if (land || d.unit != 0) {  // the unit becomes a new fleet that moves (op 6; `b` = its slot at the destination)
            commands::EventData e = fleet_management_event(commands::kFleetMoveNew, home, land ? kNone : d.fleet, unit, sh.planet);
            out->push_back(choose ? with_slot_request(std::move(e), sh.slot) : std::move(e));
        } else {
            if (choose)  // op 8 with a destination planet: the slot it takes on arrival, ahead of the move order
                out->push_back(fleet_management_event(commands::kFleetSlot, home, d.fleet, kNone, sh.planet, static_cast<uint8_t>(sh.slot)));
            out->push_back(commands::ev::move_object_to_object(d.fleet, sh.planet));
        }
    }
    return true;
}

bool galactic_organiser_drop(const GalacticOrganiserDrag& d, const GalacticDropTarget& t, uint32_t selected,
                             std::vector<commands::EventData>* out) {
    constexpr uint32_t kNone = commands::kNoObject;
    const auto emit = [out](commands::EventData e) {
        if (out) out->push_back(std::move(e));
        return true;
    };
    const uint32_t unit = d.unit != 0 ? d.unit : kNone;
    // #763: a Ctrl drop of a Stackable pad sends the row's command for every unit of the stack.
    const auto each_unit = [&](decltype(commands::kFleetMerge) op, uint32_t target, uint32_t fleet) {
        if (d.unit == 0 || d.stack.empty()) return emit(commands::fleet_management_event(op, target, fleet, unit));
        for (const uint32_t u : d.stack) emit(commands::fleet_management_event(op, target, fleet, u));
        return true;
    };
    switch (t.kind) {
        case GalacticDropTarget::Kind::Fleet:  // onto a fleet pad
            if (t.foreign) return false;       // a foreign pad is no drop target (legacy docs/re/UI.md §7.2)
            if (t.fleet == d.fleet) return false;
            if (d.from_fleet) return each_unit(commands::kFleetMerge, t.fleet, d.fleet);
            return each_unit(commands::kFleetLaunch, t.fleet, kNone);
        case GalacticDropTarget::Kind::LandForces:  // onto the land forces (a map fleet: only at the selected planet)
            if (d.from_fleet && selected != 0 && (d.planet == 0 || d.planet == selected))
                return each_unit(commands::kFleetLand, selected, d.fleet);
            return false;
        case GalacticDropTarget::Kind::World:
            if (!d.from_fleet) {  // a land unit into the world: nothing; a map garrison goes to another planet, for slot 2 (0x3d51f0)
                if (d.unit != 0 || !t.on_planet || t.planet == d.planet) return false;
                return emit(with_slot_request(fleet_management_event(commands::kFleetMoveNew, d.planet, kNone, kNone, t.planet), 2));
            }
            if (t.on_planet) {
                if (d.unit != 0) return emit(commands::ev::move_object_to_object(d.unit, t.planet));
                if (t.planet != (d.planet != 0 ? d.planet : selected)) return emit(commands::ev::move_object_to_object(d.fleet, t.planet));
                return false;
            }
            if (d.unit != 0 && selected != 0) return emit(fleet_management_event(commands::kFleetDetach, selected, kNone, d.unit));
            return false;
        case GalacticDropTarget::Kind::Slot: return galactic_slot_drop(d, t, selected, out);
        case GalacticDropTarget::Kind::Other: break;
    }
    return false;
}

}  // namespace alamo::ui
