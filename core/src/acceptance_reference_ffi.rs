//! C ABI of the acceptance reference (spec 014, IR-7.04, RNF-3).
//!
//! The Lab reads, edits and writes a reference through an opaque handle; the
//! installed C++ API (`ayther/engine/acceptance.hpp`) wraps it in a value
//! type. Strings returned by the accessors stay valid until the handle is
//! changed or freed.

use std::ffi::{CStr, CString, c_char};
use std::path::PathBuf;

use crate::acceptance_reference::{
    AcceptanceReference, AcceptedDiscrepancy, DiscrepancyKind, DoubtfulRange, ReferenceElement,
    ReferenceError, read_acceptance_reference, write_acceptance_reference,
};

/// Kind of an accepted discrepancy: missing.
pub const AYTHER_ACCEPTANCE_MISSING: u32 = 0;
/// Kind of an accepted discrepancy: extra.
pub const AYTHER_ACCEPTANCE_EXTRA: u32 = 1;

#[derive(Default)]
struct Strings {
    take_id: CString,
    take: CString,
    provider: CString,
    names: Vec<CString>,
    notes: Vec<CString>,
    reasons: Vec<CString>,
    error_code: Option<CString>,
    error_message: Option<CString>,
}

/// Opaque acceptance reference with its last error.
pub struct AytherAcceptanceReference {
    inner: AcceptanceReference,
    error: Option<ReferenceError>,
    strings: Strings,
}

fn c(s: &str) -> CString {
    CString::new(s.replace('\0', "")).unwrap_or_default()
}

impl AytherAcceptanceReference {
    fn new(inner: AcceptanceReference, error: Option<ReferenceError>) -> Box<Self> {
        let mut h = Box::new(Self {
            inner,
            error,
            strings: Strings::default(),
        });
        h.refresh();
        h
    }

    fn refresh(&mut self) {
        let r = &self.inner;
        self.strings = Strings {
            take_id: c(&r.take_id),
            take: c(&r.take),
            provider: c(&r.provider),
            names: r.elements.iter().map(|e| c(&e.name)).collect(),
            notes: r.doubtful.iter().map(|d| c(&d.note)).collect(),
            reasons: r.accepted.iter().map(|a| c(&a.reason)).collect(),
            error_code: self.error.as_ref().map(|e| c(e.code)),
            error_message: self.error.as_ref().map(|e| c(&e.message)),
        };
    }
}

/// # Safety
/// `s` is null or a NUL-terminated string.
unsafe fn arg(s: *const c_char) -> String {
    if s.is_null() {
        return String::new();
    }
    // SAFETY: the caller passes a NUL-terminated string.
    unsafe { CStr::from_ptr(s) }.to_string_lossy().into_owned()
}

/// # Safety
/// `h` is null or a live handle.
unsafe fn get<'a>(h: *const AytherAcceptanceReference) -> Option<&'a AytherAcceptanceReference> {
    // SAFETY: the caller passes null or a live handle.
    unsafe { h.as_ref() }
}

/// # Safety
/// `h` is null or a live handle not aliased elsewhere.
unsafe fn get_mut<'a>(
    h: *mut AytherAcceptanceReference,
) -> Option<&'a mut AytherAcceptanceReference> {
    // SAFETY: the caller passes null or a live, unaliased handle.
    unsafe { h.as_mut() }
}

fn ptr(s: &CString) -> *const c_char {
    s.as_ptr()
}

/// New empty reference (format 1, provider `tessera`).
#[unsafe(no_mangle)]
pub extern "C" fn ayther_acceptance_new() -> *mut AytherAcceptanceReference {
    Box::into_raw(AytherAcceptanceReference::new(
        AcceptanceReference::default(),
        None,
    ))
}

