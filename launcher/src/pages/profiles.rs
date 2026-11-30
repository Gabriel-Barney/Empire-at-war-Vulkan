//! Profiles: named sets of mods with their own load order, saves, launch options and notes.

use super::graphics::setting_row;
use super::mods::paint_icon;
use super::{Action, Actions, Check, Ctx};
use crate::app::open_in_explorer;
use crate::config::Objective;
use crate::conflicts::{self, PairOverlap, Report, Severity as ConflictSeverity};
use crate::mods::{self, ModInfo, ModSource};
use crate::profile_io::{self, Installed, ProfileFile, Status as ImportStatus};
use crate::shortcut;
use crate::steam::same_path;
use crate::theme::{self, icon};
use crate::workshop::Workshop;
use crate::{launch, video, workshop};
use egui::{
    vec2, Align, Align2, CornerRadius, CursorIcon, FontFamily, FontId, Layout, Margin, Rect, RichText, Sense, Stroke,
};
use std::path::{Path, PathBuf};

#[derive(Default)]
pub struct State {
    /// Index of the mod row being dragged.
    drag: Option<usize>,
    confirm_delete: Option<u64>,
    new_objective: String,
    /// A profile file that was opened and is waiting in the review dialog.
    import: Option<Import>,
    presets: Option<PresetCache>,
    /// the resolved stack of the active profile's mods (alamo_mod_check --resolve).
    resolver: crate::stack::Resolver,
}

struct Import {
    file: ProfileFile,
    /// The name the new profile gets; editable in the dialog.
    name: String,
    source: PathBuf,
}

/// Graphics preset names, re-read from disk every couple of seconds.
struct PresetCache {
    read_at: f64,
    names: Vec<String>,
    /// The preset the profile named when this was read, and whether its file was there.
    checked: Option<String>,
    missing: bool,
}

/// Below this width the profile list moves above the editor.
const NARROW: f32 = 720.0;

const FRAME_CAPS: [(Option<i32>, &str); 10] = [
    (None, "Use graphics setting"),
    (Some(0), "No cap"),
    (Some(-1), "Display refresh rate"),
    (Some(30), "30 fps"),
    (Some(60), "60 fps"),
    (Some(90), "90 fps"),
    (Some(120), "120 fps"),
    (Some(144), "144 fps"),
    (Some(165), "165 fps"),
    (Some(240), "240 fps"),
];

/// `ws` is the Steam connection (Workshop mods not on disk yet); `check` the conflict check of
/// the active profile, which the app runs for this page and Play ([`conflict_input`]).
pub fn show(st: &mut State, cx: &Ctx, ws: &Workshop, check: Check, ui: &mut egui::Ui) -> Actions {
    let mut out = Actions::default();
    theme::page_header(ui, "Profiles", "Named sets of mods.");
    let avail = ui.available_size();
    if avail.x < NARROW {
        // A narrow pane (the page shares the window with another): the list becomes a
        // picker above the editor, and everything scrolls together.
        egui::ScrollArea::vertical().id_salt("profile_editor").auto_shrink([false, false]).show(ui, |ui| {
            profile_picker(cx, st, &mut out, ui);
            ui.add_space(6.0);
            let id = cx.cfg.active().id;
            ui.push_id(id, |ui| editor(cx, ws, st, &mut out, ui, check));
            ui.add_space(24.0);
        });
    } else {
        ui.horizontal_top(|ui| {
            ui.allocate_ui_with_layout(vec2(270.0, avail.y), Layout::top_down(Align::Min), |ui| {
                profile_list(cx, st, &mut out, ui, avail.y);
            });
            ui.add_space(8.0);
            let w = ui.available_width();
            ui.allocate_ui_with_layout(vec2(w, avail.y), Layout::top_down(Align::Min), |ui| {
                egui::ScrollArea::vertical().id_salt("profile_editor").auto_shrink([false, false]).show(ui, |ui| {
                    let id = cx.cfg.active().id;
                    ui.push_id(id, |ui| editor(cx, ws, st, &mut out, ui, check));
                    ui.add_space(24.0);
                });
            });
        });
    }
    delete_modal(cx, st, &mut out, ui.ctx());
    import_modal(cx, ws, st, &mut out, ui.ctx());
    out
}

// ------------------------------------------------------------------ conflicts (shared with Play)

/// What the conflict check reads for the active profile.
pub fn conflict_input(cx: &Ctx) -> conflicts::Input {
    conflicts::Input {
        mods: cx
            .cfg
            .active()
            .mods
            .iter()
            .map(|path| {
                let info = cx.find_mod(path);
                conflicts::ModInput {
                    name: cx.mod_name(path),
                    path: path.clone(),
                    workshop_id: info.and_then(|m| m.workshop_id.clone()),
                    present: info.is_some(),
                    version: info.map(|m| m.version.clone()).unwrap_or_default(),
                }
            })
            .collect(),
        foc: mods::foc_dir(cx.steam, &cx.cfg.settings),
        exe: cx.mod_check.map(Path::to_path_buf),
    }
}

fn plural(n: usize, one: &str, many: &str) -> String {
    if n == 1 {
        format!("1 {one}")
    } else {
        format!("{n} {many}")
    }
}

/// "14 files (3 XML, 212 definitions replaced, 5 dropped)".
fn overlap_text(p: &PairOverlap) -> String {
    let mut text = plural(p.shared_files.len(), "file", "files");
    if p.xml_files > 0 {
        let mut parts = vec![format!("{} XML", p.xml_files)];
        if p.definitions > 0 {
            parts.push(format!("{} replaced", plural(p.definitions, "definition", "definitions")));
        }
        if p.lost_definitions > 0 {
            parts.push(format!("{} dropped", plural(p.lost_definitions, "definition", "definitions")));
        }
        text.push_str(&format!(" ({})", parts.join(", ")));
    }
    text
}

// ------------------------------------------------------------------ left: list

fn profile_list(cx: &Ctx, st: &mut State, out: &mut Actions, ui: &mut egui::Ui, height: f32) {
    let running = cx.runner.running_profile();
    let active = cx.cfg.active().id;
    let mut import = false;
    let mut export = false;
    theme::card(ui, |ui| {
        theme::overline(ui, "Profiles");
        let mut select = None;
        egui::ScrollArea::vertical().id_salt("profile_list").max_height((height - 240.0).max(120.0)).show(ui, |ui| {
            ui.spacing_mut().item_spacing.y = 4.0;
            for p in &cx.cfg.profiles {
                let (resp, _) = theme::list_row(ui, p.id == active, |ui| {
                    ui.spacing_mut().item_spacing.y = 1.0;
                    let name = if p.name.trim().is_empty() { "Unnamed profile".to_owned() } else { p.name.clone() };
                    ui.add(egui::Label::new(theme::strong(name)).truncate().selectable(false));
                    let mods = if p.mods.is_empty() { "No mods".to_owned() } else { plural(p.mods.len(), "mod", "mods") };
                    let mut line = format!("{mods} · {}", theme::fmt_duration(p.play_seconds));
                    if running == Some(p.id) {
                        line.push_str(" · running");
                    }
                    ui.add(egui::Label::new(theme::faint(line)).truncate().selectable(false));
                });
                if resp.clicked() {
                    select = Some(p.id);
                }
            }
        });
        if let Some(id) = select {
            select_profile(cx, st, out, id);
        }

        ui.add_space(4.0);
        theme::separator(ui);
        ui.add_space(4.0);
        if theme::primary_button(ui, &format!("{}  New profile", icon::ADD)).clicked() {
            new_profile(st, out);
        }
        ui.horizontal(|ui| profile_buttons(cx, st, out, ui, false));
        ui.horizontal(|ui| (import, export) = share_buttons(ui));
    });
    if import {
        start_import(cx, st, out);
    }
    if export {
        export_active(cx, out);
    }
}

