#include "alamo/ai/ai_lua_runtime.hpp"

#include <algorithm>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

#include "alamo/core/file_provider.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/lua/ai_bridge.hpp"
#include "alamo/lua/script_loader.hpp"

namespace alamo::ai {

// ---------------------------------------------------------------- Script_ evaluators (AI_GALACTIC_2 §4.4)
lua::LuaVm* ScriptEvaluators::vm(PlanScriptRuntime& runtime, const FileProvider& files, std::string_view name,
                                 std::vector<std::string>& errors) {
    if (const auto it = fast_vms_.find(name); it != fast_vms_.end()) return it->second;
    if (fast_missing_.contains(name)) return nullptr;
    const std::string key = ai_upper_copy(name);
    const std::string path = "Data\\Scripts\\Evaluators\\" + std::string(name) + ".lua";
    std::string err;
    std::unique_ptr<lua::LuaVm> v = runtime.make_vm_from_file(files, std::string(name), path, &err);
    if (!v) {
        const auto [mit, ok] = missing_.insert(key);
        (void)ok;
        fast_missing_.emplace(*mit);
        if (!err.empty()) errors.push_back("evaluator " + std::string(name) + ": " + err);
        return nullptr;
    }
    const auto [vit, ok] = vms_.emplace(key, Loaded{std::string(name), std::move(v)});
    (void)ok;
    fast_vms_.emplace(vit->first, vit->second.vm.get());
    return vit->second.vm.get();
}

bool ScriptEvaluators::evaluate(lua::LuaVm& vm, std::string_view name, std::span<const Param> params, double& out,
                                std::vector<std::string>& errors) {
    // Serial sim-thread callers only: reuse the argument vector across calls.
    thread_local std::vector<lua::AiEventArg> args;
    args.clear();
    for (const Param& p : params)
        if (ai_iequal(p.name, "Parameter_Script_String")) {
            lua::AiEventArg a;
            a.kind = lua::AiEventArg::String;
            if (p.value.kind == ParamValue::Kind::Enum && !p.value.enum_values.empty()) {  // a table of strings is expanded
                for (const std::string& v : p.value.enum_values) {
                    a.text = v;
                    args.push_back(a);
                }
                continue;
            }
            a.text = p.value.text;
            args.push_back(a);
        }
    for (const Param& p : params)
        if (ai_iequal(p.name, "Parameter_Script_Number") && p.value.kind == ParamValue::Kind::Number) {
            lua::AiEventArg a;
            a.kind = lua::AiEventArg::Number;
            a.number = p.value.number;
            args.push_back(a);
        }
    std::string err;
    double v = 0.0;
    const bool ok = lua::call_global_number(vm, "Evaluate", args, v, &err);
    if (!err.empty()) errors.push_back("evaluator " + std::string(name) + ": " + err);
    if (vm.has_function("Evaluator_Clean_Up")) {
        std::string err2;
        lua::call_global_function(vm, "Evaluator_Clean_Up", {}, &err2);
    }
    lua::clear_script_logs(vm);
    if (ok) out = v;
    return ok;
}

bool read_plan_definition(lua::LuaVm& vm, const AiDefinitions& defs, PlanDefinition& out, std::vector<std::string>* diag) {
    const std::string category = lua::global_string(vm, "Category");
    out.goal_types.clear();
    for (const std::string& name : ai_split(category, "|")) {
        const uint32_t g = defs.find_goal(name);
        if (g == kAiNone) {
            if (diag && !ai_iequal(name, "AlwaysOff")) diag->push_back(out.name + ": unknown goal type '" + name + "'");
            continue;
        }
        out.goal_types.push_back(g);
    }
    out.task_forces.clear();
    for (const std::vector<std::string>& tf : lua::global_string_table_list(vm, "TaskForce")) {
        TaskForceDef d;
        if (parse_task_force(tf, d, diag)) out.task_forces.push_back(std::move(d));
    }
    renormalise_percents(out);  // 0x670630 (AI_GALACTIC_2 §1.3)
    out.ignore_target = lua::global_bool(vm, "IgnoreTarget", false);
    out.magic_plan = lua::global_bool(vm, "MagicPlan", false);
    out.magic_plan_stealing = lua::global_bool(vm, "MagicPlanStealing", true);
    out.allow_free_store_units = lua::global_bool(vm, "AllowFreeStoreUnits", true);
    out.allow_engaged_units = lua::global_bool(vm, "AllowEngagedUnits", true);
    out.additional_cost = static_cast<float>(lua::global_number(vm, "AdditionalCost", 0.0));
    out.minimum_cost = static_cast<float>(lua::global_number(vm, "MinimumCost", 0.0));
    out.per_failure_contrast_adjust = static_cast<float>(lua::global_number(vm, "PerFailureContrastAdjust", 0.1));
    out.min_contrast_scale = static_cast<float>(lua::global_number(vm, "MinContrastScale", 1.1));
    out.max_contrast_scale = static_cast<float>(lua::global_number(vm, "MaxContrastScale", 1.5));
    out.required_categories = lua::global_string_array(vm, "RequiredCategories");
    out.pool_count = lua::global_is_nil(vm, "ScriptPoolCount")
                         ? 1
                         : static_cast<int32_t>(lua::global_number(vm, "ScriptPoolCount", 1.0));
    if (out.goal_types.empty()) return false;
    if (out.task_forces.empty()) {
        if (diag) diag->push_back(out.name + ": no TaskForce definitions");
        return false;
    }
    return true;
}

// Whole-file reads of one base provider, remembered (found or not) by the exact path asked for. Binds to the first
// base it is given; any other base is passed through uncached.
class PlanScriptRuntime::ReadCache final : public FileProvider {
public:
    const FileProvider* wrap(const FileProvider* base) {
        if (!base) return nullptr;
        std::unique_lock lock(mutex_);
        if (!base_) base_ = base;
        return base_ == base ? this : base;
    }
    bool read(std::string_view path, std::vector<uint8_t>& out) const override {
        std::shared_ptr<const std::vector<uint8_t>> hit;
        bool known = false;
        {
            std::shared_lock lock(mutex_);
            if (auto it = files_.find(path); it != files_.end()) {
                known = true;
                hit = it->second;
            }
        }
        if (!known) {
            std::vector<uint8_t> bytes;
            if (base_->read(path, bytes)) hit = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
            std::unique_lock lock(mutex_);
            files_.try_emplace(std::string(path), hit);  // a racing job read the same bytes
        }
        if (!hit) {
            out.clear();
            return false;
        }
        out = *hit;
        return true;
    }
    bool exists(std::string_view path) const override { return base_->exists(path); }
    std::string origin(std::string_view path) const override { return base_->origin(path); }

private:
    struct PathHash {
        using is_transparent = void;
        size_t operator()(std::string_view s) const noexcept { return std::hash<std::string_view>{}(s); }
    };
    struct PathEqual {
        using is_transparent = void;
        bool operator()(std::string_view a, std::string_view b) const noexcept { return a == b; }
    };
    mutable std::shared_mutex mutex_;
    const FileProvider* base_ = nullptr;
    mutable std::unordered_map<std::string, std::shared_ptr<const std::vector<uint8_t>>, PathHash, PathEqual> files_;  // null = not found
};

PlanScriptRuntime::PlanScriptRuntime(VmSetup setup) : setup_(std::move(setup)), read_cache_(std::make_shared<ReadCache>()) {}

const FileProvider* PlanScriptRuntime::cached_files(const FileProvider* files) const { return read_cache_->wrap(files); }

std::unique_ptr<lua::LuaVm> PlanScriptRuntime::make_vm(const std::string& name, const std::string& chunk,
                                                        const std::string& chunk_name, std::string* err) {
    ++created_;
    return build_vm(name, chunk, chunk_name, err);
}

std::unique_ptr<lua::LuaVm> PlanScriptRuntime::make_vm_from_file(const FileProvider& files, const std::string& name,
                                                                  const std::string& path, std::string* err, bool* found) {
    std::vector<uint8_t> bytes;
    const bool ok = files.read(path, bytes);
    if (found) *found = ok;
    if (!ok) return nullptr;
    return make_vm(name, std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()), path, err);
}