/// Reads and validates the reference at `path` (UTF-8). Never returns NULL:
/// on failure the handle is empty and `ayther_acceptance_error_code` names
/// the cause.
///
/// # Safety
/// `path` is null or a NUL-terminated UTF-8 string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_read(
    path: *const c_char,
) -> *mut AytherAcceptanceReference {
    // SAFETY: forwarded caller contract.
    let path = PathBuf::from(unsafe { arg(path) });
    let h = match read_acceptance_reference(&path) {
        Ok(r) => AytherAcceptanceReference::new(r, None),
        Err(e) => AytherAcceptanceReference::new(AcceptanceReference::default(), Some(e)),
    };
    Box::into_raw(h)
}

/// Validates the reference and writes it atomically to `path` (RNF-9).
/// Returns false and records the error on the handle on failure.
///
/// # Safety
/// `h` is null or a live handle; `path` is null or NUL-terminated UTF-8.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_write(
    h: *mut AytherAcceptanceReference,
    path: *const c_char,
) -> bool {
    // SAFETY: forwarded caller contract.
    let (Some(h), path) = (unsafe { get_mut(h) }, unsafe { arg(path) }) else {
        return false;
    };
    h.error = write_acceptance_reference(&PathBuf::from(path), &h.inner).err();
    h.refresh();
    h.error.is_none()
}

/// Frees a handle (NULL is ignored).
///
/// # Safety
/// `h` is null or a handle not freed before.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_free(h: *mut AytherAcceptanceReference) {
    if !h.is_null() {
        // SAFETY: the handle came from Box::into_raw and is freed once.
        drop(unsafe { Box::from_raw(h) });
    }
}

/// Code of the last error (`reference.*`), or NULL when there is none.
///
/// # Safety
/// `h` is null or a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_error_code(
    h: *const AytherAcceptanceReference,
) -> *const c_char {
    // SAFETY: forwarded caller contract.
    unsafe { get(h) }
        .and_then(|h| h.strings.error_code.as_ref())
        .map_or(std::ptr::null(), ptr)
}

/// English text of the last error, or NULL when there is none.
///
/// # Safety
/// `h` is null or a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_error_message(
    h: *const AytherAcceptanceReference,
) -> *const c_char {
    // SAFETY: forwarded caller contract.
    unsafe { get(h) }
        .and_then(|h| h.strings.error_message.as_ref())
        .map_or(std::ptr::null(), ptr)
}

/// Take identifier.
///
/// # Safety
/// `h` is null or a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_take_id(
    h: *const AytherAcceptanceReference,
) -> *const c_char {
    // SAFETY: forwarded caller contract.
    unsafe { get(h) }.map_or(std::ptr::null(), |h| ptr(&h.strings.take_id))
}

/// Take name.
///
/// # Safety
/// `h` is null or a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_take(
    h: *const AytherAcceptanceReference,
) -> *const c_char {
    // SAFETY: forwarded caller contract.
    unsafe { get(h) }.map_or(std::ptr::null(), |h| ptr(&h.strings.take))
}

/// Emulation provider (`tessera`).
///
/// # Safety
/// `h` is null or a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_provider(
    h: *const AytherAcceptanceReference,
) -> *const c_char {
    // SAFETY: forwarded caller contract.
    unsafe { get(h) }.map_or(std::ptr::null(), |h| ptr(&h.strings.provider))
}

/// Sets the take identifier and name.
///
/// # Safety
/// `h` is null or a live handle; strings are null or NUL-terminated UTF-8.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_set_take(
    h: *mut AytherAcceptanceReference,
    take_id: *const c_char,
    take: *const c_char,
) {
    // SAFETY: forwarded caller contract.
    if let Some(h) = unsafe { get_mut(h) } {
        // SAFETY: forwarded caller contract.
        h.inner.take_id = unsafe { arg(take_id) };
        // SAFETY: forwarded caller contract.
        h.inner.take = unsafe { arg(take) };
        h.refresh();
    }
}

