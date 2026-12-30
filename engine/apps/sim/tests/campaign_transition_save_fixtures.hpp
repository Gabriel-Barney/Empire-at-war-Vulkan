// #1937 (19a.3) / #1938 (19b): Synthetic campaign transition save/continue fixtures for alamo_sim_save_continue_tests.
// Exercises save & continue BEFORE and AFTER every major campaign transition, comparing uninterrupted play against
// save/continue for:
//   * ordered story notifications (galactic + tactical fired events & flags),
//   * admitted command bytes (every tick's drained CommandBatch serialized payload bytes),
//   * per-tick CRCs (every registered system + combined + parity),
//   * chunk-by-chunk resave parity (#943) & zero story Lua runs during load (#954),
//   * final outcomes (battles fought, winners, planet owners/corruption, linked presentation/skip flags,
//     galactic::victory_outcome +1 / -1, and clean teardown with 0 leaked Lua VMs).
#pragma once

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/commands/port_subtypes.hpp"
#include "alamo/commands/recording.hpp"
#include "alamo/core/bytes.hpp"
#include "alamo/core/save_compare.hpp"
#include "alamo/core/save_file.hpp"
#include "alamo/galactic/victory.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/sim/campaign_missions.hpp"
#include "alamo/sim/story_session.hpp"

namespace campaign_save_fixtures {

using namespace alamo;
using namespace alamo::sim;
using ::alamo::test::g_fail;
using ::alamo::test::write_file;

inline commands::EventData make_story_ui_cmd(const StoryUiNotification& n) {
    ByteWriter w;
    const uint8_t kind = static_cast<uint8_t>(n.kind) | (n.tactical ? 0x80u : 0u);
    w.u8(kind).u32(static_cast<uint32_t>(n.object));
    const size_t len = std::min<size_t>(n.name.size(), 255u);
    w.raw(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(n.name.data()), len));
    return commands::ev::port_extension(commands::port_subtype::kStoryUi, std::span<const uint8_t>(w.bytes()));
}

inline bool parse_story_ui_cmd(const commands::EventData& ev, StoryUiNotification& n) {
    if (ev.type() != commands::EventType::PortExtension) return false;
    if (ev.u("subtype") != commands::port_subtype::kStoryUi) return false;
    const std::span<const uint8_t> payload = ev.bytes_view("data");
    if (payload.size() < 5) return false;
    ByteReader r(payload);
    const uint8_t raw_kind = r.u8();
    const uint8_t base_kind = raw_kind & 0x7Fu;
    if (base_kind >= static_cast<uint8_t>(StoryUiEvent::Count)) return false;
    n.kind = static_cast<StoryUiEvent>(base_kind);
    n.tactical = (raw_kind & 0x80u) != 0;
    n.object = static_cast<int32_t>(r.u32());
    const size_t rem = payload.size() - 5;
    n.name.assign(reinterpret_cast<const char*>(payload.data() + 5), rem);
    return true;
}

struct TickCrc {
    uint64_t tick = 0;
    uint64_t combined = 0;
    uint32_t parity = 0;
    std::map<std::string, uint64_t> systems;
    friend bool operator==(const TickCrc&, const TickCrc&) = default;
};

struct AdmittedCommandBytes {
    uint64_t tick = 0;
    uint16_t player = 0;
    uint16_t type = 0;
    std::vector<uint8_t> bytes;
    friend bool operator==(const AdmittedCommandBytes&, const AdmittedCommandBytes&) = default;
};

struct OrderedStoryNotice {
    uint32_t frame = 0;
    bool tactical = false;
    std::string plot;
    std::string event_name;
    std::string event_type;
    std::string reward_type;
    friend bool operator==(const OrderedStoryNotice&, const OrderedStoryNotice&) = default;
};

struct TransitionOutcome {
    uint64_t final_frame = 0;
    uint32_t battles_fought = 0;
    std::vector<int32_t> planet_owners;
    std::vector<int8_t> planet_corruptions;
    int32_t victory_p0 = 0;
    int32_t victory_p1 = 0;
    bool linked_skipped_dialog = false;
    bool linked_pres_a = false;
    bool linked_pres_b = false;
    std::map<std::string, int64_t> flags;
    friend bool operator==(const TransitionOutcome&, const TransitionOutcome&) = default;
};

enum class CampaignKind : uint8_t {
    BattleVoteAutoResolve = 0,
    BattleVoteFightSpace,
    BattleVoteFightLand,
    LinkedBattleP13,
    ScriptedWaits,
    CorruptionMission,
    TacticalStoryVictory,
    CampaignVictoryWin,
    CampaignVictoryDefeat,
};

struct CampaignScenario {
    const char* name = "";
    CampaignKind kind = CampaignKind::BattleVoteAutoResolve;
    uint64_t max_ticks = 600;
    bool use_s4_data = false;
};

struct TransitionSession {
    std::unique_ptr<jobs::JobSystem> js;
    std::unique_ptr<SimHost> host;
    galactic::GalacticSim* gs = nullptr;
    std::unique_ptr<CampaignBattles> battles;
    commands::CommandRecording rec;
    size_t crc_seen = 0;
    size_t rec_batches_seen = 0;
    size_t gal_fired_seen = 0;
    size_t tac_fired_seen = 0;
    uint32_t last_battle_fought_seen = 0;
    uint64_t banner_seen_frame = 0;
    uint64_t vote_seen_frame = 0;
    uint64_t wait_stage_frame = 0;
    bool vote_answered = false;
    bool invaded = false;
    bool linked_begin_sent = false;
    bool linked_closed_sent = false;
    bool movie_done_sent = false;
    bool speech_done_sent = false;
    bool dialog_done_sent = false;
    bool corruption_sent = false;
    bool saw_vote = false;
    bool saw_battle = false;
    bool saw_banner = false;
    bool saw_victory_claim = false;
    bool saw_victory_end = false;
    uint64_t post_return_tick = 0;
    uint64_t victory_claim_tick = 0;
    uint64_t victory_end_tick = 0;

