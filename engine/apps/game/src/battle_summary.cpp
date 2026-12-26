#include "alamo/game/battle_summary.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

#include "alamo/core/hash.hpp"
#include "alamo/objects/enums.hpp"
#include "alamo/objects/type_fields.hpp"

namespace alamo::game {

ArSummary summarize_auto_resolve(std::span<const ArUnitRecord> units, int32_t local_player) {
    ArSummary s;
    for (const ArUnitRecord& u : units) {  // list order
        const int side = u.owner == local_player ? 0 : 1;
        ++s.units_total;
        if (!u.destroyed) continue;
        ++s.units_lost[side];
        if (u.cost <= 0) continue;  // types costing 0 are neither valued nor counted (GALACTIC_DIALOGS 3.1, 0x8a0e6)
        s.loss_value[side] += u.cost;
        s.power_lost[side] += static_cast<double>(u.power);
    }
    // #1150 (0x8b345..0x8b424 [H]): nothing lost on either side reads 0 % for you, win or loss.
    const double all = s.power_lost[0] + s.power_lost[1];
    const double you = all > 0.0 ? std::clamp(100.0 * s.power_lost[1] / all, 0.0, 100.0) : 0.0;
    s.efficiency[0] = static_cast<int32_t>(std::floor(you + 0.5));
    s.efficiency[1] = 100 - s.efficiency[0];
    return s;
}

int64_t battle_end_bounty_shown(int64_t collected, bool benefits_from_corruption) {
    return collected > 0 || benefits_from_corruption ? std::max<int64_t>(collected, 0) : -1;
}

std::array<LossList, 2> list_battle_losses(std::span<const BattleLossRecord> dead, int32_t local_player,
                                           const std::function<LostType(uint32_t)>& describe) {
    std::map<std::u32string, LossRow> units[2], heroes[2];
    for (const BattleLossRecord& r : dead) {
        if (r.owner < 0) continue;
        LostType t = describe(r.type);
        if (t.score_cost <= 0) continue;
        const size_t side = r.owner == local_player ? 0 : 1;
        LossRow& row = (t.named_hero ? heroes : units)[side].try_emplace(std::move(t.name), LossRow{r.type, 0}).first->second;
        ++row.count;
    }
    std::array<LossList, 2> out;
    for (size_t side = 0; side < 2; ++side) {
        for (const auto& [name, row] : units[side]) out[side].units.push_back(row);
        for (const auto& [name, row] : heroes[side]) out[side].heroes.push_back(row);
    }
    return out;
}

BattleKillCount count_battle_kills(std::span<const BattleLossRecord> dead, int32_t local_player) {
    BattleKillCount out;
    for (const BattleLossRecord& r : dead) {
        if (r.owner == local_player) ++out.losses;
        else if (r.owner >= 0) ++out.kills;
    }
    return out;
}

}  // namespace alamo::game