/// Number of corpus elements.
///
/// # Safety
/// `h` is null or a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_element_count(
    h: *const AytherAcceptanceReference,
) -> u32 {
    // SAFETY: forwarded caller contract.
    unsafe { get(h) }.map_or(0, |h| h.inner.elements.len() as u32)
}

/// Element `i`: writes its id and interval count; false when out of range.
///
/// # Safety
/// `h` is null or a live handle; out pointers are null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_element(
    h: *const AytherAcceptanceReference,
    i: u32,
    id: *mut u64,
    interval_count: *mut u32,
) -> bool {
    // SAFETY: forwarded caller contract.
    let Some(e) = unsafe { get(h) }.and_then(|h| h.inner.elements.get(i as usize)) else {
        return false;
    };
    // SAFETY: out pointers are null or writable.
    unsafe {
        if let Some(p) = id.as_mut() {
            *p = e.id;
        }
        if let Some(p) = interval_count.as_mut() {
            *p = e.intervals.len() as u32;
        }
    }
    true
}

/// Name of element `i`, or NULL when out of range.
///
/// # Safety
/// `h` is null or a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_element_name(
    h: *const AytherAcceptanceReference,
    i: u32,
) -> *const c_char {
    // SAFETY: forwarded caller contract.
    unsafe { get(h) }
        .and_then(|h| h.strings.names.get(i as usize))
        .map_or(std::ptr::null(), ptr)
}

/// Interval `k` of element `i`; false when out of range.
///
/// # Safety
/// `h` is null or a live handle; out pointers are null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_element_interval(
    h: *const AytherAcceptanceReference,
    i: u32,
    k: u32,
    first: *mut u32,
    last: *mut u32,
) -> bool {
    // SAFETY: forwarded caller contract.
    let Some(&(a, b)) = unsafe { get(h) }
        .and_then(|h| h.inner.elements.get(i as usize))
        .and_then(|e| e.intervals.get(k as usize))
    else {
        return false;
    };
    // SAFETY: out pointers are null or writable.
    unsafe { write_range(first, last, a, b) };
    true
}

/// # Safety
/// Out pointers are null or writable.
unsafe fn write_range(first: *mut u32, last: *mut u32, a: u32, b: u32) {
    // SAFETY: forwarded caller contract.
    unsafe {
        if let Some(p) = first.as_mut() {
            *p = a;
        }
        if let Some(p) = last.as_mut() {
            *p = b;
        }
    }
}

/// Appends an element to the corpus list and returns its index.
///
/// # Safety
/// `h` is null or a live handle; `name` is null or NUL-terminated UTF-8.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_add_element(
    h: *mut AytherAcceptanceReference,
    id: u64,
    name: *const c_char,
) -> u32 {
    // SAFETY: forwarded caller contract.
    let Some(h) = (unsafe { get_mut(h) }) else {
        return u32::MAX;
    };
    h.inner.elements.push(ReferenceElement {
        id,
        // SAFETY: forwarded caller contract.
        name: unsafe { arg(name) },
        intervals: Vec::new(),
    });
    h.refresh();
    (h.inner.elements.len() - 1) as u32
}

/// Appends an interval to element `i`; false when `i` is out of range.
/// Inverted intervals are kept and rejected by `ayther_acceptance_write`.
///
/// # Safety
/// `h` is null or a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_add_interval(
    h: *mut AytherAcceptanceReference,
    i: u32,
    first: u32,
    last: u32,
) -> bool {
    // SAFETY: forwarded caller contract.
    let Some(e) = unsafe { get_mut(h) }.and_then(|h| h.inner.elements.get_mut(i as usize)) else {
        return false;
    };
    e.intervals.push((first, last));
    true
}

/// Number of doubtful ranges.
///
/// # Safety
/// `h` is null or a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_doubtful_count(
    h: *const AytherAcceptanceReference,
) -> u32 {
    // SAFETY: forwarded caller contract.
    unsafe { get(h) }.map_or(0, |h| h.inner.doubtful.len() as u32)
}

