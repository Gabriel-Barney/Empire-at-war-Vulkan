#include "alamo/galactic/campaign.hpp"

#include <algorithm>
#include <array>

namespace alamo::galactic {

// ---- credits --------------------------------------------------------------------------------------------------

float GalacticSim::add_credits(int32_t player, float amount, bool notify_ai) {
    if (!valid_player(player)) return 0.0f;
    PlayerState& p = players_[static_cast<size_t>(player)];
    const float applied = econ::add_credits(p.account, amount, p.ai, credit_multiplier(player));
    if (notify_ai) notify_ai_credits(player, applied);  // GE 1.1 step 5 -> 0x4b0310 (A2K_T10_CREDIT_NOTIFY_RE)
    // q6 t21 (Q6_T15 "ELIM C") [H]: Add_Credits 0x27f370 tests Credits_Accrued for this player. [port] after the AI
    // notification (the order inside 0x27f370 is not recorded; the notification only reads).
    victory_test(player, VictoryCondition::CreditsAccrued);
    return applied;
}

void GalacticSim::recompute_credit_caps() {
    // 0x288f40 for every player in index order [H]. The "uncapped" game-mode test is [L]: assumed false.
    for (size_t i = 0; i < players_.size(); ++i) {
        econ::CreditAccount& a = players_[i].account;
        a.cap = econ::credit_cap(planets_owned(static_cast<int32_t>(i)), rules_->constants.credit_cap_per_planet);
        a.credits = std::min(a.credits, a.cap);
    }
}

// ---- income ---------------------------------------------------------------------------------------------------

int32_t GalacticSim::planet_base(const PlanetState& p) const {
    if (p.type >= rules_->types.size()) return 0;
    if (p.destroyed) return rules_->types[p.type].destroyed_credit_value;
    return p.base_value;
}

void GalacticSim::set_income_entry(PlanetState& p, uint8_t kind, float value) {
    for (IncomeEntry& e : p.income)
        if (e.kind == kind) {
            e.value = value;
            return;
        }
    IncomeEntry e;
    e.kind = kind;
    e.value = value;
    p.income.push_back(e);  // new entries go to the tail [H]
}

void GalacticSim::remove_income_entry(PlanetState& p, uint8_t kind) {
    p.income.erase(std::remove_if(p.income.begin(), p.income.end(), [kind](const IncomeEntry& e) { return e.kind == kind; }),
                   p.income.end());
}

float GalacticSim::planet_income(PlanetIndex planet, bool gross) {
    if (!valid_planet(planet)) return 0.0f;
    PlanetState& p = planets_[planet];
    const int32_t now = frame_;
    const EconomyConstants& c = rules_->constants;
    // 1. halted [H]
    if (now <= p.halt_until) return 0.0f;
    // 2. expire breakdown entries (expiry < now) [H]
    p.income.erase(std::remove_if(p.income.begin(), p.income.end(), [now](const IncomeEntry& e) { return e.expiry < now; }),
                   p.income.end());
    // 3. refresh the four standard entries [H]
    const int32_t b = planet_base(p);
    const TypeInfo& ti = rules_->types[p.type];
    set_income_entry(p, kIncomeBase, econ::income_base(b, p.black_market));
    bool keep = false;
    const ForceSide owner_side = valid_player(p.owner) ? faction_of(p.owner).force_alignment : ForceSide::Neutral;
    const float force = econ::income_force(b, owner_side, ti.the_force, ti.force_strength, c.credit_alignment_bonus,
                                           c.credit_alignment_penalty, &keep);
    if (keep) set_income_entry(p, kIncomeForce, force);
    else remove_income_entry(p, kIncomeForce);
    // Political: only when the owner is not the first Is_Neutral faction's player [H]. ASSUMPTION [L]: the
    // entry is removed when the value is 0 (GE: "some kinds remove their entry when the value is 0").
    const float political = p.owner != neutral_player_ ? econ::income_political(b, p.control, c.political_income_curve) : 0.0f;
    if (political != 0.0f) set_income_entry(p, kIncomePolitical, political);
    else remove_income_entry(p, kIncomePolitical);
    // Trade routes: links in link order; the neighbour must be held by the owner (or an ally: no alliance
    // model yet [M]) and the factor > 0 [H]. Removal at 0 [L] as above.
    float gain = 0.0f;
    for (uint32_t r : p.links) {
        const PlanetIndex nb = map_.routes.point_a[r] == planet ? map_.routes.point_b[r] : map_.routes.point_a[r];
        const float factor = map_.routes.credit_gain_factor[r];
        if (valid_planet(nb) && valid_player(p.owner) && planets_[nb].owner == p.owner && factor > 0.0f) gain += factor;
    }
    const float trade = econ::income_trade(b, gain);
    if (trade != 0.0f) set_income_entry(p, kIncomeTrade, trade);
    else remove_income_entry(p, kIncomeTrade);
    // 4. sum front to back [H]
    float sum = 0.0f;
    for (const IncomeEntry& e : p.income) sum += e.value;
    // 5./6. clamp, siphon [H]
    bool siphon = false;
    if (!gross && p.siphon_player != kNoPlayer) {
        if (p.corruption == kCorruptionNone && p.siphon_until < now) {  // siphon ended (0x3ff1f0)
            p.clear_siphon();  // 0x3ff1f0 clears the whole record
            ++reveal_.meta_gen;
        } else {
            siphon = true;
        }
    }
    float siphoned = 0.0f;
    const float net = econ::income_finish(sum, p.min_income_set, p.min_income, p.max_income_set, p.max_income, siphon,
                                          p.siphon_fraction, &siphoned);
    if (siphon && p.siphon_fraction >= 0.0f && p.siphon_fraction <= 1.0f) p.siphon_amount = siphoned;
    return net;
}

float GalacticSim::planet_income_preview(PlanetIndex planet) const {
    float sum = 0.0f;
    if (!planet_income_preview_sum(planet, &sum)) return 0.0f;
    const PlanetState& p = planets_[planet];
    float siphoned = 0.0f;
    return econ::income_finish(sum, p.min_income_set, p.min_income, p.max_income_set, p.max_income, false, 0.0f, &siphoned);
}

float GalacticSim::planet_income_net_preview(PlanetIndex planet, float* siphoned, std::vector<IncomeLine>* lines) const {
    if (siphoned) *siphoned = 0.0f;
    if (lines) lines->clear();
    float sum = 0.0f;
    if (!planet_income_preview_sum(planet, &sum, lines)) return 0.0f;
    const PlanetState& p = planets_[planet];
    // planet_income's step 6: the siphon runs unless it has ended (0x3ff1f0's test) [H].
    const bool siphon = p.siphon_player != kNoPlayer && !(p.corruption == kCorruptionNone && p.siphon_until < frame_);
    float taken = 0.0f;
    const float net = econ::income_finish(sum, p.min_income_set, p.min_income, p.max_income_set, p.max_income, siphon,
                                          p.siphon_fraction, &taken);
    if (siphoned) *siphoned = taken;
    return net;
}

float GalacticSim::player_income_preview(int32_t player) const {
    // player_income(player, consume = false) without planet_income's list refresh / siphon writes [H order].
    if (!valid_player(player)) return 0.0f;
    const FactionRules& fr = faction_of(player);
    if (fr.is_neutral || !fr.can_control_planets || !fr.is_playable) return 0.0f;
    float s = 0.0f;
    for (PlanetIndex i = 0; i < planets_.size(); ++i) {
        if (!planets_[i].is_planet) continue;
        if (planets_[i].owner == player) {
            s += planet_income_net_preview(i);
        } else if (planets_[i].corruption != kCorruptionNone && fr.benefits_from_corruption) {
            const float pct = econ::corruption_income_pct(rules_->constants, planets_[i].corruption);
            if (pct > 0.0f) {
                const float g = planet_income_preview(i) * pct;
                if (g > 0.0f) s += g;
            }
        }
        if (planets_[i].siphon_player == player) {
            float taken = 0.0f;
            planet_income_net_preview(i, &taken);
            s += taken;
        }
        if (fr.benefits_from_corruption && planets_[i].piracy_pool > 0.0f) s += planets_[i].piracy_pool;
    }
    return s;
}

bool GalacticSim::planet_income_preview_sum(PlanetIndex planet, float* out, std::vector<IncomeLine>* lines) const {
    // The summation order is part of the AI token values (and so of the AI / campaign CRCs): keep it.
    if (planet >= planets_.size()) return false;
    const PlanetState& p = planets_[planet];
    if (!p.is_planet || p.type >= rules_->types.size()) return false;
    if (frame_ <= p.halt_until) return false;
    const EconomyConstants& c = rules_->constants;
    const int32_t b = p.destroyed ? rules_->types[p.type].destroyed_credit_value : p.base_value;
    float sum = 0.0f;
    const auto add = [&](uint8_t kind, float value, uint32_t tag = 0) {
        sum += value;
        if (lines && (kind == kIncomeBase || value != 0.0f)) lines->push_back({kind, value, tag});
    };
    for (const IncomeEntry& e : p.income)
        if (e.kind == kIncomeAbility && e.expiry >= frame_) add(e.kind, e.value, e.tag);
    add(kIncomeBase, econ::income_base(b, p.black_market));
    bool keep = false;
    const ForceSide owner_side =
        valid_player(p.owner) && players_[static_cast<size_t>(p.owner)].faction < rules_->factions.size()
            ? rules_->factions[players_[static_cast<size_t>(p.owner)].faction].force_alignment
            : ForceSide::Neutral;
    const float force = econ::income_force(b, owner_side, rules_->types[p.type].the_force, rules_->types[p.type].force_strength,
                                           c.credit_alignment_bonus, c.credit_alignment_penalty, &keep);
    if (keep) add(kIncomeForce, force);
    if (p.owner != neutral_player_) add(kIncomePolitical, econ::income_political(b, p.control, c.political_income_curve));
    float gain = 0.0f;
    for (const uint32_t rt : p.links) {
        const PlanetIndex nb = map_.routes.point_a[rt] == planet ? map_.routes.point_b[rt] : map_.routes.point_a[rt];
        const float factor = map_.routes.credit_gain_factor[rt];
        if (nb < planets_.size() && planets_[nb].is_planet && valid_player(p.owner) && planets_[nb].owner == p.owner && factor > 0.0f)
            gain += factor;
    }
    add(kIncomeTrade, econ::income_trade(b, gain));
    *out = sum;
    return true;
}

float GalacticSim::player_income(int32_t player, bool consume) {
    if (!valid_player(player)) return 0.0f;
    const FactionRules& fr = faction_of(player);
    if (fr.is_neutral || !fr.can_control_planets || !fr.is_playable) return 0.0f;  // [H]
    float s = 0.0f;
    for (PlanetIndex i = 0; i < planets_.size(); ++i) {
        if (!planets_[i].is_planet) continue;
        if (planets_[i].owner == player) {
            s += planet_income(i, false);
        } else if (planets_[i].corruption != kCorruptionNone && fr.benefits_from_corruption) {
            const float pct = econ::corruption_income_pct(rules_->constants, planets_[i].corruption);
            if (pct > 0.0f) {
                const float g = planet_income(i, true) * pct;
                if (g > 0.0f) s += g;
            }
        }
        if (planets_[i].siphon_player == player) {
            planet_income(i, false);  // refreshes the siphon amount first [H]
            s += planets_[i].siphon_amount;
        }
        if (fr.benefits_from_corruption && planets_[i].piracy_pool > 0.0f) {
            s += planets_[i].piracy_pool;
            if (consume) planets_[i].piracy_pool = 0.0f;  // first such player takes the pool [H]
        }
    }
    return s;
}

void GalacticSim::fiscal_cycle() {
    // GE 1.2 [H]
    last_income_.assign(players_.size(), 0.0f);  // A2 galactic: the raw cycle income per player
    // A2 gal t03 (A2GAL_READINGS 1.1) [H]: the AI income tick fires per player inside the payment loop, right after
    // that player's Add_Credits, with the raw Player_Income I (before the AI Credit_Multiplier, the zero floor and the
    // cap clamp), only for a non-human AI player, and never on a zero-income cycle. The accrual (0x614340) belongs to
    // engine/ai: it listens through the income hooks; listeners only read the sim.
    const std::vector<std::pair<uint32_t, IncomeHook>> hooks = hooks_.income;  // a listener may register another
    IncomeTick tick;
    tick.period_seconds = rules_->constants.fiscal_cycle_seconds;  // T = Fiscal_Cycle_Time_In_Secs (AI_GALACTIC_3 §8)
    tick.day = cycle_counter_ + 1;  // the day this cycle completes (the counter itself increments after the loop)
    tick.frame = frame_;
    for (size_t i = 0; i < players_.size(); ++i) {
        const float income = player_income(static_cast<int32_t>(i), true);
        if (income == 0.0f) continue;  // no Add_Credits, no AI tick [H]
        add_credits(static_cast<int32_t>(i), income, false);
        last_income_[i] = income;
        if (!players_[i].ai || players_[i].human) continue;
        tick.player = static_cast<int32_t>(i);
        tick.gain = income;
        for (const auto& h : hooks) h.second(tick);
    }
    last_cycle_frame_ = next_cycle_frame_;
    next_cycle_frame_ += econ::fiscal_period_frames(rules_->constants.fiscal_cycle_seconds);
    ++cycle_counter_;
    // q6 t21 (Q6_T15 "ELIM C") [H]: Cycles_Elapsed is tested at each week rollover, every player in order, first pass
    // wins. [port] right after the counter increments (before the black-market reroll and the day event).
    victory_tests({VictoryCondition::CyclesElapsed});
    // Black-market reroll, planet order, one draw per qualifying planet. OPEN ITEM [M] (GE 7 item 2): the
    // original draws from the LCG at 0x140a13e24; MAIN_LOOP 3.x calls it "a per-planet random value from the
    // synchronized RNG", so the port uses the session's synced SimRng.
    for (PlanetState& p : planets_) {
        if (!p.is_planet || !p.black_market_influences) continue;
        p.black_market = p.destroyed ? 1.0f
                                     : rng_->range_float(rules_->constants.black_market_min, rules_->constants.black_market_max);
    }
    GalacticEvent ev;
    ev.kind = GalacticEventKind::GalacticDayPassed;
    ev.value = cycle_counter_;
    emit(ev);
}

}  // namespace alamo::galactic
