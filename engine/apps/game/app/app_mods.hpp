#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace alamo::ui {
struct MenuProviders;
class FrontEnd;
}

namespace alamo::game {
class ModPicker;

void init_mod_picker(ModPicker& picker, ui::MenuProviders& mp, const std::vector<std::string>& args);
void poll_mod_check(ModPicker& picker, ui::FrontEnd& front, std::string_view language);
// True when the replacement process started and this host should quit.
bool launch_mod(const ModPicker& picker, const std::string& id, const std::vector<std::string>& argv, std::string& error);

}  // namespace alamo::game
