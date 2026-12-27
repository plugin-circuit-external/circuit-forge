//! The plugin's side, inside circuit-forge's wrapper (`plugin.cpp`), which shows the page. All of this runs on the main thread.

use std::ffi::c_void;
use std::path::PathBuf;
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};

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

/// `plugin.cpp` has one for as long as the plugin lives.
#[repr(C)]
pub struct Link {
    context: *mut c_void,
    send: unsafe extern "C" fn(*mut c_void, u8, *const u8, usize),
    /// Something the state contains has changed
    mark_dirty: unsafe extern "C" fn(*mut c_void),
    /// While a page is open, for the functions below
    session: *mut Session,
}

pub struct Session {
    page: Page,
    mark_dirty: unsafe extern "C" fn(*mut c_void),
    extension: Arc<Mutex<dyn PageExtension>>,
    files: Option<Arc<Mutex<FileSync>>>,
    /// Takes [`FIELDS`][crate::FIELDS]
    fields: Option<Box<dyn Fn(&[u8]) -> bool>>,
}

fn lock<T: ?Sized>(mutex: &Mutex<T>) -> MutexGuard<'_, T> {
    mutex.lock().unwrap_or_else(PoisonError::into_inner)
}

impl Link {
    /// A page opens. `files` live as long as the plugin: they can be some the host has no place for.
    pub fn open(
        &mut self,
        extension: Arc<Mutex<dyn PageExtension>>,
        files: Option<Arc<Mutex<FileSync>>>,
        fields: Option<Box<dyn Fn(&[u8]) -> bool>>,
    ) -> *mut Session {
        if let Some(files) = &files {
            lock(files).forget();
        }
        let page = Page { context: self.context, send: self.send };
        self.session = Box::into_raw(Box::new(Session { page, mark_dirty: self.mark_dirty, extension, files, fields }));
        self.session
    }
}

impl Session {
    /// The page has closed.
    ///
    /// # Safety
    /// `session` is from [`Link::open()`] and not closed yet.
    pub unsafe fn close(session: *mut Session) {
        let session = Box::from_raw(session);
        lock(&session.extension).closed();
    }

    fn send_files(&self, max_bytes: usize) {
        if let Some(files) = &self.files {
            lock(files).send_changes(&mut |message| self.page.send(crate::FILE, message), max_bytes);
        }
    }

    fn receive(&self, message_type: u8, payload: &[u8]) {
        match message_type {
            crate::FIELDS => {
                if self.fields.as_ref().is_some_and(|fields| fields(payload)) {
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

//--------------------------------------------------------------------------------------------------------------------
// For plugins with a CLAP of their own, see export_plugin!()

/// What the module of a plugin says about its editor.
pub struct PageSetup {
    /// Logical pixels
    pub size: (u32, u32),
    /// The user's files, the same folder in both halves, such as `/presets/curves`.
    pub folder: Option<PathBuf>,
    pub extension: Arc<Mutex<dyn PageExtension>>,
}

impl PageSetup {
    /// For an editor that needs parameters and state only.
    pub fn new(width: u32, height: u32) -> Self {
        Self { size: (width, height), folder: None, extension: Arc::new(Mutex::new(())) }
    }
}

pub struct PluginPage {
    setup: PageSetup,
    files: Option<Arc<Mutex<FileSync>>>,
}

impl PluginPage {
    pub fn create(setup: PageSetup) -> *mut Self {
        let files = setup.folder.clone().map(|folder| Arc::new(Mutex::new(FileSync::new(folder))));
        Box::into_raw(Box::new(Self { setup, files }))
    }
}

#[no_mangle]
unsafe extern "C" fn wclap_rust_page_size(page: *const PluginPage, width: *mut u32, height: *mut u32) {
    (*width, *height) = (*page).setup.size;
}

#[no_mangle]
unsafe extern "C" fn wclap_rust_page_open(page: *const PluginPage, link: *mut Link) {
    (*link).open((*page).setup.extension.clone(), (*page).files.clone(), None);
}

#[no_mangle]
unsafe extern "C" fn wclap_rust_page_close(session: *mut Session) {
    Session::close(session);
}

#[no_mangle]
unsafe extern "C" fn wclap_rust_page_free(page: *mut PluginPage) {
    drop(Box::from_raw(page));
}
