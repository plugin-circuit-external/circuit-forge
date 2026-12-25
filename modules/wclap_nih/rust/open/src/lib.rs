use std::ffi::OsStr;
use std::io::Result;

/// Web links only: a page has no other programs. A host's webview may ignore it.
pub fn that(path: impl AsRef<OsStr>) -> Result<()> {
    match path.as_ref().to_str() {
        Some(link) if link.starts_with("https://") || link.starts_with("http://") => {
            wclap_nih::page::open_link(link);
            Ok(())
        }
        _ => Err(std::io::ErrorKind::Unsupported.into()),
    }
}
