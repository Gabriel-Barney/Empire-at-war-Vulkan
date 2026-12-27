//! Graphics: edits the port's `video_options.txt`, and the named presets (complete option
//! files of their own) that a profile can be launched with instead.

use super::{Actions, Ctx};
use crate::launch;
use crate::theme::{self, icon};
use crate::video::{self, Kind, Row, Starter, VideoOptions};
use egui::{vec2, Align, Layout, RichText, Sense, Ui};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant, SystemTime};

const DEFAULT_LABEL: &str = "Game default (video_options.txt)";
/// How often the page looks at the disk again: the preset list, and whether the file
/// being edited was rewritten (the game does that when its own video menu is used).
const DISK_RECHECK: Duration = Duration::from_secs(2);

enum Dialog {
    /// Name for a new preset made from the values on screen.
    SaveAs(String),
    /// New name for the preset being edited.
    Rename(String),
    /// Confirm deleting the preset being edited.
    Delete,
    /// Switching to this file (`None` = the game's own) would lose unsaved changes.
    Leave(Option<String>),
}

/// Things the page's controls ask for; carried out once the frame's UI is done.
enum Do {
    Switch(Option<String>),
    AskSaveAs,
    AskRename,
    AskDelete,
    Duplicate,
    /// Take every value from this file (`None` = the game's own).
    CopyFrom(Option<String>),
    /// Use the preset being edited for the active profile, or stop using it.
    Assign(bool),
    Starter(Starter),
    /// Profiles that name this preset, which no longer exists, go back to the game's own file.
    Forget(String),
    Save,
    Revert,
}

#[derive(Default)]
pub struct State {
    loaded: bool,
    /// The file being edited: `None` = the game's own video_options.txt, else a preset.
    target: Option<String>,
    presets: Vec<String>,
    opts: Option<VideoOptions>,
    pristine: Option<VideoOptions>,
    custom_res: bool,
    dialog: Option<Dialog>,
    dialog_focus: bool,
    /// Modification time of the file when it was loaded or last saved here.
    disk_stamp: Option<SystemTime>,
    /// The file was rewritten by something else while it has unsaved changes here.
    changed_on_disk: bool,
    disk_checked: Option<Instant>,
}

const RESOLUTIONS: [(i32, i32); 6] =
    [(1280, 720), (1600, 900), (1920, 1080), (2560, 1440), (3440, 1440), (3840, 2160)];

/// Title and description on the left, a control laid out from the right edge.
pub(super) fn setting_row(ui: &mut Ui, title: &str, desc: &str, add: impl FnOnce(&mut Ui)) {
    ui.horizontal(|ui| {
        ui.vertical(|ui| {
            ui.set_max_width((ui.available_width() - 270.0).max(120.0));
            ui.spacing_mut().item_spacing.y = 1.0;
            ui.label(theme::text(title));
            if !desc.is_empty() {
                ui.label(theme::faint(desc));
            }
        });
        ui.with_layout(Layout::right_to_left(Align::Center), add);
    });
}

