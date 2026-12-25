//! The editor's side: a program in a web page with one thread, which must never wait. `editor.cpp` and `webclap-nih.js`
//! run it.

use std::cell::RefCell;
use std::ffi::{c_char, CStr, CString};
use std::path::{Path, PathBuf};

use crate::files::FileSync;

extern "C" {
    fn wclap_nih_js_send(message_type: u8, payload: *const u8, size: usize);
    fn wclap_nih_js_open_link(link: *const c_char);
    fn wclap_nih_js_download(name: *const c_char, contents: *const u8, size: usize);
    fn wclap_nih_js_ask_name(title: *const c_char, initial: *const c_char);
}

type Receiver = Box<dyn FnMut(u8, &[u8])>;
type Task = Box<dyn FnMut() -> bool>;

struct Question {
    path_for: Box<dyn Fn(&str) -> Option<PathBuf>>,
    done: Box<dyn FnOnce(Option<PathBuf>)>,
}

thread_local! {
    static RECEIVER: RefCell<Option<Receiver>> = const { RefCell::new(None) };
    static TASKS: RefCell<Vec<Task>> = const { RefCell::new(Vec::new()) };
    static QUESTION: RefCell<Option<Question>> = const { RefCell::new(None) };
    static FILES: RefCell<Option<FileSync>> = const { RefCell::new(None) };
    static EARLY_FILES: RefCell<Vec<Vec<u8>>> = const { RefCell::new(Vec::new()) };
}

fn c_string(text: &str) -> CString {
    CString::new(text.replace('\0', "")).unwrap()
}

/// Sends a message of the port's own type to its [`PageExtension`][crate::module::PageExtension].
pub fn send(message_type: u8, payload: &[u8]) {
    unsafe { wclap_nih_js_send(message_type, payload.as_ptr(), payload.len()) }
}

/// Gets the messages of the extension. The editor may not exist yet when the first ones come.
pub fn on_receive(receiver: impl FnMut(u8, &[u8]) + 'static) {
    RECEIVER.with(|current| *current.borrow_mut() = Some(Box::new(receiver)));
}

/// Calls `task` once per picture until it returns false: for what a desktop editor has a thread wait for.
pub fn every_frame(task: impl FnMut() -> bool + 'static) {
    TASKS.with(|tasks| tasks.borrow_mut().push(Box::new(task)));
}

/// Opens a new tab. A host's webview may ignore it.
pub fn open_link(link: &str) {
    unsafe { wclap_nih_js_open_link(c_string(link).as_ptr()) }
}

/// Gives the user a file, as a download.
pub fn save_file(name: &str, contents: &[u8]) {
    unsafe { wclap_nih_js_download(c_string(name).as_ptr(), contents.as_ptr(), contents.len()) }
}

/// Keeps the files of a folder in the module, see [`files`][crate::files]. The module's `PageEditor` has the same folder.
/// Call it when the plugin is created: the files are there before the editor is.
pub fn sync_folder(folder: impl Into<PathBuf>) {
    let mut files = FileSync::new(folder);
    for message in EARLY_FILES.with(|early| early.take()) {
        files.receive(&message);
    }
    FILES.with(|current| *current.borrow_mut() = Some(files));
}

/// The file a user means with a name: without what file systems refuse, on the user's machine or on a host's.
pub fn path_for_name(folder: &Path, name: &str, extension: &str) -> Option<PathBuf> {
    let name = name.trim();
    let suffix = format!(".{extension}");
    let split = name.len().saturating_sub(suffix.len());
    let stem = match name.get(split..) {
        Some(end) if end.eq_ignore_ascii_case(&suffix) => name[..split].trim_end(),
        _ => name,
    };
    let is_allowed = !stem.is_empty()
        && !stem.starts_with('.')
        && !stem.ends_with('.')
        && stem.len() + suffix.len() <= 240
        && !stem.chars().any(|c| c.is_control() || "<>:\"/\\|?*".contains(c));
    is_allowed.then(|| folder.join(format!("{stem}{suffix}")))
}

