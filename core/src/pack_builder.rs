//! In-process builder and signer for `.ay` packs.
//!
//! [`PackBuilder`] assembles entries, generates the integrity index, preserves
//! streamable entries, and optionally signs the canonical pack contents.

// ---------------------------------------------------------------------------
// pack_builder.rs — assemble + sign a `.ay` pack in-process.
//
// The `ay_pack` CLI builds packs from the command line; this module does the
// same job from inside the engine so the Ayther Lab's **Deliver** workspace can
// produce a signed pack with one click (R8). A `.ay` is a ZIP containing:
//
//   manifest.toml              — pack identity (name, version, game_id, regions)
//   sprite_substitutions.toml  — hash → asset map (and tiles/audio likewise)
//   <assets…>                  — the referenced HD PNG/WAV files
//   integrity.toml             — per-entry SHA-256 + size
//   signature.bin              — ED25519 over the integrity.toml bytes (on sign)
//
//  the signature covers integrity.toml — which enumerates and hashes
// every other entry — instead of a whole-content hash. That is what lets
// `AyArchive` open the pack lazily and verify each asset on read, without
// ever having the pack resident. The dev seed below is the RFC-8032 test
// vector and is intentionally NOT secret — Hub distribution re-signs with a
// privately-held key via `ay_pack sign`.
// ---------------------------------------------------------------------------

use std::collections::HashMap;
use std::io::Write;
use std::path::Path;

use ed25519_dalek::{Signer, SigningKey};
use sha2::{Digest, Sha256};
use zip::{CompressionMethod, ZipWriter, write::SimpleFileOptions};

use crate::archive_vfs::{INTEGRITY_PATH, SIGNATURE_PATH, is_stored_entry, stream_chunk_size};
use crate::pack_security::{
    EntryMetadata, MAX_ENTRY_BYTES, MAX_ENTRY_COUNT, MAX_TOTAL_UNCOMPRESSED_BYTES,
    normalize_logical_path, validate_archive_metadata, validate_archive_size,
};
use crate::pack_trust::{DEVELOPMENT_KEY_ID, SignatureEnvelope};

// Dev signing seed — must match ay_pack's DEV_SIGNING_SEED and yield
// archive_vfs::DEV_PUBLIC_KEY. RFC 8032 test vector. Not secret.
const DEV_SIGNING_SEED: [u8; 32] = [
    0x4c, 0xcd, 0x08, 0x9b, 0x28, 0xff, 0x96, 0xda, 0x9d, 0xb6, 0xc3, 0x46, 0xec, 0x11, 0x4e, 0x0f,
    0x5b, 0x8a, 0x31, 0x9f, 0x35, 0xab, 0xa6, 0x24, 0xda, 0x8c, 0xf6, 0xed, 0x4d, 0x0b, 0xd6, 0xd9,
];

/// Emulator that produced a pack's content (`manifest.toml → [emulator]`).
///
/// Informational: no reader rejects a pack because of it.
#[derive(Debug, Clone, Copy)]
pub struct EmulatorProvenance<'a> {
    /// `gpgx` or `tessera`; printable ASCII, at most 32 bytes.
    pub id: &'a str,
    /// Build id of the core; printable ASCII, at most 64 bytes.
    pub version: &'a str,
    /// Determinism contract number of that emulator.
    pub determinism_contract: u32,
}

fn printable_ascii(text: &str, limit: usize) -> bool {
    text.len() <= limit && text.bytes().all(|b| (0x20..=0x7E).contains(&b))
}

/// Returns `manifest` with `[emulator]` and `[identity]` written (or replaced).
///
/// The result is re-serialised, so comments and key order of the input are not
/// preserved; every value is. `identity_contract` is the identity contract the
/// pack was baked under (`archive_vfs::IDENTITY_CONTRACT` for this build).
pub fn stamp_manifest_provenance(
    manifest: &str,
    emulator: &EmulatorProvenance<'_>,
    identity_contract: u32,
) -> Result<String, String> {
    if !printable_ascii(emulator.id, 32) {
        return Err("emulator id must be printable ASCII, at most 32 bytes".into());
    }
    if !printable_ascii(emulator.version, 64) {
        return Err("emulator version must be printable ASCII, at most 64 bytes".into());
    }
    let mut table: toml::Table =
        toml::from_str(manifest).map_err(|e| format!("manifest.toml is not valid TOML: {e}"))?;
    let mut emu = toml::Table::new();
    emu.insert("id".into(), emulator.id.into());
    emu.insert("version".into(), emulator.version.into());
    emu.insert(
        "determinism_contract".into(),
        i64::from(emulator.determinism_contract).into(),
    );
    table.insert("emulator".into(), emu.into());
    let mut identity = toml::Table::new();
    identity.insert("contract".into(), i64::from(identity_contract).into());
    table.insert("identity".into(), identity.into());
    toml::to_string(&table).map_err(|e| format!("cannot serialise manifest.toml: {e}"))
}

/// Builds a deterministic `.ay` pack from staged entries.
///
/// Assets are named by content hash rather than extension, so the caller may
/// explicitly mark entries that must remain uncompressed for ranged streaming.
/// Streamability is selected when an entry is staged, while its source extension
/// is still known, rather than inferred from the content-derived destination name.
#[derive(Default)]
pub struct PackBuilder {
    files: HashMap<String, Vec<u8>>,
    /// Entradas a guardar SIN comprimir (= direccionables por rango).
    stored: std::collections::HashSet<String>,
}

