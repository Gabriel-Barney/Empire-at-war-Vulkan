#include "alamo/ui/galactic_organiser.hpp"

#include <algorithm>
#include <iterator>
#include <utility>

namespace alamo::ui {

GalacticFleetOrganiser::Pane GalacticFleetOrganiser::arrange(size_t fl, std::span<const GalacticFleet* const> in_pane,
                                                              bool orbit_local) {
    const GalacticFleet* lead_fleet = nullptr;
    const GalacticFleetSlot* lead = nullptr;
    for (const GalacticFleet* gf : in_pane) {
        if (!gf->enemy)
            for (const GalacticFleetSlot& u : gf->units)
                if (u.lead && u.object != 0) pane_leads_[fl].push_back(u.object);
        if (!lead && (lead = galactic_fleet_lead(gf->units)) != nullptr) lead_fleet = gf;
    }
    // legacy docs/re/UI.md §7.3: the pads without a stack show (empty, as drop targets) only while something is dragged.
    // #1151 (0x3e1ca0, 0x3e29e3 [H]): in the foreign-orbit layout pane 0 (q1, the other players' fleets) hides its empty
    // pads even then; the own-orbit layout (0x3e2dd1..0x3e2e7d) shows them on all three panes.
    const bool empty_targets = drag_.active && (orbit_local || fl != 0);
    const size_t count = panes_[fl].size();
    std::vector<FleetStack> result(count);
    std::vector<FleetStack> pending;
    std::vector<GalacticUnitStack> stacks;
    for (const GalacticFleet* fleet : in_pane) {
        stacks.clear();
        galactic_unit_stacks(fleet->units, fleet == lead_fleet ? lead : nullptr, stacks);
        for (auto& stack : stacks) {
            size_t dest = count;
            if (!fleet->enemy) {
                for (uint32_t unit : stack.members) {
                    const auto it = order_.find({fleet->fleet, unit});
                    if (it == order_.end()) continue;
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
    return {lead_fleet, lead, std::move(result), empty_targets};
}

bool GalacticFleetOrganiser::reorder_stack(const GalacticDrag& drag, const PadSlot& target, bool commit) {
    const PadSlot* source = pad_of(drag.component);
    if (!source || source->lead_pad || source->foreign || !source->draggable || source->unit == 0 || source->unit != drag.unit ||
        source->fleet != drag.fleet || source->fleet_index != drag.fleet_index || source->component == target.component) return false;
    const auto& slots = panes_[static_cast<size_t>(source->fleet_index)];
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
    std::erase_if(order_, [&](const auto& entry) { return entry.first.first == source->fleet; });
    for (size_t i = 0; i < slots.size(); ++i) {
        const PadSlot* p = pad_of(slots[i]);
        if (!p || p->empty || p->foreign) continue;
        const auto index = p == source ? static_cast<uint32_t>(dest - slots.begin()) : static_cast<uint32_t>(i);
        for (uint32_t unit : p->select) order_[{p->fleet, unit}] = index;
    }
    return true;
}

void GalacticFleetOrganiser::remember_transfer(const PadSlot& target, const GalacticOrganiserDrag& source) {
    const auto& slots = panes_[static_cast<size_t>(target.fleet_index)];
    const auto dest = std::find(slots.begin(), slots.end(), target.component);
    if (dest == slots.end()) return;
    const auto index = static_cast<uint32_t>(dest - slots.begin());
    order_[{target.fleet, source.unit}] = index;
    for (uint32_t unit : source.stack) order_[{target.fleet, unit}] = index;
}

void GalacticFleetOrganiser::write_fleet_order(ByteWriter& w) const {
    if (order_.empty()) return;
    w.u32(static_cast<uint32_t>(order_.size()));
    for (const auto& [key, pad] : order_) w.u32(key.first).u32(key.second).u32(pad);
}

bool GalacticFleetOrganiser::read_fleet_order(ByteReader& r) {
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
    order_ = std::move(order);
    return true;
}

}  // namespace alamo::ui