std::unique_ptr<lua::LuaVm> PlanScriptRuntime::build_vm(const std::string& name, const std::string& chunk,
                                                         const std::string& chunk_name, std::string* err,
                                                         bool legacy_require, uint64_t* blocked_calls, bool blocked) const {
    lua::LuaVmOptions opt;
    opt.script_name = name;
    opt.legacy_require = legacy_require;
    lua::LuaHost host = setup_.host ? setup_.host() : lua::LuaHost{};
    host.files = read_cache_->wrap(host.files);
    auto vm = std::make_unique<lua::LuaVm>(host, opt);
    if (blocked) vm->set_bindings_blocked(true);  // before anything runs in it
    if (setup_.prepare) setup_.prepare(*vm);
    std::string e;
    const bool ok = vm->run(chunk, chunk_name, &e);
    if (blocked_calls) *blocked_calls = vm->blocked_calls();
    if (!ok) {
        if (err) *err = name + ": " + e;
        return nullptr;
    }
    return vm;
}

std::unique_ptr<lua::LuaVm> PlanScriptRuntime::build_load_vm(const std::string& source, const AiDefinitions& defs,
                                                              PlanDefinition& def, bool* def_ok, std::vector<std::string>* diag,
                                                              bool legacy_require, uint64_t* blocked_calls, bool blocked) const {
    const std::string& path = def.file;
    std::string err;
    std::unique_ptr<lua::LuaVm> vm = build_vm(def.name, source, path, &err, legacy_require, blocked_calls, blocked);
    if (!vm) {
        if (diag) diag->push_back(err);
        return nullptr;
    }
    lua::set_bool_global(*vm, "PlanDefinitionLoad", true);
    const bool defined = vm->call("Base_Definitions", &err);
    if (blocked_calls) *blocked_calls = vm->blocked_calls();
    if (!defined) {
        if (diag) diag->push_back(path + ": Base_Definitions: " + err);
        return nullptr;
    }
    for (uint32_t f = 0; f < std::size(kPlanFolders); ++f) {
        const std::string folder = kPlanFolders[f];
        if (path.size() > folder.size() && ai_iequal(std::string_view(path).substr(0, folder.size()), folder) &&
            path.find('\\', folder.size()) == std::string::npos)
            def.folder = f;
    }
    *def_ok = read_plan_definition(*vm, defs, def, diag);
    if (*def_ok) lua::clear_script_logs(*vm);
    return vm;
}