impl PackBuilder {
    /// Creates an empty pack builder.
    pub fn new() -> Self {
        Self::default()
    }

    /// Number of entries staged (excludes the not-yet-added signature).
    pub fn file_count(&self) -> usize {
        self.files.len()
    }

    /// Stage an entry from raw bytes. Paths are normalised to forward slashes;
    /// `signature.bin` and `integrity.toml` are rejected (produced by `finish`).
    /// Streamability is inferred from the normalized path. Use
    /// [`Self::add_bytes_stored`] to select it explicitly.
    pub fn add_bytes(&mut self, path: &str, data: Vec<u8>) -> bool {
        let Ok(normalized) = normalize_logical_path(path) else {
            return false;
        };
        let stored = is_stored_entry(&normalized);
        self.add_bytes_stored(&normalized, data, stored)
    }

    /// Stages an entry and explicitly selects whether it is stored uncompressed.
    ///
    /// A stored entry is addressable by range and receives per-chunk hashes in
    /// the integrity index.
    pub fn add_bytes_stored(&mut self, path: &str, data: Vec<u8>, stored: bool) -> bool {
        let Ok(p) = normalize_logical_path(path) else {
            return false;
        };
        if p == SIGNATURE_PATH
            || p == INTEGRITY_PATH
            || self
                .files
                .keys()
                .any(|existing| existing.eq_ignore_ascii_case(&p))
            || self.files.len() >= MAX_ENTRY_COUNT
            || data.len() as u64 > MAX_ENTRY_BYTES
        {
            return false;
        }
        let total = self
            .files
            .values()
            .try_fold(data.len() as u64, |sum, bytes| {
                sum.checked_add(bytes.len() as u64)
            });
        if total.is_none_or(|total| total > MAX_TOTAL_UNCOMPRESSED_BYTES) {
            return false;
        }
        if stored {
            self.stored.insert(p.clone());
        } else {
            self.stored.remove(&p);
        }
        self.files.insert(p, data);
        true
    }

    /// Stage an entry by reading a file from disk into the pack at `path_in_pack`.
    ///
    /// Streamability is inferred from the source path because the content-derived
    /// destination path may no longer retain a file extension.
    pub fn add_file(&mut self, path_in_pack: &str, source: &Path) -> std::io::Result<()> {
        let data = std::fs::read(source)?;
        let stored = is_stored_entry(&source.to_string_lossy().replace('\\', "/"));
        if !self.add_bytes_stored(path_in_pack, data, stored) {
            return Err(std::io::Error::new(
                std::io::ErrorKind::InvalidInput,
                "invalid pack entry path",
            ));
        }
        Ok(())
    }

    /// Write the pack to `out`. Always emits `integrity.toml` (per-entry
    /// SHA-256 + size, ) so the engine can open the pack lazily; when
    /// `sign` is set, appends an ED25519 `signature.bin` over the
    /// integrity.toml bytes. Requires `manifest.toml`.
    /// Entries are written in sorted order for a deterministic archive.
    pub fn finish(&self, sign: bool, out: &Path) -> Result<(), String> {
        if sign {
            let signing_key = SigningKey::from_bytes(&DEV_SIGNING_SEED);
            self.finish_with_signer(Some((DEVELOPMENT_KEY_ID, &signing_key)), out)
        } else {
            self.finish_with_signer(None, out)
        }
    }

    /// Writes a pack signed by caller-supplied production key material.
    ///
    /// The corresponding public key and `key_id` must be distributed through a
    /// [`crate::pack_trust::TrustStore`]. The private key is borrowed and is
    /// never persisted by the builder.
    ///
    /// # Errors
    ///
    /// Returns an error when the key identifier, staged pack, output path, ZIP,
    /// or final archive policy is invalid.
    pub fn finish_with_signing_key(
        &self,
        key_id: &str,
        signing_key: &SigningKey,
        out: &Path,
    ) -> Result<(), String> {
        self.finish_with_signer(Some((key_id, signing_key)), out)
    }

    /// RF-14.2 of spec 013 (literal cut, decided 2026-12-11): a pack without
    /// `audio/catalog.toml` is rejected, so a pack without audio carries an
    /// empty catalog and an empty `audio/scores.bin` of the current format.
    /// Added only when the pack has neither the catalog nor the legacy
    /// `audio_events.toml`, which must still be rejected. The content
    /// identity is the hash of the staged entries, so it changes with them.
    /// Returns true when it added them.
    pub fn ensure_audio_catalog(&mut self) -> bool {
        if self.files.contains_key("audio/catalog.toml")
            || self.files.contains_key("audio_events.toml")
        {
            return false;
        }
        let Ok(scores) = crate::audio_pack::scores_bin::write_scores_bin(&[]) else {
            return false;
        };
        let identity = Sha256::digest(Self::integrity_toml_with(&self.files, &self.stored));
        let catalog = format!(
            "# audio/catalog.toml — no audio in this pack (RF-14.2)\n\
             [format]\n\
             version_major = {}\n\
             version_minor = {}\n\
             fingerprint_contract = \"{}\"\n\
             content_identity = \"{:x}\"\n",
            crate::audio_pack::types::AUDIO_PACK_FORMAT_MAJOR,
            crate::audio_pack::types::AUDIO_PACK_FORMAT_MINOR,
            crate::audio_pack::catalog::ENGINE_FINGERPRINT_CONTRACT,
            identity
        );
        self.add_bytes("audio/catalog.toml", catalog.into_bytes())
            && self.add_bytes("audio/scores.bin", scores)
    }

