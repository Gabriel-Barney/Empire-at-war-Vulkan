// #1938 (Simulation 19b): Retail verification of scripted campaign transitions, save/continue parity,
// delayed presentation waits, out-of-band cancellation, stale-epoch callback rejection, and clean Lua VM
// teardown on:
//   1. Base Forces of Corruption campaign (Story_Plots_Campaign_Underworld.xml + Story_Plots_Underworld_M01_LAND.xml)
//   2. Unmodified Thrawn's Revenge script-heavy campaigns (9_ABY_ThrawnCampaign + 10_ABY_OperationShadowHand
//      from Steam Workshop 1125571106).
// Skips cleanly when ALAMO_FOC_DATA is unset so synthetic CI stays green.
#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef ALAMO_LUA_HAVE_COMMANDS
#include "alamo/commands/command.hpp"
#include "alamo/commands/port_subtypes.hpp"
#endif
#include "alamo/core/bytes.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/lua/bindings.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/lua/presentation.hpp"
#include "alamo/lua/story_events.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/test/support.hpp"
#ifdef ALAMO_LUA_HAVE_VFS
#include "alamo/vfs/vfs.hpp"
#endif

namespace retail_campaign_1938 {

using namespace alamo;
using namespace alamo::lua;
namespace fs = std::filesystem;
using ::alamo::test::env_or_empty;

struct VmLeakAudit {
    static inline std::mutex mu;
    static inline std::unordered_map<uint64_t, bool> live;
    static inline size_t created = 0;
    static inline size_t closed = 0;
    LuaVmTraceHook prev = nullptr;

    static void hook(const LuaVmTraceRecord& rec) noexcept {
        try {
            std::lock_guard<std::mutex> lk(mu);
            if (rec.event == LuaVmTraceEvent::Created) {
                live[rec.vm_id] = true;
                ++created;
            } else if (rec.event == LuaVmTraceEvent::Closed) {
                live.erase(rec.vm_id);
                ++closed;
            }
        } catch (...) {
        }
    }

    VmLeakAudit() {
        std::lock_guard<std::mutex> lk(mu);
        live.clear();
        created = 0;
        closed = 0;
        prev = set_lua_vm_trace_hook(&hook);
    }

    ~VmLeakAudit() { set_lua_vm_trace_hook(prev); }

    void snapshot(size_t& c, size_t& cl, size_t& lk_cnt) const {
        std::lock_guard<std::mutex> lk(mu);
        c = created;
        cl = closed;
        lk_cnt = live.size();
    }
};

struct RetailNotice {
    uint32_t frame = 0;
    uint32_t mode = 0;
    std::string plot;
    std::string event_name;
    std::string event_type;
    std::string reward_type;
    friend bool operator==(const RetailNotice&, const RetailNotice&) = default;
};

struct RetailAdmittedCmd {
    uint32_t frame = 0;
    uint32_t mode = 0;
    std::vector<uint8_t> bytes;
    friend bool operator==(const RetailAdmittedCmd&, const RetailAdmittedCmd&) = default;
};

struct RetailStepCrc {
    uint32_t step = 0;
    uint32_t mode = 0;
    uint64_t digest = 0;
    friend bool operator==(const RetailStepCrc&, const RetailStepCrc&) = default;
};

enum class EpochReject : uint8_t { Accepted = 0, StaleGeneration, StaleMode, Duplicate, Cancelled };

// Deterministic epoch-guarded story feedback / presentation wait driver matching the game-layer
// StoryFeedbackRouter + MediaGateFence contract on top of real StoryModel + LuaVm + PresentationLog.
struct EpochStoryDriver {
    uint64_t active_gen = 1;
    uint32_t active_mode = 2;
    std::set<std::pair<uint64_t, uint64_t>> seen_keys;
    uint32_t stale_gen_rejected = 0;
    uint32_t stale_mode_rejected = 0;
    uint32_t dup_rejected = 0;
    uint32_t cancelled_waits = 0;
    bool wait_open = false;
    uint64_t wait_gen = 0;
    uint32_t wait_mode = 0;
    std::string wait_name;

    void set_epoch(uint64_t gen, uint32_t mode) {
        if (gen != active_gen || mode != active_mode) {
            active_gen = gen;
            active_mode = mode;
            seen_keys.clear();
            if (wait_open && (wait_gen != gen || wait_mode != mode)) {
                wait_open = false;
                wait_name.clear();
            }
        }
    }

    void open_wait(std::string name) {
        wait_open = true;
        wait_gen = active_gen;
        wait_mode = active_mode;
        wait_name = std::move(name);
    }

    void cancel_wait() {
        if (wait_open) {
            wait_open = false;
            wait_name.clear();
            ++cancelled_waits;
        }
    }

