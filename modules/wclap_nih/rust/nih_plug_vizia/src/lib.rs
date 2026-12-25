//! `nih_plug_vizia` for a WebCLAP: the real one in the page, and in the module only what a plugin without a window needs.

#[cfg(target_os = "emscripten")]
pub use nih_plug_vizia::*;

#[cfg(target_os = "wasi")]
mod module;
#[cfg(target_os = "wasi")]
pub use module::*;
