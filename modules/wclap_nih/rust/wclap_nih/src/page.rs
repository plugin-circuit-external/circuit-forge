//! The editor's side: a program in a web page with one thread, which must never wait. `editor.cpp` and `webclap-nih.js`
//! run it.

use std::cell::RefCell;

pub use wclap_page::page::*;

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
                send(wclap_page::FIELDS, fields.to_string().as_bytes());
            }
            *known.borrow_mut() = fields;
        }
    });
}
