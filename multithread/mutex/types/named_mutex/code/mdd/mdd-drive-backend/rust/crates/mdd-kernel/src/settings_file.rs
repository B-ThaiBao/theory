//! settings.json, written by both halves (FD-8446).
//!
//! The C++ keeps the settings document in memory (`SettingsV2`, settings/settings_v2.h) and
//! saves ALL of it to settings.json after every change (`InternalSetSettings`,
//! `InternalUpdateSettings`, `InternalReplaceSettings`, `InternalApplyFromCentralManagement` all
//! end in `Save()`). The file therefore holds what the C++ holds, and Rust reads the file.
//!
//! Writing is a read-modify-write of the whole file by two processes, so both take
//! [`LOCK_FILE`] around it:
//!
//! - Rust: lock, read settings.json, apply the C++ write ([`SettingsFile::set_settings`] is
//!   `InternalSetSettings`), write it durably, unlock, then tell the C++ (`MddRsChanged
//!   {state: "settings"}`) so its in-memory document follows.
//! - C++ (behind the gateway only): every mutation takes the same lock, re-reads settings.json
//!   when it is not what the C++ last wrote, applies its change to that, and saves. A C++ save
//!   that races a Rust write therefore cannot put back what Rust replaced.
//!
//! Both sides stage through the same `settings.json.tmp` (`WriteFileDurably`), which is a second
//! reason no write may happen outside the lock.

use crate::command::{Runner, Spec};
use crate::durable::write_file_durably;
use crate::json11;
use serde_json::{json, Map, Value};
use std::path::PathBuf;

/// `NORMAL_SETTINGS_FILE` (settings/settings_v2.h:26).
pub const SETTINGS_FILE: &str = "/data/settings/settings.json";

/// The lock both halves hold around a write of settings.json. On the tmpfs `/run/lock`, not
/// next to the file: /data is NTFS over FUSE, and `cleanup_drive_data()` deletes whatever it
/// does not know in /data/settings at start-up.
pub const LOCK_FILE: &str = "/run/lock/mdd-settings.json.lock";

/// `scan.h:52` -- `const int DLP_OPT_DEFAULT_HITLIMIT = 10;`
const DLP_OPT_DEFAULT_HITLIMIT: i64 = 10;

/// `settings_v2.h:97` -- `enum class DefaultCertainty { VERY_LOW, LOW, MEDIUM, HIGH, VERY_HIGH }`;
/// the regex items store `int(DefaultCertainty::HIGH)`.
const DEFAULT_CERTAINTY_HIGH: i64 = 3;

/// FD-4003 -- "1.5 GB minimum disk space available" (settings_v2.h:173).
const MIN_DISK_AVAILABLE_MB: i32 = 1536;

#[derive(Debug, thiserror::Error)]
pub enum SettingsError {
    #[error("cannot lock {0}: {1}")]
    Lock(PathBuf, std::io::Error),
    #[error("cannot read {0}: {1}")]
    Read(PathBuf, std::io::Error),
    #[error("{0} is not a JSON object: {1}")]
    Parse(PathBuf, String),
    #[error("cannot write {0}")]
    Write(PathBuf),
}

/// settings.json and the lock that guards it.
#[derive(Debug, Clone)]
pub struct SettingsFile {
    pub path: PathBuf,
    pub lock: PathBuf,
    /// The mount `InterceptSettings` measures with `df` (`/os`).
    pub os_path: String,
}

impl Default for SettingsFile {
    fn default() -> Self {
        SettingsFile {
            path: SETTINGS_FILE.into(),
            lock: LOCK_FILE.into(),
            os_path: "/os".into(),
        }
    }
}

/// An exclusive `flock` on [`LOCK_FILE`], released on drop.
pub type SettingsLock = crate::file_lock::FileLock;

impl SettingsFile {
    /// Blocks until this process holds the settings lock.
    pub fn lock(&self) -> Result<SettingsLock, SettingsError> {
        crate::file_lock::lock(&self.lock, true)
            .map_err(|e| SettingsError::Lock(self.lock.clone(), e))
    }

