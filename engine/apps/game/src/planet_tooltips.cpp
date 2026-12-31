#include "alamo/game/galactic_hud_feed.hpp"

#include <algorithm>
#include <cmath>
#include "alamo/ui/hud_font.hpp"

namespace alamo::game {

ui::EncyclopediaEntry planet_credit_entry(const render::GalacticPlanetPanelSnap::PlanetEntry& planet,
                                         const ui::TextDatabase& text) {
    const auto money = [](int64_t amount) { return ui::utf8_to_utf32("$ " + std::to_string(amount)); };
    const auto& income = planet.income;
    ui::EncyclopediaEntry e;
    // FoC 0x2f2b99: only visibility bit 0x8000 reveals the income sources. The amount by
    // itself can be visible with just CreditIncome, independently of the breakdown.
    if (!planet.can_see(galactic::PlanetInfo::CreditIncome)) {
        e.header = ui::text_or_port(&text, "TEXT_TOOLTIP_CREDITS_BASE", U"Base income");
        e.cost = money(planet.destroyed ? income.destroyed_credit_value : income.base_value);
        return e;
    }
    e.credit_breakdown = true;
    e.header = ui::text_or_port(&text, "TEXT_TOOLTIP_CREDITS_CURRENT", U"Current income");
    if (!planet.can_see(galactic::PlanetInfo::CreditIncomeBreakdown)) {
        e.cost = money(income.net_preview);
        return e;
    }
    const auto label = [&](const galactic::IncomeLine& line) {
        switch (line.kind) {
            case galactic::kIncomeBase: return ui::text_or_port(&text, "TEXT_ECONOMY_BASE_INCOME", U"Base income");
            case galactic::kIncomeTrade: return ui::text_or_port(&text, "TEXT_INCOME_TRADE_ROUTES", U"Trade routes");
            case galactic::kIncomePolitical: return ui::text_or_port(&text, "TEXT_INCOME_POLITICAL_CONTROL", U"Political control");
            case galactic::kIncomeForce: return ui::text_or_port(&text, "TEXT_INCOME_FORCE", U"Force alignment");
            default:
                if (line.tag != 0)
                    if (const auto* source = text.find_by_crc(line.tag)) return ui::utf16_to_utf32(*source);
                return text.port_text(U"Other income");
        }
    };
    for (const auto& line : income.lines) e.rows.push_back({label(line), money(std::lround(line.value))});
    if (income.siphoned != 0)
        e.rows.push_back({ui::text_or_port(&text, "TEXT_INCOME_SMUGGLER", U"Smuggler"), money(-income.siphoned)});
    e.rows.push_back({ui::text_or_port(&text, "TEXT_TOOLTIP_CREDITS_TOTAL", U"Total"), money(income.net_preview)});
    return e;
}

// FoC 0x39e920: compare the zero-based symbol index to absolute control. Any fraction lights
// one more symbol. A neutral map owner ends the loop after the first symbol.
void add_control_pips(ui::EncyclopediaEntry& e, const render::GalacticPlanetPanelSnap::PlanetEntry& planet,
                      const render::GalacticDiplomacySnap& diplomacy, int32_t maximum) {
    if (!planet.revealed_raw || !planet.can_see(galactic::PlanetInfo::PoliticalControl) || maximum <= 0 || e.icon.empty()) return;
    const auto* owner = diplomacy.find_player(planet.map_owner);
    if (!owner) return;
    const int32_t total = owner->neutral ? 1 : maximum;
    const double strength = std::ceil(std::abs(static_cast<double>(planet.control)));
    const auto filled = static_cast<int32_t>(std::min<double>(total, strength));
    e.pip_rows.push_back({e.icon, filled, total, true});
}

}  // namespace alamo::game
