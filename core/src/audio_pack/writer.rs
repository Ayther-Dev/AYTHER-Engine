//! TOML catalog writer/reader and integrated pack writer for tests and export (T-1.07).

use super::scores_bin::{read_scores_bin, write_scores_bin};
use super::types::{AudioCatalog, AudioPack, AudioPackError};

/// Serializes an [`AudioCatalog`] to `audio/catalog.toml` text.
pub fn write_catalog_toml(catalog: &AudioCatalog) -> Result<String, AudioPackError> {
    toml::to_string_pretty(catalog).map_err(|e| {
        AudioPackError::new(
            "CATALOG_SERIALIZE_ERROR",
            format!("failed to serialize catalog.toml: {e}"),
        )
    })
}

/// Parses `audio/catalog.toml` text into an [`AudioCatalog`].
pub fn read_catalog_toml(toml_text: &str) -> Result<AudioCatalog, AudioPackError> {
    toml::from_str(toml_text).map_err(|e| {
        AudioPackError::new(
            "CATALOG_PARSE_ERROR",
            format!("failed to parse catalog.toml: {e}"),
        )
    })
}

/// Serialized representation of an [`AudioPack`] (`audio/catalog.toml` + `audio/scores.bin`).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SerializedAudioPack {
    /// Serialized `audio/catalog.toml` text.
    pub catalog_toml: String,
    /// Serialized `audio/scores.bin` bytes.
    pub scores_bin: Vec<u8>,
}

/// Serializes an [`AudioPack`] into `catalog.toml` and `scores.bin`.
pub fn write_audio_pack(pack: &AudioPack) -> Result<SerializedAudioPack, AudioPackError> {
    let catalog_toml = write_catalog_toml(&pack.catalog)?;
    let scores_bin = write_scores_bin(&pack.scores)?;
    Ok(SerializedAudioPack {
        catalog_toml,
        scores_bin,
    })
}

/// Deserializes an [`AudioPack`] from `catalog.toml` and `scores.bin`.
pub fn read_audio_pack(catalog_toml: &str, scores_bin: &[u8]) -> Result<AudioPack, AudioPackError> {
    let catalog = read_catalog_toml(catalog_toml)?;
    let scores = read_scores_bin(scores_bin)?;
    Ok(AudioPack { catalog, scores })
}
