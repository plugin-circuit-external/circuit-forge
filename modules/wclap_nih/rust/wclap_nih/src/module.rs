//! The plugin's side. NIH-plug's own CLAP wrapper runs as it is, inside circuit-forge's (`plugin.cpp`), which shows the page.
//! All of this runs on the main thread.

use std::any::Any;
use std::collections::BTreeMap;
use std::path::PathBuf;
use std::sync::{Arc, Mutex};

use nih_plug::prelude::{Editor, GuiContext, Params, ParentWindowHandle};

use wclap_page::files::FileSync;
use wclap_page::module::{Link, Session};
pub use wclap_page::module::{Page, PageExtension};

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

struct Handle {
    session: *mut Session,
    set_open: Arc<dyn Fn(bool) + Send + Sync>,
}

unsafe impl Send for Handle {}

impl Drop for Handle {
    fn drop(&mut self) {
        (self.set_open)(false);
        unsafe { Session::close(self.session) };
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
        let params = self.editor.params.clone();
        let fields = move |json: &[u8]| {
            let fields = serde_json::from_slice::<BTreeMap<String, String>>(json);
            fields.map(|fields| params.deserialize_fields(&fields)).is_ok()
        };
        let session = link.open(self.editor.extension.clone(), self.files.clone(), Some(Box::new(fields)));
        (self.editor.set_open)(true);
        Box::new(Handle { session, set_open: self.editor.set_open.clone() })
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