    TransitionSession(const battle_fixture::Data& d, const DirectoryProvider& story_files, const CampaignScenario& sc,
                      uint32_t workers, bool launch) {
        js = std::make_unique<jobs::JobSystem>(jobs::JobSystemConfig{static_cast<int32_t>(workers)});
        SimConfig cfg;
        cfg.seed = 2026;
        cfg.players = 4;
        cfg.story_crc = true;
        host = std::make_unique<SimHost>(d.types, *js, cfg);

        const bool land_setup =
            (sc.kind == CampaignKind::BattleVoteFightLand || sc.kind == CampaignKind::CorruptionMission);
        galactic::GalacticSetup setup = battle_fixture::make_setup(d, land_setup);
        if (sc.kind == CampaignKind::LinkedBattleP13) {
            setup.forces.push_back({1, 1, battle_fixture::type_of(d, "S10_Frigate")});
        }
        if (sc.kind == CampaignKind::CorruptionMission) {
            setup.forces.push_back({1, 2, battle_fixture::type_of(d, "S4_Hero")});
            setup.players[1].human = true;
            setup.players[1].ai = false;
        }
        gs = host->start_galactic(d.rules, setup);
        CHECK(gs != nullptr);
        if (!gs) return;
        gs->set_emit_events(true);

        host->set_port_event_hook([](SimHost& h, uint8_t player, const commands::EventData& ev) -> commands::RejectReason {
            StoryUiNotification n;
            if (!parse_story_ui_cmd(ev, n)) return commands::RejectReason::Unhandled;
            if (!h.story()) return commands::RejectReason::NotAllowed;
            n.player = static_cast<int32_t>(player);
            h.story()->notify_ui(n);
            return commands::RejectReason::None;
        });

        const char* plot_file = nullptr;
        int32_t plot_player = 0;
        switch (sc.kind) {
            case CampaignKind::BattleVoteAutoResolve:
            case CampaignKind::BattleVoteFightSpace:
            case CampaignKind::BattleVoteFightLand: plot_file = "Story_Plots_CT_Battle.xml"; break;
            case CampaignKind::LinkedBattleP13: plot_file = "Story_Plots_CT_Linked.xml"; break;
            case CampaignKind::ScriptedWaits: plot_file = "Story_Plots_CT_Waits.xml"; break;
            case CampaignKind::CorruptionMission:
                plot_file = "Story_Plots_CT_Corrupt.xml";
                plot_player = 1;  // Underworld is the corrupting player receiving STORY_CORRUPTION_TACTICAL_COMPLETE
                break;
            case CampaignKind::TacticalStoryVictory: plot_file = "Story_Plots_CT_TacStory.xml"; break;
            case CampaignKind::CampaignVictoryWin: plot_file = "Story_Plots_CT_Win.xml"; break;
            case CampaignKind::CampaignVictoryDefeat: plot_file = "Story_Plots_CT_Defeat.xml"; break;
        }
        StoryStart st;
        st.files = &story_files;
        st.plot_sets = {{plot_player, plot_file}};
        CHECK(host->start_story(st));

        CampaignBattleOptions opt;
        if (sc.kind == CampaignKind::BattleVoteAutoResolve || sc.kind == CampaignKind::BattleVoteFightSpace ||
            sc.kind == CampaignKind::BattleVoteFightLand || sc.kind == CampaignKind::LinkedBattleP13) {
            opt.conflict.human_choice = galactic::BattleChoice::Pending;
        } else {
            opt.conflict.human_choice = galactic::BattleChoice::Fight;
        }
        opt.battle.max_frames = (sc.kind == CampaignKind::LinkedBattleP13)       ? 160u
                                : (sc.kind == CampaignKind::TacticalStoryVictory) ? 600u
                                : (sc.kind == CampaignKind::CorruptionMission)    ? 400u
                                                                                  : 260u;
        opt.battle.fog = true;
        battles = std::make_unique<CampaignBattles>(
            *host, d.crules, *d.catalog,
            [](const std::string& name, terrain::MapData& m) {
                if (name == "S10_Space_B") {
                    m = battle_fixture::space_map();
                    return true;
                }
                if (name == "S10_Land_B") {
                    m = battle_fixture::land_map();
                    return true;
                }
                return false;
            },
            opt);
        CHECK(battles->attach(nullptr));

        if (launch) {
            host->record_to(&rec);
            if (sc.kind == CampaignKind::BattleVoteAutoResolve || sc.kind == CampaignKind::BattleVoteFightSpace ||
                sc.kind == CampaignKind::BattleVoteFightLand) {
                if (sc.kind == CampaignKind::BattleVoteFightLand) {
                    std::vector<objects::ObjectHandle> up;
                    for (objects::ObjectHandle h : gs->planets()[2].surface)
                        if (gs->store().owner(h) == 1) up.push_back(h);
                    CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
                }
                const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
                CHECK(!uf.empty());
                if (!uf.empty()) {
                    CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
                }
            }
        }
    }

    void copy_driver_state_from(const TransitionSession& prev) {
        gal_fired_seen = prev.gal_fired_seen;
        tac_fired_seen = prev.tac_fired_seen;
        last_battle_fought_seen = prev.last_battle_fought_seen;
        banner_seen_frame = prev.banner_seen_frame;
        vote_seen_frame = prev.vote_seen_frame;
        wait_stage_frame = prev.wait_stage_frame;
        vote_answered = prev.vote_answered;
        invaded = prev.invaded;
        linked_begin_sent = prev.linked_begin_sent;
        linked_closed_sent = prev.linked_closed_sent;
        movie_done_sent = prev.movie_done_sent;
        speech_done_sent = prev.speech_done_sent;
        dialog_done_sent = prev.dialog_done_sent;
        corruption_sent = prev.corruption_sent;
        saw_vote = prev.saw_vote;
        saw_battle = prev.saw_battle;
        saw_banner = prev.saw_banner;
        saw_victory_claim = prev.saw_victory_claim;
        saw_victory_end = prev.saw_victory_end;
        post_return_tick = prev.post_return_tick;
        victory_claim_tick = prev.victory_claim_tick;
        victory_end_tick = prev.victory_end_tick;
    }

    TacticalBattle* active_battle() const {
        TacticalBattle* b = battles ? battles->battle() : nullptr;
        return b && host->tactical() && b->frame() >= 1 ? b : nullptr;
    }
};

