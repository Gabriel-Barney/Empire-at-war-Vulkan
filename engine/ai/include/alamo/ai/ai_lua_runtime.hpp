// AI framework, Lua side (library alamo_ai_lua): plan-script loading and the script pool
// (legacy docs/re/AI_GALACTIC.md §1.9.1, §1.9.4). Shared by the galactic AI and the tactical AI (A1).
//
// LOADING (0x4e7e30 / 0x4e7170) [H]: every *.lua of the plan folders (kPlanFolders order; within a folder in the
// lister's order, list_plan_files) is run in a fresh VM; then PlanDefinitionLoad = true and Base_Definitions() (PGAICommands:
// defaults, Set_Contrast_Values(), Definitions()); the definition globals are read (read_plan_definition).
// The plan name is the file base name. A plan whose Category names no known goal type is discarded.
//
// POOL (0x244170 / 0x2488e0) [H]: ScriptPoolCount missing = 1 instance, N = N, 0 = not poolable. The load VM
// is the first pooled instance [port: further instances are created on demand, not preloaded - the same
// script state either way]. Release: kill the threads, Flush_G(), Base_Definitions(), back to the pool
// (pool-safe userdata globals survive Flush_G, as in the original).
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "alamo/ai/ai_definitions.hpp"
#include "alamo/ai/ai_plans.hpp"
#include "alamo/ai/perception_equations.hpp"
#include "alamo/core/parallel.hpp"
#include "alamo/lua/lua_vm.hpp"

namespace alamo::lua {
class AiScriptHost;
}

namespace alamo::ai {

// Reads the plan-definition globals of a VM after Base_Definitions (Category, TaskForce, IgnoreTarget, ...).
// False when the plan has no known goal type or no task force.
bool read_plan_definition(lua::LuaVm& vm, const AiDefinitions& defs, PlanDefinition& out, std::vector<std::string>* diag);

class PlanPrebuild;

class PlanScriptRuntime {
public:
    struct VmSetup {
        std::function<lua::LuaHost()> host;            // store / types / rng / files for new VMs
        std::function<void(lua::LuaVm&)> prepare;      // attach families (players world, AI host, ...)
        // #109: points a VM that prepare() of a PlanPrebuild's stand-in setup attached at this setup's hosts instead,
        // without changing its heap (the same registry keys, new pointers: lua::rebind_ai_host and the attach_* calls
        // of the other families). Without it, load(PlanPrebuild&, ...) always loads in place.
        std::function<void(lua::LuaVm&)> rebind;
    };
    explicit PlanScriptRuntime(VmSetup setup);

    // Loads `paths` (already in load order). Appends to `library`. The paths' load VMs are built through
    // `pf` (one job per path, committed in path order: the result does not depend on it); `files` must allow
    // concurrent reads (the VFS and DirectoryProvider do). The jobs run with the engine bindings blocked (#2037: a
    // load-time GlobalValue.Set or other host call from two jobs would race); a path whose script made such a call is
    // built again on this thread, in path order, with its bindings live.
    size_t load(const FileProvider& files, const std::vector<std::string>& paths, const AiDefinitions& defs,
                PlanLibrary& library, std::vector<std::string>* diag, const ParallelFor& pf = serial_for);
    // #109: the same load, taking over the VMs `ahead` built for it (PlanPrebuild): waits for its jobs, then commits
    // them as load() commits its own, after rebind() points each at this setup's hosts. The result (library, pools,
    // pristine digests, vms_created(), diagnostics) is the one load(files, paths, ...) gives. `ahead` is used only when
    // it was started for these files, paths and definitions with this setup's host values, this runtime has loaded
    // nothing yet, and none of its scripts made an engine call while it was built (they ran without hosts); otherwise
    // its VMs are dropped and this loads in place. Either way `ahead` is spent.
    size_t load(PlanPrebuild& ahead, const FileProvider& files, const std::vector<std::string>& paths, const AiDefinitions& defs,
                PlanLibrary& library, std::vector<std::string>* diag, const ParallelFor& pf = serial_for);
    // A VM of `plan` (pooled or fresh, Base_Definitions already run). nullptr on a script error.
    std::unique_ptr<lua::LuaVm> acquire(uint32_t plan, std::string* err = nullptr);
    // Back to the pool. Returns the VM when it is not poolable or the pool is full: the caller closes it.
    std::unique_ptr<lua::LuaVm> release(uint32_t plan, std::unique_ptr<lua::LuaVm> vm);
    size_t pooled(uint32_t plan) const;
    size_t vms_created() const { return created_; }

