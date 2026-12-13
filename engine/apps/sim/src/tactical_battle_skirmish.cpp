// --- skai: skirmish map battles. A skirmish started straight on its _MP_ map (CampaignBattles::start_map_battle with
// BattleConfig::skirmish, TacticalBattle::skirmish_map): the Income_Stream_Ability credit trickle (legacy docs/re/SKIRMISH_SETUP.md).
// The skirmish victory types 0x13 / 0x16 are the victory monitor's (tactical_battle_victory.cpp). Serial code, no
// synced draws; credits go through the host's credit hooks.
#include <algorithm>
#include <span>
#include <vector>
#include <cstdlib>
#include <string>
#include <string_view>

#include "alamo/galactic/campaign.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/objects/behaviors.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/type_fields.hpp"
#include "alamo/sim/l1_loaders.hpp"
#include "alamo/sim/tactical_battle.hpp"

namespace alamo::sim {

namespace {

constexpr float kFps = 30.0f;  // tactical frames per second (the income pay divides by it, 0x6951a0)

float to_f(std::string_view v) { return static_cast<float>(std::atof(std::string(ascii_trim(v)).c_str())); }

}  // namespace

BattleConfig::SkirmishOptions skirmish_option_defaults(const data::GameConstants& gc) {
    BattleConfig::SkirmishOptions o;
    o.set = true;
    o.credits = gc.shared.mp_default_credits.value_or(o.credits);  // GameConstants::shared
    o.heroes = gc.get_bool("MP_Default_Allow_Heroes", o.heroes);
    o.starting_units = gc.get_bool("MP_Default_Free_Starting_Units", o.starting_units);
    o.super_weapons = gc.get_bool("MP_Default_Allow_SuperWeapons", o.super_weapons);
    o.prebuilt_base = gc.get_bool("MP_Default_Pre_Built_Base", o.prebuilt_base);
    if (const auto v = gc.get("MP_Default_Land_Tactical_Win_Condition"))
        if (const int32_t w = parse_skirmish_victory_type(*v); w >= 0) o.land_default_win = static_cast<uint8_t>(w);
    if (const auto v = gc.get("MP_Default_Space_Tactical_Win_Condition"))
        if (const int32_t w = parse_skirmish_victory_type(*v); w >= 0) o.space_default_win = static_cast<uint8_t>(w);
    return o;
}

int32_t parse_skirmish_victory_type(std::string_view text) {
    std::string_view s = text;
    const auto is_space = [](char c) { return c == 0x20 || c == 0x09 || c == 0x0d || c == 0x0a; };
    while (!s.empty() && is_space(s.front())) s.remove_prefix(1);
    while (!s.empty() && is_space(s.back())) s.remove_suffix(1);
    if (s.empty()) return -1;
    if (s.front() >= '0' && s.front() <= '9') {
        int32_t v = 0;
        for (const char c : s) {
            if (c < '0' || c > '9' || v > 0xff) return -1;
            v = v * 10 + (c - '0');
        }
        return v <= 0xff ? v : -1;
    }
    if (s.size() > 9 && ascii_iequals(s.substr(0, 9), "SKIRMISH_")) s.remove_prefix(9);
    static constexpr std::pair<std::string_view, int32_t> kNames[] = {
        {"ALL_ENEMY_UNITS_DESTROYED", 0x12}, {"ALL_ENEMY_BASE_COMPONENTS_DESTROYED", 0x13}, {"ENEMY_COMMAND_HQ_DESTROYED", 0x14},
        {"CONTROL_POINT_DOMINATION", 0x15}, {"SPACE_ENEMY_STARBASE_DESTROYED", 0x16}};
    for (const auto& [name, v] : kNames)
        if (ascii_iequals(s, name)) return v;
    return -1;
}

uint8_t skirmish_win_condition(uint8_t want, bool space, uint8_t land_default, uint8_t space_default) {
    const auto valid = [space](uint8_t w) { return space ? (w == 0x12 || w == 0x16) : (w >= 0x12 && w <= 0x14); };
    if (valid(want)) return want;
    const uint8_t d = space ? space_default : land_default;
    if (valid(d)) return d;
    for (int w = d + 1; w <= 0x16; ++w)
        if (valid(static_cast<uint8_t>(w))) return static_cast<uint8_t>(w);
    return 0x12;  // the lowest of both sets
}

void TacticalBattle::refresh_ai_difficulty(int32_t player) {
    if (!combat_ || player < 0 || static_cast<uint32_t>(player) >= combat_->player_count()) return;
    const galactic::DifficultyRules* d = galaxy_->ai_difficulty(player);  // as the construction: none = 1.0
    combat_->set_player_difficulty(player, d ? d->damage_multiplier : 1.0f, d ? d->health_multiplier : 1.0f, d ? d->shield_multiplier : 1.0f);
}

void TacticalBattle::apply_skirmish_start_credits() {
    // SKIRMISH_SETUP §2 step 3 (0x291d40): EVERY player (Neutral and the other non-playable ones included) gets credits set
    // to the option credits when the skirmish starts. The port's skirmish galaxy may have paid scaffold income before the
    // battle was pushed, so the account is set, not added to.
    if (!skirmish_map() || !cfg_.skirmish_options.set || !callbacks_.credits_add || !callbacks_.credits_get) return;
    const auto want = static_cast<float>(std::max(0, cfg_.skirmish_options.credits));
    for (size_t p = 0; p < galaxy_->players().size(); ++p) {
        const auto pi = static_cast<int32_t>(p);
        callbacks_.credits_add(pi, want - callbacks_.credits_get(pi));
    }
}

void TacticalBattle::sk_garrison_setup() {
    production_state_.sk_garrisons.clear();
    if (!skirmish_map()) return;
    for (int32_t s = 0; s < skirmish_slot_count(); ++s) {  // every slot
        const int32_t p = skirmish_slot_player(s);
        if (p < 0) continue;
        SkGarrison g;
        g.player = p;
        for (uint32_t i = 0; i < parts_.size(); ++i) {
            const Participant& pt = parts_[i];
            if (pt.owner != p || pt.reserve || pt.starbase || pt.structure || pt.map || pt.built || !pt.deployed) continue;
            g.types.push_back(pt.type);
            for (const Unit& u : units_)
                if (u.participant == i) g.ids.push_back(u.id);
        }
        std::sort(g.ids.begin(), g.ids.end());
        if (!g.ids.empty()) production_state_.sk_garrisons.push_back(std::move(g));
    }
}

void TacticalBattle::sk_garrison_upgrade(int32_t player, const std::vector<int32_t>& types, bool add) {
    // tru3 t05 (SKIRMISH_SETUP §2.4 [H]): apply 0x6ffc60 appends each Additional_Garrison_Units type to player +0x2a8, the
    // list the re-delivery 0x287e70 copies into its pending list; remove 0x6ffe30 erases one occurrence of each type
    // (the first, 0x474a0), a start-force entry of the same type included.
    for (SkGarrison& g : production_state_.sk_garrisons) {
        if (g.player != player) continue;
        for (const int32_t t : types) {
            if (t < 0) continue;
            const auto ut = static_cast<uint32_t>(t);
            if (add) {
                g.types.push_back(ut);
            } else if (const auto it = std::find(g.types.begin(), g.types.end(), ut); it != g.types.end()) {
                g.types.erase(it);
            }
        }
    }
}

int32_t TacticalBattle::sk_garrison_delay_frames(int32_t player) const {
    float delay = 20.0f;
    const auto& ps = galaxy_->players();
    const auto& fs = galaxy_->rules().factions;
    if (player >= 0 && static_cast<size_t>(player) < ps.size() && ps[static_cast<size_t>(player)].faction < fs.size())
        if (const std::string_view v = fs[ps[static_cast<size_t>(player)].faction].xml_text("Garrison_Reinforcement_Delay_Seconds");
            !v.empty())
            delay = std::max(0.0f, to_f(v));
    return frames_trunc(delay * 30.0f);
}

float TacticalBattle::garrison_respawn(int32_t player) const {
    for (const SkGarrison& g : production_state_.sk_garrisons) {
        if (g.player != player || g.timer < 0) continue;
        // The timer holds the expiry frame; the delay is recomputed as the arming did (the faction data does not change).
        const int32_t dur = sk_garrison_delay_frames(player);
        if (dur <= 0) return 0.0f;
        const float elapsed = static_cast<float>(static_cast<int32_t>(frame_) - (g.timer - dur));
        return std::clamp(elapsed / static_cast<float>(dur), 0.0f, 1.0f);
    }
    return -1.0f;
}

TacticalBattle::UnitHudStatus TacticalBattle::unit_hud_status(objects::ObjectId id) const {
    UnitHudStatus s;
    const auto it = std::lower_bound(units_.begin(), units_.end(), id, [](const Unit& x, objects::ObjectId v) { return x.id < v; });
    if (it == units_.end() || it->id != id) return s;
    const Unit* u = &*it;
    s.bribed = abilities_ && abilities_->bribed(id);
    // [port] retail sets +0x3a2 bit 2 when the start force spawns (0x2a1eb0 -> 0x2a00b0); the port keeps the flag for the
    // hangar / DEPLOY_TROOPERS spawns it reads elsewhere and finds the start force in the garrison lists instead.
    s.garrison_flag = (u->flags_3a2 & 2u) != 0;
    for (const SkGarrison& g : production_state_.sk_garrisons)
        if (std::binary_search(g.ids.begin(), g.ids.end(), id)) s.garrison_flag = true;
    if (combat_) s.surface = combat_->surface_icon_step(id, s.surface_icon_keep, s.surface_icon);  // #296 surface_mod_icon
    s.garrison_slots = std::max(0, garrison_.capacity(id));
    s.garrison_used = std::clamp(garrison_.used_slots(id), 0, s.garrison_slots);
    // 0x3972c0: +0x328 summed over the team - one per Friendly_Damage_Amount > 0 object attached (0x38d320), i.e. a stuck
    // remote bomb. A team member counts the bombs on every member of its team container.
    const bool team = u->container < teams_.containers.size() && teams_.containers[u->container].team;
    if (combat_) {
        if (!team) s.bombs = combat_->stuck_bombs(id);
        else
            for (const Unit& m : units_)
                if (m.container == u->container) s.bombs += combat_->stuck_bombs(m.id);
    }
    // #296 lt_weather_icon inputs (0x2f9950 [H]): the weapon at obj +0x324 in the type's Projectile_Types (+0xc48), its
    // Projectile_Category (weapon +0x1fe8) 4 / 6 / 7 -> 0x468750 accuracy; TURRET (behaviour 0x0b) -> category 4's; then
    // 0x468510 sight. [M] a Weatherproof owner reads 1.0 here, as for weather_sight_modifier.
    if (weather_.current().active() && l1_.battle_mode() && catalog_) {
        const objects::ObjectStore& st = l1_.battle_mode()->primary();
        const objects::ObjectHandle h = st.find(id);
        if (st.exists(h) && (!abilities_ || abilities_->weather_affected(st.owner(h)))) {
            const objects::GameObjectTypes& ty = catalog_->types();
            const auto projs = ty.get(st.type(h), objects::tags::Projectile_Types);
            const size_t wi = static_cast<size_t>(std::max(0, combat_ ? combat_->weapon_index(id) : 0));
            if (wi < projs.size())
                if (const objects::TypeIndex q = ty.resolve_name(ascii_trim(projs[wi])); q != objects::kNone) {
                    const int32_t cat = ty.get(q, objects::tags::Projectile_Category);
                    if (cat == 4 || cat == 6 || cat == 7)
                        s.weather_accuracy = std::min(s.weather_accuracy, weather_.current().accuracy_modifier(static_cast<uint32_t>(cat)));
                }
            constexpr objects::BehaviorTypeId kTurret = 0x0B;  // TURRET (docs/re/WEAPON_CLIP_GATES.md)
            if (st.has_behavior(h, kTurret)) s.weather_accuracy = std::min(s.weather_accuracy, weather_.current().accuracy_modifier(4));
            s.weather_sight = weather_sight_modifier(id);
        }
    }
    return s;
}

void TacticalBattle::sk_garrison_tick() {
    for (SkGarrison& g : production_state_.sk_garrisons) {
        if (!g.ids.empty() && g.timer < 0 && g.pending.empty()) {
            // 0x2a6a00 -> 0x280c50: the garrison list became empty (skirmish, nothing pending, timer not armed).
            const bool any = std::any_of(g.ids.begin(), g.ids.end(), [this](objects::ObjectId id) {
                const Unit* u = unit_by_id(id);
                return u && u->alive && !u->retreated;
            });
            if (!any) {
                g.ids.clear();
                g.timer = static_cast<int32_t>(frame_) + sk_garrison_delay_frames(g.player);
            }
        }
        if (g.timer >= 0 && static_cast<int32_t>(frame_) >= g.timer) {
            // 0x287e70: on expiry with nothing pending, the start-force list is delivered again.
            g.timer = -1;
            records_.sk_redelivered_.push_back(g.player);  // Reinforcements_Ready_SFXEvent for a local player
            if (space_) {
                g.pending = g.types;
            } else {
                for (const uint32_t t : g.types) {
                    objects::ObjectId key = objects::kNoObjectId;
                    (void)add_built_reserve(g.player, t, key);
                }
            }
        }
    }
}

int32_t TacticalBattle::sk_pending_delivery(int32_t player, bool pop) {
    for (SkGarrison& g : production_state_.sk_garrisons) {
        if (g.player != player || g.pending.empty()) continue;
        const auto t = static_cast<int32_t>(g.pending.front());
        if (pop) g.pending.erase(g.pending.begin());
        return t;
    }
    return -1;
}

IncomeStreamDef parse_income_stream(const objects::GameObjectTypes& types, uint32_t type) {
    IncomeStreamDef out;
    if (type >= types.size()) return out;
    const objects::ObjectTypeDatabase& raw = types.raw();
    const objects::FieldColumns& fc = raw.fields();
    for (const objects::FieldIndex f : types.sub_objects(static_cast<objects::TypeIndex>(type), objects::tags::Abilities)) {
        const std::string_view tag = raw.tag_name(f);
        const bool stream = ascii_iequals(tag, "Income_Stream_Ability"), mod = ascii_iequals(tag, "Income_Stream_Mod_Ability");
        if (!stream && !mod) continue;
        float value = 0.0f, interval = 0.0f, additive = 0.0f, multiplier = 1.0f, owner_pct = 0.0f, interval_mult = 1.0f;
        int32_t category = 0;
        bool split = false, favors = false, full = false, all_allied = false, reverse = false;
        std::string_view target;
        auto yes = [](std::string_view v) { return objects::parse_type_bool(ascii_trim(v)); };
        for (objects::FieldIndex c = f + 1; c < fc.size() && fc.depth[c] > fc.depth[f]; ++c) {
            if (fc.parent[c] != f) continue;
            const std::string_view k = raw.tag_name(c);
            if (ascii_iequals(k, "Base_Income_Value")) value = to_f(fc.text[c]);
            else if (ascii_iequals(k, "Base_Interval_In_Secs")) interval = to_f(fc.text[c]);
            else if (ascii_iequals(k, "Income_Additive_Value")) additive = to_f(fc.text[c]);
            else if (ascii_iequals(k, "Income_Multiplier")) multiplier = to_f(fc.text[c]);
            else if (ascii_iequals(k, "Interval_Multiplier")) interval_mult = to_f(fc.text[c]);
            else if (ascii_iequals(k, "Stacking_Category")) category = static_cast<int32_t>(std::atoi(std::string(ascii_trim(fc.text[c])).c_str()));
            else if (ascii_iequals(k, "Target_Stream_Source")) target = ascii_trim(fc.text[c]);
            else if (ascii_iequals(k, "Affects_All_Allied_Sources")) all_allied = yes(fc.text[c]);
            else if (ascii_iequals(k, "Reverse_Application_Logic")) reverse = yes(fc.text[c]);
            else if (ascii_iequals(k, "Split_Income_With_Allies")) split = yes(fc.text[c]);
            else if (ascii_iequals(k, "Split_Favors_Owner")) favors = yes(fc.text[c]);
            else if (ascii_iequals(k, "Full_Amount_To_Everyone")) full = yes(fc.text[c]);
            else if (ascii_iequals(k, "Owner_Income_Percentage")) owner_pct = to_f(fc.text[c]);
        }
        if (stream) {
            out.value = value;
            out.interval = interval;
            // MCX4_T09_RE_ANSWERS Q10 [H]: the validator 0x703d00 clears Split_Favors_Owner and Full_Amount_To_Everyone when
            // both are set, and Split_Favors_Owner with Owner_Income_Percentage when Split_Income_With_Allies is off; with
            // split on it clamps the percentage (< 0 -> 0, >= 1 -> 0.99). The create 0x703990 sets the mode (1 favors,
            // 2 full, else 0) and copies the percentage only when it is in [0, 1] (0x695420).
            if (favors && full) favors = full = false;
            if (favors && !split) {
                favors = false;
                owner_pct = 0.0f;
            }
            if (split) owner_pct = owner_pct < 0.0f ? 0.0f : (owner_pct >= 1.0f ? 0.99f : owner_pct);
            out.split = split;
            out.mode = favors ? uint8_t{1} : (full ? uint8_t{2} : uint8_t{0});
            out.owner_share = owner_pct >= 0.0f && owner_pct <= 1.0f ? owner_pct : 0.0f;
        } else {
            IncomeModDef m;
            const objects::TypeIndex t = target.empty() ? objects::kNone : types.resolve_name(target);  // resolved at +0x190
            m.target_type = t == objects::kNone ? 0xFFFFFFFFu : static_cast<uint32_t>(t);
            m.multiplier = multiplier;
            m.additive = additive;
            m.interval = interval_mult > 0.0f ? interval_mult : 1.0f;  // validator 0x704880: <= 0 is an error and becomes 1.0
            m.category = category;
            m.all_allied = all_allied;
            m.reverse = reverse;
            out.mods.push_back(m);
        }
    }
    return out;
}

float income_fold(std::span<const IncomeModEntry> entries, int pick) {
    // 0x33fb70: per stacking category the largest value; the category maxima summed in ascending category order.
    std::vector<std::pair<int32_t, float>> best;  // (category, max), kept sorted by category
    for (const IncomeModEntry& e : entries) {
        const float v = pick == 0 ? e.multiplier : pick == 1 ? e.additive : e.interval;
        if (v == 0.0f) continue;  // apply 0x703fe0 adds no entry for m == 1 / a == 0 / im == 1
        const auto it = std::lower_bound(best.begin(), best.end(), e.category,
                                         [](const std::pair<int32_t, float>& b, int32_t c) { return b.first < c; });
        if (it != best.end() && it->first == e.category) {
            if (v > it->second) it->second = v;
        } else {
            best.insert(it, {e.category, v});
        }
    }
    float sum = 0.0f;
    for (const auto& [c, v] : best) sum += v;
    return sum;
}

float income_stream_pay(float base_value, float base_interval, std::span<const IncomeModEntry> entries) {
    // 0x6951a0 / 0x694b30 (MCX4_T09_RE_ANSWERS Q10 [H]): float32, in this order.
    const float m = income_fold(entries, 0), a = income_fold(entries, 1), iv = income_fold(entries, 2);
    const float interval = std::max(1.0f, (1.0f + iv) * base_interval);  // ledger: consumes Income_Stream_Mod_Ability.Interval_Multiplier
    return ((m + 1.0f) * base_value + a) / interval / kFps;
}

float income_share(uint8_t mode, float owner_share, int32_t owner, int32_t recipient, size_t recipients, float pay) {
    if (recipients == 0) return 0.0f;
    const float n = static_cast<float>(recipients);
    if (mode == 2) return pay;  // Full_Amount_To_Everyone: every recipient gets the whole pay
    if (mode == 1) {
        // Split_Favors_Owner (0x694e90): owner s = clamp(pay x pct, 0, pay); every other recipient (pay - s) / N with N
        // counting the owner, so one share is never paid (retail quirk); shares <= 0 are skipped.
        float sh = pay * owner_share;
        sh = sh < 0.0f ? 0.0f : (sh > pay ? pay : sh);
        const float amount = recipient == owner ? sh : (pay - sh) / n;
        return amount > 0.0f ? amount : 0.0f;
    }
    return pay / n;  // equal split (0x694ba0)
}

bool income_mod_applies(const IncomeModDef& mod, uint32_t stream_type, int32_t stream_owner, int32_t mod_owner,
                        std::span<const int32_t> recipients) {
    if (mod.target_type != stream_type) return false;  // Target_Stream_Source (+0x190)
    if (std::find(recipients.begin(), recipients.end(), mod_owner) == recipients.end()) return false;  // 0x537a00 / 0x6950a0
    return mod.all_allied || mod_owner == stream_owner;  // ledger: consumes Income_Stream_Mod_Ability.Affects_All_Allied_Sources
}

const IncomeStreamDef& TacticalBattle::sk_income_of(uint32_t type) {
    if (economy_.income.size() <= type) economy_.income.resize(static_cast<size_t>(type) + 1);
    SkIncome& in = economy_.income[type];
    if (!in.parsed) {
        in.parsed = true;
        in.def = parse_income_stream(catalog_->types(), type);
    }
    return in.def;
}

void TacticalBattle::sk_income(const TacticalMode& mode) {
    // Income_Stream_Ability [trace]: every frame each recipient gets its share of ((M + 1) x Base_Income_Value + A) / I / FPS,
    // a float add into its credits. The retail Geonosis trace (q2f, 2026-10-30) shows the human's credits at 6000 + 299.7 /
    // 599.4 / 899.1 after 1800 / 3600 / 5400 frames: 50 per 10 s paid per frame (a per-interval payout would give exactly
    // 300 / 600 / 900; the 0.3 shortfall per 1800 frames is the float rounding of a 1/6 credit add near 6000).
    if (!skirmish_map() || !callbacks_.credits_add) return;
    const objects::ObjectStore& st = mode.primary();
    economy_.begin_frame(galaxy_ ? galaxy_->players().size() : 0);  // #725 (0x3639d0 zeroes +0x7c each frame)
    // mcx4 tac2 (MCX4_T09_RE_ANSWERS Q10 "Interval_Multiplier" / "Affects_All_Allied_Sources" [H], apply 0x703fe0): the live
    // mod sources this frame (unit order), each mod with its owner. [port] Every mod of a live object counts (the supply-dock
    // mods, Initially_Enabled No, are up from frame 0 as in the trace; the hard point's loss is not modelled);
    // Reverse_Application_Logic mods (the power generators' penalties) are not applied.
    struct LiveMod {
        IncomeModDef mod;
        int32_t owner;
    };
    std::vector<LiveMod> mods;
    for (const Unit& u : units_) {
        if (!u.alive || u.retreated || !st.alive(u.h)) continue;
        const IncomeStreamDef& d = sk_income_of(u.type);
        for (const IncomeModDef& m : d.mods)
            if (!m.reverse && m.target_type != 0xFFFFFFFFu) mods.push_back({m, st.owner(u.h)});
    }
    std::vector<int32_t> recipients;
    std::vector<IncomeModEntry> entries;
    for (const Unit& u : units_) {
        if (!u.alive || u.retreated || !st.alive(u.h)) continue;
        const int32_t owner = st.owner(u.h);
        if (owner < 0 || skirmish_slot_of(owner) < 0) continue;  // every slot
        const IncomeStreamDef& in = sk_income_of(u.type);
        if (in.value <= 0.0f || in.interval <= 0.0f) continue;
        // MCX4_T09_RE_ANSWERS Q10 [H] (0x7038b0): without Split_Income_With_Allies the owner only; with it the players allied
        // with the owner (the owner included [M]) whose faction Is_Playable, paid in ascending player id. [port] the set is
        // rebuilt every frame (skirmish alliances do not change during a battle).
        recipients.clear();
        if (!in.split || !galaxy_) {
            recipients.push_back(owner);
        } else {
            const int32_t np = static_cast<int32_t>(galaxy_->players().size());
            for (int32_t q = 0; q < np; ++q)
                if (bt_allied(owner, q) && vm_player_playable(q)) recipients.push_back(q);
        }
        if (recipients.empty()) continue;
        // The stream's mod entries: a mod on this source type whose owner is a recipient of the stream, and either
        // Affects_All_Allied_Sources or the stream owner is the mod owner (0x703fe0 / 0x537a00 / 0x6950a0).
        entries.clear();
        for (const LiveMod& lm : mods) {
            if (!income_mod_applies(lm.mod, u.type, owner, lm.owner, recipients)) continue;
            IncomeModEntry e;
            e.category = lm.mod.category;
            e.multiplier = lm.mod.multiplier != 1.0f ? lm.mod.multiplier - 1.0f : 0.0f;
            e.additive = lm.mod.additive;
            e.interval = lm.mod.interval != 1.0f ? lm.mod.interval - 1.0f : 0.0f;
            entries.push_back(e);
        }
        const float pay = income_stream_pay(in.value, in.interval, entries);
        for (const int32_t q : recipients) {
            const float amount = income_share(in.mode, in.owner_share, owner, q, recipients.size(), pay);
            if (amount > 0.0f || in.mode != 1) callbacks_.credits_add(q, amount);
            economy_.credit(q, amount);
        }
    }
    sk_losing_team_bonus(mode);
}

std::vector<std::pair<int32_t, float>> losing_team_bonus(std::span<const LosingTeamPlayer> players,
                                                         const std::function<bool(int32_t, int32_t)>& allied, float pct,
                                                         const std::function<bool(int32_t)>& group_paid) {
    std::vector<std::pair<int32_t, float>> out;
    std::vector<const LosingTeamPlayer*> g[3];
    for (const LosingTeamPlayer& p : players) {
        if (g[0].empty() || allied(p.player, g[0][0]->player)) g[0].push_back(&p);
        else if (g[1].empty() || allied(p.player, g[1][0]->player)) g[1].push_back(&p);
        else g[2].push_back(&p);
    }
    for (const auto& grp : g)
        if (grp.empty()) return out;
    for (const LosingTeamPlayer* p : g[2])
        if (!allied(p->player, g[2][0]->player)) return out;  // a fourth alliance: no bonus (599564 [H])
    float s[3] = {0.0f, 0.0f, 0.0f};
    for (int i = 0; i < 3; ++i)
        for (const LosingTeamPlayer* p : g[i]) s[i] += p->income;
    if (s[0] == 0.0f && s[1] == 0.0f && s[2] == 0.0f) return out;
    // the top group: a group tied with it is paid (S_top - S_G) = 0, so which of the tied ones is "top" changes nothing
    const int top = s[1] > s[0] ? (s[2] > s[1] ? 2 : 1) : (s[2] > s[0] ? 2 : 0);
    for (int i = 0; i < 3; ++i) {
        if (i == top || !group_paid(g[i][0]->player)) continue;
        const float x = (s[top] - s[i]) * pct;
        const size_t n = g[i].size();
        for (const LosingTeamPlayer* p : g[i]) {
            const float w = n < 2 ? 1.0f : s[i] > 0.0f ? 1.0f - p->income / s[i] : 1.0f / static_cast<float>(n);
            if (w * x > 0.0f) out.emplace_back(p->player, w * x);
        }
    }
    return out;
}

void TacticalBattle::sk_losing_team_bonus(const TacticalMode& mode) {
    const float pct = catalog_->losing_team_bonus_pct();
    if (pct == 0.0f || !galaxy_) return;
    std::vector<LosingTeamPlayer> players;
    for (int32_t q = 0; q < static_cast<int32_t>(economy_.frame_income.size()); ++q)
        if (vm_player_playable(q)) players.push_back({q, economy_.frame_income[static_cast<size_t>(q)]});
    const objects::ObjectStore& st = mode.primary();
    static const objects::BehaviorTypeId kStarBase = objects::behavior_type_id("DUMMY_STAR_BASE");
    const auto paid = [&](int32_t first) {
        if (!space_) return true;  // the station test is space-only (mode type 2, 599658 [H])
        if (kStarBase == objects::kNoBehavior) return false;
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && st.has_behavior(h, kStarBase) && st.owner(h) >= 0 && bt_allied(first, st.owner(h))) return true;
        return false;
    };
    // [port] retail skips a player of a defeated alliance (player +0x488, 0x38eb10 [M]); not modelled.
    for (const auto& [q, amount] : losing_team_bonus(players, [&](int32_t a, int32_t b) { return a == b || bt_allied(a, b); }, pct, paid))
        callbacks_.credits_add(q, amount);
}

}  // namespace alamo::sim