    /// `SettingsUi::GetSettings()`: the document the C++ holds, which is the one it last saved.
    ///
    /// json11 keeps a string's bytes as they are, valid UTF-8 or not; serde_json refuses them.
    /// A reader gets such bytes as U+FFFD -- what it looks up (markers, keys) is ASCII.
    pub fn read(&self) -> Result<Map<String, Value>, SettingsError> {
        let raw =
            std::fs::read(&self.path).map_err(|e| SettingsError::Read(self.path.clone(), e))?;
        parse(&self.path, String::from_utf8_lossy(&raw).as_bytes())
    }

    /// [`read`](Self::read) for a write-back: bytes that are not UTF-8 would come back as
    /// U+FFFD in the file, so a document carrying any is refused instead.
    fn read_exact(&self) -> Result<Map<String, Value>, SettingsError> {
        let raw =
            std::fs::read(&self.path).map_err(|e| SettingsError::Read(self.path.clone(), e))?;
        parse(&self.path, &raw)
    }

    /// `SettingsV2::Save()`: the whole document, json11-dumped, published durably. The caller
    /// holds the lock.
    fn save(&self, _lock: &SettingsLock, doc: &Map<String, Value>) -> Result<(), SettingsError> {
        let text = json11::dump(&Value::Object(doc.clone()));
        if write_file_durably(&self.path, text.as_bytes()) {
            Ok(())
        } else {
            Err(SettingsError::Write(self.path.clone()))
        }
    }

    /// `SettingsV2::InternalSetSettings(source)` = `MdSettingsProxy::SetSettings(source)`: merge
    /// `InterceptSettings(source)` over the stored document and save it. Returns what was stored.
    ///
    /// The C++ merges into its in-memory document; here the stored document is read under the
    /// lock, which is the same document (see the module doc). A settings.json that cannot be
    /// read is an error, never a reason to write a fresh one: the C++ still holds the real
    /// document, and its next save restores it.
    pub fn set_settings(
        &self,
        runner: &dyn Runner,
        source: Map<String, Value>,
    ) -> Result<Map<String, Value>, SettingsError> {
        let lock = self.lock()?;
        let stored = self.read_exact()?;
        let merged = merge(intercept_settings(runner, &self.os_path, source), stored);
        self.save(&lock, &merged)?;
        Ok(merged)
    }
}

impl SettingsFile {
    /// `SettingsV2::InternalReplaceSettings(source)` = `SettingsUi::ReplaceSettings`: the whole
    /// document, intercepted, stored in place of what was there -- a revert to defaults, which a
    /// merge cannot express because a merge never removes a key.
    pub fn replace_settings(
        &self,
        runner: &dyn Runner,
        source: Map<String, Value>,
    ) -> Result<Map<String, Value>, SettingsError> {
        let intercepted = intercept_settings(runner, &self.os_path, source);
        let lock = self.lock()?;
        self.save(&lock, &intercepted)?;
        Ok(intercepted)
    }

    /// `SettingsV2::InternalPreviewSettings(source)` = `SettingsUi::PreviewSettings`: what
    /// [`set_settings`](Self::set_settings) would store, without storing it.
    pub fn preview_settings(
        &self,
        runner: &dyn Runner,
        source: Map<String, Value>,
    ) -> Result<Map<String, Value>, SettingsError> {
        let stored = self.read()?;
        Ok(merge(
            intercept_settings(runner, &self.os_path, source),
            stored,
        ))
    }
}

fn parse(path: &std::path::Path, text: &[u8]) -> Result<Map<String, Value>, SettingsError> {
    match serde_json::from_slice::<Value>(text) {
        Ok(Value::Object(m)) => Ok(m),
        Ok(_) => Err(SettingsError::Parse(path.into(), "not an object".into())),
        Err(e) => Err(SettingsError::Parse(path.into(), e.to_string())),
    }
}