    fn finish_with_signer(
        &self,
        signer: Option<(&str, &SigningKey)>,
        out: &Path,
    ) -> Result<(), String> {
        if !self.files.contains_key("manifest.toml") {
            return Err("pack has no manifest.toml".into());
        }

        let integrity = Self::integrity_toml_with(&self.files, &self.stored);
        let sig = signer
            .map(|(key_id, signing_key)| {
                let signature = signing_key.sign(integrity.as_bytes()).to_bytes();
                SignatureEnvelope::encode(key_id, signature).map_err(|error| error.to_string())
            })
            .transpose()?;

        let file = std::fs::File::create(out)
            .map_err(|e| format!("creating '{}': {}", out.display(), e))?;
        let mut zip = ZipWriter::new(file);
        let opts = SimpleFileOptions::default().compression_method(CompressionMethod::Deflated);
        // Un video VP9 ya está comprimido: deflatearlo no ahorra nada y se paga
        // el inflate en cada apertura del pack — que el hotreload hace en cada
        // guardado del artista.
        //
        //  la elección ya NO se deriva del nombre acá. Viene del conjunto
        // `stored`, poblado al agregar la entrada, cuando el llamador todavía
        // conocía el origen. Ver la nota del struct: con nombres por hash,
        // derivarla del nombre apagaba el streaming en silencio.
        let stored = SimpleFileOptions::default().compression_method(CompressionMethod::Stored);
        // El MISMO conjunto decide qué entradas llevan hashes por trozo en
        // integrity.toml. Que sea uno solo es lo que impide el estado imposible
        // «con trozos pero deflateada».
        let method_for = |p: &str| {
            if self.stored.contains(p) {
                stored
            } else {
                opts
            }
        };

        let mut paths: Vec<&String> = self.files.keys().collect();
        paths.sort();
        for p in paths {
            zip.start_file(p, method_for(p))
                .map_err(|e| e.to_string())?;
            zip.write_all(&self.files[p]).map_err(|e| e.to_string())?;
        }
        zip.start_file(INTEGRITY_PATH, opts)
            .map_err(|e| e.to_string())?;
        zip.write_all(integrity.as_bytes())
            .map_err(|e| e.to_string())?;
        if let Some(s) = sig {
            zip.start_file(SIGNATURE_PATH, opts)
                .map_err(|e| e.to_string())?;
            zip.write_all(&s).map_err(|e| e.to_string())?;
        }
        zip.finish().map_err(|e| e.to_string())?;
        if let Err(error) = Self::validate_output_policy(out) {
            let _ = std::fs::remove_file(out);
            return Err(error);
        }
        Ok(())
    }

    fn validate_output_policy(out: &Path) -> Result<(), String> {
        let file = std::fs::File::open(out).map_err(|e| e.to_string())?;
        let archive_size = file.metadata().map_err(|e| e.to_string())?.len();
        validate_archive_size(archive_size).map_err(|e| e.to_string())?;
        let mut zip = zip::ZipArchive::new(file).map_err(|e| e.to_string())?;
        let mut entries = Vec::with_capacity(zip.len());
        for index in 0..zip.len() {
            let entry = zip.by_index_raw(index).map_err(|e| e.to_string())?;
            if !entry.is_dir() {
                entries.push((
                    entry.name().map_err(|e| e.to_string())?.into_owned(),
                    entry.size(),
                    entry.compressed_size(),
                ));
            }
        }
        validate_archive_metadata(
            archive_size,
            zip.len(),
            entries
                .iter()
                .map(|(path, size, compressed)| EntryMetadata {
                    path,
                    uncompressed_size: *size,
                    compressed_size: *compressed,
                }),
        )
        .map_err(|e| e.to_string())
    }

    ///  serialise the per-entry index that the signature covers. Sorted
    /// by path so the same staged content always yields the same bytes (the
    /// signature is over these bytes — determinism is not cosmetic here).
    ///
    ///  las entradas `Stored` llevan además `chunk` + `chunks`, que es lo
    /// que permite verificar una LECTURA POR RANGO sin materializar la entrada.
    /// Estos bytes tienen que salir idénticos a los de `integrity_toml` en
    /// tools/ay_pack (`ay_pack sign` regenera el índice): un test a cada lado
    /// fija el mismo vector para que la deriva se note al compilar y no al
    /// abrir un pack firmado.
    ///
    ///  `stored` es el conjunto de entradas sin comprimir, decidido al
    /// AGREGAR. Antes esto llamaba a `is_stored_entry(p)` sobre el nombre de la
    /// entrada; con nombres por hash eso dejaba de reconocer los videos.
    fn integrity_toml_with(
        files: &HashMap<String, Vec<u8>>,
        stored: &std::collections::HashSet<String>,
    ) -> String {
        let mut paths: Vec<&String> = files.keys().collect();
        paths.sort();
        let mut s = String::from(
            "# integrity.toml — per-entry hashes; signature.bin signs these exact bytes\n\
             version = 1\n",
        );
        for p in paths {
            let data = &files[p];
            let hash = Sha256::digest(data);
            let escaped = p.replace('\\', "\\\\").replace('"', "\\\"");
            s.push_str(&format!(
                "\n[[entry]]\npath   = \"{}\"\nsha256 = \"{:x}\"\nsize   = {}\n",
                escaped,
                hash,
                data.len()
            ));
            if stored.contains(p) && !data.is_empty() {
                let chunk = stream_chunk_size(data.len() as u64);
                s.push_str(&format!("chunk  = {}\nchunks = [\n", chunk));
                for c in data.chunks(chunk as usize) {
                    s.push_str(&format!("  \"{:x}\",\n", Sha256::digest(c)));
                }
                s.push_str("]\n");
            }
        }
        s
    }
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------
#[cfg(test)]
mod tests {
    use super::*;