struct TransitionRunResult {
    std::vector<TickCrc> crcs;
    std::vector<AdmittedCommandBytes> admitted_commands;
    std::vector<OrderedStoryNotice> story_notices;
    TransitionOutcome outcome;
    std::vector<std::string> save_labels;
    uint32_t reloads = 0;
    uint32_t resave_diffs = 0;
    uint64_t load_script_runs = 0;
    bool load_ok = true;
    bool saw_vote = false;
    bool saw_battle = false;
    bool saw_banner = false;
    bool saw_victory_claim = false;
    bool saw_victory_end = false;
    uint32_t max_victory_hold = 0;
    bool saw_tac_flag = false;
};

inline void collect_tick_data(TransitionSession& s, TransitionRunResult& r) {
    const CrcLog& log = s.host->crc_log();
    for (; s.crc_seen < log.records.size(); ++s.crc_seen) {
        const CrcRecord& cr = log.records[s.crc_seen];
        TickCrc tc;
        tc.tick = cr.tick;
        tc.combined = cr.combined;
        tc.parity = cr.parity;
        for (size_t i = 0; i < cr.systems.size() && i < log.systems.size(); ++i) tc.systems[log.systems[i]] = cr.systems[i];
        if (!r.crcs.empty() && r.crcs.back().tick == tc.tick) {
            CHECK(r.crcs.back() == tc);  // loaded state's CRC record matches pre-save record
        } else {
            r.crcs.push_back(std::move(tc));
        }
    }
    for (; s.rec_batches_seen < s.rec.batches.size(); ++s.rec_batches_seen) {
        const commands::CommandBatch& batch = s.rec.batches[s.rec_batches_seen];
        for (const commands::Command& cmd : batch.commands) {
            AdmittedCommandBytes entry;
            entry.tick = batch.tick;
            entry.player = cmd.header.player;
            entry.type = static_cast<uint16_t>(cmd.payload.type());
            commands::encode_payload(cmd.payload, entry.bytes);
            r.admitted_commands.push_back(std::move(entry));
        }
    }
    if (const StorySession* story = s.host->story()) {
        if (story->plot_set_count() > 0) {
            const lua::StoryModel& gm = story->model(0);
            for (; s.gal_fired_seen < gm.fired().size(); ++s.gal_fired_seen) {
                const lua::StoryFired& f = gm.fired()[s.gal_fired_seen];
                r.story_notices.push_back({f.frame, false, f.plot_name, f.event_name, f.event_type, f.reward_type});
            }
        }
        const uint32_t fought = s.battles ? s.battles->battles_fought() : 0;
        if (fought != s.last_battle_fought_seen) {
            s.last_battle_fought_seen = fought;
            s.tac_fired_seen = 0;
        }
        if (const lua::StoryModel* tm = story->tactical_model()) {
            for (; s.tac_fired_seen < tm->fired().size(); ++s.tac_fired_seen) {
                const lua::StoryFired& f = tm->fired()[s.tac_fired_seen];
                r.story_notices.push_back({f.frame, true, f.plot_name, f.event_name, f.event_type, f.reward_type});
            }
            if (tm->flag("CT_TAC_FLAG") > 0) r.saw_tac_flag = true;
        }
    }
}

