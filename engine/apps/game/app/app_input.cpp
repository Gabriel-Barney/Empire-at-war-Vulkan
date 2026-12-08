// alamo_game App: special systems, sim stepping, command routing, HUD / galactic / battle / menu input (split from game_main.cpp).
#include "game_app.hpp"
#include "options_pages.hpp"  // the game setup pages
#include "alamo/data/values.hpp"  // data::trim
#include "alamo/galactic/economy.hpp"  // build countdown speech
#include "alamo/galactic/leader_planet.hpp"
#include "alamo/game/galactic_ability_fx.hpp"  // #331
#include "alamo/game/galactic_pick.hpp"  // #926
#ifdef ALAMO_SIM_HAVE_ANIM
#include "alamo/sim/sim_anim.hpp"  // aud1 t03
#endif
#include "alamo/ui/ground_tint.hpp"  // #731

namespace alamo_game_app {

uint32_t App::panel_kind() const {
    if (screen() != Screen::Galactic || !session_) return 0;
    if (const SpecialDialog* d = session_->special_dialog()) return d->kind;
    return panel_preview_;
}

// #455: SpecialAbility kind 1 (activate) by the fleet dropped on a g_special_ability row at its own planet. The fleet's own
// id takes the sim's fleet path: the fleet must be at the planet and not moving, and the first member with an accepting
// Ground_Activated ability uses it (0x398670 [M]). False when refused.
bool App::activate_special_fleet(uint32_t fleet_id, uint32_t planet_id) {
    if (!session_ || !session_->activate_special(fleet_id, planet_id)) return false;
    ++activations_;
    return true;
}

// #62 t05: the local corrupter's corruption speech (CampaignBattles::corruption_speech -> GameAudioHost::corruption_speech),
// read from the battle planet's type.
void App::corruption_speech_feedback() {
    const sim::CampaignBattles* cb = session_ ? session_->battles() : nullptr;
    if (!cb) return;
    const std::span<const sim::CampaignBattles::CorruptionSpeechNote> notes = cb->corruption_speech();
    if (corruption_speech_seen_ > notes.size()) corruption_speech_seen_ = 0;  // another battles host (a load)
    const galactic::GalacticSim* g = session_->galaxy();
    for (; corruption_speech_seen_ < notes.size(); ++corruption_speech_seen_) {
        const sim::CampaignBattles::CorruptionSpeechNote& n = notes[corruption_speech_seen_];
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
        if (!story_present_.corruption_hologram(data_.types.name(static_cast<objects::TypeIndex>(t)))) continue;
        (void)hologram_.offer(GameAudioHost::corruption_speech_event(slots, n.type, kind), GameAudioHost::corruption_bink(slots, n.type, kind));
    }
}

void App::hologram_reset() {
    if (!hologram_movie_.empty() && advisor_movie_.playing() && ascii_iequals(advisor_movie_.name(), hologram_movie_)) {
        advisor_movie_.stop(audio_);
        gpu_.hud.clear_image_page(kAdvisorPage);
    }
    hologram_.reset();
    hologram_ticket_ = 0;
    hologram_movie_.clear();
}

// #331 the galactic mode's frame update 0x3639d0 (external_hologram.hpp): only on the galactic screen. Start queues the
// line and plays the Bink looping on the command bar's advisor slot (0x2fc7a0(name, 1), the slot the story's talking
// heads use; it replaces what the slot plays). [port] a story dialog's MOVIE on the slot keeps it (the line still
// plays), as for the tactical intro movie. Stop ends the Bink when its line is gone.
void App::hologram_step() {
    if (!session_ || screen() != Screen::Galactic) return;
    using A = game::ExternalHologram::Action::Kind;
    const game::ExternalHologram::Action a = hologram_.update(audio_.current_speech(), audio_.speech_pending(hologram_ticket_),
                                                              ui_.gui.has_focus());
    if (a.kind == A::Start) {
        hologram_ticket_ = audio_.hologram_speech(a.speech);
        std::string err;
        if (story_movie_) {
            // the story's talking head stays
        } else if (advisor_movie_.open(data_, audio_, a.bink, true, &err)) {
            light_loop_ = false;  // the hologram owns the advisor slot now
            intro_movie_line_.clear();
            hologram_movie_ = a.bink;
        } else {
            std::fprintf(stderr, "corruption hologram %s: %s\n", a.bink.c_str(), err.c_str());
        }
    } else if (a.kind == A::Stop) {
        hologram_ticket_ = 0;
        if (!hologram_movie_.empty() && advisor_movie_.playing() && ascii_iequals(advisor_movie_.name(), hologram_movie_)) {
            advisor_movie_.stop(audio_);  // 0x30ac40
            gpu_.hud.clear_image_page(kAdvisorPage);
        }
        hologram_movie_.clear();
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
                ++special_sfx_;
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
                    ++special_sfx_;
                }
                break;
            case K::GalacticSabotage:
                if (local) {
                    audio_.faction_sfx("SFXEvent_Sabotage_Success");
                    ++special_sfx_;
                }
                break;
            case K::SuperWeaponHacked:
                if (local) {
                    audio_.faction_sfx("SFXEvent_Hack_Success");
                    ++special_sfx_;
                }
                break;
            case K::HeroRespawned:
                if (local && e.type < data_.types.size()) {
                    audio_.ui(data_.types.get_string(static_cast<objects::TypeIndex>(e.type), "SFXEvent_Hero_Respawned"));
                    ++special_sfx_;
                }
                break;
            case K::SabotageVigilance:  // TEXT_SABOTAGE_FAILURE_VIGILANCE to the saboteur's owner, _PREVENTED_ to the planet's
                if (local || e.other_player == local_player()) {
                    // the message callback (P4 §2.7.1) as an urgent advisor line.
                    galactic_message(local ? "TEXT_SABOTAGE_FAILURE_VIGILANCE" : "TEXT_SABOTAGE_PREVENTED_VIGILANCE");
                    ++special_msgs_;
                }
                break;
            case K::TypeUnlocked:  // REMAINING_GAPS 1.4 / 1.5: the local player's new construction options (one SFX per batch)
                if (local) {
                    std::printf("unlocked: %s (%s)\n", type_name(e.type),
                                e.value == 1 ? "tech sweep" : e.value == 2 ? "slice" : e.value == 4 ? "corruption" : "story / Lua");
                    if (!unlock_sfx) {
                        audio_.faction_sfx("SFXEvent_New_Construction_Options_Available");
                        ++special_sfx_;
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
                        ++special_msgs_;
                    }
                    if (local && e.value == 0) {
                        audio_.faction_sfx("SFXEvent_Slice_Success");
                        ++special_sfx_;
                    } else if (local) {  // ui4 t05 [port]: every failed outcome (captured, lost effort, cheated, vigilance)
                        audio_.faction_sfx("SFXEvent_Slice_Failure");
                        ++special_sfx_;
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
        if (e.kind == K::PlanetOwnerChanged && e.planet < g->planets().size() && story_present_story_) {
            std::optional<int32_t> bonus;
            if (me >= 0 && e.player == me && !g->planets()[e.planet].destroyed && static_cast<size_t>(me) < g->players().size()) {
                const uint32_t fac = g->players()[static_cast<size_t>(me)].faction;
                const uint32_t ptype = g->planets()[e.planet].type;
                if (fac < g->rules().factions.size() && g->rules().factions[fac].is_playable && ptype < g->rules().types.size())
                    bonus = g->rules().types[ptype].capture_bonus;
            }
            story_present_.queue_message(changed_hands(bonus), kChangedHandsColor);
        }
        // ui4 t11 (P4_SIM_SYSTEMS §2.7.3): an enemy approach at most every 5 s of wall-clock time (all planets together),
        // with the urgent line TEXT_ENEMY_FLEET_APPROACHING_LOCATION ("##0" = the planet) in (0, 193, 91).
        const bool approach = e.kind == K::FleetDeparted;
        if (const char* tag = galactic_announcement(*g, e, me); tag && !(approach && now_s_ - last_approach_s_ < 5.0)) {
            audio_.faction_sfx(tag);
            ++announcements_;
            if (approach) {
                last_approach_s_ = now_s_;
                const std::u16string* t = ui_.text.find("TEXT_ENEMY_FLEET_APPROACHING_LOCATION");
                std::u32string line = t ? ui::utf16_to_utf32(*t) : std::u32string(U"##0");
                if (const size_t at = line.find(U"##0"); at != std::u32string::npos) line.replace(at, 3, planet_label(data_, ui_.text, *g, e.other_planet));
                story_present_.urgent_message(std::move(line), StoryColor{0, 193, 91, 255});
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
                countdown_speech_seen_.erase(key);
                continue;
            }
            const galactic::BuildEntry& e = q.front();
            const float rem = galactic::econ::timer_remaining_seconds(e.start, e.duration, g->frame());
            const auto [it, fresh] = countdown_speech_seen_.try_emplace(key, e.start, rem);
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
        if (prev_pop_used_ > 0 && used > prev_pop_used_ && g->population_capacity(me) <= used) {
            audio_.faction_sfx("SFXEvent_Strategic_Pop_Cap_Reached");
            ++announcements_;
        }
        prev_pop_used_ = used;
    }
}

// a galactic message (the original's message callback 0x140b313c0, P4_SIM_SYSTEMS §2.7.1): text from the
// MasterTextFile (the id when missing) as an urgent advisor line.
void App::galactic_message(std::string_view id) {
    const std::u16string* t = ui_.text.find(id);
    // ui4 t11 (P4_SIM_SYSTEMS §2.7.1): an urgent advisor line in the local player's faction <Color>.
    ui::Rgba8 c{255, 255, 255, 255};
    if (const galactic::GalacticSim* g = galaxy()) c = faction_rgba(*g, local_player(), false, c);
    story_present_.urgent_message(t ? ui::utf16_to_utf32(*t) : ui::utf8_to_utf32(id), StoryColor{c.r, c.g, c.b, 255});
}
// --- end P4 host ---

void App::post_tick() {
    audio_.sim_tick();
    audio_.on_events(session_->presentation_events(), data_.types, local_player());  // this tick's events
    if (session_->take_reveal_sfx()) {  // GRC 1.3: a planet was revealed by the galactic pre-step (frame > 0)
        audio_.planet_revealed();  // Audio.xml's SFXEvent_Planet_Revealed value (FoC GUI_Planet_Mouse_Over)
        ++reveal_sfx_;
    }
    special_feedback();  // P4 host
    announcer_feedback();  // ui4 t08
    corruption_speech_feedback();  // #62 t05
    if (session_->in_battle()) {
        if (!bview_.active()) {
            begin_battle();
            return;
        }
        sync_simplified_colors();  // #468
        bview_.capture(*session_);
        if (const sim::TacticalBattle* b = session_->battle()) {
            const objects::ObjectStore& st = session_->host().modes().top_tactical()->primary();
            const game::GameSession* gs = session_.get();
#ifdef ALAMO_SIM_HAVE_ANIM
            // aud1 t03 (legacy docs/re/AUDIO.md §9.4): the AnimationSFXMaps SOUND rows the battle's animation crossed, attached to their object.
            if (const sim::SimAnimation* an = session_->animation())
                if (const sim::GameMode* top = session_->host().modes().top()) {
                    std::vector<GameAudioHost::AnimSound> snd;
                    for (const sim::SimAnimation::FrameEvent& e : an->events(*top))
                        if (e.def && e.def->kind == anim::AnimEventDef::Kind::Sound)
                            snd.push_back({static_cast<uint64_t>(e.id), e.def->name, e.position});
                    audio_.animation_sounds(snd);
                    // spin-away deaths (the host voices each corpse once).
                    std::vector<GameAudioHost::SpinDeath> spins;
                    for (const anim::Corpse& c : an->corpses(*top))
                        if (c.spin_away)
                            spins.push_back({static_cast<uint64_t>(c.id), static_cast<objects::TypeIndex>(c.info.object_type),
                                             {c.info.position[0], c.info.position[1], c.info.position[2]}});
                    if (!spins.empty()) audio_.spin_away_deaths(spins, data_.types);
                }
#endif
            audio_.set_corruption_mission(session_->battles() && session_->battles()->active_corruption_player() >= 0);  // mcx4 t13
            // mcx4 t14 (victory declare 0x343b90): the win / lose banner, once, local winner or allied -> win colour,
            // hostile -> lose colour (GameAudioHost::battle_result_gate: types 0x0b..0x16, not silent).
            {  // mcx4 t14 (0x27fad0 / 0x287e70): a type added to the local player's pool flashes b_reinforcement by count.
                const size_t n = local_player() >= 0 ? b->reserves(local_player()).size() : 0;
                // ledger: consumes GameConstants.CB_Flash_Count
                if (n > reserve_seen_) story_present_.flash_component("b_reinforcement", hud_consts_.cb_flash_count, now_s_);
                reserve_seen_ = n;
            }
            if (!win_banner_set_ && b->victory_declared()) {
                win_banner_set_ = true;
                const int32_t me = local_player(), winner = b->victory_declared_player();
                if (me >= 0 && winner >= 0 &&
                    game::GameAudioHost::battle_result_gate(b->victory_declared_type(), b->victory_declared_silent())) {
                    const bool won = winner == me || !sim::LiveBattleReadView(*b).is_enemy(me, winner);
                    const bool corrupt = session_->battles() && session_->battles()->active_corruption_player() >= 0;
                    win_banner_ = txt(game::win_lose_banner_text(won, corrupt), U"");
                    // ledger: consumes GameConstants.Win_Message_Color
                    win_banner_color_ = won ? hud_consts_.win_message_color : hud_consts_.lose_message_color;  // ledger: consumes GameConstants.Lose_Message_Color
                }
            }
            {  // mcx4 t15 (MCX4_PRES_RE_ANSWERS_2 Q7): object light effects - the ability's owner / target effect at its
               // activation (0x48e4d0 / 0x48e880) and the shield hit flash (0x549ac0, a hit the shields absorbed).
                const auto to_pulse = [](const tactical::abilities::LightEffectDesc& l) {
                    render::LightPulse p;
                    p.type = l.type;
                    std::copy(l.color, l.color + 3, p.c1);
                    std::copy(l.color2, l.color2 + 3, p.c2);
                    p.duration = l.duration;
                    p.pulses = l.pulses;
                    return p;
                };
                const sim::LiveBattleReadView rv(*b);
                for (const tactical::abilities::AbilityActivation& a : rv.ability_activations()) {
                    if (a.serial <= pulse_activation_seen_) continue;
                    pulse_activation_seen_ = a.serial;
                    const tactical::abilities::SpecialAbilityDesc* d = rv.special_desc(a.special);
                    if (!d) continue;
                    bview_.start_light_pulse(static_cast<uint32_t>(a.id), to_pulse(d->owner_light), now_s_);
                    if (a.target != tactical::abilities::kNoObject)
                        bview_.start_light_pulse(static_cast<uint32_t>(a.target), to_pulse(d->target_light), now_s_);
                }
                for (const tactical::combat::DamageEvent& dmg : rv.damage_events())
                    if (dmg.absorbed > 0.0f && dmg.hardpoint != tactical::combat::kHardpointBaseShieldDome) {
                        render::LightPulse p;
                        p.type = 1;  // Color_Flash
                        std::copy(bview_.shield_flash_color(), bview_.shield_flash_color() + 3, p.c1);
                        p.duration = bview_.shield_flash_duration();
                        bview_.start_light_pulse(static_cast<uint32_t>(dmg.victim), p, now_s_);
                    }
            }
            bview_.bombard_tick(b->records().bombard_flashes());  // #314 the bombardment lights, once per tick
            step_ground_tints(*b);                                 // #731 the SurfaceFX ground tints, once per tick
            for (const sim::TacticalBattle::BountyPaid& e : b->records().bounties_paid()) {  // #664 0x392600: the local player's only
                if (e.player != local_player()) continue;
                char n[16];
                std::snprintf(n, sizeof n, "%+d", e.amount);  // DAT_14085ceb0 L"%+d"
                const float z = e.type >= 0 ? shot_z_adjust(static_cast<objects::TypeIndex>(e.type)) : 0.0f;
                fly_texts_.push_back({Vec3{e.at.x, e.at.y, e.at.z + z}, b->frame(), std::u32string(n, n + std::strlen(n))});
            }
            audio_.battle_tick(*b, st, data_.types, local_player(),
                               [gs](objects::ObjectId id) { return gs->script_hidden(id); });  // q6 t19 §10.3
            // #479 (docs/re/RADAR_BLIPS_AND_BOX.md §3 [H]): a 4 s pulsing radar_blip where the base was attacked.
            for (const Vec3& p : audio_.take_base_attack_pings()) radar_events_.ping(p.x, p.y, 4.0f);
            {  // aud1 t07 (legacy docs/re/AUDIO.md §9.7): the tactical intro speech, campaign battles only, not story-linked ones.
                // [port] The port hosts a skirmish as a galactic hop, so "no galactic parent" is the skirmish / attract
                // session kind; benchmark runs stay silent so their speech-done notifications do not change.
                const galactic::GalacticSim* g = galaxy();
                const galactic::BattleRequest& rq = b->request();
                const bool eligible = g != nullptr && !rq.linked && session_->spec().kind == game::SessionKind::Campaign &&
                                      !demo_session() && !bench_active();
                const int32_t me = local_player();
                const PlanetIndex pi = rq.info.planet;
                const auto facts = [&](game::GameAudioHost::IntroSpeechFacts& f) {
                    if (me < 0 || (me != rq.info.attacker && me != rq.info.defender)) return false;
                    f.land = rq.info.kind == galactic::ConflictKind::Land;
                    f.attacker = me == rq.info.attacker;
                    int32_t owned = 0;  // 0x4b2080: planets the local player owns
                    for (const galactic::PlanetState& p : g->planets())
                        if (p.is_planet && p.owner == me) ++owned;
                    f.last_location = owned < 2;
                    f.raid = b->land_raid();  // [M] the land force split's raid test stands for conflict record +0x50
                    f.defender_playable = false;
                    if (rq.info.defender >= 0 && static_cast<size_t>(rq.info.defender) < g->players().size()) {
                        const uint32_t df = g->players()[static_cast<size_t>(rq.info.defender)].faction;
                        f.defender_playable = df < g->rules().factions.size() && g->rules().factions[df].is_playable;
                    }
                    return true;
                };
                // 0x35d930 / 0x35d800: an object of the type at the battle's planet (orbit fleets and their contents,
                // then the surface), any owner. [M] walked through GalacticSim::contents_of, three levels deep.
                const auto present = [&](std::string_view name) {
                    const objects::TypeIndex t = data_.types.resolve_name(name);
                    if (t == objects::kNone || pi == kInvalidPlanet || static_cast<size_t>(pi) >= g->planets().size()) return false;
                    const objects::ObjectStore& gst = g->store();
                    std::vector<objects::ObjectHandle> level = g->contents_of(g->planets()[pi].object);
                    for (int depth = 0; depth < 3 && !level.empty(); ++depth) {
                        std::vector<objects::ObjectHandle> next;
                        for (const objects::ObjectHandle h : level) {
                            if (!gst.alive(h)) continue;
                            if (gst.type(h) == t) return true;
                            for (const objects::ObjectHandle c : g->contents_of(h)) next.push_back(c);
                        }
                        level = std::move(next);
                    }
                    return false;
                };
                const std::string intro =
                    audio_.intro_speech_tick(b->frame(), eligible, presentation_cinematic() || cine_.shot.active(), facts, present);
                // mcx4 t14 (legacy docs/re/AUDIO.md §9.7 step 5, 0x2fc7a0): with the line queued, the local faction's
                // Tactical_Intro_Command_Bar_Movie_Name plays on the command bar's advisor slot. [port] looped until the
                // line ends (retail times it from the speech event, [M]); a story movie on the slot keeps it.
                if (!intro.empty() && !story_movie_)
                    for (const data::GameObjectRecord* rec : data_.db.find_game_objects(local_faction()))
                        if (rec->type == "Faction") {
                            const std::string name(data::trim(rec->element.child_text("Tactical_Intro_Command_Bar_Movie_Name")));
                            std::string err;
                            if (!name.empty() && advisor_movie_.open(data_, audio_, name, true, &err)) {
                                light_loop_ = false;
                                intro_movie_line_ = intro;
                            } else if (!name.empty()) {
                                std::fprintf(stderr, "intro movie %s: %s\n", name.c_str(), err.c_str());
                            }
                            break;
                        }
            }
            for (const TswCue& c : tsw_cues(b->records().special_weapon_events(), st)) {  // legacy docs/re/TSW_PLANET_DESTROY.md §11
                if (c.kind == TswCue::Kind::Firing) tsw_shot_begin(c, *b, st);              // 0x2ccf30: the firing shot
                else if (c.kind == TswCue::Kind::PlanetDestroyed) tsw_shake(c, *b);        // 0x2cdbb0 at the dummy
            }
            {  // radar pings (deaths, capture-point transitions) and the story's blips: read-only presentation
                const lua::StoryModel* tac_story = nullptr;
#ifdef ALAMO_SIM_HAVE_STORY
                if (const sim::StorySession* sst = session_->host().story()) tac_story = sst->tactical_model();
#endif
                radar_feed_.battle_tick(*b, st, data_.types, ui_.hud_types, local_player(), tac_story, radar_settings_, radar_events_);
            }
        }
        // Selection mirror <- the synced selection once the local orders were drained.
        if (session_->host().frame() > last_submit_frame_) orders_.set_selection(synced_selection());
        std::vector<std::pair<uint64_t, Vec3>> pos;
        for (const render::SnapshotObject& o : bview_.frame().objects) pos.emplace_back(static_cast<uint64_t>(o.id), o.position);
        audio_.set_object_positions(std::move(pos));
    } else {
        if (bview_.active()) end_battle();
        if (session_) {
            sync_simplified_colors();  // #468
            gview_.capture(session_->host());
        }
    }
}

// #806 the gate's view of this frame (sim_gate.hpp: one field per hold reason).
static_assert(static_cast<int>(game::SimGateInput::Screen::Menu) == static_cast<int>(Screen::Menu) &&
              static_cast<int>(game::SimGateInput::Screen::SessionLoad) == static_cast<int>(Screen::SessionLoad) &&
              static_cast<int>(game::SimGateInput::Screen::Galactic) == static_cast<int>(Screen::Galactic) &&
              static_cast<int>(game::SimGateInput::Screen::BattleLoad) == static_cast<int>(Screen::BattleLoad) &&
              static_cast<int>(game::SimGateInput::Screen::Battle) == static_cast<int>(Screen::Battle) &&
              static_cast<int>(game::SimGateInput::Screen::Quit) == static_cast<int>(Screen::Quit) &&
              static_cast<int>(game::SimGateInput::Screen::Movie) == static_cast<int>(Screen::Movie),
              "SimGateInput::Screen mirrors the app's Screen (screen_flow.hpp)");
game::SimGateInput App::sim_gate_input() const {
    game::SimGateInput in;
    in.screen = static_cast<game::SimGateInput::Screen>(screen());
    in.session = session_ != nullptr;
    in.probe_hold = ctl_.hold_sim;
    in.script_hold = ctl_.script_hold;
    in.paused = paused_;
    in.battle_end_open = battle_end_open_;
    in.story_summary_open = story_summary_open_;
    // mcx4 t14 (MCX4_PRES_RE_ANSWERS_3 Q6): a Pause_Game_While_Playing movie holds the game mode while it plays.
    in.movie_pauses_game = (full_movie_.playing() && full_movie_.pauses_game()) || (advisor_movie_.playing() && advisor_movie_.pauses_game());
    in.battle_zoom = battle_dolly_;  // #1250
    in.load_intro = load_intro_frames_ > 0;
    in.demo_session = demo_session();  // OI host: the attract demo behind the main menu
    in.attract_idle = in.demo_session && attract_.idle_paused();
    in.battle_view_active = bview_.active();
    in.benchmark = bench_active();
    in.smoke = !opt_.smoke.empty();
    return in;
}

void App::step_sim() {
    const game::SimGateInput start = sim_gate_input();
    const game::SimTickPlan plan = game::sim_tick_plan(start);
    switch (plan.schedule) {
        case game::SimSchedule::Hold: return;
        case game::SimSchedule::FastRun:  // the demo's / a skirmish's hidden galaxy runs fast until the battle is pushed
        case game::SimSchedule::Smoke:    // a battle start / end ends the frame's ticks (the presentation catches up)
            for (int i = 0; i < plan.max_ticks && game::sim_keeps_ticking(plan, start, sim_gate_input()); ++i)
                if (session_->tick()) post_tick();
            return;
        case game::SimSchedule::Benchmark:  // BM2a: the benchmark's own schedule (app_benchmark.cpp)
            bench_step_sim();
            return;
        case game::SimSchedule::Realtime: break;
    }
    const auto now = static_cast<uint32_t>(ms_since(t0_));
    if (session_->loop_iteration(now)) {
        prev_tick_ms_ = last_tick_ms_;
        last_tick_ms_ = now;
        post_tick();
    }
}

std::vector<uint32_t> App::synced_selection() const {
    std::vector<uint32_t> v;
    if (!session_) return v;
    for (const objects::ObjectId id : session_->host().selection(static_cast<uint8_t>(local_player()))) v.push_back(static_cast<uint32_t>(id));
    std::sort(v.begin(), v.end());
    return v;
}

// Unit responses (legacy docs/re/AUDIO.md 3.3; #805): GameAudioHost::respond picks the units, the speaker and the line.
void App::respond(const commands::EventData& ev) {
    if (!session_) return;
    const sim::GameMode* top = session_->host().modes().top();
    if (!top) return;
    GameAudioHost::OrderWorld world;
    world.store = &top->primary();
    world.tactical = top->tactical();
    world.local_player = local_player();
    world.selection = orders_.selection();
    world.take_click_added = [this] { return orders_.take_click_added(); };
    world.alt = input_.alt();
    world.shift = input_.shift();
    std::optional<sim::LiveBattleReadView> battle;  // #811 respond's battle reads
    if (world.tactical)
        if (const sim::TacticalBattle* b = session_->battle()) battle.emplace(*b);
    world.battle = battle ? &*battle : nullptr;
    world.galaxy = session_->galaxy();
    audio_.respond(data_.types, ev, world);
}

commands::SubmitResult App::submit(commands::EventData ev, bool voice) {
    if (!session_) return {commands::RejectReason::NotScheduled};
    if (voice) respond(ev);  // UiOrder::voice false: the double-click order replays no unit response (spec §1.4)
    // mcx4 t14 (MCX4_PRES_RE_ANSWERS_3 Q10, click path 0x37250): the selected objects flash (rapid GUI flash). [port] every
    // local Select order in battle (click, double click, box); retail's box path was not traced.
    if (ev.type() == commands::EventType::Select && screen() == Screen::Battle)
        for (const uint32_t id : ev.ids("ids")) bview_.rapid_flash(id, now_s_);
    const std::string name(ev.def().name);
    std::string detail;  // galactic moves: which fleet / planet / player (the reason alone hid the playtest failure)
    if (ev.type() == commands::EventType::MoveObjectToObject)
        detail = " (object " + std::to_string(ev.u("object")) + " -> target " + std::to_string(ev.u("target")) + ", player " +
                 std::to_string(local_player()) + ")";
    const commands::SubmitResult r = session_->submit(std::move(ev));
    if (!r.ok()) {
        std::fprintf(stderr, "submit %s refused: %s%s\n", name.c_str(), std::string(commands::reject_reason_name(r.status)).c_str(), detail.c_str());
        ++refused_;
    }
    if (std::getenv("ALAMO_GAME_TRACE")) std::printf("trace: submit %s at tick %" PRIu64 "\n", name.c_str(), session_->host().frame());
    last_submit_frame_ = session_->host().frame() + 1;
    return r;
}

// Commands of this frame (translator, HUD, hotkeys, panels, screens) -> the session. Pause entries toggle the pause
// (a command-stream entry, GameSession::set_paused); a HUD Retreat asks for confirmation first (IDD_RETREAT_DIALOG).
void App::route_commands(std::vector<commands::EventData>& cmds, std::span<const uint8_t> voice) {
    for (size_t ci = 0; ci < cmds.size(); ++ci) {
        commands::EventData& e = cmds[ci];
        bool p = false;
        if (ui::read_pause_event(e, p)) {
            if (session_ && p != session_->pause_requested()) toggle_pause();
            continue;
        }
        // GRC 1.1: no fleet orders to a planet whose raw revealed byte is clear (the human hop gate would refuse them):
        // click, drag-to-move and the HUD fleet drag all end here.
        if (screen() == Screen::Galactic && session_ &&
            (e.type() == commands::EventType::MoveToObject || e.type() == commands::EventType::MoveObjectToObject) &&
            !session_->move_target_revealed(e.u("target"))) {
            ++hidden_moves_dropped_;
            continue;
        }
        // STY1 t03 (legacy docs/re/STY1_GENERIC_AUTOSAVE.md §1.2): the local player's HUD retreat press / fleet merge / land-to-space drop
        if (e.type() == commands::EventType::Retreat && screen() == Screen::Battle) story_ui_.generic("retreat_clicked");
        if (screen() == Screen::Galactic && e.type() == commands::EventType::FleetManagement) {
            if (e.u("op") == commands::kFleetMerge) story_ui_.generic("merge_fleets");
            else if (e.u("op") == commands::kFleetLaunch) {
                story_ui_.generic("land_to_space");
                story_ui_.generic("drag_land_to_space");  // the drop of a land stack on a fleet pane (0x3cf7d0)
            }
        }
        // #806 the local player's Retreat in a battle (sim_gate.hpp route_retreat): trl2 t04 (MCX4_PRES_RE_ANSWERS_2 Q4.2,
        // 0x30d710 -> 0x3408b0) the retreater's second click cancels (the Retreat command with request 0, no dialog);
        // mcx4 t13 (Q4) a refused request plays the local faction's refusal line and opens nothing (the own running
        // retreat past its countdown: silent); else IDD_RETREAT_DIALOG asks first.
        if (e.type() == commands::EventType::Retreat && screen() == Screen::Battle) {
            const sim::TacticalBattle* rb = battle();
            game::RetreatState rs;
            if (rb) {
                rs.cancellable = rb->retreat_cancellable(local_player());
                rs.own_retreat_running = rb->retreating_player() == local_player();
                rs.refusal = rb->retreat_refusal(local_player());
            }
            rs.dialog_open = ui_.gui.find(ui::dlg::kRetreat) != nullptr;
            const game::RetreatRoute route = game::route_retreat(rs);
            if (route == game::RetreatRoute::Cancel) {
                submit(commands::ev::retreat(false), ci >= voice.size() || voice[ci] != 0);
                continue;
            }
            if (route == game::RetreatRoute::Refuse && rb) {  // Refuse needs rs.refusal, set only from rb
                audio_.faction_sfx(GameAudioHost::retreat_refusal_tag(!rb->is_space(), rs.refusal));
                continue;
            }
            if (route == game::RetreatRoute::Confirm) {
                screens_.show_retreat_confirm();
                continue;
            }
        }
        submit(std::move(e), ci >= voice.size() || voice[ci] != 0);
    }
    cmds.clear();
    // OI host: the Pause hotkey flips its own idea of the state; keep it on the session's (a refused or ignored toggle).
    if (session_) hotkeys_.set_paused(session_->pause_requested());
}

void App::toggle_pause() {
    if (!session_) return;
    const bool want = !session_->pause_requested();
    if (session_->set_paused(want)) {
        ++pause_toggles_;
        hotkeys_.set_paused(want);
        std::printf("pause: %s at tick %" PRIu64 "\n", want ? "requested" : "resumed", session_->host().frame());
    }
}

// #803: the HUD actions through game::plan_hud_action - its commands are sent, then its host requests run here.
game::HudActionContext App::hud_action_context() {
    game::HudActionContext c;
    c.battle = screen() == Screen::Battle;
    c.galactic = screen() == Screen::Galactic;
    c.space = bview_.space();
    c.view_active = bview_.active();
    c.controls_locked = story_controls_locked();
    c.galactic_camera_locked = story_present_.scroll_locked() || story_present_.controls_locked();
    c.session = session_ != nullptr;
    c.pause_requested = session_ && session_->pause_requested();
    c.panel_preview = panel_preview_ != 0;
    c.local_player = local_player();
    action_selection_ = orders_.selection();
    c.selection = action_selection_;
    action_objects_.clear();
    if (bview_.active())
        for (const render::SnapshotObject& o : bview_.frame().objects)
            action_objects_.push_back({static_cast<uint32_t>(o.id), static_cast<uint32_t>(o.type), o.owner, o.position});
    c.objects = action_objects_;
    c.tactical = battle();
    c.galaxy = galaxy();
    return c;
}

void App::handle_hud_actions(const std::vector<ui::HudAction>& acts) {
    for (const ui::HudAction& a : acts) {
        const game::HudActionPlan plan = game::plan_hud_action(a, hud_action_context());
        for (const game::PlannedCommand& pc : plan.commands) submit(pc.event, pc.voice);
        for (const game::HostRequest& r : plan.requests) std::visit([this](const auto& q) { host_request(q); }, r);
    }
}

void App::host_request(const game::host_req::SetSelection& r) { orders_.set_selection(r.ids); }
void App::host_request(const game::host_req::SelectPlanet& r) { selected_planet_ = r.planet; }
void App::host_request(const game::host_req::OpenRename& r) {
    const galactic::GalacticSim* g = galaxy();
    if (!g) return;
    rename_.open(r.object, r.fleet, displayed_object_name(*g, g->store().find(static_cast<objects::ObjectId>(r.object))));
}
void App::host_request(const game::host_req::AnswerBattle& r) { answer_battle_prompt(r.auto_resolve); }
void App::host_request(const game::host_req::TogglePause&) { toggle_pause(); }
void App::host_request(const game::host_req::CameraLook& r) {
    if (r.galactic) {
        gview_.camera().set_look_at({r.x, r.y, 0.0f});
    } else {
        bview_.camera().stop_follow();
        follow_ids_.clear();
        bview_.camera().set_look_at({r.x, r.y, 0.0f});
    }
}
void App::host_request(const game::host_req::CameraJump& r) {
    follow_ids_.clear();
    bview_.camera().jump_to({r.at.x, r.at.y, r.at.z});
}
void App::host_request(const game::host_req::OpenPlanetInfo& r) {  // GALACTIC_DIALOGS §9: the organiser's planet_info -> IDD_PLANET_INFO
    // Single instance: a click while it is open does nothing (the first planet is kept). No pause, no §6.3 gates.
    if (screens_.planet_info_open()) return;
    const galactic::GalacticSim* g = galaxy();
    const PlanetIndex row = g ? planet_index(*g, r.planet) : kInvalidPlanet;
    if (row == kInvalidPlanet) return;
    ui::PlanetInfoData d = planet_info_data(*g, row);
    d.planet = r.planet;
    if (!screens_.show_planet_info(d)) ctl_.notes.push_back("planet info dialog missing");
}
void App::host_request(const game::host_req::BeginReinforcement& r) {  // the drop point is the next left click in the world
    if (!reinforce_available(static_cast<objects::ObjectId>(r.reserve))) {  // cap / retreat / locked
        // mcx4 t13 (MCX4_T13_RE_ANSWERS "Faction.SFXEvent_Tactical_Unit_Cap_Reached family", ReinforceEvent Execute
        // 0x403cb0): a drop refused for room plays the local faction's line. [port] the port refuses at the pad click,
        // before a drop point is picked.
        const sim::TacticalBattle* rb = battle();
        if (rb && !story_controls_locked() &&
            rb->reinforce_block(local_player(), static_cast<objects::ObjectId>(r.reserve)) == commands::RejectReason::QueueFull)
            audio_.faction_sfx("SFXEvent_Tactical_Unit_Cap_Reached");  // ledger: consumes Faction.SFXEvent_Tactical_Unit_Cap_Reached
        else
            audio_.negative_feedback();
        return;
    }
    picks_.begin_reinforcement(r.reserve);  // one pick at a time: ends the running one silently
    // mcx4 t13 (MCX4_T13_RE_ANSWERS "Faction.Reinforcements_Selection_SFXEvent family", 0xdc200): a unit picked for the
    // drop plays the local faction's line, 2D.
    audio_.faction_sfx("Reinforcements_Pick_Landing_Zone_SFXEvent");  // ledger: consumes Faction.Reinforcements_Pick_Landing_Zone_SFXEvent
    bombing_blob_.reset();
}
void App::host_request(const game::host_req::BeginTargeting& r) {  // the target is the next world click (TargetingController)
    if (picks_.begin_ability(ui::HudAction(r.targeting))) bombing_blob_.reset();
}
void App::host_request(const game::host_req::BuildRefused&) {  // a greyed galactic build pad: GUI negative feedback, no command
    audio_.negative_feedback();
    ++build_refusals_;
}
void App::host_request(const game::host_req::OpenFleetGroupRename& r) { rename_.open_fleet_group(r.group, r.name); }
void App::host_request(const game::host_req::SelectWing& r) { select_wing(r.wing, r.add, r.centre_only); }
void App::host_request(const game::host_req::ToggleFleetCohesion&) { toggle_fleet_cohesion(); }
void App::toggle_fleet_cohesion() {
    if (!session_ || !bview_.space()) return;
    session_->toggle_fleet_cohesion();
    if (camera_.fleet_cohesion == session_->fleet_cohesion()) return;
    camera_.fleet_cohesion = session_->fleet_cohesion();
    save_game_options();
}
void App::host_request(const game::host_req::ZoomPlanet&) {
    if (selected_planet_ == 0) return;
    if (!gview_.camera().zoomed()) {
        for (const ui::PickSphere& s : gview_.pick_items())
            if (s.kind == ui::PickKind::Planet && s.id == selected_planet_) {
                gview_.camera().zoom_to_planet(s.center, s.radius);
                zoom_planet_ = s.id;  // L1/S4 wave 1: ZOOM_INTO_PLANET's planet
            }
    } else if (planet_map_open_) {
        set_planet_map(false);  // GALACTIC_PLANET_MAP §1.3: zoom out at the close-up only closes the map
    } else {
        gview_.camera().zoom_out();
    }
}
void App::host_request(const game::host_req::ClosePanel& r) {
    for (ui::HudPanel* p : panels())
        for (const std::string& n : p->shell_names())
            if (n == r.shell && session_) {
                session_->close_special_dialog();
                panel_preview_ = 0;
            }
}
void App::host_request(const game::host_req::OpenPauseMenu&) {  // the HUD's options button: the in-game menu pauses the sim
    if (session_ && !ui_.front.pause_menu_open()) {
        paused_ = true;
        ui_.front.show_pause_menu();
    }
}
void App::host_request(const game::host_req::MoveToggle& r) { orders_.toggle_move_toggle(r.toggle, r.exclusive); }
void App::host_request(const game::host_req::ToggleReinforcementList&) { toggle_reinforcement_list(); }
void App::host_request(const game::host_req::MovieModeButton&) { camera_button(); }
void App::host_request(const game::host_req::BeaconButton&) {
    if (picks_.is(game::WorldPick::Beacon)) {
        picks_.end(game::WorldPick::Beacon);
    } else if (now_s_ - beacon_last_s_ >= static_cast<double>(beacon_delay_s_) && !story_controls_locked()) {
        cancel_picks();  // as Esc (a bombing run / bombardment plays its cancel), then any other pick ends silently
        picks_.begin(game::WorldPick::Beacon);
    }  // #430 (0x2e7e40 [H]): silent during the cooldown
}
void App::host_request(const game::host_req::OpenDroidLog&) { open_holocron(ui::InfoPage::DroidLog); }
void App::host_request(const game::host_req::BombingToggle&) { bombing_toggle(); }
void App::host_request(const game::host_req::BombardToggle&) { bombard_toggle(); }
void App::host_request(const game::host_req::TswPress&) { tsw_press(); }
void App::host_request(const game::host_req::SpaceWeaponToggle&) { space_weapon_toggle(); }
void App::host_request(const game::host_req::TogglePlanetMap&) { set_planet_map(!planet_map_open_); }  // GALACTIC_PLANET_MAP §1.1
void App::host_request(const game::host_req::BackOrZoomOut& r) {
    if (planet_map_open_) set_planet_map(false);
    else if (r.zoom && gview_.camera().zoomed()) gview_.camera().zoom_out();
}
void App::host_request(const game::host_req::RadarClickDone&) {  // #1048 (see host_req::RadarClickDone)
    const bool map = planet_map_open_;
    if (map) set_planet_map(false);  // 0x3ce970
    if (gview_.camera().zoomed() && selected_planet_ != 0 && selected_planet_ != zoom_planet_)
        for (const ui::PickSphere& s : gview_.pick_items())
            if (s.kind == ui::PickKind::Planet && s.id == selected_planet_) {
                gview_.camera().zoom_to_planet(s.center, s.radius);
                gview_.camera().step(1.0e6f);  // instant: settled at once
                zoom_planet_ = s.id;
            }
    if (map) set_planet_map(true);  // 0x3c5fc0, §1.1
}
void App::host_request(const game::host_req::OpenStorySummary&) { open_story_summary(); }
void App::host_request(const game::host_req::ToggleFastForward&) {
    session_->set_fast_forward(!session_->fast_forward());
    ++fast_toggles_;
}
void App::host_request(const game::host_req::ActivateSpecialFleet& r) { activate_special_fleet(r.fleet, r.planet); }
// P4 host: the panels' answers (SpecialAbility kinds 2 / 4 / 5 / 6 / 7 through the command stream); the preview panel of
// the smoke sends nothing. (#71 t01: the slice pick is IDD_SLICE_DIALOG, ScreenAction::Slice.)
void App::host_request(const game::host_req::BuyBlackMarket& r) { session_->buy_black_market(r.item); }
void App::host_request(const game::host_req::Sabotage& r) { session_->sabotage_structure(r.target); }
void App::host_request(const game::host_req::Hack&) { session_->hack_super_weapon(); }
void App::host_request(const game::host_req::Corrupt& r) { session_->corrupt_planet(r.type); }

void App::fleet_drag_preview(const ui::View& view, const std::vector<ui::PickSphere>& fleets) {
    // 0x3da30 [H]: while a fleet is dragged, the planet under the cursor (the world pick, else the HUD's hovered planet)
    // gets the path finder's route drawn as grey (128) segments; with no planet there, a dark grey (50) line from the
    // fleet's planet to the cursor's point on the z = 0 plane while that point is closer than MaximumFleetMovementDistance.
    // Over the fleet's own planet, or with no path: nothing. [port] the HUD drag (map stack or organiser fleet, whole
    // fleets only) and the port's world drag of a fleet sphere both show it; over any other HUD component nothing is drawn.
    std::vector<render::GalacticDragLine> lines;
    const galactic::GalacticSim* g = session_ ? session_->galaxy() : nullptr;
    const ui::GalacticDrag& d = ui_.galactic_hud.drag();
    const ui::ButtonState& lb = input_.button(ui::Button::Left);
    uint32_t fleet = 0, over = 0;
    bool over_hud = false;
    ui::Vec2f cur{};
    if (d.active && d.fleet != 0 && d.unit == 0 && d.fleet_index >= 0) {
        fleet = d.fleet;
        cur = d.cursor_px;
        if (d.over_planet >= 0 && static_cast<size_t>(d.over_planet) < hud_planet_ids_.size())
            over = hud_planet_ids_[static_cast<size_t>(d.over_planet)];
        over_hud = over == 0 && d.over_component >= 0;
    } else if (lb.dragging && routed_.owner[static_cast<size_t>(ui::Button::Left)] != ui::PointerTarget::Hud) {
        if (const auto from = ui::pick_spheres(fleets, ui::pixel_ray(view, lb.drag.x0, lb.drag.y0));
            from && fleets[*from].owner == local_player()) {
            fleet = fleets[*from].id;
            cur = {static_cast<float>(input_.mouse_x()), static_cast<float>(input_.mouse_y())};
            std::vector<ui::PickSphere> planets;
            for (const ui::PickSphere& s : gview_.pick_items())
                if (s.kind == ui::PickKind::Planet) planets.push_back(s);
            if (const auto at = ui::pick_spheres(planets, ui::pixel_ray(view, input_.mouse_x(), input_.mouse_y()))) over = planets[*at].id;
        }
    }
    const uint32_t origin_id = fleet ? gview_.fleet_planet_id(fleet) : 0;
    const render::GalacticFrame& fr = gview_.frame();
    auto planet_row = [&fr](uint32_t id) -> const render::GalacticPlanetSnap* {
        for (const render::GalacticPlanetSnap& p : fr.planets)
            if (p.id == static_cast<objects::ObjectId>(id) && (p.flags & render::kGalPlanet)) return &p;
        return nullptr;
    };
    const render::GalacticPlanetSnap* origin = origin_id ? planet_row(origin_id) : nullptr;
    if (!g || !origin || over_hud || over == origin_id) {
        drag_route_fleet_ = 0;
        gview_.set_drag_lines({});
        return;
    }
    if (const render::GalacticPlanetSnap* target = over ? planet_row(over) : nullptr) {
        if (fleet != drag_route_fleet_ || over != drag_route_target_) {  // 0x3da30 recomputes only on a change
            drag_route_fleet_ = fleet;
            drag_route_target_ = over;
            drag_route_ = game::fleet_drag_route(*g, local_player(), fleet, target->row);
        }
        std::vector<alamo::Vec3> at;
        for (const PlanetIndex r : drag_route_)
            for (const render::GalacticPlanetSnap& p : fr.planets)
                if (p.row == r) at.push_back(p.position);
        for (size_t i = 0; i + 1 < at.size(); ++i) lines.push_back({at[i], at[i + 1], 128});
    } else {
        drag_route_fleet_ = 0;
        ui::Vec3 hit;
        const float maxd = data_.db.constants().max_fleet_move_distance;
        if (ui::ray_plane_z(ui::screen_ray(view, cur.x, cur.y), 0.0f, hit)) {
            const alamo::Vec3 p = origin->position, q{hit.x, hit.y, 0.0f};
            const float dx = q.x - p.x, dy = q.y - p.y, dz = q.z - p.z;
            if (std::sqrt(dx * dx + dy * dy + dz * dz) < maxd) lines.push_back({p, q, 50});
        }
    }
    gview_.set_drag_lines(std::move(lines));
}

void App::galactic_input() {
    const uint32_t w = targets_.width, h = targets_.height;
    {  // legacy docs/re/P1_CAMERA_INPUT.md §1: the scroll clamp box = the union of the planets' spheres (centre +- radius)
        std::vector<ui::Vec3> centres;
        std::vector<float> half;
        for (const ui::PickSphere& s : gview_.pick_items())
            if (s.kind == ui::PickKind::Planet) {
                centres.push_back(s.center);
                half.push_back(s.radius);
            }
        if (!centres.empty()) gview_.set_camera_bounds(ui::galactic_scroll_box(centres, half));
    }
    gview_.camera().set_scroll_locked(story_present_.scroll_locked() || story_present_.controls_locked());  // the story's SCROLL_LOCK reward
    // ui4 t04 (GALACTIC_PLANET_MAP §1.3, P1_CAMERA_INPUT §5): the wheel steps galaxy -> close-up -> planet map and back. Up at
    // the settled close-up opens the map; down with the map open only closes it (the camera does not see that notch).
    bool wheel_to_camera = true;
    if (!story_controls_locked() && input_.wheel() < 0.0f && planet_map_open_) {
        set_planet_map(false);
        wheel_to_camera = false;
    } else if (!story_controls_locked() && input_.wheel() > 0.0f && !planet_map_open_ && gview_.camera().zoom_state() == 3) {
        set_planet_map(true);
    }
    if ((!opt_.hidden || !opt_.smoke.empty()) && wheel_to_camera) gview_.camera().update(input_, ui_.bindings, dt_);
    gview_.camera().step(dt_);
    battle_dolly_step();  // #1250
    const uint32_t planet_before_input = selected_planet_;  // LOCK_PLANET_SELECTION restores it below
    const ui::CameraParams cp = gview_.camera_params(w, h);
    ui::OrderContext ctx;
    ctx.mode = ui::UiMode::Galactic;
    ctx.local_player = local_player();
    ctx.view = ui::make_view(cp, w, h);
    const std::vector<ui::PickSphere> items = gview_.pick_items();
    // legacy docs/re/P1_CAMERA_INPUT.md §5 wheel up: the hovered planet (or the planet of the hovered fleet) becomes the selected one,
    // then the camera zooms onto the selected planet (the planet panel opens with the zoom).
    if (gview_.camera().take_zoom_in_request() && !story_controls_locked()) {
        if (const auto hov = ui::pick_spheres(items, ui::pixel_ray(ctx.view, input_.mouse_x(), input_.mouse_y()))) {
            const ui::PickSphere& s = items[*hov];
            if (s.kind == ui::PickKind::Planet) selected_planet_ = s.id;
            else if (const uint32_t at = gview_.fleet_planet_id(s.id); at != 0) selected_planet_ = at;
        }
        if (selected_planet_ != 0 && !gview_.camera().zoomed())
            for (const ui::PickSphere& s : items)
                if (s.kind == ui::PickKind::Planet && s.id == selected_planet_) {
                    gview_.camera().zoom_to_planet(s.center, s.radius);
                    zoom_planet_ = s.id;  // L1/S4 wave 1: ZOOM_INTO_PLANET's planet
                }
    }
    // OI host (playtest "fleets can't move between planets") [port]: the click and drag routing is game::galactic_pick
    // (#926): the translator's per-click list, and the drag-to-move from an own fleet onto a revealed planet.
    const ui::ButtonState& lb = input_.button(ui::Button::Left);
    game::GalacticPickInput gp;
    gp.items = items;
    gp.mouse = ui::pixel_ray(ctx.view, input_.mouse_x(), input_.mouse_y());
    gp.drag_from = ui::pixel_ray(ctx.view, lb.drag.x0, lb.drag.y0);
    gp.drag_to = ui::pixel_ray(ctx.view, lb.drag.x1, lb.drag.y1);
    gp.left = lb;
    gp.right = input_.button(ui::Button::Right);
    gp.local_player = ctx.local_player;
    gp.fleet_planet = [this](uint32_t fleet) { return gview_.fleet_planet_id(fleet); };
    gp.move_target = [this](uint32_t planet) { return session_->move_target_revealed(planet); };
    const game::GalacticPick pick = game::galactic_pick(gp);
    const std::vector<ui::PickSphere>& fleets_only = pick.fleets;
    ctx.galactic_items = pick.click_items;  // a span: `pick` outlives every use of ctx below
    orders_.update(input_, ui_.bindings, ctx);
    if (pick.drag_move) {
        orders_.set_selection({pick.drag_move->fleet});
        drag_moves_.push_back({pick.drag_move->fleet, pick.drag_move->planet});
    }
    // Planet selection (a left click on a planet; the fleet organiser opens for it) [port].
    if (input_.button(ui::Button::Left).click) {
        const auto hit = ui::pick_spheres(items, ui::pixel_ray(ctx.view, input_.mouse_x(), input_.mouse_y()));
        if (hit && items[*hit].kind == ui::PickKind::Planet) selected_planet_ = items[*hit].id;
    }
    // A left click on nothing (legacy docs/re/P1_CAMERA_INPUT.md §5): besides Select{}, the planet selection clears while not zoomed in.
    const bool clicked_nothing = orders_.take_planet_deselect();
    if (clicked_nothing && gview_.camera().zoom_state() == 0) selected_planet_ = 0;
    // #1001 (§1.3, 0x3e49f0; retail capture on #1000 item 3): with the planet map open, a left double click that reaches the
    // world (the black strip beside the shell; the map picture is a HUD component and takes it) closes the map and zooms out
    // to the galaxy.
    if (clicked_nothing && planet_map_open_ && input_.button(ui::Button::Left).double_click && !story_controls_locked()) {
        set_planet_map(false);
        if (gview_.camera().zoomed()) gview_.camera().zoom_out();
    }
    orders_.take_move_acks();  // no ground moves in galactic
    // A fleet selection selects the planet it orbits (the organiser's planet).
    {
        const uint32_t sel = orders_.selection().empty() ? 0 : orders_.selection().front();
        if (sel != last_fleet_sel_)
            if (const uint32_t at = sel ? gview_.fleet_planet_id(sel) : 0; at != 0) selected_planet_ = at;
        last_fleet_sel_ = sel;
    }
    // ui2 t06 (legacy docs/re/STORY_PRESENTATION_REWARDS.md 5.12): while the story locks planet selection a click, a wheel zoom or a fleet
    // selection does not change the selected planet; the story's own SELECT_PLANET reward writes it outside this input pass.
    if (story_present_.planet_selection_locked()) selected_planet_ = planet_before_input;
    if (const auto z = orders_.take_planet_zoom())
        for (const ui::PickSphere& s : items)
            if (s.id == *z) {
                gview_.camera().zoom_to_planet(s.center, s.radius);
                zoom_planet_ = s.id;  // L1/S4 wave 1: ZOOM_INTO_PLANET's planet
            }
    std::vector<commands::EventData> cmds;
    for (ui::UiOrder& o : orders_.take_orders()) cmds.push_back(std::move(o.event));
    for (const auto& [fleet, planet] : drag_moves_) {
        cmds.push_back(commands::ev::select({fleet}));
        cmds.push_back(commands::ev::move_object_to_object(fleet, planet));
    }
    drag_moves_.clear();
    // #1022 (0x3d5050 from the zoom in, 0x3e4660 / 0x3e49f0 [H]): a zoom into a planet merges the local player's slot-0
    // fleets there into the first one. [port] Retail also runs it on a close-up orbit-button drag or move (0x2f6c30,
    // 0x3d1490 / 0x3d02e0); not here.
    if (!gview_.camera().zoomed()) {
        consolidated_zoom_ = 0;
    } else if (zoom_planet_ != 0 && zoom_planet_ != consolidated_zoom_) {
        consolidated_zoom_ = zoom_planet_;
        if (const galactic::GalacticSim* g = galaxy())
            for (commands::EventData& e : game::slot0_consolidation(*g, local_player(), planet_index(*g, zoom_planet_)))
                cmds.push_back(std::move(e));
    }
    std::vector<ui::HotkeyEvent> hk;
    hotkeys_.set_keys_swallowed(story_keys_swallowed());  // #1056: Lock_Controls eats the keys (0x44b3a0)
    hotkeys_.update(input_, ui_.hotkeys, orders_.selection(), now_s_, cmds, hk);
    std::vector<ui::HudAction> acts;
    {
        const size_t before = cmds.size();
        const bool was_dragging = fleet_drag_active_;
        story_forced_clicks();  // FORCE_CLICK_GUI
        ui_.galactic_hud.update_input(routed_, input_.shift(), input_.ctrl(), now_s_, cmds, &acts);
        // Fleet drag sounds: GUI_Drag_Fleet when a fleet / unit drag starts, GUI_Drop_Fleet when its drop issued an order.
        const ui::GalacticDrag& d = ui_.galactic_hud.drag();
        fleet_drag_active_ = d.active;
        if (d.active && !was_dragging) audio_.ui("GUI_Drag_Fleet");
        if (!d.active && was_dragging && cmds.size() > before) audio_.ui("GUI_Drop_Fleet");
    }
    fleet_drag_preview(ctx.view, fleets_only);
    // L1/S4 wave 1: STORY_CLICK_GUI - a left click on a HUD component that is not disabled (the HudButtons rule: hidden /
    // disabled components never click), name = its CommandBarComponents name (b_Create_NN, b_zoom, b_planet_tab, ...).
    for (const ui::HudPointerEvent& e : routed_.hud)
        if (e.kind == ui::HudPointerEvent::Kind::Click && e.button == ui::Button::Left && e.component >= 0 &&
            static_cast<size_t>(e.component) < ui_.components.size() &&
            ui_.galactic_hud.buttons().visual(static_cast<uint32_t>(e.component)) != ui::ButtonVisual::Disabled)
            story_ui_.click_gui(ui_.components[static_cast<size_t>(e.component)].name);
    // The galactic shell panels and the hero roster (FIXPASS_GALACTIC §2.2: a good slot's click focuses the hero's
    // planet, a double click zooms; hover gives Mouse_Over_SFX, the tooltip and the encyclopedia pop-up).
    for (ui::HudPanel* p : panels())
        if (p->open()) p->update_input(routed_, input_.shift(), input_.ctrl(), now_s_, &acts, input_.wheel());
    for (const ui::HotkeyEvent& e : hk) {
        // FIXPASS_GALACTIC §4.2 (capture C2): the advisor key (Numpad -) opens the Droid Log, as the dome and "?" do.
        if (e.slot == ui::hk::kHolocron || e.slot == ui::hk::kDroidAdvisor) open_holocron(ui::InfoPage::DroidLog);
        if (e.slot == ui::hk::kQuickSave || e.slot == ui::hk::kQuickLoad || e.slot == ui::hk::kScreenshot) interface_hotkey(e.slot);
        if (e.slot == ui::hk::kCameraHome && !story_controls_locked()) galactic_home();  // #295 [port] locked as HeroFocusPlanet
    }
    handle_hud_actions(acts);
    route_commands(cmds);
}

const ui::WorldPickTests* App::world_pick_tests() {
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    if (!tm) return nullptr;
    if (pick_radii_.size() != data_.types.size()) pick_radii_ = game::mouse_sphere_radii(data_.types);
    const game::GameSession* gs = session_.get();
    pick_tests_ = game::tactical_pick_tests(*tm, session_->battle(), pick_radii_,
                                            [gs](objects::ObjectId id) { return gs->script_hidden(id); });  // q6 t19 §10.3
    return &pick_tests_;
}

void App::focus_selection(bool frame_distance) {
    if (!bview_.active()) return;
    const std::vector<uint32_t> sel = orders_.selection();
    if (sel.empty()) return;
    std::vector<ui::FocusUnit> units;
    units.reserve(sel.size());
    for (const render::SnapshotObject& o : bview_.frame().objects) {
        if (!std::binary_search(sel.begin(), sel.end(), static_cast<uint32_t>(o.id))) continue;
        const float r = bview_.type_radius(o.type);
        units.push_back({{o.position.x, o.position.y, o.position.z}, r > 1.0f ? r : 20.0f});
    }
    const ui::BoundingSphere sphere = ui::selection_bounding_sphere(units);
    if (!sphere.valid()) return;
    std::optional<float> dist;
    if (frame_distance) {
        const uint32_t w = targets_.width ? targets_.width : 1280u;
        const uint32_t h = targets_.height ? targets_.height : 720u;
        const float aspect = static_cast<float>(w) / static_cast<float>(h);
        const ui::CameraParams cp = bview_.camera_params(w, h);
        const ui::TacticalCameraController& cam = bview_.camera();
        dist = ui::frame_sphere_distance(sphere.radius, cp.fov_x, aspect, cam.strategic_distance_min(), cam.strategic_distance_max());
    }
    follow_ids_ = sel;
    bview_.camera().start_follow(sphere.center, dist);
}

void App::battle_input() {
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    if (!tm || !bview_.active()) return;
    const uint32_t w = targets_.width, h = targets_.height;
    if (focus_selection_requested_) {
        focus_selection_requested_ = false;
        if (!story_controls_locked()) focus_selection(true);
    }
    // Tactical 360 smooth follow: recompute surviving unit center each frame; release automatically when none remain.
    if (bview_.camera().tactical360() && bview_.camera().following()) {
        if (follow_ids_.empty()) {
            bview_.camera().stop_follow();
        } else {
            std::vector<ui::FocusUnit> alive_units;
            alive_units.reserve(follow_ids_.size());
            for (const render::SnapshotObject& o : bview_.frame().objects) {
                if (!std::binary_search(follow_ids_.begin(), follow_ids_.end(), static_cast<uint32_t>(o.id))) continue;
                const float r = bview_.type_radius(o.type);
                alive_units.push_back({{o.position.x, o.position.y, o.position.z}, r > 1.0f ? r : 20.0f});
            }
            const ui::BoundingSphere sphere = ui::selection_bounding_sphere(alive_units);
            if (!sphere.valid()) {
                bview_.camera().stop_follow();
                follow_ids_.clear();
            } else {
                bview_.camera().update_follow_target(sphere.center);
            }
        }
    } else if (!follow_ids_.empty()) {
        follow_ids_.clear();
    }
    bview_.camera().set_scroll_locked(story_present_.scroll_locked() || story_present_.controls_locked());  // the story's SCROLL_LOCK reward
    if (!opt_.hidden || !opt_.smoke.empty()) bview_.camera().update(input_, ui_.bindings, dt_);
    if (!bview_.camera().following() && !follow_ids_.empty()) follow_ids_.clear();
    bview_.camera().bound_look_at(static_cast<float>(w) / static_cast<float>(std::max(1u, h)));  // #297 (0x2d0df0)
    const ui::CameraParams cp = bview_.camera_params(w, h);
    ui::OrderContext ctx;
    ctx.mode = bview_.space() ? ui::UiMode::Space : ui::UiMode::Land;
    ctx.local_player = local_player();
    ctx.view = ui::make_view(cp, w, h);
    ctx.trees = &tm->trees();  // const reads between ticks (P1 picking contract)
    ctx.pick_tests = world_pick_tests();  // precise model test, then the override sphere (HUD_GAPS §2.2)
    // #549: hostile by the battle's diplomacy (is_enemy), so a right click on an ally's object is no attack;
    // neutral (owner < 0) is not hostile.
    if (const int32_t me = local_player(); me >= 0)
        ctx.hostile = [this, me](int32_t owner) { return owner >= 0 && owner != me && hostile(me, owner); };
    if (!bview_.space() && bview_.scene()) {
        const terrain::MapData* m = &bview_.scene()->map();
        ctx.ground_height = [m](float x, float y) { return m->terrain.sample_height(x, y); };
    }
    const objects::ObjectStore* st = &tm->primary();
    ctx.type_of = [st](uint32_t id) {
        const objects::ObjectHandle hh = st->find(static_cast<objects::ObjectId>(id));
        return st->exists(hh) ? static_cast<uint32_t>(st->type(hh)) : 0xFFFFFFFFu;
    };
    // #726 (0x29c040 [H]): a Not_Really_Selectable type is never selected by click, box or double click.
    ctx.not_really_selectable = [this, type_of = ctx.type_of](uint32_t id) {
        const uint32_t t = type_of(id);
        return t < ui_.hud_types.size() && ui_.hud_types[t].not_really_selectable;
    };
    // #1081 (selection add 0x2bd360 [H]): a member is selected with its whole TEAM container's squad.
    if (const sim::TacticalBattle* tb = session_->battle())
        ctx.squad = [tb, st](uint32_t id, std::vector<uint32_t>& members) {
            const sim::LiveBattleReadView rv(*tb);
            const objects::ObjectId c = rv.container_of(static_cast<objects::ObjectId>(id));
            if (c == objects::kNoObjectId) return;
            for (const objects::ObjectId m : rv.members_of(c))
                if (m > 0 && m != objects::kNoObjectId && st->exists(st->find(m))) members.push_back(static_cast<uint32_t>(m));
            if (!members.empty() && std::find(members.begin(), members.end(), id) == members.end()) members.push_back(id);
        };
    std::vector<commands::EventData> cmds;
    // story t13 (legacy docs/re/UI.md §4, flag 0x140a28c91): while a linked battle's P11 input block holds the world gets no mouse input -
    // no drop point, no targeted pick, no selection / orders. The HUD, the camera and the keys are not blocked.
    const bool world_blocked = linked_ui_.input_blocked();
    // Reinforcement drop (TacticalHud BeginReinforcement): the next world left click is the landing point (ground plane
    // z = 0, land: the terrain height there [port]); a right click cancels. The click is not an order.
    bool drop_click = false;
    auto world_click = [this] {  // this frame's click for a running pick (pick_mode.hpp)
        return game::pick_click(input_.button(ui::Button::Left).click, input_.button(ui::Button::Right).click,
                                input_.button(ui::Button::Right).in_double_press);
    };
    // Esc ends a reinforcement / bombing-run / beacon pick (the pause menu does not open then: app_frame.cpp).
    if (input_.key_pressed(ui::vk::kEscape) && routed_.keys_to_world) cancel_picks();
    // An entry that cannot be called any more (cap reached, retreat, controls locked) ends its pick.
    if (picks_.is(game::WorldPick::Reinforcement) && !reinforce_available(static_cast<objects::ObjectId>(picks_.reinforcement_unit())))
        picks_.end(game::WorldPick::Reinforcement);
    reinforce_blob_.reset();
    if (picks_.is(game::WorldPick::Reinforcement) && !world_blocked) {
        // ui3 t04 (TACTICAL_GAPS §4.2.1, the human preview 0x345c0): the drop point under the cursor (land: the terrain
        // height there, re-intersected as in the bombing pick) and the validity of a human Reinforce there
        // (TacticalBattle::reinforce_point_ok = the preview's tests: check radius, fog, movers block).
        const tactical::Ray ray = ui::pixel_ray(ctx.view, input_.mouse_x(), input_.mouse_y());
        ui::Vec3 p{};
        bool have = ui::ray_plane_z(ray, 0.0f, p);
        if (have && ctx.ground_height) {
            float gh = ctx.ground_height(p.x, p.y);
            for (int i = 0; i < 4 && have; ++i) {
                have = ui::ray_plane_z(ray, gh, p);
                if (have) gh = ctx.ground_height(p.x, p.y);
            }
            p.z = gh;
        }
        const sim::TacticalBattle* rb = battle();
        const uint32_t unit = picks_.reinforcement_unit();
        const auto key = static_cast<objects::ObjectId>(unit);
        const int32_t me_p = local_player();
        const bool valid = have && rb && rb->reinforce_point_ok(*tm, me_p, key, p.x, p.y);
        // The release after a right double press is swallowed (legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §1.1): it does not cancel.
        const game::PickClick click = world_click();
        drop_click = click != game::PickClick::None;
        const game::PickResult result = picks_.click(game::WorldPick::Reinforcement, click, valid);
        if (result == game::PickResult::Cancelled) {
            // the user's placement cancel (0x343e0, argument 1)
            audio_.faction_sfx("Reinforcements_Cancelled_SFXEvent");  // ledger: consumes Faction.Reinforcements_Cancelled_SFXEvent
        } else if (click == game::PickClick::Confirm) {
            if (result == game::PickResult::Confirmed) {
                // mcx4 t13 (0x36300): the drop click queues the reinforcement: the pending unit's type SFXEvent_Fleet_Move
                // when set, else the local faction's Reinforcements_Enroute_SFXEvent; 2D.
                std::string_view moved;
                for (const sim::TacticalBattle::Reserve& r : rb->reserves(me_p))
                    if (r.galactic_id == key && r.type < data_.types.size()) {
                        moved = data_.types.get_string(static_cast<objects::TypeIndex>(r.type), "SFXEvent_Fleet_Move");
                        break;
                    }
                if (!moved.empty()) audio_.ui(moved);
                else audio_.faction_sfx("Reinforcements_Enroute_SFXEvent");  // ledger: consumes Faction.Reinforcements_Enroute_SFXEvent
                cmds.push_back(ui::reinforce_event(unit, {p.x, p.y, p.z}));
                ++reinforce_drops_;
            } else if (have) {  // [port] an invalid point: the GUI negative SFX, the pick stays on (as the bombing run)
                audio_.negative_feedback();
                ++reinforce_invalid_clicks_;
            }
        }
        // [port] land preview: the faction's Reinforcements_Shadow_Blob_Material_Name blob over the drop formation box, #731
        // coloured ReinforcementOverlayGoodColor when valid, else ReinforcementOverlayBadColor (0x345c0 [H], scale / 255 [M];
        // space shows the reinforcement fog overlay instead).
        const galactic::GalacticSim* g = galaxy();
        if (picks_.is(game::WorldPick::Reinforcement) && have && rb && !bview_.space() && g && me_p >= 0 && static_cast<size_t>(me_p) < g->players().size()) {
            const uint32_t fi = g->players()[static_cast<size_t>(me_p)].faction;
            uint32_t type = 0;
            for (const sim::TacticalBattle::Reserve& r : rb->reserves(me_p))
                if (r.galactic_id == key) type = r.type;
            const sim::LandDropLayout lay = sim::land_drop_layout(rb->land_drop_shape(type), p.x, p.y, rb->player_drop_yaw(me_p));
            const std::string mat = fi < g->rules().factions.size()
                                        ? std::string(ascii_trim(g->rules().factions[fi].xml_text("Reinforcements_Shadow_Blob_Material_Name")))
                                        : std::string();
            if (!mat.empty() && lay.ok) {
                render::JamBlob blob;
                blob.center = {p.x, p.y, p.z};
                blob.half_size = std::max(lay.half_x, lay.half_y);
                blob.material = mat;
                const ui::Rgba8 c = valid ? hud_consts_.reinforcement_overlay_good : hud_consts_.reinforcement_overlay_bad;
                blob.color[0] = c.r / 255.0f;
                blob.color[1] = c.g / 255.0f;
                blob.color[2] = c.b / 255.0f;
                blob.color[3] = c.a / 255.0f;
                reinforce_blob_ = std::move(blob);
            }
        }
    }
    // ui3 t03 [port]: the place-beacon pick - the next world left click puts the Default_Beacon_Placement radar event there
    // (BeaconPlaceDelay between two beacons); a right click cancels.
    if (picks_.is(game::WorldPick::Beacon) && !world_blocked && !drop_click) {
        const game::PickClick click = world_click();
        ui::Vec3 p{};
        const bool have = click == game::PickClick::Confirm &&
                          ui::ray_plane_z(ui::pixel_ray(ctx.view, input_.mouse_x(), input_.mouse_y()), 0.0f, p);
        if (picks_.click(game::WorldPick::Beacon, click, have) == game::PickResult::Confirmed) {
            radar_events_.add(radar_settings_, "Default_Beacon_Placement", p.x, p.y);
            beacon_last_s_ = now_s_;
            ++beacons_placed_;
        }
        drop_click = click != game::PickClick::None;
    }
    // cu9g t03 (HUD_GAPS §9.4 - §9.6): land bombing-run targeting. Not ready any more: ends silently. While on: the blob under
    // the cursor (green valid / red invalid), left-up on a valid point sends command 28 + the Incoming SFX and ends, on an
    // invalid one the GUI negative SFX and targeting stays on; right-up cancels (and still reaches the world as an order).
    // The left click is consumed either way and the drag-select box does not start (orders_ is skipped while on).
    // #717 the orbital-bombardment pick works the same way (0x2f6c30 / 0x30c3b0 [H]): its own validity (0x528a70), command
    // 54, the bombarding ship type's SFXEvent_Bombard_Incoming (0x5295f0, only from this click), its blob style
    // (bombardment_style) and SFXEvent_Bombard_Cancelled.
    bool bombing_click = false;
    bombing_blob_.reset();
    if (picks_.is(game::WorldPick::BombingRun) && (bview_.space() || !bombing_run_ready())) bombing_end(false);
    // retail keeps +0x2ae6 until a click or a cancel; [port] the pick ends silently once the switch is gone (space, no record).
    if (picks_.is(game::WorldPick::Bombardment) && (bview_.space() || !bombard_shown())) bombard_end(false);
    const bool bombard = picks_.is(game::WorldPick::Bombardment);
    if ((picks_.is(game::WorldPick::BombingRun) || bombard) && !world_blocked) {
        const sim::TacticalBattle* tb = battle();
        ui::Vec3 gp{};
        bool have = false;
        if (tb && ctx.ground_height) {
            const tactical::Ray ray = ui::pixel_ray(ctx.view, input_.mouse_x(), input_.mouse_y());
            float gh = 0.0f;
            for (int i = 0; i < 4; ++i) {  // the terrain is not flat: re-intersect at the height found
                have = ui::ray_plane_z(ray, gh, gp);
                if (!have) break;
                gh = ctx.ground_height(gp.x, gp.y);
            }
            if (have) gp.z = gh;
        }
        const int32_t me_player = local_player();
        const bool valid = have && (bombard ? tb->bombardment_target_valid(me_player, {gp.x, gp.y, gp.z})
                                            : tb->bombing_run_target_valid(me_player, {gp.x, gp.y, gp.z}));
        const game::WorldPick pick = bombard ? game::WorldPick::Bombardment : game::WorldPick::BombingRun;
        const game::PickClick click = world_click();
        const game::PickResult r = picks_.click(pick, click, valid);
        if (r == game::PickResult::Cancelled) {
            strike_cancelled(bombard);
            ++bombing_cancels_;
        } else if (click == game::PickClick::Confirm) {
            bombing_click = true;
            if (r == game::PickResult::Confirmed) {
                commands::EventData ev(bombard ? commands::EventType::PlanetaryBombard : commands::EventType::BombingRun);
                ev.set_f("x", gp.x).set_f("y", gp.y).set_f("z", gp.z);
                cmds.push_back(std::move(ev));
                ++bombing_commands_;
                if (bombard) {
                    if (const objects::TypeIndex ship = tb->bombardment_ship_type(me_player); ship != objects::kNone)
                        audio_.ui(data_.types.get_string(ship, "SFXEvent_Bombard_Incoming"));
                } else {
                    if (const objects::TypeIndex bt = tb->bombing_run_bomber_type(me_player); bt != objects::kNone)
                        audio_.ui(data_.types.get_string(bt, "SFXEvent_Bomb_Run_Incoming"));
                }
                bombing_blob_.reset();
            } else if (have) {
                audio_.negative_feedback();
                ++bombing_invalid_clicks_;
            }
        }
        const galactic::GalacticSim* g = galaxy();
        if (picks_.is(pick) && have && g && me_player >= 0 && static_cast<size_t>(me_player) < g->players().size()) {
            const uint32_t fi = g->players()[static_cast<size_t>(me_player)].faction;
            if (fi < g->rules().factions.size()) {
                const BombingRunStyle style = bombard ? bombardment_style(g->rules().factions[fi]) : bombing_run_style(g->rules().factions[fi]);
                if (!style.blob_material.empty()) {
                    render::JamBlob b;
                    b.center = {gp.x, gp.y, gp.z};
                    b.half_size = 0.5f * style.blob_size;  // Bombing_Run_Blob_Size is the full side (DECORATIONS §3.2)
                    b.material = style.blob_material;
                    b.color[0] = valid ? 0.0f : 1.0f;  // [M] green valid, red invalid (HUD_GAPS §9.5; probe item 2)
                    b.color[1] = valid ? 1.0f : 0.0f;
                    b.color[2] = 0.0f;
                    b.color[3] = 1.0f;
                    bombing_blob_ = std::move(b);
                }
            }
        }
    }
    // ui1 t04 [port]: while the space special weapon is aimed, a left click on an enemy object sends
    // command 25 (weapon, target object) and ends the aim; a right click cancels. Orders and the drag box wait while it is
    // on, as for the bombing run. #431 (docs/re/SPACE_SPECIAL_WEAPON_UI.md): a click on an invalid target does nothing - no
    // command, no sound - and the aim stays [M].
    bool sw_click = false;
    if (picks_.is(game::WorldPick::SpecialWeapon)) {
        int32_t icon = -1;
        float ready = 0.0f;
        const objects::ObjectId aimed = space_weapon(icon, ready);
        if (!bview_.space() || aimed != picks_.special_weapon() || ready < 1.0f) picks_.end(game::WorldPick::SpecialWeapon);  // not ready any more: silent
    }
    if (picks_.is(game::WorldPick::SpecialWeapon) && !world_blocked) {
        const sim::TacticalBattle* tb = battle();
        const objects::ObjectId weapon = picks_.special_weapon();
        const game::PickClick click =
            game::pick_click(input_.button(ui::Button::Left).click && tb, input_.button(ui::Button::Right).click,
                             input_.button(ui::Button::Right).in_double_press);
        bool valid = false;
        uint32_t target = commands::kNoObject;
        if (click == game::PickClick::Confirm) {
            sw_click = true;
            tactical::QueryContext qc;
            const auto hit = ui::pick_world(tm->trees().all(), ctx.view, ui::pixel_ray(ctx.view, input_.mouse_x(), input_.mouse_y()),
                                            tactical::kSkipDead, qc, ctx.pick_tests);
            // #460 (0x491f80 / 0x386220 [H]): the click takes a valid special-weapon target only (sw_can_target).
            valid = hit && tb->sw_can_target(*tm, weapon, static_cast<objects::ObjectId>(hit->id));
            if (valid) target = hit->id;
        }
        if (picks_.click(game::WorldPick::SpecialWeapon, click, valid) == game::PickResult::Confirmed) {
            commands::EventData ev(commands::EventType::SpecialWeaponFire);
            ev.set("weapon", static_cast<uint32_t>(weapon)).set("player", static_cast<uint32_t>(local_player())).set("at_position", 0u).set("target", target);
            cmds.push_back(std::move(ev));
        }
    }
    // Int-final / #727: the space reinforcement overlay (R5 fog palette 3, space_reinforce_overlay_now).
    bview_.set_space_reinforcement_overlay(bview_.space() && space_reinforce_overlay_now());
    // Targeted-ability pick (TargetingController, before the order translator: a frame whose click it used is not an
    // order). The click becomes the ability command through the command stream (legacy docs/re/UI.md §4.1; cmds -> route_commands).
    bool targeted = false;
    ability_rings_.clear();
#ifdef ALAMO_UI_HAVE_ABILITIES
    // #1280 (docs/re/ABILITY_RANGE_RINGS.md): while a land ring ability is aimed, the local faction's range ring round the
    // first user [port: retail passes the selection; the record is its first unit's] and the area ring at the ground
    // point under the cursor, from that user's Unit_Ability record (0x397d90: Effective_Radius, Area_Effect_Decal_Distance).
    if (const sim::TacticalBattle* rb = battle(); rb && tm && !bview_.space() && picks_.is(game::WorldPick::Ability) &&
                                                  game::ability_shows_rings(picks_.ability().ability_type()) &&
                                                  !picks_.ability().users().empty()) {
        const galactic::GalacticSim* g = galaxy();
        const int32_t me = local_player();
        const tactical::abilities::AbilitySystem* as = sim::LiveBattleReadView(*rb).ability_system();
        const uint32_t user = picks_.ability().users().front();
        const objects::ObjectHandle uh = tm->primary().find(static_cast<objects::ObjectId>(user));
        const tactical::abilities::UnitAbilityRecord* rec =
            as ? as->record(static_cast<tactical::abilities::ObjectId>(user), picks_.ability().ability_type()) : nullptr;
        if (g && me >= 0 && static_cast<size_t>(me) < g->players().size() && rec && tm->primary().alive(uh)) {
            const uint32_t fi = g->players()[static_cast<size_t>(me)].faction;
            if (fi < g->rules().factions.size()) {
                ui::Vec3 gp{};
                bool have = false;
                if (ctx.ground_height) {
                    const tactical::Ray ray = ui::pixel_ray(ctx.view, input_.mouse_x(), input_.mouse_y());
                    float gh = 0.0f;
                    for (int i = 0; i < 4; ++i) {  // the terrain is not flat: re-intersect at the height found
                        have = ui::ray_plane_z(ray, gh, gp);
                        if (!have) break;
                        gh = ctx.ground_height(gp.x, gp.y);
                    }
                    if (have) gp.z = gh;
                }
                const auto up = tm->primary().position(uh);
                for (const game::AbilityRing& r : game::ability_rings(game::ability_ring_style(g->rules().factions[fi]),
                                                                      rec->effective_radius, rec->area_effect_decal_distance,
                                                                      {up.x, up.y, up.z}, have, gp)) {
                    render::JamBlob b;
                    b.center = {r.center.x, r.center.y, r.center.z};
                    b.half_size = r.half_size;
                    b.material = r.material;
                    b.color[0] = static_cast<float>(r.color.r) / 255.0f;
                    b.color[1] = static_cast<float>(r.color.g) / 255.0f;
                    b.color[2] = static_cast<float>(r.color.b) / 255.0f;
                    b.color[3] = static_cast<float>(r.color.a) / 255.0f;
                    ability_rings_.push_back(std::move(b));
                }
            }
        }
    }
#endif
    if (!drop_click && !world_blocked && picks_.is(game::WorldPick::Ability)) {
        std::vector<ui::UiOrder> picks;
        targeted = picks_.update_ability(target_input_, ui_.bindings, ctx, picks);
        for (ui::UiOrder& o : picks) {
            o.event.set_queued(o.queued);
            cmds.push_back(std::move(o.event));
        }
    }
    // #477 / #296 (TACTICAL_COMMANDBAR_COMPONENTS.md "The right click"): hover actions 10 (sell) and 11 (ability palette)
    // act on the right button (0x30fc0 code 4 = WM_RBUTTONUP in the default scheme, 0x41f70 cases 9 / 10 [H]); a left
    // click on them selects. A world right click on an own object with a sell offer opens the tactical_sell button; one on
    // an own unit that is already selected and has an ability (0x2ad280 -> 0x398470) opens the ability palette there. Either
    // is not an order. [port] any other world click closes the sell button; the palette closes itself (TacticalHud).
    // #1291 slice 1 (the #1291 RE comment): the land setup-phase drag. While the fog setup phase runs, the input router 0x30fc0
    // reroutes the left button [H]: a press on an own unit with a locomotor picks it up (0x3bd630: owner == local, LOCOMOTOR);
    // the mouse moves it by the ground offset since the pick-up (0x3c1400 grab anchor); the release drops it (0x3bec30) with
    // command 31 when the point is not fogged on the owner's grid (0x3bd840 -> 0x4c0e00). [port] the group is the one unit
    // (the signal 0x1d setup groups are not modelled), the unit keeps its facing. #1291 slice 2: the drop spot must
    // also be clear of other objects' footprints (TacticalBattle::setup_drop_clear, 0x3b6170 step 3).
    bool setup_drag_held = false;
    {
        const sim::TacticalBattle* sb = battle();
        const bool setup = sb && tm && !bview_.space() && sb->fog_setup_phase() && sb->fog() && !world_blocked &&
                           !picks_.holds_orders() && !drop_click && !targeted;
        if (!setup) setup_drag_.reset();
        auto ground = [&](float& gx, float& gy) {
            const tactical::Ray ray = ui::pixel_ray(ctx.view, input_.mouse_x(), input_.mouse_y());
            ui::Vec3 p{};
            bool have = ui::ray_plane_z(ray, 0.0f, p);
            if (have && ctx.ground_height) {
                float gh = ctx.ground_height(p.x, p.y);
                for (int i = 0; i < 4 && have; ++i) {  // the terrain is not flat: re-intersect at the height found
                    have = ui::ray_plane_z(ray, gh, p);
                    if (have) gh = ctx.ground_height(p.x, p.y);
                }
            }
            gx = p.x;
            gy = p.y;
            return have;
        };
        const ui::ButtonState& lb = input_.button(ui::Button::Left);
        const int32_t me = local_player();
        if (setup && lb.pressed && !setup_drag_ && me >= 0 &&
            routed_.owner[static_cast<size_t>(ui::Button::Left)] != ui::PointerTarget::Hud) {
            tactical::QueryContext qc;
            const auto hit = ui::pick_world(tm->trees().all(), ctx.view, ui::pixel_ray(ctx.view, input_.mouse_x(), input_.mouse_y()),
                                            tactical::kSkipDead, qc, ctx.pick_tests);
            const objects::ObjectStore& ps = tm->primary();
            const objects::ObjectHandle ph = hit ? ps.find(static_cast<objects::ObjectId>(hit->id)) : objects::ObjectHandle{};
            float gx = 0, gy = 0;
            if (hit && ps.alive(ph) && ps.owner(ph) == me && sim::LiveBattleReadView(*sb).has_movement(static_cast<objects::ObjectId>(hit->id)) &&
                ground(gx, gy)) {
                game::SetupDrag d;
                d.unit = static_cast<uint32_t>(hit->id);
                d.grab_x = gx;
                d.grab_y = gy;
                const auto up = ps.position(ph);
                d.start_x = up.x;
                d.start_y = up.y;
                d.start_z = up.z;
                const auto f = ps.facing(ph);
                d.facing_deg = game::facing_degrees(f.x, f.y);
                setup_drag_ = d;
            }
        }
        if (setup_drag_) {
            setup_drag_held = true;
            const objects::ObjectHandle dh = tm->primary().find(static_cast<objects::ObjectId>(setup_drag_->unit));
            float gx = 0, gy = 0;
            if (!tm->primary().alive(dh)) {
                setup_drag_.reset();  // signal 0x10: the dragged object is gone, the drag ends
            } else if (ground(gx, gy)) {
                const game::SetupDragPoint p = game::setup_drag_point(*setup_drag_, gx, gy);
                // #1291 slice 2: 0x3bd840 also ANDs the formation layout's bits (0x3b6170 step 3, the overlap with other objects)
                setup_drag_valid_ = game::setup_drag_valid(sb->fog()->grid(me), p.x, p.y) &&
                                    sb->setup_drop_clear(*tm, static_cast<objects::ObjectId>(setup_drag_->unit), p.x, p.y);
                if (lb.released) {
                    if (setup_drag_valid_) {
                        cmds.push_back(game::setup_move_event(setup_drag_->unit, p, setup_drag_->facing_deg));
                    }
                    setup_drag_.reset();
                }
            } else if (lb.released) {
                setup_drag_.reset();
            }
            if (setup_drag_ && !lb.down) setup_drag_.reset();
        }
        // #1281 the invalid-drag tint (0x3bd840 / 0x3bded0; 0x3bf660 clears it at the drag's end) [port: on the unit where
        // it stands, as the drag has no preview]
        const game::SetupTintStep ts = game::setup_drag_tint(setup_tinted_, setup_drag_ ? setup_drag_->unit : 0u, setup_drag_valid_);
        if (ts.clear) bview_.clear_light_pulse(ts.clear);
        if (ts.start) {
            render::LightPulse p;
            p.type = 1;  // Color_Flash
            p.c1[0] = hud_consts_.setup_invalid_drag_color.r / 255.0f;
            p.c1[1] = hud_consts_.setup_invalid_drag_color.g / 255.0f;
            p.c1[2] = hud_consts_.setup_invalid_drag_color.b / 255.0f;
            p.duration = game::kSetupTintDuration;
            bview_.set_light_pulse(ts.start, p, now_s_);
        }
        setup_tinted_ = ts.tinted;
    }
    bool order_input = !drop_click && !targeted && !world_blocked && !bombing_click && !sw_click && !picks_.holds_orders() &&
                       !setup_drag_held;
    if (order_input && (input_.button(ui::Button::Left).click || input_.button(ui::Button::Right).click)) {
        sell_object_ = 0;
        const sim::TacticalBattle* sb = battle();
        if (input_.button(ui::Button::Right).click && sb && local_player() >= 0) {
            tactical::QueryContext qc;
            const auto hit = ui::pick_world(tm->trees().all(), ctx.view, ui::pixel_ray(ctx.view, input_.mouse_x(), input_.mouse_y()),
                                            tactical::kSkipDead, qc, ctx.pick_tests);
            const auto me = static_cast<uint8_t>(local_player());
            if (hit && sb->sell_refund(tm->primary(), me, static_cast<objects::ObjectId>(hit->id))) {
                sell_object_ = static_cast<uint32_t>(hit->id);
                order_input = false;
            }
#ifdef ALAMO_UI_HAVE_ABILITIES
            const std::vector<uint32_t> sel = orders_.selection();
            const tactical::abilities::AbilitySystem* as = sim::LiveBattleReadView(*sb).ability_system();
            if (hit && order_input && as && std::find(sel.begin(), sel.end(), static_cast<uint32_t>(hit->id)) != sel.end()) {
                const objects::ObjectHandle ph = tm->primary().find(static_cast<objects::ObjectId>(hit->id));
                ui::SelectedGroup g;
                g.ids = {static_cast<uint32_t>(hit->id)};
                std::vector<ui::HudAbility> abilities;
                if (tm->primary().alive(ph) && tm->primary().owner(ph) == local_player())
                    ui::abilities_from_s9(*as, g, static_cast<uint32_t>(sb->frame()), abilities);
                if (!abilities.empty()) {
                    palette_unit_ = static_cast<uint32_t>(hit->id);
                    palette_px_ = {static_cast<float>(input_.mouse_x()), static_cast<float>(input_.mouse_y())};
                    order_input = false;
                }
            }
#endif
        }
    }
    if (order_input) orders_.update(input_, ui_.bindings, ctx);
    // [port: Gabriel, #179] fleet groups: the slots the aimed ground move would give the selection's locked groups.
    fleet_goals_.clear();
    if (const sim::TacticalBattle* fb = battle(); fb && session_ && session_->spec().fleet_groups && fb->fleet_groups_enabled())
        if (const std::optional<ui::MoveAim> aim = orders_.move_aim(input_, ctx)) {
            std::vector<objects::ObjectId> sel;
            for (const uint32_t id : orders_.selection()) sel.push_back(static_cast<objects::ObjectId>(id));
            const float facing = aim->has_facing ? aim->facing_deg : tactical::movement::kNoFacing;
            for (const sim::FleetGroups::LockedMove& m :
                 fb->fleet_move_preview(*tm, static_cast<uint8_t>(local_player()), sel, aim->anchor.x, aim->anchor.y, facing))
                for (const sim::FleetGroups::MemberGoal& g : m.goals)
                    fleet_goals_.push_back(ui::HudFleetGoal{static_cast<uint32_t>(g.id), g.goal.x, g.goal.y});
        }
    // Orders carry their queued flag (shift: queueable actions) into the command stream; voice per command (UiOrder::voice).
    std::vector<uint8_t> voice(cmds.size(), 1);
    for (ui::UiOrder& o : orders_.take_orders()) {
        o.event.set_queued(o.queued);
        cmds.push_back(std::move(o.event));
        voice.push_back(o.voice ? 1 : 0);
    }
    for (const ui::MoveAck& a : orders_.take_move_acks()) move_ack(a);  // legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §2.3
    if (!drop_click && reticle_orders(ctx, cmds)) voice.assign(cmds.size(), 1);  // HUD_GAPS §1.6 (orders rewritten)
    if (hud_hit_debug_) {
        const int32_t px = hud_hit_px_ >= 0 ? hud_hit_px_ : input_.mouse_x(), py = hud_hit_px_ >= 0 ? hud_hit_py_ : input_.mouse_y();
        hud_hit_dump("tactical", ui_.tactical_hud.hit_test(px, py), px, py);
    }
    std::vector<ui::HotkeyEvent> hk;
    {  // [port] fleet groups: the lock hotkey locks unless every fleet group of the selection is locked already
        const sim::CampaignBattles* cb = session_ ? session_->battles() : nullptr;
        const sim::TacticalBattle* tb = cb ? cb->battle() : nullptr;
        const bool on = session_ && session_->spec().fleet_groups && tb && tb->fleet_groups_enabled();
        bool any = false, all_locked = true;
        if (on)
            for (const uint32_t id : orders_.selection())
                if (const sim::FleetGroup* g = sim::LiveBattleReadView(*tb).fleet_group_of(static_cast<objects::ObjectId>(id))) {
                    any = true;
                    all_locked = all_locked && g->locked;
                }
        hotkeys_.set_fleet_groups(on, any && all_locked);
    }
    hotkeys_.set_keys_swallowed(story_keys_swallowed());  // #1056: Lock_Controls eats the keys (0x44b3a0)
    hotkeys_.update(input_, ui_.hotkeys, orders_.selection(), now_s_, cmds, hk);
    // Camera hotkeys (P1): group / selection focus points from the battle snapshot; Centre / Home are the camera's own
    // (#47 t11: the box centre or origin, the home look-at saved at battle setup).
    const render::InterpolatedFrame& fr = bview_.frame();
    auto centroid = [&fr](const std::function<bool(const render::SnapshotObject&)>& want) -> std::optional<ui::Vec3> {
        double x = 0, y = 0;
        uint32_t n = 0;
        for (const render::SnapshotObject& o : fr.objects)
            if (want(o)) {
                x += o.position.x;
                y += o.position.y;
                ++n;
            }
        if (!n) return std::nullopt;
        return ui::Vec3{static_cast<float>(x / n), static_cast<float>(y / n), 0.0f};
    };
    ui::CameraFocus focus;
    const std::vector<uint32_t> sel = orders_.selection();
    const int32_t me = local_player();
    focus.selection = [&] { return centroid([&](const render::SnapshotObject& o) { return std::binary_search(sel.begin(), sel.end(), static_cast<uint32_t>(o.id)); }); };
    focus.space = bview_.space();
    // Control groups live in the sim (SimHost::control_group, assigned / recalled by ControlGroup commands): const read.
    const sim::SimHost& host = session_->host();
    focus.group = [&](int8_t g) -> std::optional<ui::Vec3> {
        if (g < 0 || g > 9) return std::nullopt;
        const std::vector<objects::ObjectId>& ids = host.control_group(static_cast<uint8_t>(me), static_cast<uint8_t>(g));
        return centroid([&ids](const render::SnapshotObject& o) { return std::binary_search(ids.begin(), ids.end(), o.id); });
    };
    // #462 (docs/re/TACTICAL_HOTKEYS.md slot 76 [H]): no Overview while the battle cam runs.
    if (cine_.cam.active()) {
        std::erase_if(hk, [](const ui::HotkeyEvent& e) { return e.slot == ui::hk::kTacticalOverview; });
        // #66 (docs/re/FRAME_EFFECTS.md): while the cam runs the mode update leaves the overview with the cross-fade
        // (0x3bad20 / 0x4d9110 -> 0x2ce9c0(cam, 1) [H]).
        if (bview_.camera().overview_level() > 0) bview_.camera().set_overview(0);
    }
    ui::apply_camera_hotkeys(hk, bview_.camera(), focus);
    // #430 (docs/re/TACTICAL_HOTKEYS.md, 0x2cbd00 [H]): the CameraTether key keeps the camera on the object that was
    // first in the selection at the press [M: what the camera does with the target]; the tether ends when it is gone.
    if (tether_id_ != 0) {
        const uint32_t id = tether_id_;
        if (const auto c = centroid([id](const render::SnapshotObject& o) { return static_cast<uint32_t>(o.id) == id; }))
            bview_.camera().set_look_at(*c);
        else
            tether_id_ = 0;
    }
    std::vector<ui::HudAction> acts;
    tactical_hotkeys(hk, cmds, acts);
    // [port: Gabriel, 2026-11-13] F2 / F3: the fighter / bomber wing (Shift adds to the selection, Ctrl centres only).
    constexpr uint32_t kVkF2 = 0x71, kVkF3 = 0x72;
    if (routed_.keys_to_world && !paused_)
        for (size_t wing = 0; wing < 2; ++wing)
            if (input_.key_pressed(wing == 0 ? kVkF2 : kVkF3)) select_wing(wing, input_.shift(), input_.ctrl());
    // legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §2.1: the attack-move (T), guard (G) and waypoint hotkeys arm the next move order's toggle.
    for (const ui::HotkeyEvent& e : hk) {
        if (e.slot == ui::hk::kAttackMove) orders_.toggle_move_toggle(ui::MoveToggle::AttackMove);  // #430: the keys flip
        else if (e.slot == ui::hk::kGuard) orders_.toggle_move_toggle(ui::MoveToggle::GuardMove);
        else if (e.slot == ui::hk::kWaypoint) orders_.toggle_move_toggle(ui::MoveToggle::Waypoint);
        else if (e.slot == ui::hk::kSuperWeapon && !bview_.space() && bombing_run_ready()) bombing_toggle();  // 0x63f00 case 0x16 (land)
        else if (e.slot == ui::hk::kSuperWeapon && bview_.space()) space_weapon_toggle(true);  // 0x63f00 case 0x16 (space)
        else if (e.slot == ui::hk::kDroidAdvisor) open_holocron(ui::InfoPage::DroidLog);  // capture C2 (no galaxy in a skirmish: nothing)
        else if (e.slot == ui::hk::kFleetCohesion) toggle_fleet_cohesion();  // [port] fleet cohesion (space battles)
    }
    story_forced_clicks();  // FORCE_CLICK_GUI
    const size_t cmds_before = cmds.size(), acts_before = acts.size();
    ui_.tactical_hud.update_input(routed_, input_.shift(), input_.ctrl(), now_s_, cmds, &acts);
    for (const ui::MoveAck& a : ui_.tactical_hud.take_move_acks()) move_ack(a);  // #847 the radar move's ping + particle
    for (size_t i = cmds_before; i < cmds.size(); ++i)  // #477: the sell click closes the button (no second sale)
        if (cmds[i].type() == commands::EventType::TacticalSell) sell_object_ = 0;
    {  // mcx4 t13 (MCX4_T13_RE_ANSWERS "Unit_Ability.SFXEvent_GUI_Unit_Ability_Activated family", 0x307190): the HUD
       // ability button's line, by the first user's record: a toggle click -> _Activated / _Deactivated, a targeted
       // ability -> _Activated when targeting starts.
        const sim::GameMode* tt = session_ ? session_->host().modes().top_tactical() : nullptr;
        const objects::ObjectStore* ab_store = tt ? &tt->primary() : nullptr;
        auto type_of = [&](uint32_t id) {
            const objects::ObjectHandle h = ab_store ? ab_store->find(static_cast<objects::ObjectId>(id)) : objects::ObjectHandle{};
            return ab_store && ab_store->alive(h) ? ab_store->type(h) : objects::kNone;
        };
        for (size_t i = cmds_before; i < cmds.size(); ++i)
            if (cmds[i].type() == commands::EventType::SetUnitAbilityMode && cmds[i].u("play_response") != 0)
                if (const std::vector<uint32_t> u = cmds[i].ids("units"); !u.empty())
                    audio_.ability_button_line(data_.types, type_of(u.front()), static_cast<uint8_t>(cmds[i].u("ability")), cmds[i].u("on") != 0);
        for (size_t i = acts_before; i < acts.size(); ++i)
            if (const auto* t = acts[i].as<ui::hud_act::BeginAbilityTargeting>(); t && !t->users.empty())
                audio_.ability_button_line(data_.types, type_of(t->users.front()), t->ability_type, true);
    }
    // L1/S4 wave 1 (tactical): STORY_CLICK_GUI to the tactical plot set - the galactic rule (left click on a component that
    // is not disabled, name = its CommandBarComponents name: b_reinforcement, b_special_weapon, ...) on the tactical HUD.
    story_ui_.set_battle(tactical_story());
    if (story_ui_.battle())
        for (const ui::HudPointerEvent& e : routed_.hud)
            if (e.kind == ui::HudPointerEvent::Kind::Click && e.button == ui::Button::Left && e.component >= 0 &&
                static_cast<size_t>(e.component) < ui_.components.size() &&
                ui_.tactical_hud.buttons().visual(static_cast<uint32_t>(e.component)) != ui::ButtonVisual::Disabled)
                story_ui_.click_gui(ui_.components[static_cast<size_t>(e.component)].name);
    if (hero_panel_.open()) hero_panel_.update_input(routed_, input_.shift(), input_.ctrl(), now_s_, &acts);
    handle_hud_actions(acts);
    queue_default_autofire(cmds);  // IDC_ABILITIES_DEFAULT_TO_AUTOFIRE
    voice.resize(cmds.size(), 1);
    route_commands(cmds, voice);
}

// legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §2.3 (`0x418b0`): the particle by priority attack > guard > double > normal (a double first kills
// the nearest live normal ack silently), scaled GUI_Move_Acknowledge_Scale_Land / _Space; the radar ping
// Default_Attack_Click / Default_Click, a double removing the playing Default_Click and playing Default_Double_Click.
// cu9g t03 (HUD_GAPS §9.2): the land HUD's `ready`: controls not locked and the local bombing run available.
bool App::bombing_run_ready() const {
    const sim::TacticalBattle* b = battle();
    return b && !story_controls_locked() && b->bombing_run_available(local_player());
}

// 0x2e7950 (cancel = 0): off -> on plays the bomber type's SFXEvent_Bomb_Run_Select_Target; on -> off plays the local faction's
// SFXEvent_Bombing_Run_Cancelled.
void App::bombing_toggle() {
    if (picks_.is(game::WorldPick::BombingRun)) {
        bombing_end(true);
        ++bombing_cancels_;
        return;
    }
    const sim::TacticalBattle* b = battle();
    if (!b) return;
    picks_.begin(game::WorldPick::BombingRun);  // one pick at a time: ends the running one silently
    if (const objects::TypeIndex bt = b->bombing_run_bomber_type(local_player()); bt != objects::kNone)
        audio_.ui(data_.types.get_string(bt, "SFXEvent_Bomb_Run_Select_Target"));
}

void App::bombing_end(bool cancel_sfx) {
    if (!picks_.end(game::WorldPick::BombingRun)) return;
    if (cancel_sfx) strike_cancelled(false);
    else bombing_blob_.reset();
}

// A strike pick's cancel (right click, Esc, its toggle): the blob goes, the local faction's SFXEvent_Bombing_Run_Cancelled
// (#717: SFXEvent_Bombard_Cancelled for the bombardment), 2D.
void App::strike_cancelled(bool bombard) {
    bombing_blob_.reset();
    audio_.faction_sfx(bombard ? "SFXEvent_Bombard_Cancelled" : "SFXEvent_Bombing_Run_Cancelled");
}

// #717 0x314360's `shown` (0x528a10): the local player's switch is on the command bar.
bool App::bombard_shown() const {
    const sim::TacticalBattle* b = battle();
    return b && b->bombardment_shown(local_player());
}

// #717 0x2e7bc0 (from_click = 0): off -> on plays 0x5296d0's line, the bombarding ship type's SFXEvent_Bomb_Run_Select_Target
// (retail reads +0x1360 there, not SFXEvent_Bombard_Select_Target, which no code reads; stock ships carry neither, so the
// pick starts silently); on -> off plays the local faction's SFXEvent_Bombard_Cancelled (faction +0x2050), 2D.
void App::bombard_toggle() {
    if (picks_.is(game::WorldPick::Bombardment)) {
        bombard_end(true);
        ++bombing_cancels_;
        return;
    }
    const sim::TacticalBattle* b = battle();
    if (!b) return;
    picks_.begin(game::WorldPick::Bombardment);  // one pick at a time: ends the running one silently
    if (const objects::TypeIndex st = b->bombardment_ship_type(local_player()); st != objects::kNone)
        audio_.ui(data_.types.get_string(st, "SFXEvent_Bomb_Run_Select_Target"));
}

// #718 0x2f4e90 [H]: the first press of the battle latches the switch (HUD +0x2040) and, when the switch's animation ends
// ([port] at once: the animation and its end callback 0x2f4f30 are not played), 0x2f4f30 takes the battle's first TSW;
// when it is the local player's, 0x42b8d0: the planet gate (0x42a720) failing plays the GUI negative SFX ([port] once,
// the original plays it in 0x42b8d0 and again in its caller); state 4 sends command 38 op 2 (Fire) and plays the type's
// TSW_SFXEvent_GUI_Bttton_Press, 2D; any other state the negative SFX. [port] retail's state 0 with a target found
// (0x42a330) sends op 1 instead; the port's TSW is in state 0 only before its first service and once spent, and its sim
// refuses op 1, so the press takes the refusal path there.
void App::tsw_press() {
    if (tsw_pressed_) return;
    tsw_pressed_ = true;
    const sim::TacticalBattle* b = battle();
    const sim::TacticalMode* tm = session_ ? session_->host().modes().top_tactical() : nullptr;
    if (!b || !tm) return;
    const objects::ObjectId tsw = sim::LiveBattleReadView(*b).first_tsw();
    if (tsw == objects::kNoObjectId) return;
    const objects::ObjectHandle h = tm->primary().find(tsw);
    if (!tm->primary().alive(h) || tm->primary().owner(h) != local_player()) return;
    if (!b->tsw_planet_ok() || b->tsw_state(tsw) != tactical::abilities::kTswReady) {
        audio_.negative_feedback();
        return;
    }
    commands::EventData ev(commands::EventType::TacticalSuperWeapon);
    ev.set("weapon", static_cast<uint32_t>(tsw)).set("op", 2);
    submit(std::move(ev), false);
    audio_.ui(data_.types.get_string(tm->primary().type(h), "TSW_SFXEvent_GUI_Bttton_Press"));
}

void App::bombard_end(bool cancel_sfx) {
    if (!picks_.end(game::WorldPick::Bombardment)) return;
    if (cancel_sfx) strike_cancelled(true);
    else bombing_blob_.reset();
}

void App::move_ack(const ui::MoveAck& a) {
    ++move_acks_;
    if (a.kill_nearest_move_ack() && bview_.kill_nearest_move_ack(a.point)) ++move_ack_kills_;
    const ui::AckEffect fx = a.effect();
    if (bview_.spawn_move_ack(ack_fx_[static_cast<size_t>(fx)], a.point, a.space ? ack_scale_space_ : ack_scale_land_,
                              fx == ui::AckEffect::Move))
        ++move_acks_drawn_;
    if (a.remove_click_radar()) {
        const std::string& click = ack_radar_[static_cast<size_t>(ui::AckRadar::Click)];
        std::vector<uint32_t> gone;
        for (const ui::RadarEvent& e : radar_events_.items())
            if (!e.marker && !click.empty() && ascii_iequals(e.type, click)) gone.push_back(e.id);  // #479: not the unnamed pings
        for (const uint32_t id : gone) radar_events_.remove(id);
    }
    const std::string& radar = ack_radar_[static_cast<size_t>(a.radar())];
    if (!radar.empty()) radar_events_.add(radar_settings_, radar, a.point.x, a.point.y);
}

ui::CameraTuning App::option_tuning(ui::CameraTuning t) const {
    if (!live_input()) return t;  // smoke / replay runs: the defaults (machine and profile independent)
    t.mode = camera_.tactical_camera_mode;
    t.chord_orbit = camera_.chord_orbit;
    t.scroll_speed_option = ui::scroll_speed_option_from_slider(gameplay_.scroll_speed);  // IDC_SCROLL_SPEED_SLIDER
    t.windowed = windowed();  // Options > Video > Windowed (edge scrolling, P1_CAMERA_INPUT)
    t.absolute_scrolling = gameplay_.absolute_scroll;
    t.right_button_scroll = gameplay_.right_button_scroll;
    // Under Current Controls retail Gameplay Options owns Both Mouse Buttons Rotate; under Tactical 360 Camera and Controls
    // owns LMB + RMB chord orbit cleanly so the two dialogs never conflict.
    t.both_buttons_rotate = t.mode == ui::TacticalCameraMode::Tactical360 ? false : gameplay_.both_buttons_rotate;
    t.alternate_mouse = gameplay_.alternate_mouse;  // #469: the camera half of IDC_ALTERNATE_MOUSE_CONTROLS
    return ui::mode_tuning(t);  // #1185: Classic Retail clamps the rotation
}

void App::apply_camera_tuning() {
    gview_.camera().set_tuning(option_tuning(gview_.camera().tuning()));
    if (bview_.active()) bview_.camera().set_tuning(option_tuning(bview_.camera().tuning()));
}
void App::apply_tooltip_config() {
    ency_cfg_.delay_tooltips = gameplay_.delay_tooltips;  // IDC_DELAY_TOOLTIPS -> Long_Encyclopedia_Delay
    ency_.set_config(ency_cfg_);
    // The same GameConstants delays (Tooltip_Delay, ...) for the component tooltips of both HUDs and the shell panels.
    ui_.galactic_hud.set_tooltip_config(ency_cfg_);
    ui_.tactical_hud.set_tooltip_config(ency_cfg_);
    for (ui::HudPanel* p : panels()) p->set_tooltip_config(ency_cfg_);
}
void App::run_pending_menu_action() {
    if (!pending_menu_) return;
    const ui::MenuAction a = *std::exchange(pending_menu_, std::nullopt);
    if (a.kind == ui::MenuAction::Kind::LoadGame && !screens_.message_dialog().empty()) screens_.close(screens_.message_dialog());
    pending_menu_now_ = true;
    handle_menu_actions({a});
    pending_menu_now_ = false;
}

void App::handle_menu_actions(const std::vector<ui::MenuAction>& acts) {
    using K = ui::MenuAction::Kind;
    for (const ui::MenuAction& a : acts) {
        std::printf("menu: %s %s %s\n", ui::menu_action_name(a.kind), a.campaign.c_str(), a.map.c_str());
        switch (a.kind) {
            case K::ShowCredits: show_credits(); break;  // ui1 t03
            case K::StartTutorial:  // a tutorial is a campaign of the tutorial set (CampaignSetInfo), started the same way
            case K::StartCampaign: {
                if (!pending_menu_now_) {  // #318 t03: the campaign dialog's progress bar shows for a frame first
                    pending_menu_ = a;
                    break;
                }
                SessionChoice c;  // built by make_session_spec (human conflicts ask Fight / Auto-resolve / Retreat)
                c.kind = GameKind::Campaign;
                c.campaign = a.campaign;
                c.faction = a.faction;
                c.difficulty = a.difficulty;
                c.game_options = game::CampaignOptionsPage::session_options(a.game_options);  // ui1 t06
                if (!start_session(make_session_spec(c, session_options()))) {
                    ctl_.notes.push_back("campaign " + a.campaign + " did not start");
                    open_main_menu();
                }
                break;
            }
            case K::StartSkirmish: {
                SessionChoice c;  // built by make_session_spec
                c.kind = GameKind::Skirmish;
                c.map = a.map;
                // an unnamed slot takes the data's default (game::default_skirmish_faction: Is_Playable factions in
                // FactionFiles.xml order), not a base-game name.
                c.skirmish.human_faction = a.factions.size() > 0 ? a.factions[0] : std::string{};
                c.skirmish.ai_faction = a.factions.size() > 1 ? a.factions[1] : std::string{};
                if (c.skirmish.human_faction.empty()) c.skirmish.human_faction = game::default_skirmish_faction(data_.rules, false);
                if (c.skirmish.ai_faction.empty() || ascii_iequals(c.skirmish.ai_faction, c.skirmish.human_faction))  // [port] the AI needs a hostile faction
                    c.skirmish.ai_faction = game::default_skirmish_faction(data_.rules, true, c.skirmish.human_faction);
                for (const int32_t col : a.colors) c.skirmish.colors.push_back(static_cast<uint8_t>(std::clamp(col, 0, 8)));
                // modc t47 (SKIRMISH_SETUP §2.8): the local slot's faction and colour open the next staging dialog (kept in
                // the options profile; retail's profile keeps both when the player changes them).
                if (!a.factions.empty() && !a.factions[0].empty()) skirmish_profile_.faction = a.factions[0];
                if (!a.colors.empty()) skirmish_profile_.colour = std::clamp(a.colors[0], 0, 8);
                save_game_options();
                // the opened slots 2.. (ui1 t07 staging rows, up to the map's 8 starts) are AI players with their
                // own faction ("" = the data's default AI faction), team and difficulty.
                for (size_t k = 2; k < a.factions.size() && k < 8; ++k) c.skirmish.extra_slots.push_back({a.factions[k], {}, {}});
                for (const int32_t t : a.teams) c.skirmish.teams.push_back(std::max(-1, t - 1));  // IDC_PLAYER_TEAM_n is 1-based
                for (const int32_t d : a.difficulties) c.skirmish.difficulties.push_back(std::clamp(d, 0, 2));
                c.skirmish.control_points = a.game_type == ui::kSkirmishGameControl;  // ccpgt t02
                // the AI slot's difficulty (TEXT_EASY / MEDIUM / HARD_AI_PLAYER) drives the AI players' difficulty.
                c.difficulty = a.difficulty;  // clamped by make_session_spec
                // the skirmish options dialog (never accepted: GameSession takes the MP_Default_* values).
                c.skirmish_options = game::SkirmishOptionsPage::battle_options(a.skirmish_options);  // ref6 t04
                open_buy_units(make_session_spec(c, session_options()));  // the skirmish starts from the buy-units screen
                break;
            }
            case K::ApplyCamera:  // [port: Gabriel] FOV settings + queue modifier
                // The tactical FOV replaces TacticalCameras.xml's only once the player moved it off the default.
                if (a.camera.tactical_fov_deg != camera_.tactical_fov_deg) tactical_fov_set_ = true;
                camera_ = a.camera;
                router_.reset();
                apply_camera_page();
                save_game_options();  // ui1 t02
                break;
            case K::KeybindingsChanged:  // the keyboard dialogs edited ui_.hotkeys; bindings follow, kept between runs
                sync_control_bindings(ui_.hotkeys, camera_, ui_.bindings);
                save_game_options();
                break;
            case K::ApplyGameplay: {  // HUD_GAPS §2.2: IDC_DELAY_TOOLTIPS -> Long_Encyclopedia_Delay
                const int32_t before = gameplay_.difficulty;
                gameplay_ = a.gameplay;
                // skm2 t01 (SKIRMISH_SETUP 1.1): the Accept sets every AI player's difficulty in the running game (a command;
                // retail 0xa0f30 -> 0x28d760 on every Accept). [port] only when the radio changed: the dialog fills it from the
                // saved preference, not from the game's difficulty (the retail fill 0x9f320 is not read), so an Accept that
                // leaves it alone must not reset per-slot or campaign difficulties.
                if (session_ && live_input() && gameplay_.difficulty != before) (void)session_->set_ai_difficulty(gameplay_.difficulty);
                apply_gameplay_page();
                save_game_options();
                break;
            }
            case K::SaveGame: save_game_as(a.save); break;          // N1 / t09
            case K::LoadGame:
                if (!pending_menu_now_) {
                    // #318 t03 (0x1400bc270 [H]): IDD_DIALOG_BOX_SMALL with TEXT_SAVELOAD_LOADING_MSG and no buttons, then
                    // the load on the next update; a galactic save shows nothing else, a battle save its load screen.
                    ui::MessageBoxSpec m;
                    m.tag = "loading";
                    m.small = true;
                    m.caption = txt("TEXT_SAVELOAD_LOADING_MSG", U"Loading...");
                    screens_.show_message(m);
                    pending_menu_ = a;
                    break;
                }
                load_saved_game(a.save);
                break;
            case K::DeleteSave: delete_saved_game(a.save); break;
            case K::ResumeGame: paused_ = false; break;
            case K::QuitToMainMenu:
                paused_ = false;
                end_session();
                flow_.on(ScreenEvent::MainMenu);
                open_main_menu();
                break;
            case K::ExitGame: flow_.on(ScreenEvent::Quit); break;
            case K::CheckMod: check_mod(a.mod); break;    // modc t08
            case K::LaunchMod: launch_mod(a.mod); break;
            case K::RunBenchmark: run_bench_menu(a.bench); break;  // #160
            case K::PreviewAudio: audio_.set_volumes(a.audio.master, a.audio.sfx, a.audio.speech, a.audio.music); break;
            case K::TestAudioSfx: audio_.options_sfx_test(); break;  // #62 t01: a released SFX volume slider
            case K::TestAudioSpeech: audio_.options_speech_test(); break;  // #62 t01: a released dialog volume slider
            case K::StopAudioTest: audio_.options_test_stop(); break;      // #62 t01: the audio dialog closed
            case K::TutorialSuggested:  // #452 (0xe9920 [H]): the profile's TutorialsPlayed becomes "-1", saved now
                tutorials_played_ = "-1";
                save_game_options();
                break;
            case K::ApplyAudio:  // the dialog opens with these and they are kept between runs
                audio_opts_ = a.audio;
                apply_audio_page();
                save_game_options();
                break;
            case K::ApplyVideo: {  // the chosen resolution resizes the window (the resize path recreates swapchain + targets)
                ++video_applies_;
                const bool window_changed = a.video.window_mode != window_mode_;  // UI5 t01
                window_mode_ = a.video.window_mode;
                vsync_mode_ = a.video.vsync_mode;
                set_present_mode(!a.video.vsync ? rhi::PresentMode::Immediate
                                 : vsync_mode_ == ui::VsyncMode::Mailbox ? rhi::PresentMode::Mailbox : rhi::PresentMode::Fifo);
                opt_.frame_cap = a.video.frame_cap;
                if (a.video.resolution >= 0 && static_cast<size_t>(a.video.resolution) < display_modes_.size()) {
                    // The list item is a full mode: the window size and the monitor's refresh rate (game_display.hpp).
                    const DisplayMode m = display_modes_[static_cast<size_t>(a.video.resolution)];
                    if (window_changed || m.width != win_.width() || m.height != win_.height() || (m.hz && m.hz != refresh_hz_))
                        apply_display(m);
                } else if (window_changed) {
                    apply_display(DisplayMode{win_.width(), win_.height(), refresh_hz_});
                }
                if (window_changed) apply_camera_tuning();
                if (const int32_t s = std::clamp(a.video.ui_scale, ui::kUiScaleMin, ui::kUiScaleMax); live_input() && s != ui_scale_) {
                    ui_scale_ = s;  // [port: Gabriel] UI Scale: the canvas is rebuilt now (the window size may not change)
                    resize_ui();
                    std::printf("video: UI scale %d %%\n", ui_scale_);
                }
                if (live_input() && a.video.widescreen != widescreen_) {  // [port: Gabriel 2026-12-08] stretched 4:3 frame or the window's shape
                    widescreen_ = a.video.widescreen;
                    rebuild_targets();
                    std::printf("video: %s\n", widescreen_ ? "widescreen (the window's shape)" : "4:3 frame stretched to the window");
                }
                update_display_rate(true);
                // t12: tried now, stored on the Yes answer of "keep these settings?" (or as the old mode on No / timeout).
                if (update_video_profile(video_profile_, a.video, display_modes_)) {
                    // t11 [M]: a quality level picked in the Detail Level list is a preset for the seven advanced detail options.
                    if (a.video.detail_picked) {
                        adv_video_ = detail_preset(adv_video_, video_profile_.detail);
                        video_profile_.advanced = adv_video_;
                    }
                    std::printf("video: anti-aliasing %s, upscaler %s (%s), detail level %d\n", aa_mode_name(video_profile_.anti_alias),
                                upscaler_name(video_profile_.upscaler), upscale_quality_name(video_profile_.upscale_quality),
                                video_profile_.detail);
                    print_upscaler_line();
                    save_video_options();
                }
                break;
            }
            case K::ApplyAdvancedVideo: {  // AO and render scale go into the next frame's RecordOptions; anisotropy latches next frame
                adv_video_ = a.advanced;
                gpu_.renderer.set_anisotropy(static_cast<uint32_t>(adv_video_.anisotropy));
                const VkExtent2D scene = render::render_scale_extent({targets_.width, targets_.height}, render_scale_value(adv_video_.render_scale));
                std::printf("video: ambient occlusion %s, anisotropy %dx requested, render scale %d%% (%ux%u of %ux%u)\n",
                            adv_video_.ambient_occlusion ? "on" : "off", adv_video_.anisotropy, adv_video_.render_scale, scene.width,
                            scene.height, targets_.width, targets_.height);
                video_profile_.advanced = adv_video_;
                sync_detail(video_profile_);  // t43: the Detail value follows
                save_video_options();
                break;
            }
            default: break;
        }
    }
}

// the intro line ended -> its command bar movie stops (the slot goes back to the advisor loop rules).
void App::intro_movie_speech_done(const std::string& event) {
    if (intro_movie_line_.empty() || !ascii_iequals(event, intro_movie_line_)) return;
    intro_movie_line_.clear();
    if (story_movie_ || !advisor_movie_.playing()) return;
    advisor_movie_.stop(audio_);
    gpu_.hud.clear_image_page(kAdvisorPage);
}

// #295 (docs/re/GALACTIC_HOME_KEY.md, HUD home action 0x3d2330 [H]): the galactic Home key centres the camera on the planet
// of the local faction's leader and selects it. The planet is found on the first press that finds one and cached until
// the next new game or load (HUD +0xf80), even when the leader moves. No planet: nothing happens, no sound, and the next
// press searches again.
void App::galactic_home() {
    const galactic::GalacticSim* g = galaxy();
    if (!g || screen() != Screen::Galactic) return;
    if (home_planet_ == 0) {
        const PlanetIndex pi = galactic::leader_planet(*g, local_player());
        if (pi != kInvalidPlanet && g->store().exists(g->planets()[pi].object))
            home_planet_ = static_cast<uint32_t>(g->store().id(g->planets()[pi].object));
    }
    const PlanetIndex pi = home_planet_ != 0 ? planet_index(*g, home_planet_) : kInvalidPlanet;
    if (pi == kInvalidPlanet) return;
    const Vec3 c = g->planets()[pi].position;
    gview_.camera().set_look_at({c.x, c.y, 0.0f});
    selected_planet_ = home_planet_;  // 0x3de570(hud, planet, 0)
}

// #731 the ground colour tints (ui::ground_tint_step; SurfaceFXBehavior step 0x5ee820 -> 0x5f0330 [H]): every unit whose
// type names SurfaceFX, each tick. Land only (the surface lookup is 0 in space).
void App::step_ground_tints(const sim::TacticalBattle& b) {
    if (bview_.space()) return;
    if (surface_fx_types_.size() != data_.types.size()) {
        surface_fx_types_.assign(data_.types.size(), 0);
        for (size_t t = 0; t < data_.types.size(); ++t)
            surface_fx_types_[t] = ascii_trim(data_.types.get_string(static_cast<objects::TypeIndex>(t), "SurfaceFX_Name")).empty() ? 0 : 1;
    }
    const auto tint_of = [this](ui::GroundTint t) -> const ui::Rgba8* {
        switch (t) {
            case ui::GroundTint::Good: return &hud_consts_.good_ground_tint;
            case ui::GroundTint::High: return &hud_consts_.high_ground_tint;
            case ui::GroundTint::Slow: return &hud_consts_.slow_ground_tint;
            case ui::GroundTint::Lava: return &hud_consts_.lava_ground_tint;
            case ui::GroundTint::Infantry: return &hud_consts_.infantry_ground_tint;
            default: return nullptr;
        }
    };
    const sim::LiveBattleReadView rv(b);
    for (const render::SnapshotObject& o : bview_.frame().objects) {
        if (o.type >= surface_fx_types_.size() || !surface_fx_types_[o.type] || (o.flags & render::kSnapDying)) continue;
        const auto id = static_cast<uint32_t>(o.id);
        const sim::BattleReadView::UnitHudStatus s = rv.unit_hud_status(static_cast<objects::ObjectId>(o.id));
        // the status icon's branch test (surface_status_icon): it changed the string, and on infantry ground it set one
        const bool set = !s.surface_icon_keep && (s.surface == 16 ? !s.surface_icon.empty() : ui::ground_tint_of(s.surface) != ui::GroundTint::None);
        const auto it = tint_surface_.try_emplace(id, 0u).first;
        const ui::GroundTintAction a = ui::ground_tint_step(it->second, s.surface, set, bview_.light_pulse_type(id, now_s_));
        it->second = s.surface;
        if (a.clear) bview_.clear_light_pulse(id);
        if (const ui::Rgba8* c = tint_of(a.start)) {
            render::LightPulse p;
            p.type = 5;  // Continuous_Smooth_Pulse, 1.0 s (0x5f0330)
            p.c1[0] = c->r / 255.0f;
            p.c1[1] = c->g / 255.0f;
            p.c1[2] = c->b / 255.0f;
            p.duration = 1.0f;
            bview_.set_light_pulse(id, p, now_s_);
        }
    }
}

// [port] which upscaler runs for the picked Upscaler / Upscaler Quality, or why TAA is drawn instead (#107 / #108: also
// printed at the end of a --smoke run, so a scripted run records it). Nothing when no upscaler is picked.
void App::print_upscaler_line() {
    if (fsr_quality(video_profile_.upscaler, video_profile_.upscale_quality)) {
        const bool fsr_ok = gpu_.renderer.fsr_supported();
        std::printf("video: FSR %s%s\n", fsr_ok ? "" : "unavailable, TAA instead: ", gpu_.renderer.upscaler_status().c_str());
    } else if (xess_quality(video_profile_.upscaler, video_profile_.upscale_quality)) {
        const bool xess_ok = gpu_.renderer.xess_supported();
        std::printf("video: XeSS %s%s\n", xess_ok ? "" : "unavailable, TAA instead: ",
                    gpu_.renderer.upscaler_status(render::Upscaler::Xess).c_str());
    }
}

}  // namespace alamo_game_app
