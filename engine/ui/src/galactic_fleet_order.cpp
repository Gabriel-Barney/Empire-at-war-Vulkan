#include "alamo/ui/galactic_hud.hpp"

#include <algorithm>
#include <iterator>
#include <utility>

namespace alamo::ui {

std::vector<GalacticHud::FleetStack> GalacticHud::FleetLayout::arrange(std::span<const GalacticFleet* const> fleets,
                                                                      const GalacticFleet* lead_fleet,
                                                                      const GalacticFleetSlot* lead, size_t count) const {
    std::vector<FleetStack> result(count);
    std::vector<FleetStack> pending;
    std::vector<GalacticUnitStack> stacks;
    for (const GalacticFleet* fleet : fleets) {
        stacks.clear();
        galactic_unit_stacks(fleet->units, fleet == lead_fleet ? lead : nullptr, stacks);
        for (auto& stack : stacks) {
            size_t dest = count;
            if (!fleet->enemy) {
                for (uint32_t unit : stack.members) {
                    const auto it = order.find({fleet->fleet, unit});
                    if (it == order.end()) continue;
                    const uint32_t pad = it->second;
                    if (pad >= count || result[pad].fleet) continue;
                    dest = pad;
                    break;
                }
            }
            FleetStack value{fleet, std::move(stack.slot), std::move(stack.members)};
            if (dest < count) result[dest] = std::move(value);
            else pending.push_back(std::move(value));
        }
    }
    size_t next = 0;
    for (auto& slot : result)
        if (!slot.fleet && next < pending.size()) slot = std::move(pending[next++]);
    return result;
}

bool GalacticHud::reorder_stack(const PadSlot& target, bool commit) {
    const PadSlot* source = pad_of(drag_.component);
    if (!source || source->lead_pad || source->foreign || !source->draggable || source->unit == 0 || source->unit != drag_.unit ||
        source->fleet != drag_.fleet || source->fleet_index != drag_.fleet_index || source == &target) return false;
    const auto& slots = organiser_.pads[static_cast<size_t>(source->fleet_index)];
    auto dest = std::find(slots.begin(), slots.end(), target.component);
    if (dest == slots.end()) return false;
    // FoC 0x3cb630 searches below the occupied pad first. A stack still occupies its old pad and stays together.
    if (!target.empty) {
        if (source->select.size() != 1) return false;
        const auto free = [&](int32_t component) {
            const PadSlot* p = pad_of(component);
            return p && (p->empty || p == source);
        };
        const auto before = std::find_if(std::make_reverse_iterator(dest), slots.rend(), free);
        dest = before != slots.rend() ? before.base() - 1 : std::find_if(dest + 1, slots.end(), free);
        if (dest == slots.end() || *dest == source->component) return false;
    }
    if (!commit) return true;
    // Replace the old layout so a returning lead cannot override a more recent stack position.
    std::erase_if(organiser_.order, [&](const auto& entry) { return entry.first.first == source->fleet; });
    for (size_t i = 0; i < slots.size(); ++i) {
        const PadSlot* p = pad_of(slots[i]);
        if (!p || p->empty || p->foreign) continue;
        const auto index = p == source ? static_cast<uint32_t>(dest - slots.begin()) : static_cast<uint32_t>(i);
        for (uint32_t unit : p->select) organiser_.order[{p->fleet, unit}] = index;
    }
    return true;
}

void GalacticHud::remember_transfer(const PadSlot& target, const GalacticOrganiserDrag& source) {
    const auto& slots = organiser_.pads[static_cast<size_t>(target.fleet_index)];
    const auto dest = std::find(slots.begin(), slots.end(), target.component);
    if (dest == slots.end()) return;
    const auto index = static_cast<uint32_t>(dest - slots.begin());
    organiser_.order[{target.fleet, source.unit}] = index;
    for (uint32_t unit : source.stack) organiser_.order[{target.fleet, unit}] = index;
}

void GalacticHud::write_fleet_order(ByteWriter& w) const {
    if (organiser_.order.empty()) return;
    w.u32(static_cast<uint32_t>(organiser_.order.size()));
    for (const auto& [key, pad] : organiser_.order) w.u32(key.first).u32(key.second).u32(pad);
}

bool GalacticHud::read_fleet_order(ByteReader& r) {
    clear_fleet_order();
    if (r.done()) return r.ok();  // saves without a reorder
    uint32_t count = 0;
    if (!r.count(count, 12)) return false;
    FleetOrder order;
    for (uint32_t i = 0; i < count; ++i) {
        const std::pair key{r.u32(), r.u32()};
        if (!order.emplace(key, r.u32()).second) return false;
    }
    if (!r.ok() || !r.done()) return false;
    organiser_.order = std::move(order);
    return true;
}

}  // namespace alamo::ui