inline void drive_scenario_tick(TransitionSession& s, const CampaignScenario& sc, const battle_fixture::Data& d,
                                TransitionRunResult& r) {
    s.host->tick_once();
    const uint64_t frame = s.host->frame();
    if (s.gs) r.max_victory_hold = std::max<uint32_t>(r.max_victory_hold, static_cast<uint32_t>(std::max(0, s.gs->victory_hold())));

    if (s.battles->conflicts().state() == galactic::ConflictState::Vote) {
        s.saw_vote = true;
        if (s.vote_seen_frame == 0) s.vote_seen_frame = frame;
    }
    if (s.active_battle()) s.saw_battle = true;
    if (s.battles->missions().linked_banner_up()) {
        s.saw_banner = true;
        if (s.banner_seen_frame == 0) s.banner_seen_frame = frame;
    }
    if (s.gs && !s.gs->victory_claims().empty() && !s.saw_victory_claim) {
        s.saw_victory_claim = true;
        s.victory_claim_tick = frame;
    }
    if (s.gs && galactic::check_victory(*s.gs).finished() && !s.saw_victory_end) {
        s.saw_victory_end = true;
        s.victory_end_tick = frame;
    }

    switch (sc.kind) {
        case CampaignKind::BattleVoteAutoResolve: {
            if (s.battles->conflicts().state() == galactic::ConflictState::Vote && !s.vote_answered &&
                frame >= s.vote_seen_frame + 12) {
                commands::EventData ev(commands::EventType::ResumeGame);
                ev.set("flag", 1);  // AutoResolve
                CHECK(s.host->submit(0, ev).ok());
                s.vote_answered = true;
            }
            if (s.vote_answered && s.battles->conflicts().state() == galactic::ConflictState::Idle && s.post_return_tick == 0) {
                s.post_return_tick = frame;
            }
            break;
        }
        case CampaignKind::BattleVoteFightSpace: {
            if (s.battles->conflicts().state() == galactic::ConflictState::Vote && !s.vote_answered &&
                frame >= s.vote_seen_frame + 12) {
                commands::EventData ev(commands::EventType::ResumeGame);
                ev.set("flag", 0);  // Fight
                CHECK(s.host->submit(0, ev).ok());
                s.vote_answered = true;
            }
            if (s.saw_battle && s.host->modes().depth() == 1 && s.post_return_tick == 0) {
                s.post_return_tick = frame;
            }
            break;
        }
        case CampaignKind::BattleVoteFightLand: {
            if (!s.invaded && s.host->modes().depth() == 1) {
                const std::vector<uint32_t> f = s.gs->fleets_at(1, 1);
                if (!f.empty() && !s.gs->fleets()[f[0]].moving) {
                    CHECK(s.gs->invade(1, 1, {}) == commands::RejectReason::None);
                    s.invaded = true;
                }
            }
            if (s.battles->conflicts().state() == galactic::ConflictState::Vote && !s.vote_answered &&
                frame >= s.vote_seen_frame + 12) {
                commands::EventData ev(commands::EventType::ResumeGame);
                ev.set("flag", 0);  // Fight
                CHECK(s.host->submit(0, ev).ok());
                s.vote_answered = true;
            }
            if (s.saw_battle && s.host->modes().depth() == 1 && s.post_return_tick == 0) {
                s.post_return_tick = frame;
            }
            break;
        }
        case CampaignKind::LinkedBattleP13: {
            if (s.battles->missions().linked_banner_up() && !s.linked_begin_sent && frame >= s.banner_seen_frame + 15) {
                commands::EventData ev(commands::EventType::ResumeGame);
                ev.set("flag", 0);  // Begin linked battle
                CHECK(s.host->submit(0, ev).ok());
                s.linked_begin_sent = true;
            }
            if (s.saw_battle && s.host->modes().depth() == 1 && s.post_return_tick == 0) {
                s.post_return_tick = frame;
            }
            if (s.post_return_tick > 0 && !s.linked_closed_sent && frame >= s.post_return_tick + 6) {
                StoryUiNotification n;
                n.kind = StoryUiEvent::Generic;
                n.name = "battle_end_closed";
                CHECK(s.host->submit(0, make_story_ui_cmd(n)).ok());
                s.linked_closed_sent = true;
            }
            break;
        }
        case CampaignKind::ScriptedWaits: {
            const StorySession* story = s.host->story();
            if (!story || story->plot_set_count() == 0) break;
            const lua::StoryModel& gm = story->model(0);
            const auto event_fired = [&gm](const char* name) {
                const uint32_t idx = gm.find_event(0, name);
                return idx != 0xFFFFFFFFu && gm.plot(0).state[idx].fired;
            };
            if (!s.movie_done_sent && event_fired("StartMovie") && frame >= 45) {
                StoryUiNotification n;
                n.kind = StoryUiEvent::MovieDone;
                n.name = "CT_Intro_Movie";
                CHECK(s.host->submit(0, make_story_ui_cmd(n)).ok());
                s.movie_done_sent = true;
                s.wait_stage_frame = frame;
            } else if (s.movie_done_sent && !s.speech_done_sent && event_fired("AfterMovie") &&
                       frame >= s.wait_stage_frame + 16) {
                StoryUiNotification n;
                n.kind = StoryUiEvent::SpeechDone;
                n.name = "CT_Speech_Brief";
                CHECK(s.host->submit(0, make_story_ui_cmd(n)).ok());
                s.speech_done_sent = true;
                s.wait_stage_frame = frame;
            } else if (s.speech_done_sent && !s.dialog_done_sent && event_fired("AfterSpeech") &&
                       frame >= s.wait_stage_frame + 16) {
                StoryUiNotification n;
                n.kind = StoryUiEvent::Generic;
                n.name = "Dialog_Done";
                CHECK(s.host->submit(0, make_story_ui_cmd(n)).ok());
                s.dialog_done_sent = true;
                s.wait_stage_frame = frame;
            }
            break;
        }
        case CampaignKind::CorruptionMission: {
            if (!s.corruption_sent && frame >= 12 && s.host->modes().depth() == 1) {
                objects::ObjectHandle hero{};
                const objects::TypeIndex ht = d.types.resolve_name("S4_Hero");
                for (objects::ObjectHandle h : s.gs->planets()[2].surface)
                    if (s.gs->store().alive(h) && s.gs->store().type(h) == ht) hero = h;
                CHECK(s.gs->store().alive(hero));
                const uint32_t hid = static_cast<uint32_t>(s.gs->store().id(hero));
                const uint32_t planet_b = static_cast<uint32_t>(s.gs->store().id(s.gs->planets()[1].object));
                CHECK(s.host->submit(1, corruption_command(hid, planet_b, 2)).ok());
                s.corruption_sent = true;
            }
            if (s.saw_battle && s.host->modes().depth() == 1 && s.post_return_tick == 0) {
                s.post_return_tick = frame;
            }
            break;
        }
        case CampaignKind::TacticalStoryVictory: {
            if (s.saw_battle && s.host->modes().depth() == 1 && s.post_return_tick == 0) {
                s.post_return_tick = frame;
            }
            break;
        }
        case CampaignKind::CampaignVictoryWin:
        case CampaignKind::CampaignVictoryDefeat:
            break;
    }
    collect_tick_data(s, r);
}

inline std::string save_point_label(const TransitionSession& s, const CampaignScenario& sc,
                                    const std::map<std::string, bool>& done) {
    const auto want = [&done](const char* lbl) -> std::string {
        return done.count(lbl) ? std::string() : std::string(lbl);
    };
    const uint64_t frame = s.host->frame();
    const TacticalBattle* b = s.active_battle();
    switch (sc.kind) {
        case CampaignKind::BattleVoteAutoResolve:
            if (frame == 20) return want("before_vote");
            if (s.battles->conflicts().state() == galactic::ConflictState::Vote && !s.vote_answered &&
                frame == s.vote_seen_frame + 5)
                return want("during_vote");
            if (s.post_return_tick > 0 && frame == s.post_return_tick + 2) return want("after_autoresolve_writeback");
            break;
        case CampaignKind::BattleVoteFightSpace:
        case CampaignKind::BattleVoteFightLand:
            if (frame == 20) return want("before_vote");
            if (s.battles->conflicts().state() == galactic::ConflictState::Vote && !s.vote_answered &&
                frame == s.vote_seen_frame + 5)
                return want("during_vote");
            if (b && b->frame() == 75) return want("mid_battle");
            if (s.post_return_tick > 0 && frame == s.post_return_tick + 2) return want("after_battle_writeback");
            break;
        case CampaignKind::LinkedBattleP13:
            if (frame == 12) return want("before_linked_trigger");
            if (s.battles->missions().linked_banner_up() && !s.linked_begin_sent && frame == s.banner_seen_frame + 6)
                return want("during_p13_banner");
            if (b && b->frame() == 50) return want("mid_linked_battle");
            if (s.post_return_tick > 0 && frame == s.post_return_tick + 2) return want("after_linked_return");
            if (s.linked_closed_sent && frame == s.post_return_tick + 12) return want("after_battle_end_closed");
            break;
        case CampaignKind::ScriptedWaits:
            if (frame == 12) return want("before_movie_wait");
            if (frame == 38) return want("during_movie_wait");
            if (s.movie_done_sent && !s.speech_done_sent && frame == s.wait_stage_frame + 6)
                return want("after_movie_before_speech");
            if (s.speech_done_sent && !s.dialog_done_sent && frame == s.wait_stage_frame + 6)
                return want("after_speech_before_dialog");
            if (s.dialog_done_sent && frame == s.wait_stage_frame + 6) return want("after_dialog_wait");
            break;
        case CampaignKind::CorruptionMission:
            if (frame == 8) return want("before_corruption_cmd");
            if (s.corruption_sent && !s.saw_battle && frame == 12) return want("corruption_cmd_in_flight");
            if (b && b->frame() == 40) return want("mid_corruption_battle");
            if (s.post_return_tick > 0 && frame == s.post_return_tick + 4) return want("after_corruption_writeback");
            break;
        case CampaignKind::TacticalStoryVictory:
            if (frame == 12) return want("before_tactical_story");
            if (b && b->frame() == 16) return want("mid_tactical_before_lua_ping");
            if (b && b->frame() == 85) return want("mid_tactical_after_lua_ping");
            if (s.post_return_tick > 0 && frame == s.post_return_tick + 4) return want("after_tactical_victory");
            break;
        case CampaignKind::CampaignVictoryWin:
        case CampaignKind::CampaignVictoryDefeat:
            if (frame == 25) return want("before_victory_claim");
            if (s.saw_victory_claim && !s.saw_victory_end && frame == s.victory_claim_tick + 195)
                return want("right_before_campaign_end");
            if (s.saw_victory_end && frame == s.victory_end_tick + 4) return want("after_campaign_end");
            break;
    }
    return {};
}

