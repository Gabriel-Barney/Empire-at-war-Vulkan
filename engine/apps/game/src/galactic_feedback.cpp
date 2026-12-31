#include "alamo/game/galactic_feedback.hpp"

#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/economy.hpp"
#include "alamo/game/game_audio_host.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/campaign_missions.hpp"

namespace alamo::game {

namespace {

GalacticPlanetLabel planet_label_of(const galactic::GalacticSim& g, PlanetIndex p) {
    GalacticPlanetLabel out;
    if (p >= g.planets().size()) return out;
    out.type = g.planets()[p].type;
    if (p < g.map().planets.name.size()) out.row = g.map().planets.name[p];
    return out;
}

template<class T>
void move_append(std::vector<T>& dst, std::vector<T>& src) {
    if (dst.empty()) {
        dst = std::move(src);
        return;
    }
    dst.reserve(dst.size() + src.size());
    for (T& v : src) dst.push_back(std::move(v));
}

}  // namespace

void GalacticFeedbackBatch::append(GalacticFeedbackBatch&& later) {
    move_append(special, later.special);
    move_append(activations, later.activations);
    move_append(announce, later.announce);
    move_append(corruption, later.corruption);
    move_append(presentation, later.presentation);
    ticks += later.ticks;
    reveal_sfx = reveal_sfx || later.reveal_sfx;
    if (later.has_galaxy) {
        has_galaxy = true;
        countdowns = std::move(later.countdowns);
        has_population = later.has_population;
        population_used = later.population_used;
        population_capacity = later.population_capacity;
        local_faction = std::move(later.local_faction);
    }
}

GalacticFeedbackBatch capture_galactic_feedback(GameSession& session, int32_t me, size_t& corruption_seen) {
    GalacticFeedbackBatch out;
    out.ticks = 1;
    out.reveal_sfx = session.take_reveal_sfx();  // GRC 1.3: a planet revealed by the galactic pre-step (frame > 0)
    if (!session.in_battle()) out.presentation = session.presentation_events();
    out.special = session.take_special_events();
    std::vector<galactic::GalacticEvent> announce = session.take_announce_events();
    const galactic::GalacticSim* g = session.galaxy();

    if (const sim::CampaignBattles* cb = session.battles()) {
        const auto notes = cb->missions().corruption_speech();
        if (corruption_seen > notes.size()) corruption_seen = 0;  // another battles host (a load)
        for (; corruption_seen < notes.size(); ++corruption_seen) {
            const sim::CampaignMissions::CorruptionSpeechNote& n = notes[corruption_seen];
            if (n.player != me || !g || n.planet >= g->planets().size()) continue;
            out.corruption.push_back({static_cast<uint8_t>(n.kind), g->planets()[n.planet].type, n.type});
        }
    }
    if (!g) return out;

    // #62 t06: the activations of this batch's successful applies.
    const auto class_of = [g](uint32_t ref) { return g->special_def(ref).cls; };
    for (const GameAudioHost::GalacticActivation& a : GameAudioHost::galactic_activations(out.special, class_of, me)) {
        if (a.planet >= g->planets().size()) continue;
        const galactic::PlanetState& p = g->planets()[a.planet];
        GalacticActivationFact f;
        f.type = a.type;
        f.hero = a.hero;
        f.ability = g->special_def(a.ability).name;
        f.planet_object = g->store().exists(p.object) ? static_cast<uint64_t>(g->store().id(p.object)) : 0u;
        f.planet_position = p.position;
        out.activations.push_back(std::move(f));
    }

    using K = galactic::GalacticEventKind;
    out.announce.reserve(announce.size());
    for (const galactic::GalacticEvent& e : announce) {
        GalacticAnnounceFact f;
        f.event = e;
        f.planet_valid = e.planet < g->planets().size();
        f.planet = planet_label_of(*g, e.planet);
        f.other_planet = planet_label_of(*g, e.other_planet);
        if (e.kind == K::PlanetOwnerChanged && f.planet_valid && me >= 0 && e.player == me && !g->planets()[e.planet].destroyed &&
            static_cast<size_t>(me) < g->players().size()) {
            const uint32_t fac = g->players()[static_cast<size_t>(me)].faction;
            const uint32_t ptype = g->planets()[e.planet].type;
            if (fac < g->rules().factions.size() && g->rules().factions[fac].is_playable && ptype < g->rules().types.size())
                f.capture_bonus = g->rules().types[ptype].capture_bonus;
        }
        f.announcement = galactic_announcement(*g, e, me);
        f.sees_fleet = e.kind == K::FleetDeparted && me >= 0 && e.player != me && g->fleet_visible_to_local(e.fleet);
        out.announce.push_back(std::move(f));
    }

    out.has_galaxy = true;
    for (uint32_t pi = 0; pi < g->planets().size(); ++pi)
        for (uint32_t qi = 0; qi < 2; ++qi) {
            const auto& q = g->planets()[pi].queue[qi];
            const galactic::TypeInfo* ti = !q.empty() && q.front().type < g->rules().types.size() ? &g->rules().types[q.front().type] : nullptr;
            if (!ti || !ti->build_countdown_timer || ti->build_speech_countdowns.empty()) continue;
            const galactic::BuildEntry& be = q.front();
            out.countdowns.push_back({pi, qi, be.start, galactic::econ::timer_remaining_seconds(be.start, be.duration, g->frame()),
                                      ti->build_speech_countdowns});
        }
    if (me >= 0 && static_cast<size_t>(me) < g->players().size()) {
        out.has_population = true;
        out.population_used = g->population_used(me);
        out.population_capacity = g->population_capacity(me);
        const uint32_t fac = g->players()[static_cast<size_t>(me)].faction;
        if (fac < g->rules().factions.size()) out.local_faction = g->rules().factions[fac].name;
    }
    return out;
}

}  // namespace alamo::game
