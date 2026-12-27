//! `video_options.txt`: one `key=value` per line, `#` comments. Lines the launcher
//! doesn't understand are kept exactly as they were.

use crate::launch::{game_document, DocumentCache};
use serde::Deserialize;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, OnceLock};

#[derive(Debug, PartialEq, Deserialize)]
pub struct Level {
    pub value: String,
    pub label: String,
    from: Option<i32>,
}

#[derive(Debug, PartialEq, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Kind {
    Bool,
    Choice,
    Integer,
    Detail,
    Mean,
}

#[derive(Debug, PartialEq, Deserialize)]
pub struct Row {
    pub key: String,
    pub group: String,
    pub kind: Kind,
    pub default: String,
    pub levels: Vec<Level>,
}

impl Row {
    // The game's level_index uses lower bounds, including for a slider-era value between two levels.
    fn level_at(&self, value: i32) -> Option<&Level> {
        self.levels.iter().rev().find(|c| c.from.is_some_and(|from| value >= from)).or(self.levels.first())
    }

    pub fn selected(&self, opts: &VideoOptions) -> Option<&Level> {
        if self.kind == Kind::Detail {
            self.level_at(opts.int(&self.key))
        } else {
            let value = opts.get(&self.key);
            self.levels.iter().find(|c| c.value == value)
        }
    }
}

#[derive(Debug, PartialEq, Deserialize)]
pub struct Preset {
    #[serde(deserialize_with = "preset_value")]
    pub value: i32,
    pub label: String,
}

fn preset_value<'de, D: serde::Deserializer<'de>>(d: D) -> Result<i32, D::Error> {
    String::deserialize(d)?.parse().map_err(serde::de::Error::custom)
}

#[derive(Debug, PartialEq, Deserialize)]
pub struct VideoTable {
    schema: String,
    version: u32,
    pub options: Vec<Row>,
    pub presets: Vec<Preset>,
}

impl VideoTable {
    fn row(&self, key: &str) -> Option<&Row> {
        self.options.iter().find(|r| r.key == key)
    }

    fn details(&self) -> impl Iterator<Item = &Row> {
        self.options.iter().filter(|r| r.kind == Kind::Detail)
    }
}

fn parse_table(text: &str) -> Result<VideoTable, String> {
    let table: VideoTable = serde_json::from_str(text).map_err(|e| e.to_string())?;
    if table.schema != "alamo.video_options" || table.version != 1
        || table.details().next().is_none() || table.presets.is_empty()
        || !table.options.iter().any(|r| r.kind == Kind::Mean) {
        return Err("Unsupported video options document".into());
    }
    let mut keys = std::collections::HashSet::new();
    for row in &table.options {
        let valid = match row.kind {
            Kind::Bool => matches!(row.default.as_str(), "0" | "1"),
            Kind::Integer | Kind::Mean => row.default.parse::<i32>().is_ok(),
            Kind::Choice => row.levels.iter().any(|c| c.value == row.default),
            Kind::Detail => row.default.parse::<i32>().is_ok()
                && row.levels.first().is_some_and(|c| c.from == Some(0))
                && row.levels.iter().all(|c| c.value.parse::<i32>().is_ok())
                && row.levels.windows(2).all(|pair| pair[0].from < pair[1].from),
        };
        if !valid || !keys.insert(&row.key) || row.key.is_empty()
            || !matches!(row.group.as_str(), "display" | "image" | "quality" | "effects")
            || !row.key.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_')
            || row.levels.iter().any(|c| c.value.contains(['\r', '\n'])) {
            return Err(format!("Invalid video option {}", row.key));
        }
    }
    Ok(table)
}

fn recorded_table() -> &'static Arc<VideoTable> {
    static TABLE: OnceLock<Arc<VideoTable>> = OnceLock::new();
    TABLE.get_or_init(|| Arc::new(parse_table(include_str!("testdata/video_options.json")).expect("video_options.json")))
}

/// Games from before --list-video-options still use the same profile format.
pub fn video_table(game_exe: Option<&Path>) -> Arc<VideoTable> {
    static CACHE: DocumentCache<VideoTable> = Mutex::new(None);
    game_document(game_exe, &CACHE, "--list-video-options", parse_table).unwrap_or_else(|_| recorded_table().clone())
}

