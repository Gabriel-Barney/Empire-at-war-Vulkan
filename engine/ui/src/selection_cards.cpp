#include <algorithm>
#include <map>
#include <string>

#include "alamo/ui/tactical_hud.hpp"

namespace alamo::ui {

namespace {
constexpr float kPairShift = -14.0f;  // 0x30e660 [H]: both buttons of a block with two abilities move this far left

std::vector<uint32_t> capped(std::vector<uint32_t> ids, size_t n = 127) {
    if (ids.size() > n) ids.resize(n);
    return ids;
}

const HudAbility* find_ability(std::span<const HudAbility> list, uint8_t type) {
    const auto it = std::find_if(list.begin(), list.end(), [&](const HudAbility& a) { return type != 0 && a.ability_type == type; });
    return it != list.end() ? &*it : nullptr;
}

// Adds `list`, the abilities of `ids`, to the buttons: one per type, ready when any unit is, active when any is.
void merge_abilities(std::vector<HudAbilityButton>& buttons, std::span<const uint32_t> ids, std::span<const HudAbility> list, size_t max) {
    for (const HudAbility& a : list) {
        auto it = std::find_if(buttons.begin(), buttons.end(),
                               [&](const HudAbilityButton& s) { return s.ability.ability_type == a.ability_type; });
        if (it == buttons.end()) {
            if (buttons.size() >= max) continue;
            it = buttons.insert(buttons.end(), {a, {}});
        } else {
            it->ability.recharge = std::max(it->ability.recharge, a.recharge);
            it->ability.active = it->ability.active || a.active;
            it->ability.autofire = it->ability.autofire || a.autofire;
            it->ability.enabled = it->ability.enabled || a.enabled;
        }
        it->users.insert(it->users.end(), ids.begin(), ids.end());
    }
}

void sort_users(std::vector<HudAbilityButton>& buttons) {
    for (HudAbilityButton& b : buttons) std::sort(b.users.begin(), b.users.end());
}

// One selected object of retail's: a unit, or a squadron or squad as a whole.
struct Entry {
    SelectedGroup group;
    std::vector<HudAbility> abilities;
    uint8_t ability[2] = {0, 0};
};
// The entries that may share a card: the same type in the same state of the first ability (0x2de9f0 [H]).
struct Stack {
    std::vector<Entry> entries;
    uint8_t ability = 0;
    int state = 0;
    bool folded = false;  // one card for all of them
    size_t cards() const { return folded ? 1 : entries.size(); }
};

std::vector<Entry> selected_entries(std::span<const HudUnit> units, std::span<const HudTypeInfo> types) {
    std::vector<Entry> out;
    std::map<uint32_t, size_t> teams;  // lookup only
    for (const HudUnit& u : units) {
        if (!u.selected) continue;
        const bool team = u.team != 0 && u.team_type < types.size() && types[u.team_type].homogeneous;
        if (team) {
            if (const auto [it, fresh] = teams.try_emplace(u.team, out.size()); !fresh) {
                SelectedGroup& g = out[it->second].group;
                g.ids.push_back(u.id);
                g.health += u.health;
                continue;
            }
        }
        SelectedGroup& g = out.emplace_back().group;
        // A team without its own picture has the member's picture and abilities [port].
        g.type = team && !types[u.team_type].icon_name.empty() ? u.team_type : u.type;
        g.ids = {u.id};
        g.health = u.health;
        g.shield = team ? -1.0f : u.shield;  // 0x31b590 [H]: a team's card has no shield bar
        g.name = u.name;
        for (size_t k = 0; k < 2 && g.type < types.size(); ++k) out.back().ability[k] = types[g.type].ability_slots[k];
    }
    for (Entry& e : out) {
        e.group.health /= static_cast<float>(e.group.ids.size());
        std::sort(e.group.ids.begin(), e.group.ids.end());
    }
    return out;
}

int ability_state(const HudAbility* a) {
    if (!a) return 0;
    if (a->recharge < 1.0f) return 3;
    return a->active ? 2 : a->enabled ? 1 : 4;
}

// 0x3108b0 [H]: an ability that is on, recharging or on autofire stands in small on the card.
void add_small_abilities(Entry& e) {
    for (size_t k = 0; k < 2; ++k) {
        const HudAbility* a = find_ability(e.abilities, e.ability[k]);
        const int state = ability_state(a);
        if (state == 2 || state == 3 || (a && a->autofire)) e.group.small_abilities[k] = {a->icon, a->recharge, a->autofire};
    }
}
}  // namespace

SelectionCards selection_cards(std::span<const HudUnit> units, std::span<const HudTypeInfo> types, const HudProviders& providers,
                               size_t slots) {
    SelectionCards out;
    std::vector<Stack> stacks;
    std::map<uint8_t, size_t> blocks;  // first ability (0: none) -> its entries, in block order
    for (Entry& e : selected_entries(units, types)) {
        if (providers.abilities) providers.abilities(e.group, e.abilities);
        for (uint8_t& a : e.ability)
            if (!find_ability(e.abilities, a)) a = 0;
        const int state = ability_state(find_ability(e.abilities, e.ability[0]));
        add_small_abilities(e);
        merge_abilities(out.abilities, e.group.ids, e.abilities, 256);
        out.ids.insert(out.ids.end(), e.group.ids.begin(), e.group.ids.end());
        ++blocks[e.ability[0]];
        auto it = std::find_if(stacks.begin(), stacks.end(), [&](const Stack& s) {
            const SelectedGroup& first = s.entries.front().group;
            return s.ability == e.ability[0] && s.state == state && first.type == e.group.type && first.name == e.group.name;
        });
        if (it == stacks.end()) it = stacks.insert(stacks.end(), Stack{{}, e.ability[0], state, false});
        it->entries.push_back(std::move(e));
    }
    std::sort(out.ids.begin(), out.ids.end());
    sort_users(out.abilities);

    // A block takes whole columns of two. While they do not fit, the largest stack becomes one card.
    size_t total = 0;
    for (const auto& [ability, count] : blocks) total += (count + 1) & ~size_t{1};
    while (total > slots) {
        Stack* largest = nullptr;
        for (Stack& s : stacks)
            if (s.cards() > (largest ? largest->entries.size() : 1)) largest = &s;
        if (!largest) break;
        largest->folded = true;
        total -= largest->entries.size() - 1;
    }

    for (const auto& [ability, count] : blocks) {
        if (out.slots.size() % 2 != 0) out.slots.push_back({.health = -1.0f, .cards = 0});  // a new column
        if (out.slots.size() >= slots) break;
        CardBlock block;
        block.first_column = out.slots.size() / 2;
        uint8_t second = 0;
        for (const Stack& s : stacks) {
            if (s.ability != ability) continue;
            for (size_t k = 0; k < s.cards() && out.slots.size() < slots; ++k) {
                SelectedGroup card = s.entries[k].group;
                if (s.folded) {
                    for (size_t n = 1; n < s.entries.size(); ++n) {
                        const std::vector<uint32_t>& ids = s.entries[n].group.ids;
                        card.ids.insert(card.ids.end(), ids.begin(), ids.end());
                    }
                    std::sort(card.ids.begin(), card.ids.end());
                    card.cards = static_cast<uint32_t>(s.entries.size());
                    card.health = card.shield = -1.0f;
                }
                out.slots.push_back(std::move(card));
                second = s.entries[k].ability[1];  // the last card decides the second button
            }
            for (const Entry& e : s.entries) block.ids.insert(block.ids.end(), e.group.ids.begin(), e.group.ids.end());
        }
        std::sort(block.ids.begin(), block.ids.end());
        block.last_column = (out.slots.size() - 1) / 2;
        const uint8_t shown[2] = {ability, second};
        for (size_t k = 0; k < 2; ++k) {
            std::vector<HudAbilityButton> button;
            for (const Stack& s : stacks)
                for (const Entry& e : s.entries)
                    if (const HudAbility* a = s.ability == ability && e.ability[k] == shown[k] ? find_ability(e.abilities, shown[k]) : nullptr)
                        merge_abilities(button, e.group.ids, {a, 1}, 1);
            sort_users(button);
            for (HudAbilityButton& b : button)
                out.buttons.push_back({std::move(b), block.first_column + block.last_column + k, second != 0 ? kPairShift : 0.0f});
        }
        out.blocks.push_back(std::move(block));
    }
    return out;
}

SelectionCards fleet_selection_cards(std::span<const HudUnit> units, std::span<const HudFleetGroup> fleets, const HudProviders& providers,
                                     size_t slots, size_t buttons) {
    SelectionCards out;
    out.slots = group_selection_fleets(units, fleets, slots);
    for (const SelectedGroup& g : out.slots) out.ids.insert(out.ids.end(), g.ids.begin(), g.ids.end());
    std::sort(out.ids.begin(), out.ids.end());
    out.abilities = selection_ability_buttons(out.slots, providers, buttons);
    for (size_t i = 0; i < out.abilities.size(); ++i) out.buttons.push_back({out.abilities[i], i, 0.0f});
    if (!out.buttons.empty()) out.blocks.push_back({0, (out.buttons.size() - 1) / 2, out.ids});
    return out;
}

std::vector<uint32_t> card_select_ids(const SelectionCards& cards, size_t slot, bool shift, bool ctrl) {
    const SelectedGroup& card = cards.slots[slot];
    if (!shift && !ctrl && card.cards == 1 && cards.blocks.size() > 1)
        for (const CardBlock& b : cards.blocks)
            if (slot / 2 >= b.first_column && slot / 2 <= b.last_column) return capped(b.ids);
    return portrait_select_ids(card, cards.ids, shift, ctrl);
}

std::vector<SelectedGroup> group_selection(std::span<const HudUnit> units, size_t max_groups) {
    std::vector<SelectedGroup> groups;
    std::map<std::pair<uint32_t, std::u32string>, size_t> by_type;  // lookup only: (type, name)
    std::vector<double> hsum, ssum;
    std::vector<uint32_t> scount;
    for (const HudUnit& u : units) {  // ascending id: first occurrence = lowest id
        if (!u.selected) continue;
        auto it = by_type.find({u.type, u.name});
        if (it == by_type.end()) {
            if (groups.size() >= max_groups) continue;
            it = by_type.emplace(std::pair{u.type, u.name}, groups.size()).first;
            groups.push_back(SelectedGroup{u.type, {}, 1.0f, -1.0f});
            groups.back().name = u.name;
            groups.back().cards = 0;
            hsum.push_back(0.0);
            ssum.push_back(0.0);
            scount.push_back(0);
        }
        const size_t g = it->second;
        groups[g].ids.push_back(u.id);
        ++groups[g].cards;
        hsum[g] += u.health;
        if (u.shield >= 0.0f) {
            ssum[g] += u.shield;
            ++scount[g];
        }
    }
    for (size_t g = 0; g < groups.size(); ++g) {
        std::sort(groups[g].ids.begin(), groups[g].ids.end());
        groups[g].health = static_cast<float>(hsum[g] / static_cast<double>(groups[g].ids.size()));
        if (scount[g]) groups[g].shield = static_cast<float>(ssum[g] / static_cast<double>(scount[g]));
    }
    return groups;
}

std::vector<SelectedGroup> group_selection_fleets(std::span<const HudUnit> units, std::span<const HudFleetGroup> fleets,
                                                  size_t slots) {
    std::vector<SelectedGroup> out;
    std::vector<bool> taken(units.size(), false);
    std::vector<HudUnit> part;
    const auto add = [&out](std::vector<SelectedGroup> gs, uint16_t fleet) {
        for (SelectedGroup& g : gs) {
            g.fleet = fleet;
            out.push_back(std::move(g));
        }
    };
    for (const HudFleetGroup& f : fleets) {  // each group's selected members, by type
        part.clear();
        for (size_t i = 0; i < units.size(); ++i)
            if (units[i].selected && !taken[i] && std::binary_search(f.members.begin(), f.members.end(), units[i].id)) {
                part.push_back(units[i]);
                taken[i] = true;
            }
        add(group_selection(part), f.id);
    }
    part.clear();
    for (size_t i = 0; i < units.size(); ++i)
        if (units[i].selected && !taken[i]) part.push_back(units[i]);
    add(group_selection(part), 0);
    fold_selection_overflow(out, slots);
    return out;
}

void fold_selection_overflow(std::vector<SelectedGroup>& groups, size_t slots) {
    if (slots == 0 || groups.size() <= slots) return;
    SelectedGroup rest;  // "+N": every unit from the last slot on
    rest.overflow = true;
    rest.health = -1.0f;
    for (size_t k = slots - 1; k < groups.size(); ++k) rest.ids.insert(rest.ids.end(), groups[k].ids.begin(), groups[k].ids.end());
    std::sort(rest.ids.begin(), rest.ids.end());
    groups.resize(slots - 1);
    groups.push_back(std::move(rest));
}

std::vector<uint32_t> portrait_select_ids(const SelectedGroup& group, std::span<const uint32_t> selection, bool shift, bool ctrl) {
    std::vector<uint32_t> ids;
    if (shift) {  // [port] shift: remove the group from the selection
        for (uint32_t id : selection)
            if (!std::binary_search(group.ids.begin(), group.ids.end(), id)) ids.push_back(id);
    } else if (ctrl) {  // [port] ctrl: the group's first unit only
        if (!group.ids.empty()) ids.push_back(group.ids.front());
    } else {
        ids = group.ids;
    }
    return capped(std::move(ids));
}

std::vector<HudAbilityButton> selection_ability_buttons(std::span<const SelectedGroup> groups, const HudProviders& providers,
                                                        size_t max) {
    std::vector<HudAbilityButton> buttons;
    if (!providers.abilities) return buttons;
    std::vector<HudAbility> list;
    for (const SelectedGroup& g : groups) {
        list.clear();
        providers.abilities(g, list);
        merge_abilities(buttons, g.ids, list, max);
    }
    sort_users(buttons);
    return buttons;
}

}  // namespace alamo::ui
