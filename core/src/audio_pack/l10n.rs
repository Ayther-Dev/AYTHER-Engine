//! Localized user-facing rejection messages for audio pack validation (RNF-6, T-1.11).

/// Language selector for user-facing diagnostic messages.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum PackLocale {
    /// English (default).
    #[default]
    En,
    /// Spanish.
    Es,
}

impl PackLocale {
    /// Parses a BCP-47/short language tag (`"es"` selects Spanish; anything else defaults to English).
    pub fn from_tag(tag: &str) -> Self {
        let lower = tag.trim().to_ascii_lowercase();
        if lower == "es" || lower.starts_with("es-") || lower.starts_with("es_") {
            Self::Es
        } else {
            Self::En
        }
    }
}

/// All rejection error codes produced by AR-1 (`audio_pack`).
pub const ALL_PACK_ERROR_CODES: &[&str] = &[
    "PACK_LEGACY_FORMAT_UNSUPPORTED",
    "FORMAT_MISSING_VERSION",
    "FORMAT_UNSUPPORTED_VERSION",
    "FORMAT_FINGERPRINT_MISMATCH",
    "FORMAT_INVALID_IDENTITY",
    "CATALOG_PARSE_ERROR",
    "CATALOG_UNKNOWN_KEY",
    "CATALOG_UNSUPPORTED_EXTENSION",
    "CATALOG_INVALID_FIELD",
    "CATALOG_DUPLICATE_ID",
    "CROSS_MISSING_SCORE",
    "CROSS_UNORDERED_NOTES",
    "CROSS_INVALID_CORRESPONDENCE",
    "CROSS_TEMPO_VARIANT_INVALID",
    "CROSS_PART_POLICY_MISMATCH",
    "CROSS_PART_LINK_INVALID",
    "CROSS_HD_POS_OUT_OF_RANGE",
    "LIMIT_EXCEEDED",
    "SCORES_TRUNCATED",
    "SCORES_BAD_MAGIC",
    "SCORES_UNSUPPORTED_VERSION",
    "SCORES_CRC_MISMATCH",
    "SCORES_LIMIT_EXCEEDED",
    "SCORES_UNKNOWN_REQUIRED_BLOCK",
    "AUDIO_PACK_WRITE_FAILED",
];