    // `files` behind this runtime's read cache (the provider its VMs read through), or `files` itself when the cache
    // serves another provider.
    const FileProvider* cached_files(const FileProvider* files) const;
    // A fresh VM running `chunk` (a whole script file) with `name`; prepare() applied first.
    std::unique_ptr<lua::LuaVm> make_vm(const std::string& name, const std::string& chunk, const std::string& chunk_name,
                                        std::string* err);
    // Reads `path` from `files` and runs it with make_vm (chunk name = the path; counted only when the file was read).
    // Null when the file is missing (`*found` = false, `err` untouched) or the chunk fails (`err` set).
    std::unique_ptr<lua::LuaVm> make_vm_from_file(const FileProvider& files, const std::string& name, const std::string& path,
                                                  std::string* err, bool* found = nullptr);

    // ---- N1 save / load (GalacticAiWorld::write / read drive these) ----
    size_t plan_count() const { return entries_.size(); }
    const std::string& plan_name(uint32_t plan) const { return entries_[plan].name; }
    // The pooled VMs of `plan`, pool order (back = the next acquire).
    const std::vector<std::unique_ptr<lua::LuaVm>>& pool(uint32_t plan) const { return entries_[plan].free; }
    // A VM to restore a saved Lua state into (LuaVm::read): the setup's host, script name `name`, prepare() applied,
    // no chunk run. Not counted in vms_created().
    std::unique_ptr<lua::LuaVm> blank_vm(const std::string& name);
    // A new instance of `plan` as acquire() makes one when its pool is empty (chunk + Base_Definitions).
    std::unique_ptr<lua::LuaVm> fresh(uint32_t plan, std::string* err = nullptr);
    // Pre-builds the fresh VMs that upcoming acquire() calls for `plans` will need (beyond each plan's free pool)
    // in parallel on `pf` when >= 2 fresh VMs are needed. Preserves exact vms_created(), pool contents, and Lua heaps.
    void prepare_fresh(std::span<const uint32_t> plans, const ParallelFor& pf);
    void clear_staged();
    // LuaVm::claim_ownership for every pooled and staged VM: the calling thread runs the scripts from here on.
    void claim_vms();
    // Replaces every pool (one vector per plan, plan order) and the created counter. A null entry stands for this
    // runtime's pristine(plan) VM, which is kept there (and stays pristine); every other VM of the old pools is destroyed.
    // `pristine_from` (indexed by plan, may be shorter): a non-null VM there (legacy_pristine) becomes the plan's
    // pristine VM in place of this runtime's own, at its null entry; the old one is destroyed.
    void restore_pools(std::vector<std::vector<std::unique_ptr<lua::LuaVm>>> pools, size_t created,
                       std::vector<std::unique_ptr<lua::LuaVm>> pristine_from = {});
    void set_vms_created(size_t created) { created_ = created; }  // undoes the count of VMs a failed load made
    // Teardown: moves every pooled and staged VM to the end of `out` (plan order, pool order) and empties the pools.
    void take_vms(std::vector<std::unique_ptr<lua::LuaVm>>& out);
    // N1 save size: the VM load() pooled for `plan` while it has never been acquired - pooled VMs only run between
    // acquire and release, so it is still exactly as load() left it, and every session rebuilt from the same data
    // holds the same one. Null when there is none. A save names it (by plan and pristine_digest) instead of storing
    // its image; the reader keeps its own after checking the digest.
    const lua::LuaVm* pristine(uint32_t plan) const;
    // StateHasher digest of pristine(plan)'s LuaVm::write image (0 without one): computed on first use, then cached
    // (the VM does not change while it stays pristine). Owner thread of the VMs only.
    uint64_t pristine_digest(uint32_t plan) const;
    // mcx6 t07 [port]: a save written before mcx6 names a pristine VM that load() built with the old require
    // (lua::LuaVmOptions::legacy_require), so its digest is not pristine_digest(plan). This rebuilds that VM the way
    // load() made it then and returns it when its digest is `digest` (null otherwise: the save is refused as before).
    // The reader hands it to restore_pools (pristine_from), so the restored session holds the same heap as the saved
    // one and names it by the same digest when it saves again.
    std::unique_ptr<lua::LuaVm> legacy_pristine(uint32_t plan, const AiDefinitions& defs, uint64_t digest) const;

private:
    friend class PlanPrebuild;
    // one path's load result (load()'s jobs, PlanPrebuild's jobs)
    struct Built {
        bool read = false;
        std::string name, source;
        std::unique_ptr<lua::LuaVm> vm;  // null when the chunk or Base_Definitions failed
        PlanDefinition def;
        bool def_ok = false;
        std::vector<std::string> diag;   // this path's messages after the duplicate test
        uint64_t blocked_calls = 0;      // engine calls refused while it was built (PlanPrebuild's test)
    };
    // blocked: the VM runs with its engine bindings blocked (lua::LuaVm::set_bindings_blocked) and b.blocked_calls
    // counts the calls it refused (load()'s parallel jobs, PlanPrebuild's jobs).
    void build_path(const FileProvider& files, const std::string& path, const AiDefinitions& defs, Built& b,
                    std::vector<uint8_t>& bytes, bool blocked = false) const;
    // the results committed in path order on this thread (load()'s serial part)
    size_t commit(const std::vector<std::string>& paths, std::vector<Built>& built, PlanLibrary& library,
                  std::vector<std::string>* diag);
    struct Entry {
        std::string name, file, source;
        int32_t pool_count = 1;
        std::vector<std::unique_ptr<lua::LuaVm>> free;
        std::vector<std::unique_ptr<lua::LuaVm>> staged;  // transient parallel-built fresh VMs, never saved/hashed
        const lua::LuaVm* pristine = nullptr;  // in `free`, or null (cleared when acquired)
        mutable uint64_t digest = 0;           // pristine_digest() cache
        mutable bool digest_known = false;
    };
    // make_vm without the count: safe on any thread while setup_ is (load's jobs).
    std::unique_ptr<lua::LuaVm> build_vm(const std::string& name, const std::string& chunk, const std::string& chunk_name,
                                         std::string* err, bool legacy_require = false, uint64_t* blocked_calls = nullptr,
                                         bool blocked = false) const;
    // load()'s VM of one plan file: the chunk, PlanDefinitionLoad, Base_Definitions, the definition read (`def`, which
    // carries name and file; `*def_ok`), the logs cleared on success. Null when the chunk or Base_Definitions failed.
    std::unique_ptr<lua::LuaVm> build_load_vm(const std::string& source, const AiDefinitions& defs, PlanDefinition& def,
                                              bool* def_ok, std::vector<std::string>* diag, bool legacy_require,
                                              uint64_t* blocked_calls = nullptr, bool blocked = false) const;
    VmSetup setup_;
    // the files the VMs' require / dofile / loadfile read (host.files), cached for every VM of this runtime:
    // one plan load requires the same libraries in every plan VM, each through up to 22 script-root lookups. Bytes
    // only (each VM still parses its own chunk), so a VM is the same with or without it. Safe for load()'s jobs.
    class ReadCache;
    std::shared_ptr<ReadCache> read_cache_;
    std::vector<Entry> entries_;  // by plan index
    size_t created_ = 0;
    size_t total_staged_ = 0;
};

// #109 (opt3f t01): a plan load started before the runtime that will own its VMs exists, so the Lua parse of the plan
// libraries (the first battle tick's largest AI cost) runs on background jobs while the battle is set up. Each path's
// load VM is built as load() builds it (one Background job per path), from a stand-in setup: `host` is the owner's host
// values (they must already exist; the owner's load compares them), `prepare` attaches the owner's families with
// stand-in pointers. The VMs run with their engine bindings blocked (lua::LuaVm::set_bindings_blocked): nothing reaches
// a stand-in, and a script that needs an engine call at load sends the owner's load back to building in place. The
// shipped plans' chunks and Base_Definitions only set their own globals.
//
// A VM's saved image is its whole heap (vm_persist.cpp), and a registry attachment is saved by key with its pointer
// re-taken on read: built with the same host values and the same attachment keys, a prebuilt VM is the heap the owner's
// load would have built, byte for byte (pristine digests, saves and CRCs unchanged).
class PlanPrebuild {
public:
    // fn runs as one background job; the returned function waits for it (jobs::make_background_start). Empty: inline.
    using BackgroundStart = std::function<std::function<void()>(std::function<void()>)>;
    // Starts the jobs. `files` and `defs` must outlive this object; `files` must allow concurrent reads.
    PlanPrebuild(lua::LuaHost host, std::function<void(lua::LuaVm&)> prepare, const FileProvider& files,
                 std::vector<std::string> paths, const AiDefinitions& defs, const BackgroundStart& background);
    ~PlanPrebuild();  // the queued jobs skip their path; waits for the running ones
    PlanPrebuild(const PlanPrebuild&) = delete;
    PlanPrebuild& operator=(const PlanPrebuild&) = delete;
    bool taken() const { return taken_; }  // a load(PlanPrebuild&, ...) committed these VMs (false: it loaded in place)

private:
    // a path is built once, by whichever claims it first: its background job, or finish() when the owner needs the
    // VMs before the background jobs (capped at half the workers) got to it.
    void build(size_t i);
    void finish(const ParallelFor& pf);  // the unclaimed paths through `pf`, then waits for the jobs
    void wait();

