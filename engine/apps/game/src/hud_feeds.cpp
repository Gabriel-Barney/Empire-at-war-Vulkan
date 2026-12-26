#include "alamo/game/hud_feeds.hpp"
#ifdef ALAMO_GAME_HAVE_CONTROLS
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>

#include "alamo/core/ascii.hpp"
#include "alamo/core/x86_int.hpp"
#include "alamo/data/values.hpp"
#include "alamo/ui/gui_menus.hpp"
#include "alamo/ui/hud_buttons.hpp"
#include "alamo/galactic/economy.hpp"
#include "alamo/objects/type_fields.hpp"

namespace alamo::game {

float day_cycle_fraction(int32_t mode_frame, int32_t cycle_start, int32_t cycle_frames) {
    if (cycle_frames <= 0) return -1.0f;
    const float f = static_cast<float>(mode_frame - cycle_start) / static_cast<float>(cycle_frames);
    return std::clamp(f, 0.0f, 1.0f);
}

float galactic_cycle_fraction(const galactic::GalacticSim& g) {
    return day_cycle_fraction(g.frame(), g.last_cycle_frame(), galactic::econ::fiscal_period_frames(g.rules().constants.fiscal_cycle_seconds));
}

BattlePromptRule battle_prompt_rule(bool story_locked, bool game_options, int32_t option, float vote_timeout_s,
                                    bool vote_default_tactical) {
    BattlePromptRule r;
    if (story_locked || !game_options) return r;
    if (option == ui::kAutoResolveAlways) {
        r.auto_now = true;
        return r;
    }
    if (option == ui::kAutoResolveOdds && vote_timeout_s > 0.0f) {
        r.timeout_s = vote_timeout_s;
        r.timeout_auto = !vote_default_tactical;
    }
    return r;
}

int32_t space_weapon_faction_icon(std::string_view faction) {
    // [name-ok-begin: retail 0x317d00 compares the local faction's name with three HUD strings (+0x2708 / +0x2728 / +0x2748,
    // copied from 0xb16ae0 / 0xb16b20 / 0xb16b60), docs/re/SPACE_SPECIAL_WEAPON_UI.md]
    if (ascii_iequals(faction, "Rebel")) return 0;
    if (ascii_iequals(faction, "Empire")) return 1;
    if (ascii_iequals(faction, "Underworld")) return 2;
    // [name-ok-end]
    return 3;
}

std::vector<int32_t> holocron_chart_players(std::span<const std::string_view> player_factions) {
    // [name-ok-begin: retail 0x970b0 looks up the factions named by the HUD strings 0xb16ae0 / 0xb16b20 / 0xb16b60,
    // docs/re/HOLOCRON_CHART_PLAYERS.md]
    static constexpr std::string_view kCharted[] = {"Rebel", "Empire", "Underworld"};
    // [name-ok-end]
    std::vector<int32_t> out;
    for (const std::string_view faction : kCharted)
        for (size_t p = 0; p < player_factions.size(); ++p)
            if (ascii_iequals(player_factions[p], faction)) {
                out.push_back(static_cast<int32_t>(p));
                break;
            }
    return out;
}

int32_t special_weapon_pointer_index(int32_t target_action_index) { return std::clamp(target_action_index, 0, 2); }

BombingRunStyle bombing_run_style(const galactic::FactionRules& faction) {
    BombingRunStyle s;
    s.blob_material = std::string(faction.xml_text("Bombing_Run_Shadow_Blob_Material_Name"));
    if (const std::string_view v = faction.xml_text("Bombing_Run_Blob_Size"); !v.empty()) s.blob_size = static_cast<float>(objects::c_atof(v));
    return s;
}

BombingRunStyle bombardment_style(const galactic::FactionRules& faction) {
    BombingRunStyle s;
    s.blob_material = std::string(faction.xml_text("Bombardment_Shadow_Blob_Material_Name"));
    if (const std::string_view v = faction.xml_text("Bombardment_Blob_Size"); !v.empty()) s.blob_size = 2.0f * static_cast<float>(objects::c_atof(v));
    return s;
}

AbilityRingStyle ability_ring_style(const galactic::FactionRules& faction) {
    AbilityRingStyle s;
    const auto scale = [&faction](std::string_view tag, float& out) {
        if (const std::string_view v = faction.xml_text(tag); !v.empty()) {
            const float f = static_cast<float>(objects::c_atof(v));
            if (std::isfinite(f)) out = f;
        }
    };
    // ledger: consumes Faction.Land_Ability_Targeting_Range_Overlay_Material_Name
    s.range_material = std::string(faction.xml_text("Land_Ability_Targeting_Range_Overlay_Material_Name"));
    // ledger: consumes Faction.Land_Area_Effect_Range_Overlay_Material_Name
    s.area_material = std::string(faction.xml_text("Land_Area_Effect_Range_Overlay_Material_Name"));
    // ledger: consumes Faction.Land_Ability_Targeting_Range_Overlay_RGBA
    (void)ui::parse_rgba8(faction.xml_text("Land_Ability_Targeting_Range_Overlay_RGBA"), s.range_color);
    // ledger: consumes Faction.Land_Area_Effect_Range_Overlay_RGBA
    (void)ui::parse_rgba8(faction.xml_text("Land_Area_Effect_Range_Overlay_RGBA"), s.area_color);
    // ledger: consumes Faction.Land_Ability_Targeting_Range_Overlay_Scale_Factor
    scale("Land_Ability_Targeting_Range_Overlay_Scale_Factor", s.range_scale);
    // ledger: consumes Faction.Land_Area_Effect_Range_Overlay_Scale_Factor
    scale("Land_Area_Effect_Range_Overlay_Scale_Factor", s.area_scale);
    return s;
}

bool ability_shows_rings(uint8_t t) {
    switch (t) {
        case 5: case 0x11: case 0x1a: case 0x1c: case 0x2a: case 0x2f: case 0x32: case 0x43: case 0x47: case 0x49: case 0x4a:
            return true;
        default:
            return false;
    }
}

std::vector<AbilityRing> ability_rings(const AbilityRingStyle& style, float effective_radius, float area_distance,
                                       ui::Vec3 user, bool have_cursor, ui::Vec3 cursor) {
    std::vector<AbilityRing> out;
    const auto add = [&out](const std::string& material, ui::Rgba8 color, float half, ui::Vec3 at) {
        if (material.empty() || !std::isfinite(half) || !(half > 0.0f)) return;
        out.push_back(AbilityRing{at, half, material, color});
    };
    add(style.range_material, style.range_color, effective_radius * style.range_scale, user);
    if (have_cursor) add(style.area_material, style.area_color, area_distance * style.area_scale, cursor);
    return out;
}

const char* hardpoint_type_name(uint8_t kind) {
    static const char* const kNames[] = {"HARD_POINT_ENGINE",        "HARD_POINT_SHIELD_GENERATOR", "HARD_POINT_GRAVITY_WELL",
                                         "HARD_POINT_FIGHTER_BAY",   "HARD_POINT_TRACTOR_BEAM",     "HARD_POINT_WEAPON_LASER",
                                         "HARD_POINT_WEAPON_MISSILE", "HARD_POINT_WEAPON_TORPEDO",  "HARD_POINT_WEAPON_ION_CANNON",
                                         "HARD_POINT_WEAPON_MASS_DRIVER", "HARD_POINT_WEAPON_SPECIAL", "HARD_POINT_ENABLE_SPECIAL_ABILITY",
                                         "HARD_POINT_DUMMY_ART"};
    return kind < std::size(kNames) ? kNames[kind] : "";
}

ui::Vec3 hardpoint_world(ui::Vec3 position, ui::Vec3 facing, ui::Vec3 offset) {
    // Yaw only (ships bank / pitch little; presentation): forward = the facing's ground direction, left = +90 deg.
    float fx = facing.x, fy = facing.y;
    const float len = std::sqrt(fx * fx + fy * fy);
    if (len > 1e-6f) {
        fx /= len;
        fy /= len;
    } else {
        fx = 1.0f;
        fy = 0.0f;
    }
    ui::Vec3 out = position;
    out.x += fx * offset.x - fy * offset.y;
    out.y += fy * offset.x + fx * offset.y;
    out.z += offset.z;
    return out;
}

std::vector<ui::HeroEntry> galactic_hero_entries(const galactic::GalacticSim& g, int32_t player,
                                                 const std::function<std::string(uint32_t type)>& icon,
                                                 std::span<const uint32_t> selection, size_t max_entries,
                                                 const std::function<int32_t(uint32_t type)>& ranking) {
    std::vector<ui::HeroEntry> out;
    if (player < 0) return out;
    const objects::ObjectStore& st = g.store();
    auto selected = [&selection](uint32_t id) { return std::binary_search(selection.begin(), selection.end(), id); };
    std::vector<uint32_t> seen;  // one entry per hero type (§3.2 step 1)
    // Is_Named_Hero of the type, or of a company's first member (heroes travel as *_Team companies).
    auto named = [&](uint32_t t) { return is_named_hero(g, t); };
    auto keys = [&](ui::HeroEntry& e, uint32_t t) {  // §4 sort keys
        const uint32_t bar = hero_bar_type(g.rules(), t);
        e.ranking = ranking ? ranking(bar) : 0;
        e.type_name = bar < g.rules().types.size() ? g.rules().types[bar].name : std::string();
    };
    // FIXPASS_GALACTIC §2.2 click targets: planet = the planet up the hero's parent chain (an orbiting fleet's planet, the
    // surface's planet; kNoObject in hyperspace), container = its fleet (kNoObject on a surface).
    auto add_object = [&](objects::ObjectHandle h, uint32_t container_id, uint32_t planet_id) {
        // Own heroes only; galactic stealth (hidden(), e.g. Boba Fett) hides them from enemies, not from their owner's roster.
        if (out.size() >= max_entries || !st.alive(h) || st.owner(h) != player) return;
        const uint32_t t = static_cast<uint32_t>(st.type(h));
        if (!named(t) || std::find(seen.begin(), seen.end(), t) != seen.end()) return;
        std::string ic = icon ? icon(t) : std::string();
        if (ic.empty()) return;
        seen.push_back(t);
        ui::HeroEntry e;
        e.object = static_cast<uint32_t>(st.id(h));
        e.icon = std::move(ic);
        e.selected = selected(e.object) || (container_id != 0 && selected(container_id));
        e.planet = planet_id;
        e.container = container_id != 0 ? container_id : commands::kNoObject;
        keys(e, t);
        out.push_back(std::move(e));
    };
    auto planet_object = [&](PlanetIndex pi) {
        return pi < g.planets().size() && st.exists(g.planets()[pi].object) ? static_cast<uint32_t>(st.id(g.planets()[pi].object))
                                                                             : commands::kNoObject;
    };
    // Fleets (orbit and transit), then planet surfaces, in index order [port: the original's sort key is unread].
    for (const galactic::FleetState& fl : g.fleets()) {
        if (!fl.alive || fl.owner != player) continue;
        const uint32_t fid = st.exists(fl.object) ? static_cast<uint32_t>(st.id(fl.object)) : 0u;
        const uint32_t at = fl.moving ? commands::kNoObject : planet_object(fl.planet);
        for (const objects::ObjectHandle m : fl.contents) add_object(m, fid, at);
    }
    for (PlanetIndex pi = 0; pi < g.planets().size(); ++pi)
        for (const objects::ObjectHandle m : g.planets()[pi].surface) add_object(m, 0, planet_object(pi));
    // §3.2 step 2: named heroes being built (queue entries; the head's timer gives the dial) or awaiting respawn.
    const int32_t now = g.frame();
    const float respawn_frames = 30.0f * g.rules().special.default_hero_respawn_time;
    for (PlanetIndex pi = 0; pi < g.planets().size() && out.size() < max_entries; ++pi) {
        for (uint32_t q = 0; q < 2 && out.size() < max_entries; ++q) {
            const std::span<const galactic::BuildEntry> queue = g.queue_of(pi, q);
            for (size_t i = 0; i < queue.size() && out.size() < max_entries; ++i) {
                const galactic::BuildEntry& b = queue[i];
                if (b.player != player || !named(b.type)) continue;
                std::string ic = icon ? icon(b.type) : std::string();
                if (ic.empty()) continue;
                ui::HeroEntry e;
                e.icon = std::move(ic);
                e.respawn = (i == 0 && b.duration > 0) ? std::clamp(static_cast<float>(now - b.start) / static_cast<float>(b.duration), 0.0f, 1.0f) : 0.0f;
                keys(e, b.type);
                out.push_back(std::move(e));
            }
        }
        for (const galactic::RespawnEntry& r : g.respawns_pending(pi)) {
            if (out.size() >= max_entries) break;
            if (r.owner != player || !named(r.type)) continue;
            std::string ic = icon ? icon(r.type) : std::string();
            if (ic.empty()) continue;
            ui::HeroEntry e;
            e.icon = std::move(ic);
            // [port] the respawn list keeps only the due frame: start = due - Default_Hero_Respawn_Time.
            e.respawn = respawn_frames > 0.0f
                            ? std::clamp(1.0f - static_cast<float>(r.due - now) / respawn_frames, 0.0f, 1.0f)
                            : 0.0f;
            keys(e, r.type);
            out.push_back(std::move(e));
        }
    }
    return out;
}

std::vector<ui::HeroEntry> galactic_hero_entries(const render::GalacticPanelSnapshot& snap,
                                                 const std::function<std::string(uint32_t type)>& icon,
                                                 std::span<const uint32_t> selection, size_t max_entries,
                                                 const std::function<int32_t(uint32_t type)>& ranking) {
    std::vector<ui::HeroEntry> out;
    if (snap.local_player < 0) return out;
    auto selected = [&selection](uint32_t id) { return std::binary_search(selection.begin(), selection.end(), id); };
    for (const render::GalacticHeroPanelSnap::HeroEntrySnap& h : snap.heroes.heroes) {
        if (out.size() >= max_entries) break;
        std::string ic = icon ? icon(h.type) : std::string();
        if (ic.empty()) continue;
        ui::HeroEntry e;
        e.object = h.object;
        e.icon = std::move(ic);
        e.selected = h.on_map && (selected(h.object) || (h.container != commands::kNoObject && selected(h.container)));
        e.planet = h.planet;
        e.container = h.container;
        e.respawn = h.respawn;
        e.ranking = ranking ? ranking(h.bar_type) : h.ranking;
        e.type_name = h.bar_type_name;
        out.push_back(std::move(e));
    }
    return out;
}

bool is_named_hero(const galactic::GalacticSim& g, uint32_t type) {
    return type < g.rules().types.size() && (g.rules().types[type].named_hero || g.rules().special.type(type).named_hero);
}

uint32_t hero_bar_type(const galactic::GalacticRules& rules, uint32_t type) {
    if (type >= rules.types.size()) return type;
    const auto named = [&rules](uint32_t t) { return t < rules.types.size() && rules.types[t].named_hero; };
    const auto& company = rules.types[type];
    if (named(company.company_transport)) return company.company_transport;
    if (!company.company_units.empty() && named(company.company_units.front())) return company.company_units.front();
    return type;
}

std::vector<objects::ObjectHandle> conflict_units(const galactic::GalacticSim& g, const galactic::ConflictInfo& c, int32_t player) {
    std::vector<objects::ObjectHandle> out;
    const objects::ObjectStore& st = g.store();
    if (c.planet >= g.planets().size() || player < 0) return out;
    const galactic::PlanetState& p = g.planets()[c.planet];
    if (c.kind == galactic::ConflictKind::Space) {
        for (const uint32_t fi : g.fleets_at(c.planet, player))
            for (const objects::ObjectHandle m : g.fleets()[fi].contents)
                if (st.alive(m)) out.push_back(m);
        if (p.starbase_owner == player && st.alive(p.starbase)) out.push_back(p.starbase);
    } else if (player == c.attacker) {
        for (const objects::ObjectHandle m : c.units)
            if (st.alive(m)) out.push_back(m);
    } else {
        for (const objects::ObjectHandle m : p.surface)
            if (st.alive(m) && st.owner(m) == player) out.push_back(m);
    }
    return out;
}

BattleForceSummary battle_force_summary(const galactic::GalacticSim& g, std::span<const objects::ObjectHandle> units,
                                        const std::function<std::string(uint32_t type)>& icon, uint32_t ships_per_stack) {
    BattleForceSummary out;
    const objects::ObjectStore& st = g.store();
    std::string lead;
    for (const objects::ObjectHandle h : units) {
        if (!st.alive(h)) continue;
        ++out.units;
        const uint32_t t = static_cast<uint32_t>(st.type(h));
        if (out.hero) continue;
        std::string ic = icon ? icon(t) : std::string();
        if (ic.empty()) continue;
        if (is_named_hero(g, t)) {
            out.icon = std::move(ic);
            out.hero = true;
        } else if (lead.empty()) {
            lead = std::move(ic);
        }
    }
    if (!out.hero) out.icon = std::move(lead);
    const uint32_t per = ships_per_stack ? ships_per_stack : 1u;
    out.stacks = std::min(5u, (out.units + per - 1u) / per);
    return out;
}

std::string_view commander_icon_tag(bool land) {
    if (land) return "Infantry_Icon_Name";  // ledger: consumes Faction.Infantry_Icon_Name
    return "Fighter_Icon_Name";             // ledger: consumes Faction.Fighter_Icon_Name
}

void apply_commander_icon(BattleForceSummary& s, std::string_view faction_icon) {
    if (!s.hero && !faction_icon.empty()) s.icon = std::string(faction_icon);
}

int32_t ar_result_magnitude(bool win, uint32_t n_own, uint32_t n_other) {
    const uint64_t a = win ? n_other : n_own, b = win ? n_own : n_other;
    return a > 3u * b ? 0 : a > b ? 1 : 2;
}

ui::HudBuildOption::Block galactic_build_block(commands::RejectReason why) {
    using B = ui::HudBuildOption::Block;
    if (why == commands::RejectReason::None) return B::None;
    if (why == commands::RejectReason::QueueFull) return B::QueueFull;
    if (why == galactic::kRejectPopulationCap) return B::PopCap;
    if (why == commands::RejectReason::CannotAfford) return B::Funds;
    return B::Prerequisite;
}

namespace {
std::string_view first_word(std::string_view s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    size_t e = b;
    while (e < s.size() && s[e] != ' ' && s[e] != '\t' && s[e] != '\r' && s[e] != '\n') ++e;
    return s.substr(b, e - b);
}
}  // namespace

namespace {
std::vector<std::string> list_words(std::string_view s) {
    std::vector<std::string> out;
    size_t i = 0;
    const auto sep = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ','; };
    while (i < s.size()) {
        while (i < s.size() && sep(s[i])) ++i;
        size_t j = i;
        while (j < s.size() && !sep(s[j])) ++j;
        if (j > i) out.emplace_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}
}  // namespace

CorruptionChoiceArt CorruptionChoiceArt::from(std::string_view icon, std::string_view name, std::string_view benefit,
                                              std::string_view requirement_icon) {
    CorruptionChoiceArt a;
    a.icon = list_words(icon);
    a.name = list_words(name);
    a.benefit = list_words(benefit);
    a.requirement_icon = list_words(requirement_icon);
    return a;
}

std::string_view CorruptionChoiceArt::at(const std::vector<std::string>& list, int32_t type) {
    return type >= 0 && static_cast<size_t>(type) < list.size() ? std::string_view(list[static_cast<size_t>(type)]) : std::string_view();
}

std::vector<PlanetAbilityRow> planet_ability_legend(std::string_view icons, std::string_view text_ids, std::string_view rgbs) {
    const std::vector<std::string> ic = list_words(icons), tx = list_words(text_ids), c = list_words(rgbs);
    const auto comp = [&c](size_t k) -> uint8_t {
        if (k >= c.size()) return 255;
        int v = 0;
        std::from_chars(c[k].data(), c[k].data() + c[k].size(), v);
        return static_cast<uint8_t>(std::clamp(v, 0, 255));
    };
    std::vector<PlanetAbilityRow> out(std::min(ic.size(), tx.size()));
    for (size_t i = 0; i < out.size(); ++i) {
        out[i].icon = ic[i];
        out[i].text_id = tx[i];
        out[i].color = ui::Rgba8{comp(3 * i), comp(3 * i + 1), comp(3 * i + 2), 255};
    }
    return out;
}

CorruptionChoiceTip corruption_choice_tip(const CorruptionChoiceArt& art, int32_t type, std::string_view mission_briefing) {
    CorruptionChoiceTip t;
    t.icon = CorruptionChoiceArt::at(art.requirement_icon, type);
    t.title_id = CorruptionChoiceArt::at(art.name, type);
    t.body_id = !mission_briefing.empty() ? mission_briefing : CorruptionChoiceArt::at(art.encyclopedia, type);
    return t;
}

CorruptionChoiceTip corruption_icon_tip(const CorruptionChoiceArt& art, int32_t type) {
    CorruptionChoiceTip t;
    if (type < 0) {
        t.icon = CorruptionChoiceArt::at(art.requirement_icon, 9);
        t.title_id = "TEXT_CORRUPTION_ENCYCLOPEDIA_TITLE";
        return t;
    }
    t.icon = CorruptionChoiceArt::at(art.requirement_icon, type);
    t.title_id = CorruptionChoiceArt::at(art.planet_name, type);
    t.body_id = CorruptionChoiceArt::at(art.planet_desc, type);
    return t;
}

std::string_view corrupted_planet_subtitle(const CorruptionChoiceArt& art, int32_t type) {
    const std::string_view n = CorruptionChoiceArt::at(art.planet_name, type);
    return n.empty() ? std::string_view("TEXT_ENCYCLOPEDIA_PLANET_CORRUPTED") : n;
}

ui::EncyclopediaEntry::ReqRow corruption_req_row(const CorruptionChoiceArt& art, const CorruptionReqInput& in) {
    ui::EncyclopediaEntry::ReqRow r;
    r.icon = std::string(CorruptionChoiceArt::at(art.requirement_icon, in.type));
    const auto num = [](int32_t v) { return ui::utf8_to_utf32(std::to_string(v)); };
    const auto frac = [&num](int32_t a, int32_t b) { return num(a) + U"/" + num(b); };
    r.items.push_back({art.enc_money, num(in.cost), static_cast<float>(in.cost) <= in.credits, false});
    if (in.mission_type >= 0)
        r.items.push_back({std::string(CorruptionChoiceArt::at(art.requirement_icon, in.mission_type)),
                           frac(in.mission_have, in.mission_need), in.mission_have >= in.mission_need, true});
    if (!in.unit_icon.empty() && in.units_need > 0)
        r.items.push_back({in.unit_icon, frac(std::min(in.units_have, in.units_need), in.units_need), in.units_have >= in.units_need, true});
    if (in.planets_need > 0) {
        const bool met = in.planets_have >= in.planets_need;
        r.items.push_back({std::string(CorruptionChoiceArt::at(art.requirement_icon, 8)), frac(met ? 1 : 0, 1), met, true});
    }
    r.complete = true;
    for (const ui::EncyclopediaEntry::ReqItem& it : r.items) r.complete = r.complete && it.met;
    return r;
}

WeatherLines planet_weather_lines(std::string_view name_field, std::string_view info_field) {
    return {first_word(name_field), first_word(info_field)};
}

int32_t score_efficiency_percent(double stat) { return std::clamp(alamo::trunc_i32(stat * 100.0), 0, 100); }

CampaignEndMovies campaign_end_movies(bool gate, uint8_t victory_kind, std::string_view superweapon_win,
                                      std::string_view generic_win, std::string_view finale, std::string_view finale2,
                                      std::string_view post_credits) {
    if (!gate) return {};
    const bool superweapon = victory_kind == 3 || victory_kind == 6 || victory_kind == 7;
    return {superweapon ? superweapon_win : generic_win, finale, finale2, post_credits};
}

std::vector<CampaignEndMovie> campaign_end_movie_chain(const CampaignEndMovies& m) {
    std::vector<CampaignEndMovie> out;
    for (const std::string_view n : {m.win, m.finale, m.finale2})
        if (!data::trim(n).empty()) out.push_back({std::string(data::trim(n)), false});
    out.push_back({"Credits", true});
    if (!data::trim(m.post_credits).empty()) out.push_back({std::string(data::trim(m.post_credits)), false});
    return out;
}

GameOverArt game_over_art(bool victory, bool pick_land, std::string_view victory_text, std::string_view defeat_text,
                          std::string_view land_win, std::string_view space_win, std::string_view land_lose,
                          std::string_view space_lose) {
    GameOverArt a;
    a.text_key = victory ? victory_text : defeat_text;
    const std::string_view land = victory ? land_win : land_lose, space = victory ? space_win : space_lose;
    a.image = pick_land ? (land.empty() ? space : land) : (space.empty() ? land : space);
    return a;
}

int32_t movie_frame_cue(std::span<const int64_t> frames, int64_t prev, int64_t now) {
    for (size_t i = 0; i < frames.size(); ++i)
        if (frames[i] > prev && frames[i] <= now) return static_cast<int32_t>(i);
    return -1;
}

std::string_view win_lose_banner_text(bool local_side_won, bool corruption_mission) {
    if (local_side_won) return corruption_mission ? "TEXT_WIN_CORRUPTION_MISSION" : "TEXT_WIN_TACTICAL";
    return corruption_mission ? "TEXT_LOSE_CORRUPTION_MISSION" : "TEXT_LOSE_TACTICAL";
}

bool start_movie_plays(bool movies_disabled, bool play_mode_switch_movies) {
    return !movies_disabled && play_mode_switch_movies;
}

std::string_view encyclopedia_text_tag(bool skirmish_battle, bool has_mp_text) {
    // ledger: consumes GameObjectType.MP_Encyclopedia_Text
    return skirmish_battle && has_mp_text ? "MP_Encyclopedia_Text" : "Encyclopedia_Text";
}

std::vector<std::string> encyclopedia_text_ids(std::string_view text_ids, std::string_view hero_ability) {
    std::vector<std::string> out = list_words(text_ids);
    // ledger: consumes GameObjectType.Hero_Ability
    for (std::string& w : list_words(hero_ability)) out.push_back(std::move(w));
    return out;
}

bool galactic_build_listed(const std::function<bool(std::string_view)>& flag) {
    // ledger: consumes GameObjectType.Build_Tab_Special_Structures
    // ledger: consumes GameObjectType.Build_Tab_Heroes
    for (const char* tag : {"Build_Tab_Land_Units", "Build_Tab_Space_Units", "Build_Tab_Special_Structures", "Build_Tab_Heroes",
                            "Build_Tab_Outpost", "Build_Tab_Space_Station"})
        if (flag(tag)) return true;  // ledger: consumes GameObjectType.Build_Tab_Outpost
    return false;                    // ledger: consumes GameObjectType.Build_Tab_Space_Station
}

std::vector<ui::GalacticBuildOption> galactic_build_options(const galactic::GalacticSim& g, int32_t player, PlanetIndex planet,
                                                            const std::function<std::string(uint32_t type)>& icon) {
    std::vector<ui::GalacticBuildOption> out;
    if (planet >= g.planets().size() || player < 0 || static_cast<size_t>(player) >= g.players().size()) return out;
    if (g.planets()[planet].owner != player) return out;  // §5.1.1: the bar lists only at the local player's own planet
    const galactic::GalacticSim::QueryScan scan(g);  // const queries only: one player-wide production scan
    for (const uint32_t t : g.buildable(planet, player)) {
        if (t >= g.rules().types.size() || t > 0xFFFFu) continue;
        const galactic::TypeInfo& ti = g.rules().types[t];
        ui::GalacticBuildOption o;
        o.type_index = static_cast<uint16_t>(t);
        o.icon = icon ? icon(t) : std::string();
        o.cost = g.build_cost_for(player, planet, t);
        o.base_cost = ti.build_cost;  // #1124: the price colour's reference (0x3711c0 with no planet)
        o.block = galactic_build_block(g.can_enqueue(player, planet, t));
        o.enabled = o.block == ui::HudBuildOption::Block::None;
        for (uint32_t q = 0; q < 2; ++q)
            for (const galactic::BuildEntry& b : g.queue_of(planet, q))
                if (b.player == player && b.type == t) ++o.queued;
        o.structure = galactic::is_ground_structure_type(ti) || galactic::is_orbital_structure_type(ti) || galactic::is_star_base_type(ti);
        o.production_disabled = g.production_disabled(player, t);
        // GALACTIC_DIALOGS §5.1.1 (0x3145c0): the land tab lists Build_Cost_Credits > 0 types that need a ground base level or
        // are a DUMMY_GROUND_STRUCTURE (the can-build gate's ground-buildable test); every other type is a space-tab option.
        o.space = !(ti.build_cost > 0 && (ti.required_ground_base != 0 || galactic::is_ground_structure_type(ti)));
        out.push_back(std::move(o));
    }
    return out;
}

std::vector<ui::GalacticBuildOption> galactic_build_options(const render::GalacticPanelSnapshot& snap, PlanetIndex planet,
                                                            const std::function<std::string(uint32_t type)>& icon) {
    std::vector<ui::GalacticBuildOption> out;
    if (planet >= snap.queues.planets.size() || snap.local_player < 0) return out;
    for (const render::GalacticQueuePanelSnap::BuildOptionSnap& bo : snap.queues.planets[planet].options) {
        if (bo.type > 0xFFFFu) continue;
        ui::GalacticBuildOption o;
        o.type_index = static_cast<uint16_t>(bo.type);
        o.icon = icon ? icon(bo.type) : std::string();
        o.cost = bo.cost;
        o.base_cost = bo.base_cost;
        o.block = galactic_build_block(bo.reject);
        o.enabled = o.block == ui::HudBuildOption::Block::None;
        o.queued = bo.queued;
        o.structure = bo.structure;
        o.production_disabled = bo.production_disabled;
        o.space = bo.space;
        out.push_back(std::move(o));
    }
    return out;
}

const std::array<std::vector<PausedQueueEntry>, 2>* PausedProduction::at(PlanetIndex planet) const {
    for (size_t i = 0; i < planets.size(); ++i)
        if (planets[i] == planet) return &queues[i];
    return nullptr;
}

namespace {
// The family count of step 18 (structure_family_count) with the previewed queues in place of the sim's.
int32_t paused_family_count(const galactic::GalacticSim& g, PlanetIndex planet, bool orbital,
                            const std::array<std::vector<PausedQueueEntry>, 2>& queues) {
    int32_t n = g.structure_family_count(planet, orbital);
    const auto family = [&g, orbital](uint32_t type) {
        const galactic::TypeInfo& t = g.rules().types[type];
        return orbital ? galactic::is_orbital_structure_type(t) : galactic::is_ground_structure_type(t);
    };
    for (uint32_t q = 0; q < 2; ++q)
        for (const galactic::BuildEntry& e : g.queue_of(planet, q)) n -= family(e.type) ? 1 : 0;
    for (const auto& qv : queues)
        for (const PausedQueueEntry& e : qv) n += family(e.type) ? 1 : 0;
    return n;
}

// Step 18 with the previewed queues: the type's structure family has no free slot left.
bool paused_slots_full(const galactic::GalacticSim& g, PlanetIndex planet, uint32_t type,
                       const std::array<std::vector<PausedQueueEntry>, 2>& queues) {
    const galactic::TypeInfo& t = g.rules().types[type];
    if (planet >= g.planets().size()) return false;
    const size_t pt = static_cast<size_t>(g.planets()[planet].type);
    if (pt >= g.rules().types.size()) return false;
    const galactic::TypeInfo& ptype = g.rules().types[pt];
    if (galactic::is_ground_structure_type(t) && ptype.ground_structure_slots >= 0)
        return paused_family_count(g, planet, false, queues) >= ptype.ground_structure_slots;
    if (galactic::is_orbital_structure_type(t) && ptype.orbital_structure_slots >= 0)
        return paused_family_count(g, planet, true, queues) >= ptype.orbital_structure_slots;
    return false;
}
}  // namespace

std::shared_ptr<const render::GalacticPanelSnapshot> paused_sales(const render::GalacticPanelSnapshot& snap,
                                                                  const galactic::GalacticRules& rules,
                                                                  std::span<const commands::EventData> orders) {
    std::shared_ptr<render::GalacticPanelSnapshot> out;
    for (const commands::EventData& ev : orders) {
        if (ev.type() != commands::EventType::GalacticSell) continue;
        const uint32_t id = ev.u("object");
        const render::GalacticSaleSnap* sale = (out ? *out : snap).find_sale(id);
        if (!sale) continue;
        const int32_t refund = sale->refund, population = sale->type < rules.types.size() ? rules.types[sale->type].population : 0;
        if (!out) out = std::make_shared<render::GalacticPanelSnapshot>(snap);
        const auto sold = [id](const auto& e) { return e.id == id; };
        std::erase_if(out->sales, sold);
        out->economy.local_credits += static_cast<float>(refund);
        out->economy.pop_used -= population;
        for (auto& p : out->planets.planets) {
            const auto level = p.ground_structure_count();
            std::erase_if(p.structures, sold);
            if (p.ground_structure_count() < level) p.ground_base_level = std::min(p.ground_structure_count(), 5);
            p.surface_forces -= static_cast<int32_t>(std::erase_if(p.surface, sold));
        }
        for (auto& f : out->fleets.fleets) {
            if (std::erase_if(f.members, sold) == 0 || !f.members.empty()) continue;
            for (auto& p : out->planets.planets) std::erase(p.orbit_fleet_ids, f.id);  // the last unit takes the fleet along
        }
        std::erase_if(out->fleets.fleets, [](const auto& f) { return f.members.empty(); });
    }
    return out;
}

PausedProduction paused_production(const galactic::GalacticSim& g, int32_t player, std::span<const commands::EventData> orders) {
    PausedProduction pp;
    if (player < 0 || static_cast<size_t>(player) >= g.players().size()) return pp;
    pp.credits = g.credits(player);
    const bool payg = g.pays_as_you_go(player);
    const bool human = g.players()[static_cast<size_t>(player)].human;
    const int32_t max_queue = g.rules().constants.max_build_queue;
    int32_t room = g.population_capped(player) ? g.population_room(player) : -1;
    const auto queues_of = [&pp, &g](PlanetIndex p) -> std::array<std::vector<PausedQueueEntry>, 2>& {
        for (size_t i = 0; i < pp.planets.size(); ++i)
            if (pp.planets[i] == p) return pp.queues[i];
        pp.planets.push_back(p);
        std::array<std::vector<PausedQueueEntry>, 2>& qs = pp.queues.emplace_back();
        for (uint32_t q = 0; q < 2; ++q) {
            const std::span<const galactic::BuildEntry> real = g.queue_of(p, q);
            for (size_t i = 0; i < real.size(); ++i)
                qs[q].push_back({real[i].type, real[i].player, false, static_cast<int32_t>(i), 0.0f});
        }
        return qs;
    };
    for (const commands::EventData& ev : orders) {
        if (ev.type() != commands::EventType::Production) continue;
        const objects::ObjectHandle at = g.store().find(static_cast<objects::ObjectId>(ev.u("location")));
        const PlanetIndex p = g.store().exists(at) ? g.planet_of(at) : kInvalidPlanet;
        if (p == kInvalidPlanet || p >= g.planets().size()) continue;
        if (ev.u("cancel") != 0) {  // cancel(): the issuer's entry at (queue, index), refunded
            const uint32_t q = ev.u("queue"), i = ev.u("index");
            if (q > 1) continue;
            std::array<std::vector<PausedQueueEntry>, 2>& qs = queues_of(p);
            if (i >= qs[q].size() || qs[q][i].player != player) continue;
            const PausedQueueEntry e = qs[q][i];
            if (e.pending) {
                if (!payg) pp.credits += e.cost;  // never started: the whole price back
                if (room >= 0) room += g.rules().types[e.type].population;
                pp.population -= g.rules().types[e.type].population;
            } else {
                const galactic::BuildEntry& b = g.queue_of(p, q)[static_cast<size_t>(e.real_index)];
                pp.credits += galactic::econ::refund_amount(payg, b.remaining, b.build_time, b.cost);
                pp.population -= g.rules().types[e.type].population;
                if (room >= 0) room += g.rules().types[e.type].population;
            }
            qs[q].erase(qs[q].begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        // enqueue(): can_enqueue on the sim, then its queue, slot, population and credit steps with the earlier orders.
        const uint32_t t = ev.u("type_index");
        if (g.can_enqueue(player, p, t) != commands::RejectReason::None) continue;
        const int32_t qk = g.queue_kind(t);
        if (qk < 0) continue;
        std::array<std::vector<PausedQueueEntry>, 2>& qs = queues_of(p);
        if (human && static_cast<int32_t>(qs[static_cast<size_t>(qk)].size()) >= max_queue) continue;
        if (paused_slots_full(g, p, t, qs)) continue;
        const int32_t pop = g.rules().types[t].population;
        if (room >= 0 && pop > room) continue;
        const int32_t cost = g.build_cost_for(player, p, t);
        if (!payg && pp.credits < static_cast<float>(cost)) continue;
        if (!payg) pp.credits -= static_cast<float>(cost);
        if (room >= 0) room -= pop;
        pp.population += pop;
        qs[static_cast<size_t>(qk)].push_back({t, player, true, -1, static_cast<float>(cost)});
    }
    return pp;
}

void apply_paused_production(const PausedProduction& pp, const galactic::GalacticSim& g, int32_t player, PlanetIndex planet,
                             std::vector<ui::GalacticBuildOption>& options) {
    const std::array<std::vector<PausedQueueEntry>, 2>* qs = pp.at(planet);
    const bool payg = player >= 0 && g.pays_as_you_go(player);
    const bool human = player >= 0 && static_cast<size_t>(player) < g.players().size() && g.players()[static_cast<size_t>(player)].human;
    using B = ui::HudBuildOption::Block;
    if (qs) std::erase_if(options, [&](const ui::GalacticBuildOption& o) { return paused_slots_full(g, planet, o.type_index, *qs); });
    for (ui::GalacticBuildOption& o : options) {
        if (qs) {
            o.queued = 0;
            for (const auto& qv : *qs)
                for (const PausedQueueEntry& e : qv) o.queued += e.player == player && e.type == o.type_index ? 1u : 0u;
        }
        // the blocks the orders add (queue length, credits); can_enqueue's own reasons stay.
        if (o.block == B::None || o.block == B::Funds) {
            const int32_t qk = g.queue_kind(o.type_index);
            const bool full = qs && human && qk >= 0 &&
                              static_cast<int32_t>((*qs)[static_cast<size_t>(qk)].size()) >= g.rules().constants.max_build_queue;
            const bool short_of = !payg && pp.credits < static_cast<float>(o.cost);
            o.block = full ? B::QueueFull : short_of ? B::Funds : B::None;
            o.enabled = o.block == B::None;
        }
    }
}

namespace {

int32_t snap_paused_family_count(const render::GalacticPanelSnapshot& snap, const galactic::GalacticRules& rules,
                                 PlanetIndex planet, bool orbital,
                                 const std::array<std::vector<PausedQueueEntry>, 2>& queues) {
    if (planet >= snap.queues.planets.size()) return 0;
    const auto& pq = snap.queues.planets[planet];
    int32_t n = orbital ? pq.orbital_family_count : pq.ground_family_count;
    const auto family = [&rules, orbital](uint32_t type) {
        if (type >= rules.types.size()) return false;
        const galactic::TypeInfo& t = rules.types[type];
        return orbital ? galactic::is_orbital_structure_type(t) : galactic::is_ground_structure_type(t);
    };
    for (const auto& e : pq.ground_queue) n -= family(e.type) ? 1 : 0;
    for (const auto& e : pq.space_queue) n -= family(e.type) ? 1 : 0;
    for (const auto& qv : queues)
        for (const PausedQueueEntry& e : qv) n += family(e.type) ? 1 : 0;
    return n;
}

bool snap_paused_slots_full(const render::GalacticPanelSnapshot& snap, const galactic::GalacticRules& rules,
                            PlanetIndex planet, uint32_t type,
                            const std::array<std::vector<PausedQueueEntry>, 2>& queues) {
    if (type >= rules.types.size() || planet >= snap.planets.planets.size()) return false;
    const galactic::TypeInfo& t = rules.types[type];
    const auto& pe = snap.planets.planets[planet];
    if (galactic::is_ground_structure_type(t) && pe.ground_structure_slots >= 0)
        return snap_paused_family_count(snap, rules, planet, false, queues) >= pe.ground_structure_slots;
    if (galactic::is_orbital_structure_type(t) && pe.orbital_structure_slots >= 0)
        return snap_paused_family_count(snap, rules, planet, true, queues) >= pe.orbital_structure_slots;
    return false;
}

}  // namespace

PausedProduction paused_production(const render::GalacticPanelSnapshot& snap, const galactic::GalacticRules& rules,
                                   std::span<const commands::EventData> orders) {
    PausedProduction pp;
    const int32_t player = snap.local_player;
    if (player < 0) return pp;
    pp.credits = snap.economy.local_credits;
    const bool payg = snap.economy.pays_as_you_go;
    const bool human = snap.economy.local_human;
    const int32_t max_queue = snap.economy.max_build_queue;
    int32_t room = snap.economy.pop_capped ? snap.economy.pop_room : -1;
    const auto queues_of = [&pp, &snap](PlanetIndex p) -> std::array<std::vector<PausedQueueEntry>, 2>& {
        for (size_t i = 0; i < pp.planets.size(); ++i)
            if (pp.planets[i] == p) return pp.queues[i];
        pp.planets.push_back(p);
        std::array<std::vector<PausedQueueEntry>, 2>& qs = pp.queues.emplace_back();
        if (p < snap.queues.planets.size()) {
            const auto& pq = snap.queues.planets[p];
            for (size_t i = 0; i < pq.ground_queue.size(); ++i)
                qs[0].push_back({pq.ground_queue[i].type, pq.ground_queue[i].player, false, static_cast<int32_t>(i), 0.0f});
            for (size_t i = 0; i < pq.space_queue.size(); ++i)
                qs[1].push_back({pq.space_queue[i].type, pq.space_queue[i].player, false, static_cast<int32_t>(i), 0.0f});
        }
        return qs;
    };
    for (const commands::EventData& ev : orders) {
        if (ev.type() != commands::EventType::Production) continue;
        const PlanetIndex p = snap.planets.find_row(ev.u("location"));
        if (p == kInvalidPlanet || p >= snap.queues.planets.size()) continue;
        const auto& pq = snap.queues.planets[p];
        if (ev.u("cancel") != 0) {
            const uint32_t q = ev.u("queue"), i = ev.u("index");
            if (q > 1) continue;
            std::array<std::vector<PausedQueueEntry>, 2>& qs = queues_of(p);
            if (i >= qs[q].size() || qs[q][i].player != player) continue;
            const PausedQueueEntry e = qs[q][i];
            const int32_t pop = e.type < rules.types.size() ? rules.types[e.type].population : 0;
            if (e.pending) {
                if (!payg) pp.credits += e.cost;
                if (room >= 0) room += pop;
                pp.population -= pop;
            } else {
                const auto& real = q == 0 ? pq.ground_queue : pq.space_queue;
                if (e.real_index >= 0 && static_cast<size_t>(e.real_index) < real.size()) {
                    const auto& b = real[static_cast<size_t>(e.real_index)];
                    pp.credits += galactic::econ::refund_amount(payg, b.remaining, b.build_time, b.cost);
                }
                pp.population -= pop;
                if (room >= 0) room += pop;
            }
            qs[q].erase(qs[q].begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        const uint32_t t = ev.u("type_index");
        const render::GalacticQueuePanelSnap::BuildOptionSnap* opt = nullptr;
        for (const auto& bo : pq.options)
            if (bo.type == t) {
                opt = &bo;
                break;
            }
        if (!opt || opt->reject != commands::RejectReason::None || opt->queue_kind < 0 || opt->queue_kind > 1) continue;
        std::array<std::vector<PausedQueueEntry>, 2>& qs = queues_of(p);
        if (human && static_cast<int32_t>(qs[static_cast<size_t>(opt->queue_kind)].size()) >= max_queue) continue;
        if (snap_paused_slots_full(snap, rules, p, t, qs)) continue;
        const int32_t pop = t < rules.types.size() ? rules.types[t].population : 0;
        if (room >= 0 && pop > room) continue;
        if (!payg && pp.credits < static_cast<float>(opt->cost)) continue;
        if (!payg) pp.credits -= static_cast<float>(opt->cost);
        if (room >= 0) room -= pop;
        pp.population += pop;
        qs[static_cast<size_t>(opt->queue_kind)].push_back({t, player, true, -1, static_cast<float>(opt->cost)});
    }
    return pp;
}

void apply_paused_production(const PausedProduction& pp, const render::GalacticPanelSnapshot& snap,
                             const galactic::GalacticRules& rules, PlanetIndex planet,
                             std::vector<ui::GalacticBuildOption>& options) {
    const std::array<std::vector<PausedQueueEntry>, 2>* qs = pp.at(planet);
    const int32_t player = snap.local_player;
    const bool payg = snap.economy.pays_as_you_go;
    const bool human = snap.economy.local_human;
    using B = ui::HudBuildOption::Block;
    if (qs) std::erase_if(options, [&](const ui::GalacticBuildOption& o) { return snap_paused_slots_full(snap, rules, planet, o.type_index, *qs); });
    const auto* pq = planet < snap.queues.planets.size() ? &snap.queues.planets[planet] : nullptr;
    for (ui::GalacticBuildOption& o : options) {
        if (qs) {
            o.queued = 0;
            for (const auto& qv : *qs)
                for (const PausedQueueEntry& e : qv) o.queued += e.player == player && e.type == o.type_index ? 1u : 0u;
        }
        if (o.block == B::None || o.block == B::Funds) {
            int8_t qk = -1;
            if (pq) {
                for (const auto& bo : pq->options)
                    if (bo.type == o.type_index) {
                        qk = bo.queue_kind;
                        break;
                    }
            }
            const bool full = qs && human && qk >= 0 &&
                              static_cast<int32_t>((*qs)[static_cast<size_t>(qk)].size()) >= snap.economy.max_build_queue;
            const bool short_of = !payg && pp.credits < static_cast<float>(o.cost);
            o.block = full ? B::QueueFull : short_of ? B::Funds : B::None;
            o.enabled = o.block == B::None;
        }
    }
}

std::vector<std::u32string> droid_log_rows(std::u32string_view day_text, int32_t cycle, std::u32string_view text, std::u32string_view separator) {
    std::u32string day(day_text);
    std::u32string num;
    for (const char c : std::to_string(cycle)) num.push_back(static_cast<char32_t>(c));
    if (const size_t at = day.find(U"##0"); at != std::u32string::npos) day.replace(at, 3, num);
    else day += (day.empty() ? U"" : U" ") + num;
    return {std::move(day), std::u32string(text), std::u32string(separator)};
}

const char* galactic_announcement(const galactic::GalacticSim& g, const galactic::GalacticEvent& e, int32_t me) {
    using K = galactic::GalacticEventKind;
    if (me < 0) return nullptr;
    switch (e.kind) {
        case K::LandInvade:  // #999 (P4_SIM_SYSTEMS §2.7.3): every Land_Invade 0x2b0520 of the local player
            return e.player == me ? "SFXEvent_Land_Invasion_Commencing" : nullptr;
        case K::PlanetOwnerChanged:
            if (e.player == me && e.other_player != me) return "SFXEvent_Planet_Gained_Control";
            if (e.other_player == me && e.player >= 0 && e.player != me) return "SFXEvent_Planet_Lost_Control";
            return nullptr;
        case K::CorruptionChanged: {
            if (e.planet >= g.planets().size()) return nullptr;
            if (e.player != me && g.planets()[e.planet].owner != me) return nullptr;
            if (e.value >= 0 && e.value != e.other_player) return "SFXEvent_Planet_Corrupted";
            if (e.value < 0 && e.other_player >= 0) return "SFXEvent_Corruption_Removed";
            return nullptr;
        }
        case K::FleetDeparted: {
            const PlanetIndex to = e.other_planet;
            if (to >= g.planets().size() || g.planets()[to].owner != me || e.player < 0 || g.allied(me, e.player)) return nullptr;
            // ui4 t11 (P4_SIM_SYSTEMS §2.7.3): only when the local player has something in the destination's orbit [port:
            // its fleets; whether retail's orbit list also counts the starbase is M].
            bool present = false;
            for (const galactic::FleetState& f : g.fleets()) present = present || (f.alive && f.owner == me && f.planet == to && !f.contents.empty());
            if (!present) return nullptr;
            if (e.fleet < g.fleets().size()) {
                const galactic::FleetState& fl = g.fleets()[e.fleet];
                bool all_hidden = !fl.contents.empty();
                for (const objects::ObjectHandle m : fl.contents)
                    if (g.store().alive(m)) all_hidden = all_hidden && g.hidden(m);
                if (all_hidden) return nullptr;
            }
            return "SFXEvent_Enemy_Fleet_Approaching_Planet";
        }
        default: return nullptr;
    }
}

FleetTooltip fleet_tooltip_summary(std::string_view owner_faction, bool land, std::span<const FleetTooltipGroup> groups, bool all_raid,
                                   bool all_stealth) {
    FleetTooltip out;
    // 0x2eb070 compares the owner faction with the tooltip's +0x2708 / +0x2728 / +0x2748 strings, the three HUD strings
    // space_weapon_faction_icon reads [M]: 0 Rebel, 1 Empire, 2 Underworld, 3 any other.
    static constexpr const char* kSide[4] = {"GOOD", "EVIL", "CORRUPT", "PIRATE"};  // [name-ok: retail TEXT_PIRATE_* tooltip keys]
    out.title = std::string("TEXT_") + kSide[space_weapon_faction_icon(owner_faction)] + (land ? "_LAND_GARRISON" : "_SPACE_FLEET");
    if (!land) {
        if (all_raid) out.badges.emplace_back("TEXT_RAID_FLEET");
        if (all_stealth) out.badges.emplace_back("TEXT_STEALTH_FLEET");
    }
    for (const FleetTooltipGroup& gr : groups) {
        if (gr.count == 0) continue;
        out.total += gr.pop * static_cast<int32_t>(gr.count);
        FleetTooltipCell c;
        c.icon = !gr.known ? "i_button_unknown.tga" : gr.icon.empty() ? "i_button_temporary.tga" : gr.icon;
        if (gr.count >= 2) c.label = "x" + std::to_string(gr.count);
        c.stealth = gr.stealth;
        out.cells.push_back(std::move(c));
    }
    return out;
}

const galactic::FleetState* fleet_by_id(const galactic::GalacticSim& g, uint32_t fleet_id) {
    const objects::ObjectHandle h = g.store().find(static_cast<objects::ObjectId>(fleet_id));
    const uint32_t fi = h ? g.fleet_of(h) : galactic::kNoFleet;
    return fi == galactic::kNoFleet || fi >= g.fleets().size() ? nullptr : &g.fleets()[fi];
}

std::vector<objects::ObjectHandle> fleet_preview_units(const galactic::GalacticSim& g, int32_t me, const galactic::FleetState& fleet) {
    const bool at_planet = fleet.planet != kInvalidPlanet && !fleet.moving;
    // #1600: the local slot-zero button covers every idle fleet sharing that slot.
    const bool shared_slot = at_planet && fleet.owner == me && fleet.slot == 0;
    std::vector<objects::ObjectHandle> units;
    for (const galactic::FleetState& fl : g.fleets()) {
        if (!fl.alive || fl.owner != fleet.owner || fl.planet != fleet.planet) continue;
        if (&fl != &fleet && (!shared_slot || fl.moving || fl.slot != 0)) continue;
        for (const objects::ObjectHandle h : fl.contents)
            if (g.store().alive(h)) units.push_back(h);
    }
    return units;
}

std::vector<const render::GalacticFleetPanelSnap::MemberEntry*> fleet_preview_members(
    const render::GalacticPanelSnapshot& snap, const render::GalacticFleetPanelSnap::FleetEntry& fleet) {
    const bool at_planet = fleet.planet != kInvalidPlanet && !fleet.moving;
    const bool shared_slot = at_planet && fleet.owner == snap.local_player && fleet.slot == 0;
    std::vector<const render::GalacticFleetPanelSnap::MemberEntry*> out;
    for (const auto& fl : snap.fleets.fleets) {
        if (fl.owner != fleet.owner || fl.planet != fleet.planet) continue;
        if (fl.id != fleet.id && (!shared_slot || fl.moving || fl.slot != 0)) continue;
        for (const auto& m : fl.members) out.push_back(&m);
    }
    return out;
}

UpgradeColumn upgrade_column(std::span<const galactic::PersistedUpgradeObject> records) {
    UpgradeColumn out;
    out.count = records.size();
    for (size_t i = 0; i < records.size() && i < 8; ++i) out.types.push_back(records[i].type);
    return out;
}

std::vector<PlanetIndex> fleet_drag_route(const galactic::GalacticSim& g, int32_t me, uint32_t fleet_id, PlanetIndex target) {
    std::vector<PlanetIndex> path;
    if (me < 0 || target >= g.planets().size()) return path;
    const galactic::FleetState* fp = fleet_by_id(g, fleet_id);
    if (!fp) return path;
    const galactic::FleetState& fl = *fp;
    const objects::ObjectHandle h = fl.object;
    if (fl.moving || fl.planet == kInvalidPlanet || fl.planet == target) return path;
    // 0x3da30's request: Path_Request_Init (every flag set), then flags 0..2 = the fleet is hidden, flag 4 = set.
    const bool hidden = g.hidden(h);
    galactic::PathRequest req;
    req.source = fl.planet;
    req.destination = target;
    req.allow_unknown_or_neutral = req.allow_enemy_owned = req.skip_danger_check = hidden;
    req.always_accept_destination = true;
    galactic::PathScratch scratch;
    if (!galactic::find_fleet_path(g.graph(), g.player_view(me), req, scratch, path)) path.clear();
    return path;
}

std::vector<commands::EventData> slot0_consolidation(const galactic::GalacticSim& g, int32_t me, PlanetIndex planet) {
    std::vector<commands::EventData> out;
    if (me < 0 || planet >= g.planets().size()) return out;
    const objects::ObjectStore& st = g.store();
    uint32_t first = commands::kNoObject;
    for (const uint32_t f : g.planets()[planet].orbit) {
        const galactic::FleetState& fl = g.fleets()[f];
        if (!fl.alive || fl.moving || fl.slot != 0 || fl.owner != me || !st.exists(fl.object)) continue;
        const auto id = static_cast<uint32_t>(st.id(fl.object));
        if (first == commands::kNoObject) first = id;
        else out.push_back(galactic::fleet_management_event(galactic::kFleetMerge, first, id, commands::kNoObject));
    }
    return out;
}

DragAbilitySlot drag_ability_slot(const galactic::GalacticSim& g, std::span<const objects::ObjectHandle> group, PlanetIndex target,
                                  const std::function<int32_t(uint32_t type)>& ranking, bool raid) {
    DragAbilitySlot out;
    const objects::ObjectStore& st = g.store();
    size_t live = 0;
    int32_t best = 0;
    for (const objects::ObjectHandle h : group) {
        if (!st.alive(h)) continue;
        const int32_t r = ranking ? ranking(static_cast<uint32_t>(st.type(h))) : 0;
        if (live++ == 0 || r < best) {
            out.member = h;
            best = r;
        }
    }
    if (live == 0 || target >= g.planets().size()) return out;
    const galactic::StoryGates& gates = g.story_gates();
    const bool gated = target < gates.planet.size() && (gates.planet[target] & galactic::StoryGates::kNoAbilities) != 0;
    out.slot = drag_row_slot(galactic::activated_ability_slot_of(g.rules().special, static_cast<uint32_t>(st.type(out.member))), live,
                             gated, raid);
    return out;
}

galactic::ActivatedAbilitySlot drag_row_slot(galactic::ActivatedAbilitySlot member, size_t live, bool gated, bool raid) {
    galactic::ActivatedAbilitySlot out = gated ? galactic::ActivatedAbilitySlot{} : member;
    if (live != 1 && out.kind != kAbilityKindDestroyPlanet) out = {};
    if (raid) out = {kAbilityKindRaid, "TEXT_ABILITY_SLOT_RAID"};
    return out;
}

std::string retreat_countdown_number(float seconds) {
    const float s = seconds > 0.0f ? seconds : 0.0f;
    const int32_t whole = static_cast<int32_t>(s);
    const int32_t ms = static_cast<int32_t>((s - static_cast<float>(whole)) * 1000.0f);
    char buf[32];
    std::snprintf(buf, sizeof buf, " %03d.%03d", static_cast<int>(whole), static_cast<int>(ms));
    return buf;
}

std::string build_countdown_clock(float remaining) {
    const int32_t r = static_cast<int32_t>(remaining > 0.0f ? remaining : 0.0f) + 1;
    char buf[32];
    std::snprintf(buf, sizeof buf, " %02d:%02d", static_cast<int>(r / 60), static_cast<int>(r % 60));
    return buf;
}

int32_t galactic_faction_emblem(std::string_view faction, const galactic::EconomyConstants& constants) {
    if (!constants.good_side_name.empty() && ascii_iequals(faction, constants.good_side_name)) return 0;
    if (!constants.evil_side_name.empty() && ascii_iequals(faction, constants.evil_side_name)) return 1;
    // [name-ok-begin: retail hard-code, docs/re/stored_gameobject_rows.md 0x3d18f0 (the pirate emblem by name)]
    if (ascii_iequals(faction, "Pirate") || ascii_iequals(faction, "Pirates")) return 2;
    // [name-ok-end]
    if (!constants.corrupt_side_name.empty() && ascii_iequals(faction, constants.corrupt_side_name)) return 3;
    return 4;
}

int32_t galactic_fleet_emblem(const objects::GameObjectTypes& types, std::span<const objects::TypeIndex> members,
                              int32_t faction_emblem) {
    for (const objects::TypeIndex t : members) {
        if (t == objects::kNone || t >= types.size()) continue;
        // ledger: consumes GameObjectType.Galactic_Fleet_Override_Icon_Index
        if (const int32_t i = types.get(t, objects::tags::Galactic_Fleet_Override_Icon_Index); i != -1) return i;
    }
    return faction_emblem;
}

}  // namespace alamo::game
#endif