fn option_row(ui: &mut Ui, opts: &mut VideoOptions, row: &Row) {
    let key = row.key.as_str();
    // Resolution is a pair. The mean is read-only and displayed under the quality choices.
    if matches!(key, "width" | "height") || row.kind == Kind::Mean {
        return;
    }
    let mut title = key.replace('_', " ");
    title[..1].make_ascii_uppercase();
    let (title, desc) = match key {
        "refresh_hz" => ("Refresh rate", "0 leaves the display's refresh rate as it is."),
        "vsync" => ("V-sync", "Synchronise frames with the display to avoid tearing."),
        "vsync_mode" => ("V-sync mode", "Used only while v-sync is on."),
        "frame_cap" => ("Frame cap", "A profile's own frame cap overrides this."),
        "ui_scale" => ("UI scale", ""),
        "aa_mode" => ("Anti-aliasing", "An active upscaler replaces anti-aliasing and render scale."),
        "anisotropy" => ("Anisotropic filtering", "Keeps textures sharp at shallow angles."),
        "soft_shadows" => ("Soft shadows", "Smooths the edges of shadows."),
        "heat_distortion" => ("Heat distortion", "Shimmer from engines and explosions."),
        "bloom" => ("Bloom", "Glow around bright lights."),
        "ambient_occlusion" => ("Ambient occlusion", "Darkens creases and contact points."),
        _ => (title.as_str(), ""),
    };
    let enabled = match key {
        "vsync_mode" => opts.flag("vsync"),
        "upscale_quality" => opts.get("upscaler") != "off",
        "aa_mode" | "render_scale" => opts.get("upscaler") == "off",
        _ => true,
    };
    ui.add_enabled_ui(enabled, |ui| match row.kind {
        Kind::Bool => {
            let mut on = opts.flag(key);
            if theme::toggle_row(ui, &mut on, title, desc) {
                opts.set_flag(key, on);
            }
        }
        Kind::Integer if key == "gamma" => {
            let mut gamma = opts.int(key).clamp(0, 100);
            let effective = 2f32.powf((gamma - 50) as f32 / 50.0);
            setting_row(ui, title, &format!("Effective gamma {effective:.2}"), |ui| {
                if ui.add_enabled_ui(opts.get(key) != row.default, |ui| theme::button(ui, "Reset")).inner.clicked() {
                    opts.set(key, &row.default);
                }
                if ui.add(egui::Slider::new(&mut gamma, 0..=100)).changed() {
                    opts.set(key, gamma);
                }
            });
        }
        Kind::Integer => setting_row(ui, title, desc, |ui| {
            let mut value = opts.int(key);
            let mut drag = egui::DragValue::new(&mut value);
            if key == "refresh_hz" {
                drag = drag.range(0..=500).suffix(" Hz");
            }
            if ui.add(drag).changed() {
                opts.set(key, value);
            }
        }),
        Kind::Choice | Kind::Detail => setting_row(ui, title, desc, |ui| {
            let selected = row.selected(opts);
            let label = match selected {
                Some(c) => c.label.replace('_', " "),
                None if key == "frame_cap" => format!("{} fps", opts.int(key)),
                None => opts.get(key).to_owned(),
            };
            egui::ComboBox::from_id_salt(key).width(210.0).selected_text(label).show_ui(ui, |ui| {
                for c in &row.levels {
                    if ui.selectable_label(selected == Some(c), c.label.replace('_', " ")).clicked() && selected != Some(c) {
                        opts.choose(row, c);
                    }
                }
            });
        }),
        Kind::Mean => {}
    });
}

fn modified(path: &Path) -> Option<SystemTime> {
    std::fs::metadata(path).and_then(|m| m.modified()).ok()
}

/// The file behind a target: a preset's, or the game's own for `None`.
fn path_of(target: Option<&str>) -> Option<PathBuf> {
    match target {
        Some(name) => Some(video::preset_path(name)),
        None => launch::video_options_path(),
    }
}

fn label_of(target: Option<&str>) -> String {
    match target {
        Some(name) => format!("the preset \"{name}\""),
        None => "video_options.txt".to_owned(),
    }
}

fn is_custom(opts: &VideoOptions) -> bool {
    let wh = (opts.int("width"), opts.int("height"));
    wh != (0, 0) && !RESOLUTIONS.contains(&wh)
}

/// (Re)reads the file being edited, dropping anything unsaved.
fn load(st: &mut State) {
    st.loaded = true;
    st.presets = video::list_presets();
    // A preset deleted or renamed outside the launcher: fall back to the game's own file.
    st.target = st.target.take().and_then(|t| st.presets.iter().find(|p| video::same_preset(p, &t)).cloned());
    st.opts = path_of(st.target.as_deref()).map(|p| VideoOptions::load(&p));
    st.pristine = st.opts.clone();
    st.custom_res = st.opts.as_ref().is_some_and(is_custom);
    st.disk_stamp = st.opts.as_ref().and_then(|o| modified(&o.path));
    st.changed_on_disk = false;
    st.disk_checked = Some(Instant::now());
}

/// Every couple of seconds: refreshes the preset list, and notices when the file being
/// edited was rewritten by the game.
fn watch_disk(st: &mut State) {
    if st.disk_checked.is_some_and(|t| t.elapsed() < DISK_RECHECK) {
        return;
    }
    st.disk_checked = Some(Instant::now());
    let presets = video::list_presets();
    if presets != st.presets {
        st.presets = presets;
    }
    let Some(path) = st.opts.as_ref().map(|o| o.path.clone()) else { return };
    if modified(&path) == st.disk_stamp {
        return;
    }
    if st.pristine == st.opts {
        // Nothing unsaved here: simply show what is on disk now.
        load(st);
    } else {
        st.changed_on_disk = true;
    }
}