    friend class PlanScriptRuntime;
    lua::LuaHost host_;
    const FileProvider* files_;
    std::vector<std::string> paths_;
    const AiDefinitions* defs_;
    std::unique_ptr<PlanScriptRuntime> runtime_;  // the stand-in setup and the read cache the VMs' host.files point at
    std::vector<PlanScriptRuntime::Built> built_;
    std::unique_ptr<std::atomic<bool>[]> claimed_;
    std::vector<std::function<void()>> waits_;
    bool spent_ = false;
    bool taken_ = false;
};

// Script_<File>.Evaluate perception evaluators (AI_GALACTIC_2 §4.4, AI_GALACTIC_TOKENS §(b)) [H], shared by the galactic
// and the tactical AI (AI_TACTICAL_PERCEPTION: Script_ references unchanged in tactical):
//   * Data/Scripts/Evaluators/<File>.lua is loaded once, on first use [port: lazily, not by a folder scan at start - the
//     same instance either way], as ONE shared Lua instance for every AI player of the owning AI world [port: one per
//     world; the original's instance is shared by all modes too, but the port's worlds own their VMs];
//   * no cache; the host sets `PlayerObject` (Self) and `Target` (the context target, nil without one) on vm(), then
//     evaluate() calls Evaluate(<Parameter_Script_String values in order, a [A|B] list expanded>,
//     <Parameter_Script_Number>) and Evaluator_Clean_Up(); only a Lua number result succeeds.
//   * Script globals persist across calls and players. Serial sim-thread callers only.
class ScriptEvaluators {
public:
    // The shared VM of `name` (case-insensitive), loaded through `runtime` (its prepare() attaches the host families)
    // on first use; nullptr when the file is missing or fails to load (remembered; the load error goes to `errors`).
    lua::LuaVm* vm(PlanScriptRuntime& runtime, const FileProvider& files, std::string_view name, std::vector<std::string>& errors);
    // Evaluate(args...) then Evaluator_Clean_Up() on `vm`; clears the script logs. False (and `out` untouched) unless
    // Evaluate returned a Lua number. Script errors go to `errors`.
    static bool evaluate(lua::LuaVm& vm, std::string_view name, std::span<const Param> params, double& out,
                         std::vector<std::string>& errors);
    void clear() {
        vms_.clear();
        missing_.clear();
        fast_vms_.clear();
        fast_missing_.clear();
    }
    size_t loaded() const { return vms_.size(); }
    // Teardown: moves every loaded VM to the end of `out` (name order) and forgets them (missing kept).
    void take_vms(std::vector<std::unique_ptr<lua::LuaVm>>& out) {
        for (auto& [key, l] : vms_) out.push_back(std::move(l.vm));
        vms_.clear();
        fast_vms_.clear();
    }