void PlanScriptRuntime::build_path(const FileProvider& files, const std::string& path, const AiDefinitions& defs, Built& b,
                                   std::vector<uint8_t>& bytes, bool blocked) const {
    if (!files.read(path, bytes)) return;
    b.read = true;
    b.name = file_base_name(path);
    b.source.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    b.def.name = b.name;
    b.def.file = path;
    b.vm = build_load_vm(b.source, defs, b.def, &b.def_ok, &b.diag, false, &b.blocked_calls, blocked);
}

size_t PlanScriptRuntime::load(const FileProvider& files, const std::vector<std::string>& paths, const AiDefinitions& defs,
                               PlanLibrary& library, std::vector<std::string>* diag, const ParallelFor& pf) {
    // each path's load VM (read, chunk, Base_Definitions, definition globals) is built on its own job: per-path
    // outputs, nothing outside the new VM is written. The jobs block the engine bindings (#2037): the shipped plans'
    // chunks and Definitions() only set their own globals and call the load-safe bindings, but a mod's plan may call
    // GlobalValue.Set or another host binding while it loads, and two jobs would race on the host. Such a path is
    // built again below on this thread, in path order, with its bindings live. The results are committed in path
    // order on this thread, which takes the VMs over, so the library, the pools, vms_created() and the diagnostics
    // are the serial ones.
    std::vector<Built> built(paths.size());
    pf(static_cast<uint32_t>(paths.size()), 1, [&](uint32_t begin, uint32_t end) {
        std::vector<uint8_t> bytes;
        for (uint32_t i = begin; i < end; ++i) build_path(files, paths[i], defs, built[i], bytes, true);
    });
    std::vector<uint8_t> bytes;
    for (size_t i = 0; i < paths.size(); ++i) {
        Built& b = built[i];
        if (b.vm) b.vm->claim_ownership();  // a job worker made it; that job has finished
        if (b.blocked_calls == 0) {
            if (b.vm) b.vm->set_bindings_blocked(false);
            continue;
        }
        b = Built{};
        build_path(files, paths[i], defs, b, bytes);
    }
    return commit(paths, built, library, diag);
}

namespace {
bool same_host(const lua::LuaHost& a, const lua::LuaHost& b) {
    return a.store == b.store && a.types == b.types && a.rng == b.rng && a.multiplayer == b.multiplayer &&
           a.campaign == b.campaign && a.files == b.files && a.presentation == b.presentation &&
           a.fallback_values == b.fallback_values;
}
}  // namespace

