// Feedback after a galactic tick.
#include <algorithm>

#include "game_app.hpp"
#include "bench_threaded.hpp"
#include "alamo/data/values.hpp"
#include "alamo/galactic/economy.hpp"
#include "alamo/game/galactic_ability_fx.hpp"

namespace alamo_game_app {

// #62 t05: the local corrupter's corruption speech (CampaignBattles::corruption_speech -> GameAudioHost::corruption_speech),
// read from the battle planet's type.
void App::corruption_speech_feedback() {
    const sim::CampaignBattles* cb = session_ ? session_->battles() : nullptr;
    if (!cb) return;
    const std::span<const sim::CampaignBattles::CorruptionSpeechNote> notes = cb->corruption_speech();
    if (session_ui_.corruption_speech_seen > notes.size()) session_ui_.corruption_speech_seen = 0;  // another battles host (a load)
    const galactic::GalacticSim* g = session_->galaxy();
    for (; session_ui_.corruption_speech_seen < notes.size(); ++session_ui_.corruption_speech_seen) {
        const sim::CampaignBattles::CorruptionSpeechNote& n = notes[session_ui_.corruption_speech_seen];
        if (n.player != local_player() || !g || n.planet >= g->planets().size()) continue;
        const uint32_t t = g->planets()[n.planet].type;
        if (t >= data_.types.size()) continue;
        using K = sim::CampaignBattles::CorruptionSpeechNote::Kind;
        const GameAudioHost::CorruptionSpeech kind = n.kind == K::Commencing ? GameAudioHost::CorruptionSpeech::Commencing
                                                     : n.kind == K::Success  ? GameAudioHost::CorruptionSpeech::Success
                                                                             : GameAudioHost::CorruptionSpeech::Failure;
        const std::vector<GameAudioHost::CorruptionSlot> slots = GameAudioHost::corruption_slots(data_.types, static_cast<objects::TypeIndex>(t));
        if (kind == GameAudioHost::CorruptionSpeech::Commencing) {
            audio_.corruption_speech(kind, slots, n.type);
            continue;
        }
        // #331 (0x28bf10 / 0x52bf50 -> 0x362510 [H]): the success / failure line and its talking head go to the galactic
        // mode's External Hologram, when the planet's ENABLE_GALACTIC_CORRUPTION_HOLOGRAM flag is on; a pair already
        // pending or running refuses it.
        if (!session_ui_.presenter.corruption_hologram(data_.types.name(static_cast<objects::TypeIndex>(t)))) continue;
        (void)advisor_.hologram.offer(GameAudioHost::corruption_speech_event(slots, n.type, kind), GameAudioHost::corruption_bink(slots, n.type, kind));
    }
}

void App::hologram_reset() {
    if (!advisor_.hologram_movie.empty() && advisor_movie_.playing() && ascii_iequals(advisor_movie_.name(), advisor_.hologram_movie)) {
        advisor_movie_.stop(audio_);
        gpu_.hud.clear_image_page(kAdvisorPage);
    }
    advisor_.hologram.reset();
    advisor_.hologram_ticket = 0;
    advisor_.hologram_movie.clear();
}

// #331 the galactic mode's frame update 0x3639d0 (external_hologram.hpp): only on the galactic screen. Start queues the
// line and plays the Bink looping on the command bar's advisor slot (0x2fc7a0(name, 1), the slot the story's talking
// heads use; it replaces what the slot plays). [port] a story dialog's MOVIE on the slot keeps it (the line still
// plays), as for the tactical intro movie. Stop ends the Bink when its line is gone.
void App::hologram_step() {
    if ((!session_ && !game::live_session_host_ptr(session_ui_.live_sim)) || screen() != Screen::Galactic) return;
    using A = game::ExternalHologram::Action::Kind;
    const game::ExternalHologram::Action a = advisor_.hologram.update(audio_.current_speech(), audio_.speech_pending(advisor_.hologram_ticket),
                                                              ui_.gui.has_focus());
    if (a.kind == A::Start) {
        advisor_.hologram_ticket = audio_.hologram_speech(a.speech);
        std::string err;
        if (advisor_.story_playing()) {
            // the story's talking head stays
        } else if (open_advisor_movie(a.bink, true, &err)) {
            advisor_.light_loop = false;  // the hologram owns the advisor slot now
            advisor_.hologram_movie = a.bink;
        } else {
            std::fprintf(stderr, "corruption hologram %s: %s\n", a.bink.c_str(), err.c_str());
        }
    } else if (a.kind == A::Stop) {
        advisor_.hologram_ticket = 0;
        if (!advisor_.hologram_movie.empty() && advisor_movie_.playing() && ascii_iequals(advisor_movie_.name(), advisor_.hologram_movie)) {
            advisor_movie_.stop(audio_);  // 0x30ac40
            gpu_.hud.clear_image_page(kAdvisorPage);
        }
        advisor_.hologram_movie.clear();
    }
}

// SFX / messages of the special events (local player only, P4_SIM_SYSTEMS §1.4, §2.3, §2.4, §3.3, §6.2). The "local error
// SFX" (0x140b301c8) is not identified: [port] the GUI negative feedback.
void App::special_feedback() {
    if (!session_) return;
    using K = galactic::GalacticEventKind;
    auto type_name = [this](uint32_t t) { return t < data_.rules.types.size() ? data_.rules.types[t].name.c_str() : "?"; };
    bool unlock_sfx = false;
    const std::vector<galactic::GalacticEvent> batch = session_->take_special_events();
    // #62 t06: the activation presentation 0x48e4d0 of this batch's successful applies (GameAudioHost::galactic_activations).
    if (const galactic::GalacticSim* g = session_->galaxy()) {
        const auto class_of = [g](uint32_t ref) { return g->special_def(ref).cls; };
        for (const GameAudioHost::GalacticActivation& a : GameAudioHost::galactic_activations(batch, class_of, local_player())) {
            if (a.planet >= g->planets().size() || a.type >= data_.types.size()) continue;
            const galactic::PlanetState& p = g->planets()[a.planet];
            const uint64_t planet = g->store().exists(p.object) ? static_cast<uint64_t>(g->store().id(p.object)) : 0u;
            const objects::TypeIndex hero_type = static_cast<objects::TypeIndex>(a.type);
            const std::string& ability = g->special_def(a.ability).name;
            if (audio_.galactic_ability_effect(data_.types, hero_type, ability, static_cast<uint64_t>(a.hero), planet, p.position) != 0)
                ++totals_.galactic.special_sfx;
            // #331 its lights and particles (galactic_ability_fx.hpp). The user's light runs on the hero, which the
            // galactic map does not draw (an orbiting hero is a HUD button), so only the planet's shows. [port] tier 3:
            // the hero has no galactic model or position of its own in the port; its particle plays at the planet it
            // sits at (ROOT; Owner_Particle_Bone_Name names bones of the hero's model). No vanilla galactic ability sets
            // an owner particle.
            const game::GalacticAbilityFx fx = game::galactic_ability_fx(data_.types, hero_type, ability);
            if (fx.empty()) continue;
            const auto pulse = [](const tactical::abilities::LightEffectDesc& l) {
                render::LightPulse r;
                r.type = l.type;
                std::copy(l.color, l.color + 3, r.c1);
                std::copy(l.color2, l.color2 + 3, r.c2);
                r.duration = l.duration;
                r.pulses = l.pulses;
                return r;
            };
            if (a.hero != 0) gview_.start_light_pulse(static_cast<uint64_t>(a.hero), pulse(fx.owner_light), now_s_);
            if (planet != 0) {
                gview_.spawn_planet_particle(fx.owner_particle.type, static_cast<uint32_t>(planet), {}, fx.owner_particle.lifetime_frames, now_s_);
                gview_.start_light_pulse(planet, pulse(fx.target_light), now_s_);
                gview_.spawn_planet_particle(fx.target_particle.type, static_cast<uint32_t>(planet), fx.target_particle.bones,
                                             fx.target_particle.lifetime_frames, now_s_);
            }
        }
    }
    for (const galactic::GalacticEvent& e : batch) {
        const bool local = e.player == local_player();
        switch (e.kind) {
            case K::SpecialError:
                if (local) audio_.negative_feedback();
                break;
            case K::BlackMarketPurchase:
                if (local && e.other_player == 1) {
                    audio_.faction_sfx("SFXEvent_New_Construction_Options_Available");
                    audio_.faction_sfx("SFXEvent_Slice_Success");
                    ++totals_.galactic.special_sfx;
                }
                break;
            case K::GalacticSabotage:
                if (local) {
                    audio_.faction_sfx("SFXEvent_Sabotage_Success");
                    ++totals_.galactic.special_sfx;
                }
                break;
            case K::SuperWeaponHacked:
                if (local) {
                    audio_.faction_sfx("SFXEvent_Hack_Success");
                    ++totals_.galactic.special_sfx;
                }
                break;
            case K::HeroRespawned:
                if (local && e.type < data_.types.size()) {
                    audio_.ui(data_.types.get_string(static_cast<objects::TypeIndex>(e.type), "SFXEvent_Hero_Respawned"));
                    ++totals_.galactic.special_sfx;
                }
                break;
            case K::SabotageVigilance:  // TEXT_SABOTAGE_FAILURE_VIGILANCE to the saboteur's owner, _PREVENTED_ to the planet's
                if (local || e.other_player == local_player()) {
                    // the message callback (P4 §2.7.1) as an urgent advisor line.
                    galactic_message(local ? "TEXT_SABOTAGE_FAILURE_VIGILANCE" : "TEXT_SABOTAGE_PREVENTED_VIGILANCE");
                    ++totals_.galactic.special_msgs;
                }
                break;
            case K::TypeUnlocked:  // REMAINING_GAPS 1.4 / 1.5: the local player's new construction options (one SFX per batch)
                if (local) {
                    std::printf("unlocked: %s (%s)\n", type_name(e.type),
                                e.value == 1 ? "tech sweep" : e.value == 2 ? "slice" : e.value == 4 ? "corruption" : "story / Lua");
                    if (!unlock_sfx) {
                        audio_.faction_sfx("SFXEvent_New_Construction_Options_Available");
                        ++totals_.galactic.special_sfx;
                        unlock_sfx = true;
                    }
                }
                break;
            case K::Slice:  // REMAINING_GAPS 1.3 step 7: outcome messages (slicer owner; vigilance also to the planet owner)
                if (local || (e.value == 4 && e.other_player == local_player())) {
                    const char* id = e.value == 0   ? "TEXT_SLICE_SUCCESS"
                                     : e.value == 1 ? "TEXT_SLICE_FAILURE_CAPTURED"
                                     : e.value == 3 ? "TEXT_SLICE_FAILURE_CHEATED"
                                     : e.value == 4 ? (local ? "TEXT_SLICE_FAILURE_VIGILANCE" : "TEXT_SLICE_PREVENTED_VIGILANCE")
                                                    : nullptr;  // 2 lost effort: no message [port: none identified]
                    std::printf("slice: %s %s%s%s\n", type_name(e.type), e.value == 0 ? "unlocked" : e.value == 2 ? "lost effort" : "failed",
                                id ? ", message " : "", id ? id : "");
                    if (id) {
                        galactic_message(id);  // an urgent advisor line
                        ++totals_.galactic.special_msgs;
                    }
                    if (local && e.value == 0) {
                        audio_.faction_sfx("SFXEvent_Slice_Success");
                        ++totals_.galactic.special_sfx;
                    } else if (local) {  // ui4 t05 [port]: every failed outcome (captured, lost effort, cheated, vigilance)
                        audio_.faction_sfx("SFXEvent_Slice_Failure");
                        ++totals_.galactic.special_sfx;
                    }
                }
                break;
            default: break;
        }
    }
}
// Factions.xml announcer events of the local player - the galactic event ones (game::galactic_announcement) and
// [port] SFXEvent_Max_Credits_Limit_Reached when the credits reach the account cap (rising edge).
void App::announcer_feedback() {
    const galactic::GalacticSim* g = galaxy();
    if (!session_ || !g) return;
    const int32_t me = local_player();
    using K = galactic::GalacticEventKind;
    constexpr uint32_t kNoPassThrough = 0xFFFFFFFFu;
    uint32_t pass_through_fleet = kNoPassThrough;  // the fleet of the event before, when a pass-through arrival
    for (const galactic::GalacticEvent& e : session_->take_announce_events()) {
        // q6 t36 (owner setter 0x3fb040 tail, Q6_T27 §1 [H]): every owner change queues "<planet>: Control changed from
        // <old> to <new>" at the back of the advisor hint queue in red, whoever the owners are; the _BONUS text with the
        // planet's Planet_Capture_Bonus_Reward when the new owner is the local player and the bonus was paid (planet not
        // destroyed, new owner's faction playable).
        // [port] retail queues it when the HUD text method (0x140b31410) exists, i.e. whenever the HUD is up; the port's
        // queue is drained only while a story presenter runs (story_present_frame), so it queues only then (no growth).
        auto changed_hands = [&](std::optional<int32_t> bonus) {
            const char* id = bonus ? "TEXT_PLANET_CHANGED_HANDS_BONUS" : "TEXT_PLANET_CHANGED_HANDS";
            const std::u16string* fmt = ui_.text.find(id);
            const std::u32string format = fmt ? ui::utf16_to_utf32(*fmt) : ui::utf8_to_utf32(id);  // [port] a missing id shows the id
            return changed_hands_text(format, planet_label(data_, ui_.text, *g, e.planet), owner_label(e.other_player), owner_label(e.player), bonus);
        };
        if (e.kind == K::PlanetOwnerChanged && e.planet < g->planets().size() && session_ui_.story_present_story) {
            std::optional<int32_t> bonus;
            if (me >= 0 && e.player == me && !g->planets()[e.planet].destroyed && static_cast<size_t>(me) < g->players().size()) {
                const uint32_t fac = g->players()[static_cast<size_t>(me)].faction;
                const uint32_t ptype = g->planets()[e.planet].type;
                if (fac < g->rules().factions.size() && g->rules().factions[fac].is_playable && ptype < g->rules().types.size())
                    bonus = g->rules().types[ptype].capture_bonus;
            }
            session_ui_.presenter.queue_message(changed_hands(bonus), kChangedHandsColor);
        }
        // ui4 t11 (P4_SIM_SYSTEMS §2.7.3): an enemy approach at most every 5 s of wall-clock time (all planets together),
        // with the urgent line TEXT_ENEMY_FLEET_APPROACHING_LOCATION ("##0" = the planet) in (0, 193, 91).
        const bool approach = e.kind == K::FleetDeparted;
        if (const char* tag = galactic_announcement(*g, e, me); tag && !(approach && now_s_ - session_ui_.last_approach_s < 5.0)) {
            audio_.faction_sfx(tag);
            ++totals_.galactic.announcements;
            if (approach) {
                session_ui_.last_approach_s = now_s_;
                const std::u16string* t = ui_.text.find("TEXT_ENEMY_FLEET_APPROACHING_LOCATION");
                std::u32string line = t ? ui::utf16_to_utf32(*t) : std::u32string(U"##0");
                if (const size_t at = line.find(U"##0"); at != std::u32string::npos) line.replace(at, 3, planet_label(data_, ui_.text, *g, e.other_planet));
                session_ui_.presenter.urgent_message(std::move(line), StoryColor{0, 193, 91, 255});
            }
        }
        // the local player's production begin / cancel / complete -> the built type's SFXEvent_Build_* (and
        // Build_Music_Completed). Galactic production types index the object type table (as HeroRespawned).
        // #67 t04: a cancel only when a queue cancel removed it (galactic::cancel_voiced), not a queue wipe; so every
        // ProductionCanceled reaching the kind mapping below is a voiced one.
        if (me >= 0 && e.player == me && e.type < data_.types.size() &&
            (e.kind == K::ProductionBegin || galactic::cancel_voiced(e) || e.kind == K::ProductionCompleted)) {
            const GameAudioHost::Production kind = e.kind == K::ProductionBegin      ? GameAudioHost::Production::Begin
                                                   : e.kind == K::ProductionCanceled ? GameAudioHost::Production::Cancel
                                                                                     : GameAudioHost::Production::Complete;
            audio_.production(data_.types, static_cast<objects::TypeIndex>(e.type), kind);
        }
        // aud2 t07 (BATTLE_TRANSITIONS, departure 0x431c80): Galactic_Fleet_Hyperspace when the local player owns or sees
        // the departing fleet. mcx4 t14 (MCX4_GAL2_RE_ANSWERS Q3): "sees" is the fleet visibility vote 0x433090
        // (GalacticSim::fleet_visible_to_local). Only the
        // move order's departure plays it: a pass-through hop re-departs without 0x431c80, and GalacticSim emits that
        // departure right after the fleet's FleetArrived(kArrivePassThrough), so the stream order tells them apart.
        const bool pass_through_departure = e.kind == K::FleetDeparted && e.fleet == pass_through_fleet;
        pass_through_fleet = e.kind == K::FleetArrived && e.value == galactic::kArrivePassThrough ? e.fleet : kNoPassThrough;
        if (e.kind == K::FleetDeparted && me >= 0 && !pass_through_departure) {
            const bool sees = e.player != me && g->fleet_visible_to_local(e.fleet);
            audio_.fleet_departure(e.player == me, sees);
        }
    }
    // mcx4 t13 (MCX4_T09_RE_ANSWERS Q7, production speech 0x401e50): a queue head whose type has Build_Countdown_Timer and
    // a Build_Speech_Countdowns prefix speaks the countdown (econ::build_countdown_speech) as its remaining time crosses
    // the minute / ten-second / second steps; every player hears it (no owner test). [port] the subtitle line retail
    // shows with subtitles on is not drawn; a newly seen head speaks from its next change on.
    for (uint32_t pi = 0; pi < g->planets().size(); ++pi)
        for (uint32_t qi = 0; qi < 2; ++qi) {
            const auto key = std::make_pair(pi, qi);
            const auto& q = g->planets()[pi].queue[qi];
            const galactic::TypeInfo* ti = !q.empty() && q.front().type < g->rules().types.size() ? &g->rules().types[q.front().type] : nullptr;
            if (!ti || !ti->build_countdown_timer || ti->build_speech_countdowns.empty()) {
                session_ui_.countdown_speech_seen.erase(key);
                continue;
            }
            const galactic::BuildEntry& e = q.front();
            const float rem = galactic::econ::timer_remaining_seconds(e.start, e.duration, g->frame());
            const auto [it, fresh] = session_ui_.countdown_speech_seen.try_emplace(key, e.start, rem);
            if (!fresh && it->second.first == e.start) {
                const std::string ev = galactic::econ::build_countdown_speech(ti->build_speech_countdowns, it->second.second, rem);
                if (!ev.empty()) audio_.speech(ev);
            }
            it->second = {e.start, rem};
        }
    // ui4 t11 (§2.7.3, player tick 0x287e70): SFXEvent_Strategic_Pop_Cap_Reached when the population used rises above a
    // previous value > 0 and reaches the capacity. Retail never plays SFXEvent_Max_Credits_Limit_Reached or
    // _Build_Impossible_Location_Blockaded (no reader of either field).
    if (me >= 0 && static_cast<size_t>(me) < g->players().size()) {
        const int32_t used = g->population_used(me);
        if (session_ui_.prev_pop_used > 0 && used > session_ui_.prev_pop_used && g->population_capacity(me) <= used) {
            audio_.faction_sfx("SFXEvent_Strategic_Pop_Cap_Reached");
            ++totals_.galactic.announcements;
        }
        session_ui_.prev_pop_used = used;
    }
}

// a galactic message (the original's message callback 0x140b313c0, P4_SIM_SYSTEMS §2.7.1): text from the
// MasterTextFile (the id when missing) as an urgent advisor line.
void App::galactic_message(std::string_view id) {
    const std::u16string* t = ui_.text.find(id);
    // ui4 t11 (P4_SIM_SYSTEMS §2.7.1): an urgent advisor line in the local player's faction <Color>.
    ui::Rgba8 c{255, 255, 255, 255};
    if (const galactic::GalacticSim* g = galaxy()) c = faction_rgba(*g, local_player(), false, c);
    session_ui_.presenter.urgent_message(t ? ui::utf16_to_utf32(*t) : ui::utf8_to_utf32(id), StoryColor{c.r, c.g, c.b, 255});
}
// --- end P4 host ---


void App::pump_battle_post_tick(const sim::TacticalBattle& battle_ref, const objects::ObjectStore& st) {
    const sim::TacticalBattle* b = &battle_ref;
            const game::GameSession* gs = session_.get();
            const bool corrupt = session_->battles() && session_->battles()->active_corruption_player() >= 0;  // mcx4 t13
            auto& observers = session_ui_.battle.observers;
            const sim::LiveBattleReadView overlay_view(*b);
            if (bench_live_battle()) {
                BattleStreamsCaptureResult cap = capture_battle_streams_for_session(
                    *session_, data_.types, local_player(), observers,
                    [this](objects::TypeIndex type) { return shot_z_adjust(type); });
                uint64_t acur = 0;
                uint64_t ncur = 0;
                if (session_ui_.battle.audio_stream) acur = session_ui_.battle.audio_stream->publish(std::move(cap.audio));
                battle_overlays_.effects(overlay_view, now_s_);
                if (!bview_.space()) battle_overlays_.ground_tints(overlay_view, bview_.frame().objects, hud_consts_, now_s_);
                if (session_ui_.battle.notice_stream) (void)session_ui_.battle.notice_stream->publish(std::move(cap.notices), &ncur);
                if (!ui_.bench_rt.pending_ticks.empty()) {
                    ui_.bench_rt.pending_ticks.back().audio_cursor = acur;
                    ui_.bench_rt.pending_ticks.back().notice_cursor = ncur;
                }
                return;
            }
#ifdef ALAMO_SIM_HAVE_ANIM
            // #1912 (05a): capture AnimationSFXMaps SOUND rows and spin-away deaths into OrderedBattleAudioStream
            // at the tick (with positions and visibility evaluated at capture) and consume through BattleAudioCursor.
            if (const sim::SimAnimation* an = session_->animation())
                if (const sim::GameMode* top = session_->host().modes().top()) {
                    game::BattleAudioTickBatch abatch;
                    abatch.tick = overlay_view.frame();
                    abatch.local_player = local_player();
                    abatch.corruption_mission = corrupt;
                    abatch.advance_sim_tick = false;
                    for (const sim::SimAnimation::FrameEvent& e : an->events(*top)) {
                        if (!e.def || e.def->kind != anim::AnimEventDef::Kind::Sound) continue;
                        const auto oid = static_cast<objects::ObjectId>(e.id);
                        const GameAudioHost::ObjectMute m = GameAudioHost::object_mute(
                            overlay_view.is_stealthed(oid, overlay_view.frame()),
                            gs->script_hidden(oid),
                            overlay_view.fog_object_hidden(local_player(), oid, false));
                        abatch.anim_sounds.push_back({static_cast<uint64_t>(e.id), e.def->name, e.position, !m.hidden, m.inaudible});
                    }
                    for (const anim::Corpse& c : an->corpses(*top)) {
                        if (c.spin_away) {
                            abatch.spin_deaths.push_back(
                                {static_cast<uint64_t>(c.id), static_cast<objects::TypeIndex>(c.info.object_type),
                                 {c.info.position[0], c.info.position[1], c.info.position[2]}});
                        }
                    }
                    if (session_ui_.battle.audio_stream && (!abatch.anim_sounds.empty() || !abatch.spin_deaths.empty())) {
                        const uint64_t cur = session_ui_.battle.audio_stream->publish(std::move(abatch));
                        session_ui_.battle.audio_cursor.play_up_to(*session_ui_.battle.audio_stream, cur, audio_, data_.types);
                    }
                }
#endif
            audio_.set_corruption_mission(corrupt);
            battle_overlays_.effects(overlay_view, now_s_);
            if (!bview_.space()) battle_overlays_.ground_tints(overlay_view, bview_.frame().objects, hud_consts_, now_s_);
            audio_.battle_tick(*b, st, data_.types, local_player(),
                               [gs](objects::ObjectId id) { return gs->script_hidden(id); });  // q6 t19 §10.3

            // #1913 (05b): capture bombardment, reserve, victory, radar, superweapon camera, and tactical intro cues
            // into OrderedBattleNoticeStream at the tick and deliver banners, flashes, movies, and camera cues on main.
            const std::vector<Vec3> base_pings = audio_.take_base_attack_pings();
            std::string intro_speech;
            std::string intro_movie;
            {  // aud1 t07 (legacy docs/re/AUDIO.md §9.7): tactical intro speech & advisor movie lookup.
                const bool campaign = session_->spec().kind == game::SessionKind::Campaign && !demo_session() && !bench_active();
                intro_speech = observers.intro(overlay_view, audio_, galaxy(), data_.types, local_player(), campaign,
                                               presentation_cinematic() || cine().shot.active());
                if (!intro_speech.empty()) {
                    for (const data::GameObjectRecord* rec : data_.db.find_game_objects(local_faction())) {
                        if (rec->type == "Faction") {
                            intro_movie = std::string(data::trim(rec->element.child_text("Tactical_Intro_Command_Bar_Movie_Name")));
                            break;
                        }
                    }
                }
            }
            game::BattleNoticeCaptureInput nin;
            nin.tick = overlay_view.frame();
            nin.local_player = local_player();
            nin.corruption_mission = corrupt;
            nin.shot_z_adjust = [this](objects::TypeIndex type) { return shot_z_adjust(type); };
            nin.base_attack_pings = base_pings;
            nin.intro_speech = std::move(intro_speech);
            nin.intro_advisor_movie = std::move(intro_movie);
            game::BattleNoticeTickBatch nbatch = game::capture_battle_notices_tick(overlay_view, st, observers, nin);
            std::vector<sim::BattleRecords::BombardFlashEvent> bombard_flashes;
            if (session_ui_.battle.notice_stream) {
                uint64_t ncur = 0;
                (void)session_ui_.battle.notice_stream->publish(std::move(nbatch), &ncur);
                session_ui_.battle.notice_cursor.consume(*session_ui_.battle.notice_stream, ncur,
                                                         [&](const game::BattleNotice& n) {
                    switch (n.kind) {
                        case game::BattleNoticeKind::ReserveGrew:
                            // ledger: consumes GameConstants.CB_Flash_Count
                            session_ui_.presenter.flash_component("b_reinforcement", hud_consts_.cb_flash_count, now_s_);
                            break;
                        case game::BattleNoticeKind::Victory:
                            session_ui_.battle.win_banner = txt(game::win_lose_banner_text(n.won, n.corruption_mission), U"");
                            // ledger: consumes GameConstants.Win_Message_Color
                            // ledger: consumes GameConstants.Lose_Message_Color
                            session_ui_.battle.win_banner_color = n.won ? hud_consts_.win_message_color : hud_consts_.lose_message_color;
                            break;
                        case game::BattleNoticeKind::BombardFlash:
                            bombard_flashes.push_back({n.position, n.color, n.intensity, n.seconds});
                            break;
                        case game::BattleNoticeKind::RadarPing:
                            // #479 (docs/re/RADAR_BLIPS_AND_BOX.md §3 [H]): 4 s pulsing radar_blip where base attacked.
                            observers.radar_events.ping(n.position.x, n.position.y, n.seconds);
                            break;
                        case game::BattleNoticeKind::IntroCue:
                            // mcx4 t14 (legacy docs/re/AUDIO.md §9.7 step 5, 0x2fc7a0): advisor movie slot.
                            if (!n.advisor_movie.empty() && !advisor_.story_playing()) {
                                std::string err;
                                if (open_advisor_movie(n.advisor_movie, true, &err)) {
                                    advisor_.light_loop = false;
                                    session_ui_.battle.intro_movie_line = n.speech_event;
                                } else {
                                    std::fprintf(stderr, "intro movie %s: %s\n", n.advisor_movie.c_str(), err.c_str());
                                }
                            }
                            break;
                        case game::BattleNoticeKind::SuperweaponCamera:
                            if (n.tsw_cue.kind == TswCue::Kind::Firing) tsw_shot_begin(n.tsw_cue, overlay_view, st);
                            else if (n.tsw_cue.kind == TswCue::Kind::PlanetDestroyed) tsw_shake(n.tsw_cue, overlay_view);
                            break;
                    }
                });
            }
            bview_.bombard_tick(bombard_flashes);  // #314 the bombardment lights, once per tick
}


void App::consume_published_battle_streams() {
    auto& observers = session_ui_.battle.observers;
    const auto* tb = threaded_bench_ptr(driver_.bench.threaded_replay);
    const bool log_events = !opt_.bench_ctrl.event_log.empty();
    std::map<uint64_t, std::pair<uint32_t, uint64_t>> audio_by_seq;
    std::map<uint64_t, std::pair<uint32_t, uint64_t>> notice_by_seq;
    if (session_ui_.battle.audio_stream) {
        uint64_t acur = session_ui_.battle.audio_stream->committed_cursor();
        if (tb) acur = std::min(acur, tb->drained_audio_cursor());
        if (acur > session_ui_.battle.audio_cursor.consumed_cursor()) {
            if (log_events) {
                std::vector<std::shared_ptr<const game::BattleAudioTickBatch>> pending;
                session_ui_.battle.audio_stream->peek(acur, pending);
                for (const auto& b : pending) {
                    if (!b || b->sequence <= session_ui_.battle.audio_cursor.consumed_cursor()) continue;
                    audio_by_seq.emplace(b->sequence, std::make_pair(b->cue_count(), b->deterministic_digest()));
                }
            }
            if (!opt_.bench_reduced) {
                session_ui_.battle.audio_cursor.play_up_to(*session_ui_.battle.audio_stream, acur, audio_, data_.types);
            } else {
                session_ui_.battle.audio_cursor.drain_without_draw(*session_ui_.battle.audio_stream, audio_, data_.types);
            }
        }
    }
    std::vector<sim::BattleRecords::BombardFlashEvent> bombard_flashes;
    if (session_ui_.battle.notice_stream) {
        uint64_t ncur = session_ui_.battle.notice_stream->committed_cursor();
        if (tb) ncur = std::min(ncur, tb->drained_notice_cursor());
        if (ncur > session_ui_.battle.notice_cursor.consumed_cursor()) {
            if (log_events) {
                std::vector<std::shared_ptr<const game::BattleNoticeTickBatch>> pending;
                session_ui_.battle.notice_stream->peek(ncur, pending);
                for (const auto& b : pending) {
                    if (!b || b->sequence <= session_ui_.battle.notice_cursor.consumed_cursor()) continue;
                    notice_by_seq.emplace(b->sequence, std::make_pair(b->cue_count(), b->deterministic_digest()));
                }
            }
            session_ui_.battle.notice_cursor.consume(*session_ui_.battle.notice_stream, ncur,
                                                     [&](const game::BattleNotice& n) {
                if (opt_.bench_reduced) return;
                switch (n.kind) {
                    case game::BattleNoticeKind::ReserveGrew:
                        session_ui_.presenter.flash_component("b_reinforcement", hud_consts_.cb_flash_count, now_s_);
                        break;
                    case game::BattleNoticeKind::Victory:
                        session_ui_.battle.win_banner = txt(game::win_lose_banner_text(n.won, n.corruption_mission), U"");
                        session_ui_.battle.win_banner_color = n.won ? hud_consts_.win_message_color : hud_consts_.lose_message_color;
                        break;
                    case game::BattleNoticeKind::BombardFlash:
                        bombard_flashes.push_back({n.position, n.color, n.intensity, n.seconds});
                        break;
                    case game::BattleNoticeKind::RadarPing:
                        observers.radar_events.ping(n.position.x, n.position.y, n.seconds);
                        break;
                    case game::BattleNoticeKind::IntroCue:
                        if (!n.advisor_movie.empty() && !advisor_.story_playing()) {
                            std::string err;
                            if (open_advisor_movie(n.advisor_movie, true, &err)) {
                                advisor_.light_loop = false;
                                session_ui_.battle.intro_movie_line = n.speech_event;
                            }
                        }
                        break;
                    case game::BattleNoticeKind::SuperweaponCamera:
                        break;
                }
            });
        }
    }
    if (!bombard_flashes.empty()) bview_.bombard_tick(bombard_flashes);
    if (!session_ && bview_.active()) {
        if (const auto pub = bview_.latest_publication()) {
            if (pub->timing.tick != session_ui_.battle.overlay_radar_tick) {
                session_ui_.battle.overlay_radar_tick = pub->timing.tick;
                if (const auto orb = published_overlay_radar(*pub)) {
                    battle_overlays_.effects(orb->ability_lights, orb->shield_flash_victims, now_s_);
                    if (!bview_.space() && !orb->ground_tints.empty())
                        battle_overlays_.ground_tints(orb->ground_tints, hud_consts_, now_s_);
#ifdef ALAMO_GAME_HAVE_CONTROLS
                    session_ui_.battle.radar.feed.battle_tick(orb->radar, radar_.settings, observers.radar_events);
                    const auto pv = published_pick_view(*pub);
                    observers.capture_changes(
                        orb->radar,
                        [pv](int32_t owner) { return pv && pv->is_enemy(owner); },
                        local_player(), radar_.settings);
#endif
                }
            }
        }
    }
    if (!ui_.bench_rt.pending_ticks.empty()) {
        if (log_events) {
            for (const auto& pt : ui_.bench_rt.pending_ticks) {
                game::BenchTickEventRow row;
                row.tick = pt.tick;
                row.sim_frame = pt.sim_frame;
                row.snapshot_digest = pt.snapshot_digest;
                row.hud_digest = pt.hud_digest;
                row.transient_events = pt.transient_events;
                uint64_t adig = 14695981039346656037ull;
                uint64_t ndig = 14695981039346656037ull;
                if (const auto it = audio_by_seq.find(pt.audio_cursor); it != audio_by_seq.end()) {
                    row.audio_cues = it->second.first;
                    adig = it->second.second;
                }
                if (const auto it = notice_by_seq.find(pt.notice_cursor); it != notice_by_seq.end()) {
                    row.notice_cues = it->second.first;
                    ndig = it->second.second;
                }
                row.event_digest = game::combine_tick_event_digest(pt.sim_frame, pt.transient_digest, adig, ndig);
                ui_.bench_rt.event_log.push_back(row);
            }
        }
        ui_.bench_rt.pending_ticks.clear();
    }
}

}  // namespace alamo_game_app
