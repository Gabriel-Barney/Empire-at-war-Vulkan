#include "ab_script.hpp"
#include "alamo/core/bytes.hpp"
#include "alamo/core/json.hpp"
#include "alamo/core/log.hpp"
#include "script_steps.hpp"

namespace alamo_game_app::script {
namespace {

using json::Json;
using Clock = std::chrono::steady_clock;

// Keep each action's schema with its builder. Reject unused options so a misspelling cannot change a comparison.
struct Fields {
    const Json& object;
    std::string& error;
    std::set<std::string_view> used;

    void reject(std::string why) {
        if (error.empty()) error = std::move(why);
    }
    const Json* take(std::string_view key) {
        used.insert(key);
        return object.find(key);
    }
    std::string text(const char* key, bool optional = false) {
        const auto* field = take(key);
        if (!field && optional) return {};
        if (!field || ascii_trim(field->as_string()).empty() || field->as_string().find('\0') != std::string::npos) {
            reject(std::string(key) + " must be a nonempty string");
            return {};
        }
        return field->as_string();
    }
    double seconds(const char* key, double fallback = 0) {
        const auto* field = take(key);
        const double value = field ? field->as_number() : fallback;
        if (!(value > 0 && value <= 86400)) reject(std::string(key) + " must be in (0, 86400]");
        return value;
    }
    int32_t integer(const char* key, int32_t low, int32_t high = INT32_MAX, std::optional<int32_t> fallback = {}) {
        const auto* field = take(key);
        if (!field && fallback) return *fallback;
        const double value = field ? field->as_number(-1) : -1;
        if (value < low || value > high || std::trunc(value) != value) {
            reject(std::string(key) + " must be an integer in [" + std::to_string(low) + ", " + std::to_string(high) + "]");
            return low;
        }
        return static_cast<int32_t>(value);
    }
    float number(const char* key, double low = -1e8, double high = 1e8) {
        const auto* field = take(key);
        if (!field || field->type() != Json::Type::Number || !(field->as_number() >= low && field->as_number() <= high)) {
            reject(std::string(key) + " must be a number in [" + std::to_string(low) + ", " + std::to_string(high) + "]");
            return 0;
        }
        return static_cast<float>(field->as_number());
    }
    void finish() {
        for (const auto& member : object.members())
            if (!used.contains(member.first)) reject("unknown field " + member.first);
    }
};

ScriptStep wait_screen(const std::string& screen, Fields& f) {
    for (Screen target : {Screen::Menu, Screen::Movie, Screen::Battle, Screen::BattleLoad, Screen::SessionLoad, Screen::Galactic})
        if (screen == screen_name(target))
            return {screen, [target, begin = step_load_begin()](AppProbe& a, ui::InputFrame& frame) {
                if (target == Screen::Battle && a.screen() == Screen::BattleLoad && a.ui().load.ready())
                    begin.run(a, frame);
                return a.screen() == target;
            }};
    f.reject("screen must be menu, movie, session-load, galactic, battle-load or battle");
    return {};
}

ScriptStep skirmish(Fields& f) {
    SessionChoice choice;
    choice.kind = GameKind::Skirmish;
    choice.map = f.text("map");
    choice.skirmish.human_faction = f.text("human", true);
    choice.skirmish.ai_faction = f.text("ai", true);
    choice.difficulty = f.integer("difficulty", 0, 2, 1);
    if (f.take("credits")) {
        choice.skirmish_options.set = true;
        choice.skirmish_options.credits = f.integer("credits", 0);
    }
    std::string env;
    if (const auto* field = f.take("env"))
        env = field->type() == Json::Type::Number ? std::to_string(f.integer("env", 0)) : f.text("env");
    return {choice.map, [choice, env, started = false, wait = wait_screen("battle", f)](AppProbe& a, ui::InputFrame& frame) mutable {
        if (started) return wait.run(a, frame);
        for (const auto& faction : {choice.skirmish.human_faction, choice.skirmish.ai_faction})
            if (!faction.empty() && a.data().rules.find_faction(faction) == galactic::kNoIndex) {
                log::errorf("script", "unknown faction '%s'", faction.c_str());
                a.control().failed = true;
                return true;
            }
        started = a.ab_start_session(choice, env);
        if (!started) a.control().failed = true;
        return false;
    }};
}

ScriptStep campaign(Fields& f) {
    SessionChoice choice;
    choice.campaign = f.text("campaign", true);
    const auto set = f.text("set", true);
    if (choice.campaign.empty() == set.empty()) f.reject("choose exactly one of campaign and set");
    choice.faction = f.text("faction", true);
    choice.difficulty = f.integer("difficulty", 0, 2, 1);
    return step_wait(set.empty() ? choice.campaign : set, [choice, set](AppProbe& a) mutable {
        for (const auto* def : a.data().db.campaigns_by_sort_order()) {
            if (set.empty() ? !ascii_iequals(def->name, choice.campaign) : !ascii_iequals(def->campaign_set, set)) continue;
            const auto faction = ascii_trim(def->starting_active_player);
            if (faction.empty() || (!choice.faction.empty() && !ascii_iequals(choice.faction, faction))) continue;
            choice.campaign = def->name;
            choice.faction = faction;
            if (!a.ab_start_session(choice, {})) a.control().failed = true;
            return true;
        }
        log::errorf("script", "no matching campaign for faction '%s'", choice.faction.c_str());
        a.control().failed = true;
        return true;
    });
}

ScriptStep camera(Fields& f) {
    const ui::Vec3 at{f.number("x"), f.number("y"), f.take("z") ? f.number("z") : 0.0f};
    const std::optional<float> yaw = f.take("yaw") ? std::optional(f.number("yaw", -360, 360)) : std::nullopt;
    const std::optional<float> pitch = f.take("pitch") ? std::optional(f.number("pitch", -180, 180)) : std::nullopt;
    const std::optional<float> distance = f.take("distance") ? std::optional(f.number("distance", 0.01)) : std::nullopt;
    const std::optional<float> fov = f.take("fov") ? std::optional(f.number("fov", 1, 179)) : std::nullopt;
    return step_wait("camera", [=](AppProbe& a) {
        if (a.screen() == Screen::Galactic) {
            if (yaw || pitch || distance) {
                log::errorf("script", "yaw, pitch and distance require a tactical battle");
                a.control().failed = true;
                return true;
            }
            a.galactic_camera().set_look_at(at);
            if (fov) a.galactic_camera().set_fov_deg(*fov);
            return true;
        }
        if (a.screen() != Screen::Battle || !a.battle_active()) return false;
        auto& cam = a.battle_camera();
        cam.jump_to(at);
        if (distance) cam.set_distance(*distance);
        if (yaw) cam.set_yaw_deg(*yaw);
        if (pitch) cam.set_pitch_deg(*pitch);
        if (fov) cam.set_fov_override(*fov);
        return true;
    });
}

// The object a step names, by `id` or `type`.
struct Target {
    int64_t id = 0;
    std::string type;
    std::string label() const { return id ? std::to_string(id) : type; }
    bool matches(const AppProbe& a, const auto& object) const {
        return id ? id == object.id : ascii_iequals(type, a.data().types.name(object.type));
    }
};
Target target(Fields& f) {
    Target t{f.integer("id", 1, INT32_MAX, 0), f.text("type", true)};
    if ((t.id == 0) == t.type.empty()) f.reject("choose exactly one of id and type");
    return t;
}

ScriptStep focus(Fields& f, bool planet) {
    const Target wanted = target(f);
    const std::optional<float> distance = !planet && f.take("distance") ? std::optional(f.number("distance", 0.01)) : std::nullopt;
    return step_wait(wanted.label(), [wanted, planet, distance](AppProbe& a) {
        auto matches = [&](const auto& object) { return wanted.matches(a, object); };
        if (planet && a.screen() == Screen::Galactic) {
            for (const auto& p : a.drawn_planets())
                if (matches(p)) {
                    a.galactic_camera().set_look_at({p.position.x, p.position.y, p.position.z});
                    return true;
                }
        } else if (!planet && a.screen() == Screen::Battle && a.battle_active()) {
            for (const auto& unit : a.drawn_units())
                if (!unit.dying && matches(unit)) {
                    a.battle_camera().jump_to({unit.position.x, unit.position.y, unit.position.z});
                    if (distance) a.battle_camera().set_distance(*distance);
                    return true;
                }
        }
        return false;
    });
}

// A left click on the drawn centre of a unit on the screen (focus_unit brings it there).
ScriptStep click_unit(Fields& f) {
    const Target wanted = target(f);
    return {wanted.label(), [wanted, click = ClickState{}, x = 0, y = 0](AppProbe& a, ui::InputFrame& frame) mutable {
        if (click.phase == 0) {
            if (a.screen() != Screen::Battle || !a.battle_active()) return false;
            const ui::View view = ui::make_view(a.battle_params(), a.width(), a.height());
            const auto drawn = a.drawn_units();
            const auto unit = std::find_if(drawn.begin(), drawn.end(), [&](const DrawnUnit& u) { return !u.dying && wanted.matches(a, u); });
            float sx = 0, sy = 0;
            if (unit == drawn.end() || !ui::project(view, {unit->position.x, unit->position.y, unit->position.z}, sx, sy)) return false;
            if (sx < 0 || sy < 0 || sx >= static_cast<float>(a.width()) || sy >= static_cast<float>(a.height())) return false;
            x = static_cast<int32_t>(sx);
            y = static_cast<int32_t>(sy);
        }
        return click_at(click, frame, x, y, ui::Button::Left);
    }};
}

ScriptStep hotkey(Fields& f) {
    const auto name = f.text("name");
    const int32_t slot = ui::hotkey_slot(name);
    if (slot < 0) f.reject("unknown hotkey " + name);
    return step_hotkey(name, static_cast<uint16_t>(std::max(slot, 0)));
}

// What a picture cannot prove: owners, relationships, hits and the drawn units' types, in either thread mode.
ScriptStep log_battle() {
    return step_wait("battle", [](AppProbe& a) {
        const auto stats = a.battle_stats();
        if (a.screen() != Screen::Battle || !stats) return false;
        std::map<objects::ObjectId, std::string> types;
        for (const auto& u : a.drawn_units()) types[u.id] = a.data().types.name(u.type);
        std::set<int32_t> owners;
        log::infof("script", "battle: tick %" PRIu64 ", credits %" PRId64 ", shots %" PRIu64 ", hits %" PRIu64 ", deaths %u, selected %zu, cards %u",
                   a.live_tick(), a.ui().tactical_hud.stats().credits, stats->shots, stats->hits, stats->deaths, a.selection().size(),
                   a.ui().tactical_hud.stats().panel_slots);
        for (const auto& u : a.battle_units()) {
            owners.insert(u.owner);
            const auto type = types.find(u.id);
            log::infof("script", "battle: unit %u %s of player %d at %.1f %.1f %.1f", static_cast<uint32_t>(u.id),
                       type == types.end() ? "(not drawn)" : type->second.c_str(), u.owner, u.position.x, u.position.y, u.position.z);
        }
        for (const int32_t from : owners)
            for (const int32_t to : owners)
                if (from != to)
                    log::infof("script", "battle: player %d to player %d: %s", from, to, a.hostile(from, to) ? "enemy" : "at peace");
        return true;
    });
}

ScriptStep return_to_menu() {
    return {"return_to_menu", [quit_sent = false, esc_wait = 0](AppProbe& a, ui::InputFrame& frame) mutable {
        const auto* top = a.ui().gui.top();
        if (a.screen() == Screen::Menu && !a.session() && !a.dedicated_live() && top &&
            ascii_iequals(top->name(), "IDD_MAIN_MENU_DIALOG"))
            return a.frames() > 2;
        if (a.battle_end_open() && a.ui().gui.find(ui::dlg::kBattleEnd)) {
            if (esc_wait == 0) {
                frame.keys_down.set(ui::vk::kEscape);
                frame.keys_pressed.set(ui::vk::kEscape);
                esc_wait = 4;
            } else {
                --esc_wait;
            }
            return false;
        }
        esc_wait = 0;
        if (a.screen() == Screen::Battle) {
            if (quit_sent) return false;
            quit_sent = true;
        } else {
            quit_sent = false;
        }
        ui::MenuAction act;
        act.kind = ui::MenuAction::Kind::QuitToMainMenu;
        a.menu_action(act);
        return false;
    }};
}

ScriptStep build_step(Fields& f, const std::string& action, std::set<std::string>& labels) {
    if (action == "menu_wait")
        return step_wait("menu", [](AppProbe& a) {
            return a.screen() == Screen::Menu && a.ui().gui.top() && a.frames() > 2;
        });
    if (action == "return_to_menu") return return_to_menu();
    if (action == "start_skirmish") return skirmish(f);
    if (action == "start_campaign") return campaign(f);
    if (action == "load_save") {
        const auto path = f.text("path");
        return step_wait(path, [path](AppProbe& a) {
            if (!a.ab_load_save(path)) a.control().failed = true;
            return true;
        });
    }
    if (action == "click_control") return step_click_control(f.text("dialog"), f.text("control"));
    if (action == "select_row") {
        const auto row = f.integer("row", 0);
        const auto dialog = f.text("dialog"), control = f.text("control");
        auto click = step_click_row(dialog, control, [row](AppProbe&) { return row; });
        return {click.name, [dialog, control, row, run = std::move(click.run)](AppProbe& a, ui::InputFrame& frame) {
            const auto* open = a.ui().gui.find(dialog);
            const auto at = open ? open->find(control) : -1;
            if (at < 0 || (*open)[static_cast<size_t>(at)].type != ui::GuiGadgetType::ComboBox) return run(a, frame);
            if (open != a.ui().gui.top()) return false;
            const auto rows = static_cast<int32_t>((*open)[static_cast<size_t>(at)].items.size());
            if (row >= rows || !a.set_selected_row(dialog, control, row)) {
                log::errorf("script", "%s/%s has %d rows", dialog.c_str(), control.c_str(), rows);
                a.control().failed = true;
            }
            return true;
        }};
    }
    if (action == "click_hud") return step_click_hud(f.text("component"));
    if (action == "hover_hud") {
        // The click's first frame just aims. Stop before the press and retain its position through waits and readback.
        auto click = step_click_hud(f.text("component"));
        return {click.name, [aim = std::move(click.run)](AppProbe& a, ui::InputFrame& frame) {
            return aim(a, frame) || frame.mouse_inside;
        }};
    }
    if (action == "key") return step_key("key", static_cast<uint16_t>(f.integer("vk", 1, 255)));
    if (action == "hotkey") return hotkey(f);
    if (action == "click_unit") return click_unit(f);
    if (action == "log_battle") return log_battle();
    if (action == "galactic_attack") {
        const auto unit = f.text("unit", true);
        return answer_ai_attacks(step_galactic_attack(unit, f.text("planet", true)));
    }
    if (action == "fight_battle")
        return answer_ai_attacks(step_wait("battle prompt", [asked = false](AppProbe& a) mutable {
            if (a.choice_open()) {
                asked = true;
                a.hud_actions({ui::HudAction(ui::hud_act::BattleBegin{})});
            }
            return asked && !a.choice_open();
        }));
    if (action == "console") {
        const auto command = f.text("command");
        return step_wait(command, [command](AppProbe& a) {
            if (!a.ab_console(command)) a.control().failed = true;
            return true;
        });
    }
    if (action == "set_camera") return camera(f);
    if (action == "focus_unit" || action == "focus_planet") return focus(f, action == "focus_planet");
    if (action == "wait_screen") return wait_screen(f.text("screen"), f);
    if (action == "wait_ticks") return step_ticks("ticks", static_cast<uint64_t>(f.integer("ticks", 1)));
    if (action == "wait_seconds") {
        const auto delay = std::chrono::duration<double>(f.seconds("seconds"));
        return step_wait("seconds", [delay, start = std::optional<Clock::time_point>{}](AppProbe&) mutable {
            if (!start) start = Clock::now();
            return Clock::now() - *start >= delay;
        });
    }
    if (action == "shot") {
        const std::string label = f.text("label");
        const auto portable = [](char c) {
            return (c >= '0' && c <= '9') || (ascii_to_lower(c) >= 'a' && ascii_to_lower(c) <= 'z') || c == '-' || c == '_';
        };
        if (label.size() > 100 || !std::all_of(label.begin(), label.end(), portable))
            f.reject("label must match [a-zA-Z0-9_-]{1,100}");
        if (!labels.insert(ascii_lower(label)).second) f.reject("duplicate shot label " + label);
        return step_shot(label + "_port.png");
    }
    f.reject("unknown action");
    return {};
}

void diagnose(AppProbe& a, const std::string& error) {
    const auto* top = a.ui().gui.top();
    const std::string dialog = top ? std::string(top->name()) : "none";
    log::errorf("script", "--ab-script %s (screen=%s, dialog=%s)", error.c_str(), screen_name(a.screen()), dialog.c_str());
}

// Script frames can run much faster than the dedicated sim owner. Bound all waits with the wall clock.
ScriptStep timed_step(std::string name, ScriptStep step, double timeout, bool keep_hover) {
    name += " " + step.name;
    return {name, [name, run = std::move(step.run), timeout, keep_hover, start = std::optional<Clock::time_point>{}]
                  (AppProbe& a, ui::InputFrame& frame) mutable {
        if (!start) start = Clock::now();
        if (keep_hover) {
            frame.mouse_x = a.mouse_x();
            frame.mouse_y = a.mouse_y();
            frame.mouse_inside = true;
        }
        const bool expired = Clock::now() - *start >= std::chrono::duration<double>(timeout);
        const bool done = !expired && run(a, frame);
        if (!expired && !a.control().failed && a.control().smoke_ok) return done;
        diagnose(a, name + (expired ? " timed out" : " failed"));
        a.control().failed = true;
        a.quit();
        return true;
    }, UINT32_MAX};
}

}  // namespace

std::vector<ScriptStep> parse_ab_script(std::string_view text, std::string& error) {
    error.clear();
    Json recipe;
    if (!Json::parse(text, recipe, &error)) return {};
    Fields root{recipe, error, {}};
    if (root.text("schema") != "alamo.ab-script") root.reject("expected schema alamo.ab-script");
    const auto* version = root.take("version");
    if (!version || version->as_number() != 1) root.reject("expected version 1");
    root.text("scenario", true);
    const auto* list = root.take("steps");
    if (!list || list->items().empty()) {
        root.reject("steps must be a nonempty array");
        return {};
    }
    root.finish();
    if (!error.empty()) return {};
    std::vector<ScriptStep> steps;
    std::set<std::string> labels;
    bool hover = false;
    for (const auto& item : list->items()) {
        Fields fields{item, error, {}};
        const auto action = fields.text("action");
        const std::string name = "step " + std::to_string(steps.size()) + " (" + (action.empty() ? "?" : action) + ")";
        const double timeout = fields.seconds("timeout_seconds", 120);
        auto step = build_step(fields, action, labels);
        fields.finish();
        if (!error.empty()) {
            error = name + ": " + error;
            return {};
        }
        hover = hover && (action.starts_with("wait_") || action == "shot");
        steps.push_back(timed_step(name, std::move(step), timeout, hover));
        if (action == "hover_hud") hover = true;
    }
    if (labels.empty()) {
        error = "recipe needs at least one shot";
        return {};
    }
    return steps;
}

bool start_ab_script(const std::string& path, AppProbe& probe, SmokeDriver& driver) {
    std::string text, error;
    std::vector<ScriptStep> steps;
    if (read_text_file(path, text, &error)) steps = parse_ab_script(text, error);
    if (steps.empty()) {
        if (!error.starts_with("step ")) error = "step - (recipe): " + error;
        diagnose(probe, path + ": " + error);
        return false;
    }
    const auto& dir = probe.options().png_dir;
    std::error_code ec;
    std::filesystem::create_directories(host_path(dir), ec);
    if (ec) {
        diagnose(probe, "cannot create --png-dir " + dir + ": " + ec.message());
        return false;
    }
    driver.start(std::move(steps));
    return true;
}

}  // namespace alamo_game_app::script