pub fn show(st: &mut State, cx: &Ctx, ui: &mut egui::Ui) -> Actions {
    let mut out = Actions::default();
    body(cx, st, &mut out, ui);
    out
}

/// The "Editing" card: which file the page edits, the preset actions, and who uses it.
fn target_card(cx: &Ctx, st: &State, ui: &mut Ui) -> Option<Do> {
    let mut todo = None;
    let target = st.target.as_deref();
    let is = |name: &str| target.is_some_and(|t| video::same_preset(t, name));
    theme::card(ui, |ui| {
        ui.horizontal(|ui| {
            ui.label(theme::muted("Editing"));
            egui::ComboBox::from_id_salt("gfx_target")
                .width(280.0)
                .selected_text(target.unwrap_or(DEFAULT_LABEL))
                .show_ui(ui, |ui| {
                    if ui.selectable_label(target.is_none(), DEFAULT_LABEL).clicked() && target.is_some() {
                        todo = Some(Do::Switch(None));
                    }
                    for name in &st.presets {
                        if ui.selectable_label(is(name), name.as_str()).clicked() && !is(name) {
                            todo = Some(Do::Switch(Some(name.clone())));
                        }
                    }
                });
            ui.add_enabled_ui(st.opts.is_some(), |ui| {
                if theme::button(ui, "Save as new preset…")
                    .on_hover_text("Create a preset from the values on screen.")
                    .clicked()
                {
                    todo = Some(Do::AskSaveAs);
                }
                // Every other file: the game's own, and each preset but the one on screen.
                let mut sources: Vec<Option<&str>> = Vec::new();
                if target.is_some() {
                    sources.push(None);
                }
                sources.extend(st.presets.iter().map(String::as_str).filter(|p| !is(p)).map(Some));
                ui.add_enabled_ui(!sources.is_empty(), |ui| {
                    ui.menu_button("Copy from…", |ui| {
                        for source in &sources {
                            if ui.button(source.unwrap_or(DEFAULT_LABEL)).clicked() {
                                todo = Some(Do::CopyFrom(source.map(str::to_owned)));
                                ui.close_menu();
                            }
                        }
                    })
                    .response
                    .on_hover_text("Replace the values on screen with another file's. Nothing is written until you save.");
                });
            });
            if target.is_some() {
                ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                    ui.spacing_mut().item_spacing.x = 2.0;
                    if theme::icon_button(ui, icon::DELETE, "Delete this preset").clicked() {
                        todo = Some(Do::AskDelete);
                    }
                    if theme::icon_button(ui, icon::RENAME, "Rename this preset").clicked() {
                        todo = Some(Do::AskRename);
                    }
                    if theme::icon_button(ui, icon::COPY, "Duplicate this preset").clicked() {
                        todo = Some(Do::Duplicate);
                    }
                });
            }
        });

        if let Some(opts) = &st.opts {
            ui.add(
                egui::Label::new(RichText::new(opts.path.display().to_string()).monospace().size(12.0).color(theme::FAINT))
                    .truncate(),
            );
            if !opts.existed {
                ui.label(theme::faint(
                    "This file doesn't exist yet. It will be created with the game's defaults when you save.",
                ));
            }
        }

        let active = cx.cfg.active();
        match target {
            Some(name) => {
                let users = video::profiles_using(&cx.cfg.profiles, name);
                let in_use = active.video_preset.as_deref().is_some_and(|v| video::same_preset(v, name));
                ui.horizontal_wrapped(|ui| {
                    if in_use {
                        if theme::button(ui, &format!("Stop using for {}", active.name))
                            .on_hover_text("The active profile goes back to the game's own video_options.txt.")
                            .clicked()
                        {
                            todo = Some(Do::Assign(false));
                        }
                    } else if theme::button(ui, &format!("Use for {}", active.name))
                        .on_hover_text("Launch the active profile with this preset.")
                        .clicked()
                    {
                        todo = Some(Do::Assign(true));
                    }
                    ui.label(theme::faint(if users.is_empty() {
                        "No profile uses this preset.".to_owned()
                    } else {
                        format!("Used by: {}", users.join(", "))
                    }));
                });
                ui.label(theme::faint(
                    "A profile that uses a preset starts the game with that file instead of video_options.txt. The game reads and writes the file it is started with, so settings changed in its own video menu are saved to the preset.",
                ));
            }
            None => {
                let theirs =
                    active.video_preset.as_deref().and_then(|v| st.presets.iter().find(|p| video::same_preset(p, v)));
                match theirs {
                    Some(preset) => {
                        ui.horizontal_wrapped(|ui| {
                            ui.label(theme::faint(format!(
                                "The active profile, {}, is launched with the preset \"{preset}\", not with this file.",
                                active.name
                            )));
                            if theme::button(ui, &format!("Edit {preset}")).clicked() {
                                todo = Some(Do::Switch(Some(preset.clone())));
                            }
                        });
                    }
                    None => {
                        ui.label(theme::faint("Profiles without a preset of their own start the game with this file."));
                    }
                }
                if st.presets.is_empty() && st.opts.is_some() {
                    ui.horizontal_wrapped(|ui| {
                        ui.label(theme::faint("No presets yet. Start with one made from the values on screen:"));
                        for starter in Starter::ALL {
                            if theme::button(ui, starter.name()).on_hover_text(starter.summary()).clicked() {
                                todo = Some(Do::Starter(starter));
                            }
                        }
                    });
                }
            }
        }

        // Profiles pointing at a preset that is gone are launched with the game's own file.
        let mut missing: Vec<&str> = Vec::new();
        for v in cx.cfg.profiles.iter().filter_map(|p| p.video_preset.as_deref()).filter(|v| !v.trim().is_empty()) {
            let exists = st.presets.iter().any(|p| video::same_preset(p, v));
            if !exists && !missing.iter().any(|m| video::same_preset(m, v)) {
                missing.push(v);
            }
        }
        for preset in missing {
            let users = video::profiles_using(&cx.cfg.profiles, preset).join(", ");
            ui.horizontal_wrapped(|ui| {
                ui.label(RichText::new(icon::WARNING).color(theme::WARN));
                ui.label(
                    RichText::new(format!(
                        "The preset \"{preset}\" no longer exists, so the game starts with video_options.txt for: {users}."
                    ))
                    .color(theme::WARN)
                    .size(12.0),
                );
                if theme::button(ui, "Stop using it").clicked() {
                    todo = Some(Do::Forget(preset.to_owned()));
                }
            });
        }
    });
    todo
}

