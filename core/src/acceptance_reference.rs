//! Acceptance reference of a recognition corpus take (spec 014, RF-19, DT-8).
//!
//! One TOML file per take, `<project>/acceptance/<take_id>.toml`. The Engine
//! owns the format; the Lab edits it and `recognition_accept` reads it
//! (RNF-3). Format 1:
//!
//! ```toml
//! format = 1
//! take_id = "ax-gameplay"
//! take = "Gameplay, stage 1"
//! provider = "tessera"            # R-21: the corpus runs on Tessera
//!
//! [[elements]]                    # the closed corpus list (R-1)
//! id = "0x00000000000E0911"
//! name = "Explosion 11"
//! intervals = [[24700, 24745]]    # take frames, both inclusive, one per appearance
//!
//! [[doubtful]]                    # excluded from the comparison (R-20)
//! first = 24700
//! last = 24700
//! note = "edge of the appearance"
//!
//! [[accepted]]                    # confirmed discrepancies (RF-19.4)
//! element = "0x00000000000E0911"
//! first = 24701
//! last = 24701
//! kind = "missing"                # or "extra"
//! reason = "frame in the middle of a DMA update"
//!
//! [end]                           # always last: detects a truncated file
//! elements = 1
//! doubtful = 1
//! accepted = 1
//! ```
//!
//! Reading validates the whole file (RF-19.2, RNF-5) and writing is atomic:
//! temporary file, flushed to disk, then renamed over the target, so a
//! failure leaves the previous version intact (RNF-9).

use std::fmt::Write as _;
use std::io::Write as _;
use std::path::{Path, PathBuf};

/// The only format this Engine reads and writes.
pub const ACCEPTANCE_FORMAT: i64 = 1;
/// The provider every corpus take runs on (R-21).
pub const ACCEPTANCE_PROVIDER: &str = "tessera";

/// A discrepancy kind (RF-19.3).
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub enum DiscrepancyKind {
    /// The reference marks the element visible and it was not recognized.
    Missing,
    /// The element was recognized outside its reference intervals.
    Extra,
}

impl DiscrepancyKind {
    /// The name used in the file and in reports.
    pub fn as_str(self) -> &'static str {
        match self {
            DiscrepancyKind::Missing => "missing",
            DiscrepancyKind::Extra => "extra",
        }
    }
    fn parse(s: &str) -> Option<Self> {
        match s {
            "missing" => Some(DiscrepancyKind::Missing),
            "extra" => Some(DiscrepancyKind::Extra),
            _ => None,
        }
    }
}

/// An element of the corpus list with its visible intervals.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ReferenceElement {
    /// Pack element id.
    pub id: u64,
    /// Name the author fixed it by (R-1).
    pub name: String,
    /// `(first, last)` take frames, both inclusive.
    pub intervals: Vec<(u32, u32)>,
}

/// Frames excluded from the comparison (R-20).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DoubtfulRange {
    /// First frame, inclusive.
    pub first: u32,
    /// Last frame, inclusive.
    pub last: u32,
    /// Why they are doubtful.
    pub note: String,
}

/// A confirmed discrepancy with its reason (RF-19.4).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AcceptedDiscrepancy {
    /// Element id; it must be in the corpus list.
    pub element: u64,
    /// First frame, inclusive.
    pub first: u32,
    /// Last frame, inclusive.
    pub last: u32,
    /// Which discrepancy is accepted.
    pub kind: DiscrepancyKind,
    /// Why it is accepted; never empty.
    pub reason: String,
}

/// The acceptance reference of one take.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AcceptanceReference {
    /// Take identifier.
    pub take_id: String,
    /// Take name.
    pub take: String,
    /// Emulation provider; always [`ACCEPTANCE_PROVIDER`].
    pub provider: String,
    /// The corpus list.
    pub elements: Vec<ReferenceElement>,
    /// Doubtful frames.
    pub doubtful: Vec<DoubtfulRange>,
    /// Accepted discrepancies.
    pub accepted: Vec<AcceptedDiscrepancy>,
}

impl Default for AcceptanceReference {
    fn default() -> Self {
        Self {
            take_id: String::new(),
            take: String::new(),
            provider: ACCEPTANCE_PROVIDER.to_string(),
            elements: Vec::new(),
            doubtful: Vec::new(),
            accepted: Vec::new(),
        }
    }
}