size_t PlanScriptRuntime::load(PlanPrebuild& ahead, const FileProvider& files, const std::vector<std::string>& paths,
                               const AiDefinitions& defs, PlanLibrary& library, std::vector<std::string>* diag,
                               const ParallelFor& pf) {
    ahead.finish(pf);
    std::vector<Built> built = std::move(ahead.built_);
    ahead.built_.clear();
    bool usable = !ahead.spent_ && setup_.rebind && entries_.empty() && created_ == 0 && ahead.files_ == &files &&
                  ahead.defs_ == &defs && ahead.paths_ == paths && built.size() == paths.size() &&
                  same_host(setup_.host ? setup_.host() : lua::LuaHost{}, ahead.host_);
    ahead.spent_ = true;
    for (const Built& b : built) usable = usable && b.blocked_calls == 0;
    if (!usable) {
        for (Built& b : built)
            if (b.vm) b.vm->claim_ownership();  // background job finished; reclaim onto joining thread before close
        built.clear();  // the stand-in VMs go (they never ran on this thread's hosts)
        return load(files, paths, defs, library, diag, pf);
    }
    // the VMs' host.files is the prebuild's read cache: this runtime's from now on (it has built no VM yet)
    read_cache_ = ahead.runtime_->read_cache_;
    ahead.taken_ = true;
    for (Built& b : built)
        if (b.vm) {
            b.vm->claim_ownership();  // a background job made it; that job has finished
            b.vm->set_bindings_blocked(false);
            setup_.rebind(*b.vm);
        }
    return commit(paths, built, library, diag);
}

size_t PlanScriptRuntime::commit(const std::vector<std::string>& paths, std::vector<Built>& built, PlanLibrary& library,
                                 std::vector<std::string>* diag) {
    size_t loaded = 0;
    for (size_t i = 0; i < paths.size(); ++i) {
        const std::string& path = paths[i];
        Built& b = built[i];
        if (b.vm) b.vm->claim_ownership();  // a job worker made it; that job has finished
        if (!b.read) {
            if (diag) diag->push_back(path + ": cannot read");
            continue;
        }
        if (library.find(b.name) != kAiNone) {  // the VM built for a duplicate is dropped (the serial load made none)
            if (diag) diag->push_back(path + ": duplicate plan name " + b.name + " (first kept)");
            continue;
        }
        ++created_;
        if (diag) diag->insert(diag->end(), b.diag.begin(), b.diag.end());
        if (!b.vm || !b.def_ok) continue;
        Entry e;
        e.name = b.name;
        e.file = path;
        e.source = std::move(b.source);
        e.pool_count = b.def.pool_count;
        if (e.pool_count != 0) {
            e.pristine = b.vm.get();
            e.free.push_back(std::move(b.vm));
        }
        library.plans.push_back(std::move(b.def));
        entries_.push_back(std::move(e));
        ++loaded;
    }
    return loaded;
}

PlanPrebuild::PlanPrebuild(lua::LuaHost host, std::function<void(lua::LuaVm&)> prepare, const FileProvider& files,
                           std::vector<std::string> paths, const AiDefinitions& defs, const BackgroundStart& background)
    : host_(host), files_(&files), paths_(std::move(paths)), defs_(&defs) {
    PlanScriptRuntime::VmSetup s;
    s.host = [host] { return host; };
    s.prepare = [prepare = std::move(prepare)](lua::LuaVm& vm) {
        vm.set_bindings_blocked(true);  // before anything runs in it
        if (prepare) prepare(vm);
    };
    runtime_ = std::make_unique<PlanScriptRuntime>(std::move(s));
    built_.resize(paths_.size());
    claimed_ = std::make_unique<std::atomic<bool>[]>(paths_.size());
    waits_.reserve(paths_.size());
    for (size_t i = 0; i < paths_.size(); ++i) {
        if (!background) {
            build(i);
            continue;
        }
        if (std::function<void()> w = background([this, i] { build(i); })) waits_.push_back(std::move(w));
    }
}

PlanPrebuild::~PlanPrebuild() {
    for (size_t i = 0; i < paths_.size(); ++i) claimed_[i].store(true, std::memory_order_relaxed);  // queued jobs skip
    wait();
    for (PlanScriptRuntime::Built& b : built_)
        if (b.vm) b.vm->claim_ownership();  // reclaim any finished worker-built VMs before destroying on this thread
}

