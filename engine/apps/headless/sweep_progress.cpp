// The progress journal of a directed sweep: see sweep_progress.hpp.
#if defined(ALAMO_HEADLESS_HAVE_SIM) && defined(ALAMO_SIM_HAVE_BATTLES)
#include "sweep_progress.hpp"

#include <algorithm>
#include <utility>

#include "alamo/core/host_fs.hpp"
#include "sweep_detail.hpp"

namespace alamo_headless::sweep {

void Progress::read(const std::string& path) {
    std::ifstream in(alamo::path_from_host_string(path), std::ios::binary);
    std::string begun, replaying;
    const auto process_ended = [&] {
        if (!begun.empty()) done[begun] = crash(begun);
        if (!replaying.empty()) replay_ended_.insert(replaying);
        ended_at = std::exchange(begun, {});
        replaying.clear();
    };
    for (std::string line; std::getline(in, line);) {
        const size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        const size_t t2 = line.find('\t', t1 + 1);
        const std::string what = line.substr(0, t1), type = line.substr(t1 + 1, t2 == std::string::npos ? std::string::npos : t2 - t1 - 1);
        if (what == "battle") {
            if (!replaying.empty()) process_ended();
            battles_.push_back({type, {}});
        } else if (what == "replay" && !battles_.empty()) {
            replaying = type;
            battles_.back().types.push_back(type);
        } else if (what == "begin") {
            replaying.clear();
            if (!begun.empty()) process_ended();
            begun = type;
            over_.erase(type);
            if (!battles_.empty()) {
                origin_[type] = {battles_.size() - 1, battles_.back().types.size()};
                battles_.back().types.push_back(type);
            }
        } else if (what == "over") {
            over_.insert(type);
        } else if (what == "stop") {
            if (begun == type) begun.clear();
        } else if (what == "done" && t2 != std::string::npos) {
            done[type] = line.substr(t2 + 1);
            if (begun == type) begun.clear();
        }
    }
    process_ended();
}

void Progress::note(const std::string& line) {
    if (!out.is_open()) return;
    out << line << '\n';
    out.flush();
}

bool Progress::crashed(const std::string& type) const {
    const auto it = done.find(type);
    return it != done.end() && it->second.find("\"crash\"") != std::string::npos;
}

bool Progress::any_result() const {
    return std::any_of(done.begin(), done.end(), [&](const auto& entry) { return !crashed(entry.first); });
}

bool Progress::ended_battle(const std::string& type) const {
    if (origin_.count(type)) return over_.count(type) != 0;
    const auto it = done.find(type);  // before #2560 only the result says it: an exception ended the battle
    return it != done.end() && !crashed(type) && it->second.find("\"error\": \"\"") == std::string::npos;
}

const Progress::Battle* Progress::battle_of(const std::string& type) const {
    const auto it = origin_.find(type);
    return it == origin_.end() ? nullptr : &battles_[it->second.first];
}

size_t Progress::run_up_to(const std::vector<std::string>& names, size_t i) const {
    const auto it = origin_.find(names[i]);
    if (it == origin_.end()) return 0;
    const std::vector<std::string>& types = battles_[it->second.first].types;
    const size_t n = it->second.second + 1;
    if (n > i + 1) return 0;
    return std::equal(types.begin(), types.begin() + static_cast<std::ptrdiff_t>(n), names.begin() + static_cast<std::ptrdiff_t>(i + 1 - n)) ? n : 0;
}

size_t Progress::replayable(const std::vector<std::string>& names, size_t i, const std::string& inputs) const {
    const Battle* battle = battle_of(names[i]);
    if (!battle || battle->inputs != inputs) return 0;
    const size_t n = run_up_to(names, i);
    for (size_t k = i + 1 - n; k <= i; ++k)
        if (!done.count(names[k]) || crashed(names[k]) || replay_ended_.count(names[k])) return 0;
    return n;
}

void Restarts::add(const std::string& reason, const std::string& first, const std::string& after, const std::string& affected) {
    auto it = std::find_if(list_.begin(), list_.end(),
                           [&](const Restart& r) { return r.reason == reason && r.first == first && r.after == after; });
    if (it == list_.end()) it = list_.insert(it, {reason, first, after, {}});
    it->affected.push_back(affected);
}

size_t Restarts::affected() const {
    size_t n = 0;
    for (const Restart& r : list_) n += r.affected.size();
    return n;
}

std::string Restarts::json() const {
    std::string o = "[";
    for (size_t i = 0; i < list_.size(); ++i) {
        const Restart& r = list_[i];
        o += (i ? ",\n    " : "\n    ") + std::string("{\"reason\": ") + json_string(r.reason) + ", \"first\": " + json_string(r.first) +
             ", \"after\": " + json_string(r.after) + ", \"affected\": " + json_strings(r.affected) + "}";
    }
    return o + (list_.empty() ? "]" : "\n  ]");
}

}  // namespace alamo_headless::sweep
#endif