pub fn frame_cap_overrides() -> impl Iterator<Item = (Option<i32>, &'static str)> {
    let caps = recorded_table().row("frame_cap").into_iter().flat_map(|row| &row.levels);
    std::iter::once((None, "Use graphics setting"))
        .chain(caps.filter_map(|c| Some((Some(c.value.parse().ok()?), c.label.as_str()))))
}

pub fn frame_cap_label(cap: Option<i32>) -> String {
    frame_cap_overrides()
        .find(|(value, _)| *value == cap)
        .map(|(_, label)| label.to_owned())
        .unwrap_or_else(|| format!("{} fps", cap.unwrap_or_default()))
}

#[derive(Clone, Debug, PartialEq)]
pub struct VideoOptions {
    pub path: PathBuf,
    lines: Vec<String>,
    pub existed: bool,
    pub table: Arc<VideoTable>,
}

impl Default for VideoOptions {
    fn default() -> Self {
        Self { path: PathBuf::new(), lines: Vec::new(), existed: false, table: recorded_table().clone() }
    }
}

fn split(line: &str) -> Option<(&str, &str)> {
    let t = line.trim();
    if t.starts_with('#') {
        return None;
    }
    let (k, v) = t.split_once('=')?;
    Some((k.trim(), v.trim()))
}

impl VideoOptions {
    pub fn load(path: &Path) -> Self {
        let text = std::fs::read_to_string(path);
        Self {
            table: recorded_table().clone(),
            path: path.to_path_buf(),
            existed: text.is_ok(),
            lines: text.unwrap_or_default().lines().map(str::to_owned).collect(),
        }
    }

    pub fn raw(&self, key: &str) -> Option<&str> {
        // The game keeps the last occurrence of a repeated key.
        self.lines.iter().rev().find_map(|l| split(l).filter(|(k, _)| *k == key).map(|(_, v)| v))
    }

    pub fn get(&self, key: &str) -> &str {
        if let Some(value) = self.raw(key) {
            return value;
        }
        if key == "window_mode" && self.raw("windowed").is_some() {
            return if self.flag("windowed") { "windowed" } else { "fullscreen" };
        }
        if key == "aa_mode" && (self.raw("anti_aliasing") == Some("taa") || self.int("anti_alias") > 0) {
            return "taa";
        }
        self.table.row(key).map_or("0", |row| row.default.as_str())
    }

    pub fn int(&self, key: &str) -> i32 {
        self.get(key).parse().unwrap_or_else(|_| self.table.row(key).and_then(|r| r.default.parse().ok()).unwrap_or(0))
    }

    pub fn flag(&self, key: &str) -> bool {
        matches!(self.get(key), "1" | "true" | "on")
    }

    pub fn set(&mut self, key: &str, value: impl ToString) {
        let value = value.to_string();
        let mut found = false;
        for line in self.lines.iter_mut() {
            if split(line).map(|(k, _)| k == key).unwrap_or(false) {
                *line = format!("{key}={value}");
                found = true;
            }
        }
        if !found {
            self.lines.push(format!("{key}={value}"));
        }
    }

    pub fn set_flag(&mut self, key: &str, on: bool) {
        self.set(key, if on { 1 } else { 0 });
    }

    pub fn mean_detail(&self) -> i32 {
        let levels = self.table.details().map(|r| i64::from(self.int(&r.key)));
        let count = self.table.details().count() as i64;  // parse_table requires at least one detail row.
        ((levels.sum::<i64>() + count / 2) / count) as i32
    }

    pub fn sync_detail(&mut self) {
        if let Some(row) = self.table.clone().options.iter().find(|r| r.kind == Kind::Mean) {
            self.set(&row.key, self.mean_detail());
        }
    }

    pub fn choose(&mut self, row: &Row, level: &Level) {
        self.set(&row.key, &level.value);
        if row.kind == Kind::Detail {
            self.sync_detail();
        }
    }