/// The profile list for a narrow pane: a drop-down and a row of buttons.
fn profile_picker(cx: &Ctx, st: &mut State, out: &mut Actions, ui: &mut egui::Ui) {
    let active = cx.cfg.active().id;
    let mut import = false;
    let mut export = false;
    theme::card(ui, |ui| {
        theme::overline(ui, "Profile");
        let label = |name: &str| if name.trim().is_empty() { "Unnamed profile".to_owned() } else { name.to_owned() };
        let mut select = None;
        egui::ComboBox::from_id_salt("profile_picker")
            .width(ui.available_width())
            .selected_text(label(&cx.cfg.active().name))
            .show_ui(ui, |ui| {
                for p in &cx.cfg.profiles {
                    if ui.selectable_label(p.id == active, label(&p.name)).clicked() {
                        select = Some(p.id);
                    }
                }
            });
        if let Some(id) = select {
            select_profile(cx, st, out, id);
        }
        ui.horizontal_wrapped(|ui| {
            profile_buttons(cx, st, out, ui, true);
            (import, export) = share_buttons(ui);
        });
    });
    if import {
        start_import(cx, st, out);
    }
    if export {
        export_active(cx, out);
    }
}

fn select_profile(cx: &Ctx, st: &mut State, out: &mut Actions, id: u64) {
    if id != cx.cfg.active().id {
        out.edit(move |c| c.active_profile = id);
        st.drag = None;
        st.new_objective.clear();
    }
}

fn new_profile(st: &mut State, out: &mut Actions) {
    out.edit(|c| {
        let id = c.add_profile("New profile");
        c.active_profile = id;
    });
    st.drag = None;
}

/// Duplicate and Delete, and New when `with_new` (the wide list has its own, bigger one).
fn profile_buttons(cx: &Ctx, st: &mut State, out: &mut Actions, ui: &mut egui::Ui, with_new: bool) {
    let running = cx.runner.running_profile();
    let active = cx.cfg.active().id;
    if with_new && theme::primary_button(ui, &format!("{}  New", icon::ADD)).clicked() {
        new_profile(st, out);
        return;
    }
    if theme::button(ui, "Duplicate").on_hover_text("Copy the active profile").clicked() {
        out.edit(move |c| {
            if let Some(id) = c.duplicate_profile(active) {
                c.active_profile = id;
            }
        });
        st.drag = None;
    }
    let only = cx.cfg.profiles.len() <= 1;
    let delete = ui
        .add_enabled_ui(!only, |ui| theme::danger_button(ui, "Delete"))
        .inner
        .on_disabled_hover_text("The last profile can't be deleted.");
    if delete.clicked() {
        if running == Some(active) {
            out.err("The game is running with this profile. Close the game before deleting it.");
        } else {
            st.confirm_delete = Some(active);
        }
    }
}

/// Import and Export. Returns which was pressed.
fn share_buttons(ui: &mut egui::Ui) -> (bool, bool) {
    let import = theme::button(ui, "Import").on_hover_text("Make a profile from a .ccprofile file").clicked();
    let export = theme::button(ui, "Export").on_hover_text("Save the active profile to a file you can share").clicked();
    (import, export)
}

fn delete_modal(cx: &Ctx, st: &mut State, out: &mut Actions, ctx: &egui::Context) {
    let Some(id) = st.confirm_delete else { return };
    let Some(name) = cx.cfg.profiles.iter().find(|p| p.id == id).map(|p| p.name.clone()) else {
        st.confirm_delete = None;
        return;
    };
    let mut confirm = false;
    let mut cancel = false;
    let modal = egui::Modal::new(egui::Id::new("delete_profile")).show(ctx, |ui| {
        ui.set_width(400.0);
        ui.label(theme::title(format!("Delete \"{name}\"?")));
        ui.label(theme::muted(
            "Its mod list, launch options, objectives and notes are removed. Mods and save files stay on disk.",
        ));
        ui.add_space(8.0);
        ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
            if theme::danger_button(ui, "Delete profile").clicked() {
                confirm = true;
            }
            if theme::button(ui, "Cancel").clicked() {
                cancel = true;
            }
        });
    });
    if confirm {
        st.confirm_delete = None;
        if cx.cfg.profiles.len() <= 1 {
            out.err("The last profile can't be deleted.");
        } else if cx.runner.running_profile() == Some(id) {
            out.err("The game is running with this profile. Close the game before deleting it.");
        } else if cx.cfg.profiles.iter().any(|p| p.id == id) {
            out.edit(move |c| delete_profile(c, id));
            st.drag = None;
            out.ok(format!("Deleted profile \"{name}\""));
        }
    } else if cancel || modal.should_close() {
        st.confirm_delete = None;
    }
}

/// Removes a profile, never the last one. When it was the active one, the profile that took its
/// place in the list becomes active.
fn delete_profile(c: &mut crate::config::Config, id: u64) {
    let Some(idx) = c.profiles.iter().position(|p| p.id == id) else { return };
    if c.profiles.len() <= 1 {
        return;
    }
    c.profiles.remove(idx);
    if c.active_profile == id || !c.profiles.iter().any(|p| p.id == c.active_profile) {
        let next = idx.min(c.profiles.len() - 1);
        c.active_profile = c.profiles[next].id;
    }
}

// ------------------------------------------------------------------ export and import

fn installed_of(m: &ModInfo) -> Installed {
    Installed {
        path: m.path.clone(),
        folder: m.folder.clone(),
        name: m.name.clone(),
        workshop_id: m.workshop_id.clone(),
        from_workshop: m.source == ModSource::Workshop,
    }
}

fn export_active(cx: &Ctx, out: &mut Actions) {
    let profile = cx.cfg.active().clone();
    let exported =
        profile_io::export(&profile, |p| cx.find_mod(p).map(installed_of), cx.steam.workshop_dir.as_deref());
    let picked = rfd::FileDialog::new()
        .set_title("Export profile")
        .add_filter("Command Center profile", &[profile_io::EXTENSION])
        .set_file_name(profile_io::default_file_name(&profile.name))
        .save_file();
    let Some(mut path) = picked else { return };
    if path.extension().is_none() {
        path.set_extension(profile_io::EXTENSION);
    }
    match profile_io::save(&path, &exported.file) {
        Ok(()) => {
            let mut text = format!("Exported \"{}\" to {}", profile.name, path.display());
            if exported.dropped_extra_args {
                text.push_str(". The extra arguments were left out because they contain a folder path.");
            }
            out.ok(text);
        }
        Err(e) => out.err(e),
    }
}

fn start_import(cx: &Ctx, st: &mut State, out: &mut Actions) {
    let picked = rfd::FileDialog::new()
        .set_title("Import profile")
        .add_filter("Command Center profile", &[profile_io::EXTENSION])
        .add_filter("All files", &["*"])
        .pick_file();
    let Some(path) = picked else { return };
    match profile_io::load(&path) {
        Ok(file) => {
            let names: Vec<String> = cx.cfg.profiles.iter().map(|p| p.name.clone()).collect();
            st.import = Some(Import { name: profile_io::unique_name(&file.name, &names), file, source: path });
        }
        Err(e) => out.err(e),
    }
}

/// What the review dialog shows next to a Workshop mod that isn't on disk.
struct MissingItem {
    busy: bool,
    subscribed: bool,
    /// "Downloading 40%", when Steam is at it.
    progress: Option<String>,
}