void PlanPrebuild::build(size_t i) {
    if (claimed_[i].exchange(true, std::memory_order_acq_rel)) return;
    std::vector<uint8_t> bytes;
    runtime_->build_path(*files_, paths_[i], *defs_, built_[i], bytes);  // per-path outputs; the read cache is thread-safe
}

void PlanPrebuild::finish(const ParallelFor& pf) {
    pf(static_cast<uint32_t>(paths_.size()), 1, [this](uint32_t begin, uint32_t end) {
        for (uint32_t i = begin; i < end; ++i) build(i);
    });
    wait();
}

void PlanPrebuild::wait() {
    for (std::function<void()>& w : waits_) w();
    waits_.clear();
}

std::unique_ptr<lua::LuaVm> PlanScriptRuntime::acquire(uint32_t plan, std::string* err) {
    if (plan >= entries_.size()) return nullptr;
    Entry& e = entries_[plan];
    if (!e.free.empty()) {
        std::unique_ptr<lua::LuaVm> vm = std::move(e.free.back());
        e.free.pop_back();
        if (vm.get() == e.pristine) {
            e.pristine = nullptr;
            e.digest_known = false;
        }
        return vm;
    }
    if (!e.staged.empty()) {
        std::unique_ptr<lua::LuaVm> vm = std::move(e.staged.back());
        e.staged.pop_back();
        if (total_staged_ > 0) --total_staged_;
        ++created_;
        return vm;
    }
    return fresh(plan, err);
}

void PlanScriptRuntime::prepare_fresh(std::span<const uint32_t> plans, const ParallelFor& pf) {
    if (!pf || plans.size() < 2) return;
    // limit: dynamic total staged pristine plan VM budget across all plans
    constexpr size_t kMaxTotalStaged = 32;
    // limit: guard (cap cached pristine staged VMs per plan across commits)
    constexpr size_t kMaxStagedPerPlan = 4;
    std::vector<uint32_t> need;
    need.reserve(plans.size());
    std::unordered_map<uint32_t, size_t> avail;
    std::unordered_map<uint32_t, size_t> planned_staged;
    for (const uint32_t plan : plans) {
        if (plan >= entries_.size()) continue;
        const Entry& en = entries_[plan];
        const auto it = avail.try_emplace(plan, en.free.size() + en.staged.size()).first;
        if (it->second > 0) {
            --it->second;
            continue;
        }
        size_t& ps = planned_staged[plan];
        if (en.staged.size() + ps >= kMaxStagedPerPlan || need.size() >= kMaxTotalStaged) continue;
        ++ps;
        need.push_back(plan);
    }
    if (need.size() < 2) return;
    lua::LuaHost base_host = setup_.host ? setup_.host() : lua::LuaHost{};
    base_host.files = read_cache_->wrap(base_host.files);
    std::vector<std::unique_ptr<lua::LuaVm>> built(need.size());
    pf(static_cast<uint32_t>(need.size()), 1, [this, &need, &built, base_host](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            const Entry& en = entries_[need[i]];
            lua::LuaVmOptions opt;
            opt.script_name = en.name;
            auto vm = std::make_unique<lua::LuaVm>(base_host, opt);
            vm->set_bindings_blocked(true);
            if (setup_.prepare) setup_.prepare(*vm);
            std::string ce;
            if (!vm->run(en.source, en.file, &ce) || vm->blocked_calls() != 0) continue;
            if (!vm->call("Base_Definitions", &ce) || vm->blocked_calls() != 0) continue;
            built[i] = std::move(vm);
        }
    });
    const auto evict_other = [this, &avail]() -> bool {
        for (uint32_t idx = 0; idx < static_cast<uint32_t>(entries_.size()); ++idx) {
            if (entries_[idx].staged.empty() || avail.contains(idx)) continue;
            entries_[idx].staged.pop_back();
            if (total_staged_ > 0) --total_staged_;
            return true;
        }
        return false;
    };
    for (size_t i = 0; i < need.size(); ++i) {
        if (!built[i]) continue;
        built[i]->claim_ownership();
        built[i]->set_bindings_blocked(false);
        Entry& en = entries_[need[i]];
        if (en.staged.size() >= kMaxStagedPerPlan) continue;
        while (total_staged_ >= kMaxTotalStaged && evict_other()) {}
        if (total_staged_ < kMaxTotalStaged) {
            en.staged.push_back(std::move(built[i]));
            ++total_staged_;
        }
    }
}

