//! The Command Center pages.
//!
//! A page owns its own `State` and draws from a read-only [`Ctx`]: the config, the install, the
//! mods, the game run and the picture cache. It never changes anything outside its state: every
//! other change it wants (a config edit, a toast, going to another page, launching the game) is
//! an [`Action`] it returns, which the app applies once the page has been drawn.

pub mod console;
pub mod graphics;
pub mod mods;
pub mod play;
pub mod profiles;
pub mod saves;
pub mod settings;
pub mod units;

use crate::app::{Page, Textures};
use crate::config::{mod_key, Config, Profile};
use crate::conflicts::Report;
use crate::mods::ModInfo;
use crate::runner::Runner;
use crate::steam::{same_path, SteamInfo};
use std::path::{Path, PathBuf};

/// What every page may read. Nothing in it can be changed through it.
pub struct Ctx<'a> {
    pub cfg: &'a Config,
    pub steam: &'a SteamInfo,
    pub mods: &'a [ModInfo],
    /// The port's `alamo_mod_check.exe` ([`crate::catalog::mod_check_exe`]).
    pub mod_check: Option<&'a Path>,
    pub runner: &'a Runner,
    /// Mod art, decoded on first use.
    pub tex: &'a Textures,
}

impl Ctx<'_> {
    pub fn find_mod(&self, path: &Path) -> Option<&ModInfo> {
        self.mods.iter().find(|m| same_path(&m.path, path))
    }

    /// The user's own name for a mod, else its modinfo name, else the folder name.
    pub fn mod_name(&self, path: &Path) -> String {
        if let Some(n) = self.cfg.mod_names.get(&mod_key(path)) {
            return n.clone();
        }
        match self.find_mod(path) {
            Some(m) => m.name.clone(),
            None => path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_else(|| path.display().to_string()),
        }
    }

    pub fn saves_dir(&self) -> Option<PathBuf> {
        crate::launch::saves_dir(self.cfg.active())
    }
}

/// The conflict and load-order check for the active profile, as Play and Profiles show it.
#[derive(Clone, Copy, Default)]
pub struct Check<'a> {
    /// `None` while it is being worked out in the background.
    pub report: Option<&'a Report>,
    /// Why the check couldn't run.
    pub error: Option<&'a str>,
}

/// A change a page wants outside its own state. The app applies a page's actions in order,
/// right after the page is drawn.
pub enum Action {
    /// A message in the corner; `error` ones are red and stay longer.
    Toast { text: String, error: bool },
    /// Changes the config; it is written shortly after edits stop.
    Edit(Box<dyn FnOnce(&mut Config)>),
    /// Shows and focuses another page.
    Navigate(Page),
    /// Starts the game; `Some` replaces the active profile's mods for this one run.
    Launch(Option<Vec<PathBuf>>),
    StopGame,
    /// Empties the game console's output.
    ClearOutput,
    /// Asks the port's check again for the install and the mods.
    RescanMods,
    /// Takes the Workshop titles Steam reported into the mod list.
    WorkshopTitles,
    /// Runs the conflict check again (the mod folders may have changed).
    RecheckConflicts,
    /// Subscribes to a Workshop item through the Steam client.
    Subscribe(u64),
    /// Runs once the actions before it are applied, reading what they changed; what it returns
    /// is applied next.
    Then(Box<dyn FnOnce(&Ctx) -> Vec<Action>>),
}

/// The actions a page collects while it draws.
#[derive(Default)]
pub struct Actions(Vec<Action>);

impl Actions {
    pub fn push(&mut self, action: Action) {
        self.0.push(action);
    }

    pub fn ok(&mut self, text: impl Into<String>) {
        self.push(Action::Toast { text: text.into(), error: false });
    }

    pub fn err(&mut self, text: impl Into<String>) {
        self.push(Action::Toast { text: text.into(), error: true });
    }

    /// A config change. The closure runs on the app's config after the page is drawn.
    pub fn edit(&mut self, change: impl FnOnce(&mut Config) + 'static) {
        self.push(Action::Edit(Box::new(change)));
    }

    /// A change to one profile, found by its id when the change is applied.
    pub fn edit_profile(&mut self, id: u64, change: impl FnOnce(&mut Profile) + 'static) {
        self.edit(move |c| {
            if let Some(p) = c.profiles.iter_mut().find(|p| p.id == id) {
                change(p);
            }
        });
    }

    pub fn navigate(&mut self, page: Page) {
        self.push(Action::Navigate(page));
    }

    pub fn then(&mut self, next: impl FnOnce(&Ctx) -> Actions + 'static) {
        self.push(Action::Then(Box::new(move |cx| next(cx).into_vec())));
    }

    pub fn into_vec(self) -> Vec<Action> {
        self.0
    }
}

#[cfg(test)]
pub(crate) mod testing {
    //! Draws pages without the eframe app: a context built from plain values, and actions
    //! applied to that config the way the app applies them.

    use super::*;

    /// Everything a [`Ctx`] borrows, owned.
    #[derive(Default)]
    pub struct World {
        pub cfg: Config,
        pub steam: SteamInfo,
        pub mods: Vec<ModInfo>,
        pub runner: Runner,
        pub tex: Textures,
    }

    impl World {
        pub fn ctx(&self) -> Ctx<'_> {
            Ctx { cfg: &self.cfg, steam: &self.steam, mods: &self.mods, mod_check: None, runner: &self.runner, tex: &self.tex }
        }

        /// Applies the config edits and runs the follow-ups in order; returns every other action
        /// (toasts, navigation, rescans …) in the order it would have been applied.
        pub fn apply(&mut self, actions: Vec<Action>) -> Vec<Action> {
            let mut queue: std::collections::VecDeque<Action> = actions.into();
            let mut rest = Vec::new();
            while let Some(action) = queue.pop_front() {
                match action {
                    Action::Edit(change) => change(&mut self.cfg),
                    Action::Then(next) => {
                        for (i, a) in next(&self.ctx()).into_iter().enumerate() {
                            queue.insert(i, a);
                        }
                    }
                    other => rest.push(other),
                }
            }
            rest
        }
    }

    pub const FRAME_CAP_CASES: [(Option<i32>, &str); 5] = [
        (None, "Use graphics setting"),
        (Some(-1), "Display refresh rate"),
        (Some(0), "No cap"),
        (Some(83), "83 fps"),
        (Some(144), "144 fps"),
    ];

    /// Draw a headless egui frame and return the displayed text for label checks.
    pub fn frame(mut draw: impl FnMut(&mut egui::Ui)) -> Vec<String> {
        let ctx = egui::Context::default();
        crate::theme::install(&ctx);
        let output = ctx.run(egui::RawInput::default(), |ctx| {
            egui::CentralPanel::default().show(ctx, |ui| draw(ui));
        });
        output.shapes.into_iter().filter_map(|item| match item.shape {
            egui::Shape::Text(text) => Some(text.galley.text().to_owned()),
            _ => None,
        }).collect()
    }

    pub fn toasts(actions: &[Action]) -> Vec<(String, bool)> {
        actions
            .iter()
            .filter_map(|a| match a {
                Action::Toast { text, error } => Some((text.clone(), *error)),
                _ => None,
            })
            .collect()
    }
}