fn import_modal(cx: &Ctx, ws: &Workshop, st: &mut State, out: &mut Actions, ctx: &egui::Context) {
    let Some(imp) = st.import.as_mut() else { return };
    let installed: Vec<Installed> = cx.mods.iter().map(installed_of).collect();
    let workshop_dir = cx.steam.workshop_dir.clone();
    let resolved = profile_io::resolve(&imp.file, &installed, workshop_dir.as_deref());
    let names: Vec<String> = cx.cfg.profiles.iter().map(|p| p.name.clone()).collect();

    let state_of = |id: u64| {
        let status = ws.item_status(id);
        MissingItem {
            busy: ws.is_busy(id),
            subscribed: ws.is_subscribed(id),
            progress: status.downloading.then(|| match status.percent() {
                Some(p) => format!("Downloading {p}%"),
                None => "Download queued".to_owned(),
            }),
        }
    };
    let missing_ws: Vec<u64> = resolved
        .iter()
        .filter_map(|r| match r.status {
            ImportStatus::MissingWorkshop { id, .. } => Some(id),
            _ => None,
        })
        .collect();
    let missing_local = resolved.iter().filter(|r| r.status == ImportStatus::MissingLocal).count();
    let to_subscribe: Vec<u64> = missing_ws
        .iter()
        .copied()
        .filter(|id| {
            let s = state_of(*id);
            !s.busy && !s.subscribed
        })
        .collect();
    let preset_missing = imp
        .file
        .video_preset
        .as_deref()
        .is_some_and(|name| !st.presets.as_ref().is_some_and(|c| c.names.iter().any(|n| n.eq_ignore_ascii_case(name))));

    let mut create = false;
    let mut cancel = false;
    let mut subscribe: Vec<u64> = Vec::new();
    let modal = egui::Modal::new(egui::Id::new("import_profile")).show(ctx, |ui| {
        ui.set_width(600.0);
        ui.label(theme::title("Import profile"));
        ui.add(
            egui::Label::new(theme::faint(format!(
                "From {}. Nothing is created until you press Create profile.",
                imp.source.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default()
            )))
            .truncate(),
        );
        ui.add_space(2.0);

        theme::overline(ui, "Name");
        ui.add(
            egui::TextEdit::singleline(&mut imp.name)
                .font(FontId::new(16.0, theme::semibold()))
                .desired_width(f32::INFINITY)
                .margin(Margin::symmetric(8, 5))
                .hint_text("Profile name"),
        );
        let typed = imp.name.trim();
        let final_name = profile_io::unique_name(if typed.is_empty() { "Imported profile" } else { typed }, &names);
        if final_name != typed {
            ui.label(theme::faint(format!("A profile with that name exists already; this one will be called \"{final_name}\".")));
        }

        // ---- what else is in the file
        let f = &imp.file;
        let mut settings: Vec<String> = Vec::new();
        if f.options.skip_intro {
            settings.push("skip intro".into());
        }
        if f.options.frame_overlay {
            settings.push("frame overlay".into());
        }
        if let Some(n) = f.options.worker_threads {
            settings.push(format!("{n} worker threads"));
        }
        if let Some(cap) = f.options.frame_cap {
            settings.push(match cap {
                0 => "no frame cap".to_owned(),
                c if c < 0 => "frame cap at the display's rate".to_owned(),
                c => format!("{c} fps cap"),
            });
        }
        if f.separate_saves {
            settings.push("its own save folder".into());
        }
        if f.checkpoint_before_launch {
            settings.push(format!("checkpoint before launch (keep {})", f.checkpoint_keep));
        }
        if f.checkpoint_every_minutes > 0 {
            settings.push(format!("checkpoint every {} min", f.checkpoint_every_minutes));
        }
        if !f.objectives.is_empty() {
            settings.push(plural(f.objectives.len(), "objective", "objectives"));
        }
        if !f.notes.trim().is_empty() {
            settings.push("notes".into());
        }
        if !settings.is_empty() {
            ui.add(egui::Label::new(theme::muted(format!("Also sets: {}.", settings.join(", ")))).wrap());
        }
        if let Some(preset) = &f.video_preset {
            let text = if preset_missing {
                format!("Graphics preset \"{preset}\": there is no preset of that name on this PC, so the game's own video options are used until you make one or pick another.")
            } else {
                format!("Graphics preset \"{preset}\": uses your preset of that name. A profile file carries the preset's name, not its settings.")
            };
            ui.add(egui::Label::new(theme::faint(text)).wrap());
        }
        if !f.options.extra_args.trim().is_empty() {
            ui.label(theme::faint("Extra arguments passed to the game:"));
            theme::inset_frame().show(ui, |ui| {
                ui.set_width(ui.available_width());
                ui.add(egui::Label::new(theme::mono(f.options.extra_args.clone())).wrap());
            });
        }

        // ---- mods
        ui.add_space(4.0);
        theme::overline(ui, "Mods, in load order");
        if resolved.is_empty() {
            ui.label(theme::muted("None: this profile runs unmodded Forces of Corruption."));
        }
        egui::ScrollArea::vertical().id_salt("import_mods").max_height(260.0).show(ui, |ui| {
            ui.spacing_mut().item_spacing.y = 4.0;
            for (i, r) in resolved.iter().enumerate() {
                egui::Frame::new()
                    .fill(theme::FIELD)
                    .stroke(Stroke::new(1.0_f32, theme::BORDER))
                    .corner_radius(CornerRadius::same(8))
                    .inner_margin(Margin::symmetric(8, 4))
                    .show(ui, |ui| {
                        ui.set_width(ui.available_width());
                        ui.horizontal(|ui| {
                            ui.add_sized([20.0, 20.0], egui::Label::new(theme::muted((i + 1).to_string())).selectable(false));
                            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                                match &r.status {
                                    ImportStatus::Installed(path) => {
                                        theme::chip(ui, "Installed", theme::GOOD).on_hover_text(path.display().to_string());
                                    }
                                    ImportStatus::MissingLocal => {
                                        theme::chip(ui, "Missing local mod", theme::BAD).on_hover_text(
                                            "This mod didn't come from the Workshop, so the launcher can't fetch it. It is left out of the profile.",
                                        );
                                    }
                                    ImportStatus::MissingWorkshop { id, .. } => {
                                        let s = state_of(*id);
                                        if s.busy {
                                            theme::chip(ui, "Waiting for Steam…", theme::ACCENT_HI);
                                        } else if let Some(progress) = &s.progress {
                                            theme::chip(ui, progress.clone(), theme::ACCENT_HI);
                                        } else if s.subscribed {
                                            theme::chip(ui, "Subscribed, waiting for Steam", theme::ACCENT_HI);
                                        } else {
                                            let button = theme::button(ui, "Subscribe in Steam")
                                                .on_hover_text("Opens the item's page in Steam: press Subscribe there.");
                                            if button.clicked() {
                                                subscribe.push(*id);
                                            }
                                        }
                                        theme::chip(ui, "Missing Workshop mod", theme::WARN)
                                            .on_hover_text(format!("Workshop item {id} isn't installed on this PC."));
                                    }
                                }
                                ui.with_layout(Layout::left_to_right(Align::Center), |ui| {
                                    ui.add(egui::Label::new(theme::text(r.entry.name().to_owned())).truncate());
                                });
                            });
                        });
                    });
            }
        });

        // ---- what happens with the missing ones
        if !missing_ws.is_empty() {
            let text = if workshop_dir.is_none() {
                "Steam's Workshop folder wasn't found on this PC, so missing Workshop mods can't be given a place in the profile. Add them on this page once they are installed."
            } else {
                "Missing Workshop mods keep their place in the load order. They show as not downloaded, and the profile can't be launched, until Steam has finished downloading them. No need to keep this window open."
            };
            ui.add(egui::Label::new(theme::faint(text)).wrap());
            ui.add(
                egui::Label::new(theme::faint(
                    "Subscribing opens each item's page in Steam, one after the other: press Subscribe on each. The next one opens once Steam has the previous one.",
                ))
                .wrap(),
            );
        }
        if missing_local > 0 {
            ui.add(
                egui::Label::new(theme::faint(format!(
                    "{} from outside the Workshop can't be fetched and {} left out. Install {} and add {} to the profile afterwards.",
                    plural(missing_local, "mod", "mods"),
                    if missing_local == 1 { "is" } else { "are" },
                    if missing_local == 1 { "it" } else { "them" },
                    if missing_local == 1 { "it" } else { "them" },
                )))
                .wrap(),
            );
        }

        ui.add_space(8.0);
        ui.horizontal(|ui| {
            if !to_subscribe.is_empty() {
                let label = format!("Subscribe to all missing in Steam ({})", to_subscribe.len());
                if theme::button(ui, &label).clicked() {
                    subscribe.extend(to_subscribe.iter().copied());
                }
            }
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                if theme::primary_button(ui, "Create profile").clicked() {
                    create = true;
                }
                if theme::button(ui, "Cancel").clicked() {
                    cancel = true;
                }
            });
        });
    });

    for id in subscribe {
        out.push(Action::Subscribe(id));
    }
    if create {
        let Some(imp) = st.import.take() else { return };
        let typed = imp.name.trim();
        let name = profile_io::unique_name(if typed.is_empty() { "Imported profile" } else { typed }, &names);
        // Built here for the message; it takes the id the config gives the new profile.
        let mut built = profile_io::build_profile(0, &name, &imp.file, &resolved);
        let placed = built.mods.len();
        let added = name.clone();
        out.edit(move |c| {
            let id = c.add_profile(&added);
            built.id = id;
            if let Some(slot) = c.profiles.iter_mut().find(|p| p.id == id) {
                *slot = built;
            }
            c.active_profile = id;
        });
        st.drag = None;
        st.new_objective.clear();
        let left_out = resolved.len() - placed;
        let waiting = missing_ws.len().min(placed);
        let mut text = format!("Imported \"{name}\" with {}", plural(placed, "mod", "mods"));
        if workshop_dir.is_some() && waiting > 0 {
            text.push_str(&format!(", {waiting} still to be downloaded"));
        }
        if left_out > 0 {
            text.push_str(&format!(". {} left out", plural(left_out, "mod was", "mods were")));
        }
        out.ok(text);
    } else if cancel || modal.should_close() {
        st.import = None;
    }
}