fn body(cx: &Ctx, st: &mut State, out: &mut Actions, ui: &mut egui::Ui) {
    theme::page_header(
        ui,
        "Graphics",
        "Edits the game's video options, and presets that a profile can be launched with instead.",
    );
    if !st.loaded {
        load(st);
    } else {
        watch_disk(st);
    }
    let table = video::video_table(cx.cfg.settings.game_exe.as_deref());
    for opts in st.opts.iter_mut().chain(st.pristine.iter_mut()) {
        opts.table = table.clone();
    }
    let mut todo = target_card(cx, st, ui);
    ui.add_space(6.0);
    settings(cx, st, ui, &mut todo);
    if let Some(todo) = todo {
        perform(cx, st, out, todo);
    }
    dialogs(cx, st, out, ui.ctx());
}

/// Points the profiles that use the preset `old` at `new` (`None`: the game's own file).
fn retarget(cx: &Ctx, out: &mut Actions, old: &str, new: Option<&str>) {
    let mut users = cx.cfg.profiles.clone();
    if video::retarget_profiles(&mut users, old, new) > 0 {
        let (old, new) = (old.to_owned(), new.map(str::to_owned));
        out.edit(move |c| {
            video::retarget_profiles(&mut c.profiles, &old, new.as_deref());
        });
    }
}

/// Writes the values on screen to their file. True when that worked.
fn save(st: &mut State, out: &mut Actions) -> bool {
    let Some(opts) = st.opts.as_mut() else { return false };
    opts.sync_detail();
    match opts.save() {
        Ok(()) => {
            st.pristine = Some(opts.clone());
            st.disk_stamp = modified(&opts.path);
            st.changed_on_disk = false;
            out.ok(match &st.target {
                Some(name) => format!("Preset \"{name}\" saved"),
                None => "Graphics settings saved".to_owned(),
            });
            true
        }
        Err(e) => {
            out.err(e);
            false
        }
    }
}

