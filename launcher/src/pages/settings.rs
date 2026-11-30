//! Settings: what was detected, where the game is, extra mod folders, launcher options.

use super::{Action, Actions, Ctx};
use crate::app::open_in_explorer;
use crate::steam::same_path;
use crate::theme::{self, icon};
use crate::{config, launch, mods};
use egui::{vec2, Align, Layout, RichText, Ui};
use std::path::Path;

const LABEL_W: f32 = 200.0;

pub fn show(cx: &Ctx, ui: &mut Ui) -> Actions {
    let mut out = Actions::default();
    theme::page_header(ui, "Settings", "Where the game lives and how the launcher behaves.");
    egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
        detection_card(cx, &mut out, ui);
        ui.add_space(6.0);
        game_card(cx, &mut out, ui);
        ui.add_space(6.0);
        extra_dirs_card(cx, &mut out, ui);
        ui.add_space(6.0);
        workshop_card(cx, &mut out, ui);
        ui.add_space(6.0);
        launcher_card(cx, &mut out, ui);
        ui.add_space(24.0);
    });
    out
}

/// The optional Steam Web API key that lets the Workshop's Browse tab search in the launcher.
fn workshop_card(cx: &Ctx, out: &mut Actions, ui: &mut Ui) {
    let show_id = egui::Id::new("settings_show_steam_key");
    let mut show = ui.data(|d| d.get_temp::<bool>(show_id).unwrap_or(false));
    theme::card(ui, |ui| {
        theme::overline(ui, "Steam Workshop");
        ui.label(theme::muted(
            "Your subscriptions, downloads and mod names work without any setup. Searching the Workshop inside the launcher needs your own Steam Web API key, because Steam answers searches only with one. Without a key, Browse opens the same search in the Steam client.",
        ));
        ui.horizontal(|ui| {
            fixed(ui, LABEL_W, |ui| {
                ui.label(theme::muted("Steam Web API key"));
            });
            let before = &cx.cfg.settings.steam_web_api_key;
            let mut key = before.clone();
            ui.add(
                egui::TextEdit::singleline(&mut key)
                    .password(!show)
                    .desired_width(300.0)
                    .hint_text("Not set"),
            );
            if theme::icon_button(ui, icon::EYE, if show { "Hide the key" } else { "Show the key" }).clicked() {
                show = !show;
            }
            if key != *before {
                let trimmed = key.trim().to_owned();
                out.edit(move |c| c.settings.steam_web_api_key = trimmed);
            }
            if theme::button(ui, "Get a key").on_hover_text("steamcommunity.com/dev/apikey, signed in to Steam").clicked() {
                if let Err(e) = open_web("https://steamcommunity.com/dev/apikey") {
                    out.err(e);
                }
            }
        });
        ui.label(theme::faint(
            "The key is stored in the launcher's settings file on this PC and sent only to Steam (api.steampowered.com).",
        ));
    });
    ui.data_mut(|d| d.insert_temp(show_id, show));
}

/// Opens a web page in the default browser.
fn open_web(url: &str) -> Result<(), String> {
    std::process::Command::new("explorer.exe")
        .arg(url)
        .spawn()
        .map(|_| ())
        .map_err(|e| format!("Couldn't open {url}: {e}"))
}

/// A fixed-width cell, so rows line up like a table.
fn fixed(ui: &mut Ui, width: f32, add: impl FnOnce(&mut Ui)) {
    ui.allocate_ui_with_layout(vec2(width, ui.spacing().interact_size.y), Layout::left_to_right(Align::Center), |ui| {
        ui.set_min_width(width);
        add(ui);
    });
}

fn found_chip(ui: &mut Ui, found: bool) {
    if found {
        theme::chip(ui, "Found", theme::GOOD);
    } else {
        theme::chip(ui, "Missing", theme::BAD);
    }
}

fn path_label(ui: &mut Ui, path: &Path) {
    let text = path.display().to_string();
    ui.add(egui::Label::new(theme::mono(text.clone())).truncate()).on_hover_text(text);
}

fn detect_row(ui: &mut Ui, label: &str, path: Option<&Path>, found: bool) {
    ui.horizontal(|ui| {
        fixed(ui, LABEL_W, |ui| {
            ui.label(theme::muted(label));
        });
        fixed(ui, 72.0, |ui| found_chip(ui, found));
        match path {
            Some(p) => path_label(ui, p),
            None => {
                ui.label(theme::faint("Not found"));
            }
        }
    });
}