// ------------------------------------------------------------------ right: editor

/// A card whose body can be folded away. The header shows `summary` while it is folded.
fn section(ui: &mut egui::Ui, key: &str, title: &str, summary: &str, default_open: bool, add: impl FnOnce(&mut egui::Ui)) {
    let id = egui::Id::new(("profile_section", key));
    let mut open = ui.data(|d| d.get_temp::<bool>(id)).unwrap_or(default_open);
    theme::card(ui, |ui| {
        let mut toggle = false;
        ui.horizontal(|ui| {
            let label = ui.add(egui::Label::new(theme::title(title)).selectable(false).sense(Sense::click()));
            toggle |= label.on_hover_cursor(CursorIcon::PointingHand).clicked();
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                let (glyph, tip) = if open { (icon::UP, "Fold away") } else { (icon::DOWN, "Show") };
                toggle |= theme::icon_button(ui, glyph, tip).clicked();
                if !open && !summary.is_empty() {
                    ui.with_layout(Layout::left_to_right(Align::Center), |ui| {
                        ui.add(egui::Label::new(theme::faint(summary)).truncate().selectable(false));
                    });
                }
            });
        });
        if toggle {
            open = !open;
            ui.data_mut(|d| d.insert_temp(id, open));
        }
        if open {
            add(ui);
        }
    });
}

fn frame_cap_label(cap: Option<i32>) -> String {
    FRAME_CAPS
        .iter()
        .find(|(v, _)| *v == cap)
        .map(|(_, l)| (*l).to_owned())
        .unwrap_or_else(|| format!("{} fps", cap.unwrap_or(0)))
}

/// Preset names for the picker, and whether the one the profile names still exists.
fn presets<'a>(st: &'a mut State, current: Option<&str>, now: f64) -> &'a PresetCache {
    let stale = st
        .presets
        .as_ref()
        .is_none_or(|c| now - c.read_at > 2.0 || now < c.read_at || c.checked.as_deref() != current);
    if stale {
        st.presets = Some(PresetCache {
            read_at: now,
            names: video::list_presets(),
            checked: current.map(str::to_owned),
            missing: current.is_some_and(|name| !video::preset_path(name).is_file()),
        });
    }
    st.presets.as_ref().unwrap()
}

