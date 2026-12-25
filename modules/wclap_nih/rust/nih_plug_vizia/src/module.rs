//! `ViziaState` as nih_plug_vizia has it (Robbert van der Helm, ISC licence), with the same serialized form, for the module:
//! the editor and VIZIA are in the page.

use crossbeam::atomic::AtomicCell;
use nih_plug::params::persist::PersistentField;
use nih_plug::prelude::{Editor, Params};
use serde::{Deserialize, Serialize};
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};

use wclap_nih::module::{PageEditor, PageExtension};

type SizeFn = Box<dyn Fn() -> (u32, u32) + Send + Sync>;

#[derive(Serialize, Deserialize)]
pub struct ViziaState {
    #[serde(skip, default = "empty_size_fn")]
    size_fn: SizeFn,
    #[serde(with = "nih_plug::params::persist::serialize_atomic_cell")]
    scale_factor: AtomicCell<f64>,
    #[serde(skip)]
    open: AtomicBool,
}

fn empty_size_fn() -> SizeFn {
    Box::new(|| (0, 0))
}

impl<'a> PersistentField<'a, ViziaState> for Arc<ViziaState> {
    fn set(&self, new_value: ViziaState) {
        // From a state that may be damaged. The page gets it from here
        let scale = new_value.scale_factor.load();
        if (0.1..=10.0).contains(&scale) {
            self.scale_factor.store(scale);
        }
    }

    fn map<F, R>(&self, f: F) -> R
    where
        F: Fn(&ViziaState) -> R,
    {
        f(self)
    }
}

impl ViziaState {
    pub fn new(size_fn: impl Fn() -> (u32, u32) + Send + Sync + 'static) -> Arc<ViziaState> {
        Self::new_with_default_scale_factor(size_fn, 1.0)
    }

    pub fn new_with_default_scale_factor(
        size_fn: impl Fn() -> (u32, u32) + Send + Sync + 'static,
        default_scale_factor: f64,
    ) -> Arc<ViziaState> {
        Arc::new(ViziaState {
            size_fn: Box::new(size_fn),
            scale_factor: AtomicCell::new(default_scale_factor),
            open: AtomicBool::new(false),
        })
    }

    pub fn scaled_logical_size(&self) -> (u32, u32) {
        let (width, height) = self.inner_logical_size();
        let scale = self.scale_factor.load();
        ((width as f64 * scale).round() as u32, (height as f64 * scale).round() as u32)
    }

    pub fn inner_logical_size(&self) -> (u32, u32) {
        (self.size_fn)()
    }

    pub fn user_scale_factor(&self) -> f64 {
        self.scale_factor.load()
    }

    pub fn is_open(&self) -> bool {
        self.open.load(Ordering::Acquire)
    }
}

/// In place of `create_vizia_editor()`, see [`PageEditor`].
pub fn create_page_editor(
    state: Arc<ViziaState>,
    params: Arc<dyn Params>,
    folder: Option<PathBuf>,
    extension: impl PageExtension + 'static,
) -> Option<Box<dyn Editor>> {
    let sized = state.clone();
    wclap_nih::module::create_page_editor(PageEditor {
        size: Box::new(move || sized.scaled_logical_size()),
        set_open: Arc::new(move |is_open| state.open.store(is_open, Ordering::Release)),
        params,
        folder,
        extension: Arc::new(Mutex::new(extension)),
    })
}
