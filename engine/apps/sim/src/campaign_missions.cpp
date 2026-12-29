#include "alamo/sim/campaign_missions.hpp"

#include <algorithm>
#include <cstdlib>
#include <string_view>

#include "alamo/core/ascii.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/sim/story_session.hpp"
#include "save_io.hpp"

namespace alamo::sim {

namespace {

template <class F>
bool any_queued(const galactic::ConflictManager& cm, F&& test) {
    return std::any_of(cm.space_queue().begin(), cm.space_queue().end(), test) ||
           std::any_of(cm.land_queue().begin(), cm.land_queue().end(), test);
}

bool fought_in(const CampaignMissions::CorruptionMission& m, const galactic::ConflictInfo& c) {
    return m.planet == c.planet && m.player == c.attacker && m.kind == c.kind;
}

}  // namespace

bool CampaignMissions::human(int32_t player) const {
    return player >= 0 && static_cast<size_t>(player) < sim_->players().size() && sim_->players()[static_cast<size_t>(player)].human;
}

void CampaignMissions::pause_galaxy(bool raise) {
    if (cm_->pause) cm_->pause(raise);
    else if (raise) sim_->push_pause();
    else sim_->pop_pause();
}

// ---- the galaxy's conflicts ----

void CampaignMissions::invaded(int32_t attacker, std::span<const objects::ObjectHandle> units) {
    if (human(attacker)) last_invade_.assign(units.begin(), units.end());
}

bool CampaignMissions::queued_mission(const galactic::ConflictInfo& c) const {
    return std::any_of(queued_.begin(), queued_.end(), [&c](const CorruptionMission& m) { return fought_in(m, c); });
}

bool CampaignMissions::in_queued_conflict(int32_t player) const {
    return any_queued(*cm_, [this, player](const galactic::ConflictInfo& c) {
        return (c.attacker == player || c.defender == player) && !queued_mission(c);
    });
}

bool CampaignMissions::holds_conflicts() const {
    return sim_->story_block() && !any_queued(*cm_, [this](const galactic::ConflictInfo& c) { return queued_mission(c); });
}

// ---- corruption missions (galactic special_data.hpp CorruptionChoiceDef) ----

commands::EventData corruption_command(uint32_t defiler_id, uint32_t planet_id, int8_t type) {
    uint8_t b[9];
    for (int i = 0; i < 4; ++i) {
        b[i] = static_cast<uint8_t>(defiler_id >> (8 * i));
        b[4 + i] = static_cast<uint8_t>(planet_id >> (8 * i));
    }
    b[8] = static_cast<uint8_t>(type);
    commands::EventData e(commands::EventType::SpecialAbility);
    e.set("kind", kSpecialAbilityCorrupt).set_bytes("data", std::span<const uint8_t>(b, sizeof b));
    return e;
}

bool read_corruption_command(const commands::EventData& ev, uint32_t& defiler_id, uint32_t& planet_id, int8_t& type) {
    if (ev.type() != commands::EventType::SpecialAbility || ev.u("kind") != kSpecialAbilityCorrupt) return false;
    const std::span<const uint8_t> b = ev.bytes_view("data");
    if (b.size() != 9) return false;
    defiler_id = planet_id = 0;
    for (int i = 0; i < 4; ++i) {
        defiler_id |= static_cast<uint32_t>(b[static_cast<size_t>(i)]) << (8 * i);
        planet_id |= static_cast<uint32_t>(b[static_cast<size_t>(4 + i)]) << (8 * i);
    }
    type = static_cast<int8_t>(b[8]);
    return true;
}

commands::RejectReason CampaignMissions::corruption_command(uint8_t player, const commands::EventData& ev) {
    uint32_t defiler = 0, planet_id = 0;
    int8_t type = -1;
    if (!read_corruption_command(ev, defiler, planet_id, type)) return commands::RejectReason::Unhandled;
    const galactic::GalacticSim& gs = *sim_;
    const objects::ObjectStore& st = gs.store();
    const objects::ObjectHandle dh = defiler <= 0x7FFFFFFFu ? st.find(static_cast<objects::ObjectId>(defiler)) : objects::ObjectHandle{};
    if (!st.alive(dh) || st.owner(dh) != static_cast<int32_t>(player)) return commands::RejectReason::InvalidUnit;  // §4.5 step 1
    PlanetIndex planet = kInvalidPlanet;
    for (size_t i = 0; i < gs.planets().size(); ++i)
        if (st.exists(gs.planets()[i].object) && static_cast<uint32_t>(st.id(gs.planets()[i].object)) == planet_id) planet = static_cast<PlanetIndex>(i);
    if (planet == kInvalidPlanet) return commands::RejectReason::InvalidTarget;
    last_corruption_ = start_corruption(planet, static_cast<int32_t>(player), type);
    // P4 sim: the defiler departs on both executor paths (P4_SIM_SYSTEMS §5.5): respawn at the planet after
    // Default_Hero_Respawn_Time, despawn now.
    if (last_corruption_ != CorruptionStart::Refused) sim_->hero_depart(dh, planet, 0.0f);
    return last_corruption_ == CorruptionStart::Refused ? commands::RejectReason::NotAllowed : commands::RejectReason::None;
}

CampaignMissions::CorruptionStart CampaignMissions::start_corruption(PlanetIndex planet, int32_t player, int8_t type,
                                                                     std::vector<objects::ObjectHandle> units) {
    galactic::GalacticSim& gs = *sim_;
    if (planet >= gs.planets().size() || player < 0 || static_cast<size_t>(player) >= gs.players().size()) return CorruptionStart::Refused;
    const galactic::PlanetState& ps = gs.planets()[planet];
    // §4.5 steps: a planet without corruption in progress (+0x2f4 == -1) [the destroyed / blocked bytes: not modelled];
    // the planet type's first choice of that type; credits >= cost (the int-rounded Credit_Cost); the charge and the
    // unit requirement are GalacticSim::corruption_charge's (below).
    if (!ps.is_planet || ps.owner == player || ps.corruption != galactic::kCorruptionNone) return CorruptionStart::Refused;
    const galactic::CorruptionChoiceDef* o = gs.corruption_choice(planet, type);
    if (!o) return CorruptionStart::Refused;
    const float cost = static_cast<float>(o->credit_cost_rounded);
    if (gs.credits(player) < cost) return CorruptionStart::Refused;
    // Mission only with a tactical slot, a non-AI corrupting player, single player [§4.5; AI corrupters apply directly].
    const bool mission = o->tactical && human(player);
    // the mission's record names the planet owner's faction (0x28bd70 refuses an empty defender name).
    std::string defender_faction;
    if (ps.owner >= 0 && static_cast<size_t>(ps.owner) < gs.players().size()) {
        const uint32_t f = gs.players()[static_cast<size_t>(ps.owner)].faction;
        if (f < gs.rules().factions.size()) defender_faction = gs.rules().factions[f].name;
    }
    if (mission && (record_ || defender_faction.empty() || o->tactical_map.empty())) return CorruptionStart::Refused;
    // --- P4 sim (owner: galactic agent): the executor's order (P4_SIM_SYSTEMS §5.2): credits, the charge, then the
    // planet type's Required_Unit check (no refund when it fails) and the consumed prerequisites.
    if (gs.corruption_charge(player, planet, type, cost) != galactic::CorruptionCharge::Charged) return CorruptionStart::Refused;
    // --- end P4 sim ---
    if (!mission) {
        // GRC 4.3: the direct path starts the timed gain (wrapper 0x3f6810, 5.0 s); completion runs in the planet service.
        gs.begin_corruption_gain(planet, type, player, 5.0f);
        gs.count_corruption(player, type);  // P4 sim: completed-corruption counter (0x2820a0)
        log_->push_back("corruption: type " + std::to_string(type) + " started (5 s)");
        speech_.push_back({CorruptionSpeechNote::Kind::Success, planet, player, type});  // #62 t05: 0x52bf50
        return CorruptionStart::Applied;
    }
    // story t08 (L1_S4_REMAINING §4.5 mission path): 0x28bd70 writes the record, 0x28f590 starts it at once (no normal
    // conflict, so no ground unit has to be in orbit). The other record fields keep the reset values of 0x28c640 [port: the
    // executor's arguments for them are not traced]: not sandbox, P9 1, P10 / P11 off, no resolution, banner on, flagship on.
    LinkedRecord rec;
    rec.kind = o->tactical_space ? galactic::ConflictKind::Space : galactic::ConflictKind::Land;
    rec.planet = planet;
    rec.attacker = player;
    rec.map = o->tactical_map;
    rec.defender = defender_faction;
    rec.plots = o->tactical_plots;
    rec.resolution = galactic::LinkedResolution::None;
    rec.corruption_type = type;
    if (!units.empty()) last_invade_ = std::move(units);  // [port] the caller's units stand in for the last-invade vector
    bool ok = queue_linked(std::move(rec));
    if (ok) {
        source_ = "corruption: mission";
        ok = start_linked_record() != LinkedStart::Refused;  // waiting (banner, another conflict) still counts as queued
    }
    log_->push_back("corruption: type " + std::to_string(type) + " mission on " + o->tactical_map + (ok ? " queued" : " refused"));
    if (!ok) {
        if (cost > 0.0f) gs.add_credits(player, cost, false);  // [port] refunded when the battle cannot be queued (the charge is notify off)
        return CorruptionStart::Refused;
    }
    return CorruptionStart::MissionQueued;
}

// ---- the linked-battle record (BT §2.7 / §2.9) ----

bool CampaignMissions::queue_linked(LinkedRecord r) {
    if (record_) return false;
    const bool kind_ok = r.kind == galactic::ConflictKind::Land || r.kind == galactic::ConflictKind::Space;
    if (!kind_ok || r.planet >= sim_->planets().size() || r.attacker < 0 || r.map.empty() || r.defender.empty()) return false;
    r.banner_shown = false;
    record_ = std::move(r);
    source_.clear();
    sim_->queue_linked_battle();             // 0x140b30545 (REMAINING_GAPS 6.4)
    presentation_.skip_battle_dialog = true;  // 0x140b305ed
    return true;
}

bool CampaignMissions::waits_banner(const LinkedRecord& r) const {
    // The one-button pending banner waits for the player's Begin only where a battle dialog answers (a decide callback that
    // returns Pending: the game host's ask_battle_choice); headless runs answer it at once [port].
    if (!cm_->decide) return false;
    galactic::ConflictInfo c;
    c.kind = r.kind;
    c.planet = r.planet;
    c.attacker = r.attacker;
    c.map = r.map;
    c.defender = sim_->player_of_faction(r.defender);
    return cm_->decide(c) == galactic::BattleChoice::Pending;
}

CampaignMissions::LinkedStart CampaignMissions::start_linked_record() {
    if (!record_) return LinkedStart::NoRecord;
    if (banner_up_) return LinkedStart::Banner;
    if (battle_busy_()) return LinkedStart::Waiting;
    galactic::GalacticSim& gs = *sim_;
    // Step 1: a normal conflict's pending vote is up (Strategic_Queue_Tactical_Battles, pause raised, state 0): wait.
    if (rules_->queue_tactical_battles && cm_->vote_open()) return LinkedStart::Waiting;
    // [port] another conflict is active: the record waits, except that under the story block that conflict gives way (a1j t05,
    // A1_READINGS §31.7: the 0x2be640 state-3 path, state -1 then 0x28f590). The original takes over in every case.
    if (cm_->state() != galactic::ConflictState::Idle && (!gs.story_block() || cm_->vote_open() || !cm_->yield_to_linked()))
        return LinkedStart::Waiting;
    const bool space = record_->kind == galactic::ConflictKind::Space;
    const std::string what = (source_.empty() ? std::string("linked battle") : source_) + (space ? " space" : " land") +
                             (record_->sandbox ? " sandbox" : "");
    // Step 2: the pending banner (P13), once per record.
    if (record_->banner && !record_->banner_shown) {
        record_->banner_shown = true;
        if (waits_banner(*record_)) {
            banner_up_ = true;
            pause_galaxy(true);  // 0x28bb80 inline: one galactic pause level while the banner is up
            log_->push_back(what + " banner");
            return LinkedStart::Banner;
        }
    }
    // Step 3: the record is copied and cleared (0x28c640), then checked.
    const LinkedRecord rec = std::move(*record_);
    record_.reset();
    const bool valid = (rec.kind == galactic::ConflictKind::Land || space) && rec.attacker >= 0 && rec.planet < gs.planets().size() &&
                       gs.planets()[rec.planet].is_planet && !rec.map.empty();
    if (!valid) {
        gs.clear_linked_battle();
        log_->push_back(what + " refused");
        return LinkedStart::Refused;
    }
    // Step 4: the defender (-1 when the faction is unknown: the queueing derives one), GOM+0x61c, P9-P11.
    resolution_ = rec.resolution;
    LinkedPresentation& pr = presentation_;
    pr.arrival = rec.arrival;
    pr.arrival_cinematic = rec.arrival != 0;  // 0x2cbb50: 0 -> both off, 2 -> both on, anything else -> +0x34e only
    pr.hyperspace_hold = rec.arrival == 2;
    pr.presentation_a = rec.presentation_a;
    pr.letterbox = rec.presentation_a && rec.arrival != 1;
    pr.presentation_b = rec.presentation_b;
    // Steps 5-7: queued at the front and started at once (ConflictManager::start_linked); land takes the last-invade vector.
    galactic::ConflictManager::LinkedBattle b;
    b.kind = rec.kind;
    b.planet = rec.planet;
    b.attacker = rec.attacker;
    b.defender = gs.player_of_faction(rec.defender);
    b.map = rec.map;
    b.sandbox = rec.sandbox;
    b.forced_type = rec.forced_type;
    b.flagship_split = rec.flagship_split;
    if (!space) {
        b.units = std::move(last_invade_);
        last_invade_.clear();
    }
    const bool ok = cm_->start_linked(std::move(b));
    log_->push_back(what + (ok ? " started" : " refused"));
    if (!ok) {  // §2.9.7 [port]: refused and logged (the original starts the battle anyway)
        resolution_ = galactic::LinkedResolution::None;
        gs.clear_linked_battle();
        return LinkedStart::Refused;
    }
    if (rec.corruption_type >= 0)  // §4.5: the pending corruption mission (0x28bbf0) of this battle
        queued_.push_back({rec.planet, rec.attacker, rec.corruption_type, rec.kind, rec.plots});
    // #999: 0x28f590 starts a land record through Land_Invade 0x2b0520, which announces the invasion; for the pending
    // corruption mission's attacker it plays the mission speech instead (the Commencing note at the push).
    else if (!space)
        gs.land_invade_presented(rec.attacker, rec.planet);
    return LinkedStart::Started;
}

bool CampaignMissions::linked_begin() {
    if (!banner_up_) return false;
    banner_up_ = false;
    pause_galaxy(false);
    return true;  // the record starts at the next service (start_linked_record: the banner was shown)
}

// ---- LINK_TACTICAL rewards ----

namespace {

std::string trimmed_text(std::string_view v) {
    while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.remove_prefix(1);
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.remove_suffix(1);
    return std::string(v);
}
// [port] a reward bool: an integer (atoi != 0) or TRUE / YES; empty = the default.
bool reward_bool(const std::string& v, bool def) {
    if (v.empty()) return def;
    if (ascii_iequals(v, "TRUE") || ascii_iequals(v, "YES")) return true;
    return std::atoi(v.c_str()) != 0;
}

// BT §2.9.1: P1 planet (map name or planet type name), P2 SPACE / GROUND (a word the keyword map lacks, as LAND, is land;
// EITHER is refused), P3 attacker faction, P4 map, P5 defender faction (P1-P5 non-empty, else silently nothing), P6 forced
// type, P7 plots, P8 sandbox, P9 arrival (default 1), P10 / P11 presentation, P12 resolution (RETREAT_PLAYER / RETREAT_AI /
// DESTROY_AI; empty or unknown = DESTROY_AI, unknown logged), P13 banner (default on), P14 flagship split (default on).
bool parse_link_tactical(const galactic::GalacticSim& gs, const std::vector<std::string>& params, CampaignMissions::LinkedRecord& out,
                         std::string& why, std::vector<std::string>& log) {
    why.clear();
    auto param = [&params](size_t i) { return i < params.size() ? trimmed_text(params[i]) : std::string(); };
    for (size_t i = 0; i < 5; ++i)
        if (param(i).empty()) return false;
    PlanetIndex planet = kInvalidPlanet;
    const auto& names = gs.map().planets.name;
    for (PlanetIndex i = 0; i < gs.planets().size() && planet == kInvalidPlanet; ++i) {
        const uint32_t ty = gs.planets()[i].type;
        if ((i < names.size() && ascii_iequals(names[i], params[0])) ||
            (ty < gs.rules().types.size() && ascii_iequals(gs.rules().types[ty].name, params[0])))
            planet = i;
    }
    const int32_t attacker = gs.player_of_faction(params[2]);
    const std::string mode = param(1);
    if (planet == kInvalidPlanet || attacker < 0 || ascii_iequals(mode, "EITHER")) {
        why = "planet / mode / attacker invalid";
        return false;
    }
    out = CampaignMissions::LinkedRecord{};
    out.kind = ascii_iequals(mode, "SPACE") ? galactic::ConflictKind::Space : galactic::ConflictKind::Land;
    out.planet = planet;
    out.attacker = attacker;
    out.map = param(3);
    out.defender = param(4);
    if (const std::string t = param(5); !t.empty())  // P6: unknown type = none
        for (uint32_t i = 0; i < gs.rules().types.size() && out.forced_type == galactic::kNoIndex; ++i)
            if (ascii_iequals(gs.rules().types[i].name, t)) out.forced_type = i;
    out.plots = param(6);
    out.sandbox = std::atoi(param(7).c_str()) != 0;
    if (const std::string v = param(8); !v.empty()) out.arrival = std::atoi(v.c_str());
    out.presentation_a = reward_bool(param(9), false);
    out.presentation_b = reward_bool(param(10), false);
    if (const std::string v = param(11); !v.empty()) {
        if (ascii_iequals(v, "RETREAT_PLAYER")) out.resolution = galactic::LinkedResolution::RetreatPlayer;
        else if (ascii_iequals(v, "RETREAT_AI")) out.resolution = galactic::LinkedResolution::RetreatAi;
        else if (ascii_iequals(v, "DESTROY_AI")) out.resolution = galactic::LinkedResolution::DestroyAi;
        else log.push_back("story: LINK_TACTICAL " + params[0] + ": Unknown resolution " + v);  // 0 -> 3
    }
    out.banner = reward_bool(param(12), true);
    out.flagship_split = reward_bool(param(13), true);
    return true;
}

}  // namespace

// Each new StorySession::linked_tactical() entry (a LINK_TACTICAL reward) is parsed (parse_link_tactical, BT §2.9.1),
// written as the linked-battle record (queue_linked, 0x28bd70: refused while a record waits) and started at once
// (start_linked_record, 0x28f590). Entries left after a start wait for a later service (the battle is pending).
void CampaignMissions::take_links(const std::vector<StoryLinkedTactical>& links) {
    for (; links_seen_ < links.size() && !battle_busy_(); ++links_seen_) {
        const StoryLinkedTactical& l = links[static_cast<size_t>(links_seen_)];
        LinkedRecord rec;
        std::string why;
        const std::string name = l.params.empty() ? std::string() : l.params[0];
        if (!parse_link_tactical(*sim_, l.params, rec, why, *log_)) {
            if (!why.empty()) log_->push_back("story: LINK_TACTICAL " + name + " not started (" + why + ")");
            continue;
        }
        if (!queue_linked(std::move(rec))) {
            log_->push_back("story: LINK_TACTICAL " + name + " not started (a linked battle record waits)");
            continue;
        }
        source_ = "story: LINK_TACTICAL " + name;
        start_linked_record();  // the reward handler's 0x28f590 (the galaxy is the current mode)
    }
}

// the last-invade vector from the landings the story routed (STORY_LAND_ON / DEPLOY sources): a human player's
// UnitsLanded = the last `value` surface units of that player at the planet [port: StorySession's own mapping].
void CampaignMissions::take_landings(const std::vector<StoryTrigger>& triggers) {
    const galactic::GalacticSim& gs = *sim_;
    if (triggers_seen_ > triggers.size()) triggers_seen_ = triggers.size();  // another session
    for (; triggers_seen_ < triggers.size(); ++triggers_seen_) {
        const galactic::GalacticEvent& e = triggers[static_cast<size_t>(triggers_seen_)].event;
        if (e.kind != galactic::GalacticEventKind::UnitsLanded || e.value <= 0 || e.planet >= gs.planets().size() || !human(e.player))
            continue;
        std::vector<objects::ObjectHandle> mine;
        for (const objects::ObjectHandle u : gs.planets()[e.planet].surface)
            if (gs.store().alive(u) && gs.store().owner(u) == e.player) mine.push_back(u);
        const size_t k = std::min(mine.size(), static_cast<size_t>(e.value));
        last_invade_.assign(mine.end() - static_cast<std::ptrdiff_t>(k), mine.end());
    }
}

// ---- the battles ----

void CampaignMissions::service(const std::optional<StoryFeed>& story) {
    if (story) {
        take_landings(story->triggers);  // the last-invade vector from this T9's human landings (before the rewards)
        take_links(story->links);        // L1/S4 wave 2b: story-forced battles (LINK_TACTICAL records)
    }
    start_linked_record();  // a waiting record (0x28f590 again)
    if (battle_busy_()) return;
    prune();
    // REMAINING_GAPS 6.4 [port]: a linked conflict that left the queues without a start (dropped by
    // the validation / auto-resolved) releases the flag, else the galaxy would stay blocked
    if (sim_->linked_battle_pending() && !record_ && cm_->land_queue().empty() && cm_->space_queue().empty() &&
        cm_->state() == galactic::ConflictState::Idle)
        sim_->clear_linked_battle();
}

// Missions whose conflict left the queues without a battle (dropped by the validation, auto-resolved) are forgotten.
void CampaignMissions::prune() {
    std::erase_if(queued_, [this](const CorruptionMission& m) {
        if (any_queued(*cm_, [&m](const galactic::ConflictInfo& c) { return fought_in(m, c); })) return false;
        log_->push_back("corruption: mission for type " + std::to_string(m.type) + " dropped (no battle)");
        return true;
    });
}

void CampaignMissions::battle_started(const galactic::ConflictInfo& conflict) {
    running_ = CorruptionMission{};
    const auto it = std::find_if(queued_.begin(), queued_.end(), [&](const CorruptionMission& m) { return fought_in(m, conflict); });
    if (it == queued_.end()) return;
    running_ = std::move(*it);
    queued_.erase(it);
    speech_.push_back({CorruptionSpeechNote::Kind::Commencing, running_.planet, running_.player, running_.type});  // #62 t05
    log_->push_back("corruption: mission battle for type " + std::to_string(running_.type));
}

CampaignMissions::BattleEnd CampaignMissions::battle_ended(int32_t winner, bool direct, bool story_applies) {
    BattleEnd end;
    end.resolution = std::exchange(resolution_, galactic::LinkedResolution::None);  // GOM+0x61c, cleared by every battle end
    if (!direct) presentation_.last_battle_skipped_dialog = std::exchange(presentation_.skip_battle_dialog, false);  // 0x87770
    if (running_.player < 0) return end;
    end.corruption = true;
    const CorruptionMission m = std::exchange(running_, {});
    const bool won = winner == m.player;
    log_->push_back(std::string("corruption: mission ") + (won ? "won" : "lost"));
    speech_.push_back({won ? CorruptionSpeechNote::Kind::Success : CorruptionSpeechNote::Kind::Failure, m.planet, m.player, m.type});
    if (won) sim_->count_corruption(m.player, m.type);  // P4 sim: a won mission counts as a completed corruption [M] (P4_SIM_SYSTEMS §5.2 / §8 item 8)
    // StorySession::end_battle applied it when a story runs (route_corruption_mission); GRC 4.3: timed gain over GMM +0x1FC (5 s)
    if (won && !story_applies && m.planet < sim_->planets().size()) sim_->begin_corruption_gain(m.planet, m.type, m.player, 5.0f);
    return end;
}

// ---- save and CRC ----

namespace {

template <class Ar, class Mission>
void mission_io(Ar& a, Mission& m) {
    a(m.planet, m.player, m.type, m.kind, m.plots);
}
template <class Ar, class Rec>
void linked_record_io(Ar& a, Rec& r) {
    a(r.kind, r.planet, r.attacker, r.map, r.defender, save_io::type(r.forced_type), r.plots, r.sandbox, r.arrival, r.presentation_a, r.presentation_b);
    a(r.resolution, r.banner, r.flagship_split, r.banner_shown, r.corruption_type);
}
template <class Ar, class Pr>
void linked_presentation_io(Ar& a, Pr& p) {
    a(p.arrival, p.arrival_cinematic, p.hyperspace_hold, p.presentation_a, p.letterbox, p.presentation_b, p.skip_battle_dialog,
      p.last_battle_skipped_dialog);
}

bool valid(galactic::ConflictKind k) { return k == galactic::ConflictKind::Land || k == galactic::ConflictKind::Space; }
bool valid(galactic::LinkedResolution v) { return v <= galactic::LinkedResolution::DestroyAi; }

}  // namespace

void CampaignMissions::write_last_corruption(ByteWriter& w) const { w.u8(static_cast<uint8_t>(last_corruption_)); }

void CampaignMissions::read_last_corruption(ByteReader& r) {
    last_corruption_ = static_cast<CorruptionStart>(r.u8());
    if (last_corruption_ > CorruptionStart::MissionQueued) r.fail();
}

void CampaignMissions::write_corruption(ByteWriter& w) const {
    save_io::Out o(w);
    o.seq(queued_, [](auto& a, auto& m) { mission_io(a, m); });
    mission_io(o, running_);
    o(true, links_seen_);  // the constant marks a story part, which every version-6 save has
}

void CampaignMissions::read_corruption(ByteReader& r) {
    save_io::In in(r);
    in.seq(queued_, [](auto& a, auto& m) { mission_io(a, m); });
    mission_io(in, running_);
    bool has_story = false;
    in(has_story, links_seen_);
    if (!has_story || !valid(running_.kind) || !std::all_of(queued_.begin(), queued_.end(), [](const auto& m) { return valid(m.kind); }))
        r.fail();
}

void CampaignMissions::write_linked(ByteWriter& w) const {
    save_io::Out o(w);
    o(record_.has_value(), banner_up_, source_, resolution_, last_invade_, triggers_seen_);
    LinkedRecord rec = record_.value_or(LinkedRecord{});
    linked_record_io(o, rec);
    linked_presentation_io(o, presentation_);
}

void CampaignMissions::read_linked(ByteReader& r) {
    save_io::In in(r);
    bool present = false;
    in(present, banner_up_, source_, resolution_, last_invade_, triggers_seen_);
    LinkedRecord rec;
    linked_record_io(in, rec);
    linked_presentation_io(in, presentation_);
    if (!valid(resolution_) || !valid(rec.resolution)) r.fail();
    record_.reset();
    if (present) record_ = std::move(rec);
}

void CampaignMissions::hash(StateHasher& h) const {
    const LinkedPresentation& p = presentation_;
    const bool presentation_default = p.arrival == 0 && !p.arrival_cinematic && !p.hyperspace_hold && !p.presentation_a && !p.letterbox &&
                                      !p.presentation_b;
    if (!record_ && !banner_up_ && resolution_ == galactic::LinkedResolution::None && presentation_default) return;
    h.u32(0x4C4B5444u);  // "LKTD"
    h.boolean(record_.has_value());
    h.boolean(banner_up_);
    h.u8(static_cast<uint8_t>(resolution_));
    h.i32(p.arrival);
    for (const bool f : {p.arrival_cinematic, p.hyperspace_hold, p.presentation_a, p.letterbox, p.presentation_b}) h.boolean(f);
    if (!record_) return;
    const LinkedRecord& r = *record_;
    h.u8(static_cast<uint8_t>(r.kind));
    h.u32(static_cast<uint32_t>(r.planet));
    h.i32(r.attacker);
    h.str(r.map);
    h.str(r.defender);
    h.u32(r.forced_type);
    h.str(r.plots);
    h.i32(r.arrival);
    h.u8(static_cast<uint8_t>(r.resolution));
    for (const bool f : {r.sandbox, r.presentation_a, r.presentation_b, r.banner, r.flagship_split, r.banner_shown}) h.boolean(f);
    h.i32(r.corruption_type);
}

}  // namespace alamo::sim
