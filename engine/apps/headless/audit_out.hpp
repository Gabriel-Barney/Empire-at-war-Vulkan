// --audit-out FILE (#1666, docs/MODS.md "Run coverage"): the run coverage of a --skirmish-ai or --galactic-ai run (every
// run of the invocation: with --check-workers the counts are the sums of its runs), written as the alamo.run_coverage
// document. Counting is observational (alamo/core/run_coverage.hpp): the run's CRCs are the same with or without it.
#pragma once
#include <cstdio>
#include <fstream>
#include <optional>
#include <string>
#include <utility>

#include "alamo/core/host_fs.hpp"
#include "alamo/core/run_coverage.hpp"

namespace alamo_headless {

// The --audit-out argument ("" = off).
inline std::string& audit_out_path() {
    static std::string path;
    return path;
}

// Counts while it lives when --audit-out was given, and writes the document named `run` when it goes (stderr says
// when the file cannot be written).
class AuditOut {
public:
    explicit AuditOut(std::string run) : run_(std::move(run)) {
        if (!audit_out_path().empty()) recording_.emplace();
    }
    ~AuditOut() {
        if (!recording_) return;
        const std::string doc = alamo::coverage::to_json(recording_->snapshot(), run_);
        recording_.reset();
        const std::string& path = audit_out_path();
        std::ofstream out(alamo::path_from_host_string(path), std::ios::binary);
        out << doc;
        if (out.flush()) std::printf("wrote %s\n", path.c_str());
        else std::fprintf(stderr, "--audit-out: cannot write %s\n", path.c_str());
    }
    AuditOut(const AuditOut&) = delete;
    AuditOut& operator=(const AuditOut&) = delete;

private:
    std::string run_;
    std::optional<alamo::coverage::Recording> recording_;
};

}  // namespace alamo_headless
