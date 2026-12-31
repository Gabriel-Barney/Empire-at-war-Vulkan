// --audit-out FILE (#1666, docs/MODS.md "Run coverage"): the run coverage of a --skirmish-ai or --galactic-ai run (every
// run of the invocation: with --check-workers the counts are the sums of its runs), written as the alamo.run_coverage
// document. Counting is observational (alamo/core/run_coverage.hpp): the run's CRCs are the same with or without it.
#pragma once
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "alamo/core/atomic_file.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/run_coverage.hpp"
#include "alamo/game/open_game_data.hpp"

namespace alamo_headless {

// The --audit-out argument ("" = off).
inline std::string& audit_out_path() {
    static std::string path;
    return path;
}

// A headless invocation opens one mod stack. A sweep also needs its provenance without --audit-out.
inline alamo::coverage::Provenance& audit_provenance() {
    static alamo::coverage::Provenance p{std::string(alamo::game::audit_build_id()), {}};
    return p;
}

inline alamo::game::OpenedGameData open_audit_data(std::string_view root, std::span<const std::string> args,
                                                   alamo::game::OpenGameDataOptions options = {}) {
    alamo::IssueSink issues;
    options.hash = alamo::coverage::recorder() != nullptr;
    auto opened = alamo::game::open_game_data(root, args, issues, options);
    if (auto* rec = alamo::coverage::recorder())
        for (const auto& issue : issues.issues()) rec->issue(issue);
    if (options.hash && opened.env) {
        auto& mods = audit_provenance().mods;
        mods.clear();
        for (const auto& mod : opened.env->mounted()) mods.emplace_back(mod.key(), mod.content_hash);
    }
    return opened;
}

// One process owns one coverage file. A checkpoint replaces its previous snapshot atomically, so a crash during
// writing still leaves the preceding snapshot usable. A resume gets a separate path from sweep.py.
class AuditOut {
public:
    explicit AuditOut(std::string run, bool sweep_out = false) : run_(std::move(run)) {
        if (sweep_out || !audit_out_path().empty()) recording_.emplace(!audit_out_path().empty());
    }
    void set_run_name(std::string run) { run_ = std::move(run); }
    ~AuditOut() {
        if (!recording_ || audit_out_path().empty()) return;
        if (checkpoint()) std::printf("wrote %s\n", audit_out_path().c_str());
    }
    bool checkpoint() const {
        if (!recording_ || audit_out_path().empty()) return true;
        const std::string doc = alamo::coverage::to_json(recording_->snapshot(), run_, audit_provenance());
        const std::string& path = audit_out_path();
        if (alamo::write_file_atomic(alamo::path_from_host_string(path), {reinterpret_cast<const uint8_t*>(doc.data()), doc.size()})
            == alamo::AtomicWriteResult::Ok) return true;
        std::fprintf(stderr, "--audit-out: cannot write %s\n", path.c_str());
        return false;
    }
    std::string sweep_fields() const {
        std::string fields = audit_provenance().json_fields();
        // A separate coverage file owns the telemetry when requested, so readers never count it twice.
        if (recording_ && audit_out_path().empty()) fields += alamo::coverage::telemetry_fields(recording_->snapshot());
        return fields;
    }
    AuditOut(const AuditOut&) = delete;
    AuditOut& operator=(const AuditOut&) = delete;

private:
    std::string run_;
    std::optional<alamo::coverage::Recording> recording_;
};

}  // namespace alamo_headless
