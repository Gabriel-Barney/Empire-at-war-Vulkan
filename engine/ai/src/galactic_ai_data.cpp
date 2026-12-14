#include "galactic_ai_impl.hpp"

#include <charconv>
#include <span>
#include "alamo/data/xml.hpp"
#include "alamo/data/xml_values.hpp"

namespace alamo::ai {

// ================================================================ data helpers

std::vector<GalacticAiDifficulty> load_ai_difficulties(const FileProvider& files) {
    std::vector<GalacticAiDifficulty> out;
    std::vector<uint8_t> bytes;
    if (!files.read("Data\\XML\\DifficultyAdjustments.xml", bytes)) return out;
    const data::XmlDocument doc =
        data::XmlDocument::parse(bytes, "DifficultyAdjustments.xml");
    if (!doc.ok()) return out;
    for (const data::XmlNode n : doc.root().children()) {
        GalacticAiDifficulty d;
        d.name = std::string(n.attribute("Name", n.name()));
        float v = 0.0f;
        // the shared data-class rule (last occurrence wins, TBD / empty skipped).
        if (ai_parse_float(data::xml_values::text(n, "Galactic_AI_Contrast_Multiplier"), v)) d.galactic_contrast = v;
        if (ai_parse_float(data::xml_values::text(n, "Galactic_AI_Goal_Cycle_Sleep_Duration"), v)) d.galactic_goal_sleep = v;
        out.push_back(std::move(d));
    }
    return out;
}

namespace {
bool parse_count(std::string_view s, int32_t& out) {  // a whole decimal integer (surrounding blanks allowed)
    s = ai_trim(s);
    if (s.empty()) return false;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), out);
    return r.ec == std::errc() && r.ptr == s.data() + s.size();
}
}  // namespace