fn open(st: &mut State, dialog: Dialog) {
    st.dialog = Some(dialog);
    st.dialog_focus = true;
}

fn perform(cx: &Ctx, st: &mut State, out: &mut Actions, todo: Do) {
    let dirty = st.pristine != st.opts;
    match todo {
        Do::Switch(target) => {
            if dirty {
                open(st, Dialog::Leave(target));
            } else {
                st.target = target;
                load(st);
            }
        }
        Do::AskSaveAs => open(st, Dialog::SaveAs(String::new())),
        Do::AskRename => {
            if let Some(name) = st.target.clone() {
                open(st, Dialog::Rename(name));
            }
        }
        Do::AskDelete => {
            if st.target.is_some() {
                open(st, Dialog::Delete);
            }
        }
        Do::Duplicate => {
            let Some(name) = st.target.clone() else { return };
            match video::duplicate_preset(&name) {
                Ok(copy) => {
                    st.presets = video::list_presets();
                    out.ok(if dirty {
                        format!("Created \"{copy}\" from the saved preset. The unsaved changes are not in it.")
                    } else {
                        format!("Created \"{copy}\"")
                    });
                }
                Err(e) => out.err(e),
            }
        }
        Do::CopyFrom(source) => {
            let Some(path) = path_of(source.as_deref()) else {
                out.err("Windows didn't report a local app data folder, so video_options.txt can't be located.");
                return;
            };
            let from = VideoOptions::load(&path);
            if !from.existed {
                out.err(format!("There is nothing to copy: {} doesn't exist yet.", path.display()));
                return;
            }
            if let Some(opts) = st.opts.as_mut() {
                opts.copy_values_from(&from);
                st.custom_res = is_custom(opts);
                out.ok(format!("Copied the values of {}. Save to keep them.", label_of(source.as_deref())));
            }
        }
        Do::Assign(on) => {
            let Some(name) = st.target.clone() else { return };
            let id = cx.cfg.active().id;
            out.edit_profile(id, move |p| p.video_preset = on.then_some(name));
        }
        Do::Starter(starter) => {
            let Some(opts) = &st.opts else { return };
            match video::create_preset(starter.name(), &starter.options(opts)) {
                Ok((name, _)) => {
                    st.presets = video::list_presets();
                    out.ok(format!("Preset \"{name}\" created"));
                }
                Err(e) => out.err(e),
            }
        }
        Do::Forget(preset) => retarget(cx, out, &preset, None),
        Do::Save => {
            save(st, out);
        }
        Do::Revert => load(st),
    }
}

#[derive(PartialEq)]
enum Outcome {
    Open,
    Confirm,
    Cancel,
}

/// A dialog asking for a preset name. `checked` is what the name check says about `text`.
#[allow(clippy::too_many_arguments)]
fn name_modal(
    ctx: &egui::Context,
    id: &str,
    title: &str,
    body: &str,
    action: &str,
    text: &mut String,
    checked: &Result<String, String>,
    focus: bool,
) -> Outcome {
    let mut out = Outcome::Open;
    let modal = egui::Modal::new(egui::Id::new(id)).show(ctx, |ui| {
        ui.set_width(440.0);
        ui.label(theme::title(title));
        ui.label(theme::muted(body));
        ui.add_space(4.0);
        let edit = ui.add(
            egui::TextEdit::singleline(text)
                .desired_width(f32::INFINITY)
                .char_limit(video::PRESET_NAME_MAX)
                .hint_text("Preset name"),
        );
        if focus {
            edit.request_focus();
        }
        let enter = edit.lost_focus() && ui.input(|i| i.key_pressed(egui::Key::Enter));
        match checked {
            Err(problem) if !text.trim().is_empty() => ui.label(RichText::new(problem).size(12.0).color(theme::BAD)),
            _ => ui.label(theme::faint("Letters, numbers, spaces, - and _.")),
        };
        ui.add_space(8.0);
        ui.horizontal(|ui| {
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                let clicked = ui.add_enabled_ui(checked.is_ok(), |ui| theme::primary_button(ui, action)).inner.clicked();
                if (clicked || enter) && checked.is_ok() {
                    out = Outcome::Confirm;
                }
                if theme::button(ui, "Cancel").clicked() {
                    out = Outcome::Cancel;
                }
            });
        });
    });
    if out == Outcome::Open && modal.should_close() {
        out = Outcome::Cancel;
    }
    out
}

