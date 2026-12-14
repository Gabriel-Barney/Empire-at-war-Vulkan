// alamo_game App: the mod picker (ui IDD_PORT_MODS_DIALOG, game/mod_picker.hpp, docs/MODS.md "The mod picker").
// The rows are the base game and the rows of the mod catalog (vfs::ModCatalog, one row per installed folder
// and modinfo variant; Steam workshop items found the way the STEAMMOD= resolver finds them, and <game>\Mods folders),
// each identified by its catalog key. Selecting a row runs the load report (game::check_mod_data, the same report alamo_mod_check
// prints, alamo.mod_report) on a worker thread - presentation only, its own Vfs and data, nothing the sim reads - and
// shows its summary; Launch restarts this exe with the row's resolved stack (vfs::ModStack::launch_args, the
// list alamo_play and alamo_mod_check --resolve give too) and quits, since the data, text and GUI are loaded once per
// process.
#include "app_mods.hpp"

#include <cstdio>
#include <map>
#include <utility>

#include "game_display.hpp"
#include "alamo/game/mod_picker.hpp"
#include "alamo/game/mod_picker_state.hpp"
#include "alamo/ui/gui_menus.hpp"
#include "alamo/ui/hud_components.hpp"
#include "alamo/vfs/install_locations.hpp"
#include "alamo/vfs/mod_registry.hpp"

namespace alamo::game {

void init_mod_picker(ModPicker& picker, ui::MenuProviders& mp, const std::vector<std::string>& args) {
    const vfs::InstallLocations where = vfs::default_install_at(picker.game_root);  // ums1 t01
    picker.workshop_libraries = where.steam_libraries;
    picker.catalog = vfs::scan_mod_catalog(where, false);  // the rows are the catalog's
    std::printf("mods: %zu installed (%zu Steam libraries)\n", picker.catalog.mods.size(), picker.workshop_libraries.size());
    mp.mods = [&picker, active = picker.active_row(args)] {
        // Labels: the mod's name and where it is installed; the id (workshop item / folder) only when two mods share a
        // name (several Thrawn's Revenge versions) - the report's "Starts with:" line names it for every row.
        std::map<std::string, size_t> names;
        for (const vfs::ModDescriptor& m : picker.catalog.mods) ++names[m.name];
        std::vector<ui::ModPickerEntry> rows;
        ui::ModPickerEntry base;
        base.label = U"Base game (no mod)";
        base.active = active && active->empty();
        rows.push_back(std::move(base));
        for (const vfs::ModDescriptor& m : picker.catalog.mods) {
            ui::ModPickerEntry e;
            e.id = m.catalog_key();  // unique: the catalog key (1125571106, 2083545253:subA, Mods\<folder>)
            std::string label = m.name;
            if (m.name != m.id && names[m.name] > 1) label += "  [" + e.id + "]";
            label += m.kind == vfs::ModKind::Workshop ? "  (Workshop)" : "  (Mods)";
            e.label = ui::utf8_to_utf32(label);
            e.active = active && !active->empty() && e.id == *active;
            rows.push_back(std::move(e));
        }
        return rows;
    };
}

void poll_mod_check(ModPicker& picker, ui::FrontEnd& front, std::string_view language) {
    const auto result = picker.poll();
    if (!result) return;
    const auto& [id, r] = *result;
    const auto launch = picker.launch_args(id);
    std::vector<std::u32string> lines;
    for (const std::string& l : mod_report_summary(r)) lines.push_back(ui::utf8_to_utf32(l));
    for (const std::string& l : mod_language_warnings(r, language)) lines.push_back(ui::utf8_to_utf32(l));
    if (launch && !launch->empty()) {
        std::string args;
        for (const std::string& a : *launch) args += (args.empty() ? "" : " ") + a;
        lines.push_back(ui::utf8_to_utf32("Starts with: " + args));
    }
    std::printf("mods: %s: %zu errors, %zu warnings\n", id.empty() ? "base game" : id.c_str(), r.error_count(), r.warning_count());
    front.set_mod_report(id, std::move(lines));
}

bool launch_mod(const ModPicker& picker, const std::string& id, const std::vector<std::string>& argv, std::string& error) {
    const auto mod_args = picker.launch_args(id);
    if (!mod_args) {  // D1: the report said why; nothing starts
        std::printf("mods: %s refused (base-EaW mod)\n", id.c_str());
        return false;
    }
    const std::vector<std::string> args = relaunch_args(argv, *mod_args);
    std::string all;
    for (const std::string& a : args) all += " " + a;
    std::printf("mods: relaunch:%s\n", all.c_str());
    return relaunch_self(windows_command_line(args), &error);
}

}  // namespace alamo::game
