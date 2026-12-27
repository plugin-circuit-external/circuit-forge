//! What a Rust plugin and its editor exchange when they are two programs: the plugin a WCLAP module (wasi), the editor a web
//! page (Emscripten). Parameters and state travel without the port's help, everything else is here.
//!
//! * [`export_plugin!`]: for a plugin that brings its own CLAP. NIH-plug's use the crate `wclap_nih`, which has this one in it.
//! * [`module`]: the plugin's side.
//! * [`page`]: the editor's side.
//! * [`files`]: the user's files in both.

pub mod files;
#[cfg(target_os = "wasi")]
pub mod module;
#[cfg(target_os = "emscripten")]
pub mod page;

/// Types of the port's own messages start here, see `modules/wclap_juce/protocol.h`.
pub const FIRST_PLUGIN_TYPE: u8 = 64;

/// For NIH-plug: persisted fields the editor has changed, as JSON (`{"name": "serialized value"}`). Page to module.
pub const FIELDS: u8 = 48;
/// A file of the user, see [`files::FileSync`]. Both ways.
#[allow(dead_code)]
pub(crate) const FILE: u8 = 49;

/// Reads little-endian values from a message. `None` when it is too short.
pub struct Reader<'a>(pub &'a [u8]);

impl<'a> Reader<'a> {
    pub fn bytes(&mut self, count: usize) -> Option<&'a [u8]> {
        if count > self.0.len() {
            return None;
        }
        let (head, tail) = self.0.split_at(count);
        self.0 = tail;
        Some(head)
    }

    pub fn u8(&mut self) -> Option<u8> {
        self.bytes(1).map(|b| b[0])
    }

    pub fn u32(&mut self) -> Option<u32> {
        self.bytes(4).map(|b| u32::from_le_bytes(b.try_into().unwrap()))
    }

    pub fn f32(&mut self) -> Option<f32> {
        self.bytes(4).map(|b| f32::from_le_bytes(b.try_into().unwrap()))
    }

    /// Fills `out`, or changes nothing.
    pub fn f32s(&mut self, out: &mut [f32]) -> Option<()> {
        let bytes = self.bytes(out.len().checked_mul(4)?)?;
        for (value, bytes) in out.iter_mut().zip(bytes.chunks_exact(4)) {
            *value = f32::from_le_bytes(bytes.try_into().unwrap());
        }
        Some(())
    }
}

/// Builds a message of little-endian values.
#[derive(Default)]
pub struct Writer(pub Vec<u8>);

impl Writer {
    pub fn u8(&mut self, value: u8) -> &mut Self {
        self.0.push(value);
        self
    }

    pub fn u32(&mut self, value: u32) -> &mut Self {
        self.0.extend_from_slice(&value.to_le_bytes());
        self
    }

    pub fn f32(&mut self, value: f32) -> &mut Self {
        self.0.extend_from_slice(&value.to_le_bytes());
        self
    }

    pub fn f32s(&mut self, values: &[f32]) -> &mut Self {
        self.0.reserve(values.len() * 4);
        for value in values {
            self.f32(*value);
        }
        self
    }
}

/// Gives circuit-forge the plugin's `clap_plugin_entry`, a static or constant. It takes the place of the exported `clap_entry`, which
/// a WCLAP's module has already, from the kit.
///
/// The second argument is a function that says what the module does for the page, `fn(*const c_void) -> module::PageSetup`. It gets
/// the `clap_plugin`. Without it the plugin has no editor.
#[macro_export]
macro_rules! export_plugin {
    ($entry:expr) => {
        $crate::export_plugin!(@entry $entry);

        #[cfg(target_os = "wasi")]
        #[no_mangle]
        extern "C" fn wclap_rust_page_new(_plugin: *const ::std::ffi::c_void) -> *mut $crate::module::PluginPage {
            ::std::ptr::null_mut()
        }
    };
    ($entry:expr, $setup:expr) => {
        $crate::export_plugin!(@entry $entry);

        #[cfg(target_os = "wasi")]
        #[no_mangle]
        extern "C" fn wclap_rust_page_new(plugin: *const ::std::ffi::c_void) -> *mut $crate::module::PluginPage {
            $crate::module::PluginPage::create($setup(plugin))
        }
    };
    (@entry $entry:expr) => {
        #[no_mangle]
        extern "C" fn wclap_rust_clap_entry() -> *const ::std::ffi::c_void {
            &$entry as *const _ as *const ::std::ffi::c_void
        }
    };
}
