//! The user's files (presets) in both halves of a port, the counterpart of `modules/wclap_juce/file_sync.h`: the editor
//! writes them into its folder in memory, the module keeps them, in the folder the host gives it or, without one, for as
//! long as the plugin lives. Any name inside the folder is fine.
//!
//! Message: u32 length of the path, the path below the folder in UTF-8, the contents. Empty contents delete the file.

use std::collections::BTreeMap;
use std::fs;
use std::path::{Path, PathBuf};
use std::time::SystemTime;

type Entry = (u64, Option<SystemTime>);

pub struct FileSync {
    root: PathBuf,
    /// What the other side has
    known: BTreeMap<String, Entry>,
    /// Contents where the file system takes nothing
    kept: BTreeMap<String, Vec<u8>>,
}

impl FileSync {
    pub fn new(root: impl Into<PathBuf>) -> Self {
        Self { root: root.into(), known: BTreeMap::new(), kept: BTreeMap::new() }
    }

    fn describe(path: &Path) -> Option<Entry> {
        let info = fs::metadata(path).ok()?;
        info.is_file().then(|| (info.len(), info.modified().ok()))
    }

    fn list(&self) -> BTreeMap<String, Entry> {
        fn visit(folder: &Path, prefix: &str, depth: u32, files: &mut BTreeMap<String, Entry>) {
            let Ok(entries) = fs::read_dir(folder) else { return };
            for entry in entries.flatten() {
                // A name that isn't UTF-8 has no place in a message
                let Some(name) = entry.file_name().to_str().map(|name| format!("{prefix}{name}")) else { continue };
                let path = entry.path();
                if let Some(entry) = FileSync::describe(&path) {
                    files.insert(name, entry);
                } else if depth < 16 && path.is_dir() {
                    visit(&path, &format!("{name}/"), depth + 1, files);
                }
            }
        }

        let mut files = BTreeMap::new();
        visit(&self.root, "", 0, &mut files);
        files.extend(self.kept.keys().map(|name| (name.clone(), (0, None))));
        files
    }

    fn message(name: &str, contents: &[u8]) -> Vec<u8> {
        let mut message = (name.len() as u32).to_le_bytes().to_vec();
        message.extend_from_slice(name.as_bytes());
        message.extend_from_slice(contents);
        message
    }

    /// Sends new, changed and deleted files until about `max_bytes` have gone out. Returns whether that was all.
    pub fn send_changes(&mut self, send: &mut dyn FnMut(&[u8]), max_bytes: usize) -> bool {
        let now = self.list();
        let mut sent = 0;
        for (name, entry) in &now {
            if self.known.get(name) == Some(entry) {
                continue;
            }
            if sent > max_bytes {
                return false;
            }
            let contents = match self.kept.get(name) {
                Some(contents) => contents.clone(),
                None => fs::read(self.root.join(name)).unwrap_or_default(),
            };
            // Empty contents would delete the file on the other side
            if !contents.is_empty() {
                send(&Self::message(name, &contents));
                sent += contents.len();
            }
            self.known.insert(name.clone(), *entry);
        }

        let gone: Vec<_> = self.known.keys().filter(|name| !now.contains_key(*name)).cloned().collect();
        for name in gone {
            send(&Self::message(&name, &[]));
            self.known.remove(&name);
        }
        true
    }

    /// Everything counts as unsent again: a new page has none of it.
    pub fn forget(&mut self) {
        self.known.clear();
    }

    /// Writes or deletes a file the other side has sent. Returns its path below the folder, `None` if it was refused.
    pub fn receive(&mut self, message: &[u8]) -> Option<String> {
        let mut reader = crate::Reader(message);
        let length = reader.u32()? as usize;
        if length > 4096 {
            return None;
        }
        let name = std::str::from_utf8(reader.bytes(length)?).ok()?.to_owned();
        // Never leaves the folder
        if name.split('/').any(|part| part.is_empty() || part == "." || part == "..") || name.contains('\0') {
            return None;
        }

        let path = self.root.join(&name);
        let contents = reader.0;
        if contents.is_empty() {
            let _ = fs::remove_file(&path);
            self.kept.remove(&name);
            self.known.remove(&name);
        } else {
            let written = path.parent().is_some_and(|folder| fs::create_dir_all(folder).is_ok())
                && fs::write(&path, contents).is_ok();
            if let (true, Some(entry)) = (written, Self::describe(&path)) {
                self.kept.remove(&name);
                self.known.insert(name.clone(), entry);
            } else {
                self.kept.insert(name.clone(), contents.to_vec());
                self.known.insert(name.clone(), (0, None));
            }
        }
        Some(name)
    }
}