    fn tmp(name: &str) -> std::path::PathBuf {
        let mut p = std::env::temp_dir();
        p.push(format!("ay_packbuild_{}_{}", std::process::id(), name));
        p
    }

    const MANIFEST: &str = "[pack]\nname = \"Test\"\nversion = \"1.0.0\"\n\
        game_id = \"sonic2\"\nayther_min = \"0.8.0\"\n\
        [regions]\ndefault = \"NTSC\"\nsupported = [\"NTSC\"]\n";

    /// Spec 008 (TP-008.5): el empaquetador escribe `[emulator]` e `[identity]`
    /// sin tocar el resto del manifest, y las reescribe si ya estaban.
    #[test]
    fn stamp_manifest_provenance_writes_both_tables() {
        let emulator = EmulatorProvenance {
            id: "tessera",
            version: "0.1.0-dev",
            determinism_contract: 3,
        };
        let out = stamp_manifest_provenance(MANIFEST, &emulator, 1).unwrap();
        let t: toml::Table = toml::from_str(&out).unwrap();
        assert_eq!(t["pack"]["name"].as_str(), Some("Test"));
        assert_eq!(t["regions"]["default"].as_str(), Some("NTSC"));
        assert_eq!(t["emulator"]["id"].as_str(), Some("tessera"));
        assert_eq!(t["emulator"]["version"].as_str(), Some("0.1.0-dev"));
        assert_eq!(t["emulator"]["determinism_contract"].as_integer(), Some(3));
        assert_eq!(t["identity"]["contract"].as_integer(), Some(1));
        let again = stamp_manifest_provenance(&out, &emulator, 2).unwrap();
        let t2: toml::Table = toml::from_str(&again).unwrap();
        assert_eq!(t2["identity"]["contract"].as_integer(), Some(2));
        assert_eq!(t2["pack"]["name"].as_str(), Some("Test"));
    }

    #[test]
    fn stamp_manifest_provenance_rejects_bad_input() {
        let ok = EmulatorProvenance {
            id: "gpgx",
            version: "r4",
            determinism_contract: 1,
        };
        assert!(stamp_manifest_provenance("no es [ toml", &ok, 1).is_err());
        let long_id = "x".repeat(33);
        let long_version = "v".repeat(65);
        let accented = format!("t{}ssera", char::from_u32(0xE9).unwrap());
        let newline = format!("a{}b", '\n');
        for (id, version) in [
            (long_id.as_str(), "r4"),
            (accented.as_str(), "r4"),
            ("gpgx", long_version.as_str()),
            ("gpgx", newline.as_str()),
        ] {
            let bad = EmulatorProvenance {
                id,
                version,
                determinism_contract: 1,
            };
            assert!(stamp_manifest_provenance(MANIFEST, &bad, 1).is_err());
        }
    }

    #[cfg(debug_assertions)]
    /// RF-14.2 (literal cut): a pack without audio gets an empty catalog the
    /// audio reader accepts; one with the legacy file or a catalog does not.
    #[test]
    fn ensure_audio_catalog_adds_an_empty_valid_catalog() {
        let mut b = PackBuilder::new();
        assert!(b.add_bytes("manifest.toml", b"game_id = \"x\"\n".to_vec()));
        assert!(b.ensure_audio_catalog());
        assert!(!b.ensure_audio_catalog(), "added once");
        let catalog = String::from_utf8(b.files["audio/catalog.toml"].clone()).unwrap();
        let parsed =
            crate::audio_pack::catalog::open_catalog_with_legacy_check(Some(&catalog), false)
                .expect("empty catalog parses");
        assert!(parsed.catalog.piece.is_empty());
        let scores = crate::audio_pack::scores_bin::read_scores_bin(&b.files["audio/scores.bin"])
            .expect("empty scores read");
        assert!(scores.is_empty());

        let mut legacy = PackBuilder::new();
        assert!(legacy.add_bytes("audio_events.toml", b"".to_vec()));
        assert!(!legacy.ensure_audio_catalog());
        assert!(!legacy.files.contains_key("audio/catalog.toml"));
    }

    #[test]
    fn signed_pack_round_trips_through_archive() {
        let mut b = PackBuilder::new();
        assert!(b.add_bytes("manifest.toml", MANIFEST.as_bytes().to_vec()));
        assert!(b.add_bytes(
            "sprite_substitutions.toml",
            b"[[sub]]\nhash = \"0x00000000000000ab\"\nasset = \"hero.png\"\n".to_vec()
        ));
        assert!(b.add_bytes("hero.png", vec![0x89, b'P', b'N', b'G', 1, 2, 3, 4]));

        let out = tmp("signed.ay");
        b.finish(true, &out)
            .expect("finish should write a signed pack");

        // Opening verifies the signature (a bad sig would Err here).
        let arch = crate::archive_vfs::AyArchive::open_verbose(out.to_str().unwrap())
            .expect("signed pack must open + verify");
        assert_eq!(
            arch.read("hero.png"),
            Some(vec![0x89, b'P', b'N', b'G', 1, 2, 3, 4])
        );
        assert_eq!(arch.meta.game_id, "sonic2");
        let _ = std::fs::remove_file(&out);
    }