/// Why a reference cannot be used.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ReferenceError {
    /// Stable code: `reference.io`, `reference.malformed`,
    /// `reference.format_future`, `reference.truncated`,
    /// `reference.interval_inverted`, `reference.unknown_element`,
    /// `reference.duplicate_element` or `reference.provider`.
    pub code: &'static str,
    /// Technical English text with the offending entry.
    pub message: String,
}

impl ReferenceError {
    fn new(code: &'static str, message: impl Into<String>) -> Self {
        Self {
            code,
            message: message.into(),
        }
    }
}

impl std::fmt::Display for ReferenceError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{}: {}", self.code, self.message)
    }
}

impl std::error::Error for ReferenceError {}

fn malformed(message: impl Into<String>) -> ReferenceError {
    ReferenceError::new("reference.malformed", message)
}

fn parse_id(value: Option<&toml::Value>, what: &str) -> Result<u64, ReferenceError> {
    let s = value
        .and_then(toml::Value::as_str)
        .ok_or_else(|| malformed(format!("{what} has no id string")))?;
    let digits = s
        .trim()
        .strip_prefix("0x")
        .or_else(|| s.trim().strip_prefix("0X"))
        .ok_or_else(|| malformed(format!("{what} id '{s}' is not 0x-hex")))?;
    u64::from_str_radix(digits, 16).map_err(|_| malformed(format!("{what} id '{s}' is not 0x-hex")))
}

fn frame(value: Option<&toml::Value>, what: &str) -> Result<u32, ReferenceError> {
    value
        .and_then(toml::Value::as_integer)
        .and_then(|v| u32::try_from(v).ok())
        .ok_or_else(|| malformed(format!("{what} is not a frame number")))
}

fn text(value: Option<&toml::Value>) -> String {
    value
        .and_then(toml::Value::as_str)
        .unwrap_or_default()
        .to_string()
}

fn range(first: u32, last: u32, what: &str) -> Result<(u32, u32), ReferenceError> {
    if first > last {
        return Err(ReferenceError::new(
            "reference.interval_inverted",
            format!("{what} starts at {first} after its end {last}"),
        ));
    }
    Ok((first, last))
}

fn tables<'a>(doc: &'a toml::Value, key: &str) -> Result<Vec<&'a toml::Value>, ReferenceError> {
    match doc.get(key) {
        None => Ok(Vec::new()),
        Some(toml::Value::Array(a)) if a.iter().all(toml::Value::is_table) => {
            Ok(a.iter().collect())
        }
        Some(_) => Err(malformed(format!("`{key}` is not an array of tables"))),
    }
}

