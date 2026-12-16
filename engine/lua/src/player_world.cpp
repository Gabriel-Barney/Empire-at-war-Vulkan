// State and save/load for the player bindings.

#if defined(ALAMO_LUA_PLAYERS)
#include "alamo/lua/players.hpp"

#include <algorithm>
#include <utility>

#include "alamo/core/ascii.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/economy.hpp"
#include "alamo/objects/type_remap.hpp"

namespace alamo::lua {

// ================================================================ LuaPlayerWorld

void LuaPlayerWorld::attach_galactic(galactic::GalacticSim* sim) {
    sim_ = sim;
    if (sim_) state_.resize(sim_->players().size());
    reset_relations();
}

void LuaPlayerWorld::set_players(std::vector<LuaPlayerSetup> players) {
    state_.assign(players.size(), LuaPlayerState{});
    for (size_t i = 0; i < players.size(); ++i) state_[i].setup = std::move(players[i]);
    reset_relations();
}

void LuaPlayerWorld::reset_relations() {
    const size_t n = state_.size();
    relation_.assign(n * n, static_cast<uint8_t>(PlayerRelation::Enemy));
    for (size_t a = 0; a < n; ++a)
        for (size_t b = 0; b < n; ++b) {
            PlayerRelation r = PlayerRelation::Enemy;
            if (a == b)
                r = PlayerRelation::Self;
            else if (is_neutral(static_cast<int32_t>(a)) || is_neutral(static_cast<int32_t>(b)))
                r = PlayerRelation::Neutral;
            relation_[a * n + b] = static_cast<uint8_t>(r);
        }
}

int32_t LuaPlayerWorld::local_player() const {
    if (valid(local_)) return local_;
    for (size_t p = 0; p < state_.size(); ++p)
        if (is_human(static_cast<int32_t>(p))) return static_cast<int32_t>(p);
    return state_.empty() ? -1 : 0;
}

std::string LuaPlayerWorld::faction_name(int32_t p) const {
    if (!valid(p)) return {};
    if (sim_) {
        const uint32_t f = sim_->players()[static_cast<size_t>(p)].faction;
        return f < sim_->rules().factions.size() ? sim_->rules().factions[f].name : std::string();
    }
    return state_[static_cast<size_t>(p)].setup.faction;
}

bool LuaPlayerWorld::is_human(int32_t p) const {
    if (!valid(p)) return false;
    return sim_ ? sim_->players()[static_cast<size_t>(p)].human : state_[static_cast<size_t>(p)].setup.human;
}

bool LuaPlayerWorld::has_ai(int32_t p) const {
    if (!valid(p)) return false;
    return sim_ ? sim_->players()[static_cast<size_t>(p)].ai : state_[static_cast<size_t>(p)].setup.ai;
}

bool LuaPlayerWorld::is_neutral(int32_t p) const {
    if (!valid(p)) return false;
    if (sim_) {
        const uint32_t f = sim_->players()[static_cast<size_t>(p)].faction;
        return f < sim_->rules().factions.size() && sim_->rules().factions[f].is_neutral;
    }
    return state_[static_cast<size_t>(p)].setup.neutral;
}

std::string LuaPlayerWorld::difficulty_name(int32_t p) const {
    if (!valid(p)) return {};
    if (sim_) {
        const uint32_t d = sim_->players()[static_cast<size_t>(p)].difficulty;
        return d < sim_->rules().difficulties.size() ? sim_->rules().difficulties[d].name : std::string();
    }
    return state_[static_cast<size_t>(p)].setup.difficulty;
}

float LuaPlayerWorld::credits(int32_t p) const {
    if (!valid(p)) return 0.0f;
    return sim_ ? sim_->credits(p) : state_[static_cast<size_t>(p)].setup.credits;
}

float LuaPlayerWorld::give_money(int32_t p, float amount) {
    if (!valid(p)) return 0.0f;
    if (sim_) return sim_->add_credits(p, amount, true);
    LuaPlayerSetup& s = state_[static_cast<size_t>(p)].setup;
    galactic::econ::CreditAccount a{s.credits, s.credit_cap};
    const float applied = galactic::econ::add_credits(a, amount, s.ai, s.credit_multiplier);
    s.credits = a.credits;
    return applied;
}

int32_t LuaPlayerWorld::tech_level(int32_t p) const {
    if (!valid(p)) return 0;
    return sim_ ? sim_->players()[static_cast<size_t>(p)].tech_level : state_[static_cast<size_t>(p)].setup.tech_level;
}

void LuaPlayerWorld::set_tech_level(int32_t p, int32_t level) {
    if (!valid(p)) return;
    if (sim_)
        sim_->set_tech_level(p, level);
    else
        state_[static_cast<size_t>(p)].setup.tech_level = level;
}

int32_t LuaPlayerWorld::find_faction_player(std::string_view faction) const {
    if (sim_) {
        const auto players = sim_->players();
        const auto& factions = sim_->rules().factions;
        const size_t n = std::min(state_.size(), players.size());
        for (size_t p = 0; p < n; ++p) {
            const uint32_t f = players[p].faction;
            if (f < factions.size() && ascii_iequals(factions[f].name, faction)) return static_cast<int32_t>(p);
        }
        return -1;
    }
    for (size_t p = 0; p < state_.size(); ++p)
        if (ascii_iequals(state_[p].setup.faction, faction)) return static_cast<int32_t>(p);
    return -1;
}

int LuaPlayerWorld::faction_known(std::string_view faction) const {
    if (!sim_) return -1;
    for (const galactic::FactionRules& f : sim_->rules().factions)
        if (ascii_iequals(f.name, faction)) return 1;
    return 0;
}

PlayerRelation LuaPlayerWorld::relation(int32_t a, int32_t b) const {
    if (!valid(a) || !valid(b)) return PlayerRelation::Neutral;
    if (a == b) return PlayerRelation::Self;
    // OI lua: with a GalacticSim the sim's relation table is the one source (galactic::Relation = PlayerRelation values).
    static_assert(static_cast<uint8_t>(galactic::Relation::Enemy) == static_cast<uint8_t>(PlayerRelation::Enemy) &&
                  static_cast<uint8_t>(galactic::Relation::Neutral) == static_cast<uint8_t>(PlayerRelation::Neutral) &&
                  static_cast<uint8_t>(galactic::Relation::Ally) == static_cast<uint8_t>(PlayerRelation::Ally) &&
                  static_cast<uint8_t>(galactic::Relation::Self) == static_cast<uint8_t>(PlayerRelation::Self));
    if (sim_) return static_cast<PlayerRelation>(static_cast<uint8_t>(sim_->relation(a, b)));
    const size_t n = state_.size();
    if (relation_.size() != n * n) return PlayerRelation::Neutral;
    return static_cast<PlayerRelation>(relation_[static_cast<size_t>(a) * n + static_cast<size_t>(b)]);
}

void LuaPlayerWorld::set_relation(int32_t a, int32_t b, PlayerRelation r) {
    if (!valid(a) || !valid(b) || a == b || r == PlayerRelation::Self) return;
    if (sim_) {  // OI lua: GalacticSim::set_relation sets both directions (hashed / saved by the sim)
        sim_->set_relation(a, b, static_cast<galactic::Relation>(static_cast<uint8_t>(r)));
        return;
    }
    const size_t n = state_.size();
    if (relation_.size() != n * n) reset_relations();
    relation_[static_cast<size_t>(a) * n + static_cast<size_t>(b)] = static_cast<uint8_t>(r);
    relation_[static_cast<size_t>(b) * n + static_cast<size_t>(a)] = static_cast<uint8_t>(r);
}

int32_t LuaPlayerWorld::enemy_of(int32_t p) const {
    for (size_t q = 0; q < state_.size(); ++q)
        if (relation(p, static_cast<int32_t>(q)) == PlayerRelation::Enemy) return static_cast<int32_t>(q);
    return -1;
}

int32_t LuaPlayerWorld::tech_lock(int32_t p, uint32_t type) const {
    if (!valid(p)) return -1;
    const auto& o = state_[static_cast<size_t>(p)].tech_override;
    const auto it = o.find(type);
    return it == o.end() ? -1 : (it->second ? 1 : 0);
}

void LuaPlayerWorld::hash(StateHasher& h) const {
    h.u32(static_cast<uint32_t>(state_.size()));
    for (const LuaPlayerState& s : state_) {
        h.str(s.setup.faction);
        h.boolean(s.setup.human);
        h.boolean(s.setup.ai);
        h.boolean(s.setup.neutral);
        h.str(s.setup.difficulty);
        h.f32(s.setup.credit_multiplier);
        h.f32(s.setup.credits);
        h.f32(s.setup.credit_cap);
        h.i32(s.setup.tech_level);
        h.i32(s.setup.team);
        h.u32(static_cast<uint32_t>(s.tech_override.size()));
        for (const auto& [type, locked] : s.tech_override) {
            h.u32(type);
            h.boolean(locked);
        }
        h.boolean(s.actor);
        h.i32(s.selected);
        h.i32(s.retreat_requests);
        h.boolean(s.bombing_run_disabled);
        h.boolean(s.orbital_bombardment_disabled);
        h.boolean(s.orbital_bombardment_removed);
        h.boolean(s.black_market_tutorial);
        h.boolean(s.sabotage_tutorial);
        h.u32(static_cast<uint32_t>(s.advisor_hints.size()));
        for (const auto& [name, on] : s.advisor_hints) {
            h.str(name);
            h.boolean(on);
        }
    }
    h.u32(static_cast<uint32_t>(relation_.size()));
    for (const uint8_t r : relation_) h.u8(r);
    h.i32(local_);
    h.boolean(ai_suspended_);
    h.u32(static_cast<uint32_t>(purge_goal_requests.size()));
    for (const int32_t p : purge_goal_requests) h.i32(p);
    h.u32(static_cast<uint32_t>(desire_bonuses.size()));
    for (const DesireBonusRequest& d : desire_bonuses) {
        h.i32(d.player);
        h.str(d.goal);
        h.i32(d.target);
        h.f64(d.bonus);
        h.f64(d.duration);
    }
    h.u32(static_cast<uint32_t>(tactical_releases.size()));
    for (const TacticalCreditRelease& t : tactical_releases) {
        h.i32(t.player);
        h.f64(t.amount);
    }
    h.u32(static_cast<uint32_t>(budget_flushes.size()));
    for (const BudgetFlushRequest& b : budget_flushes) {
        h.i32(b.player);
        h.str(b.category);
    }
}

// ================================================================ N1 save / load

namespace {
constexpr uint32_t kPlayersSaveVersion = 1;
}  // namespace

void LuaPlayerWorld::write(ByteWriter& w) const {
    w.u32(kPlayersSaveVersion).u32(static_cast<uint32_t>(state_.size()));
    for (const LuaPlayerState& s : state_) {
        const LuaPlayerSetup& u = s.setup;
        w.str(u.faction).boolean(u.human).boolean(u.ai).boolean(u.neutral).str(u.difficulty);
        w.f32(u.credit_multiplier).f32(u.credits).f32(u.credit_cap).i32(u.tech_level).i32(u.team);
        w.u32(static_cast<uint32_t>(s.tech_override.size()));
        for (const auto& [type, locked] : s.tech_override) w.u32(type).boolean(locked);
        w.boolean(s.actor).i32(s.selected).i32(s.retreat_requests);
        w.boolean(s.bombing_run_disabled).boolean(s.orbital_bombardment_disabled).boolean(s.orbital_bombardment_removed);
        w.boolean(s.black_market_tutorial).boolean(s.sabotage_tutorial);
        w.u32(static_cast<uint32_t>(s.advisor_hints.size()));
        for (const auto& [name, on] : s.advisor_hints) w.str(name).boolean(on);
    }
    w.u32(static_cast<uint32_t>(relation_.size()));
    for (const uint8_t r : relation_) w.u8(r);
    w.i32(local_).boolean(ai_suspended_);
    w.u32(static_cast<uint32_t>(purge_goal_requests.size()));
    for (const int32_t p : purge_goal_requests) w.i32(p);
    w.u32(static_cast<uint32_t>(desire_bonuses.size()));
    for (const DesireBonusRequest& d : desire_bonuses) w.i32(d.player).str(d.goal).i32(d.target).f64(d.bonus).f64(d.duration);
    w.u32(static_cast<uint32_t>(tactical_releases.size()));
    for (const TacticalCreditRelease& t : tactical_releases) w.i32(t.player).f64(t.amount);
    w.u32(static_cast<uint32_t>(budget_flushes.size()));
    for (const BudgetFlushRequest& b : budget_flushes) w.i32(b.player).str(b.category);
}

bool LuaPlayerWorld::read(ByteReader& r) {
    if (r.u32() != kPlayersSaveVersion || !r.ok()) return false;
    const uint32_t n = r.u32();
    if (!r.ok() || n > r.remaining() / 50 || n > 0xFFFFu) return false;
    if (sim_ && n != sim_->players().size()) return false;
    std::vector<LuaPlayerState> state(n);
    for (LuaPlayerState& s : state) {
        LuaPlayerSetup& u = s.setup;
        u.faction = r.str();
        u.human = r.boolean();
        u.ai = r.boolean();
        u.neutral = r.boolean();
        u.difficulty = r.str();
        u.credit_multiplier = r.f32();
        u.credits = r.f32();
        u.credit_cap = r.f32();
        u.tech_level = r.i32();
        u.team = r.i32();
        const uint32_t nt = r.u32();
        if (!r.ok() || nt > r.remaining() / 5) return false;
        // #144: saved in ascending saved index; read through the active remap (a std::map: kept in current order). The
        // ascending check is on the saved indices.
        uint32_t prev_saved = 0;
        for (uint32_t k = 0; k < nt; ++k) {
            const uint32_t saved = r.u32();
            const bool locked = r.boolean();
            if (!r.ok() || (k > 0 && saved <= prev_saved)) return false;
            prev_saved = saved;
            const uint32_t type = objects::remap_type_index(saved);
            if (type == objects::kRemapGone) return false;
            s.tech_override.emplace(type, locked);
        }
        s.actor = r.boolean();
        s.selected = r.i32();
        s.retreat_requests = r.i32();
        s.bombing_run_disabled = r.boolean();
        s.orbital_bombardment_disabled = r.boolean();
        s.orbital_bombardment_removed = r.boolean();
        s.black_market_tutorial = r.boolean();
        s.sabotage_tutorial = r.boolean();
        const uint32_t nh = r.u32();
        if (!r.ok() || nh > r.remaining() / 5) return false;
        for (uint32_t k = 0; k < nh; ++k) {
            std::string name = r.str();
            const bool on = r.boolean();
            if (!r.ok() || (!s.advisor_hints.empty() && !(s.advisor_hints.rbegin()->first < name))) return false;
            s.advisor_hints.emplace(std::move(name), on);
        }
    }
    const uint32_t nr = r.u32();
    if (!r.ok() || static_cast<uint64_t>(nr) != static_cast<uint64_t>(n) * n || nr > r.remaining()) return false;
    std::vector<uint8_t> relation(nr);
    for (uint8_t& x : relation) {
        x = r.u8();
        if (x > static_cast<uint8_t>(PlayerRelation::Enemy)) return false;
    }
    const int32_t local = r.i32();
    const bool suspended = r.boolean();
    uint32_t m = r.u32();
    if (!r.ok() || m > r.remaining() / 4) return false;
    std::vector<int32_t> purge(m);
    for (int32_t& p : purge) p = r.i32();
    m = r.u32();
    if (!r.ok() || m > r.remaining() / 28) return false;
    std::vector<DesireBonusRequest> desire(m);
    for (DesireBonusRequest& d : desire) {
        d.player = r.i32();
        d.goal = r.str();
        d.target = r.i32();
        d.bonus = r.f64();
        d.duration = r.f64();
    }
    m = r.u32();
    if (!r.ok() || m > r.remaining() / 12) return false;
    std::vector<TacticalCreditRelease> releases(m);
    for (TacticalCreditRelease& t : releases) {
        t.player = r.i32();
        t.amount = r.f64();
    }
    m = r.u32();
    if (!r.ok() || m > r.remaining() / 8) return false;
    std::vector<BudgetFlushRequest> flushes(m);
    for (BudgetFlushRequest& b : flushes) {
        b.player = r.i32();
        b.category = r.str();
    }
    if (!r.ok()) return false;
    state_ = std::move(state);
    relation_ = std::move(relation);
    local_ = local;
    ai_suspended_ = suspended;
    purge_goal_requests = std::move(purge);
    desire_bonuses = std::move(desire);
    tactical_releases = std::move(releases);
    budget_flushes = std::move(flushes);
    return true;
}

}  // namespace alamo::lua

#endif