void PlanScriptRuntime::clear_staged() {
    for (Entry& e : entries_) e.staged.clear();
    total_staged_ = 0;
}

void PlanScriptRuntime::claim_vms() {
    for (Entry& e : entries_)
        for (auto* vms : {&e.free, &e.staged})
            for (std::unique_ptr<lua::LuaVm>& vm : *vms)
                if (vm) vm->claim_ownership();
}

std::unique_ptr<lua::LuaVm> PlanScriptRuntime::fresh(uint32_t plan, std::string* err) {
    if (plan >= entries_.size()) return nullptr;
    const Entry& e = entries_[plan];
    std::unique_ptr<lua::LuaVm> vm = make_vm(e.name, e.source, e.file, err);
    if (!vm) return nullptr;
    std::string ce;
    if (!vm->call("Base_Definitions", &ce)) {
        if (err) *err = e.name + ": Base_Definitions: " + ce;
        return nullptr;
    }
    return vm;
}

std::unique_ptr<lua::LuaVm> PlanScriptRuntime::blank_vm(const std::string& name) {
    lua::LuaVmOptions opt;
    opt.script_name = name;
    lua::LuaHost host = setup_.host ? setup_.host() : lua::LuaHost{};
    host.files = read_cache_->wrap(host.files);
    auto vm = std::make_unique<lua::LuaVm>(host, opt);
    if (setup_.prepare) setup_.prepare(*vm);
    return vm;
}

void PlanScriptRuntime::take_vms(std::vector<std::unique_ptr<lua::LuaVm>>& out) {
    for (Entry& e : entries_) {
        for (auto* vms : {&e.free, &e.staged}) {
            for (std::unique_ptr<lua::LuaVm>& vm : *vms) out.push_back(std::move(vm));
            vms->clear();
        }
        e.pristine = nullptr;
        e.digest_known = false;
    }
    total_staged_ = 0;
}

void PlanScriptRuntime::restore_pools(std::vector<std::vector<std::unique_ptr<lua::LuaVm>>> pools, size_t created,
                                      std::vector<std::unique_ptr<lua::LuaVm>> pristine_from) {
    clear_staged();
    for (size_t i = 0; i < entries_.size(); ++i) {
        Entry& e = entries_[i];
        std::vector<std::unique_ptr<lua::LuaVm>> next = i < pools.size() ? std::move(pools[i]) : decltype(e.free){};
        std::unique_ptr<lua::LuaVm> kept;  // the pristine VM, while no null entry has taken it
        if (i < pristine_from.size() && pristine_from[i]) {  // a pre-mcx6 save's pristine VM (legacy_pristine)
            kept = std::move(pristine_from[i]);
            e.pristine = kept.get();
            e.digest_known = false;
        } else {
            for (std::unique_ptr<lua::LuaVm>& vm : e.free)
                if (vm && vm.get() == e.pristine) kept = std::move(vm);
        }
        bool named = false;
        for (std::unique_ptr<lua::LuaVm>& slot : next)
            if (!slot && kept) {
                slot = std::move(kept);
                named = true;
            }
        std::erase_if(next, [](const std::unique_ptr<lua::LuaVm>& vm) { return !vm; });
        if (!named) {
            e.pristine = nullptr;
            e.digest_known = false;
        }
        e.free = std::move(next);  // the old pool's other VMs (and an unnamed pristine one) are destroyed
    }
    created_ = created;
}

const lua::LuaVm* PlanScriptRuntime::pristine(uint32_t plan) const {
    return plan < entries_.size() ? entries_[plan].pristine : nullptr;
}

namespace {
uint64_t vm_digest(const lua::LuaVm& vm) {
    ByteWriter w;
    vm.write(w);
    StateHasher h;
    h.bytes(w.bytes().data(), w.size());
    return h.digest();
}
}  // namespace

uint64_t PlanScriptRuntime::pristine_digest(uint32_t plan) const {
    if (plan >= entries_.size() || !entries_[plan].pristine) return 0;
    const Entry& e = entries_[plan];
    if (!e.digest_known) {
        e.digest = vm_digest(*e.pristine);
        e.digest_known = true;
    }
    return e.digest;
}