/// The active profile's settings. They are edited on a copy, which replaces the profile when
/// anything changed.
fn editor(cx: &Ctx, ws: &Workshop, st: &mut State, out: &mut Actions, ui: &mut egui::Ui, check: Check) {
    let mut changed = false;
    let mut error: Option<String> = None;
    let mut done: Option<String> = None;
    let mut draft = cx.cfg.active().clone();

    // ---- Name
    theme::card(ui, |ui| {
        theme::overline(ui, "Name");
        let p = &mut draft;
        changed |= ui
            .add(
                egui::TextEdit::singleline(&mut p.name)
                    .font(FontId::new(20.0, theme::semibold()))
                    .desired_width(f32::INFINITY)
                    .margin(Margin::symmetric(8, 6))
                    .hint_text("Profile name"),
            )
            .changed();
    });
    ui.add_space(6.0);

    // ---- Mods & load order
    changed |= mods_card(cx, ws, st, out, ui, check, &mut draft.mods);
    ui.add_space(6.0);

    // ---- Launch options
    let now = ui.input(|i| i.time);
    let current_preset = draft.video_preset.clone().filter(|p| !p.trim().is_empty());
    let (preset_names, preset_missing) = {
        let cache = presets(st, current_preset.as_deref(), now);
        (cache.names.clone(), cache.missing)
    };
    let launch_summary = {
        let p = &draft;
        let o = &p.options;
        let mut parts: Vec<String> = Vec::new();
        if o.skip_intro {
            parts.push("Skip intro".into());
        }
        if o.frame_overlay {
            parts.push("Frame overlay".into());
        }
        if let Some(n) = o.worker_threads {
            parts.push(format!("{n} worker threads"));
        }
        if o.frame_cap.is_some() {
            parts.push(format!("Frame cap: {}", frame_cap_label(o.frame_cap).to_lowercase()));
        }
        if let Some(preset) = &current_preset {
            parts.push(format!("Graphics preset: {preset}"));
        }
        if !o.extra_args.trim().is_empty() {
            parts.push("Extra arguments".into());
        }
        if parts.is_empty() {
            "The game's defaults".to_owned()
        } else {
            parts.join(" · ")
        }
    };
    let game_exe = cx.cfg.settings.game_exe.clone(); // its flag list checks the extra arguments
    section(ui, "launch", "Launch options", &launch_summary, true, |ui| {
        let p = &mut draft;
        let o = &mut p.options;
        changed |= theme::toggle_row(ui, &mut o.skip_intro, "Skip intro", "Go straight to the main menu (--no-intro).");
        changed |= theme::toggle_row(
            ui,
            &mut o.frame_overlay,
            "Frame overlay",
            "Show frame timing on screen while playing (--frame-overlay).",
        );
        let mut auto = o.worker_threads.is_none();
        if theme::toggle_row(
            ui,
            &mut auto,
            "Automatic worker threads",
            "The game uses one fewer than the number of CPU threads.",
        ) {
            o.worker_threads = if auto {
                None
            } else {
                let cpus = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(4) as u32;
                Some(cpus.saturating_sub(1).min(64))
            };
            changed = true;
        }
        if let Some(n) = o.worker_threads.as_mut() {
            setting_row(ui, "Worker threads", "0 runs everything on one thread.", |ui| {
                changed |= ui.add(egui::Slider::new(n, 0..=64)).changed();
            });
        }
        setting_row(ui, "Frame cap", "Overrides the frame cap on the Graphics page.", |ui| {
            let current = o.frame_cap;
            egui::ComboBox::from_id_salt("profile_frame_cap")
                .width(210.0)
                .selected_text(frame_cap_label(current))
                .show_ui(ui, |ui| {
                    for (v, l) in FRAME_CAPS {
                        if ui.selectable_label(current == v, l).clicked() && current != v {
                            o.frame_cap = v;
                            changed = true;
                        }
                    }
                });
        });
        setting_row(ui, "Graphics preset", "Presets are made on the Graphics page.", |ui| {
            const DEFAULT: &str = "Game default (video_options.txt)";
            let selected = match &current_preset {
                None => DEFAULT.to_owned(),
                Some(name) if preset_missing => format!("{name} (missing)"),
                Some(name) => name.clone(),
            };
            let mut pick: Option<Option<String>> = None;
            egui::ComboBox::from_id_salt("profile_video_preset").width(210.0).selected_text(selected).show_ui(ui, |ui| {
                if ui.selectable_label(current_preset.is_none(), DEFAULT).clicked() && current_preset.is_some() {
                    pick = Some(None);
                }
                for name in &preset_names {
                    let on = !preset_missing && current_preset.as_ref().is_some_and(|c| c.eq_ignore_ascii_case(name));
                    if ui.selectable_label(on, name).clicked() && !on {
                        pick = Some(Some(name.clone()));
                    }
                }
                if let (true, Some(name)) = (preset_missing, &current_preset) {
                    let _ = ui.selectable_label(true, RichText::new(format!("{name} (missing)")).color(theme::WARN));
                }
            });
            if let Some(choice) = pick {
                p.video_preset = choice;
                changed = true;
            }
            if preset_missing {
                theme::chip(ui, "Missing", theme::WARN).on_hover_text(
                    "This preset no longer exists. The game starts with its own video_options.txt until you pick another.",
                );
            }
        });
        if preset_names.is_empty() && current_preset.is_none() {
            ui.label(theme::faint("No presets yet. A preset is a saved set of graphics settings; make one on the Graphics page."));
        }
        ui.add_space(2.0);
        ui.label(theme::text("Extra arguments"));
        changed |= ui
            .add(
                egui::TextEdit::singleline(&mut o.extra_args)
                    .font(egui::TextStyle::Monospace)
                    .desired_width(f32::INFINITY)
                    .hint_text("Added to the end of the command line"),
            )
            .changed();
        for issue in launch::check_extra_args(game_exe.as_deref(), &o.extra_args) {
            ui.horizontal(|ui| {
                ui.label(RichText::new(icon::WARNING).color(theme::WARN).size(12.0));
                ui.add(egui::Label::new(RichText::new(issue.text()).color(theme::WARN).size(12.0)).wrap());
            });
        }
        ui.label(theme::faint(
            "A flag the game doesn't know makes it exit immediately with code 2. KEY=value extras become part of what a save remembers, so changing them later stops older saves from loading.",
        ));
    });
    ui.add_space(6.0);

    // ---- Saves
    let saves_summary = {
        let p = &draft;
        let mut parts = vec![if p.separate_saves { "Own save folder" } else { "Shared save folder" }.to_owned()];
        if p.checkpoint_before_launch {
            parts.push(format!("Checkpoint before launch (keep {})", p.checkpoint_keep));
        }
        if p.checkpoint_every_minutes > 0 {
            parts.push(format!("Checkpoint every {} min", p.checkpoint_every_minutes));
        }
        parts.join(" · ")
    };
    section(ui, "saves", "Saves", &saves_summary, true, |ui| {
        let p = &mut draft;
        changed |= theme::toggle_row(
            ui,
            &mut p.separate_saves,
            "Separate save folder",
            "Keep this profile's saves in a folder of their own.",
        );
        ui.label(theme::faint(
            "A save only loads with the mod list it was made with, so a folder per profile keeps saves from different mod sets apart. Existing saves are not moved when you switch this.",
        ));
        match launch::saves_dir(p) {
            Some(dir) => {
                ui.horizontal(|ui| {
                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                        if theme::button(ui, "Open").clicked() {
                            match std::fs::create_dir_all(&dir) {
                                Ok(()) => open_in_explorer(&dir),
                                Err(e) => error = Some(format!("Couldn't create {}: {e}", dir.display())),
                            }
                        }
                        ui.with_layout(Layout::left_to_right(Align::Center), |ui| {
                            ui.add(egui::Label::new(theme::mono(dir.display().to_string())).truncate());
                        });
                    });
                });
            }
            None => {
                ui.label(theme::faint("The save folder couldn't be worked out on this system."));
            }
        }

        ui.add_space(2.0);
        theme::separator(ui);
        ui.add_space(2.0);
        changed |= theme::toggle_row(
            ui,
            &mut p.checkpoint_before_launch,
            "Checkpoint saves before launching",
            "Copy this profile's saves to a checkpoint every time the game is started.",
        );
        setting_row(ui, "Also checkpoint while playing", "Takes another checkpoint at this interval while the game runs.", |ui| {
            let current = p.checkpoint_every_minutes;
            let label = |m: u32| if m == 0 { "Off".to_owned() } else { format!("Every {m} minutes") };
            egui::ComboBox::from_id_salt("profile_checkpoint_every").width(210.0).selected_text(label(current)).show_ui(
                ui,
                |ui| {
                    for m in profile_io::CHECKPOINT_MINUTES {
                        if ui.selectable_label(current == m, label(m)).clicked() && current != m {
                            p.checkpoint_every_minutes = m;
                            changed = true;
                        }
                    }
                    // A value from an edited config that isn't one of the choices stays visible.
                    if !profile_io::CHECKPOINT_MINUTES.contains(&current) {
                        let _ = ui.selectable_label(true, label(current));
                    }
                },
            );
        });
        if p.checkpoint_before_launch || p.checkpoint_every_minutes > 0 {
            setting_row(ui, "Keep the last", "Older automatic checkpoints are removed when a new one is taken.", |ui| {
                ui.label(theme::muted("automatic checkpoints"));
                let keep = p.checkpoint_keep.clamp(1, 50);
                if keep != p.checkpoint_keep {
                    p.checkpoint_keep = keep;
                    changed = true;
                }
                changed |= ui.add(egui::DragValue::new(&mut p.checkpoint_keep).range(1..=50).speed(0.1)).changed();
            });
        }
        ui.label(theme::faint(
            "A save only loads with the mod list it was made with, so a checkpoint before each launch protects a campaign from a bad mod change or a crash. Automatic checkpoints are pruned; the ones you make yourself never are.",
        ));
    });
    ui.add_space(6.0);

    // ---- Campaign objectives
    theme::card(ui, |ui| {
        let p = &mut draft;
        let total = p.objectives.len();
        let done = p.objectives.iter().filter(|o| o.done).count();
        ui.horizontal(|ui| {
            ui.label(theme::title("Campaign objectives"));
            if total > 0 {
                ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                    ui.label(theme::faint(format!("{done} of {total} done")));
                    ui.add(
                        egui::ProgressBar::new(done as f32 / total as f32)
                            .desired_width(120.0)
                            .desired_height(6.0)
                            .fill(theme::GOOD),
                    );
                });
            }
        });
        if total == 0 {
            theme::empty_state(
                ui,
                icon::FLAG,
                "No objectives yet",
                "Add goals for this campaign and tick them off as you go.",
            );
        }
        let mut remove = None;
        for (i, o) in p.objectives.iter_mut().enumerate() {
            ui.horizontal(|ui| {
                changed |= ui.checkbox(&mut o.done, "").changed();
                ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                    if theme::icon_button(ui, icon::DELETE, "Delete objective").clicked() {
                        remove = Some(i);
                    }
                    ui.with_layout(Layout::left_to_right(Align::Center), |ui| {
                        let color = if o.done { theme::FAINT } else { theme::TEXT };
                        changed |= ui
                            .add(
                                egui::TextEdit::singleline(&mut o.text)
                                    .desired_width(f32::INFINITY)
                                    .frame(false)
                                    .text_color(color)
                                    .hint_text("Objective"),
                            )
                            .changed();
                    });
                });
            });
        }
        if let Some(i) = remove {
            p.objectives.remove(i);
            changed = true;
        }
        ui.add_space(2.0);
        ui.horizontal(|ui| {
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                let ready = !st.new_objective.trim().is_empty();
                let clicked = ui.add_enabled_ui(ready, |ui| theme::button(ui, "Add")).inner.clicked();
                ui.with_layout(Layout::left_to_right(Align::Center), |ui| {
                    let edit = ui.add(
                        egui::TextEdit::singleline(&mut st.new_objective)
                            .desired_width(f32::INFINITY)
                            .hint_text("New objective"),
                    );
                    let enter = edit.lost_focus() && ui.input(|i| i.key_pressed(egui::Key::Enter));
                    if (clicked || enter) && ready {
                        p.objectives.push(Objective { text: st.new_objective.trim().to_owned(), done: false });
                        st.new_objective.clear();
                        changed = true;
                        edit.request_focus();
                    }
                });
            });
        });
    });
    ui.add_space(6.0);

    // ---- Notes
    theme::card(ui, |ui| {
        ui.label(theme::title("Notes"));
        let p = &mut draft;
        changed |= ui
            .add(
                egui::TextEdit::multiline(&mut p.notes)
                    .desired_rows(6)
                    .desired_width(f32::INFINITY)
                    .hint_text("Anything worth remembering about this setup"),
            )
            .changed();
    });
    ui.add_space(6.0);

    // ---- Shortcuts and sharing
    let name = draft.name.clone();
    let same_name = cx
        .cfg
        .profiles
        .iter()
        .any(|p| p.id != draft.id && p.name.trim().eq_ignore_ascii_case(name.trim()));
    let mut place: Option<shortcut::Place> = None;
    let mut export = false;
    let mut import = false;
    section(ui, "sharing", "Shortcuts and sharing", "Desktop and Start menu shortcuts, export to a file", false, |ui| {
        theme::overline(ui, "Shortcuts");
        ui.add_enabled_ui(!name.trim().is_empty(), |ui| {
            ui.horizontal(|ui| {
                if theme::button(ui, "Create desktop shortcut").clicked() {
                    place = Some(shortcut::Place::Desktop);
                }
                if theme::button(ui, "Add to Start menu").clicked() {
                    place = Some(shortcut::Place::StartMenu);
                }
            });
        });
        ui.add(
            egui::Label::new(theme::faint(format!(
                "The shortcut starts this profile directly: it runs the launcher with --profile \"{}\" --launch. Make it again after renaming the profile.",
                name.trim()
            )))
            .wrap(),
        );
        if name.trim().is_empty() {
            ui.label(RichText::new("Give the profile a name first.").color(theme::WARN).size(12.0));
        } else if same_name {
            ui.label(
                RichText::new("Another profile has the same name, so a shortcut can't tell them apart. Rename one of them.")
                    .color(theme::WARN)
                    .size(12.0),
            );
        }

        ui.add_space(2.0);
        theme::separator(ui);
        ui.add_space(2.0);
        theme::overline(ui, "Share");
        ui.horizontal(|ui| {
            export = theme::button(ui, "Export profile").clicked();
            import = theme::button(ui, "Import profile").clicked();
        });
        ui.add(
            egui::Label::new(theme::faint(
                "An exported profile is a small .ccprofile file: the name, launch options, objectives, notes, checkpoint settings and the mod list. Workshop mods are listed by their Workshop id and other mods by folder name, never by path. Play time is left out. The graphics preset is saved by name only, not its settings.",
            ))
            .wrap(),
        );
    });

    if changed {
        out.edit_profile(draft.id, move |p| *p = draft);
    }
    if let Some(place) = place {
        match shortcut::create(name.trim(), place) {
            Ok(path) => done = Some(format!("Shortcut created: {}", path.display())),
            Err(e) => error = Some(e),
        }
    }
    if export {
        export_active(cx, out);
    }
    if import {
        start_import(cx, st, out);
    }
    if let Some(text) = done {
        out.ok(text);
    }
    if let Some(e) = error {
        out.err(e);
    }
}