/// Returns the localized user-facing message for `code` in `locale`.
pub fn localized_pack_message(code: &str, locale: PackLocale) -> &'static str {
    match (code, locale) {
        ("PACK_LEGACY_FORMAT_UNSUPPORTED", PackLocale::En) => {
            "This pack uses an older audio format. Re-bake it in AYTHER Lab from its project."
        }
        ("PACK_LEGACY_FORMAT_UNSUPPORTED", PackLocale::Es) => {
            "Este pack usa un formato de audio anterior. Vuelve a hornearlo en AYTHER Lab desde su proyecto."
        }
        ("FORMAT_MISSING_VERSION", PackLocale::En) => {
            "The audio catalog is missing its format version."
        }
        ("FORMAT_MISSING_VERSION", PackLocale::Es) => {
            "Al catálogo de audio le falta la versión del formato."
        }
        ("FORMAT_UNSUPPORTED_VERSION", PackLocale::En) => {
            "This pack requires a newer audio format version."
        }
        ("FORMAT_UNSUPPORTED_VERSION", PackLocale::Es) => {
            "Este pack requiere una versión más nueva del formato de audio."
        }
        ("FORMAT_FINGERPRINT_MISMATCH", PackLocale::En) => {
            "The pack's fingerprint contract does not match this Engine version. Re-bake the pack in AYTHER Lab."
        }
        ("FORMAT_FINGERPRINT_MISMATCH", PackLocale::Es) => {
            "El contrato de huellas del pack no coincide con esta versión del Engine. Vuelve a hornearlo en AYTHER Lab."
        }
        ("FORMAT_INVALID_IDENTITY", PackLocale::En) => {
            "The pack's content identity is missing or invalid."
        }
        ("FORMAT_INVALID_IDENTITY", PackLocale::Es) => {
            "Falta la identidad de contenido del pack o no es válida."
        }
        ("CATALOG_PARSE_ERROR", PackLocale::En) => "The audio catalog could not be parsed.",
        ("CATALOG_PARSE_ERROR", PackLocale::Es) => "No se pudo leer el catálogo de audio.",
        ("CATALOG_UNKNOWN_KEY", PackLocale::En) => {
            "The audio catalog contains an unrecognized field."
        }
        ("CATALOG_UNKNOWN_KEY", PackLocale::Es) => {
            "El catálogo de audio contiene un campo no reconocido."
        }
        ("CATALOG_UNSUPPORTED_EXTENSION", PackLocale::En) => {
            "The pack requires an audio extension that this Engine does not support."
        }
        ("CATALOG_UNSUPPORTED_EXTENSION", PackLocale::Es) => {
            "El pack exige una extensión de audio que esta versión del Engine no soporta."
        }
        ("CATALOG_INVALID_FIELD", PackLocale::En) => {
            "The audio catalog contains an invalid field value."
        }
        ("CATALOG_INVALID_FIELD", PackLocale::Es) => {
            "El catálogo de audio contiene un valor de campo no válido."
        }
        ("CATALOG_DUPLICATE_ID", PackLocale::En) => {
            "The audio catalog declares duplicate identifiers."
        }
        ("CATALOG_DUPLICATE_ID", PackLocale::Es) => {
            "El catálogo de audio declara identificadores duplicados."
        }
        ("CROSS_MISSING_SCORE", PackLocale::En) => {
            "A piece or sequence references a missing or empty score."
        }
        ("CROSS_MISSING_SCORE", PackLocale::Es) => {
            "Una pieza o secuencia hace referencia a una partitura inexistente o vacía."
        }
        ("CROSS_UNORDERED_NOTES", PackLocale::En) => {
            "A score's notes are not ordered by start time."
        }
        ("CROSS_UNORDERED_NOTES", PackLocale::Es) => {
            "Las notas de una partitura no están ordenadas por tiempo de comienzo."
        }
        ("CROSS_INVALID_CORRESPONDENCE", PackLocale::En) => {
            "A sequence's tempo correspondence points are invalid or out of bounds."
        }
        ("CROSS_INVALID_CORRESPONDENCE", PackLocale::Es) => {
            "Los puntos de correspondencia de tempo de una secuencia no son válidos o quedan fuera de rango."
        }
        ("CROSS_TEMPO_VARIANT_INVALID", PackLocale::En) => {
            "A sequence declares an invalid or ambiguous tempo variant."
        }
        ("CROSS_TEMPO_VARIANT_INVALID", PackLocale::Es) => {
            "Una secuencia declara una variante de tempo no válida o ambigua."
        }
        ("CROSS_PART_POLICY_MISMATCH", PackLocale::En) => {
            "Parts of a multi-part piece disagree on tempo variants or fallback policy."
        }
        ("CROSS_PART_POLICY_MISMATCH", PackLocale::Es) => {
            "Las partes de una pieza de varias partes no coinciden en sus variantes de tempo o política sin variante."
        }
        ("CROSS_PART_LINK_INVALID", PackLocale::En) => {
            "A sequence does not name a valid part of its piece, or two sequences play the same part."
        }
        ("CROSS_PART_LINK_INVALID", PackLocale::Es) => {
            "Una secuencia no indica una parte válida de su pieza, o dos secuencias tocan la misma parte."
        }
        ("CROSS_HD_POS_OUT_OF_RANGE", PackLocale::En) => {
            "An HD sample position falls outside its audio file."
        }
        ("CROSS_HD_POS_OUT_OF_RANGE", PackLocale::Es) => {
            "Una posición de audio HD cae fuera de su archivo."
        }
        ("LIMIT_EXCEEDED", PackLocale::En) => "The pack exceeds a supported audio format limit.",
        ("LIMIT_EXCEEDED", PackLocale::Es) => {
            "El pack supera uno de los límites del formato de audio."
        }
        ("SCORES_TRUNCATED", PackLocale::En) => {
            "The binary scores file is truncated or incomplete."
        }
        ("SCORES_TRUNCATED", PackLocale::Es) => {
            "El archivo binario de partituras está truncado o incompleto."
        }
        ("SCORES_BAD_MAGIC", PackLocale::En) => "The binary scores file has an invalid header.",
        ("SCORES_BAD_MAGIC", PackLocale::Es) => {
            "El archivo binario de partituras tiene una cabecera no válida."
        }
        ("SCORES_UNSUPPORTED_VERSION", PackLocale::En) => {
            "The binary scores file uses an unsupported version."
        }
        ("SCORES_UNSUPPORTED_VERSION", PackLocale::Es) => {
            "El archivo binario de partituras usa una versión no soportada."
        }
        ("SCORES_CRC_MISMATCH", PackLocale::En) => {
            "The binary scores file failed its integrity checksum."
        }
        ("SCORES_CRC_MISMATCH", PackLocale::Es) => {
            "El archivo binario de partituras no superó la comprobación de integridad."
        }
        ("SCORES_LIMIT_EXCEEDED", PackLocale::En) => {
            "The binary scores file exceeds a supported size limit."
        }
        ("SCORES_LIMIT_EXCEEDED", PackLocale::Es) => {
            "El archivo binario de partituras supera un límite de tamaño permitido."
        }
        ("SCORES_UNKNOWN_REQUIRED_BLOCK", PackLocale::En) => {
            "The binary scores file requires a block type unsupported by this Engine."
        }
        ("SCORES_UNKNOWN_REQUIRED_BLOCK", PackLocale::Es) => {
            "El archivo binario de partituras exige un bloque que esta versión del Engine no soporta."
        }
        ("AUDIO_PACK_WRITE_FAILED", PackLocale::En) => {
            "The audio pack could not be written to disk."
        }
        ("AUDIO_PACK_WRITE_FAILED", PackLocale::Es) => {
            "No se pudo escribir el pack de audio en el disco."
        }
        (_, PackLocale::En) => "The audio pack is invalid.",
        (_, PackLocale::Es) => "El pack de audio no es válido.",
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// T-LOC-1: every AR-1 rejection code has non-empty English and Spanish texts.
    #[test]
    fn t_loc_1_every_code_has_en_and_es_messages() {
        for &code in ALL_PACK_ERROR_CODES {
            let en = localized_pack_message(code, PackLocale::En);
            let es = localized_pack_message(code, PackLocale::Es);
            assert!(!en.is_empty(), "missing EN message for {code}");
            assert!(!es.is_empty(), "missing ES message for {code}");
            assert_ne!(
                en, "The audio pack is invalid.",
                "fallback EN used for {code}"
            );
            assert_ne!(
                es, "El pack de audio no es válido.",
                "fallback ES used for {code}"
            );
            assert_ne!(en, es, "EN and ES must be distinct for {code}");
        }
    }
}