inline TransitionRunResult run_campaign_scenario(const battle_fixture::Data& d, const DirectoryProvider& story_files,
                                                 const CampaignScenario& sc, uint32_t workers, bool save_continue) {
    TransitionRunResult r;
    auto s = std::make_unique<TransitionSession>(d, story_files, sc, workers, true);
    if (!s->gs) {
        r.load_ok = false;
        return r;
    }
    std::map<std::string, bool> saved_labels;
    for (uint64_t t = 0; t < sc.max_ticks; ++t) {
        drive_scenario_tick(*s, sc, d, r);
        if (save_continue) {
            const std::string lbl = save_point_label(*s, sc, saved_labels);
            if (!lbl.empty()) {
                saved_labels[lbl] = true;
                std::string why;
                const bool allowed = s->host->save_allowed(&why);
                CHECK(allowed);
                if (!allowed) {
                    std::printf("  %s: save refused at %s (tick %" PRIu64 "): %s\n", sc.name, lbl.c_str(),
                                s->host->frame(), why.c_str());
                    r.load_ok = false;
                    break;
                }
                SaveFile save;
                CHECK(s->host->save(save, &why));
                SaveFile copy;
                const std::vector<uint8_t> encoded = save.encode();
                if (!SaveFile::decode(encoded, copy, &why)) {
                    std::printf("  %s: decode failed at %s: %s\n", sc.name, lbl.c_str(), why.c_str());
                    r.load_ok = false;
                    break;
                }
                auto fresh = std::make_unique<TransitionSession>(d, story_files, sc, workers, false);
                if (!fresh->gs) {
                    r.load_ok = false;
                    break;
                }
                fresh->copy_driver_state_from(*s);
                const StorySession* story_before = fresh->host->story();
                const uint64_t runs_before = story_before ? story_before->script_runs() : 0;
                LoadReport rep;
                if (!fresh->host->load(copy, &why, &rep)) {
                    std::printf("  %s: load failed at %s (tick %" PRIu64 "): %s\n", sc.name, lbl.c_str(),
                                s->host->frame(), rep.text().c_str());
                    r.load_ok = false;
                    break;
                }
                if (story_before) r.load_script_runs += story_before->script_runs() - runs_before;
                CHECK(fresh->host->frame() == s->host->frame());
                SaveFile again;
                if (fresh->host->save(again, &why)) {
                    const auto diffs = save_compare::compare_saves(copy, again);
                    if (!diffs.empty()) {
                        std::printf("  %s: resave diff at %s (tick %" PRIu64 "): %s\n", sc.name, lbl.c_str(),
                                    fresh->host->frame(), diffs[0].text().c_str());
                        r.resave_diffs += static_cast<uint32_t>(diffs.size());
                    }
                } else {
                    std::printf("  %s: resave refused at %s: %s\n", sc.name, lbl.c_str(), why.c_str());
                    ++r.resave_diffs;
                }
                // Attach command recording after load so every subsequent admitted command is captured.
                commands::SavePoint sp;
                sp.tick = fresh->host->frame();
                fresh->host->record_after_load(&fresh->rec, sp);
                fresh->crc_seen = fresh->host->crc_log().records.size();
                r.save_labels.push_back(lbl + "@" + std::to_string(fresh->host->frame()));
                ++r.reloads;
                s = std::move(fresh);
            }
        }
    }

    r.saw_vote = s->saw_vote;
    r.saw_battle = s->saw_battle;
    r.saw_banner = s->saw_banner;
    r.saw_victory_claim = s->saw_victory_claim;
    r.saw_victory_end = s->saw_victory_end;
    r.outcome.final_frame = s->host->frame();
    r.outcome.battles_fought = s->battles->battles_fought();
    for (const galactic::PlanetState& p : s->gs->planets()) {
        r.outcome.planet_owners.push_back(p.owner);
        r.outcome.planet_corruptions.push_back(p.corruption);
    }
    r.outcome.victory_p0 = galactic::victory_outcome(*s->gs, 0);
    r.outcome.victory_p1 = galactic::victory_outcome(*s->gs, 1);
    r.outcome.linked_skipped_dialog = s->battles->missions().linked_presentation().last_battle_skipped_dialog;
    r.outcome.linked_pres_a = s->battles->missions().linked_presentation().presentation_a;
    r.outcome.linked_pres_b = s->battles->missions().linked_presentation().presentation_b;
    if (const StorySession* story = s->host->story(); story && story->plot_set_count() > 0) {
        const lua::StoryModel& gm = story->model(0);
        for (const char* fl : {"LinkedClosed", "MovieWaitDone", "SpeechWaitDone", "DialogWaitDone",
                               "CorruptWon", "CorruptLost", "CT_TAC_FLAG"}) {
            if (gm.has_flag(fl)) r.outcome.flags[fl] = gm.flag(fl);
        }
    }
    return r;
}