/// Doubtful range `i`; false when out of range.
///
/// # Safety
/// `h` is null or a live handle; out pointers are null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_doubtful(
    h: *const AytherAcceptanceReference,
    i: u32,
    first: *mut u32,
    last: *mut u32,
) -> bool {
    // SAFETY: forwarded caller contract.
    let Some(d) = unsafe { get(h) }.and_then(|h| h.inner.doubtful.get(i as usize)) else {
        return false;
    };
    // SAFETY: out pointers are null or writable.
    unsafe { write_range(first, last, d.first, d.last) };
    true
}

/// Note of doubtful range `i`, or NULL when out of range.
///
/// # Safety
/// `h` is null or a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_doubtful_note(
    h: *const AytherAcceptanceReference,
    i: u32,
) -> *const c_char {
    // SAFETY: forwarded caller contract.
    unsafe { get(h) }
        .and_then(|h| h.strings.notes.get(i as usize))
        .map_or(std::ptr::null(), ptr)
}

/// Appends a doubtful range.
///
/// # Safety
/// `h` is null or a live handle; `note` is null or NUL-terminated UTF-8.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_add_doubtful(
    h: *mut AytherAcceptanceReference,
    first: u32,
    last: u32,
    note: *const c_char,
) {
    // SAFETY: forwarded caller contract.
    if let Some(h) = unsafe { get_mut(h) } {
        h.inner.doubtful.push(DoubtfulRange {
            first,
            last,
            // SAFETY: forwarded caller contract.
            note: unsafe { arg(note) },
        });
        h.refresh();
    }
}

/// Number of accepted discrepancies.
///
/// # Safety
/// `h` is null or a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_accepted_count(
    h: *const AytherAcceptanceReference,
) -> u32 {
    // SAFETY: forwarded caller contract.
    unsafe { get(h) }.map_or(0, |h| h.inner.accepted.len() as u32)
}

/// Accepted discrepancy `i` (kind: `AYTHER_ACCEPTANCE_MISSING` or
/// `AYTHER_ACCEPTANCE_EXTRA`); false when out of range.
///
/// # Safety
/// `h` is null or a live handle; out pointers are null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_accepted(
    h: *const AytherAcceptanceReference,
    i: u32,
    element: *mut u64,
    first: *mut u32,
    last: *mut u32,
    kind: *mut u32,
) -> bool {
    // SAFETY: forwarded caller contract.
    let Some(a) = unsafe { get(h) }.and_then(|h| h.inner.accepted.get(i as usize)) else {
        return false;
    };
    // SAFETY: out pointers are null or writable.
    unsafe {
        write_range(first, last, a.first, a.last);
        if let Some(p) = element.as_mut() {
            *p = a.element;
        }
        if let Some(p) = kind.as_mut() {
            *p = match a.kind {
                DiscrepancyKind::Missing => AYTHER_ACCEPTANCE_MISSING,
                DiscrepancyKind::Extra => AYTHER_ACCEPTANCE_EXTRA,
            };
        }
    }
    true
}

/// Reason of accepted discrepancy `i`, or NULL when out of range.
///
/// # Safety
/// `h` is null or a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_accepted_reason(
    h: *const AytherAcceptanceReference,
    i: u32,
) -> *const c_char {
    // SAFETY: forwarded caller contract.
    unsafe { get(h) }
        .and_then(|h| h.strings.reasons.get(i as usize))
        .map_or(std::ptr::null(), ptr)
}

