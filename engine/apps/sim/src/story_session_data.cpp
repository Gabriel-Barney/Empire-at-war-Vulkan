#include "alamo/sim/story_session.hpp"

#include <algorithm>
#include <map>
#include <span>

#include "alamo/core/ascii.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/data/values.hpp"  // #51 t03 lightning_block_table
#include "alamo/data/xml.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/lua/presentation.hpp"

namespace alamo::sim {

std::string StoryTrigger::text() const {
    std::string s = "T " + std::to_string(frame) + " " + std::to_string(index) + " " + kind;
    auto add = [&s](const char* key, const std::string& v) {
        if (!v.empty()) s += std::string(" ") + key + "=" + v;
    };
    add("player", faction);
    add("other", other_faction);
    add("planet", planet);
    add("to", other_planet);
    add("type", type);
    if (event.object != 0) s += " object=" + std::to_string(event.object);
    if (event.fleet != galactic::kNoFleet) s += " fleet=" + std::to_string(event.fleet);
    if (event.kind != galactic::GalacticEventKind::Count) s += " value=" + std::to_string(event.value);
    if (!units.empty()) {
        s += " units=";
        for (size_t i = 0; i < units.size(); ++i) s += (i ? "," : "") + units[i];
    }
    if (event.kind != galactic::GalacticEventKind::Count) s += " gframe=" + std::to_string(event.frame);
    return s;
}

std::string StoryLogEntry::text() const {
    return "F " + std::to_string(frame) + " " + std::to_string(plot_set) + ":" + std::to_string(sequence) + " " + plot +
           " " + event + " " + type + " " + params + " reward=" + reward + " via=" + via;
}

std::vector<StoryPlotSet> campaign_plot_sets(const data::CampaignDef& campaign, const galactic::GalacticSim& sim) {
    // q6 t03 (legacy docs/re/STORY.md §2.1 [H], TheStoryMode::Load_Plots): every plot set goes into the mode's one plot table in this
    // order: Rebel_Story_Name, Empire_Story_Name, Underworld_Story_Name (the campaign's three fields), each only when that
    // faction's player exists, then every <Story_Name> "Faction, plot file" pair in list order (campaign field type 0x1b,
    // as Thrawn's Revenge writes it; a faction may get several sets). [port] a pair whose faction has no player is
    // skipped; the player of a faction is its first player in the player list.
    const auto players = sim.players();
    auto player_of = [&](std::string_view faction) -> int32_t {
        for (size_t p = 0; p < players.size(); ++p) {
            const uint32_t f = players[p].faction;
            if (f < sim.rules().factions.size() && ascii_iequals(sim.rules().factions[f].name, faction)) return static_cast<int32_t>(p);
        }
        return -1;
    };
    std::vector<StoryPlotSet> out;
    // #724: Load_Plots 0x28dbe0 gives the campaign's Rebel_ / Empire_ / Underworld_Story_Name (+0x48 / +0x68 / +0x88) to
    // the player of the faction named by GameConstants Good_ / Evil_ / Corrupt_Side_Name (singleton 0x140b15800
    // +0x12e0 / +0x1320 / +0x1360, docs/re/HOLOCRON_CHART_PLAYERS.md "The three names" [H]). [port] A constant the data
    // leaves out keeps FoC's name (REBEL / EMPIRE / UNDERWORLD).
    const galactic::EconomyConstants& k = sim.rules().constants;
    struct Side {
        const char* field;
        const std::string* name;
        const char* fallback;
    };
    // [name-ok: retail campaign fields Rebel_ / Empire_ / Underworld_Story_Name and FoC's GameConstants side names,
    // legacy docs/re/STORY.md §2 "One plot table"]
    // ledger: consumes GameConstants.Corrupt_Side_Name
    const Side sides[] = {{"Rebel_Story_Name", &k.good_side_name, "Rebel"},
                          {"Empire_Story_Name", &k.evil_side_name, "Empire"},
                          {"Underworld_Story_Name", &k.corrupt_side_name, "Underworld"}};
    for (const Side& side : sides) {
        const int32_t player = player_of(side.name->empty() ? std::string_view(side.fallback) : std::string_view(*side.name));
        if (player < 0) continue;
        const std::string_view tag = side.field;
        for (const auto& [t, v] : campaign.raw)
            if (ascii_iequals(t, tag) && !ascii_trim(v).empty()) {
                out.push_back({player, std::string(ascii_trim(v))});
                break;
            }
    }
    for (const std::string_view list : campaign.raw_values("Story_Name")) {
        std::vector<std::string_view> items;
        for (size_t at = 0; at <= list.size();) {
            const size_t comma = std::min(list.find(',', at), list.size());
            if (const std::string_view item = ascii_trim(list.substr(at, comma - at)); !item.empty()) items.push_back(item);
            at = comma + 1;
        }
        for (size_t i = 0; i + 1 < items.size(); i += 2)
            if (const int32_t player = player_of(items[i]); player >= 0) out.push_back({player, std::string(items[i + 1])});
    }
    return out;
}

std::map<std::string, uint32_t> lightning_block_table(const FileProvider& files) {
    std::map<std::string, uint32_t> out;
    std::vector<uint8_t> xml;
    if (!files.read("Data\\XML\\LightningEffectTypes.xml", xml)) return out;
    const data::XmlDocument doc = data::XmlDocument::parse(std::span<const uint8_t>(xml), "LightningEffectTypes.xml");
    if (!doc.ok()) return out;
    for (data::XmlNode e = doc.root().first_child(); e; e = e.next_sibling()) {
        if (!ascii_iequals(e.name(), "LightningEffect")) continue;
        std::string_view name = e.attribute("Name");
        if (name.empty()) name = e.attribute("name");
        if (name.empty()) continue;
        auto text = [&e](std::string_view tag) -> std::string_view {
            for (data::XmlNode c = e.first_child(); c; c = c.next_sibling())
                if (ascii_iequals(c.name(), tag)) return c.text_trimmed();
            return {};
        };
        auto num = [&text](std::string_view tag, float fallback) { return data::parse_float(text(tag)).value_or(fallback); };
        // The render library's defaults (render::LightningStyle) for a missing tag. Number_Bolts is an integer: a C prefix
        // parse (docs/MODS.md "Tag ledger and value semantics": "2.7" is 2).
        const std::string_view bolts_text = text("Number_Bolts");
        const int32_t bolts = bolts_text.empty() ? 1 : data::parse_int_prefix(bolts_text).value_or(0);
        out[ascii_upper(name)] = lua::lightning_block_frames(bolts, num("Bolt_Creation_Interval_Min", 0.0f),
                                                             num("Bolt_Creation_Interval_Max", 0.1f), num("Fadeout_Time_Max", 1.0f),
                                                             data::parse_bool_or(text("Replace_Faded"), false));
    }
    return out;
}

}  // namespace alamo::sim