// ------------------------------------------------------------------ detection

fn detection_card(cx: &Ctx, out: &mut Actions, ui: &mut Ui) {
    let mut redetect = false;
    theme::card(ui, |ui| {
        ui.horizontal(|ui| {
            theme::overline(ui, "Detection");
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                if theme::button(ui, &format!("{}  Detect again", icon::REFRESH)).clicked() {
                    redetect = true;
                }
            });
        });
        let s = cx.steam;
        detect_row(ui, "Steam folder", s.steam_dir.as_deref(), s.steam_dir.as_ref().is_some_and(|p| p.is_dir()));
        if s.libraries.is_empty() {
            detect_row(ui, "Steam library", None, false);
        }
        for (i, lib) in s.libraries.iter().enumerate() {
            let label = if s.libraries.len() == 1 { "Steam library".to_owned() } else { format!("Steam library {}", i + 1) };
            detect_row(ui, &label, Some(lib), lib.is_dir());
        }
        let foc = mods::foc_dir(s, &cx.cfg.settings);
        let overridden = match (&foc, &cx.cfg.settings.foc_dir_override) {
            (Some(f), Some(o)) => same_path(f, o),
            _ => false,
        };
        let foc_label = if overridden { "Forces of Corruption (your choice)" } else { "Forces of Corruption" };
        detect_row(ui, foc_label, foc.as_deref(), foc.as_ref().is_some_and(|p| p.is_dir()));
        // The base game's data sits in GameData, next to the corruption folder.
        let eaw = foc
            .as_ref()
            .and_then(|f| f.parent())
            .or(s.game_root.as_deref())
            .map(|root| root.join("GameData"));
        detect_row(ui, "Empire at War", eaw.as_deref(), eaw.as_ref().is_some_and(|p| p.is_dir()));
        detect_row(ui, "Workshop folder", s.workshop_dir.as_deref(), s.workshop_dir.as_ref().is_some_and(|p| p.is_dir()));
    });
    if redetect {
        out.push(Action::RescanMods); // the install and the mods again, from alamo_mod_check --list
        out.then(detection_result);
    }
}

/// What "Detect again" found, said once the rescan is done.
fn detection_result(cx: &Ctx) -> Actions {
    let mut out = Actions::default();
    if mods::foc_dir(cx.steam, &cx.cfg.settings).is_some() {
        out.ok(format!("Detection finished. {} mods found.", cx.mods.len()));
    } else {
        out.err("Forces of Corruption still wasn't found. Choose its folder under Game.");
    }
    out
}

// ------------------------------------------------------------------ game