inline void write_campaign_transition_story_files(const fs::path& root) {
    const fs::path x = root / "Data/XML";
    // 1. Battle vote (AutoResolve & Fight) plot
    write_file(x / "Story_Plots_CT_Battle.xml",
               "<Story_Mode_Plots><Active_Plot>Story_CT_Battle.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_CT_Battle.xml",
               "<Story>\n"
               " <Event Name=\"WonSpace\"><Event_Type>STORY_WIN_BATTLES</Event_Type><Event_Param1>1</Event_Param1>"
               "<Event_Param2>SPACE</Event_Param2></Event>\n"
               " <Event Name=\"LostSpace\"><Event_Type>STORY_LOSE_BATTLES</Event_Type><Event_Param1>1</Event_Param1>"
               "<Event_Param2>SPACE</Event_Param2></Event>\n"
               " <Event Name=\"WonLand\"><Event_Type>STORY_WIN_BATTLES</Event_Type><Event_Param1>1</Event_Param1>"
               "<Event_Param2>LAND</Event_Param2></Event>\n"
               " <Event Name=\"LostLand\"><Event_Type>STORY_LOSE_BATTLES</Event_Type><Event_Param1>1</Event_Param1>"
               "<Event_Param2>LAND</Event_Param2></Event>\n"
               "</Story>\n");

    // 2. Linked battle (LINK_TACTICAL P13 banner + presentation_a/b + battle_end_closed)
    write_file(x / "Story_Plots_CT_Linked.xml",
               "<Story_Mode_Plots><Active_Plot>Story_CT_Linked.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_CT_Linked.xml",
               "<Story>\n"
               " <Event Name=\"LinkStart\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>1</Event_Param1>"
               "<Reward_Type>LINK_TACTICAL</Reward_Type><Reward_Param1>S10_B</Reward_Param1><Reward_Param2>SPACE</Reward_Param2>"
               "<Reward_Param3>Underworld</Reward_Param3><Reward_Param4>S10_Space_B</Reward_Param4>"
               "<Reward_Param5>Empire</Reward_Param5><Reward_Param6></Reward_Param6><Reward_Param7></Reward_Param7>"
               "<Reward_Param8>0</Reward_Param8><Reward_Param9>2</Reward_Param9><Reward_Param10>1</Reward_Param10>"
               "<Reward_Param11>1</Reward_Param11><Reward_Param12>RETREAT_PLAYER</Reward_Param12>"
               "<Reward_Param13>1</Reward_Param13><Reward_Param14>0</Reward_Param14></Event>\n"
               " <Event Name=\"LinkClosed\"><Event_Type>STORY_GENERIC</Event_Type><Event_Param1>battle_end_closed</Event_Param1>"
               "<Prereq>LinkStart</Prereq><Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>LinkedClosed</Reward_Param1>"
               "<Reward_Param2>1</Reward_Param2></Event>\n"
               "</Story>\n");

    // 3. Scripted waits (pausing movie / blocking speech / dialog done)
    write_file(x / "Story_Plots_CT_Waits.xml",
               "<Story_Mode_Plots><Active_Plot>Story_CT_Waits.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_CT_Waits.xml",
               "<Story>\n"
               " <Event Name=\"StartMovie\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>1</Event_Param1>"
               "<Reward_Type>START_MOVIE</Reward_Type><Reward_Param1>CT_Intro_Movie</Reward_Param1></Event>\n"
               " <Event Name=\"AfterMovie\"><Event_Type>STORY_MOVIE_DONE</Event_Type><Event_Param1>CT_Intro_Movie</Event_Param1>"
               "<Prereq>StartMovie</Prereq><Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>MovieWaitDone</Reward_Param1>"
               "<Reward_Param2>1</Reward_Param2></Event>\n"
               " <Event Name=\"StartSpeech\"><Event_Type>STORY_TRIGGER</Event_Type><Prereq>AfterMovie</Prereq>"
               "<Reward_Type>MULTIMEDIA</Reward_Type><Reward_Param1>TEXT_CT_BRIEF</Reward_Param1>"
               "<Reward_Param8>CT_Speech_Brief</Reward_Param8></Event>\n"
               " <Event Name=\"AfterSpeech\"><Event_Type>STORY_SPEECH_DONE</Event_Type><Event_Param1>CT_Speech_Brief</Event_Param1>"
               "<Prereq>StartSpeech</Prereq><Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>SpeechWaitDone</Reward_Param1>"
               "<Reward_Param2>1</Reward_Param2></Event>\n"
               " <Event Name=\"AfterDialog\"><Event_Type>STORY_GENERIC</Event_Type><Event_Param1>Dialog_Done</Event_Param1>"
               "<Prereq>AfterSpeech</Prereq><Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>DialogWaitDone</Reward_Param1>"
               "<Reward_Param2>1</Reward_Param2></Event>\n"
               "</Story>\n");

    // 4. Corruption mission (galactic listener + tactical corruption mission plot)
    write_file(x / "Story_Plots_CT_Corrupt.xml",
               "<Story_Mode_Plots><Active_Plot>Story_CT_Corrupt.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_CT_Corrupt.xml",
               "<Story>\n"
               " <Event Name=\"CorruptDone\"><Event_Type>STORY_CORRUPTION_TACTICAL_COMPLETE</Event_Type>"
               "<Event_Param1>S10_B</Event_Param1>"
               "<Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>CorruptWon</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
               " <Event Name=\"CorruptFail\"><Event_Type>STORY_CORRUPTION_TACTICAL_FAILED</Event_Type>"
               "<Event_Param1>S10_B</Event_Param1>"
               "<Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>CorruptLost</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
               " <Event Name=\"CorruptChanged\"><Event_Type>STORY_CORRUPTION_CHANGED</Event_Type>"
               "<Event_Param1>S10_B</Event_Param1></Event>\n"
               "</Story>\n");
    write_file(x / "Story_Plots_S4_Mission.xml",
               "<Story_Mode_Plots><Active_Plot>Story_S4_Mission.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_S4_Mission.xml",
               "<Story>\n"
               " <Event Name=\"HoldMission\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
               "<Reward_Type>ENABLE_VICTORY</Reward_Type><Reward_Param1>0</Reward_Param1></Event>\n"
               " <Event Name=\"WinMission\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>3</Event_Param1>"
               "<Reward_Type>VICTORY</Reward_Type><Reward_Param1>Underworld</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
               "</Story>\n");

    // 5. Tactical story with Lua VM + ENABLE_VICTORY + VICTORY
    write_file(x / "Story_Plots_CT_TacStory.xml",
               "<Story_Mode_Plots><Active_Plot>Story_CT_TacStory.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_CT_TacStory.xml",
               "<Story>\n"
               " <Event Name=\"LaunchTac\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>1</Event_Param1>"
               "<Reward_Type>LINK_TACTICAL</Reward_Type><Reward_Param1>S10_B</Reward_Param1><Reward_Param2>SPACE</Reward_Param2>"
               "<Reward_Param3>Underworld</Reward_Param3><Reward_Param4>S10_Space_B</Reward_Param4>"
               "<Reward_Param5>Empire</Reward_Param5><Reward_Param6></Reward_Param6>"
               "<Reward_Param7>Story_Plots_CT_Tac.xml</Reward_Param7><Reward_Param8>0</Reward_Param8>"
               "<Reward_Param9>1</Reward_Param9><Reward_Param13>0</Reward_Param13></Event>\n"
               "</Story>\n");
    write_file(x / "Story_Plots_CT_Tac.xml",
               "<Story_Mode_Plots><Lua_Script>Story_CT_Tac</Lua_Script><Active_Plot>Story_CT_Tac.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_CT_Tac.xml",
               "<Story>\n"
               " <Event Name=\"HoldTac\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
               "<Reward_Type>ENABLE_VICTORY</Reward_Type><Reward_Param1>0</Reward_Param1></Event>\n"
               " <Event Name=\"OnLuaPing\"><Event_Type>STORY_AI_NOTIFICATION</Event_Type><Event_Param2>CT_PING</Event_Param2>"
               "<Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>CT_TAC_FLAG</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
               " <Event Name=\"WinTac\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>4</Event_Param1>"
               "<Reward_Type>VICTORY</Reward_Type><Reward_Param1>Underworld</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
               "</Story>\n");
    write_file(root / "Data/Scripts/Story/Story_CT_Tac.lua",
               "function Base_Definitions() ServiceRate = 0.1 ticks = 0 end\n"
               "function main() while true do ticks = ticks + 1 if ticks == 12 then Story_Event('CT_PING') end coroutine.yield(true) end end\n");

    // 6. Campaign victory / defeat
    write_file(x / "Story_Plots_CT_Win.xml",
               "<Story_Mode_Plots><Active_Plot>Story_CT_Win.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_CT_Win.xml",
               "<Story>\n"
               " <Event Name=\"HoldWin\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
               "<Reward_Type>ENABLE_VICTORY</Reward_Type><Reward_Param1>0</Reward_Param1></Event>\n"
               " <Event Name=\"DeclareWin\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>2</Event_Param1>"
               "<Reward_Type>VICTORY</Reward_Type><Reward_Param1>Empire</Reward_Param1></Event>\n"
               "</Story>\n");
    write_file(x / "Story_Plots_CT_Defeat.xml",
               "<Story_Mode_Plots><Active_Plot>Story_CT_Defeat.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(x / "Story_CT_Defeat.xml",
               "<Story>\n"
               " <Event Name=\"HoldDefeat\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
               "<Reward_Type>ENABLE_VICTORY</Reward_Type><Reward_Param1>0</Reward_Param1></Event>\n"
               " <Event Name=\"DeclareDefeat\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>2</Event_Param1>"
               "<Reward_Type>VICTORY</Reward_Type><Reward_Param1>Underworld</Reward_Param1></Event>\n"
               "</Story>\n");
}

