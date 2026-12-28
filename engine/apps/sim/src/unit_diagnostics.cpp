#include "alamo/sim/campaign_battles.hpp"

#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
#include "alamo/sim/battle_ai.hpp"
#endif
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/lua/lua_vm.hpp"
#endif

namespace alamo::sim {

CampaignBattles::UnitDiagnostics CampaignBattles::unit_diagnostics(objects::ObjectId id) const {
    UnitDiagnostics out;
    const auto* mode = host_->modes().top_tactical();
    if (!battle_ || !mode) return out;
    const auto& store = mode->primary();
    const auto handle = store.find(id);
    if (!store.exists(handle)) return out;
#ifdef ALAMO_SIM_HAVE_TACTICAL_AI
    if (ai_) out.ai = ai_->unit_assignment(id);
#endif
#ifdef ALAMO_SIM_HAVE_STORY
    const auto* scripts = host_->object_scripts();
    if (const auto* vm = scripts ? scripts->vm_of(store, handle) : nullptr) {
        out.script = vm->options().script_name;
        if (vm->exit_requested()) out.script += " (exiting)";
        const auto threads = vm->thread_list();
        if (threads.empty()) out.script += " (idle)";
        for (const auto& thread : threads) {
            out.script += "  " + thread.function;
            out.script += thread.killed ? " (ended)" : thread.started ? " (yielded)" : " (pending)";
        }
    }
#endif
    return out;
}

}  // namespace alamo::sim