/// Parses and validates a reference (RF-19.2, RNF-5).
pub fn parse_acceptance_reference(source: &str) -> Result<AcceptanceReference, ReferenceError> {
    let doc: toml::Value = toml::from_str(source).map_err(|e| {
        // A file cut in the middle of a line is unreadable TOML: say so.
        ReferenceError::new(
            "reference.truncated",
            format!("the reference is not complete TOML ({})", e.message()),
        )
    })?;
    let format = doc
        .get("format")
        .and_then(toml::Value::as_integer)
        .ok_or_else(|| malformed("the reference has no integer `format`"))?;
    if format > ACCEPTANCE_FORMAT {
        return Err(ReferenceError::new(
            "reference.format_future",
            format!(
                "the reference has format {format}; this Engine reads up to {ACCEPTANCE_FORMAT}"
            ),
        ));
    }
    if format < 1 {
        return Err(malformed(format!("format {format} does not exist")));
    }
    let end = doc
        .get("end")
        .and_then(toml::Value::as_table)
        .ok_or_else(|| {
            ReferenceError::new(
                "reference.truncated",
                "the reference has no closing [end] table",
            )
        })?;

    let mut reference = AcceptanceReference {
        take_id: text(doc.get("take_id")),
        take: text(doc.get("take")),
        provider: text(doc.get("provider")),
        ..AcceptanceReference::default()
    };
    if reference.take_id.is_empty() {
        return Err(malformed("the reference has no `take_id`"));
    }
    if reference.provider != ACCEPTANCE_PROVIDER {
        return Err(ReferenceError::new(
            "reference.provider",
            format!(
                "provider '{}' is not '{ACCEPTANCE_PROVIDER}' (R-21)",
                reference.provider
            ),
        ));
    }

    for (i, t) in tables(&doc, "elements")?.into_iter().enumerate() {
        let what = format!("elements #{}", i + 1);
        let id = parse_id(t.get("id"), &what)?;
        if reference.elements.iter().any(|e| e.id == id) {
            return Err(ReferenceError::new(
                "reference.duplicate_element",
                format!("element 0x{id:016x} is listed twice"),
            ));
        }
        let mut intervals = Vec::new();
        if let Some(list) = t.get("intervals") {
            let list = list
                .as_array()
                .ok_or_else(|| malformed(format!("{what} intervals is not an array")))?;
            for (k, pair) in list.iter().enumerate() {
                let pair = pair.as_array().filter(|p| p.len() == 2).ok_or_else(|| {
                    malformed(format!("{what} interval #{} is not [first, last]", k + 1))
                })?;
                let iw = format!("{what} interval #{}", k + 1);
                intervals.push(range(
                    frame(pair.first(), &iw)?,
                    frame(pair.get(1), &iw)?,
                    &format!("element 0x{id:016x} interval #{}", k + 1),
                )?);
            }
        }
        reference.elements.push(ReferenceElement {
            id,
            name: text(t.get("name")),
            intervals,
        });
    }
    for (i, t) in tables(&doc, "doubtful")?.into_iter().enumerate() {
        let what = format!("doubtful #{}", i + 1);
        let (first, last) = range(
            frame(t.get("first"), &what)?,
            frame(t.get("last"), &what)?,
            &what,
        )?;
        reference.doubtful.push(DoubtfulRange {
            first,
            last,
            note: text(t.get("note")),
        });
    }
    for (i, t) in tables(&doc, "accepted")?.into_iter().enumerate() {
        let what = format!("accepted #{}", i + 1);
        let element = parse_id(t.get("element"), &what)?;
        if !reference.elements.iter().any(|e| e.id == element) {
            return Err(ReferenceError::new(
                "reference.unknown_element",
                format!("{what} names element 0x{element:016x}, which is not in the corpus list"),
            ));
        }
        let (first, last) = range(
            frame(t.get("first"), &what)?,
            frame(t.get("last"), &what)?,
            &what,
        )?;
        let kind = t
            .get("kind")
            .and_then(toml::Value::as_str)
            .and_then(DiscrepancyKind::parse)
            .ok_or_else(|| malformed(format!("{what} kind is not \"missing\" or \"extra\"")))?;
        let reason = text(t.get("reason"));
        if reason.trim().is_empty() {
            return Err(malformed(format!("{what} has no reason (RF-19.4)")));
        }
        reference.accepted.push(AcceptedDiscrepancy {
            element,
            first,
            last,
            kind,
            reason,
        });
    }

    let counted = |key: &str| end.get(key).and_then(toml::Value::as_integer);
    let expected = [
        ("elements", reference.elements.len()),
        ("doubtful", reference.doubtful.len()),
        ("accepted", reference.accepted.len()),
    ];
    for (key, n) in expected {
        if counted(key) != Some(n as i64) {
            return Err(ReferenceError::new(
                "reference.truncated",
                format!(
                    "[end] declares {key} = {:?} and the file holds {n}",
                    counted(key)
                ),
            ));
        }
    }
    Ok(reference)
}

/// Reads and validates the reference at `path`.
pub fn read_acceptance_reference(path: &Path) -> Result<AcceptanceReference, ReferenceError> {
    let bytes = std::fs::read(path).map_err(|e| {
        ReferenceError::new(
            "reference.io",
            format!("cannot read '{}': {e}", path.display()),
        )
    })?;
    let source = String::from_utf8(bytes)
        .map_err(|_| malformed(format!("'{}' is not UTF-8", path.display())))?;
    parse_acceptance_reference(&source)
}

fn quoted(s: &str) -> String {
    toml::Value::String(s.to_string()).to_string()
}

