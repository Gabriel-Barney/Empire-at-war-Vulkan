// The progress journal of a directed sweep (FILE.progress) and what a resume does to the results (#2560,
// docs/MODS.md "Restarted sweeps").
//
// A group's result depends on the groups its battle fielded before it, so a result is comparable with another run's only
// when its battle fielded the same groups up to it. The journal records which battle fielded each group: a resume in the
// middle of a battle fields the recorded groups again first, and a result whose battle did not start where a continuous
// sweep starts it is listed in the document's `restarts`.
#pragma once
#include <cstddef>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace alamo_headless::sweep {

// One line each, tab-separated:
//   battle INPUTS   a fresh battle starts (INPUTS: what its results depend on besides the groups)
//   replay KEY      a recorded group is fielded again to restore the battle; its result is not recorded again
//   begin KEY       a group is about to be fielded
//   over KEY        the battle ended with this group: the next group starts a fresh one in any run
//   done KEY JSON   its result
//   stop KEY        the sweep ended itself before it could record the result: the group is not at fault
// The story sweep uses begin, stop and done with keys of its own. A journal from before #2560 has begin and done only.
struct Progress {
    struct Battle {
        std::string inputs;
        std::vector<std::string> types;  // in the order fielded, replayed ones included
    };

    std::map<std::string, std::string> done;
    std::ofstream out;
    std::function<std::string(const std::string&)> crash;
    std::string ended_at;  // the key begun and not finished when the last run ended ("" none)

    void read(const std::string& path);
    void note(const std::string& line);

    bool crashed(const std::string& type) const;
    // An earlier run finished a group, so its coverage document, if it wrote one, has a checkpoint.
    bool any_result() const;
    // The battle ended with `type`, as far as the journal tells.
    bool ended_battle(const std::string& type) const;
    // The battle that gave `type` its result, null when the journal does not say.
    const Battle* battle_of(const std::string& type) const;
    // How many groups up to and including names[i] the battle of names[i] fielded, when they are the ones just before it
    // in `names`; else 0.
    size_t run_up_to(const std::vector<std::string>& names, size_t i) const;
    // The same count when fielding those groups again can restore that battle: same inputs, and none of them ended a
    // process while it was fielded again. Else 0.
    size_t replayable(const std::vector<std::string>& names, size_t i, const std::string& inputs) const;

private:
    std::vector<Battle> battles_;
    std::map<std::string, std::pair<size_t, size_t>> origin_;  // type -> its battle and position there
    std::set<std::string> over_, replay_ended_;
};

// Why results cannot be compared with a continuous run's.
struct Restart {
    std::string reason;  // "crash", "restart", "inputs" or "unrecorded" (docs/MODS.md "Restarted sweeps")
    std::string first;   // the first group of the battle that gave the results ("" for inputs and unrecorded)
    std::string after;   // crash: the group that ended the process
    std::vector<std::string> affected;
};

// The document's `restarts`, in the order the results were added.
class Restarts {
public:
    void add(const std::string& reason, const std::string& first, const std::string& after, const std::string& affected);
    size_t affected() const;
    std::string json() const;

private:
    std::vector<Restart> list_;
};

}  // namespace alamo_headless::sweep