fn dialogs(cx: &Ctx, st: &mut State, out: &mut Actions, ctx: &egui::Context) {
    let Some(dialog) = st.dialog.take() else { return };
    let focus = std::mem::take(&mut st.dialog_focus);
    match dialog {
        Dialog::SaveAs(mut text) => {
            let checked = video::check_preset_name(&text, None);
            let body = format!(
                "The new preset gets the values on screen, including unsaved changes. Nothing is written to {}.",
                label_of(st.target.as_deref())
            );
            match name_modal(ctx, "gfx_save_as", "Save as new preset", &body, "Create", &mut text, &checked, focus) {
                Outcome::Open => st.dialog = Some(Dialog::SaveAs(text)),
                Outcome::Cancel => {}
                Outcome::Confirm => {
                    let Some(mut source) = st.opts.clone() else { return };
                    source.sync_detail();
                    match video::create_preset(&text, &source) {
                        Ok((name, saved)) => {
                            st.target = Some(name.clone());
                            st.presets = video::list_presets();
                            st.custom_res = is_custom(&saved);
                            st.disk_stamp = modified(&saved.path);
                            st.changed_on_disk = false;
                            st.pristine = Some(saved.clone());
                            st.opts = Some(saved);
                            out.ok(format!("Preset \"{name}\" created"));
                        }
                        Err(e) => {
                            out.err(e);
                            st.dialog = Some(Dialog::SaveAs(text));
                        }
                    }
                }
            }
        }
        Dialog::Rename(mut text) => {
            let Some(old) = st.target.clone() else { return };
            let checked = video::check_preset_name(&text, Some(&old));
            let body = "Profiles that use the preset follow it to its new name.";
            match name_modal(ctx, "gfx_rename", &format!("Rename \"{old}\""), body, "Rename", &mut text, &checked, focus) {
                Outcome::Open => st.dialog = Some(Dialog::Rename(text)),
                Outcome::Cancel => {}
                Outcome::Confirm => match video::rename_preset(&old, &text) {
                    Ok(new) => {
                        let path = video::preset_path(&new);
                        for opts in [st.opts.as_mut(), st.pristine.as_mut()].into_iter().flatten() {
                            opts.path = path.clone();
                        }
                        retarget(cx, out, &old, Some(&new));
                        st.disk_stamp = modified(&path);
                        st.presets = video::list_presets();
                        if new != old {
                            out.ok(format!("Renamed to \"{new}\""));
                        }
                        st.target = Some(new);
                    }
                    Err(e) => {
                        out.err(e);
                        st.dialog = Some(Dialog::Rename(text));
                    }
                },
            }
        }
        Dialog::Delete => {
            let Some(name) = st.target.clone() else { return };
            let users = video::profiles_using(&cx.cfg.profiles, &name);
            let mut confirm = false;
            let mut cancel = false;
            let modal = egui::Modal::new(egui::Id::new("gfx_delete")).show(ctx, |ui| {
                ui.set_width(440.0);
                ui.label(theme::title(format!("Delete the preset \"{name}\"?")));
                ui.label(theme::muted("Its file is moved to the Recycle Bin."));
                if !users.is_empty() {
                    ui.label(
                        RichText::new(format!(
                            "{}  Used by: {}. They will start the game with video_options.txt again.",
                            icon::WARNING,
                            users.join(", ")
                        ))
                        .color(theme::WARN),
                    );
                }
                ui.add_space(8.0);
                ui.horizontal(|ui| {
                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                        if theme::danger_button(ui, "Delete").clicked() {
                            confirm = true;
                        }
                        if theme::button(ui, "Cancel").clicked() {
                            cancel = true;
                        }
                    });
                });
            });
            if confirm {
                match video::delete_preset(&name) {
                    Ok(()) => {
                        retarget(cx, out, &name, None);
                        st.target = None;
                        load(st);
                        out.ok(format!("Preset \"{name}\" deleted"));
                    }
                    Err(e) => out.err(e),
                }
            } else if !cancel && !modal.should_close() {
                st.dialog = Some(Dialog::Delete);
            }
        }
        Dialog::Leave(target) => {
            let mut save_first = false;
            let mut discard = false;
            let mut cancel = false;
            let modal = egui::Modal::new(egui::Id::new("gfx_leave")).show(ctx, |ui| {
                ui.set_width(440.0);
                ui.label(theme::title("Unsaved changes"));
                ui.label(theme::muted(format!(
                    "The changes to {} haven't been saved. Switching to {} without saving loses them.",
                    label_of(st.target.as_deref()),
                    label_of(target.as_deref())
                )));
                ui.add_space(8.0);
                ui.horizontal(|ui| {
                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                        if theme::primary_button(ui, "Save and switch").clicked() {
                            save_first = true;
                        }
                        if theme::danger_button(ui, "Discard changes").clicked() {
                            discard = true;
                        }
                        if theme::button(ui, "Cancel").clicked() {
                            cancel = true;
                        }
                    });
                });
            });
            if save_first {
                if save(st, out) {
                    st.target = target;
                    load(st);
                }
            } else if discard {
                st.target = target;
                load(st);
            } else if !cancel && !modal.should_close() {
                st.dialog = Some(Dialog::Leave(target));
            }
        }
    }
}