    /// The game stores the same percentage on every detail row, even where that row has fewer levels.
    pub fn apply_preset(&mut self, level: i32) {
        for row in self.table.clone().details() {
            self.set(&row.key, level);
        }
        self.sync_detail();
    }

    pub fn current_preset(&self) -> Option<&str> {
        self.table.presets.iter().find_map(|p| {
            self.table.details().all(|row| row.selected(self) == row.level_at(p.value)).then_some(p.label.as_str())
        })
    }

    pub fn unknown_keys(&self) -> Vec<String> {
        self.lines
            .iter()
            .filter_map(|l| split(l))
            .filter(|(k, _)| self.table.row(k).is_none() && !matches!(*k, "anti_alias" | "anti_aliasing" | "windowed"))
            .map(|(k, v)| format!("{k}={v}"))
            .collect()
    }

    pub fn save(&mut self) -> Result<(), String> {
        if let Some(dir) = self.path.parent() {
            std::fs::create_dir_all(dir).map_err(|e| format!("Couldn't create {}: {e}", dir.display()))?;
        }
        if self.lines.is_empty() || !self.existed && !self.lines.iter().any(|l| l.starts_with('#')) {
            self.lines.insert(0, "# Empire at War (Alamo) video options".to_owned());
        }
        let mut text = self.lines.join("\r\n");
        text.push_str("\r\n");
        std::fs::write(&self.path, text).map_err(|e| format!("Couldn't write {}: {e}", self.path.display()))?;
        self.existed = true;
        Ok(())
    }

    /// Replaces every line with `other`'s, keeping this file's own path.
    pub fn copy_values_from(&mut self, other: &VideoOptions) {
        self.lines = other.lines.clone();
    }

    /// Writes these values to another file and returns the options bound to that file.
    pub fn save_as(&self, path: &Path) -> Result<VideoOptions, String> {
        let mut copy = self.clone();
        copy.path = path.to_path_buf();
        copy.existed = false;
        copy.save()?;
        Ok(copy)
    }
}

// ------------------------------------------------------------------ named presets
// A preset is a complete options file of its own under the launcher's data folder. A
// profile that names one is launched with `--video-options <that file>`. The game reads
// and writes the file it is given, so changes made in its own video menu land in the preset.
//
// The `_in` functions take the presets folder, so they can be tested against a scratch
// folder; the plain ones use the launcher's own.

/// Longest preset name the launcher accepts.
pub const PRESET_NAME_MAX: usize = 48;

fn preset_char_ok(c: char) -> bool {
    c.is_alphanumeric() || matches!(c, ' ' | '-' | '_')
}

pub fn presets_dir() -> PathBuf {
    let d = crate::config::data_dir().join("video-presets");
    let _ = std::fs::create_dir_all(&d);
    d
}

pub fn preset_path_in(dir: &Path, name: &str) -> PathBuf {
    let safe: String = name.trim().chars().map(|c| if preset_char_ok(c) { c } else { '_' }).collect();
    dir.join(format!("{safe}.txt"))
}

pub fn preset_path(name: &str) -> PathBuf {
    preset_path_in(&presets_dir(), name)
}

/// Preset names, sorted.
pub fn list_presets_in(dir: &Path) -> Vec<String> {
    let mut out: Vec<String> = std::fs::read_dir(dir)
        .into_iter()
        .flatten()
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.is_file() && p.extension().map(|e| e.eq_ignore_ascii_case("txt")).unwrap_or(false))
        .filter_map(|p| p.file_stem().map(|s| s.to_string_lossy().into_owned()))
        .collect();
    out.sort_by_key(|n| n.to_lowercase());
    out
}

pub fn list_presets() -> Vec<String> {
    list_presets_in(&presets_dir())
}

/// Two preset names mean the same file (Windows file names ignore case).
pub fn same_preset(a: &str, b: &str) -> bool {
    a.trim().to_lowercase() == b.trim().to_lowercase()
}

