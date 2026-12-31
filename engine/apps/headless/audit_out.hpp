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
        // After a failed checkpoint the file keeps the groups the journal has: the one that failed runs again.
        if (!recording_ || audit_out_path().empty() || failed_) return;
        if (checkpoint()) std::printf("wrote %s\n", audit_out_path().c_str());
    }
    bool checkpoint() {
        if (!recording_ || audit_out_path().empty()) return true;
        const std::string doc = alamo::coverage::to_json(without(recording_->snapshot(), recorded_), run_, audit_provenance());
        const std::string& path = audit_out_path();
        // About 10 s: a reader that opened the file without FILE_SHARE_DELETE (Python's open) or a virus scanner blocks
        // the replace for as long as it holds it, and a large mod's snapshot takes it a while (#2560).
        const auto result = alamo::write_file_atomic(alamo::path_from_host_string(path),
                                                     {reinterpret_cast<const uint8_t*>(doc.data()), doc.size()}, {48, 250});
        if (result == alamo::AtomicWriteResult::Ok) return true;
        failed_ = true;
        std::fprintf(stderr, "--audit-out: cannot write %s: %s\n", path.c_str(),
                     result == alamo::AtomicWriteResult::ReplaceFailed ? "another program holds the file open"
                                                                       : "the new snapshot could not be written beside it");
        return false;
    }
    // Leaves what was counted so far out of the document: an earlier run's document has it (a resumed sweep's data load,
    // and the groups it fielded again to restore a battle), and a reader adds the two up.
    void exclude_recorded() {
        if (recording_) recorded_ = recording_->snapshot();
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
    // `now` less `earlier`, a snapshot of the same recording: counts are subtracted and lines it has are dropped.
    static alamo::coverage::Tables without(alamo::coverage::Tables now, const alamo::coverage::Tables& earlier) {
        for (const auto& [path, lines] : earlier.lines) {
            const auto it = now.lines.find(path);
            for (const uint32_t line : lines) it->second.erase(line);
            if (it->second.empty()) now.lines.erase(it);
        }
        for (size_t t = 0; t < now.counts.size(); ++t)
            for (const auto& [key, n] : earlier.counts[t]) {
                const auto it = now.counts[t].find(key);
                if ((it->second -= n) == 0) now.counts[t].erase(it);
            }
        alamo::IssueSink issues;
        for (alamo::CompatIssue issue : now.issues.issues()) {
            if (const auto* before = earlier.issues.find(issue.kind, issue.subject, issue.source)) issue.count -= before->count;
            if (issue.count) issues.add(std::move(issue));
        }
        now.issues = std::move(issues);
        return now;
    }

    std::string run_;
    std::optional<alamo::coverage::Recording> recording_;
    alamo::coverage::Tables recorded_;
    bool failed_ = false;
};

}  // namespace alamo_headless