    // ---- N1 save / load ----
    struct Loaded {
        std::string name;  // the file name as first requested (the VM's script name)
        std::unique_ptr<lua::LuaVm> vm;
    };
    const std::map<std::string, Loaded>& loaded_vms() const { return vms_; }  // upper-cased key order
    const std::set<std::string>& missing() const { return missing_; }
    void restore(std::map<std::string, Loaded> vms, std::set<std::string> missing) {
        vms_ = std::move(vms);
        missing_ = std::move(missing);
        rebuild_index();
    }

private:
    void rebuild_index() {
        fast_vms_.clear();
        fast_missing_.clear();
        for (auto& [k, l] : vms_) fast_vms_.emplace(k, l.vm.get());
        for (const std::string& k : missing_) fast_missing_.emplace(k);
    }
    std::map<std::string, Loaded> vms_;  // upper-cased file name (ordered)
    std::set<std::string> missing_;
    std::unordered_map<std::string_view, lua::LuaVm*, AsciiIHash, AsciiIEqual> fast_vms_;
    std::unordered_set<std::string_view, AsciiIHash, AsciiIEqual> fast_missing_;
};

// The plan files of every folder in load order: list(folder + "*.lua") per kPlanFolders entry, in the lister's order
// (a Vfs gives retail's find order, loose files then MEG records in stored order).
std::vector<std::string> list_plan_files(const std::function<std::vector<std::string>(std::string_view)>& list);

// the script errors of a plan / free-store VM for lua_errors() and the AI log: its thread errors (errors()) and
// the "SCRIPT ERROR: ..." lines the bindings log without unwinding (LuaVm::messages(), e.g. Move_To(nil)), each as
// `prefix` + line, appended to `out` (thread errors first, then the messages in order). Diagnostics only.
void append_script_errors(const lua::LuaVm& vm, const std::string& prefix, std::vector<std::string>& out);

// Free-store script bootstrap of both modes (the AIPlayerType's FreeStoreScript): Data\Scripts\FreeStore\<script>.lua
// through make_vm_from_file, attach_ai_host(host, script_id), Base_Definitions(), the FreeStore global (`galactic`),
// PlayerObject = player, LastService = LastUnitService = 0, then `before_thread` (may be empty; the tactical mode reads
// ServiceRate / UnitServiceRate there), then create_thread("main"), in that order. Null when the file is missing or
// the chunk fails, with one diagnostic (`diagnostics` may be null).
std::unique_ptr<lua::LuaVm> start_free_store_vm(PlanScriptRuntime& runtime, const FileProvider& files, const std::string& script,
                                                lua::AiScriptHost* host, int32_t script_id, bool galactic, int32_t player,
                                                const std::function<void(lua::LuaVm&)>& before_thread,
                                                std::vector<std::string>* diagnostics);

}  // namespace alamo::ai