    fn production_registry(signing_key: &SigningKey, revoked: bool) -> String {
        let public_key = signing_key
            .verifying_key()
            .to_bytes()
            .iter()
            .map(|byte| format!("{byte:02x}"))
            .collect::<String>();
        format!(
            "version = 1\n\n[[keys]]\n\
             id = \"hub-test-2026\"\n\
             algorithm = \"ed25519\"\n\
             public_key = \"{public_key}\"\n\
             not_before_unix = 0\n\
             not_after_unix = 4102444800\n\
             revoked = {revoked}\n\
             games = [\"sonic2\"]\n"
        )
    }

    #[test]
    fn production_signed_pack_round_trips_with_explicit_trust_store() {
        let signing_key = SigningKey::from_bytes(&[7; 32]);
        let trust_store =
            crate::pack_trust::TrustStore::from_toml(&production_registry(&signing_key, false))
                .expect("valid production registry");
        let mut builder = PackBuilder::new();
        assert!(builder.add_bytes("manifest.toml", MANIFEST.as_bytes().to_vec()));
        let out = tmp("production-signed.ay");
        builder
            .finish_with_signing_key("hub-test-2026", &signing_key, &out)
            .expect("production signature");

        let archive = crate::archive_vfs::AyArchive::open_with_trust_store(
            out.to_str().expect("UTF-8 temp path"),
            &trust_store,
        )
        .expect("trusted production pack");

        assert_eq!(archive.meta.game_id, "sonic2");
        let _ = std::fs::remove_file(out);
    }

    #[test]
    fn production_trust_store_rejects_unsigned_pack_in_all_builds() {
        let signing_key = SigningKey::from_bytes(&[7; 32]);
        let trust_store =
            crate::pack_trust::TrustStore::from_toml(&production_registry(&signing_key, false))
                .expect("valid production registry");
        let mut builder = PackBuilder::new();
        assert!(builder.add_bytes("manifest.toml", MANIFEST.as_bytes().to_vec()));
        let out = tmp("production-unsigned.ay");
        builder
            .finish(false, &out)
            .expect("unsigned authoring pack");

        let result = crate::archive_vfs::AyArchive::open_with_trust_store(
            out.to_str().expect("UTF-8 temp path"),
            &trust_store,
        );

        assert!(matches!(
            result,
            Err(crate::archive_vfs::AyError::Trust(
                crate::pack_trust::TrustError::MissingSignature
            ))
        ));
        let _ = std::fs::remove_file(out);
    }

    #[cfg(not(debug_assertions))]
    #[test]
    fn development_signature_is_rejected_in_release() {
        let mut builder = PackBuilder::new();
        assert!(builder.add_bytes("manifest.toml", MANIFEST.as_bytes().to_vec()));
        let out = tmp("development-rejected.ay");
        builder.finish(true, &out).expect("development pack");

        let result =
            crate::archive_vfs::AyArchive::open_verbose(out.to_str().expect("UTF-8 temp path"));

        assert!(matches!(
            result,
            Err(crate::archive_vfs::AyError::Trust(
                crate::pack_trust::TrustError::UnknownKey(_)
            ))
        ));
        let _ = std::fs::remove_file(out);
    }

    ///  vector FIJO del formato de integrity.toml, con la misma entrada
    /// que `integrity_format_matches_core` en tools/ay_pack. Los dos tests
    /// afirman el mismo hash: si un emisor cambia y el otro no, falla el lado
    /// que cambió y la deriva se ve al compilar, no al abrir un pack firmado.
    ///
    /// El `.ivf` mide 70000 bytes A PROPÓSITO: pasa los 64 KiB del trozo
    /// mínimo, así el vector fija también el caso de VARIOS trozos y el del
    /// último trozo corto.
    pub(crate) fn drift_fixture() -> Vec<(&'static str, Vec<u8>)> {
        vec![
            ("manifest.toml", b"x".to_vec()),
            ("graphics/a.png", b"png".to_vec()),
            (
                "video/clip.ivf",
                (0..70000u32).map(|i| (i % 251) as u8).collect(),
            ),
            ("video/vacio.ivf", Vec::new()),
        ]
    }
    pub(crate) const DRIFT_SHA: &str =
        "d543cc2fc93ae47573026d86ce8b06d548de2cad2deb7cf868fa3ff0fc858e19";

