// Lifetime tests observe release of the presentation's host while its borrowed streams are still valid.
#pragma once
#include <functional>
#include <memory>
#include "alamo/game/live_session_host.hpp"

namespace alamo::test {

inline std::shared_ptr<game::LiveSessionHost> observed_session_host(std::function<void()> released) {
    struct Probe {
        game::LiveSessionHost host;
        std::function<void()> released;
        ~Probe() { released(); }
    };
    auto probe = std::make_shared<Probe>();
    probe->released = std::move(released);
    return {probe, &probe->host};
}

}  // namespace alamo::test