/// The save row and the cards of settings for the file being edited.
fn settings(cx: &Ctx, st: &mut State, ui: &mut egui::Ui, todo: &mut Option<Do>) {
    let Some(opts) = st.opts.as_mut() else {
        theme::empty_state(
            ui,
            icon::DISPLAY,
            "Settings folder not found",
            "Windows didn't report a local app data folder, so video_options.txt can't be located.",
        );
        return;
    };
    let dirty = st.pristine.as_ref() != Some(&*opts);

    // Action row: stays put above the scrolling cards.
    ui.horizontal(|ui| {
        if ui.add_enabled_ui(dirty || !opts.existed, |ui| theme::primary_button(ui, "Save changes")).inner.clicked() {
            *todo = Some(Do::Save);
        }
        if theme::button(ui, "Revert").on_hover_text("Reload the file from disk").clicked() {
            *todo = Some(Do::Revert);
        }
        ui.add_space(4.0);
        let (dot, _) = ui.allocate_exact_size(vec2(8.0, 8.0), Sense::hover());
        if dirty {
            ui.painter().circle_filled(dot.center(), 4.0, theme::WARN);
            ui.label(RichText::new("Unsaved changes").color(theme::WARN).size(12.0));
        } else {
            ui.painter().circle_filled(dot.center(), 4.0, theme::FAINT);
            ui.label(theme::faint("No unsaved changes"));
        }
    });
    if st.changed_on_disk {
        ui.horizontal(|ui| {
            ui.label(RichText::new(icon::WARNING).color(theme::WARN));
            ui.label(
                RichText::new(
                    "This file was changed on disk after it was loaded here (the game rewrites it when its own video menu is used). Saving replaces those changes; Revert shows them.",
                )
                .color(theme::WARN)
                .size(12.0),
            );
        });
    }
    if cx.runner.is_running() {
        ui.horizontal(|ui| {
            ui.label(RichText::new(icon::WARNING).color(theme::WARN));
            ui.label(
                RichText::new(
                    "The game is running. It reads its options file only at startup, and rewrites it when you press Apply in its own video menu.",
                )
                .color(theme::WARN)
                .size(12.0),
            );
        });
    }
    ui.add_space(6.0);

    egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
        let table = opts.table.clone();
        // ---- Display
        theme::card(ui, |ui| {
            ui.label(theme::title("Display"));
            let wh = (opts.int("width"), opts.int("height"));
            let selected = if st.custom_res {
                "Custom".to_owned()
            } else if wh == (0, 0) {
                "Game default (1280×720 window)".to_owned()
            } else {
                format!("{}×{}", wh.0, wh.1)
            };
            setting_row(ui, "Resolution", "", |ui| {
                egui::ComboBox::from_id_salt("gfx_resolution").width(240.0).selected_text(selected).show_ui(ui, |ui| {
                    if ui.selectable_label(!st.custom_res && wh == (0, 0), "Game default (1280×720 window)").clicked() {
                        st.custom_res = false;
                        opts.set("width", 0);
                        opts.set("height", 0);
                    }
                    for (w, h) in RESOLUTIONS {
                        if ui.selectable_label(!st.custom_res && wh == (w, h), format!("{w}×{h}")).clicked() {
                            st.custom_res = false;
                            opts.set("width", w);
                            opts.set("height", h);
                        }
                    }
                    if ui.selectable_label(st.custom_res, "Custom").clicked() && !st.custom_res {
                        st.custom_res = true;
                        if wh.0 <= 0 || wh.1 <= 0 {
                            opts.set("width", 1280);
                            opts.set("height", 720);
                        }
                    }
                });
            });
            if st.custom_res {
                setting_row(ui, "Custom size", "Width × height in pixels.", |ui| {
                    let (mut w, mut h) = (opts.int("width"), opts.int("height"));
                    if ui.add(egui::DragValue::new(&mut h).range(480..=4320).speed(2.0)).changed() {
                        opts.set("height", h);
                    }
                    ui.label(theme::muted("×"));
                    if ui.add(egui::DragValue::new(&mut w).range(640..=7680).speed(2.0)).changed() {
                        opts.set("width", w);
                    }
                });
            }
            for row in table.options.iter().filter(|row| row.group == "display") {
                option_row(ui, opts, row);
            }
        });

        ui.add_space(6.0);
        theme::card(ui, |ui| {
            ui.label(theme::title("Quality"));
            let current = opts.current_preset().map(str::to_owned);
            ui.horizontal(|ui| {
                ui.label(theme::muted("Detail level"));
                for preset in &table.presets {
                    if super::mods::filter_chip(ui, &preset.label, current.as_ref() == Some(&preset.label)).clicked() {
                        opts.apply_preset(preset.value);
                    }
                }
                if current.is_none() {
                    theme::chip(ui, "Custom", theme::MUTED);
                }
            });
            ui.add_space(4.0);
            for row in table.options.iter().filter(|row| row.group == "quality") {
                option_row(ui, opts, row);
            }
            ui.add_space(2.0);
            theme::separator(ui);
            theme::kv(ui, "Overall detail", theme::text(format!("{} / 100", opts.mean_detail())));
        });

        for (group, title) in [("image", "Image"), ("effects", "Effects")] {
            ui.add_space(6.0);
            theme::card(ui, |ui| {
                ui.label(theme::title(title));
                for row in table.options.iter().filter(|row| row.group == group) {
                    option_row(ui, opts, row);
                }
            });
        }

        // ---- Unknown
        let unknown = opts.unknown_keys();
        if !unknown.is_empty() {
            ui.add_space(6.0);
            theme::card(ui, |ui| {
                ui.label(theme::title("Other settings in this file"));
                ui.label(theme::faint(
                    "Settings the launcher doesn't recognise, and comments, are kept exactly as they are.",
                ));
                theme::inset_frame().show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    ui.spacing_mut().item_spacing.y = 2.0;
                    for line in &unknown {
                        ui.label(theme::mono(line.clone()));
                    }
                });
            });
        }
        ui.add_space(24.0);
    });
}