/// Checks a name for a new preset, or for renaming the preset `renaming`. Returns the name
/// as it will be stored: trimmed, with runs of spaces collapsed.
pub fn check_preset_name_in(dir: &Path, name: &str, renaming: Option<&str>) -> Result<String, String> {
    const RESERVED: [&str; 22] = [
        "con", "prn", "aux", "nul", "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9", "lpt1",
        "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9",
    ];
    let clean = name.split_whitespace().collect::<Vec<_>>().join(" ");
    if clean.is_empty() {
        return Err("Give the preset a name.".to_owned());
    }
    if clean.chars().count() > PRESET_NAME_MAX {
        return Err(format!("Keep the name to {PRESET_NAME_MAX} characters or fewer."));
    }
    if !clean.chars().all(preset_char_ok) {
        return Err("Use only letters, numbers, spaces, - and _.".to_owned());
    }
    if RESERVED.contains(&clean.to_lowercase().as_str()) {
        return Err("Windows doesn't allow a file with that name.".to_owned());
    }
    let taken = list_presets_in(dir)
        .into_iter()
        .any(|existing| same_preset(&existing, &clean) && !renaming.is_some_and(|old| same_preset(old, &existing)));
    if taken {
        return Err(format!("There is already a preset called \"{clean}\"."));
    }
    Ok(clean)
}

pub fn check_preset_name(name: &str, renaming: Option<&str>) -> Result<String, String> {
    check_preset_name_in(&presets_dir(), name, renaming)
}

/// Creates a preset holding `source`'s values. Returns the stored name and the new file.
pub fn create_preset_in(dir: &Path, name: &str, source: &VideoOptions) -> Result<(String, VideoOptions), String> {
    let clean = check_preset_name_in(dir, name, None)?;
    let saved = source.save_as(&preset_path_in(dir, &clean))?;
    Ok((clean, saved))
}

pub fn create_preset(name: &str, source: &VideoOptions) -> Result<(String, VideoOptions), String> {
    create_preset_in(&presets_dir(), name, source)
}

/// Renames a preset's file. Returns the stored new name.
pub fn rename_preset_in(dir: &Path, old: &str, new: &str) -> Result<String, String> {
    let clean = check_preset_name_in(dir, new, Some(old))?;
    let from = preset_path_in(dir, old);
    if !from.is_file() {
        return Err(format!("The preset \"{}\" no longer exists.", old.trim()));
    }
    if clean == old.trim() {
        return Ok(clean);
    }
    let to = preset_path_in(dir, &clean);
    std::fs::rename(&from, &to).map_err(|e| format!("Couldn't rename {}: {e}", from.display()))?;
    Ok(clean)
}

pub fn rename_preset(old: &str, new: &str) -> Result<String, String> {
    rename_preset_in(&presets_dir(), old, new)
}

/// Copies a preset's file as it is on disk under a free "<name> copy" name. Returns that name.
pub fn duplicate_preset_in(dir: &Path, name: &str) -> Result<String, String> {
    let from = preset_path_in(dir, name);
    if !from.is_file() {
        return Err(format!("The preset \"{}\" no longer exists.", name.trim()));
    }
    let existing = list_presets_in(dir);
    for n in 1..1000 {
        let suffix = if n == 1 { " copy".to_owned() } else { format!(" copy {n}") };
        let room = PRESET_NAME_MAX.saturating_sub(suffix.chars().count());
        let base: String = name.trim().chars().take(room).collect();
        let candidate = format!("{}{suffix}", base.trim_end());
        if existing.iter().any(|e| same_preset(e, &candidate)) {
            continue;
        }
        let clean = check_preset_name_in(dir, &candidate, None)?;
        let to = preset_path_in(dir, &clean);
        std::fs::copy(&from, &to).map_err(|e| format!("Couldn't copy {}: {e}", from.display()))?;
        return Ok(clean);
    }
    Err("Couldn't find a free name for the copy.".to_owned())
}

pub fn duplicate_preset(name: &str) -> Result<String, String> {
    duplicate_preset_in(&presets_dir(), name)
}

/// Removes a preset's file: to the Recycle Bin when `recycle` is set, else for good.
/// A preset that is already gone counts as deleted.
pub fn delete_preset_in(dir: &Path, name: &str, recycle: bool) -> Result<(), String> {
    let path = preset_path_in(dir, name);
    if !path.is_file() {
        return Ok(());
    }
    if recycle && trash::delete(&path).is_ok() {
        return Ok(());
    }
    std::fs::remove_file(&path).map_err(|e| format!("Couldn't delete {}: {e}", path.display()))
}