    ///  UNA ENTRADA SIN EXTENSION PUEDE SER STREAMEABLE.
    ///
    /// Es la propiedad que el contrato necesita y que antes no existia: el pack
    /// va a nombrar los assets por hash de su contenido, sin extension. Si la
    /// decision de guardar-sin-comprimir siguiera saliendo del nombre, todo
    /// video entraria deflateado y el streaming de se apagaria SIN UN SOLO
    /// ERROR — el lector keyea por la presencia de trozos, asi que un pack sin
    /// trozos es indistinguible de uno que no se puede streamear.
    ///
    /// Se prueban los tres caminos, porque cada uno decide distinto:
    ///   · add_bytes_stored — declarado por el llamador
    ///   · add_bytes        — inferido del NOMBRE (compatibilidad)
    ///   · add_file         — inferido del ORIGEN, que es el unico que conserva
    ///                        la extension cuando el destino ya es un hash
    #[test]
    fn extensionless_entry_can_be_streamable() {
        let data: Vec<u8> = (0..70000u32).map(|i| (i % 251) as u8).collect();
        let hash_name = "assets/a3f9c1d2e5b8"; // Content-derived destination name.

        // 1. Declarado: sin extension y CON trozos.
        let mut b = PackBuilder::new();
        b.add_bytes("manifest.toml", MANIFEST.as_bytes().to_vec());
        b.add_bytes_stored(hash_name, data.clone(), true);
        let t = PackBuilder::integrity_toml_with(&b.files, &b.stored);
        assert!(
            t.contains("chunk  = 65536"),
            "declarado stored: la entrada sin extension lleva trozos"
        );

        // 2. Inferido del nombre: sin extension, SIN trozos. No es un defecto —
        //    es exactamente lo que hacia el codigo viejo, y por eso hacia falta
        //    poder declararlo.
        let mut b2 = PackBuilder::new();
        b2.add_bytes("manifest.toml", MANIFEST.as_bytes().to_vec());
        b2.add_bytes(hash_name, data.clone());
        let t2 = PackBuilder::integrity_toml_with(&b2.files, &b2.stored);
        assert!(
            !t2.contains("chunk  ="),
            "inferido del nombre: sin extension no hay trozos"
        );

        // 3. Inferido del ORIGEN: destino sin extension, origen.ivf → CON
        //    trozos. Este es el camino que usa el bake del Lab.
        let mut src = std::env::temp_dir();
        src.push(format!("ae_pb_{}_clip.ivf", std::process::id()));
        std::fs::write(&src, &data).unwrap();
        let mut b3 = PackBuilder::new();
        b3.add_bytes("manifest.toml", MANIFEST.as_bytes().to_vec());
        b3.add_file(hash_name, &src).unwrap();
        let t3 = PackBuilder::integrity_toml_with(&b3.files, &b3.stored);
        assert!(
            t3.contains("chunk  = 65536"),
            "add_file: la streamabilidad sale del ORIGEN, no del destino"
        );
        let _ = std::fs::remove_file(src);
    }

    #[test]
    fn integrity_format_is_pinned() {
        let files: HashMap<String, Vec<u8>> = drift_fixture()
            .into_iter()
            .map(|(p, d)| (p.to_string(), d))
            .collect();
        // El conjunto `stored` se deriva igual que antes: lo que este vector fija
        // es el FORMATO, y el formato no cambio con — cambio de donde sale
        // la decision. Si el SHA sigue dando, la refactorizacion fue neutra.
        let stored: std::collections::HashSet<String> = files
            .keys()
            .filter(|p| is_stored_entry(p))
            .cloned()
            .collect();
        let toml = PackBuilder::integrity_toml_with(&files, &stored);
        assert_eq!(format!("{:x}", Sha256::digest(toml.as_bytes())), DRIFT_SHA);
    }

    #[test]
    fn stored_entries_carry_chunk_hashes() {
        let files: HashMap<String, Vec<u8>> = drift_fixture()
            .into_iter()
            .map(|(p, d)| (p.to_string(), d))
            .collect();
        // El conjunto `stored` se deriva igual que antes: lo que este vector fija
        // es el FORMATO, y el formato no cambio con — cambio de donde sale
        // la decision. Si el SHA sigue dando, la refactorizacion fue neutra.
        let stored: std::collections::HashSet<String> = files
            .keys()
            .filter(|p| is_stored_entry(p))
            .cloned()
            .collect();
        let toml = PackBuilder::integrity_toml_with(&files, &stored);
        // 70000 bytes con trozo de 64 KiB = 2 trozos (el segundo, corto).
        assert!(
            toml.contains("chunk  = 65536"),
            "el .ivf debe declarar trozo"
        );
        assert_eq!(
            toml.matches("chunk  =").count(),
            1,
            "sólo las entradas Stored NO vacías llevan trozos"
        );
        let chunks_block = toml.split("chunks = [").nth(1).unwrap();
        assert_eq!(
            chunks_block.split(']').next().unwrap().matches('"').count(),
            4,
            "2 hashes de trozo"
        );
        // El.png es Deflate: sin trozos, y por eso read_range lo rechaza.
        assert!(
            !toml
                .split("graphics/a.png")
                .nth(1)
                .unwrap()
                .split("[[entry]]")
                .next()
                .unwrap()
                .contains("chunk")
        );
    }

    #[test]
    fn chunk_size_grows_to_keep_the_list_bounded() {
        use crate::archive_vfs::{STREAM_CHUNK_MAX_COUNT, stream_chunk_size};
        assert_eq!(stream_chunk_size(1), 65536);
        assert_eq!(stream_chunk_size(64 * 1024 * 2048), 65536); // justo el techo
        assert_eq!(stream_chunk_size(64 * 1024 * 2048 + 1), 131072); // un byte más: duplica
        // Un video 8K de 1 GB: la lista sigue acotada.
        assert!(
            1_073_741_824u64.div_ceil(stream_chunk_size(1_073_741_824)) <= STREAM_CHUNK_MAX_COUNT
        );
    }

