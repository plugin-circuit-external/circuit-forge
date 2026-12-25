//! The plugin's side. NIH-plug's own CLAP wrapper runs as it is, inside circuit-forge's (`plugin.cpp`), which shows the page.
//! All of this runs on the main thread.

use std::any::Any;
use std::collections::BTreeMap;
use std::ffi::c_void;
use std::path::PathBuf;
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};

use nih_plug::prelude::{Editor, GuiContext, Params, ParentWindowHandle};

use crate::files::FileSync;

/// Sends messages to the page.
#[derive(Clone, Copy)]
pub struct Page {
    context: *mut c_void,
    send: unsafe extern "C" fn(*mut c_void, u8, *const u8, usize),
}

impl Page {
    /// `message_type` is one of the port's own, [`FIRST_PLUGIN_TYPE`][crate::FIRST_PLUGIN_TYPE] and up.
    pub fn send(&self, message_type: u8, payload: &[u8]) {
        unsafe { (self.send)(self.context, message_type, payload.as_ptr(), payload.len()) }
    }
}

/// What the page and the plugin exchange beyond parameters, state and files.
pub trait PageExtension: Send {
    /// The page has loaded and has the parameters and the state.
    fn opened(&mut self, _page: &Page) {}
    /// A message of the port's own type.
    fn receive(&mut self, _message_type: u8, _payload: &[u8], _page: &Page) {}
    /// The host loaded a session or a preset, the page has it.
    fn state_loaded(&mut self, _page: &Page) {}
    /// About 30 times a second while a page is open.
    fn update(&mut self, _page: &Page) {}
    fn closed(&mut self) {}
}

/// For plugins that need nothing more.
impl PageExtension for () {}

/// The plugin's `editor()`: a page instead of a window.
pub struct PageEditor {
    pub size: Box<dyn Fn() -> (u32, u32) + Send>,
    /// Called with true when a page opens and with false when it closes.
    pub set_open: Arc<dyn Fn(bool) + Send + Sync>,
    pub params: Arc<dyn Params>,
    /// The user's files, the same folder in both halves, such as `/presets/curves`.
    pub folder: Option<PathBuf>,
    pub extension: Arc<Mutex<dyn PageExtension>>,
}

/// `plugin.cpp` passes a pointer to this as the parent window.
#[repr(C)]
struct Link {
    context: *mut c_void,
    send: unsafe extern "C" fn(*mut c_void, u8, *const u8, usize),
    /// Something the state contains has changed
    mark_dirty: unsafe extern "C" fn(*mut c_void),
    /// Set by `spawn()`, for the functions below
    session: *mut Session,
}

struct Session {
    page: Page,
    mark_dirty: unsafe extern "C" fn(*mut c_void),
    params: Arc<dyn Params>,
    extension: Arc<Mutex<dyn PageExtension>>,
    files: Option<Arc<Mutex<FileSync>>>,
}

fn lock<T: ?Sized>(mutex: &Mutex<T>) -> MutexGuard<'_, T> {
    mutex.lock().unwrap_or_else(PoisonError::into_inner)
}

struct Handle {
    session: *mut Session,
    set_open: Arc<dyn Fn(bool) + Send + Sync>,
}

unsafe impl Send for Handle {}

impl Drop for Handle {
    fn drop(&mut self) {
        (self.set_open)(false);
        let session = unsafe { Box::from_raw(self.session) };
        lock(&session.extension).closed();
    }
}

struct ModuleEditor {
    editor: PageEditor,
    /// Lives as long as the plugin: it can hold files the host has no place for
    files: Option<Arc<Mutex<FileSync>>>,
}

/// Make this the result of `Plugin::editor()` in the module.
pub fn create_page_editor(editor: PageEditor) -> Option<Box<dyn Editor>> {
    let files = editor.folder.clone().map(|folder| Arc::new(Mutex::new(FileSync::new(folder))));
    Some(Box::new(ModuleEditor { editor, files }))
}

impl Editor for ModuleEditor {
    fn spawn(&self, parent: ParentWindowHandle, _context: Arc<dyn GuiContext>) -> Box<dyn Any + Send> {
        let ParentWindowHandle::X11Window(address) = parent else {
            panic!("Only circuit-forge's wrapper can open this editor");
        };
        let link = unsafe { &mut *(address as usize as *mut Link) };
        if let Some(files) = &self.files {
            lock(files).forget();
        }
        link.session = Box::into_raw(Box::new(Session {
            page: Page { context: link.context, send: link.send },
            mark_dirty: link.mark_dirty,
            params: self.editor.params.clone(),
            extension: self.editor.extension.clone(),
            files: self.files.clone(),
        }));
        (self.editor.set_open)(true);
        Box::new(Handle { session: link.session, set_open: self.editor.set_open.clone() })
    }

    fn size(&self) -> (u32, u32) {
        (self.editor.size)()
    }

    fn set_scale_factor(&self, _factor: f32) -> bool {
        false
    }

    // plugin.cpp tells the page
    fn param_value_changed(&self, _id: &str, _normalized_value: f32) {}
    fn param_modulation_changed(&self, _id: &str, _modulation_offset: f32) {}
    fn param_values_changed(&self) {}
}

impl Session {
    fn send_files(&self, max_bytes: usize) {
        if let Some(files) = &self.files {
            lock(files).send_changes(&mut |message| self.page.send(crate::FILE, message), max_bytes);
        }
    }

    fn receive(&self, message_type: u8, payload: &[u8]) {
        match message_type {
            crate::FIELDS => {
                if let Ok(fields) = serde_json::from_slice::<BTreeMap<String, String>>(payload) {
                    self.params.deserialize_fields(&fields);
                    unsafe { (self.mark_dirty)(self.page.context) };
                }
            }
            crate::FILE => {
                if let Some(files) = &self.files {
                    lock(files).receive(payload);
                }
            }
            crate::FIRST_PLUGIN_TYPE.. => lock(&self.extension).receive(message_type, payload, &self.page),
            _ => (),
        }
    }
}

/// Before the page gets the state: its editor finds the files when it is created.
#[no_mangle]
unsafe extern "C" fn wclap_nih_page_send_files(session: *const Session) {
    (*session).send_files(4 << 20);
}

#[no_mangle]
unsafe extern "C" fn wclap_nih_page_opened(session: *const Session) {
    lock(&(*session).extension).opened(&(*session).page);
}

#[no_mangle]
unsafe extern "C" fn wclap_nih_page_state_loaded(session: *const Session) {
    lock(&(*session).extension).state_loaded(&(*session).page);
}

#[no_mangle]
unsafe extern "C" fn wclap_nih_page_update(session: *const Session) {
    (*session).send_files(1 << 20);
    lock(&(*session).extension).update(&(*session).page);
}

#[no_mangle]
unsafe extern "C" fn wclap_nih_page_receive(session: *const Session, message_type: u8, payload: *const u8, size: usize) {
    let payload = if size > 0 { std::slice::from_raw_parts(payload, size) } else { &[] };
    (*session).receive(message_type, payload);
}