fn game_card(cx: &Ctx, out: &mut Actions, ui: &mut Ui) {
    theme::card(ui, |ui| {
        theme::overline(ui, "Game");

        // ---- alamo_game.exe
        let exe = cx.cfg.settings.game_exe.clone();
        ui.horizontal(|ui| {
            ui.label(theme::strong("alamo_game.exe"));
            match &exe {
                Some(p) => found_chip(ui, p.is_file()),
                None => {
                    theme::chip(ui, "Not chosen", theme::BAD);
                }
            }
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                let clear = ui.add_enabled_ui(exe.is_some(), |ui| theme::button(ui, "Clear")).inner;
                if clear.clicked() {
                    out.edit(|c| c.settings.game_exe = None);
                }
                if theme::button(ui, "Browse").clicked() {
                    let mut dialog =
                        rfd::FileDialog::new().set_title("Choose alamo_game.exe").add_filter("Programs", &["exe"]);
                    if let Some(dir) = exe.as_ref().and_then(|p| p.parent()).filter(|d| d.is_dir()) {
                        dialog = dialog.set_directory(dir);
                    }
                    if let Some(p) = dialog.pick_file() {
                        out.edit(move |c| c.settings.game_exe = Some(p));
                    }
                }
            });
        });
        ui.add_space(-4.0);
        ui.label(theme::faint("The Vulkan port's program. The game is started from the folder it is in."));
        theme::inset_frame().show(ui, |ui| {
            ui.set_width(ui.available_width());
            match &exe {
                Some(p) => path_label(ui, p),
                None => {
                    ui.label(theme::faint("No file chosen"));
                }
            }
        });

        ui.add_space(6.0);
        theme::separator(ui);
        ui.add_space(6.0);

        // ---- Forces of Corruption override
        let over = cx.cfg.settings.foc_dir_override.clone();
        let effective = mods::foc_dir(cx.steam, &cx.cfg.settings);
        ui.horizontal(|ui| {
            ui.label(theme::strong("Forces of Corruption folder"));
            match (&over, &effective) {
                (Some(o), _) if !o.is_dir() => theme::chip(ui, "Your folder is missing", theme::BAD),
                (Some(_), _) => theme::chip(ui, "Your choice", theme::ACCENT_HI),
                (None, Some(_)) => theme::chip(ui, "Detected", theme::GOOD),
                (None, None) => theme::chip(ui, "Not found", theme::BAD),
            };
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                let reset = ui.add_enabled_ui(over.is_some(), |ui| theme::button(ui, "Use detected")).inner;
                if reset.clicked() {
                    out.edit(|c| c.settings.foc_dir_override = None);
                    out.push(Action::RescanMods);
                }
                if theme::button(ui, "Browse").clicked() {
                    let mut dialog = rfd::FileDialog::new().set_title("Choose the Forces of Corruption folder");
                    if let Some(dir) = effective.as_ref().filter(|d| d.is_dir()) {
                        dialog = dialog.set_directory(dir);
                    }
                    if let Some(p) = dialog.pick_folder() {
                        if p.join("Data").is_dir() {
                            out.edit(move |c| c.settings.foc_dir_override = Some(p));
                            out.push(Action::RescanMods);
                        } else {
                            out.err(format!(
                                "{} has no Data folder, so it isn't a Forces of Corruption folder.",
                                p.display()
                            ));
                        }
                    }
                }
            });
        });
        ui.add_space(-4.0);
        ui.label(theme::faint(
            "The folder that holds Data, usually named corruption. Only choose one if detection picks the wrong install.",
        ));
        theme::inset_frame().show(ui, |ui| {
            ui.set_width(ui.available_width());
            match &effective {
                Some(p) => path_label(ui, p),
                None => {
                    ui.label(theme::faint("Not found"));
                }
            }
        });
        if over.as_ref().is_some_and(|o| !o.is_dir()) {
            ui.label(RichText::new("The folder you chose no longer exists, so the detected one is used.").size(12.0).color(theme::WARN));
        }
    });
}

// ------------------------------------------------------------------ extra mod folders

fn extra_dirs_card(cx: &Ctx, out: &mut Actions, ui: &mut Ui) {
    let mut remove: Option<usize> = None;
    let mut add = false;
    theme::card(ui, |ui| {
        ui.horizontal(|ui| {
            theme::overline(ui, "Extra mod folders");
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                if theme::button(ui, &format!("{}  Add folder", icon::ADD)).clicked() {
                    add = true;
                }
            });
        });
        ui.label(theme::faint(
            "Looked in as well as the game's Mods folder and the Workshop. A folder can be one mod, or a folder full of mods.",
        ));
        if cx.cfg.settings.extra_mod_dirs.is_empty() {
            theme::empty_state(ui, icon::FOLDER, "No extra folders", "Add one if you keep mods somewhere else.");
            return;
        }
        for (i, dir) in cx.cfg.settings.extra_mod_dirs.iter().enumerate() {
            ui.horizontal(|ui| {
                ui.label(RichText::new(icon::FOLDER).color(theme::MUTED));
                ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                    if theme::icon_button(ui, icon::DELETE, "Remove from the list. Nothing is deleted from disk.").clicked() {
                        remove = Some(i);
                    }
                    if theme::icon_button(ui, icon::FOLDER_OPEN, "Open the folder").clicked() {
                        open_in_explorer(dir);
                    }
                    if !dir.is_dir() {
                        theme::chip(ui, "Missing", theme::BAD);
                    }
                    ui.with_layout(Layout::left_to_right(Align::Center), |ui| path_label(ui, dir));
                });
            });
        }
    });
    if let Some(i) = remove {
        out.edit(move |c| {
            c.settings.extra_mod_dirs.remove(i);
        });
        out.push(Action::RescanMods);
    }
    if add {
        if let Some(p) = rfd::FileDialog::new().set_title("Choose a mod folder, or a folder of mods").pick_folder() {
            add_extra_dir(cx, out, p);
        }
    }
}