/// `JsonDatabase::Merge(from, to)` (settings_v2.h:69): every key of `from` over `to`; an object
/// over an existing key merges recursively (into `{}` when that key is not an object), anything
/// else replaces.
pub fn merge(from: Map<String, Value>, mut to: Map<String, Value>) -> Map<String, Value> {
    for (k, v) in from {
        match to.get_mut(&k) {
            None => {
                to.insert(k, v);
            }
            Some(existing) => {
                if let Value::Object(fo) = v {
                    let into = match existing.take() {
                        Value::Object(m) => m,
                        _ => Map::new(),
                    };
                    *existing = Value::Object(merge(fo, into));
                } else {
                    *existing = v;
                }
            }
        }
    }
    to
}

/// `json["k"].object_items()`: the object, or `{}` for anything else.
fn object_items(v: Option<&Value>) -> Map<String, Value> {
    v.and_then(Value::as_object).cloned().unwrap_or_default()
}

/// One `dlp.regex.regexlist` entry in the 12-field shape `InterceptSettings` stores
/// (settings_v2.h:129-147): only `name` and `value` (minus a leading `.^`) come from the input.
fn canonical_regex_item(item: &Value) -> Value {
    let value = item.get("value").and_then(Value::as_str).unwrap_or("");
    let value = value.strip_prefix(".^").unwrap_or(value);
    json!({
        "allow": false,
        "certainty": DEFAULT_CERTAINTY_HIGH,
        "keywords": "",
        "name": item.get("name").and_then(Value::as_str).unwrap_or(""),
        "redact": false,
        "validation.beginning": "",
        "validation.delimiter": "",
        "validation.duplicate": false,
        "validation.ending": "",
        "validation.prefix": "",
        "validation.suffix": "",
        "value": value,
    })
}

/// `df --block-size=1M <path> | awk 'NR==2 {print $<column>}'`, trimmed -- `Utils::GetTotalSpace`
/// (column 2) and `Utils::GetAvailableSpace` (column 4). `""` when df fails, as the C++ gets
/// when awk has nothing to print.
fn df_column(runner: &dyn Runner, path: &str, column: usize) -> String {
    let out = match runner.run(&Spec::new("df").args(["--block-size=1M", path])) {
        Ok(o) => o.stdout,
        Err(e) => {
            tracing::error!("df {path}: {e}");
            return String::new();
        }
    };
    out.lines()
        .nth(1)
        .and_then(|l| l.split_whitespace().nth(column - 1))
        .unwrap_or("")
        .trim()
        .to_string()
}

/// `Utils::SafeStoi`: the whole string is an `int32_t` (`std::from_chars`), or nothing.
fn safe_stoi(s: &str) -> Option<i32> {
    let r = if s.starts_with('+') {
        None
    } else {
        s.parse::<i32>().ok()
    };
    if r.is_none() {
        tracing::error!("Error: Invalid argument - Could not convert string to integer: {s:?}");
    }
    r
}