std::unique_ptr<lua::LuaVm> PlanScriptRuntime::legacy_pristine(uint32_t plan, const AiDefinitions& defs, uint64_t digest) const {
    if (plan >= entries_.size()) return nullptr;
    const Entry& e = entries_[plan];
    PlanDefinition def;
    def.name = e.name;
    def.file = e.file;
    bool def_ok = false;
    std::unique_ptr<lua::LuaVm> vm = build_load_vm(e.source, defs, def, &def_ok, nullptr, true);
    if (!vm || !def_ok || vm_digest(*vm) != digest) return nullptr;
    return vm;
}

std::unique_ptr<lua::LuaVm> PlanScriptRuntime::release(uint32_t plan, std::unique_ptr<lua::LuaVm> vm) {
    if (!vm || plan >= entries_.size()) return vm;
    Entry& e = entries_[plan];
    lua::reset_script_threads(*vm);
    std::string err;
    vm->call("Flush_G", &err);
    lua::install_global_value_table(*vm);
    vm->call("Base_Definitions", &err);
    lua::clear_script_logs(*vm);
    const size_t cap = e.pool_count <= 0 ? 0 : static_cast<size_t>(e.pool_count);
    if (e.free.size() >= cap) return vm;
    vm->clear_transient_ai_caches();
    vm->prune_dead_object_wrappers();
    vm->collect_garbage();
    e.free.push_back(std::move(vm));
    return nullptr;
}

size_t PlanScriptRuntime::pooled(uint32_t plan) const { return plan < entries_.size() ? entries_[plan].free.size() : 0; }

void append_script_errors(const lua::LuaVm& vm, const std::string& prefix, std::vector<std::string>& out) {
    for (const std::string& e : vm.errors()) out.push_back(prefix + e);
    for (const std::string& m : vm.messages())
        if (m.starts_with("SCRIPT ERROR")) out.push_back(prefix + m);
}

std::unique_ptr<lua::LuaVm> start_free_store_vm(PlanScriptRuntime& runtime, const FileProvider& files, const std::string& script,
                                                lua::AiScriptHost* host, int32_t script_id, bool galactic, int32_t player,
                                                const std::function<void(lua::LuaVm&)>& before_thread,
                                                std::vector<std::string>* diagnostics) {
    // mcx6 t07 (legacy docs/re/LUA_API.md "Script lookup and require"): a name from XML loads whichever LUA_PATH entry exists first
    // (NAME.lua then NAME.lc in the install folder, then in each script root in order), .lc included.
    std::vector<uint8_t> bytes;
    // through the runtime's read cache: a control switch starts a free store per player (Thrawn's Revenge: ~20 in a
    // tick), each reading the same script
    const FileProvider* cached = runtime.cached_files(&files);
    const std::string path = lua::read_script(cached ? *cached : files, script, bytes);
    std::string err;
    std::unique_ptr<lua::LuaVm> vm =
        path.empty() ? nullptr : runtime.make_vm(script, std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()), path, &err);
    if (!vm) {
        if (diagnostics) diagnostics->push_back(!path.empty() ? err : "Data\\Scripts\\FreeStore\\" + script + ".lua: not found");
        return nullptr;
    }
    lua::attach_ai_host(*vm, host, script_id);
    vm->call("Base_Definitions", &err);
    lua::set_free_store_global(*vm, script_id, galactic);
    lua::set_player_global(*vm, "PlayerObject", player);
    lua::set_number_global(*vm, "LastService", 0.0);
    lua::set_number_global(*vm, "LastUnitService", 0.0);
    if (before_thread) before_thread(*vm);
    vm->create_thread("main");
    return vm;
}

std::vector<std::string> list_plan_files(const std::function<std::vector<std::string>(std::string_view)>& list) {
    std::vector<std::string> out;
    for (const char* folder : kPlanFolders) {
        std::vector<std::string> files = list(std::string(folder) + "*.lua");
        // Only direct children of the folder (Data\Scripts\AI\*.lua must not take SpaceMode\ files).
        std::vector<std::string> direct;
        const size_t n = std::string_view(folder).size();
        for (std::string& f : files)
            if (f.size() > n && f.find('\\', n) == std::string::npos && f.find('/', n) == std::string::npos)
                direct.push_back(std::move(f));
        // mcx3 t13 (MCX4_GAL2_RE_ANSWERS Q6 / legacy docs/re/UI.md §9.2): the plan scan 0x4e7e30 loads in the find's order, which the
        // lister keeps (a Vfs lists loose files, then MEG records in stored order), so no re-sort here.
        for (std::string& f : direct) out.push_back(std::move(f));
    }
    return out;
}

}  // namespace alamo::ai