/// Serializes a reference in format 1. The output is stable: the same
/// reference always gives the same bytes.
pub fn format_acceptance_reference(reference: &AcceptanceReference) -> String {
    let mut out = String::new();
    let _ = writeln!(out, "# AYTHER acceptance reference (spec 014, RF-19).");
    let _ = writeln!(out, "format = {ACCEPTANCE_FORMAT}");
    let _ = writeln!(out, "take_id = {}", quoted(&reference.take_id));
    let _ = writeln!(out, "take = {}", quoted(&reference.take));
    let _ = writeln!(out, "provider = {}", quoted(&reference.provider));
    for e in &reference.elements {
        let intervals: Vec<String> = e
            .intervals
            .iter()
            .map(|(a, b)| format!("[{a}, {b}]"))
            .collect();
        let _ = writeln!(
            out,
            "\n[[elements]]\nid = \"0x{:016x}\"\nname = {}\nintervals = [{}]",
            e.id,
            quoted(&e.name),
            intervals.join(", ")
        );
    }
    for d in &reference.doubtful {
        let _ = writeln!(
            out,
            "\n[[doubtful]]\nfirst = {}\nlast = {}\nnote = {}",
            d.first,
            d.last,
            quoted(&d.note)
        );
    }
    for a in &reference.accepted {
        let _ = writeln!(
            out,
            "\n[[accepted]]\nelement = \"0x{:016x}\"\nfirst = {}\nlast = {}\nkind = \"{}\"\nreason = {}",
            a.element,
            a.first,
            a.last,
            a.kind.as_str(),
            quoted(&a.reason)
        );
    }
    let _ = writeln!(
        out,
        "\n[end]\nelements = {}\ndoubtful = {}\naccepted = {}",
        reference.elements.len(),
        reference.doubtful.len(),
        reference.accepted.len()
    );
    out
}

fn temporary_path(path: &Path) -> PathBuf {
    let mut name = path
        .file_name()
        .map(|n| n.to_os_string())
        .unwrap_or_default();
    name.push(format!(".tmp-{}", std::process::id()));
    path.with_file_name(name)
}

/// Writes `bytes` to `path` atomically: a temporary file next to it, flushed
/// to disk, then renamed over `path` (RNF-9). `before_rename` runs between
/// the flush and the rename; a test uses it to simulate a failure there.
fn write_atomic_with(
    path: &Path,
    bytes: &[u8],
    before_rename: impl FnOnce() -> std::io::Result<()>,
) -> std::io::Result<()> {
    let tmp = temporary_path(path);
    let result = (|| {
        let mut file = std::fs::File::create(&tmp)?;
        file.write_all(bytes)?;
        file.sync_all()?;
        drop(file);
        before_rename()?;
        std::fs::rename(&tmp, path)?;
        // The rename itself must reach the disk on POSIX.
        #[cfg(unix)]
        if let Some(dir) = path.parent() {
            std::fs::File::open(if dir.as_os_str().is_empty() {
                Path::new(".")
            } else {
                dir
            })?
            .sync_all()?;
        }
        Ok(())
    })();
    if result.is_err() {
        let _ = std::fs::remove_file(&tmp);
    }
    result
}