/// Moves a preset's file to the Recycle Bin.
pub fn delete_preset(name: &str) -> Result<(), String> {
    delete_preset_in(&presets_dir(), name, true)
}

/// Names of the profiles launched with this preset.
pub fn profiles_using(profiles: &[crate::config::Profile], preset: &str) -> Vec<String> {
    profiles
        .iter()
        .filter(|p| p.video_preset.as_deref().is_some_and(|v| same_preset(v, preset)))
        .map(|p| p.name.clone())
        .collect()
}

/// Points every profile that uses `preset` at `replacement` (`None` = the game's own file).
/// Returns how many profiles changed.
pub fn retarget_profiles(profiles: &mut [crate::config::Profile], preset: &str, replacement: Option<&str>) -> usize {
    let mut changed = 0;
    for p in profiles.iter_mut() {
        if p.video_preset.as_deref().is_some_and(|v| same_preset(v, preset)) && p.video_preset.as_deref() != replacement {
            p.video_preset = replacement.map(str::to_owned);
            changed += 1;
        }
    }
    changed
}

/// Ready-made presets offered while the user has none of their own.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Starter {
    HighQuality,
    LowPower,
}

impl Starter {
    pub const ALL: [Starter; 2] = [Starter::HighQuality, Starter::LowPower];

    pub fn name(self) -> &'static str {
        match self {
            Starter::HighQuality => "High quality",
            Starter::LowPower => "Low power",
        }
    }

    pub fn summary(self) -> &'static str {
        match self {
            Starter::HighQuality => "Every detail setting on Ultra.",
            Starter::LowPower => "Low detail, v-sync on, capped at 60 fps.",
        }
    }

    /// `base` with this starter's settings applied. Everything else is kept.
    pub fn options(self, base: &VideoOptions) -> VideoOptions {
        let mut opts = base.clone();
        match self {
            Starter::HighQuality => opts.apply_preset(base.table.presets.last().expect("validated presets").value),
            Starter::LowPower => {
                opts.apply_preset(base.table.presets[0].value);
                opts.set_flag("vsync", true);
                opts.set("frame_cap", 60);
            }
        }
        opts
    }
}

// ------------------------------------------------------------------ tests

#[cfg(test)]
mod tests {
    use super::*;
    use crate::config::Profile;
    use crate::scratch::Scratch;

    #[test]
    fn graphics_frame_caps() {
        assert_eq!(VideoOptions::default().get("frame_cap"), "0");
        assert_eq!(frame_cap_overrides().filter_map(|(v, _)| v).collect::<Vec<_>>(), [0, -1, 30, 60, 90, 120, 144, 165, 240]);
    }

    fn sample(dir: &Path) -> VideoOptions {
        let path = dir.join("source.cfg");
        std::fs::write(&path, "# my settings\r\nwidth=1920\r\nheight=1080\r\nmystery=7\r\nvsync=0\r\n").unwrap();
        VideoOptions::load(&path)
    }

    #[test]
    fn preset_names_are_checked() {
        let s = Scratch::new("video-names");
        let dir = &s.0;
        assert_eq!(check_preset_name_in(dir, "  Big   screen ", None).as_deref(), Ok("Big screen"));
        assert!(check_preset_name_in(dir, "   ", None).is_err());
        assert!(check_preset_name_in(dir, "a/b", None).is_err());
        assert!(check_preset_name_in(dir, "notes.txt", None).is_err());
        assert!(check_preset_name_in(dir, "NUL", None).is_err());
        assert!(check_preset_name_in(dir, &"x".repeat(PRESET_NAME_MAX + 1), None).is_err());
        assert!(check_preset_name_in(dir, &"x".repeat(PRESET_NAME_MAX), None).is_ok());

        create_preset_in(dir, "Laptop", &sample(dir)).unwrap();
        // Unique without regard to case, except against the preset being renamed.
        assert!(check_preset_name_in(dir, "laptop", None).is_err());
        assert_eq!(check_preset_name_in(dir, "LAPTOP", Some("Laptop")).as_deref(), Ok("LAPTOP"));
        assert!(check_preset_name_in(dir, "laptop", Some("Other")).is_err());
    }