std::vector<GalacticAiTypeInfo> make_galactic_ai_type_info(const objects::GameObjectTypes& types) {
    std::vector<GalacticAiTypeInfo> out(types.raw().type_count());
    for (size_t t = 0; t < out.size(); ++t) {
        const auto ti = static_cast<objects::TypeIndex>(t);
        GalacticAiTypeInfo& o = out[t];
        for (const std::string_view c : types.get_list(ti, objects::tags::CategoryMask)) o.categories.push_back(ai_upper_copy(c));
        o.hero = types.get(ti, objects::tags::Is_Named_Hero);
        o.transport = o.has_category("Transport");
        o.death_clone = false;  // "IsDeathClone" is no type field (no schema row): the string read always gave false
        // A2 galactic (AI_GALACTIC_3 Â§2, Â§3, Â§6, Â§8)
        o.create_team = types.get(ti, objects::tags::Create_Team);
        o.cinematic_only = types.get(ti, objects::tags::Cinematic_Object_Only);
        o.transport_behavior = types.behavior_count(ti, "TRANSPORT") > 0;
        o.generic_hero = types.get(ti, objects::tags::Is_Generic_Hero);
        o.special_weapon_space = types.get(ti, objects::tags::Is_Special_Weapon_In_Space);
        o.lobbing_superweapon = types.has_behavior(ti, objects::BehaviorSet::Land, objects::BehaviorTypeId{0x37});
        o.garrison_mask = types.get(ti, objects::tags::Garrison_Category);  // +0x1658 (A2I_TOKENS_RE §2.1)
        if (o.garrison_mask == 0) o.garrison_mask = types.get(ti, objects::tags::Space_Or_Garrison_Category);
        o.lua_script = std::string(ai_trim(types.get(ti, objects::tags::Lua_Script)));
        o.script_on_type = types.get(ti, objects::tags::Execute_Script_On_Type);
        o.retains_residual_influence = types.get(ti, objects::tags::Planet_Retains_Residual_Influence);  // P4 ai (default true)
        for (const objects::ListTag* tag : {&objects::tags::Company_Units, &objects::tags::Squadron_Units}) {
            const std::vector<objects::TypeIndex> m = types.get_type_refs(ti, *tag);
            if (!m.empty() && m.front() != objects::kNone) {
                o.representative = static_cast<uint32_t>(m.front());
                break;
            }
        }
        // STRATEGIC_GAPS Â§1.1 / Â§1.2 / Â§1.5 [H]
        o.dummy_base = types.behavior_count(ti, "DUMMY_STAR_BASE") > 0 || types.behavior_count(ti, "DUMMY_GROUND_BASE") > 0;
        o.super_category = o.has_category("Super");
        // gai1 t01 (legacy docs/re/BKG1_RE_ANSWERS.md §2.1 rule f): Space_Model_Name +0x200 after variant inheritance.
        o.space_model = !ai_trim(types.get(ti, objects::tags::Space_Model_Name)).empty();
        // A squadron's Hyperspace is its last resolved member's (OBJECT_TYPES §6.2 step 4 [H]); rule k reads it.
        const std::vector<objects::TypeIndex> sq = types.get_type_refs(ti, objects::tags::Squadron_Units);
        for (auto m = sq.rbegin(); m != sq.rend(); ++m)
            if (*m != objects::kNone) {
                o.squadron_hyperspace = types.get(*m, objects::tags::Hyperspace) ? 1 : 0;
                break;
            }
        o.unit_ai = types.behavior_count(ti, "UNIT_AI") > 0;
        o.stealth_company = types.get(ti, objects::tags::Is_Stealth_Company);
        const std::vector<objects::TypeIndex> cu = types.get_type_refs(ti, objects::tags::Company_Units);
        if (!cu.empty() && cu.front() != objects::kNone) {
            o.company_first = static_cast<uint32_t>(cu.front());
            o.company_first_create_team = types.get(cu.front(), objects::tags::Create_Team);
        }
    }
    // Flags +0x2A / +0x29 (0x377500): set on every Company_Units / Squadron_Units member of any type.
    for (size_t t = 0; t < out.size(); ++t) {
        const auto ti = static_cast<objects::TypeIndex>(t);
        for (const objects::TypeIndex m : types.get_type_refs(ti, objects::tags::Company_Units))
            if (m != objects::kNone && static_cast<size_t>(m) < out.size()) out[static_cast<size_t>(m)].company_member = true;
        for (const objects::TypeIndex m : types.get_type_refs(ti, objects::tags::Squadron_Units))
            if (m != objects::kNone && static_cast<size_t>(m) < out.size()) out[static_cast<size_t>(m)].squadron_member = true;
    }
    // Starting_Spawned_Units_Tech_0..5: (type, count) lists, repeated tags appended (the hangar / tactical reading).
    // Potential_Indigenous_Power has the same converter (code 0x46, OBJECT_TYPES §3): (type, power) entries.
    static constexpr const objects::ListTag* kStartingTech[] = {
        &objects::tags::Starting_Spawned_Units_Tech_0, &objects::tags::Starting_Spawned_Units_Tech_1,
        &objects::tags::Starting_Spawned_Units_Tech_2, &objects::tags::Starting_Spawned_Units_Tech_3,
        &objects::tags::Starting_Spawned_Units_Tech_4, &objects::tags::Starting_Spawned_Units_Tech_5};
    static_assert(std::size(kStartingTech) == kSpawnTechSlots);
    const auto type_count_list = [&types, &out](objects::TypeIndex ti, const objects::ListTag& tag, std::vector<SpawnMember>& dst) {
        const std::span<const std::string_view> toks = types.get(ti, tag);
        for (size_t i = 0; i < toks.size(); ++i) {
            std::string_view name = ai_trim(toks[i]);
            int32_t count = 0;
            const size_t cut = name.find(',') != std::string_view::npos ? name.find(',') : name.find_last_of(" \t");
            bool ok = false;
            if (cut != std::string_view::npos) {  // "Type, N" in one token
                ok = parse_count(name.substr(cut + 1), count);
                name = ai_trim(name.substr(0, cut));
            } else if (i + 1 < toks.size()) {  // "Type" "N" as two tokens
                ok = parse_count(toks[i + 1], count);
                if (ok) ++i;
            }
            if (!ok || name.empty()) continue;
            const objects::TypeIndex m = types.resolve_name(name);
            if (m != objects::kNone && static_cast<size_t>(m) < out.size()) dst.push_back({static_cast<uint32_t>(m), count});
        }
    };
    for (size_t t = 0; t < out.size(); ++t) {
        const auto ti = static_cast<objects::TypeIndex>(t);
        for (size_t n = 0; n < kSpawnTechSlots; ++n)
            type_count_list(ti, *kStartingTech[n], out[t].spawn_tech[n]);
        type_count_list(ti, objects::tags::Potential_Indigenous_Power, out[t].indigenous_power);
    }
    fill_category_masks(out, &types.enums().get(objects::EnumId::GameObjectCategory));  // the loaded enum
    return out;
}

int32_t goal_quota_players(const galactic::GalacticSim& sim) {
    std::vector<QuotaPlayer> players;
    for (const gal::PlayerState& ps : sim.players()) players.push_back({ps.faction, ps.human});
    const auto& factions = sim.rules().factions;
    return goal_quota_players(players, factions.size(), [&factions](size_t f) { return std::string_view(factions[f].name); });
}

}  // namespace alamo::ai