// ------------------------------------------------------------------ mods & load order

struct Row {
    path: PathBuf,
    name: String,
    icon: Option<PathBuf>,
    source: Option<&'static str>,
    missing: bool,
    /// A Workshop item Steam hasn't put on disk yet: its id and what to say about it.
    pending: Option<(u64, String)>,
    can_subscribe: bool,
    /// Faint lines under the row: what this mod overrides and what overrides it.
    lines: Vec<String>,
    /// Conflict warnings that involve this mod.
    warning: Option<String>,
}

enum Act {
    /// Take the row at the first index out and put it back at the second.
    Move(usize, usize),
    Remove(usize),
    Add(PathBuf),
    Subscribe(u64),
    OpenSteam(u64),
    Recheck,
    Copied(usize),
    /// Run alamo_mod_check --resolve on the profile's mods.
    Resolve,
    /// Replace the profile's mods with the resolved stack (launch order).
    UseStack(Vec<PathBuf>),
}

/// The id of the Workshop item a folder in Steam's Workshop content folder belongs to.
pub(super) fn workshop_item_of(path: &Path, workshop_dir: Option<&Path>) -> Option<u64> {
    let parent = path.parent()?;
    if !same_path(parent, workshop_dir?) {
        return None;
    }
    let folder = path.file_name()?.to_string_lossy();
    if folder.is_empty() || !folder.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    folder.parse().ok().filter(|id| *id > 0)
}

fn conflict_lines(report: &Report, i: usize) -> Vec<String> {
    let mut lines: Vec<String> = Vec::new();
    let overlaps: Vec<&PairOverlap> = report.overrides_of(i).collect();
    for p in overlaps.iter().take(3) {
        lines.push(format!("Overrides {} from {}", overlap_text(p), report.name(p.lower)));
    }
    if overlaps.len() > 3 {
        lines.push(format!("Overrides files from {} more below", plural(overlaps.len() - 3, "mod", "mods")));
    }
    if let Some(summary) = report.per_mod.get(i) {
        if summary.exists && !summary.has_data {
            lines.push("No Data folder: this mod changes nothing in the game".to_owned());
        }
        if summary.replaced_files > 0 {
            let all = summary.replaced_files == summary.files;
            lines.push(format!(
                "{}{} replaced by mods above",
                if all { "All " } else { "" },
                plural(summary.replaced_files, "file", "files")
            ));
        }
    }
    lines
}