/// Validates `reference` and writes it to `path` atomically (RF-19.2).
pub fn write_acceptance_reference(
    path: &Path,
    reference: &AcceptanceReference,
) -> Result<(), ReferenceError> {
    let text = format_acceptance_reference(reference);
    // Never write what could not be read back.
    parse_acceptance_reference(&text)?;
    write_atomic_with(path, text.as_bytes(), || Ok(())).map_err(|e| {
        ReferenceError::new(
            "reference.io",
            format!("cannot write '{}': {e}", path.display()),
        )
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    const F14_VALID: &str = include_str!("../../tests/support/acceptance/f14_valid.toml");
    const F14_DOUBTFUL: &str = include_str!("../../tests/support/acceptance/f14_doubtful.toml");
    const F14_ACCEPTED: &str = include_str!("../../tests/support/acceptance/f14_accepted.toml");
    const F14_TRUNCATED: &str = include_str!("../../tests/support/acceptance/f14_truncated.toml");
    const F14_FUTURE: &str = include_str!("../../tests/support/acceptance/f14_future.toml");
    const F14_INVERTED: &str = include_str!("../../tests/support/acceptance/f14_inverted.toml");
    const F14_UNKNOWN: &str =
        include_str!("../../tests/support/acceptance/f14_unknown_element.toml");

    // -- IR-7.01 ------------------------------------------------------------

    #[test]
    fn ir701_valid_f14_references_read() {
        let r = parse_acceptance_reference(F14_VALID).expect("F-14 valid");
        assert_eq!(r.take_id, "synthetic");
        assert_eq!(r.provider, "tessera");
        assert_eq!(r.elements.len(), 3);
        assert_eq!(r.elements[0].id, 1001);
        assert_eq!(r.elements[0].name, "Synthetic 1001");
        assert_eq!(r.elements[0].intervals, vec![(0, 0)]);
        let d = parse_acceptance_reference(F14_DOUBTFUL).expect("F-14 with doubtful frames");
        assert_eq!(d.doubtful.len(), 1);
        assert_eq!((d.doubtful[0].first, d.doubtful[0].last), (2, 2));
        let a = parse_acceptance_reference(F14_ACCEPTED).expect("F-14 with accepted");
        assert_eq!(a.accepted.len(), 1);
        assert_eq!(a.accepted[0].kind, DiscrepancyKind::Missing);
        assert!(!a.accepted[0].reason.is_empty());
    }

    #[test]
    fn ir701_format_round_trip_is_stable() {
        for source in [F14_VALID, F14_DOUBTFUL, F14_ACCEPTED] {
            let r = parse_acceptance_reference(source).unwrap();
            let text = format_acceptance_reference(&r);
            let again = parse_acceptance_reference(&text).unwrap();
            assert_eq!(r, again);
            assert_eq!(text, format_acceptance_reference(&again));
        }
        // Names with quotes and accents survive.
        let mut r = parse_acceptance_reference(F14_VALID).unwrap();
        r.elements[0].name = "Explosión \"11\"".to_string();
        let again = parse_acceptance_reference(&format_acceptance_reference(&r)).unwrap();
        assert_eq!(again.elements[0].name, "Explosión \"11\"");
    }

    // -- IR-7.02 ------------------------------------------------------------

    fn code(source: &str) -> &'static str {
        parse_acceptance_reference(source).unwrap_err().code
    }

    #[test]
    fn ir702_invalid_f14_cases() {
        assert_eq!(code(F14_FUTURE), "reference.format_future");
        assert_eq!(code(F14_TRUNCATED), "reference.truncated");
        assert_eq!(code(F14_INVERTED), "reference.interval_inverted");
        assert_eq!(code(F14_UNKNOWN), "reference.unknown_element");
    }

    #[test]
    fn ir702_every_truncation_of_a_valid_file_is_detected() {
        let text = format_acceptance_reference(&parse_acceptance_reference(F14_ACCEPTED).unwrap());
        // Dropping only the final newline loses nothing; every other cut must fail.
        for cut in 0..text.trim_end().len() {
            if !text.is_char_boundary(cut) {
                continue;
            }
            assert!(
                parse_acceptance_reference(&text[..cut]).is_err(),
                "a file cut at byte {cut} of {} was accepted",
                text.len()
            );
        }
    }

    #[test]
    fn ir702_other_invalid_entries() {
        let dup = F14_VALID.replace("0x00000000000003ea", "0x00000000000003e9");
        assert_eq!(code(&dup), "reference.duplicate_element");
        let provider = F14_VALID.replace("provider = \"tessera\"", "provider = \"libretro\"");
        assert_eq!(code(&provider), "reference.provider");
        let no_reason = F14_ACCEPTED.replace("reason = \"frame mid DMA update\"", "reason = \"\"");
        assert_eq!(code(&no_reason), "reference.malformed");
    }

    // -- IR-7.03 (T-20) -----------------------------------------------------

    #[test]
    fn ir703_atomic_write_keeps_previous_on_failure() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("synthetic.toml");
        let first = parse_acceptance_reference(F14_VALID).unwrap();
        write_acceptance_reference(&path, &first).unwrap();
        let before = std::fs::read(&path).unwrap();

        let second = parse_acceptance_reference(F14_ACCEPTED).unwrap();
        let text = format_acceptance_reference(&second);
        let failed = write_atomic_with(&path, text.as_bytes(), || {
            Err(std::io::Error::other("simulated failure before the rename"))
        });
        assert!(failed.is_err());
        assert_eq!(
            std::fs::read(&path).unwrap(),
            before,
            "the previous version is intact"
        );
        let leftovers: Vec<_> = std::fs::read_dir(dir.path())
            .unwrap()
            .map(|e| e.unwrap().file_name())
            .collect();
        assert_eq!(
            leftovers.len(),
            1,
            "no temporary file stays behind: {leftovers:?}"
        );

        write_acceptance_reference(&path, &second).unwrap();
        assert_eq!(read_acceptance_reference(&path).unwrap(), second);
    }

    #[test]
    fn ir703_invalid_reference_is_never_written() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("bad.toml");
        let mut r = parse_acceptance_reference(F14_VALID).unwrap();
        r.elements[0].intervals = vec![(5, 1)];
        let e = write_acceptance_reference(&path, &r).unwrap_err();
        assert_eq!(e.code, "reference.interval_inverted");
        assert!(!path.exists());
    }
}