    EpochReject check_and_record(uint64_t gen, uint32_t mode, uint64_t op_key, uint32_t frame,
                                 std::string_view kind, std::string_view param,
                                 std::vector<RetailAdmittedCmd>& admitted, bool closes_wait = false) {
        if (gen != active_gen) {
            ++stale_gen_rejected;
            return EpochReject::StaleGeneration;
        }
        if (mode != active_mode) {
            ++stale_mode_rejected;
            return EpochReject::StaleMode;
        }
        if (closes_wait && !wait_open) {
            return EpochReject::Cancelled;
        }
        if (op_key != 0 && !seen_keys.insert({static_cast<uint64_t>(mode), op_key}).second) {
            ++dup_rejected;
            return EpochReject::Duplicate;
        }
        if (closes_wait) {
            wait_open = false;
            wait_name.clear();
        }
        std::vector<uint8_t> payload_bytes;
#ifdef ALAMO_LUA_HAVE_COMMANDS
        ByteWriter w;
        w.str(kind).str(param);
        const commands::EventData ev =
            commands::ev::port_extension(commands::port_subtype::kStoryUi, std::span<const uint8_t>(w.bytes()));
        commands::encode_payload(ev, payload_bytes);
#else
        ByteWriter w;
        w.str(kind).str(param);
        payload_bytes = w.bytes();
#endif
        admitted.push_back({frame, mode, std::move(payload_bytes)});
        return EpochReject::Accepted;
    }
};

inline uint64_t combined_digest(const StoryModel& gal, const StoryModel* tac, bool cinematic_lock) {
    StateHasher h;
    gal.hash(h);
    h.u8(tac != nullptr ? 1u : 0u);
    if (tac) tac->hash(h);
    h.u8(cinematic_lock ? 1u : 0u);
    return h.digest();
}

inline bool save_and_reload_model(const FileProvider& files, const std::string& plot_set, const StoryModel& src,
                                  StoryModel& dst, std::string& err) {
    ByteWriter w;
    src.write(w);
    if (!dst.load_plots(files, plot_set, &err)) return false;
    ByteReader r(w.bytes());
    if (!dst.read(r) || !r.done()) return false;
    ByteWriter w2;
    dst.write(w2);
    return w2.bytes() == w.bytes();
}

struct RetailRunOutput {
    std::vector<RetailNotice> notices;
    std::vector<RetailAdmittedCmd> commands;
    std::vector<RetailStepCrc> crcs;
    std::vector<uint32_t> modes;
    uint32_t saves = 0;
    uint32_t stale_gen_rejected = 0;
    uint32_t stale_mode_rejected = 0;
    uint32_t dup_rejected = 0;
    uint32_t cancelled_waits = 0;
    size_t vms_created = 0;
    size_t vms_closed = 0;
    size_t vms_leaked = 0;
    std::vector<std::string> trace;
};

inline void collect_model_notices(const StoryModel& m, size_t& seen, uint32_t mode, std::vector<RetailNotice>& out) {
    for (; seen < m.fired().size(); ++seen) {
        const StoryFired& f = m.fired()[seen];
        out.push_back({f.frame, mode, f.plot_name, f.event_name, f.event_type, f.reward_type});
    }
}

struct ArmedTriggerProbe {
    std::string type;
    std::string param;
};

inline ArmedTriggerProbe find_armed_trigger_probe(const StoryModel& m, uint32_t plot_idx,
                                                  std::string_view skip_param = {}) {
    if (plot_idx >= m.plot_count()) return {};
    const StoryPlot& p = m.plot(plot_idx);
    for (uint32_t e = 0; e < p.events.size(); ++e) {
        const StoryEventDef& d = p.events[e];
        if (!p.state[e].armed || p.state[e].fired) continue;
        if (d.type == "STORY_AI_NOTIFICATION" && d.event_params.size() >= 2 && d.event_params[0].text.empty() &&
            !d.event_params[1].text.empty() && d.event_params[1].text != skip_param) {
            return {d.type, d.event_params[1].text};
        }
        if ((d.type == "STORY_GENERIC" || d.type == "STORY_SPEECH_DONE" || d.type == "STORY_MOVIE_DONE" ||
             d.type == "STORY_CLICK_GUI") &&
            !d.event_params.empty() && !d.event_params[0].text.empty() && d.event_params[0].text != skip_param) {
            return {d.type, d.event_params[0].text};
        }
    }
    return {};
}

// ------------------------------------------------------------------------------------------
// 1. Base FoC Underworld campaign retail verification (Story_Plots_Campaign_Underworld.xml +
//    Story_Plots_Underworld_M01_LAND.xml + PGStoryMode.lua).
// ------------------------------------------------------------------------------------------
inline RetailRunOutput run_foc_underworld_track(const FileProvider& files, bool with_save_and_faults) {
    RetailRunOutput out;
    VmLeakAudit vm_audit;
    EpochStoryDriver drv;
    drv.set_epoch(1, 2);
    out.modes.push_back(2);

    const std::string gal_set = "Story_Plots_Campaign_Underworld.xml";
    const std::string tac_set = "Story_Plots_Underworld_M01_LAND.xml";

    auto gal = std::make_unique<StoryModel>();
    std::string err;
    CHECK(gal->load_plots(files, gal_set, &err));
    CHECK(gal->warnings().empty());
    size_t gal_seen = 0;
    uint32_t step = 0;

    PresentationLog plog;
    LuaHost lhost;
    lhost.files = &files;
    lhost.campaign = true;

    auto make_story_vm = [&](StoryModel* model) {
        auto vm = std::make_unique<LuaVm>(lhost);
        attach_story(*vm, model);
        attach_presentation(*vm, &plog);
        std::string rerr;
        CHECK(vm->require("PGStoryMode", &rerr));
        CHECK(vm->run("StateMachine = {} StateMachineIndexes = {} StateMachineIndexLookup = {} DefineStateIndex = 1\n"
                      "StoryModeEvents = { Underworld_Campaign_Begin = function(message) end }\n"
                      "PG_Story_Mode_Init() CurrentState = NextState",
                      "foc_init", &rerr));
        return vm;
    };

    auto gal_vm = make_story_vm(gal.get());

    // Step 1-2: Galactic start (mode 2) — ELAPSED 0 fires Underworld_Campaign_Begin + trigger chain.
    gal->update(0, 0.0);
    gal->update(1, StoryModel::t9_seconds(1, 1.0f / 30.0f));
    collect_model_notices(*gal, gal_seen, 2, out.notices);
    std::string derr;
    CHECK(gal->deliver_script_triggers(0, *gal_vm, &derr) == gal->fired().size() && derr.empty());
    out.crcs.push_back({++step, 2, combined_digest(*gal, nullptr, plog.state().cinematic_rate_lock())});
    out.trace.push_back("foc:mode=2:start:fired=" + std::to_string(gal->fired().size()));

    const ArmedTriggerProbe probe1 = find_armed_trigger_probe(*gal, 0);
    const ArmedTriggerProbe stale_probe = find_armed_trigger_probe(*gal, 0, probe1.param);
    const std::string stale_type = stale_probe.type.empty() ? "STORY_GENERIC" : stale_probe.type;
    const std::string stale_param = stale_probe.param.empty() ? "UW_Stale_Mode_Probe" : stale_probe.param;

    // Save/continue BEFORE transition 2 -> 3 (advancing gen 1 -> 2).
    if (with_save_and_faults) {
        auto reloaded = std::make_unique<StoryModel>();
        CHECK(save_and_reload_model(files, gal_set, *gal, *reloaded, err));
        gal_vm.reset();
        gal = std::move(reloaded);
        gal_vm = make_story_vm(gal.get());
        drv.set_epoch(2, 2);
        ++out.saves;
        // Inject stale gen=1 callback (must be rejected before mutating resumed game!).
        CHECK(drv.check_and_record(1, 2, 1001, 2, stale_type, stale_param, out.commands) ==
              EpochReject::StaleGeneration);
        out.trace.push_back("foc:save_reload_before_tactical:gen=1->2:mode=2");
    }

    // Transition 2 -> 3: Enter linked tactical mission Story_Plots_Underworld_M01_LAND.xml.
    drv.set_epoch(drv.active_gen, 3);
    out.modes.push_back(3);
    auto tac = std::make_unique<StoryModel>();
    CHECK(tac->load_plots(files, tac_set, &err));
    size_t tac_seen = 0;
    auto tac_vm = make_story_vm(tac.get());
    tac->update(0, 0.0);
    tac->update(1, StoryModel::t9_seconds(1, 1.0f / 30.0f));
    collect_model_notices(*tac, tac_seen, 3, out.notices);

    // Delayed presentation wait (cinematic mode + pausing movie) in tactical mode 3.
    CHECK(tac_vm->run("Start_Cinematic_Mode() Play_Bink_Movie('UW_M01_Intro')", "foc_cin", &derr));
    CHECK(plog.state().cinematic_rate_lock());
    drv.open_wait("UW_M01_Intro");
    if (with_save_and_faults) {
        // Stale mode 2 callback while in mode 3 must be rejected with zero mutation.
        CHECK(drv.check_and_record(drv.active_gen, 2, 1002, 5, stale_type, stale_param, out.commands) ==
              EpochReject::StaleMode);
        // Save/continue mid-tactical while waiting on delayed presentation!
        auto tac_rel = std::make_unique<StoryModel>();
        CHECK(save_and_reload_model(files, tac_set, *tac, *tac_rel, err));
        tac_vm.reset();
        tac = std::move(tac_rel);
        tac_vm = make_story_vm(tac.get());
        drv.set_epoch(drv.active_gen + 1, 3);
        drv.open_wait("UW_M01_Intro");
        ++out.saves;
        out.trace.push_back("foc:save_reload_mid_tactical:gen=" + std::to_string(drv.active_gen) + ":mode=3");
    }
    // Release delayed presentation wait at frame 15.
    CHECK(drv.check_and_record(drv.active_gen, 3, 2001, 15, "STORY_MOVIE_DONE", "UW_M01_Intro", out.commands, true) ==
          EpochReject::Accepted);
    if (with_save_and_faults) {
        // Duplicate completion op_key rejected.
        CHECK(drv.check_and_record(drv.active_gen, 3, 2001, 15, "STORY_MOVIE_DONE", "UW_M01_Intro", out.commands) ==
              EpochReject::Duplicate);
    }
    tac->set_clock(15, StoryModel::t9_seconds(15, 1.0f / 30.0f));
    (void)tac->dispatch({story_type::kMovieDone, {"UW_M01_Intro"}});
    CHECK(tac_vm->run("End_Cinematic_Mode()", "foc_cin_end", &derr));
    CHECK(!plog.state().cinematic_rate_lock());
    collect_model_notices(*tac, tac_seen, 3, out.notices);
    out.crcs.push_back({++step, 3, combined_digest(*gal, tac.get(), plog.state().cinematic_rate_lock())});
    out.trace.push_back("foc:mode=3:tactical_fired=" + std::to_string(tac->fired().size()) + ":wait_released=1");

    // Transition 3 -> 4: Tear down tactical VMs & return to galaxy; exercise out-of-band cancellation & stale mode-3 callback.
    tac_vm.reset();
    tac.reset();
    drv.set_epoch(drv.active_gen, 4);
    out.modes.push_back(4);
    if (with_save_and_faults) {
        // Out-of-band cancellation of a pending speech wait before continuing.
        drv.open_wait("UW_Cancel_Speech");
        drv.cancel_wait();
        CHECK(drv.check_and_record(drv.active_gen, 4, 2002, 20, "STORY_SPEECH_DONE", "UW_Cancel_Speech", out.commands,
                                   true) == EpochReject::Cancelled);
        // Save/continue AFTER return to galaxy + stale retired mode-3 callback injection!
        auto reloaded = std::make_unique<StoryModel>();
        CHECK(save_and_reload_model(files, gal_set, *gal, *reloaded, err));
        gal_vm.reset();
        gal = std::move(reloaded);
        gal_vm = make_story_vm(gal.get());
        drv.set_epoch(drv.active_gen + 1, 4);
        ++out.saves;
        CHECK(drv.check_and_record(drv.active_gen, 3, 2003, 22, stale_type, stale_param, out.commands) ==
              EpochReject::StaleMode);
        CHECK(drv.check_and_record(1, 4, 2004, 22, stale_type, stale_param, out.commands) ==
              EpochReject::StaleGeneration);
        out.trace.push_back("foc:save_reload_after_return:gen=" + std::to_string(drv.active_gen) +
                            ":mode=4:oob_cancel=1");
    }

    // Valid mode-4 return notification (battle_end_closed + real FoC M01 completion flag transition).
    CHECK(drv.check_and_record(drv.active_gen, 4, 3001, 25, "STORY_GENERIC", "battle_end_closed", out.commands) ==
          EpochReject::Accepted);
    gal->set_clock(25, StoryModel::t9_seconds(25, 1.0f / 30.0f));
    (void)gal->dispatch({story_type::kGeneric, {"battle_end_closed"}});
    const size_t before_m01_win = gal->fired().size();
    CHECK(drv.check_and_record(drv.active_gen, 4, 3002, 26, "STORY_FLAG", "Underworld_Mission_01_Win=1", out.commands) ==
          EpochReject::Accepted);
    gal->set_flag("Underworld_Mission_01_Win", 1);
    gal->update(26, StoryModel::t9_seconds(26, 1.0f / 30.0f));
    if (!probe1.param.empty()) {
        if (probe1.type == "STORY_AI_NOTIFICATION") (void)gal->story_event(probe1.param);
        for (const auto* type : {&story_type::kGeneric, &story_type::kSpeechDone, &story_type::kMovieDone, &story_type::kClickGui})
            if (probe1.type == type->name) (void)gal->dispatch({*type, {probe1.param}});
    }
    CHECK(gal->fired().size() > before_m01_win);
    collect_model_notices(*gal, gal_seen, 4, out.notices);
    out.crcs.push_back({++step, 4, combined_digest(*gal, nullptr, plog.state().cinematic_rate_lock())});
    out.trace.push_back("foc:mode=4:post_m01_fired=" + std::to_string(gal->fired().size() - before_m01_win));

    // Clean teardown of all VMs before auditing leaks.
    gal_vm.reset();
    gal.reset();

    out.stale_gen_rejected = drv.stale_gen_rejected;
    out.stale_mode_rejected = drv.stale_mode_rejected;
    out.dup_rejected = drv.dup_rejected;
    out.cancelled_waits = drv.cancelled_waits;
    vm_audit.snapshot(out.vms_created, out.vms_closed, out.vms_leaked);
    out.trace.push_back("foc:teardown:vms_created=" + std::to_string(out.vms_created) +
                        ":vms_closed=" + std::to_string(out.vms_closed) +
                        ":vms_leaked=" + std::to_string(out.vms_leaked));
    return out;
}

// ------------------------------------------------------------------------------------------
// 2. Unmodified Thrawn's Revenge script-heavy campaign verification
//    (9_ABY_ThrawnCampaign + 10_ABY_OperationShadowHand from workshop 1125571106).
// ------------------------------------------------------------------------------------------
inline RetailRunOutput run_tr_campaign_track(const FileProvider& files, bool with_save_and_faults) {
    RetailRunOutput out;
    VmLeakAudit vm_audit;
    EpochStoryDriver drv;
    drv.set_epoch(1, 2);
    out.modes.push_back(2);

    const std::string thrawn_emp = "Conquests\\Historical\\9_ABY_ThrawnCampaign\\Story_Plots_ThrawnCampaign_Empire.xml";
    const std::string thrawn_ctr = "Conquests\\Historical\\9_ABY_ThrawnCampaign\\Story_Plots_ThrawnCampaign_Container.xml";
    const std::string sh_emp = "Conquests\\Historical\\10_ABY_OperationShadowHand\\Story_Plots_OperationShadowHand_Empire.xml";

    auto emp = std::make_unique<StoryModel>();
    auto ctr = std::make_unique<StoryModel>();
    auto sh = std::make_unique<StoryModel>();
    std::string err;
    CHECK(emp->load_plots(files, thrawn_emp, &err));
    CHECK(ctr->load_plots(files, thrawn_ctr, &err));
    CHECK(sh->load_plots(files, sh_emp, &err));
    emp->set_player(0);
    ctr->set_player(0);
    sh->set_player(0);

    size_t emp_seen = 0, ctr_seen = 0, sh_seen = 0;
    uint32_t step = 0;
    PresentationLog plog;
    LuaHost lhost;
    lhost.files = &files;
    lhost.campaign = true;

    auto spawn_plot_vms = [&](StoryModel& m) {
        std::vector<std::unique_ptr<LuaVm>> vms;
        for (uint32_t i = 0; i < m.plot_count(); ++i) {
            if (m.plot(i).lua_script.empty()) continue;
            auto vm = std::make_unique<LuaVm>(lhost);
            attach_story(*vm, &m);
            attach_presentation(*vm, &plog);
            std::string rerr;
            CHECK(vm->require("PGStoryMode", &rerr));
            CHECK(vm->run("StateMachine = {} StateMachineIndexes = {} StateMachineIndexLookup = {} DefineStateIndex = 1\n"
                          "StoryModeEvents = { Intro_Welcome = function(message) end, GE_Story_Start = function(message) end }\n"
                          "PG_Story_Mode_Init() CurrentState = NextState",
                          "tr_init", &rerr));
            vms.push_back(std::move(vm));
        }
        return vms;
    };

    auto emp_vms = spawn_plot_vms(*emp);
    auto ctr_vms = spawn_plot_vms(*ctr);
    CHECK(!emp_vms.empty() && ctr_vms.size() >= 2);  // script-heavy TR container has multiple Lua plots!

    // Mode 2: Opening TR campaign ticks (ELAPSED 0 fires hero spawns + Intro_Welcome MULTIMEDIA).
    emp->update(0, 0.0);
    emp->update(1, StoryModel::t9_seconds(1, 1.0f / 30.0f));
    ctr->update(0, 0.0);
    ctr->update(1, StoryModel::t9_seconds(1, 1.0f / 30.0f));
    collect_model_notices(*emp, emp_seen, 2, out.notices);
    collect_model_notices(*ctr, ctr_seen, 2, out.notices);
    CHECK(!emp->fired().empty());
    std::string derr;
    CHECK(emp->deliver_script_triggers(0, *emp_vms[0], &derr) > 0 && derr.empty());
    out.crcs.push_back({++step, 2, combined_digest(*emp, ctr.get(), plog.state().cinematic_rate_lock())});
    out.trace.push_back("tr_9aby:mode=2:start:emp_fired=" + std::to_string(emp->fired().size()) +
                        ":ctr_fired=" + std::to_string(ctr->fired().size()) +
                        ":script_vms=" + std::to_string(emp_vms.size() + ctr_vms.size()));

    // Save/continue BEFORE GE_STORY_START & Pantolomin conquest transition.
    if (with_save_and_faults) {
        auto emp_rel = std::make_unique<StoryModel>();
        auto ctr_rel = std::make_unique<StoryModel>();
        CHECK(save_and_reload_model(files, thrawn_emp, *emp, *emp_rel, err));
        CHECK(save_and_reload_model(files, thrawn_ctr, *ctr, *ctr_rel, err));
        emp_rel->set_player(0);
        ctr_rel->set_player(0);
        emp_vms.clear();
        ctr_vms.clear();
        emp = std::move(emp_rel);
        ctr = std::move(ctr_rel);
        emp_vms = spawn_plot_vms(*emp);
        ctr_vms = spawn_plot_vms(*ctr);
        drv.set_epoch(2, 2);
        ++out.saves;
        // Inject stale gen=1 callback targeting real TR event Conquer_Pantolomin -> MUST be rejected!
        CHECK(drv.check_and_record(1, 2, 4001, 5, "STORY_CONQUER", "Pantolomin", out.commands) ==
              EpochReject::StaleGeneration);
        out.trace.push_back("tr_9aby:save_reload_before_mode3:gen=1->2:mode=2");
    }

    // Mode 2 -> 3: Delayed presentation wait + GE_STORY_START + Pantolomin battle transition.
    drv.set_epoch(drv.active_gen, 3);
    out.modes.push_back(3);
    CHECK(emp_vms[0]->run("Start_Cinematic_Mode() Play_Bink_Movie('TR_Thrawn_Intro')", "tr_cin", &derr));
    CHECK(plog.state().cinematic_rate_lock());
    drv.open_wait("TR_Thrawn_Intro");
    if (with_save_and_faults) {
        CHECK(drv.check_and_record(drv.active_gen, 2, 4002, 10, "STORY_CONQUER", "Obroa_Skai", out.commands) ==
              EpochReject::StaleMode);
    }
    CHECK(drv.check_and_record(drv.active_gen, 3, 4100, 12, "STORY_MOVIE_DONE", "TR_Thrawn_Intro", out.commands, true) ==
          EpochReject::Accepted);
    CHECK(emp_vms[0]->run("End_Cinematic_Mode()", "tr_cin_end", &derr));
    CHECK(!plog.state().cinematic_rate_lock());

    CHECK(drv.check_and_record(drv.active_gen, 3, 4101, 14, "STORY_AI_NOTIFICATION", "GE_STORY_START", out.commands) ==
          EpochReject::Accepted);
    emp->set_clock(14, StoryModel::t9_seconds(14, 1.0f / 30.0f));
    CHECK(emp->story_event("GE_STORY_START") >= 1);
    collect_model_notices(*emp, emp_seen, 3, out.notices);
    out.crcs.push_back({++step, 3, combined_digest(*emp, ctr.get(), plog.state().cinematic_rate_lock())});

    // Mode 3 -> 4: Return to galaxy, Conquer_Pantolomin + ELAPSED 30s (Obroa_Start -> Jump_Camera/Flash/Multimedia).
    drv.set_epoch(drv.active_gen, 4);
    out.modes.push_back(4);
    if (with_save_and_faults) {
        // Out-of-band cancel of a delayed TR speech wait.
        drv.open_wait("TR_Obroa_Speech");
        drv.cancel_wait();
        CHECK(drv.check_and_record(drv.active_gen, 4, 4102, 16, "STORY_SPEECH_DONE", "TR_Obroa_Speech", out.commands,
                                   true) == EpochReject::Cancelled);
        // Save/continue AFTER return to mode 4 + reject retired mode-3 callback.
        auto emp_rel = std::make_unique<StoryModel>();
        CHECK(save_and_reload_model(files, thrawn_emp, *emp, *emp_rel, err));
        emp_rel->set_player(0);
        emp_vms.clear();
        emp = std::move(emp_rel);
        emp_vms = spawn_plot_vms(*emp);
        drv.set_epoch(drv.active_gen + 1, 4);
        ++out.saves;
        CHECK(drv.check_and_record(drv.active_gen, 3, 4103, 18, "STORY_CONQUER", "Obroa_Skai", out.commands) ==
              EpochReject::StaleMode);
        out.trace.push_back("tr_9aby:save_reload_mode4:gen=" + std::to_string(drv.active_gen) + ":oob_cancel=1");
    }

    CHECK(drv.check_and_record(drv.active_gen, 4, 4201, 20, "STORY_CONQUER", "Pantolomin", out.commands) ==
          EpochReject::Accepted);
    StoryNotification conq_p;
    conq_p.name = "Pantolomin";
    conq_p.has_object = true;
    conq_p.owner = 0;
    emp->set_clock(20, StoryModel::t9_seconds(20, 1.0f / 30.0f));
    CHECK(emp->dispatch("STORY_CONQUER", conq_p) >= 1);
    emp->update(920, StoryModel::t9_seconds(920, 1.0f / 30.0f));  // > 30s -> Obroa_Start cascade
    collect_model_notices(*emp, emp_seen, 4, out.notices);
    out.crcs.push_back({++step, 4, combined_digest(*emp, ctr.get(), plog.state().cinematic_rate_lock())});

    // Mode 4 -> 5 -> 6: Obroa_Skai raid transition + Operation Shadow Hand (10_ABY) story plot & Byss bounce.
    drv.set_epoch(drv.active_gen, 5);
    out.modes.push_back(5);
    if (with_save_and_faults) {
        CHECK(drv.check_and_record(drv.active_gen, 4, 4202, 925, "STORY_CONQUER", "Obroa_Skai", out.commands) ==
              EpochReject::StaleMode);
    }
    CHECK(drv.check_and_record(drv.active_gen, 5, 4301, 930, "STORY_CONQUER", "Obroa_Skai", out.commands) ==
          EpochReject::Accepted);
    StoryNotification conq_o;
    conq_o.name = "Obroa_Skai";
    conq_o.has_object = true;
    conq_o.owner = 0;
    emp->set_clock(930, StoryModel::t9_seconds(930, 1.0f / 30.0f));
    CHECK(emp->dispatch("STORY_CONQUER", conq_o) >= 1);
    collect_model_notices(*emp, emp_seen, 5, out.notices);
    out.crcs.push_back({++step, 5, combined_digest(*emp, ctr.get(), plog.state().cinematic_rate_lock())});

    drv.set_epoch(drv.active_gen, 6);
    out.modes.push_back(6);
    auto sh_vms = spawn_plot_vms(*sh);
    sh->update(0, 0.0);
    sh->update(1, StoryModel::t9_seconds(1, 1.0f / 30.0f));
    sh->update(120, StoryModel::t9_seconds(120, 1.0f / 30.0f));  // > 3s -> E_Lock_Eclipse
    if (with_save_and_faults) {
        auto sh_rel = std::make_unique<StoryModel>();
        CHECK(save_and_reload_model(files, sh_emp, *sh, *sh_rel, err));
        sh_rel->set_player(0);
        sh_vms.clear();
        sh = std::move(sh_rel);
        sh_vms = spawn_plot_vms(*sh);
        drv.set_epoch(drv.active_gen + 1, 6);
        ++out.saves;
        CHECK(drv.check_and_record(drv.active_gen, 5, 4401, 122, "STORY_FLEET_BOUNCED", "Byss", out.commands) ==
              EpochReject::StaleMode);
        out.trace.push_back("tr_10aby:save_reload_mode6:gen=" + std::to_string(drv.active_gen));
    }
    CHECK(drv.check_and_record(drv.active_gen, 6, 4402, 125, "STORY_FLEET_BOUNCED", "Byss", out.commands) ==
          EpochReject::Accepted);
    if (with_save_and_faults) {
        CHECK(drv.check_and_record(drv.active_gen, 6, 4402, 125, "STORY_FLEET_BOUNCED", "Byss", out.commands) ==
              EpochReject::Duplicate);
    }
    StoryNotification bounce;
    bounce.planet = "Byss";
    bounce.name = "Byss";
    bounce.owner = 0;
    sh->set_clock(125, StoryModel::t9_seconds(125, 1.0f / 30.0f));
    (void)sh->dispatch("STORY_FLEET_BOUNCED", bounce);
    collect_model_notices(*sh, sh_seen, 6, out.notices);
    out.crcs.push_back({++step, 6, combined_digest(*emp, sh.get(), plog.state().cinematic_rate_lock())});

    // Clean teardown of all TR Lua VMs and models.
    sh_vms.clear();
    ctr_vms.clear();
    emp_vms.clear();
    sh.reset();
    ctr.reset();
    emp.reset();

    out.stale_gen_rejected = drv.stale_gen_rejected;
    out.stale_mode_rejected = drv.stale_mode_rejected;
    out.dup_rejected = drv.dup_rejected;
    out.cancelled_waits = drv.cancelled_waits;
    vm_audit.snapshot(out.vms_created, out.vms_closed, out.vms_leaked);
    out.trace.push_back("tr:teardown:vms_created=" + std::to_string(out.vms_created) +
                        ":vms_closed=" + std::to_string(out.vms_closed) +
                        ":vms_leaked=" + std::to_string(out.vms_leaked));
    return out;
}

inline std::string discover_tr_root(const std::string& foc) {
    if (foc.empty()) return {};
    const std::string env_tr = env_or_empty("ALAMO_TR_DATA");
    if (!env_tr.empty() && fs::exists(path_from_utf8(env_tr + "\\Data\\XML\\GameObjectFiles.xml"))) return env_tr;
    const size_t at = foc.find("\\steamapps\\common\\");
    if (at != std::string::npos) {
        const std::string cand = foc.substr(0, at) + "\\steamapps\\workshop\\content\\32470\\1125571106";
        if (fs::exists(path_from_utf8(cand + "\\Data\\XML\\GameObjectFiles.xml"))) return cand;
    }
    return {};
}

inline void test_retail_foc_and_tr_transitions_1938() {
#ifdef ALAMO_LUA_HAVE_VFS
    const std::string foc = env_or_empty("ALAMO_FOC_DATA");
    if (foc.empty()) {
        std::printf("  19b retail FoC/TR transitions skipped (ALAMO_FOC_DATA unset)\n");
        return;
    }

    // ---- 1. Base FoC Underworld campaign ----
    {
        vfs::VfsConfig cfg;
        cfg.foc_root = foc;
        std::string verr;
        std::unique_ptr<vfs::Vfs> files = vfs::Vfs::create(cfg, &verr);
        CHECK(files != nullptr);
        if (files) {
            const RetailRunOutput cont = run_foc_underworld_track(*files, false);
            const RetailRunOutput sc = run_foc_underworld_track(*files, true);
            CHECK(cont.notices == sc.notices && !cont.notices.empty());
            CHECK(cont.commands == sc.commands && cont.commands.size() == 3);
            CHECK(cont.crcs == sc.crcs && cont.crcs.size() == 3);
            CHECK(cont.modes == sc.modes && cont.modes == (std::vector<uint32_t>{2, 3, 4}));
            CHECK(sc.saves == 3 && sc.stale_gen_rejected >= 2 && sc.stale_mode_rejected >= 2 &&
                  sc.dup_rejected >= 1 && sc.cancelled_waits == 1);
            CHECK(cont.vms_leaked == 0 && cont.vms_created == cont.vms_closed && cont.vms_created >= 2);
            CHECK(sc.vms_leaked == 0 && sc.vms_created == sc.vms_closed && sc.vms_created >= 5);

            std::printf("  [19b retail FoC Underworld trace] notices=%zu cmds=%zu crcs=%zu saves=%u "
                        "stale_gen=%u stale_mode=%u dup=%u cancel=%u vms=%zu/%zu(leaked=%zu)\n",
                        sc.notices.size(), sc.commands.size(), sc.crcs.size(), sc.saves, sc.stale_gen_rejected,
                        sc.stale_mode_rejected, sc.dup_rejected, sc.cancelled_waits, sc.vms_created, sc.vms_closed,
                        sc.vms_leaked);
            for (const std::string& line : sc.trace) std::printf("    %s\n", line.c_str());
        }
    }

    // ---- 2. Unmodified Thrawn's Revenge (workshop 1125571106) ----
    const std::string tr = discover_tr_root(foc);
    if (tr.empty()) {
        std::printf("  19b retail Thrawn's Revenge transitions skipped (workshop 1125571106 not found)\n");
        return;
    }
    {
        vfs::VfsConfig cfg;
        cfg.foc_root = foc;
        cfg.mod_search = {{vfs::ModSearchEntry::Kind::Path, tr}};
        std::string verr;
        std::unique_ptr<vfs::Vfs> files = vfs::Vfs::create(cfg, &verr);
        CHECK(files != nullptr);
        if (files) {
            const RetailRunOutput cont = run_tr_campaign_track(*files, false);
            const RetailRunOutput sc = run_tr_campaign_track(*files, true);
            CHECK(cont.notices == sc.notices && cont.notices.size() >= 15);
            CHECK(cont.commands == sc.commands && cont.commands.size() == 5);
            CHECK(cont.crcs == sc.crcs && cont.crcs.size() == 5);
            CHECK(cont.modes == sc.modes && cont.modes == (std::vector<uint32_t>{2, 3, 4, 5, 6}));
            CHECK(sc.saves == 3 && sc.stale_gen_rejected >= 1 && sc.stale_mode_rejected >= 4 &&
                  sc.dup_rejected >= 1 && sc.cancelled_waits == 1);
            CHECK(cont.vms_leaked == 0 && cont.vms_created == cont.vms_closed && cont.vms_created >= 4);
            CHECK(sc.vms_leaked == 0 && sc.vms_created == sc.vms_closed && sc.vms_created >= 8);

            std::printf("  [19b retail Thrawn's Revenge trace] notices=%zu cmds=%zu crcs=%zu saves=%u "
                        "stale_gen=%u stale_mode=%u dup=%u cancel=%u vms=%zu/%zu(leaked=%zu)\n",
                        sc.notices.size(), sc.commands.size(), sc.crcs.size(), sc.saves, sc.stale_gen_rejected,
                        sc.stale_mode_rejected, sc.dup_rejected, sc.cancelled_waits, sc.vms_created, sc.vms_closed,
                        sc.vms_leaked);
            for (const std::string& line : sc.trace) std::printf("    %s\n", line.c_str());
        }
    }
#endif
}

}  // namespace retail_campaign_1938
