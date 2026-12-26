//! `EguiState` as nih_plug_egui has it (Robbert van der Helm, ISC licence), with the same serialized form, for the module:
//! the editor and egui are in the page.

use crossbeam::atomic::AtomicCell;
use nih_plug::params::persist::PersistentField;
use nih_plug::prelude::{Editor, Params};
use serde::{Deserialize, Serialize};
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};

use wclap_nih::module::{PageEditor, PageExtension};

#[derive(Debug, Serialize, Deserialize)]
pub struct EguiState {
    #[serde(with = "nih_plug::params::persist::serialize_atomic_cell")]
    size: AtomicCell<(u32, u32)>,
    #[serde(skip)]
    open: AtomicBool,
}

impl<'a> PersistentField<'a, EguiState> for Arc<EguiState> {
    fn set(&self, new_value: EguiState) {
        // From a state that may be damaged. The page gets it from here
        let (width, height) = new_value.size.load();
        if (50..=8192).contains(&width) && (50..=8192).contains(&height) {
            self.size.store((width, height));
        }
    }

    fn map<F, R>(&self, f: F) -> R
    where
        F: Fn(&EguiState) -> R,
    {
        f(self)
    }
}

impl EguiState {
    pub fn from_size(width: u32, height: u32) -> Arc<EguiState> {
        Arc::new(EguiState { size: AtomicCell::new((width, height)), open: AtomicBool::new(false) })
    }

    pub fn size(&self) -> (u32, u32) {
        self.size.load()
    }

    pub fn is_open(&self) -> bool {
        self.open.load(Ordering::Acquire)
    }
}

/// In place of `create_egui_editor()`, see [`PageEditor`].
pub fn create_page_editor(
    state: Arc<EguiState>,
    params: Arc<dyn Params>,
    folder: Option<PathBuf>,
    extension: impl PageExtension + 'static,
) -> Option<Box<dyn Editor>> {
    let sized = state.clone();
    wclap_nih::module::create_page_editor(PageEditor {
        size: Box::new(move || sized.size()),
        set_open: Arc::new(move |is_open| state.open.store(is_open, Ordering::Release)),
        params,
        folder,
        extension: Arc::new(Mutex::new(extension)),
    })
}