/// `SettingsV2::InterceptSettings(settings)` (settings_v2.h:122-193).
pub fn intercept_settings(
    runner: &dyn Runner,
    os_path: &str,
    mut settings: Map<String, Value>,
) -> Map<String, Value> {
    // FD-8193: dlp is reshaped only when the write carries it.
    if let Some(found) = settings.get("dlp") {
        let mut dlp = object_items(Some(found));
        let list = dlp
            .get("regex")
            .and_then(|r| r.get("regexlist"))
            .and_then(Value::as_array)
            .map(|a| a.iter().map(canonical_regex_item).collect::<Vec<_>>());
        if let Some(list) = list {
            let mut regex = object_items(dlp.get("regex"));
            regex.insert("regexlist".into(), Value::Array(list));
            dlp.insert("regex".into(), Value::Object(regex));
        }
        // json11: `is_number()` covers int and double, `int_value()` truncates a double.
        if let Some(h) = dlp.get("hitlimit") {
            let reset = match h.as_f64() {
                Some(n) => n.trunc() as i64 == 5,
                None => true,
            };
            if reset {
                dlp.insert("hitlimit".into(), json!(DLP_OPT_DEFAULT_HITLIMIT));
            }
        }
        settings.insert("dlp".into(), Value::Object(dlp));
    }

    match safe_stoi(&df_column(runner, os_path, 2)) {
        Some(total) => {
            let mut scan = object_items(settings.get("scan"));
            scan.insert(
                "limit_max_file_size".into(),
                json!(80i32.wrapping_mul(total) / 100),
            );
            settings.insert("scan".into(), Value::Object(scan));
        }
        None => tracing::error!("Failed to get available space of /os in MB"),
    }

    // Not guarded: a failed df stores max(0 - 1536, 0) = 0.
    {
        let available = safe_stoi(&df_column(runner, os_path, 4)).unwrap_or(0);
        let mut ah = object_items(settings.get("archive_handling"));
        ah.insert(
            "limit_max_file_size".into(),
            json!((available.wrapping_sub(MIN_DISK_AVAILABLE_MB)).max(0)),
        );
        settings.insert("archive_handling".into(), Value::Object(ah));
    }

    {
        let mut ep = object_items(settings.get("engine_policy"));
        let mut eon = object_items(ep.get("engine_outdated_number"));
        for (tier, max) in [("ADV", 8), ("ENT", 6)] {
            let mut t = object_items(eon.get(tier));
            t.insert("max".into(), json!(max));
            eon.insert(tier.into(), Value::Object(t));
        }
        ep.insert("engine_outdated_number".into(), Value::Object(eon));
        settings.insert("engine_policy".into(), Value::Object(ep));
    }
    settings
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::command::{Output, RunError};
    use std::os::unix::io::AsRawFd;
    use std::path::Path;

    /// Answers `df` with a fixed table.
    struct Df(&'static str);
    impl Runner for Df {
        fn run(&self, spec: &Spec) -> Result<Output, RunError> {
            assert_eq!(spec.program, "df");
            assert_eq!(spec.args, ["--block-size=1M", "/os"]);
            Ok(Output {
                code: Some(0),
                stdout: self.0.into(),
                stderr: String::new(),
            })
        }
    }

    struct NoDf;
    impl Runner for NoDf {
        fn run(&self, spec: &Spec) -> Result<Output, RunError> {
            Err(RunError::Spawn(
                spec.program.clone(),
                std::io::ErrorKind::NotFound.into(),
            ))
        }
    }

    const DF: &str = "Filesystem     1M-blocks  Used Available Use% Mounted on\n\
                      /dev/sda2          10000  4000      5000  45% /os\n";

    fn obj(v: Value) -> Map<String, Value> {
        v.as_object().unwrap().clone()
    }

    fn file(dir: &Path) -> SettingsFile {
        SettingsFile {
            path: dir.join("settings.json"),
            lock: dir.join("settings.lock"),
            os_path: "/os".into(),
        }
    }

    #[test]
    fn merge_is_json_database_merge() {
        let to = obj(json!({"a": {"x": 1, "y": 2}, "b": 1, "c": "keep", "d": 5}));
        let from = obj(json!({"a": {"y": 3, "z": 4}, "b": {"n": 1}, "d": [1]}));
        assert_eq!(
            Value::Object(merge(from, to)),
            json!({"a": {"x": 1, "y": 3, "z": 4}, "b": {"n": 1}, "c": "keep", "d": [1]})
        );
    }

    #[test]
    fn intercept_on_markers_only_adds_the_disk_figures_and_policy() {
        let out = intercept_settings(&Df(DF), "/os", obj(json!({"MSCLabc": "tok"})));
        assert_eq!(
            Value::Object(out),
            json!({
                "MSCLabc": "tok",
                "scan": {"limit_max_file_size": 8000},
                "archive_handling": {"limit_max_file_size": 3464},
                "engine_policy": {"engine_outdated_number": {"ADV": {"max": 8}, "ENT": {"max": 6}}},
            })
        );
    }

    #[test]
    fn a_failed_df_leaves_scan_alone_and_zeroes_archive_handling() {
        let out = intercept_settings(&NoDf, "/os", Map::new());
        assert!(!out.contains_key("scan"));
        assert_eq!(out["archive_handling"], json!({"limit_max_file_size": 0}));
    }

    #[test]
    fn dlp_is_reshaped_only_when_carried() {
        let out = intercept_settings(
            &Df(DF),
            "/os",
            obj(json!({"dlp": {"hitlimit": 5, "regex": {"enable": true,
                "regexlist": [{"name": "n", "value": ".^abc", "extra": 1}]}}})),
        );
        assert_eq!(out["dlp"]["hitlimit"], json!(10));
        assert_eq!(out["dlp"]["regex"]["enable"], json!(true));
        assert_eq!(out["dlp"]["regex"]["regexlist"][0]["value"], json!("abc"));
        assert_eq!(out["dlp"]["regex"]["regexlist"][0]["certainty"], json!(3));
        assert!(out["dlp"]["regex"]["regexlist"][0].get("extra").is_none());
        let out = intercept_settings(&Df(DF), "/os", obj(json!({"dlp": {"hitlimit": 7}})));
        assert_eq!(out["dlp"], json!({"hitlimit": 7}));
    }

    #[test]
    fn safe_stoi_needs_the_whole_string() {
        assert_eq!(safe_stoi("123"), Some(123));
        assert_eq!(safe_stoi("-4"), Some(-4));
        assert_eq!(safe_stoi(""), None);
        assert_eq!(safe_stoi("12M"), None);
        assert_eq!(safe_stoi("+1"), None);
        assert_eq!(safe_stoi("99999999999"), None);
    }

    #[test]
    fn set_settings_merges_over_the_file_and_writes_json11() {
        let d = tempfile::tempdir().unwrap();
        let f = file(d.path());
        std::fs::write(
            &f.path,
            r#"{"general": {"language": "en"}, "MSCLx": "old"}"#,
        )
        .unwrap();
        let stored = f
            .set_settings(&Df(DF), obj(json!({"MSCLx": "new"})))
            .unwrap();
        assert_eq!(stored["MSCLx"], json!("new"));
        assert_eq!(
            std::fs::read_to_string(&f.path).unwrap(),
            "{\"MSCLx\": \"new\", \"archive_handling\": {\"limit_max_file_size\": 3464}, \
             \"engine_policy\": {\"engine_outdated_number\": {\"ADV\": {\"max\": 8}, \"ENT\": {\"max\": 6}}}, \
             \"general\": {\"language\": \"en\"}, \"scan\": {\"limit_max_file_size\": 8000}}"
        );
    }

    #[test]
    fn an_unreadable_file_is_never_replaced() {
        let d = tempfile::tempdir().unwrap();
        let f = file(d.path());
        assert!(matches!(
            f.set_settings(&Df(DF), Map::new()),
            Err(SettingsError::Read(..))
        ));
        assert!(!f.path.exists());
        std::fs::write(&f.path, "{broken").unwrap();
        assert!(matches!(
            f.set_settings(&Df(DF), Map::new()),
            Err(SettingsError::Parse(..))
        ));
        assert_eq!(std::fs::read_to_string(&f.path).unwrap(), "{broken");
    }

    #[test]
    fn bytes_that_are_not_utf8_read_lossily_and_refuse_a_write_back() {
        let d = tempfile::tempdir().unwrap();
        let f = file(d.path());
        std::fs::write(&f.path, b"{\"name\": \"a\xffb\", \"MSCLx\": \"tok\"}").unwrap();
        assert_eq!(f.read().unwrap()["MSCLx"], json!("tok"));
        assert!(matches!(
            f.set_settings(&Df(DF), Map::new()),
            Err(SettingsError::Parse(..))
        ));
    }

    #[test]
    fn the_lock_excludes_another_holder() {
        let d = tempfile::tempdir().unwrap();
        let f = file(d.path());
        let held = f.lock().unwrap();
        let other = std::fs::OpenOptions::new()
            .read(true)
            .write(true)
            .open(&f.lock)
            .unwrap();
        // SAFETY: a valid descriptor owned by `other`.
        let r = unsafe { libc::flock(other.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) };
        assert_eq!(r, -1, "a second open file description cannot take it");
        drop(held);
        let r = unsafe { libc::flock(other.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) };
        assert_eq!(r, 0, "released on drop");
    }
}