/// The profile's mod list, `mods`, edited in place. True when it changed.
fn mods_card(
    cx: &Ctx,
    ws: &Workshop,
    st: &mut State,
    out: &mut Actions,
    ui: &mut egui::Ui,
    check: Check,
    mods: &mut Vec<PathBuf>,
) -> bool {
    let report = check.report;
    let workshop_dir = cx.steam.workshop_dir.clone();
    let rows: Vec<Row> = mods
        .iter()
        .enumerate()
        .map(|(i, path)| {
            let info = cx.find_mod(path);
            let missing = !path.is_dir();
            let mut name = cx.mod_name(path);
            let mut pending = None;
            let mut can_subscribe = false;
            let item = if missing { workshop_item_of(path, workshop_dir.as_deref()) } else { None };
            if let Some(id) = item {
                // Not on disk, so the scan has no name for it: use Steam's, if it is known.
                if !cx.cfg.mod_names.contains_key(&crate::config::mod_key(path)) {
                    name = ws.title(id);
                }
                let status = ws.item_status(id);
                let busy = ws.is_busy(id);
                let subscribed = ws.is_subscribed(id);
                let text = if busy {
                    "Waiting for Steam…".to_owned()
                } else if status.downloading {
                    match status.percent() {
                        Some(p) => format!("Downloading {p}%"),
                        None => "Download queued".to_owned(),
                    }
                } else if subscribed {
                    "Waiting for Steam".to_owned()
                } else {
                    "Not downloaded".to_owned()
                };
                pending = Some((id, text));
                can_subscribe = !busy && !subscribed;
            }
            let warning = report
                .map(|r| r.warnings_for(i).map(|w| w.text.clone()).collect::<Vec<_>>().join("\n\n"))
                .filter(|t| !t.is_empty());
            Row {
                name,
                icon: info.and_then(|m| m.icon.clone()),
                source: info.map(|m| m.source.label()),
                missing,
                pending,
                can_subscribe,
                lines: report.map(|r| conflict_lines(r, i)).unwrap_or_default(),
                warning,
                path: path.clone(),
            }
        })
        .collect();
    let candidates: Vec<(PathBuf, String)> = cx
        .mods
        .iter()
        .filter(|m| !rows.iter().any(|r| same_path(&r.path, &m.path)))
        .map(|m| (m.path.clone(), cx.mod_name(&m.path)))
        .collect();
    let installed = cx.mods.len();
    let n = rows.len();
    let checking = report.is_none();
    let check_error = check.error.map(str::to_owned);
    let mut act: Option<Act> = None;
    // the resolved stack, when it is for the mods the profile has now.
    let resolving = st.resolver.poll();
    let profile_mods = mods.clone();
    let foc = mods::foc_dir(cx.steam, &cx.cfg.settings);
    let mod_check = cx.mod_check.map(Path::to_path_buf);
    let resolved = st.resolver.result.clone().filter(|_| st.resolver.for_mods == profile_mods);
    let stack_paths: Option<Vec<PathBuf>> = match (&resolved, &foc) {
        (Some(Ok(r)), Some(foc)) if r.errors.is_empty() && !r.base_eaw => {
            let paths: Vec<PathBuf> =
                r.mods.iter().filter_map(|m| crate::stack::arg_path(&m.arg, foc, workshop_dir.as_deref())).collect();
            (paths.len() == r.mods.len() && paths != profile_mods).then_some(paths)
        }
        _ => None,
    };
    let tex = cx.tex;

    theme::card(ui, |ui| {
        ui.horizontal(|ui| {
            ui.label(theme::title("Mods & load order"));
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                if checking {
                    ui.label(theme::faint("Checking for conflicts…"));
                    ui.add(egui::Spinner::new().size(14.0));
                } else if n > 0 && theme::icon_button(ui, icon::REFRESH, "Look at the mod folders again and re-check for conflicts").clicked() {
                    act = Some(Act::Recheck);
                }
            });
        });
        ui.label(theme::faint(
            "Passed to the game as MODPATH= in this order. The first mod wins when two mods change the same file — list a submod above its parent.",
        ));
        // the stack the port resolves from these mods (declared and likely parents, submod first).
        ui.horizontal(|ui| {
            let can = n > 0 && foc.is_some() && mod_check.is_some() && !resolving;
            if ui
                .add_enabled(can, egui::Button::new("Resolve stack"))
                .on_hover_text("Ask the port's mod check which parents these mods need and in which order (alamo_mod_check --resolve)")
                .clicked()
            {
                act = Some(Act::Resolve);
            }
            if resolving {
                ui.add(egui::Spinner::new().size(14.0));
                ui.label(theme::faint("Resolving… (loads the data once per parent it looks for)"));
            }
            if let Some(paths) = &stack_paths {
                if ui.button("Use this order").on_hover_text("Replace the profile's mods with the resolved stack").clicked() {
                    act = Some(Act::UseStack(paths.clone()));
                }
            }
        });
        match &resolved {
            Some(Ok(r)) => {
                if r.base_eaw {
                    ui.label(RichText::new("Refused: a base-EaW mod (retail runs it with sweaw.exe; the port supports FoC mods only)").color(theme::BAD));
                }
                if !r.mods.is_empty() {
                    let chain: Vec<String> = r.mods.iter().map(|m| m.name.clone()).collect();
                    ui.label(theme::muted(format!("Stack: {}", chain.join(" > "))));
                    for m in r.mods.iter().filter(|m| m.reason != "picked") {
                        ui.label(theme::faint(format!("{} — {}", m.name, m.reason)));
                    }
                }
                for e in &r.errors {
                    ui.label(RichText::new(e.clone()).color(theme::BAD).size(12.0));
                }
                for w in &r.warnings {
                    ui.label(RichText::new(w.clone()).color(theme::WARN).size(12.0));
                }
                if let Some(b) = r.badge() {
                    ui.label(RichText::new(format!("Grade {b}")).color(if r.g3_static { theme::GOOD } else { theme::ACCENT_HI }).strong());
                }
            }
            Some(Err(e)) => {
                ui.label(RichText::new(e.clone()).color(theme::WARN).size(12.0));
            }
            None => {}
        }
        ui.add_space(2.0);

        if rows.is_empty() {
            theme::empty_state(ui, icon::PUZZLE, "No mods", "This profile runs unmodded Forces of Corruption.");
        }

        let mut rects: Vec<Rect> = Vec::with_capacity(n);
        ui.scope(|ui| {
            ui.spacing_mut().item_spacing.y = 4.0;
            for (i, row) in rows.iter().enumerate() {
                let dragging = st.drag == Some(i);
                let frame = egui::Frame::new()
                    .fill(if dragging { theme::CARD_HI } else { theme::FIELD })
                    .stroke(Stroke::new(1.0_f32, if dragging { theme::ACCENT } else { theme::BORDER }))
                    .corner_radius(CornerRadius::same(8))
                    .inner_margin(Margin::symmetric(8, 5))
                    .show(ui, |ui| {
                        ui.set_width(ui.available_width());
                        ui.spacing_mut().item_spacing.y = 1.0;
                        let mut text_left = 0.0;
                        ui.horizontal(|ui| {
                            // Grip: the drag handle.
                            let (grip, resp) = ui.allocate_exact_size(vec2(18.0, 28.0), Sense::drag());
                            let hot = resp.hovered() || dragging;
                            ui.painter().text(
                                grip.center(),
                                Align2::CENTER_CENTER,
                                icon::GRIP,
                                FontId::new(14.0, FontFamily::Proportional),
                                if hot { theme::TEXT } else { theme::FAINT },
                            );
                            if resp.drag_started() {
                                st.drag = Some(i);
                            }
                            resp.on_hover_cursor(CursorIcon::Grab);

                            ui.add_sized(
                                [20.0, 20.0],
                                egui::Label::new(theme::muted((i + 1).to_string())).selectable(false),
                            );

                            let (ir, _) = ui.allocate_exact_size(vec2(26.0, 26.0), Sense::hover());
                            if ui.is_rect_visible(ir) {
                                let t = row.icon.as_ref().and_then(|p| tex.get(ui.ctx(), p));
                                paint_icon(ui, t, ir);
                            }
                            text_left = ir.right() + ui.spacing().item_spacing.x - ui.min_rect().left();

                            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                                ui.spacing_mut().item_spacing.x = 2.0;
                                if theme::icon_button(ui, icon::CLOSE, "Remove from profile").clicked() {
                                    act = Some(Act::Remove(i));
                                }
                                if ui
                                    .add_enabled_ui(i + 1 < n, |ui| theme::icon_button(ui, icon::DOWN, "Move down"))
                                    .inner
                                    .clicked()
                                {
                                    act = Some(Act::Move(i, i + 1));
                                }
                                if ui
                                    .add_enabled_ui(i > 0, |ui| theme::icon_button(ui, icon::UP, "Move up"))
                                    .inner
                                    .clicked()
                                {
                                    act = Some(Act::Move(i, i - 1));
                                }
                                ui.add_space(6.0);
                                if let Some((id, text)) = &row.pending {
                                    if theme::icon_button(ui, icon::GLOBE, "Open this Workshop item in Steam").clicked() {
                                        act = Some(Act::OpenSteam(*id));
                                    }
                                    if row.can_subscribe
                                        && theme::button(ui, "Subscribe in Steam")
                                            .on_hover_text("Opens the item's page in Steam: press Subscribe there.")
                                            .clicked()
                                    {
                                        act = Some(Act::Subscribe(*id));
                                    }
                                    ui.add_space(4.0);
                                    theme::chip(ui, text.clone(), theme::WARN).on_hover_text(format!(
                                        "Steam hasn't put Workshop item {id} on this PC yet. The profile can't be launched until it has."
                                    ));
                                    ui.add_space(4.0);
                                } else if row.missing {
                                    theme::chip(ui, "Missing", theme::BAD)
                                        .on_hover_text(format!("This folder no longer exists:\n{}", row.path.display()));
                                    ui.add_space(4.0);
                                }
                                if let Some(warning) = &row.warning {
                                    theme::chip(ui, format!("{} Warning", icon::WARNING), theme::WARN).on_hover_text(warning.clone());
                                    ui.add_space(4.0);
                                }
                                if let Some(source) = row.source {
                                    theme::chip(ui, source, theme::MUTED);
                                    ui.add_space(4.0);
                                }
                                ui.with_layout(Layout::left_to_right(Align::Center), |ui| {
                                    ui.add(egui::Label::new(theme::text(row.name.clone())).truncate())
                                        .on_hover_text(row.path.display().to_string());
                                });
                            });
                        });
                        for line in &row.lines {
                            ui.horizontal(|ui| {
                                ui.add_space(text_left);
                                ui.add(egui::Label::new(theme::faint(line.clone())).truncate().selectable(false));
                            });
                        }
                    });
                rects.push(frame.response.rect);
            }
        });

        // Drag in progress: show where the row would land, and move it on release.
        if let Some(from) = st.drag {
            if from >= n {
                st.drag = None;
            } else {
                ui.ctx().set_cursor_icon(CursorIcon::Grabbing);
                let (pos, down) = ui.input(|i| (i.pointer.interact_pos(), i.pointer.primary_down()));
                match pos {
                    Some(pos) => {
                        let slot = rects.iter().filter(|r| r.center().y < pos.y).count();
                        let to = if slot > from { slot - 1 } else { slot };
                        if down {
                            if to != from {
                                let y = if slot == 0 {
                                    rects[0].top() - 2.0
                                } else if slot == n {
                                    rects[n - 1].bottom() + 2.0
                                } else {
                                    (rects[slot - 1].bottom() + rects[slot].top()) / 2.0
                                };
                                ui.painter().hline(rects[0].x_range(), y, Stroke::new(2.0_f32, theme::ACCENT));
                            }
                        } else {
                            if to != from {
                                act = Some(Act::Move(from, to));
                            }
                            st.drag = None;
                        }
                    }
                    None => {
                        if !down {
                            st.drag = None;
                        }
                    }
                }
            }
        }

        ui.add_space(4.0);
        ui.horizontal(|ui| {
            ui.add_enabled_ui(!candidates.is_empty(), |ui| {
                egui::ComboBox::from_id_salt("profile_add_mod")
                    .width(240.0)
                    .selected_text(format!("{}  Add mod", icon::ADD))
                    .show_ui(ui, |ui| {
                        for (path, name) in &candidates {
                            if ui.selectable_label(false, name).clicked() {
                                act = Some(Act::Add(path.clone()));
                            }
                        }
                    });
            });
            if installed == 0 {
                ui.label(theme::faint("No mods were found. See the Mods page."));
            } else if candidates.is_empty() {
                ui.label(theme::faint("Every installed mod is already in this profile."));
            }
        });

        if let Some(e) = &check_error {
            ui.label(RichText::new(e.clone()).color(theme::WARN).size(12.0));
        }
        if let Some(report) = report {
            conflicts_section(ui, report, n, &mut act);
        }
    });

    match act {
        Some(Act::Move(from, to)) if from < mods.len() && to < mods.len() && from != to => {
            let m = mods.remove(from);
            mods.insert(to, m);
            true
        }
        Some(Act::Remove(i)) if i < mods.len() => {
            mods.remove(i);
            true
        }
        Some(Act::Add(path)) if !mods.iter().any(|p| same_path(p, &path)) => {
            mods.push(path);
            true
        }
        Some(Act::Subscribe(id)) => {
            out.push(Action::Subscribe(id));
            false
        }
        Some(Act::OpenSteam(id)) => {
            if let Err(e) = workshop::open_item_page(id) {
                out.err(e);
            }
            false
        }
        Some(Act::Recheck) => {
            out.push(Action::RecheckConflicts);
            false
        }
        Some(Act::Copied(count)) => {
            out.ok(format!("Copied {}", plural(count, "path", "paths")));
            false
        }
        Some(Act::Resolve) => {
            if let (Some(exe), Some(foc)) = (mod_check, foc) {
                st.resolver.start(exe, foc, mods.clone(), ui.ctx().clone());
            }
            false
        }
        Some(Act::UseStack(paths)) => {
            st.resolver.for_mods = paths.clone();  // the result stays shown: it is this order's stack
            *mods = paths;
            true
        }
        _ => false,
    }
}