#[test]
fn graphics_displays_the_concrete_cap() {
    use crate::pages::testing::{frame, World, FRAME_CAP_CASES};

    let world = World::default();
    for (cap, label) in FRAME_CAP_CASES {
        let mut opts = VideoOptions::default();
        if let Some(value) = cap {
            opts.set("frame_cap", value);
        }
        let mut st = State { opts: Some(opts.clone()), ..Default::default() };
        let text = frame(|ui| settings(&world.ctx(), &mut st, ui, &mut None));
        let expected = if cap.is_none() { "No cap" } else { label };
        assert!(text.iter().any(|s| s == expected), "missing {expected}");
        assert_eq!(st.opts, Some(opts));
    }
}

#[test]
fn graphics_draws_the_saved_anti_alias_mode_and_detail_thresholds() {
    let mut opts = VideoOptions::default();
    opts.set("anti_alias", 63);
    opts.set("aa_mode", "msaa8");
    opts.set("shadow_detail", 17);
    let table = opts.table.clone();
    let text = crate::pages::testing::frame(|ui| {
        for row in &table.options {
            if matches!(row.key.as_str(), "aa_mode" | "shadow_detail") {
                option_row(ui, &mut opts, row);
            }
        }
    });
    assert!(text.iter().any(|s| s == "MSAA 8x"));
    assert!(text.iter().any(|s| s == "Low"));
    assert_eq!(opts.int("shadow_detail"), 17);
}