/// Adds a folder to look for mods in, rescans, and says how many new mods it brought.
fn add_extra_dir(cx: &Ctx, out: &mut Actions, dir: std::path::PathBuf) {
    if cx.cfg.settings.extra_mod_dirs.iter().any(|d| same_path(d, &dir)) {
        out.err("That folder is already in the list.");
        return;
    }
    out.edit(move |c| c.settings.extra_mod_dirs.push(dir));
    let before = cx.mods.len();
    out.push(Action::RescanMods);
    out.then(move |cx| {
        let mut out = Actions::default();
        match cx.mods.len().saturating_sub(before) {
            0 => out.ok("Folder added. No new mods were found in it."),
            1 => out.ok("Folder added. 1 new mod found."),
            n => out.ok(format!("Folder added. {n} new mods found.")),
        }
        out
    });
}

// ------------------------------------------------------------------ launcher

fn info_row(ui: &mut Ui, label: &str, path: Option<&Path>, open: bool) {
    ui.horizontal(|ui| {
        fixed(ui, LABEL_W, |ui| {
            ui.label(theme::muted(label));
        });
        ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
            if let (true, Some(p)) = (open, path) {
                if theme::button(ui, "Open").clicked() {
                    open_in_explorer(p);
                }
            }
            ui.with_layout(Layout::left_to_right(Align::Center), |ui| match path {
                Some(p) => path_label(ui, p),
                None => {
                    ui.label(theme::faint("Unknown"));
                }
            });
        });
    });
}

fn launcher_card(cx: &Ctx, out: &mut Actions, ui: &mut Ui) {
    let mut changed = false;
    let mut gpu = cx.cfg.settings.gpu_rendering;
    theme::card(ui, |ui| {
        theme::overline(ui, "Launcher");
        changed = theme::toggle_row(
            ui,
            &mut gpu,
            "Draw the launcher window with the GPU",
            "Off uses a software renderer so the launcher never touches the graphics card. Takes effect the next time the launcher starts.",
        );
        ui.add_space(4.0);
        theme::separator(ui);
        ui.add_space(4.0);
        info_row(ui, "Launcher data folder", Some(&config::data_dir()), true);
        info_row(ui, "Default save folder", launch::default_saves_dir().as_deref(), false);
        info_row(ui, "Video options file", launch::video_options_path().as_deref(), false);
        ui.label(theme::faint(
            "The last two belong to the game and are shown for reference. Profiles with their own saves keep them in the launcher data folder.",
        ));
    });
    if changed {
        out.edit(move |c| c.settings.gpu_rendering = gpu);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::pages::testing::{frame, toasts, World};

    #[test]
    fn the_page_draws_from_a_context_alone() {
        let world = World::default();
        let mut actions = Vec::new();
        frame(|ui| actions = show(&world.ctx(), ui).into_vec());
        assert!(actions.is_empty(), "drawing alone asks for nothing");
    }

    #[test]
    fn adding_an_extra_folder_edits_the_config_rescans_and_reports_the_new_mods() {
        let mut world = World::default();
        let dir = std::path::PathBuf::from(r"D:\More mods");
        let mut out = Actions::default();
        add_extra_dir(&world.ctx(), &mut out, dir.clone());

        let rest = world.apply(out.into_vec());
        assert_eq!(world.cfg.settings.extra_mod_dirs, vec![dir.clone()]);
        assert!(matches!(rest.first(), Some(Action::RescanMods)), "the rescan comes before the report");
        assert_eq!(toasts(&rest), vec![("Folder added. No new mods were found in it.".to_owned(), false)]);

        // The same folder again is refused, and nothing changes.
        let mut out = Actions::default();
        add_extra_dir(&world.ctx(), &mut out, dir);
        let rest = world.apply(out.into_vec());
        assert_eq!(world.cfg.settings.extra_mod_dirs.len(), 1);
        assert_eq!(toasts(&rest), vec![("That folder is already in the list.".to_owned(), true)]);
    }
}