/// Appends an accepted discrepancy; false when `kind` is unknown.
///
/// # Safety
/// `h` is null or a live handle; `reason` is null or NUL-terminated UTF-8.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ayther_acceptance_add_accepted(
    h: *mut AytherAcceptanceReference,
    element: u64,
    first: u32,
    last: u32,
    kind: u32,
    reason: *const c_char,
) -> bool {
    let kind = match kind {
        AYTHER_ACCEPTANCE_MISSING => DiscrepancyKind::Missing,
        AYTHER_ACCEPTANCE_EXTRA => DiscrepancyKind::Extra,
        _ => return false,
    };
    // SAFETY: forwarded caller contract.
    let Some(h) = (unsafe { get_mut(h) }) else {
        return false;
    };
    h.inner.accepted.push(AcceptedDiscrepancy {
        element,
        first,
        last,
        kind,
        // SAFETY: forwarded caller contract.
        reason: unsafe { arg(reason) },
    });
    h.refresh();
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    fn s(p: *const c_char) -> String {
        // SAFETY: test pointers come from live handles.
        unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned()
    }

    #[test]
    fn ir704_ffi_round_trip() {
        let dir = tempfile::tempdir().unwrap();
        let path = c(dir.path().join("r.toml").to_str().unwrap());
        // SAFETY: handles are created and freed here.
        unsafe {
            let h = ayther_acceptance_new();
            ayther_acceptance_set_take(h, c"synthetic".as_ptr(), c"Synthetic".as_ptr());
            let e = ayther_acceptance_add_element(h, 1001, c"Explosión 11".as_ptr());
            assert!(ayther_acceptance_add_interval(h, e, 0, 2));
            ayther_acceptance_add_doubtful(h, 2, 2, c"edge".as_ptr());
            assert!(ayther_acceptance_add_accepted(
                h,
                1001,
                1,
                1,
                AYTHER_ACCEPTANCE_MISSING,
                c"DMA".as_ptr()
            ));
            assert!(!ayther_acceptance_add_accepted(
                h,
                1001,
                1,
                1,
                7,
                c"x".as_ptr()
            ));
            assert!(
                ayther_acceptance_write(h, path.as_ptr()),
                "{}",
                s(ayther_acceptance_error_message(h))
            );
            ayther_acceptance_free(h);

            let r = ayther_acceptance_read(path.as_ptr());
            assert!(ayther_acceptance_error_code(r).is_null());
            assert_eq!(s(ayther_acceptance_take_id(r)), "synthetic");
            assert_eq!(s(ayther_acceptance_provider(r)), "tessera");
            assert_eq!(ayther_acceptance_element_count(r), 1);
            let (mut id, mut n, mut a, mut b, mut kind) = (0u64, 0u32, 0u32, 0u32, 9u32);
            assert!(ayther_acceptance_element(r, 0, &mut id, &mut n));
            assert_eq!((id, n), (1001, 1));
            assert_eq!(s(ayther_acceptance_element_name(r, 0)), "Explosión 11");
            assert!(ayther_acceptance_element_interval(r, 0, 0, &mut a, &mut b));
            assert_eq!((a, b), (0, 2));
            assert!(ayther_acceptance_doubtful(r, 0, &mut a, &mut b));
            assert_eq!(s(ayther_acceptance_doubtful_note(r, 0)), "edge");
            assert!(ayther_acceptance_accepted(
                r, 0, &mut id, &mut a, &mut b, &mut kind
            ));
            assert_eq!((id, a, b, kind), (1001, 1, 1, AYTHER_ACCEPTANCE_MISSING));
            assert_eq!(s(ayther_acceptance_accepted_reason(r, 0)), "DMA");
            assert!(!ayther_acceptance_element(r, 5, &mut id, &mut n));
            // An inverted interval is refused on write and the file stays.
            assert!(ayther_acceptance_add_interval(r, 0, 9, 3));
            assert!(!ayther_acceptance_write(r, path.as_ptr()));
            assert_eq!(
                s(ayther_acceptance_error_code(r)),
                "reference.interval_inverted"
            );
            ayther_acceptance_free(r);

            let missing = c(dir.path().join("none.toml").to_str().unwrap());
            let m = ayther_acceptance_read(missing.as_ptr());
            assert_eq!(s(ayther_acceptance_error_code(m)), "reference.io");
            ayther_acceptance_free(m);
            ayther_acceptance_free(std::ptr::null_mut());
        }
    }
}