/// The foldable details under the mod list: every warning in full, and each pair of mods
/// that share files with the list of those files.
fn conflicts_section(ui: &mut egui::Ui, report: &Report, mods: usize, act: &mut Option<Act>) {
    let warnings = report.warnings.iter().filter(|w| w.severity == ConflictSeverity::Warning).count();
    if report.pairs.is_empty() && report.warnings.is_empty() {
        if mods >= 2 {
            ui.horizontal(|ui| {
                ui.label(RichText::new(icon::CHECK).color(theme::GOOD).size(12.0));
                ui.label(theme::faint("No conflicts: these mods don't have any loose file in common."));
            });
        }
        return;
    }
    ui.add_space(2.0);
    let mut title = format!("Conflicts  ·  {}", plural(report.pairs.len(), "overlap", "overlaps"));
    if warnings > 0 {
        title.push_str(&format!(", {}", plural(warnings, "warning", "warnings")));
    }
    let heading = RichText::new(title).color(if warnings > 0 { theme::WARN } else { theme::MUTED });
    egui::CollapsingHeader::new(heading).id_salt("profile_conflicts").default_open(false).show(ui, |ui| {
        ui.add(
            egui::Label::new(theme::faint(
                "Loose files under each mod's Data folder are compared; files inside a mod's .meg archives are not. The mod higher in the list wins every file two mods both have.",
            ))
            .wrap(),
        );
        for w in &report.warnings {
            ui.horizontal(|ui| {
                let (glyph, color) = match w.severity {
                    ConflictSeverity::Warning => (icon::WARNING, theme::WARN),
                    ConflictSeverity::Info => (icon::INFO, theme::FAINT),
                };
                ui.label(RichText::new(glyph).color(color));
                let text = match w.severity {
                    ConflictSeverity::Warning => theme::text(w.text.clone()),
                    ConflictSeverity::Info => theme::muted(w.text.clone()),
                };
                ui.add(egui::Label::new(text).wrap());
            });
        }
        for (k, p) in report.pairs.iter().enumerate() {
            let title = format!("{}  over  {}  ·  {}", report.name(p.upper), report.name(p.lower), overlap_text(p));
            egui::CollapsingHeader::new(theme::text(title)).id_salt(("profile_conflict_pair", k)).default_open(false).show(
                ui,
                |ui| {
                    ui.horizontal(|ui| {
                        ui.label(theme::faint(format!(
                            "{} that both have, relative to Data. {} is the one the game uses.",
                            plural(p.shared_files.len(), "file", "files"),
                            report.name(p.upper)
                        )));
                        ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                            if theme::button(ui, "Copy list").clicked() {
                                ui.ctx().copy_text(p.shared_files.join("\r\n"));
                                *act = Some(Act::Copied(p.shared_files.len()));
                            }
                        });
                    });
                    theme::inset_frame().show(ui, |ui| {
                        ui.set_width(ui.available_width());
                        let row_h = ui.text_style_height(&egui::TextStyle::Monospace);
                        egui::ScrollArea::vertical()
                            .id_salt(("profile_conflict_files", k))
                            .max_height(row_h * 12.0 + 24.0)
                            .auto_shrink([false, true])
                            .show_rows(ui, row_h, p.shared_files.len(), |ui, range| {
                                for path in &p.shared_files[range] {
                                    ui.add(egui::Label::new(theme::mono(path.clone())).truncate());
                                }
                            });
                    });
                },
            );
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::pages::testing::{frame, World};

    #[test]
    fn drawing_the_page_changes_nothing() {
        let world = World::default();
        let mut st = State::default();
        let mut actions = Vec::new();
        frame(|ui| actions = show(&mut st, &world.ctx(), &Workshop::default(), Check::default(), ui).into_vec());
        assert!(actions.is_empty(), "an untouched editor asks for no config edit");
    }

    #[test]
    fn a_new_profile_becomes_active_and_deleting_it_activates_its_neighbour() {
        let mut world = World::default();
        let mut st = State::default();
        let mut out = Actions::default();
        new_profile(&mut st, &mut out);
        assert!(world.apply(out.into_vec()).is_empty());
        let added = world.cfg.active_profile;
        assert_eq!(world.cfg.profiles.len(), 2);
        assert_ne!(added, 1);

        delete_profile(&mut world.cfg, added);
        assert_eq!(world.cfg.active_profile, 1);
        // The last profile stays.
        delete_profile(&mut world.cfg, 1);
        assert_eq!(world.cfg.profiles.len(), 1);
    }
}