/// Asks for the name of a new file in `folder`, in place of a desktop's "save as". It says so when a file would be
/// replaced. `done` gets None when the user cancels.
pub fn ask_file_name(
    title: &str,
    folder: &Path,
    initial_name: &str,
    extension: &str,
    done: impl FnOnce(Option<PathBuf>) + 'static,
) {
    let (folder, extension) = (folder.to_owned(), extension.to_owned());
    let question = Question {
        path_for: Box::new(move |name| path_for_name(&folder, name, &extension)),
        done: Box::new(done),
    };
    if let Some(previous) = QUESTION.with(|current| current.borrow_mut().replace(question)) {
        (previous.done)(None);
    }
    unsafe { wclap_nih_js_ask_name(c_string(title).as_ptr(), c_string(initial_name).as_ptr()) }
}

//--------------------------------------------------------------------------------------------------------------------
// For editor.cpp and webclap-nih.js

/// What happens with this name: 0 nothing is replaced, 1 a file is, 2 it can't be a name.
#[no_mangle]
unsafe extern "C" fn wclap_nih_check_name(name: *const c_char) -> i32 {
    let name = CStr::from_ptr(name).to_string_lossy();
    QUESTION.with(|question| match question.borrow().as_ref().and_then(|question| (question.path_for)(&name)) {
        Some(path) => path.exists() as i32,
        None => 2,
    })
}

/// Null: cancelled.
#[no_mangle]
unsafe extern "C" fn wclap_nih_answer_name(name: *const c_char) {
    if let Some(question) = QUESTION.with(|question| question.take()) {
        let name = (!name.is_null()).then(|| CStr::from_ptr(name).to_string_lossy());
        (question.done)(name.and_then(|name| (question.path_for)(&name)));
    }
}

#[no_mangle]
unsafe extern "C" fn wclap_nih_receive(message_type: u8, payload: *const u8, size: usize) {
    let payload = if size > 0 { std::slice::from_raw_parts(payload, size) } else { &[] };
    if message_type == crate::FILE {
        let received = FILES.with(|files| files.borrow_mut().as_mut().map(|files| files.receive(payload)));
        if received.is_none() {
            EARLY_FILES.with(|early| early.borrow_mut().push(payload.to_vec()));
        }
        return;
    }
    // Taken out meanwhile: it may send a message or set another one
    if let Some(mut receiver) = RECEIVER.with(|receiver| receiver.take()) {
        receiver(message_type, payload);
        RECEIVER.with(|current| {
            current.borrow_mut().get_or_insert(receiver);
        });
    }
}

/// Before each picture.
#[no_mangle]
extern "C" fn wclap_nih_page_frame() {
    let mut tasks = TASKS.with(|tasks| tasks.take());
    tasks.retain_mut(|task| task());
    TASKS.with(|current| {
        let mut current = current.borrow_mut();
        tasks.append(&mut current);
        *current = tasks;
    });
}

/// A few times a second and after input: sends files the editor has changed.
#[no_mangle]
extern "C" fn wclap_nih_page_send_files() {
    FILES.with(|files| {
        if let Some(files) = files.borrow_mut().as_mut() {
            files.send_changes(&mut |message| send(crate::FILE, message), 4 << 20);
        }
    });
}

/// Tells the module about persisted fields that are different in this state (`params.serialize_fields()`, without
/// parameters) than in the one of the last call. `tell` is 0 when the state is the module's.
#[no_mangle]
unsafe extern "C" fn wclap_nih_page_state(state: *const u8, size: usize, tell: i32) {
    thread_local! {
        static KNOWN: RefCell<serde_json::Value> = const { RefCell::new(serde_json::Value::Null) };
    }
    let state = std::slice::from_raw_parts(state, size);
    let Ok(mut state) = serde_json::from_slice::<serde_json::Value>(state) else { return };
    let fields = state["fields"].take();
    KNOWN.with(|known| {
        if *known.borrow() != fields {
            if tell != 0 {
                send(crate::FIELDS, fields.to_string().as_bytes());
            }
            *known.borrow_mut() = fields;
        }
    });
}