    #[test]
    fn the_games_own_lines_are_known() {
        // A file as alamo_game writes it (game_display.cpp, save_video_profile).
        let s = Scratch::new("video-game-keys");
        let path = s.0.join("video.txt");
        std::fs::write(
            &path,
            "# alamo_game video options
width=1920
height=1080
refresh_hz=0
vsync=1
vsync_mode=fifo
             window_mode=borderless
ui_scale=100
widescreen=1
detail=3
frame_cap=0
gamma=50
aa_mode=taa
upscaler=off
             upscale_quality=quality
render_scale=100
bloom=1
overlay_anchor=bottom_left
hardware_mouse=1
",
        )
        .unwrap();
        // hardware_mouse is a removed option: the game ignores it, so it shows as unknown.
        assert_eq!(VideoOptions::load(&path).unknown_keys(), ["hardware_mouse=1"]);
    }

    #[test]
    fn presets_match_the_game_even_for_old_slider_values() {
        let mut opts = VideoOptions::default();
        for (name, level) in [("Low", 0), ("Medium", 40), ("High", 75), ("Ultra", 100)] {
            opts.apply_preset(level);
            assert_eq!(opts.int("shadow_detail"), level);
            assert_eq!(opts.int("texture_detail"), level);
            assert_eq!(opts.int("detail"), level);
            assert_eq!(opts.current_preset(), Some(name));
        }
        opts.apply_preset(40);
        opts.set("shadow_detail", 17);
        assert_eq!(opts.current_preset(), Some("Medium"));
        opts.set("shadow_detail", 16);
        assert_eq!(opts.current_preset(), None);
    }

    #[test]
    fn choice_edits_the_saved_mode_without_removing_legacy_values() {
        let s = Scratch::new("video-aa");
        let file = s.0.join("video.txt");
        std::fs::write(&file, "anti_alias=63\naa_mode=taa\nwidescreen=1\n").unwrap();
        let mut opts = VideoOptions::load(&file);
        let table = opts.table.clone();
        let aa = table.row("aa_mode").unwrap();
        assert_eq!(aa.levels.iter().map(|c| c.value.as_str()).collect::<Vec<_>>(),
                   ["off", "smaa", "taa", "msaa2", "msaa4", "msaa8"]);
        opts.choose(aa, &aa.levels[4]);
        opts.save().unwrap();
        let saved = VideoOptions::load(&file);
        assert_eq!(saved.raw("aa_mode"), Some("msaa4"));
        assert_eq!(saved.raw("anti_alias"), Some("63"));
        assert!(saved.unknown_keys().is_empty());
    }

    #[test]
    fn unsupported_or_missing_documents_use_the_recorded_table() {
        let fallback = video_table(None);
        assert!(fallback.row("widescreen").is_some());
        assert_eq!(fallback.row("render_scale").unwrap().default, "100");
        assert!(parse_table("usage: alamo_game").is_err());
        let text = include_str!("testdata/video_options.json");
        assert!(parse_table(&text.replace("\"version\": 1", "\"version\": 2")).is_err());
        assert!(parse_table(&text.replace("\"from\": 17", "\"from\": 99")).is_err());
        let changed = parse_table(&text.replace("MSAA 4x", "Example AA")).unwrap();
        assert_eq!(changed.row("aa_mode").unwrap().levels[4].label, "Example AA");
    }

    #[test]
    fn create_copies_every_line() {
        let s = Scratch::new("video-create");
        let dir = &s.0;
        let source = sample(dir);
        let (name, saved) = create_preset_in(dir, " Couch ", &source).unwrap();
        assert_eq!(name, "Couch");
        assert_eq!(saved.path, preset_path_in(dir, "Couch"));
        assert!(saved.existed);
        // source.cfg is not a preset: only .txt files in the folder are.
        assert_eq!(list_presets_in(dir), ["Couch"]);

        let loaded = VideoOptions::load(&preset_path_in(dir, "couch"));
        assert!(loaded.existed);
        assert_eq!(loaded.int("width"), 1920);
        assert!(!loaded.flag("vsync"));
        assert_eq!(loaded.unknown_keys(), ["mystery=7"]);
        let text = std::fs::read_to_string(&loaded.path).unwrap();
        assert!(text.starts_with("# my settings\r\n"));
        // The source file itself is untouched.
        assert_eq!(VideoOptions::load(&source.path), source);
        assert!(create_preset_in(dir, "couch", &source).is_err());
    }