    #[test]
    fn finish_without_manifest_errors() {
        let mut b = PackBuilder::new();
        b.add_bytes("sprite_substitutions.toml", b"".to_vec());
        let out = tmp("nomani.ay");
        assert!(b.finish(true, &out).is_err());
    }

    #[test]
    fn rejects_signature_entry_and_normalises_paths() {
        let mut b = PackBuilder::new();
        assert!(!b.add_bytes("signature.bin", vec![1, 2, 3]));
        assert!(!b.add_bytes("integrity.toml", vec![4, 5, 6]));
        assert!(b.add_bytes("hd\\sprites\\x.png", vec![9]));
        assert_eq!(b.file_count(), 1);
    }

    #[test]
    fn rejects_unsafe_and_duplicate_canonical_paths() {
        let mut b = PackBuilder::new();
        assert!(!b.add_bytes("../manifest.toml", vec![1]));
        assert!(!b.add_bytes("C:\\manifest.toml", vec![1]));
        assert!(!b.add_bytes("assets/héroe.png", vec![1]));
        assert!(b.add_bytes("assets\\hero.png", vec![1]));
        assert!(!b.add_bytes("assets/hero.png", vec![2]));
        assert_eq!(b.file_count(), 1);
    }

    #[test]
    fn refuses_to_emit_a_high_expansion_archive() {
        let mut builder = PackBuilder::new();
        assert!(builder.add_bytes(
            "manifest.toml",
            b"[pack]\nname='x'\nversion='1'\ngame_id='x'\n".to_vec()
        ));
        assert!(builder.add_bytes("assets/zeros.bin", vec![0; 1024 * 1024]));
        let out = tmp("compression_bomb.ay");
        assert!(builder.finish(true, &out).is_err());
        assert!(!out.exists());
    }

    // ---- Rotation, revocation, and scope, end to end --------------------
    //
    // The trust-store tests in pack_trust drive verify_at with an explicit
    // clock, which is where the WINDOW semantics belong. These drive real
    // packs through AyArchive::open_with_trust_store using the real clock, so
    // they pin the thing an operator actually does: rewrite the registry and
    // see which packs still open.

    const OUTGOING_SEED: [u8; 32] = [7; 32];
    const INCOMING_SEED: [u8; 32] = [9; 32];
    const OUTGOING_ID: &str = "hub-outgoing";
    const INCOMING_ID: &str = "hub-incoming";
    /// Comfortably past any plausible test clock: 2100-01-01.
    const FAR_FUTURE: u64 = 4_102_444_800;
    /// Comfortably behind it: 2001-09-09.
    const LONG_PAST: u64 = 1_000_000_000;

    fn public_hex(seed: &[u8; 32]) -> String {
        SigningKey::from_bytes(seed)
            .verifying_key()
            .to_bytes()
            .iter()
            .map(|byte| format!("{byte:02x}"))
            .collect()
    }

    fn registry_entry(
        id: &str,
        seed: &[u8; 32],
        not_before: u64,
        not_after: u64,
        revoked: bool,
        games: &str,
    ) -> String {
        format!(
            "\n[[keys]]\n\
             id = \"{id}\"\n\
             algorithm = \"ed25519\"\n\
             public_key = \"{}\"\n\
             not_before_unix = {not_before}\n\
             not_after_unix = {not_after}\n\
             revoked = {revoked}\n\
             games = [{games}]\n",
            public_hex(seed)
        )
    }

    fn store(body: &str) -> crate::pack_trust::TrustStore {
        crate::pack_trust::TrustStore::from_toml(&format!("version = 1\n{body}"))
            .expect("valid production registry")
    }

    /// Bakes a pack signed by `id`/`seed` and returns its path.
    fn signed_pack(name: &str, id: &str, seed: &[u8; 32]) -> std::path::PathBuf {
        let mut builder = PackBuilder::new();
        assert!(builder.add_bytes("manifest.toml", MANIFEST.as_bytes().to_vec()));
        let out = tmp(name);
        let _ = std::fs::remove_file(&out);
        builder
            .finish_with_signing_key(id, &SigningKey::from_bytes(seed), &out)
            .expect("production signature");
        out
    }

    fn open(
        path: &std::path::Path,
        trust: &crate::pack_trust::TrustStore,
    ) -> Result<crate::archive_vfs::AyArchive, crate::archive_vfs::AyError> {
        crate::archive_vfs::AyArchive::open_with_trust_store(
            path.to_str().expect("UTF-8 temp path"),
            trust,
        )
    }

    #[test]
    fn during_the_rotation_window_old_and_new_packs_both_open() {
        let old = signed_pack("rotate-old.ay", OUTGOING_ID, &OUTGOING_SEED);
        let new = signed_pack("rotate-new.ay", INCOMING_ID, &INCOMING_SEED);

        // Both entries are live right now: this is the overlap an operator
        // publishes so nobody's existing pack stops working mid-changeover.
        let overlapping = store(&format!(
            "{}{}",
            registry_entry(
                OUTGOING_ID,
                &OUTGOING_SEED,
                0,
                FAR_FUTURE,
                false,
                "\"sonic2\""
            ),
            registry_entry(
                INCOMING_ID,
                &INCOMING_SEED,
                0,
                FAR_FUTURE,
                false,
                "\"sonic2\""
            )
        ));

        assert!(
            open(&old, &overlapping).is_ok(),
            "the old pack must still open"
        );
        assert!(
            open(&new, &overlapping).is_ok(),
            "the new pack must open too"
        );

        let _ = std::fs::remove_file(&old);
        let _ = std::fs::remove_file(&new);
    }

