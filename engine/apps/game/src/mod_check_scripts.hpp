// The audit's view of the scripts the game can load. Only the winning copy at each path contributes.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "alamo/lua/bindings.hpp"
#include "alamo/lua/script_loader.hpp"

namespace alamo::game {
struct GameData;
struct ModCheckReport;

namespace mod_check_detail {

struct BindingSite {
    std::string file, name;
    lua::CallSite call;
    std::vector<const lua::BindingInfo*> rows;
};

struct Script {
    lua::ScriptScan scan;
    std::vector<BindingSite> bindings;
    std::vector<std::string> dependencies;
    bool mod = false, reachable = false;
};

struct ScriptGraph {
    std::map<std::string, Script> scripts;
    void load(const GameData& d, const ModCheckReport& r);
};

}  // namespace mod_check_detail
}  // namespace alamo::game
