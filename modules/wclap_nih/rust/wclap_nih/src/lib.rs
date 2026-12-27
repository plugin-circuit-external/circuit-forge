//! What a NIH-plug plugin and its editor exchange when they are two programs: the plugin a WCLAP module (wasi), the editor
//! a web page (Emscripten). Parameters and state travel without the port's help, everything else is here.
//!
//! * [`module`]: the plugin's side. [`module::create_page_editor()`] takes the place of the editor.
//! * [`page`]: the editor's side.
//! * [`files`]: the user's files in both.
//!
//! All but what knows NIH-plug is in the crate `wclap_page`.

pub use wclap_page::{files, Reader, Writer, FIRST_PLUGIN_TYPE};

#[cfg(target_os = "wasi")]
pub mod module;
#[cfg(target_os = "emscripten")]
pub mod page;