    #[test]
    fn once_the_outgoing_key_is_retired_only_new_packs_open() {
        let old = signed_pack("retire-old.ay", OUTGOING_ID, &OUTGOING_SEED);
        let new = signed_pack("retire-new.ay", INCOMING_ID, &INCOMING_SEED);

        // The outgoing window has closed; the incoming one is open.
        let rotated = store(&format!(
            "{}{}",
            registry_entry(
                OUTGOING_ID,
                &OUTGOING_SEED,
                0,
                LONG_PAST,
                false,
                "\"sonic2\""
            ),
            registry_entry(
                INCOMING_ID,
                &INCOMING_SEED,
                0,
                FAR_FUTURE,
                false,
                "\"sonic2\""
            )
        ));

        assert!(
            matches!(
                open(&old, &rotated),
                Err(crate::archive_vfs::AyError::Trust(
                    crate::pack_trust::TrustError::ExpiredKey(_)
                ))
            ),
            "a pack signed by the retired key must be refused, not merely warned about"
        );
        assert!(open(&new, &rotated).is_ok());

        // Dropping the entry altogether is a different, equally closed answer.
        let dropped = store(&registry_entry(
            INCOMING_ID,
            &INCOMING_SEED,
            0,
            FAR_FUTURE,
            false,
            "\"sonic2\"",
        ));
        assert!(matches!(
            open(&old, &dropped),
            Err(crate::archive_vfs::AyError::Trust(
                crate::pack_trust::TrustError::UnknownKey(_)
            ))
        ));

        let _ = std::fs::remove_file(&old);
        let _ = std::fs::remove_file(&new);
    }

    #[test]
    fn revoking_a_key_closes_a_pack_that_opened_a_moment_earlier() {
        // The operator flow, exactly: a pack opens, the registry is reissued
        // with revoked = true, and the same bytes stop opening. Nothing about
        // the pack changed, which is the point of revocation.
        let pack = signed_pack("revoke.ay", OUTGOING_ID, &OUTGOING_SEED);

        let before = store(&registry_entry(
            OUTGOING_ID,
            &OUTGOING_SEED,
            0,
            FAR_FUTURE,
            false,
            "\"sonic2\"",
        ));
        let archive = open(&pack, &before).expect("pack opens under the live registry");
        assert_eq!(archive.meta.game_id, "sonic2");
        drop(archive);

        let after = store(&registry_entry(
            OUTGOING_ID,
            &OUTGOING_SEED,
            0,
            FAR_FUTURE,
            true,
            "\"sonic2\"",
        ));
        let refused = open(&pack, &after);

        // Closed rejection: an Err, with the revocation named. A degraded or
        // read-only open would defeat the purpose.
        match refused {
            Err(crate::archive_vfs::AyError::Trust(crate::pack_trust::TrustError::RevokedKey(
                id,
            ))) => {
                // Stable diagnostic: the key id is carried so an operator can
                // tell WHICH key was revoked, not merely that one was.
                assert_eq!(id, OUTGOING_ID);
                let rendered = crate::pack_trust::TrustError::RevokedKey(id).to_string();
                assert!(
                    rendered.contains(OUTGOING_ID),
                    "the rendered diagnostic must name the key: {rendered}"
                );
            }
            Err(other) => panic!("expected a revoked-key refusal, got {other:?}"),
            Ok(_) => panic!("a revoked key still opened the pack"),
        }

        // Revocation outranks a still-open validity window: the entry above is
        // inside its window and is refused anyway.
        let _ = std::fs::remove_file(&pack);
    }

    #[test]
    fn a_key_scoped_to_one_game_does_not_validate_another_game_s_pack() {
        // MANIFEST declares game_id = "sonic2". A key trusted only for another
        // title must not be able to vouch for it, however valid its signature.
        let pack = signed_pack("scope.ay", OUTGOING_ID, &OUTGOING_SEED);

        let wrong_game = store(&registry_entry(
            OUTGOING_ID,
            &OUTGOING_SEED,
            0,
            FAR_FUTURE,
            false,
            "\"streets_of_rage\"",
        ));
        assert!(
            matches!(
                open(&pack, &wrong_game),
                Err(crate::archive_vfs::AyError::Trust(
                    crate::pack_trust::TrustError::GameNotAllowed { .. }
                ))
            ),
            "a signature that verifies is still not authority over another game"
        );

        // The same key, same pack, correct scope: opens.
        let right_game = store(&registry_entry(
            OUTGOING_ID,
            &OUTGOING_SEED,
            0,
            FAR_FUTURE,
            false,
            "\"sonic2\"",
        ));
        assert!(open(&pack, &right_game).is_ok());

        // A wildcard scope covers it, and is the only thing that should.
        let wildcard = store(&registry_entry(
            OUTGOING_ID,
            &OUTGOING_SEED,
            0,
            FAR_FUTURE,
            false,
            "\"*\"",
        ));
        assert!(open(&pack, &wildcard).is_ok());

        let _ = std::fs::remove_file(&pack);
    }
}