struct VmLeakTracker {
    static inline std::mutex mu;
    static inline std::unordered_map<uint64_t, bool> live;
    static inline size_t created = 0;
    static inline size_t closed = 0;

    static void hook(const lua::LuaVmTraceRecord& rec) noexcept {
        try {
            std::lock_guard<std::mutex> lk(mu);
            if (rec.event == lua::LuaVmTraceEvent::Created) {
                live[rec.vm_id] = true;
                ++created;
            } else if (rec.event == lua::LuaVmTraceEvent::Closed) {
                live.erase(rec.vm_id);
                ++closed;
            }
        } catch (...) {
        }
    }
};

inline std::string run_all_campaign_transition_fixtures(const battle_fixture::Data& base_data,
                                                        const battle_fixture::Data& s4_data,
                                                        const DirectoryProvider& story_files, uint32_t workers,
                                                        size_t shard_index = 0, size_t shard_total = 1) {
    const CampaignScenario kScenarios[] = {
        {"campaign_vote_autoresolve", CampaignKind::BattleVoteAutoResolve, 500, false},
        {"campaign_vote_fight_space", CampaignKind::BattleVoteFightSpace, 600, false},
        {"campaign_vote_fight_land", CampaignKind::BattleVoteFightLand, 600, false},
        {"campaign_linked_p13", CampaignKind::LinkedBattleP13, 350, false},
        {"campaign_scripted_waits", CampaignKind::ScriptedWaits, 140, false},
        {"campaign_corruption_mission", CampaignKind::CorruptionMission, 420, true},
        {"campaign_tactical_story", CampaignKind::TacticalStoryVictory, 260, false},
        {"campaign_victory_win", CampaignKind::CampaignVictoryWin, 320, false},
        {"campaign_victory_defeat", CampaignKind::CampaignVictoryDefeat, 320, false},
    };
    const size_t total_count = std::size(kScenarios);
    const size_t base = total_count / shard_total;
    const size_t rem = total_count % shard_total;
    const size_t sc_begin = shard_index * base + std::min(shard_index, rem);
    const size_t sc_end = sc_begin + base + (shard_index < rem ? 1 : 0);

    std::ostringstream crc_out;
    for (size_t si = sc_begin; si < sc_end; ++si) {
        const CampaignScenario& sc = kScenarios[si];
        const battle_fixture::Data& d = sc.use_s4_data ? s4_data : base_data;
        {
            std::lock_guard<std::mutex> lk(VmLeakTracker::mu);
            VmLeakTracker::live.clear();
            VmLeakTracker::created = 0;
            VmLeakTracker::closed = 0;
        }
        const auto prev_hook = lua::set_lua_vm_trace_hook(&VmLeakTracker::hook);
        const TransitionRunResult cont = run_campaign_scenario(d, story_files, sc, workers, false);
        const TransitionRunResult save = run_campaign_scenario(d, story_files, sc, workers, true);
        lua::set_lua_vm_trace_hook(prev_hook);
        size_t leaked = 0, vms_created = 0, vms_closed = 0;
        {
            std::lock_guard<std::mutex> lk(VmLeakTracker::mu);
            leaked = VmLeakTracker::live.size();
            vms_created = VmLeakTracker::created;
            vms_closed = VmLeakTracker::closed;
        }
        CHECK(leaked == 0 && vms_created == vms_closed);

        std::string labels_str;
        for (size_t i = 0; i < save.save_labels.size(); ++i) {
            if (i) labels_str += ", ";
            labels_str += save.save_labels[i];
        }
        std::printf("  %s (%u workers): reloads=%u [%s], ticks=%zu, cmds=%zu, story=%zu, battles=%u, vic=(%d,%d)\n",
                    sc.name, workers, save.reloads, labels_str.c_str(), cont.crcs.size(), cont.admitted_commands.size(),
                    cont.story_notices.size(), cont.outcome.battles_fought, cont.outcome.victory_p0,
                    cont.outcome.victory_p1);

        CHECK(cont.load_ok && save.load_ok);
        CHECK(save.reloads >= 3);
        CHECK(save.resave_diffs == 0);
        CHECK(save.load_script_runs == 0);
        CHECK(cont.crcs.size() == save.crcs.size() && !cont.crcs.empty());
        bool crc_match = (cont.crcs == save.crcs);
        if (!crc_match) {
            for (size_t i = 0; i < std::min(cont.crcs.size(), save.crcs.size()); ++i) {
                if (cont.crcs[i] != save.crcs[i]) {
                    std::printf("    %s: first CRC diff at tick %" PRIu64 " (combined %016" PRIx64 " vs %016" PRIx64
                                ", parity %u vs %u)\n",
                                sc.name, cont.crcs[i].tick, cont.crcs[i].combined, save.crcs[i].combined,
                                cont.crcs[i].parity, save.crcs[i].parity);
                    for (const auto& [sys, v] : cont.crcs[i].systems) {
                        const auto it = save.crcs[i].systems.find(sys);
                        if (it == save.crcs[i].systems.end() || it->second != v) {
                            std::printf("      system %s differs\n", sys.c_str());
                        }
                    }
                    break;
                }
            }
        }
        CHECK(crc_match);
        CHECK(cont.admitted_commands == save.admitted_commands);
        CHECK(cont.story_notices == save.story_notices);
        CHECK(cont.outcome == save.outcome);

        // Scenario-specific semantic invariants (non-vacuous coverage).
        switch (sc.kind) {
            case CampaignKind::BattleVoteAutoResolve:
                CHECK(cont.saw_vote && save.saw_vote && !cont.saw_battle);
                CHECK(cont.outcome.battles_fought == 0 && !cont.admitted_commands.empty());
                CHECK(!cont.story_notices.empty());
                break;
            case CampaignKind::BattleVoteFightSpace:
            case CampaignKind::BattleVoteFightLand:
                CHECK(cont.saw_vote && save.saw_vote && cont.saw_battle && save.saw_battle);
                CHECK(cont.outcome.battles_fought == 1 && !cont.admitted_commands.empty());
                CHECK(!cont.story_notices.empty());
                break;
            case CampaignKind::LinkedBattleP13:
                CHECK(cont.saw_banner && save.saw_banner && cont.saw_battle && save.saw_battle);
                CHECK(cont.outcome.battles_fought == 1);
                CHECK(cont.outcome.linked_skipped_dialog && cont.outcome.linked_pres_a && cont.outcome.linked_pres_b);
                CHECK(cont.outcome.flags.count("LinkedClosed") && cont.outcome.flags.at("LinkedClosed") == 1);
                break;
            case CampaignKind::ScriptedWaits:
                CHECK(cont.admitted_commands.size() == 3);
                CHECK(cont.outcome.flags.count("MovieWaitDone") && cont.outcome.flags.at("MovieWaitDone") == 1);
                CHECK(cont.outcome.flags.count("SpeechWaitDone") && cont.outcome.flags.at("SpeechWaitDone") == 1);
                CHECK(cont.outcome.flags.count("DialogWaitDone") && cont.outcome.flags.at("DialogWaitDone") == 1);
                break;
            case CampaignKind::CorruptionMission:
                CHECK(cont.saw_battle && save.saw_battle && cont.outcome.battles_fought == 1);
                CHECK(cont.outcome.flags.count("CorruptWon") && cont.outcome.flags.at("CorruptWon") == 1);
                CHECK(cont.outcome.planet_corruptions.size() >= 2 && cont.outcome.planet_corruptions[1] == 2);
                break;
            case CampaignKind::TacticalStoryVictory:
                CHECK(cont.saw_battle && save.saw_battle && cont.outcome.battles_fought == 1);
                CHECK(cont.saw_tac_flag && save.saw_tac_flag);
                CHECK(cont.outcome.flags.count("CT_TAC_FLAG") && cont.outcome.flags.at("CT_TAC_FLAG") == 1);
                break;
            case CampaignKind::CampaignVictoryWin:
                CHECK(cont.max_victory_hold >= 1 && cont.saw_victory_claim && cont.saw_victory_end);
                CHECK(cont.outcome.victory_p0 == 1 && cont.outcome.victory_p1 == -1);
                break;
            case CampaignKind::CampaignVictoryDefeat:
                CHECK(cont.max_victory_hold >= 1 && cont.saw_victory_claim && cont.saw_victory_end);
                CHECK(cont.outcome.victory_p0 == -1 && cont.outcome.victory_p1 == 1);
                break;
        }

        crc_out << "# " << sc.name << "\n";
        for (const TickCrc& c : cont.crcs) {
            if (c.tick % 64 != 0 && c.tick != cont.outcome.final_frame) continue;
            crc_out << c.tick << " " << std::hex << c.combined << " " << c.parity;
            for (const auto& [name, v] : c.systems) crc_out << " " << name << "=" << v;
            crc_out << std::dec << "\n";
        }
    }
    return crc_out.str();
}

}  // namespace campaign_save_fixtures