    #[test]
    fn rename_duplicate_delete() {
        let s = Scratch::new("video-rename");
        let dir = &s.0;
        let source = sample(dir);
        create_preset_in(dir, "One", &source).unwrap();
        create_preset_in(dir, "Two", &source).unwrap();

        assert!(rename_preset_in(dir, "One", "two").is_err());
        assert!(rename_preset_in(dir, "Missing", "Three").is_err());
        assert_eq!(rename_preset_in(dir, "One", "Uno").as_deref(), Ok("Uno"));
        assert_eq!(list_presets_in(dir), ["Two", "Uno"]);
        // Changing only the case is a rename too.
        assert_eq!(rename_preset_in(dir, "Uno", "UNO").as_deref(), Ok("UNO"));
        assert_eq!(list_presets_in(dir), ["Two", "UNO"]);

        assert_eq!(duplicate_preset_in(dir, "Two").as_deref(), Ok("Two copy"));
        assert_eq!(duplicate_preset_in(dir, "Two").as_deref(), Ok("Two copy 2"));
        assert!(duplicate_preset_in(dir, "Missing").is_err());
        assert_eq!(VideoOptions::load(&preset_path_in(dir, "Two copy 2")).int("height"), 1080);
        let long = "y".repeat(PRESET_NAME_MAX);
        create_preset_in(dir, &long, &source).unwrap();
        let copy = duplicate_preset_in(dir, &long).unwrap();
        assert_eq!(copy.chars().count(), PRESET_NAME_MAX);
        assert!(copy.ends_with(" copy"));

        delete_preset_in(dir, "two", false).unwrap();
        assert!(!preset_path_in(dir, "Two").exists());
        // Deleting what is already gone is fine.
        delete_preset_in(dir, "Two", false).unwrap();
        assert_eq!(list_presets_in(dir).len(), 5);
    }

    #[test]
    fn profiles_follow_their_preset() {
        let mut profiles = vec![Profile::new(1, "A"), Profile::new(2, "B"), Profile::new(3, "C")];
        profiles[0].video_preset = Some("Laptop".to_owned());
        profiles[1].video_preset = Some("laptop".to_owned());
        profiles[2].video_preset = Some("Desk".to_owned());
        assert_eq!(profiles_using(&profiles, "LAPTOP"), ["A", "B"]);
        assert_eq!(retarget_profiles(&mut profiles, "Laptop", Some("Travel")), 2);
        assert_eq!(profiles_using(&profiles, "Travel"), ["A", "B"]);
        assert_eq!(retarget_profiles(&mut profiles, "Travel", None), 2);
        assert!(profiles[0].video_preset.is_none() && profiles[1].video_preset.is_none());
        assert_eq!(profiles[2].video_preset.as_deref(), Some("Desk"));
        assert_eq!(retarget_profiles(&mut profiles, "Nobody", None), 0);
    }

    #[test]
    fn starters_and_copying() {
        let s = Scratch::new("video-starters");
        let base = sample(&s.0);
        let high = Starter::HighQuality.options(&base);
        assert_eq!(high.current_preset(), Some("Ultra"));
        assert_eq!(high.int("width"), 1920);
        let low = Starter::LowPower.options(&base);
        assert_eq!(low.current_preset(), Some("Low"));
        assert!(low.flag("vsync"));
        assert_eq!(low.int("frame_cap"), 60);
        assert_eq!(low.unknown_keys(), ["mystery=7"]);

        let mut other = VideoOptions::load(&s.0.join("other.txt"));
        other.copy_values_from(&low);
        assert_eq!(other.path, s.0.join("other.txt"));
        assert_eq!(other.int("frame_cap"), 60);
        assert_eq!(other.int("height"), 1080);
    }
}
