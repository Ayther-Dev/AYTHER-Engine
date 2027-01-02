//! Compatibility and authorship validation for `.ay` packs.
//!
//! Validation produces stable, structured findings for both human-readable
//! reports and tool-consumable JSON without executing pack scripts.

// ---------------------------------------------------------------------------
// pack_validate.rs — ¿este pack puede correr con ESTA sesión?
//
// La validación PREVIA: se contesta antes de iniciar, sin ejecutar nada, y
// devuelve una lista de hallazgos en vez de un booleano.
//
// POR QUÉ UNA LISTA Y NO UN SÍ/NO. Porque hay dos cosas distintas que un pack
// puede tener mal y tratarlas igual arruina las dos:
//
//   · una INCOMPATIBILIDAD CRÍTICA —el pack es de otro juego, o pide un Engine
//     que no existe todavía— donde abrir igual serviría contenido equivocado;
//   · una DEGRADACIÓN OPCIONAL —el pack trae un subsistema que este build no
//     conoce, o se horneó con otro core— donde lo correcto es correr y avisar.
//
// Con un booleano, o se rechaza lo segundo (y un pack perfectamente usable no
// abre) o se acepta lo primero (y el usuario ve el pack de otro juego encima
// del suyo, preguntándose qué rompió).
//
// NO ABRE EL PACK CON `AyArchive::open`, a propósito. Ese camino RECHAZA lo que
// no entiende —un esquema más nuevo, una firma que no verifica— y devuelve
// `None`: perfecto para cargar, inútil para diagnosticar. Acá se lee el ZIP y
// el manifest a mano, tolerando todo, porque el trabajo de esta función es
// EXPLICAR por qué algo no va a andar. Es lo que hace que un pack incompatible
// no pueda cerrar la sesión: nunca se llega a abrirlo.
// ---------------------------------------------------------------------------

use crate::archive_vfs::{IDENTITY_CONTRACT, MANIFEST_SCHEMA, PACK_FORMAT};
use crate::pack_identity_v2::validate_identity_v2;
use crate::pack_security::{
    EntryMetadata, MAX_ENTRY_COUNT, validate_archive_metadata, validate_archive_size,
    validate_canonical_logical_path,
};
use serde::Deserialize;
use std::collections::HashSet;
use std::io::Read;

/// AYTHER release version compared with pack `ayther_min`.
///
/// This alias preserves the validation API while sourcing the value from the
/// canonical Cargo package version.
pub const ENGINE_VERSION: &str = crate::RELEASE_VERSION;

/// Operational severity of a validation finding.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Severity {
    /// The pack cannot be used in this session.
    Error,
    /// The pack remains usable with reduced functionality.
    Warning,
    /// A non-blocking authoring recommendation.
    Info,
}

/// One validation finding with a stable machine code and human-readable text.
#[derive(Debug, Clone)]
pub struct Finding {
    /// Operational impact of the finding.
    pub severity: Severity,
    /// Stable identifier intended for tools and user interfaces.
    pub code: &'static str,
    /// Human-readable explanation.
    pub message: String,
}

/// Runtime session facts against which a pack is validated.
///
/// Unknown values remain `None`; the report identifies checks that could not be
/// performed instead of silently accepting them.
#[derive(Debug, Default, Clone)]
pub struct SessionCtx<'a> {
    /// CRC-32 of the loaded ROM.
    pub rom_crc32: Option<u32>,
    /// Session platform, such as `"megadrive"` or `"segacd"`.
    pub platform: Option<&'a str>,
    /// Build identifier of the running emulator core.
    pub core_build_id: Option<&'a str>,
    /// Engine version; callers normally use `ENGINE_VERSION`.
    pub engine_version: Option<&'a str>,
    /// Whether release signature policy must be enforced.
    pub release_build: bool,
    /// Highest identity contract the Engine understands; `None` means this
    /// build's [`IDENTITY_CONTRACT`]. Lets a test stand in for an older Engine
    /// (spec 014, T-17).
    pub identity_contract: Option<u32>,
}

/// Complete pack-validation report.
#[derive(Debug, Default, Clone)]
pub struct Report {
    /// Findings in validation order.
    pub findings: Vec<Finding>,
}

impl Report {
    /// Returns whether any finding prevents the pack from running.
    pub fn has_errors(&self) -> bool {
        self.findings.iter().any(|f| f.severity == Severity::Error)
    }
    /// Iterates over error findings.
    pub fn errors(&self) -> impl Iterator<Item = &Finding> {
        self.findings
            .iter()
            .filter(|f| f.severity == Severity::Error)
    }
    /// Iterates over advertencia findings.
    pub fn warnings(&self) -> impl Iterator<Item = &Finding> {
        self.findings
            .iter()
            .filter(|f| f.severity == Severity::Warning)
    }
    fn error(&mut self, code: &'static str, message: String) {
        self.findings.push(Finding {
            severity: Severity::Error,
            code,
            message,
        });
    }
    fn warn(&mut self, code: &'static str, message: String) {
        self.findings.push(Finding {
            severity: Severity::Warning,
            code,
            message,
        });
    }
    fn info(&mut self, code: &'static str, message: String) {
        self.findings.push(Finding {
            severity: Severity::Info,
            code,
            message,
        });
    }
    /// Iterates over informational recommendations.
    pub fn infos(&self) -> impl Iterator<Item = &Finding> {
        self.findings
            .iter()
            .filter(|f| f.severity == Severity::Info)
    }

    /// Serializes the report to stable JSON for tools and FFI consumers.
    pub fn to_json(&self) -> String {
        fn esc(s: &str) -> String {
            let mut o = String::with_capacity(s.len());
            for c in s.chars() {
                match c {
                    '"' => o.push_str("\\\""),
                    '\\' => o.push_str("\\\\"),
                    '\n' => o.push_str("\\n"),
                    c => o.push(c),
                }
            }
            o
        }
        let mut j = String::from("{\n  \"hallazgos\": [\n");
        for (i, f) in self.findings.iter().enumerate() {
            let sev = match f.severity {
                Severity::Error => "error",
                Severity::Warning => "advertencia",
                Severity::Info => "recomendacion",
            };
            j.push_str(&format!(
                "    {{\"severidad\": \"{}\", \"codigo\": \"{}\", \"mensaje\": \"{}\"}}{}\n",
                sev,
                f.code,
                esc(&f.message),
                if i + 1 < self.findings.len() { "," } else { "" }
            ));
        }
        j.push_str(&format!(
            "  ],\n  \"errores\": {},\n  \"advertencias\": {},\n  \"recomendaciones\": {},\n  \"valido\": {}\n}}\n",
            self.errors().count(), self.warnings().count(), self.infos().count(),
            if self.has_errors() { "false" } else { "true" }));
        j
    }
}

// -- Manifest tolerante ------------------------------------------------------
// TODO opcional, incluido lo que `AyArchive` exige. Un manifest al que le falta
// `nombre` es un hallazgo que hay que REPORTAR, no un parseo que falla y deja al
// usuario con «no se pudo abrir el pack».

#[derive(Deserialize, Default)]
struct LaxPack {
    name: Option<String>,
    ///  los tres que un catálogo necesita y que el validador de sesión no
    /// miraba porque no le hacían falta para CORRER el pack.
    author: Option<String>,
    description: Option<String>,
    license: Option<String>,
    version: Option<String>,
    game_id: Option<String>,
    ayther_min: Option<String>,
    schema: Option<u32>,
    format: Option<u32>,
}

#[derive(Deserialize, Default)]
struct LaxCompat {
    rom_crc32: Option<String>,
    platform: Option<String>,
    core_min: Option<String>,
}

#[derive(Deserialize, Default)]
struct LaxSystems {
    #[serde(default)]
    included: Vec<String>,
}

#[derive(Deserialize, Default)]
struct LaxManifest {
    #[serde(default)]
    pack: LaxPack,
    #[serde(default)]
    compat: Option<LaxCompat>,
    #[serde(default)]
    systems: Option<LaxSystems>,
    /// `[identity]`: leída sin tipos fijos para que un valor raro nunca impida
    /// leer el resto del manifest.
    #[serde(default)]
    identity: Option<toml::Value>,
}

/// "1.2.3" → (1,2,3). Lo que no parsea vale 0, así que una versión rara nunca
/// bloquea por accidente — el hallazgo lo genera la comparación, no el parseo.
fn semver(s: &str) -> (u32, u32, u32) {
    let mut it = s
        .trim()
        .split('.')
        .map(|p| p.trim().parse::<u32>().unwrap_or(0));
    (
        it.next().unwrap_or(0),
        it.next().unwrap_or(0),
        it.next().unwrap_or(0),
    )
}

// ---------------------------------------------------------------------------
// El GRADO de compatibilidad
// ---------------------------------------------------------------------------
//
// La misma pregunta se hace en tres lugares —el SDK antes de correr, Play antes
// de lanzar, el Hub antes de dejar descargar— y la peor forma de contestarla es
// tres veces. Esto es la ÚNICA implementación: deriva el grado del informe que
// ya produce `validate_path`, así que agregar una regla de validación mueve el
// grado en los tres lados a la vez, sin que nadie tenga que acordarse.
//
// LOS CUATRO GRADOS NO SON TRES NIVELES DE ERROR MÁS UNO BUENO. La distinción
// que sostiene la matriz es entre «se comprobó y está bien» y «no se pudo
// comprobar»: un pack que declara compatibilidad con una ROM cuyo CRC nadie
// aportó no es compatible ni incompatible — es **experimental**, y decirle
// «exacta» sería afirmar algo que no se midió. Es la misma doctrina que la
// ficha del pack en Play (declarado ≠ verificado).
//
// Por eso `Exact` exige contexto COMPLETO. Un consumidor que no sabe el CRC de
// la ROM del usuario no puede obtener «exacta» ni queriendo, y eso es una
// propiedad, no una limitación: la métrica del Hub («incompatibilidades
// bloqueadas antes de descargar = 100 %») se apoya en que nadie pueda decir
// «exacta» sin haber mirado.

/// Returns whether a finding code affects pack/session compatibility.
///
/// Keeping the classification in one place ensures all consumers assign the
/// same compatibility grado.
pub fn affects_compatibility(code: &str) -> bool {
    // El contrato de identidad cambia qué significan los hashes del pack.
    code == "pack.identity_contract_too_new"
        // Spec 014 (R-23): a contract 2 pack that breaks its identity rules
        // or limits is not recognized as authored, so it must not load.
        || code.starts_with("pack.identity.")
        || code.starts_with("pack.limit.")
        || matches!(
            code.split('.').next().unwrap_or(""),
            // La sesión concreta: la ROM, la plataforma, el core, el motor.
            "rom" | "platform" | "core" | "engine" | "format" | "schema" | "systems"
        // El pack como ARCHIVO: si esto falla, no hay nada que correr.
        | "manifest" | "integrity" | "catalog" | "zip" | "io" | "signature"
        )
}

/// Compatibility grado between a pack and a concrete runtime session.
///
/// Declaration order is best to worst and forms part of the comparison contract.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub enum CompatGrade {
    /// Every declared requirement was verified and matched.
    Exact,
    /// Verified and usable, with warnings but no blocking errors.
    Warnings,
    /// Usability could not be fully verified because session context is missing.
    Experimental,
    /// At least one error prevents the pack from running in this session.
    Incompatible,
}

impl CompatGrade {
    /// Returns the stable identifier used by JSON and external APIs.
    pub fn id(self) -> &'static str {
        match self {
            CompatGrade::Exact => "exact",
            CompatGrade::Warnings => "warnings",
            CompatGrade::Experimental => "experimental",
            CompatGrade::Incompatible => "incompatible",
        }
    }
    /// Returns whether the pack may be attempted in the current session.
    ///
    /// Only [`CompatGrade::Incompatible`] blocks execution.
    pub fn runnable(self) -> bool {
        self != CompatGrade::Incompatible
    }
}

/// Compatibility grado together with its rationale and supporting report.
#[derive(Debug, Clone)]
pub struct CompatVerdict {
    /// Overall compatibility classification.
    pub grade: CompatGrade,
    /// Human-readable rationale; never empty.
    pub reason: String,
    /// Names of session facts that were unavailable for verification.
    pub unverified: Vec<&'static str>,
    /// Detailed findings that support the verdict.
    pub report: Report,
}

impl CompatVerdict {
    /// Serializes the verdict and its full report to stable JSON.
    pub fn to_json(&self) -> String {
        fn esc(s: &str) -> String {
            s.replace('\\', "\\\\").replace('\"', "\\\"")
        }
        let unv: Vec<String> = self
            .unverified
            .iter()
            .map(|u| format!("\"{}\"", u))
            .collect();
        format!(
            "{{\"grado\":\"{}\",\"ejecutable\":{},\"motivo\":\"{}\",\
             \"sin_verificar\":[{}],\"informe\":{}}}",
            self.grade.id(),
            self.grade.runnable(),
            esc(&self.reason),
            unv.join(","),
            self.report.to_json()
        )
    }
}

/// Computes the compatibility grado of a pack for one runtime session.
///
/// The function validates archive metadata without loading the pack for play.
pub fn compat_grade(path: &str, ctx: &SessionCtx) -> CompatVerdict {
    let report = validate_path(path, ctx);

    // Lo que el CALLER no aportó. Se mira el contexto y no el informe: un
    // hallazgo puede faltar porque el pack no exige ese requisito, y ahí no
    // haber aportado el dato no es una laguna. Lo que hace falta comprobar lo
    // decide el pack; lo que se pudo comprobar, el contexto.
    let mut unverified: Vec<&'static str> = Vec::new();
    if ctx.rom_crc32.is_none() {
        unverified.push("rom_crc32");
    }
    if ctx.platform.is_none() {
        unverified.push("platform");
    }
    if ctx.core_build_id.is_none() {
        unverified.push("core_build_id");
    }

    // Sólo los hallazgos de COMPATIBILIDAD: los de publicación (autor,
    // licencia, procedencia, `assets/` vacío) dicen «no está listo para
    // publicar», no «no corre con tu ROM». Mezclarlos degradaría el grado de un
    // pack que anda perfecto y entrenaría a ignorarlo.
    let n_err = report
        .errors()
        .filter(|f| affects_compatibility(f.code))
        .count();
    let n_warn = report
        .warnings()
        .filter(|f| affects_compatibility(f.code))
        .count();

    // El ORDEN de las ramas es el contrato. Un error gana sobre cualquier cosa
    // que no se haya podido comprobar: si ya sabemos que no corre, decir
    // «experimental» sería suavizar un no.
    let (grade, reason) = if n_err > 0 {
        let first_message = report
            .errors()
            .find(|f| affects_compatibility(f.code))
            .map(|f| f.message.clone())
            .unwrap_or_default();
        (
            CompatGrade::Incompatible,
            format!(
                "{} error(es) impiden usar el pack en esta sesión: {}",
                n_err, first_message
            ),
        )
    } else if !unverified.is_empty() {
        (
            CompatGrade::Experimental,
            format!(
                "no se pudo comprobar: {}. Se puede intentar; que ande no está \
                  verificado",
                unverified.join(", ")
            ),
        )
    } else if n_warn > 0 {
        (
            CompatGrade::Warnings,
            format!("compatible con {} advertencia(s): algo va a faltar", n_warn),
        )
    } else {
        (
            CompatGrade::Exact,
            "todo lo que el pack exige se comprobó y coincide".to_string(),
        )
    };

    CompatVerdict {
        grade,
        reason,
        unverified,
        report,
    }
}

/// Validates an `.ay` archivo without opening it for play.
///
/// Every failure becomes a structured finding in the returned report.
pub fn validate_path(path: &str, ctx: &SessionCtx) -> Report {
    let mut r = Report::default();

    let file = match std::fs::File::open(path) {
        Ok(f) => f,
        Err(e) => {
            r.error("io", format!("no se pudo abrir '{}': {}", path, e));
            return r;
        }
    };
    let archive_size = match file.metadata() {
        Ok(metadata) => metadata.len(),
        Err(e) => {
            r.error("io", format!("no se pudo medir el pack '{}': {}", path, e));
            return r;
        }
    };
    if let Err(e) = validate_archive_size(archive_size) {
        r.error("security.policy", e.to_string());
        return r;
    }
    let mut zip = match zip::ZipArchive::new(file) {
        Ok(z) => z,
        Err(e) => {
            r.error("zip", format!("no es un .ay legible (ZIP inválido): {}", e));
            return r;
        }
    };

    let mut central_entries = Vec::with_capacity(zip.len());
    for i in 0..zip.len() {
        let entry = match zip.by_index_raw(i) {
            Ok(entry) => entry,
            Err(e) => {
                r.error(
                    "zip",
                    format!("el directorio central del pack no se puede leer: {e}"),
                );
                return r;
            }
        };
        if !entry.is_dir() {
            let name = match entry.name() {
                Ok(name) => name.into_owned(),
                Err(e) => {
                    r.error(
                        "zip",
                        format!("el directorio central del pack no se puede leer: {e}"),
                    );
                    return r;
                }
            };
            central_entries.push((name, entry.size(), entry.compressed_size()));
        }
    }
    if let Err(e) = validate_archive_metadata(
        archive_size,
        zip.len(),
        central_entries
            .iter()
            .map(|(path, size, compressed)| EntryMetadata {
                path,
                uncompressed_size: *size,
                compressed_size: *compressed,
            }),
    ) {
        r.error("security.policy", e.to_string());
        return r;
    }
    let names: Vec<String> = central_entries
        .into_iter()
        .map(|(path, _, _)| path)
        .collect();

    // -- manifest.toml -------------------------------------------------------
    let mut manifest_txt = String::new();
    match zip.by_name("manifest.toml") {
        Ok(mut e) => {
            let _ = e.read_to_string(&mut manifest_txt);
        }
        Err(_) => {
            r.error(
                "manifest.missing",
                "el pack no trae manifest.toml — no hay forma de saber \
                     de qué juego es"
                    .to_string(),
            );
            return r; // sin manifest no queda nada que comparar
        }
    }
    let m: LaxManifest = match toml::from_str(&manifest_txt) {
        Ok(m) => m,
        Err(e) => {
            r.error(
                "manifest.malformed",
                format!("manifest.toml no se puede leer: {}", e),
            );
            return r;
        }
    };

    // -- formato del contenedor ----------------------------------------------
    // A future container may change the meaning of the remaining manifest, so
    // do not derive secondary findings from fields this build cannot interpret.
    let format = m.pack.format.unwrap_or(1);
    if format > PACK_FORMAT {
        r.error(
            "format.newer",
            format!(
                "el pack declara formato de contenedor {} y este AYTHER entiende hasta {} \
                 — hay que actualizar",
                format, PACK_FORMAT
            ),
        );
        return r;
    }

    // -- esquema -------------------------------------------------------------
    let schema = m.pack.schema.unwrap_or(1);
    if schema > MANIFEST_SCHEMA {
        r.error(
            "schema.newer",
            format!(
                "el pack declara esquema {} y este AYTHER entiende hasta {} \
                     — hay que actualizar",
                schema, MANIFEST_SCHEMA
            ),
        );
    }

    // -- contrato de identidad (RF-10.7) -------------------------------------
    // `[emulator]` es informativa y no se lee aquí: nunca rechaza. Solo el
    // contrato de identidad puede rechazar, y solo si es mayor que el nuestro.
    let supported_contract = ctx.identity_contract.unwrap_or(IDENTITY_CONTRACT);
    let declared_contract = m
        .identity
        .as_ref()
        .and_then(|i| i.get("contract"))
        .and_then(toml::Value::as_integer);
    if let Some(contract) = declared_contract
        && contract > i64::from(supported_contract)
    {
        r.error(
            "pack.identity_contract_too_new",
            format!(
                "el pack se horneó con el contrato de identidad {} y este AYTHER entiende \
                 hasta {} — hay que actualizar",
                contract, supported_contract
            ),
        );
    }
    // Spec 014 (RF-16.5): a contract 2 pack this Engine understands is
    // recognized with the v2 rules, so they are validated below.
    let identity_v2 =
        declared_contract.is_some_and(|c| c >= 2 && c <= i64::from(supported_contract));

    // -- campos obligatorios -------------------------------------------------
    if m.pack.name.as_deref().unwrap_or("").is_empty() {
        r.error("pack.nombre", "el manifest no declara `nombre`".to_string());
    }
    if m.pack.version.as_deref().unwrap_or("").is_empty() {
        r.warn(
            "pack.version",
            "el manifest no declara `version`".to_string(),
        );
    }
    if m.pack.game_id.as_deref().unwrap_or("").is_empty() {
        r.warn(
            "pack.game_id",
            "el manifest no declara `game_id`: los mensajes de error no van a \
             poder nombrar el juego"
                .to_string(),
        );
    }
    if let (Some(game_id), Some(actual)) = (m.pack.game_id.as_deref(), ctx.rom_crc32)
        && let Some(declared) = game_id.strip_prefix("crc32:")
    {
        match u32::from_str_radix(declared, 16) {
            Ok(value) if value == actual => {}
            Ok(_) => r.error(
                "rom.game_id_mismatch",
                format!("pack game_id {game_id} does not match the loaded ROM"),
            ),
            Err(_) => r.error(
                "rom.game_id_invalid",
                format!("pack game_id {game_id} has an invalid CRC-32"),
            ),
        }
    }

    // -- versión mínima de AYTHER --------------------------------------------
    let engine = ctx.engine_version.unwrap_or(ENGINE_VERSION);
    if let Some(min) = m.pack.ayther_min.as_deref()
        && semver(min) > semver(engine)
    {
        r.error(
            "engine.too_old",
            format!(
                "el pack pide AYTHER {} o superior y este es {}",
                min, engine
            ),
        );
    }

    // -- compatibilidad de ROM y plataforma ----------------------------------
    let compat = m.compat.unwrap_or_default();

    match (compat.rom_crc32.as_deref(), ctx.rom_crc32) {
        (Some(decl), Some(actual)) => {
            let d = u32::from_str_radix(decl.trim().trim_start_matches("0x"), 16);
            match d {
                Ok(d) if d == actual => {}
                Ok(d) => r.error(
                    "rom.mismatch",
                    format!(
                        "el pack se horneó para la ROM {:08x} y la sesión \
                             tiene {:08x} — es de otro juego (o de otra \
                             revisión)",
                        d, actual
                    ),
                ),
                Err(_) => r.warn(
                    "rom.unreadable",
                    format!("`compat.rom_crc32` no es hexadecimal: '{}'", decl),
                ),
            }
        }
        // Declarado y la sesión no lo sabe, o al revés: no se puede verificar.
        // Es una advertencia y no un error — decirlo es lo que evita que el
        // silencio se lea como «verificado».
        (Some(_), None) => r.warn(
            "rom.unverified",
            "el pack declara una ROM pero la sesión no dice cuál cargó: no se \
             pudo verificar que coincidan"
                .to_string(),
        ),
        (None, _) => r.warn(
            "rom.undeclared",
            "el pack no declara contra qué ROM se horneó: si es de otro juego, \
             se va a notar recién al jugarlo"
                .to_string(),
        ),
    }

    if let (Some(decl), Some(actual)) = (compat.platform.as_deref(), ctx.platform)
        && !decl.eq_ignore_ascii_case(actual)
    {
        r.error(
            "platform.mismatch",
            format!("el pack es de {} y la sesión es {}", decl, actual),
        );
    }

    // El core se compara por IGUALDAD y no por orden: un `build_id` no es una
    // versión ordenable. Por eso es advertencia — que sea otro no prueba que no
    // funcione, sólo que no es contra el que se horneó.
    if let (Some(decl), Some(actual)) = (compat.core_min.as_deref(), ctx.core_build_id)
        && decl != actual
    {
        r.warn(
            "core.different",
            format!(
                "el pack se horneó con el core '{}' y este es '{}'",
                decl, actual
            ),
        );
    }

    // -- subsistemas que este build no conoce --------------------------------
    // Degradación opcional, no error: el pack trae algo que este AYTHER no sabe
    // aplicar, y todo lo demás sigue sirviendo.
    if let Some(sys) = m.systems {
        for s in &sys.included {
            if !crate::archive_vfs::SUBSYSTEMS.iter().any(|k| k == s) {
                r.warn(
                    "systems.unknown",
                    format!(
                        "el pack trae el subsistema '{}', que este AYTHER \
                             no sabe aplicar",
                        s
                    ),
                );
            }
        }
    }

    // -- firma e integridad --------------------------------------------------
    let signed = names.iter().any(|n| n == "signature.bin");
    if !signed {
        if ctx.release_build {
            r.error(
                "signature.missing",
                "el pack no está firmado y este es un build de release".to_string(),
            );
        } else {
            r.warn(
                "signature.missing",
                "el pack no está firmado (se acepta sólo en builds de \
                 desarrollo)"
                    .to_string(),
            );
        }
    }

    // integrity.toml: que cada entrada declarada EXISTA. No se verifican los
    // hashes acá —eso es leer el pack entero, y esta función tiene que ser
    // barata para poder correr antes de cada sesión—; el hash por entrada lo
    // verifica la lectura, que es donde importa.
    if names.iter().any(|n| n == "integrity.toml") {
        let mut txt = String::new();
        if let Ok(mut e) = zip.by_name("integrity.toml") {
            let _ = e.read_to_string(&mut txt);
        }
        #[derive(Deserialize, Default)]
        struct LaxEntry {
            path: String,
        }
        #[derive(Deserialize, Default)]
        struct LaxIntegrity {
            #[serde(default)]
            entry: Vec<LaxEntry>,
        }
        match toml::from_str::<LaxIntegrity>(&txt) {
            Ok(idx) => {
                if idx.entry.len() > MAX_ENTRY_COUNT {
                    r.error(
                        "security.policy",
                        format!(
                            "integrity.toml declara {} entradas; el máximo es {MAX_ENTRY_COUNT}",
                            idx.entry.len()
                        ),
                    );
                    return r;
                }
                let mut indexed_paths = HashSet::with_capacity(idx.entry.len());
                for entry in &idx.entry {
                    if let Err(e) = validate_canonical_logical_path(&entry.path) {
                        r.error("security.policy", e.to_string());
                        return r;
                    }
                    if matches!(entry.path.as_str(), "integrity.toml" | "signature.bin")
                        || !indexed_paths.insert(entry.path.to_ascii_lowercase())
                    {
                        r.error(
                            "security.policy",
                            format!(
                                "integrity.toml repite o intenta indexar una ruta reservada: '{}'",
                                entry.path
                            ),
                        );
                        return r;
                    }
                }
                let missing: Vec<&str> = idx
                    .entry
                    .iter()
                    .map(|e| e.path.as_str())
                    .filter(|p| !names.iter().any(|n| n == p))
                    .collect();
                if !missing.is_empty() {
                    r.error(
                        "integrity.missing_entry",
                        format!(
                            "el índice firmado declara {} archivo(s) que no \
                                 están en el pack (el primero: '{}')",
                            missing.len(),
                            missing[0]
                        ),
                    );
                }
            }
            Err(e) => r.error(
                "integrity.malformed",
                format!("integrity.toml no se puede leer: {}", e),
            ),
        }
    } else {
        r.warn(
            "integrity.legacy",
            "pack legacy sin integrity.toml: se verifica entero al abrir, no \
             por asset"
                .to_string(),
        );
    }

    // -- reglas de identidad del contrato 2 (spec 014, RF-16.8, R-23) -------
    // The Engine rejects a contract 2 pack whose recognition elements break
    // the v2 rules, whoever baked it (RNF-5). The Drawings come from
    // elements.toml or, in a pack without it, plane_sets.toml — the same
    // document the session reads.
    if identity_v2 {
        let mut read = |name: &str| -> Option<String> {
            if !names.iter().any(|n| n == name) {
                return None;
            }
            let mut txt = String::new();
            zip.by_name(name)
                .map(|mut e| e.read_to_string(&mut txt))
                .ok()
                .map(|_| txt)
        };
        let drawings = read("elements.toml").or_else(|| read("plane_sets.toml"));
        let poses = read("pose_substitutions.toml");
        for f in validate_identity_v2(drawings.as_deref(), poses.as_deref()) {
            r.error(f.code, f.message);
        }
    }

    // --  los chequeos de AUTORÍA -------------------------------------
    //
    // Los de arriba contestan «¿este pack corre en ESTA sesión?». Estos otros
    // contestan «¿este pack está listo para publicarse?», que es la pregunta
    // que un autor tiene antes de subirlo y la que el Hub le va a contestar
    // después (HUB-EP03.2). Están acá y no en el Lab para que la respuesta sea
    // LA MISMA — un autor que pasa el validador del SDK no puede llevarse una
    // sorpresa estructural en la ingesta.
    //
    // Ninguno es error: un proyecto a medio hacer se tiene que poder empaquetar
    // y probar. Lo que no puede es publicarse creyendo que está completo.
    {
        // Metadatos que un catálogo necesita para mostrar el pack. Sin autor no
        // hay a quién atribuirle nada, y sin descripción la ficha queda vacía.
        if m.pack.author.as_deref().unwrap_or("").trim().is_empty() {
            r.warn(
                "meta.author",
                "el manifest no declara `author` — el pack no puede atribuirse \
                 a nadie"
                    .to_string(),
            );
        }
        if m.pack
            .description
            .as_deref()
            .unwrap_or("")
            .trim()
            .is_empty()
        {
            r.info(
                "meta.description",
                "sin `description`, la ficha del pack queda sin texto".to_string(),
            );
        }

        // LICENCIA. Es advertencia y no recomendación: sin licencia declarada,
        // quien lo descargue no sabe qué puede hacer con él — y eso no es un
        // detalle de presentación.
        let license = m.pack.license.as_deref().unwrap_or("").trim().to_string();
        if license.is_empty() {
            r.warn(
                "meta.license",
                "el manifest no declara `license`: nadie que lo descargue sabe \
                 qué puede hacer con el contenido"
                    .to_string(),
            );
        }

        // Require provenance when the license requires attribution. Declaring
        // CC BY without naming a recipient describes an unusable permission.
        let requires_attribution = license.to_uppercase().contains("BY");
        let has_credits = names.iter().any(|n| n == "credits.toml");
        if requires_attribution && !has_credits {
            r.error(
                "provenance.missing",
                format!(
                    "la licencia declarada ({}) exige atribución y el pack \
                         no trae credits.toml: es un permiso que nadie puede \
                         cumplir",
                    license
                ),
            );
        } else if !has_credits {
            r.info(
                "provenance.absent",
                "el pack no trae credits.toml: no se puede mostrar quién hizo \
                 cada cosa"
                    .to_string(),
            );
        }

        // ASSETS. Un pack cuyo único contenido es el manifest no sustituye
        // nada — se puede publicar, pero casi seguro no es lo que el autor
        // quiso.
        let assets = names.iter().filter(|n| n.starts_with("assets/")).count();
        if assets == 0 {
            r.warn(
                "assets.empty",
                "el pack no trae ninguna entrada bajo assets/: no sustituye \
                 nada"
                    .to_string(),
            );
        }

        // Los TOML del catálogo tienen que ser LEGIBLES. Uno roto no rompe el
        // pack —el motor lo saltea— pero se lleva en silencio todo lo que
        // declaraba, que es la peor forma de perder trabajo autorado.
        for cat in [
            "elements.toml",
            "acetatos.toml",
            "audio_events.toml",
            "panoramas.toml",
            "animations.toml",
            "credits.toml",
            "instruments.toml",
            "game_profile.toml",
            "entity_substitutions.toml",
            "pose_substitutions.toml",
            "tile_substitutions.toml",
            "plane_tile_substitutions.toml",
            "sprite_substitutions.toml",
        ] {
            if !names.iter().any(|n| n == cat) {
                continue;
            }
            let mut txt = String::new();
            if zip
                .by_name(cat)
                .map(|mut e| e.read_to_string(&mut txt))
                .is_err()
            {
                continue;
            }
            if toml::from_str::<toml::Value>(&txt).is_err() {
                r.error(
                    "catalog.malformed",
                    format!(
                        "{} no se puede leer como TOML: todo lo que declara \
                             se pierde en silencio",
                        cat
                    ),
                );
            }
        }

        // A malformed or dangling tile rule would otherwise be ignored by
        // the runtime after activation, leaving the author with a pack that
        // appears to load but cannot draw its requested replacement.
        for catalog in ["tile_substitutions.toml", "plane_tile_substitutions.toml"] {
            if !names.iter().any(|name| name == catalog) {
                continue;
            }
            let mut source = String::new();
            if zip
                .by_name(catalog)
                .map(|mut entry| entry.read_to_string(&mut source))
                .is_err()
            {
                r.error(
                    "tile.catalog_unreadable",
                    format!("{catalog} cannot be read"),
                );
                continue;
            }
            let Ok(document) = toml::from_str::<toml::Value>(&source) else {
                continue; // catalog.malformed reports the syntax error above.
            };
            let Some(rules) = document.get("sub").and_then(toml::Value::as_array) else {
                r.error(
                    "tile.rules_missing",
                    format!("{catalog} declares no [[sub]] rules"),
                );
                continue;
            };
            for (index, rule) in rules.iter().enumerate() {
                let hash = rule.get("hash").and_then(toml::Value::as_str).unwrap_or("");
                let hash_digits = hash.strip_prefix("0x").unwrap_or("");
                if hash_digits.is_empty() || u64::from_str_radix(hash_digits, 16).is_err() {
                    r.error(
                        "tile.hash_invalid",
                        format!("{catalog} [[sub]] #{index} has an invalid hash"),
                    );
                }
                let asset = rule
                    .get("asset")
                    .and_then(toml::Value::as_str)
                    .unwrap_or("");
                if validate_canonical_logical_path(asset).is_err() {
                    r.error(
                        "tile.asset_path_invalid",
                        format!("{catalog} [[sub]] #{index} has an invalid asset path"),
                    );
                    continue;
                }
                let entries: Vec<&String> = names
                    .iter()
                    .filter(|name| asset_entry_matches(name, asset))
                    .collect();
                if entries.is_empty() {
                    r.error("tile.asset_missing", format!("{catalog} [[sub]] #{index} references '{asset}', which is absent from the pack"));
                    continue;
                }
                if entries.iter().any(|entry| {
                    let mut head = Vec::new();
                    let read = zip
                        .by_name(entry)
                        .map(|e| e.take(64).read_to_end(&mut head))
                        .is_ok();
                    !read || !image_header_is_readable(entry, &head)
                }) {
                    r.error("tile.asset_unreadable", format!("{catalog} [[sub]] #{index} references '{asset}', which is not a readable image"));
                }
            }
        }

        // Spec 002 (R7, RF-2.2, RF-9.3): every pose of pose_substitutions.toml
        // names an asset the pack holds and can read. The engine skips a pose
        // without it — its originals stay drawn — so the author would never
        // see the replacement; the validator rejects it instead of letting it
        // go unnoticed.
        let mut poses_txt = String::new();
        if names.iter().any(|n| n == "pose_substitutions.toml")
            && zip
                .by_name("pose_substitutions.toml")
                .map(|mut e| e.read_to_string(&mut poses_txt))
                .is_ok()
            && let Ok(poses) = toml::from_str::<toml::Value>(&poses_txt)
        {
            let mut assets: Vec<String> = Vec::new();
            // Spec 018, RF-24: a technique this engine does not know is a
            // warning; what it brings of the previous level is still used.
            let mut unknown = 0usize;
            let mut is_unknown = |t: &toml::Value| {
                let u = t
                    .get("technique")
                    .is_some_and(|t| !crate::vram_sprite::is_known_pose_technique(t));
                unknown += usize::from(u);
                u
            };
            for pose in poses
                .get("pose")
                .and_then(|p| p.as_array())
                .into_iter()
                .flatten()
            {
                let asset_of = |t: &toml::Value| {
                    t.get("asset")
                        .and_then(|a| a.as_str())
                        .unwrap_or("")
                        .to_string()
                };
                // Optional files: absent is fine, named and missing is not.
                let named = |t: &toml::Value, key: &str| {
                    t.get(key)
                        .and_then(|a| a.as_str())
                        .filter(|a| !a.trim().is_empty())
                        .map(str::to_string)
                };
                if !is_unknown(pose) || pose.get("asset").is_some() {
                    assets.push(asset_of(pose));
                }
                assets.extend(named(pose, "zones"));
                for variant in pose
                    .get("variant")
                    .and_then(|v| v.as_array())
                    .into_iter()
                    .flatten()
                {
                    is_unknown(variant);
                    // A variant without `asset` draws the one of its pose.
                    if variant.get("asset").is_some() {
                        assets.push(asset_of(variant));
                    }
                    assets.extend(named(variant, "zones"));
                }
            }
            if unknown > 0 {
                r.warn(
                    "pose.technique_unknown",
                    format!(
                        "pose_substitutions.toml usa en {unknown} caso(s) una técnica \
                         que este motor no conoce: se dibuja con el nivel anterior"
                    ),
                );
            }
            for asset in assets {
                // The entries the engine can resolve the asset id to
                // (AyArchive::resolve): a region overlay, a tier, `assets/`
                // or the root.
                let entries: Vec<&String> = if asset.trim().is_empty() {
                    Vec::new()
                } else {
                    names
                        .iter()
                        .filter(|n| asset_entry_matches(n, &asset))
                        .collect()
                };
                if entries.is_empty() {
                    r.error(
                        "pose.asset_missing",
                        format!(
                            "pose_substitutions.toml asigna '{asset}', que no \
                             está en el pack: la pose no se aplica"
                        ),
                    );
                    continue;
                }
                let unreadable = entries.iter().any(|entry| {
                    let mut head = Vec::new();
                    let read = zip
                        .by_name(entry)
                        .map(|e| e.take(64).read_to_end(&mut head))
                        .is_ok();
                    !read || !image_header_is_readable(entry, &head)
                });
                if unreadable {
                    r.error(
                        "pose.asset_unreadable",
                        format!(
                            "pose_substitutions.toml asigna '{asset}', que no \
                             se puede leer como imagen: la pose no se aplica"
                        ),
                    );
                }
            }
        }
    }

    r
}

/// Whether archive entry `entry` is one the engine resolves asset `asset`
/// to: `asset` itself, `assets/<asset>`, or `<asset>` under a tier or region
/// overlay (`[assets/]tiers/<t>/`, `[assets/]locales/<r>/`).
fn asset_entry_matches(entry: &str, asset: &str) -> bool {
    if entry == asset {
        return true;
    }
    let rest = entry.strip_prefix("assets/").unwrap_or(entry);
    if rest == asset && rest.len() != entry.len() {
        return true;
    }
    ["tiers/", "locales/"].iter().any(|overlay| {
        rest.strip_prefix(overlay)
            .and_then(|r| r.split_once('/'))
            .is_some_and(|(_, path)| path == asset)
    })
}

/// Whether the first bytes of an asset read as an image (spec 002, R7): PNG
/// bytes (or a `.png` name) need the signature and an IHDR with a non-zero
/// size, a `.jpg`/`.jpeg` its SOI marker; any other asset only needs bytes.
fn image_header_is_readable(path: &str, head: &[u8]) -> bool {
    const SIGNATURE: [u8; 8] = [0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A];
    let lower = path.to_ascii_lowercase();
    if lower.ends_with(".png") || head.starts_with(&SIGNATURE) {
        let be32 =
            |at: usize| u32::from_be_bytes([head[at], head[at + 1], head[at + 2], head[at + 3]]);
        return head.len() >= 24
            && head[..8] == SIGNATURE
            && &head[12..16] == b"IHDR"
            && be32(16) > 0
            && be32(20) > 0;
    }
    if lower.ends_with(".jpg") || lower.ends_with(".jpeg") {
        return head.starts_with(&[0xFF, 0xD8, 0xFF]);
    }
    !head.is_empty()
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------
#[cfg(test)]
mod tests {
    use super::*;
    use crate::pack_builder::PackBuilder;

    fn bake(name: &str, manifest: &str) -> String {
        let dir = std::env::temp_dir().join("ay_validate_tests");
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join(format!("{}.ay", name));
        let mut b = PackBuilder::new();
        b.add_bytes("manifest.toml", manifest.as_bytes().to_vec());
        b.add_bytes("graphics/a.png", vec![0x89, 0x50, 0x4E, 0x47]);
        b.finish(true, &path).unwrap();
        path.to_str().unwrap().to_string()
    }

    const OK_MANIFEST: &str = r#"
[pack]
name         = "Test"
version    = "1.0.0"
game_id    = "crc32:7b905383"
ayther_min = "0.1.0"
schema     = 2

[compat]
rom_crc32 = "7b905383"
platform  = "megadrive"
"#;

    /// El caso bueno no genera NINGÚN error. Va primero porque un validador que
    /// se queja de todo es tan inútil como uno que no se queja de nada.
    #[test]
    fn valid_pack_has_no_errors() {
        let p = bake("ok", OK_MANIFEST);
        let ctx = SessionCtx {
            rom_crc32: Some(0x7b905383),
            platform: Some("megadrive"),
            ..Default::default()
        };
        let r = validate_path(&p, &ctx);
        assert!(!r.has_errors(), "hallazgos: {:?}", r.findings);
    }

    #[test]
    fn crc_game_id_must_match_loaded_rom() {
        let p = bake(
            "wrong_game_id",
            &OK_MANIFEST.replace(
                "game_id    = \"crc32:7b905383\"",
                "game_id    = \"crc32:00000000\"",
            ),
        );
        let ctx = SessionCtx {
            rom_crc32: Some(0x7b905383),
            ..Default::default()
        };
        let r = validate_path(&p, &ctx);
        assert!(
            r.errors()
                .any(|finding| finding.code == "rom.game_id_mismatch")
        );
    }

    /// Rejects a pack authored for a different game.
    #[test]
    fn wrong_rom_is_reported_as_error() {
        let p = bake("rom", OK_MANIFEST);
        let ctx = SessionCtx {
            rom_crc32: Some(0xDEADBEEF),
            ..Default::default()
        };
        let r = validate_path(&p, &ctx);
        assert!(r.has_errors());
        assert!(
            r.errors().any(|f| f.code == "rom.mismatch"),
            "hallazgos: {:?}",
            r.findings
        );
    }

    /// …y NO poder verificarlo es una advertencia, no un error. Si fuera error,
    /// ningún pack sin `rom_crc32` (todos los de antes de ) abriría.
    #[test]
    fn undeclared_rom_is_warning() {
        let p = bake(
            "without_rom",
            r#"
[pack]
name         = "Test"
version    = "1.0.0"
game_id    = "sonic2"
ayther_min = "0.1.0"
"#,
        );
        let ctx = SessionCtx {
            rom_crc32: Some(0x7b905383),
            ..Default::default()
        };
        let r = validate_path(&p, &ctx);
        assert!(!r.has_errors(), "hallazgos: {:?}", r.findings);
        assert!(r.warnings().any(|f| f.code == "rom.undeclared"));
    }

    #[test]
    fn old_engine_is_error() {
        let p = bake(
            "engine",
            r#"
[pack]
name         = "Del futuro"
version    = "1.0.0"
game_id    = "sonic2"
ayther_min = "99.0.0"
"#,
        );
        let r = validate_path(&p, &SessionCtx::default());
        assert!(
            r.errors().any(|f| f.code == "engine.too_old"),
            "hallazgos: {:?}",
            r.findings
        );
    }

    /// Spec 008 (TP-008.5, RF-6.2, RF-10.7): `[emulator]` es informativo y
    /// nunca rechaza un pack, ni siquiera mal formado; `[identity] contract`
    /// mayor que el que entiende este build sí rechaza.
    fn provenance_manifest(extra: &str) -> String {
        format!(
            r#"
[pack]
name       = "Procedencia"
version    = "1.0.0"
game_id    = "crc32:7b905383"
ayther_min = "0.1.0"
schema     = 2

[compat]
rom_crc32 = "7b905383"
platform  = "megadrive"

{extra}"#
        )
    }

    #[test]
    fn emulator_table_never_rejects() {
        for (name, extra) in [
            (
                "emu_ok",
                r#"[emulator]
id = "tessera"
version = "0.1.0"
determinism_contract = 7
"#,
            ),
            (
                "emu_future",
                r#"[emulator]
id = "otro"
futuro = true
"#,
            ),
            (
                "emu_garbage",
                r#"[emulator]
id = 5
version = [1, 2]
determinism_contract = "x"
"#,
            ),
            ("emu_empty", "[emulator]\n"),
        ] {
            let p = bake(name, &provenance_manifest(extra));
            let r = validate_path(&p, &SessionCtx::default());
            assert!(
                r.errors().next().is_none(),
                "{name}: [emulator] no puede rechazar: {:?}",
                r.findings
            );
        }
    }

    #[test]
    fn identity_contract_too_new_rejects() {
        let newer = IDENTITY_CONTRACT + 1;
        let p = bake(
            "identity_new",
            &provenance_manifest(&format!("[identity]\ncontract = {newer}\n")),
        );
        let r = validate_path(&p, &SessionCtx::default());
        assert!(
            r.errors()
                .any(|f| f.code == "pack.identity_contract_too_new"),
            "hallazgos: {:?}",
            r.findings
        );
        assert!(affects_compatibility("pack.identity_contract_too_new"));
        assert!(!affects_compatibility("pack.nombre"));
    }

    #[test]
    fn identity_contract_2_accepted_and_3_rejected() {
        let p2 = bake(
            "identity_v2",
            &provenance_manifest("[identity]\ncontract = 2\n"),
        );
        let r2 = validate_path(&p2, &SessionCtx::default());
        assert!(
            !r2.errors()
                .any(|f| f.code == "pack.identity_contract_too_new"),
            "contract 2 should not fail with pack.identity_contract_too_new: {:?}",
            r2.findings
        );

        let p3 = bake(
            "identity_v3",
            &provenance_manifest("[identity]\ncontract = 3\n"),
        );
        let r3 = validate_path(&p3, &SessionCtx::default());
        assert!(
            r3.errors()
                .any(|f| f.code == "pack.identity_contract_too_new"),
            "contract 3 must fail with pack.identity_contract_too_new: {:?}",
            r3.findings
        );
    }

    #[test]
    fn identity_contract_equal_or_absent_is_fine() {
        for (name, extra) in [
            (
                "identity_eq",
                format!("[identity]\ncontract = {IDENTITY_CONTRACT}\n"),
            ),
            ("identity_old", "[identity]\ncontract = 0\n".to_string()),
            ("identity_none", String::new()),
        ] {
            let p = bake(name, &provenance_manifest(&extra));
            let r = validate_path(&p, &SessionCtx::default());
            assert!(
                r.errors().next().is_none(),
                "{name}: sin error esperado: {:?}",
                r.findings
            );
        }
    }

    /// Un esquema más nuevo se REPORTA en vez de reventar. Es la diferencia
    /// entre esta función y `AyArchive::open`, que devuelve None sin explicar.
    #[test]
    fn newer_schema_is_reported_without_crash() {
        let p = bake(
            "schema",
            &format!(
                r#"
[pack]
name         = "Del futuro"
version    = "1.0.0"
game_id    = "sonic2"
schema     = {}
"#,
                MANIFEST_SCHEMA + 1
            ),
        );
        let r = validate_path(&p, &SessionCtx::default());
        assert!(
            r.errors().any(|f| f.code == "schema.newer"),
            "hallazgos: {:?}",
            r.findings
        );
    }

    #[test]
    fn newer_format_is_reported_as_incompatible() {
        let p = bake(
            "format",
            &format!(
                r#"
[pack]
name       = "Future container"
version    = "9.0.0"
game_id    = "sonic2"
format     = {}
"#,
                PACK_FORMAT + 1
            ),
        );
        let verdict = compat_grade(&p, &SessionCtx::default());
        assert_eq!(verdict.grade, CompatGrade::Incompatible);
    }

    #[test]
    fn format_diagnostic_takes_priority_over_schema() {
        let p = bake(
            "format_before_schema",
            &format!(
                r#"
[pack]
name       = "Future container and schema"
version    = "9.0.0"
game_id    = "sonic2"
format     = {}
schema     = {}
"#,
                PACK_FORMAT + 1,
                MANIFEST_SCHEMA + 1
            ),
        );
        let r = validate_path(&p, &SessionCtx::default());
        let error_codes: Vec<_> = r.errors().map(|f| f.code).collect();
        assert_eq!(error_codes, vec!["format.newer"]);
    }

    /// Un subsistema desconocido NO impide correr: es degradación opcional, y
    /// tratarla como error dejaría fuera packs perfectamente usables.
    #[test]
    fn unknown_subsystem_is_warning() {
        let p = bake(
            "sys",
            r#"
[pack]
name         = "Test"
version    = "1.0.0"
game_id    = "sonic2"
schema     = 2

[systems]
included = ["sprites", "holograma"]
"#,
        );
        let r = validate_path(&p, &SessionCtx::default());
        assert!(!r.has_errors(), "hallazgos: {:?}", r.findings);
        assert!(r.warnings().any(|f| f.code == "systems.unknown"));
    }

    /// Un archivo que no es un pack no puede tirar la sesión: sale como
    /// hallazgo, igual que todo lo demás.
    #[test]
    fn arbitrary_file_does_not_crash() {
        let dir = std::env::temp_dir().join("ay_validate_tests");
        std::fs::create_dir_all(&dir).unwrap();
        let p = dir.join("basura.ay");
        std::fs::write(&p, b"esto no es un zip").unwrap();
        let r = validate_path(p.to_str().unwrap(), &SessionCtx::default());
        assert!(r.has_errors());
        assert!(
            r.errors().any(|f| f.code == "zip"),
            "hallazgos: {:?}",
            r.findings
        );
    }

    #[test]
    fn missing_pack_does_not_crash() {
        let r = validate_path("no/existe/nada.ay", &SessionCtx::default());
        assert!(r.errors().any(|f| f.code == "io"));
    }
    // -- El grado de compatibilidad ----------------------------------
    //
    // Lo que estos casos fijan no es «hay cuatro valores» sino la distinción
    // que sostiene la matriz: comprobado-y-bien contra no-se-pudo-comprobar.
    // Un enum de cuatro variantes donde `Experimental` nunca sale es un enum
    // de tres.

    fn complete_context<'a>() -> SessionCtx<'a> {
        SessionCtx {
            rom_crc32: Some(0x7b90_5383),
            platform: Some("megadrive"),
            core_build_id: Some("test-build"),
            engine_version: None,
            release_build: false,
            identity_contract: None,
        }
    }

    /// Contexto completo y sin hallazgos: exacta. Es el único camino a `Exact`,
    /// y por eso va primero.
    #[test]
    fn complete_clean_context_is_exact() {
        let p = bake("grade_exact", OK_MANIFEST);
        let v = compat_grade(&p, &complete_context());
        assert_eq!(
            v.grade,
            CompatGrade::Exact,
            "motivo: {} · {:?}",
            v.reason,
            v.report.findings
        );
        assert!(v.unverified.is_empty());
        assert!(v.grade.runnable());
        assert!(
            !v.reason.is_empty(),
            "un grado sin motivo obliga a inventar el texto"
        );
    }

    /// EL CASO QUE DA SENTIDO A LA MATRIZ: el mismo pack, el mismo veredicto de
    /// validación, y sin el CRC de la ROM baja a experimental. Nadie puede
    /// decir «exacta» sin haber mirado — de eso depende la métrica del Hub
    /// «incompatibilidades bloqueadas antes de descargar = 100 %».
    #[test]
    fn missing_context_is_experimental() {
        let p = bake("grade_exp", OK_MANIFEST);
        let v = compat_grade(
            &p,
            &SessionCtx {
                rom_crc32: None,
                ..complete_context()
            },
        );
        assert_eq!(v.grade, CompatGrade::Experimental);
        assert!(
            v.unverified.contains(&"rom_crc32"),
            "y DICE qué falta, para que el consumidor pueda pedirlo"
        );
        assert!(v.grade.runnable(), "experimental se puede intentar");

        // Sin nada de contexto, las tres cosas quedan sin verificar.
        let v2 = compat_grade(&p, &SessionCtx::default());
        assert_eq!(v2.grade, CompatGrade::Experimental);
        assert_eq!(v2.unverified.len(), 3);
    }

    /// Un error gana sobre cualquier cosa que no se haya podido comprobar: si
    /// ya sabemos que no corre, decir «experimental» sería suavizar un no.
    #[test]
    fn error_overrides_unverified_state() {
        let p = bake("grade_bad", OK_MANIFEST);
        // ROM que no es la del pack Y sin plataforma ni core: hay error y hay
        // cosas sin verificar a la vez.
        let v = compat_grade(
            &p,
            &SessionCtx {
                rom_crc32: Some(0xDEAD_BEEF),
                ..SessionCtx::default()
            },
        );
        assert_eq!(v.grade, CompatGrade::Incompatible);
        assert!(!v.grade.runnable(), "incompatible es el único que bloquea");
        assert!(v.report.errors().any(|f| f.code == "rom.mismatch"));
        // El motivo nombra el primer error, no un texto genérico.
        assert!(v.reason.len() > 20);
    }

    /// El orden del enum es contrato: un consumidor compara grados para decidir
    /// («<= Warnings» = se puede jugar sin sorpresas grandes).
    #[test]
    fn grades_are_ordered_best_to_worst() {
        assert!(CompatGrade::Exact < CompatGrade::Warnings);
        assert!(CompatGrade::Warnings < CompatGrade::Experimental);
        assert!(CompatGrade::Experimental < CompatGrade::Incompatible);
    }

    /// El JSON lleva el grado, si se puede correr, el motivo, lo que faltó y el
    /// informe entero — para que una herramienta no tenga que validar dos veces.
    #[test]
    fn json_is_stable_and_contains_report() {
        let p = bake("grade_json", OK_MANIFEST);
        let j = compat_grade(&p, &SessionCtx::default()).to_json();
        assert!(j.contains("\"grado\":\"experimental\""));
        assert!(j.contains("\"ejecutable\":true"));
        assert!(j.contains("\"rom_crc32\""));
        assert!(j.contains("\"informe\":"));
        // Y es JSON de verdad: las comillas del motivo van escapadas.
        assert_eq!(j.matches("{").count(), j.matches("}").count());
    }

    /// Los cuatro ids son estables y distintos: son lo que las herramientas
    /// comparan, y dos iguales harían indistinguibles dos grados.
    #[test]
    fn four_grade_ids_are_distinct() {
        let ids = [
            CompatGrade::Exact.id(),
            CompatGrade::Warnings.id(),
            CompatGrade::Experimental.id(),
            CompatGrade::Incompatible.id(),
        ];
        let mut u = ids.to_vec();
        u.sort();
        u.dedup();
        assert_eq!(u.len(), 4);
    }
}

// ---------------------------------------------------------------------------
// — las fixtures ROTAS A PROPÓSITO
//
// Each failure uses its own stable code instead of a generic invalid-pack result,
// so authors can repair the specific defect without rebuilding blindly.
//
// Cada caso rompe UNA cosa sobre un pack que por lo demás está sano — con dos
// roturas a la vez no se sabe cuál produjo el hallazgo. Y el primer test fija
// el CONTROL: el pack sano no produce ningún error, así que un hallazgo en los
// otros es de la rotura y no del molde.
// ---------------------------------------------------------------------------
#[cfg(test)]
mod broken_fixtures {
    use super::*;
    use std::io::Write as _;

    const VALID_MANIFEST: &str = r#"
[pack]
name = "Pack Sano"
version = "1.0.0"
game_id = "juego"
ayther_min = "0.1.0"
schema = 2
author = "Alguien"
description = "Un pack de prueba"
license = "CC0-1.0"

[regions]
default = "NTSC"
supported = ["NTSC"]
"#;

    /// Escribe un `.ay` con las entradas dadas. Sin firmar y sin
    /// `integrity.toml` salvo que se pidan: lo que se prueba acá es el
    /// VALIDADOR, no el sellado.
    fn pack(dir: &std::path::Path, name: &str, entries: &[(&str, &[u8])]) -> String {
        let path = dir.join(name);
        let f = std::fs::File::create(&path).unwrap();
        let mut z = zip::ZipWriter::new(f);
        let opts: zip::write::FileOptions<()> = zip::write::FileOptions::default();
        for (n, d) in entries {
            z.start_file(*n, opts).unwrap();
            z.write_all(d).unwrap();
        }
        z.finish().unwrap();
        path.to_string_lossy().into_owned()
    }

    fn valid_pack(dir: &std::path::Path, name: &str) -> String {
        pack(
            dir,
            name,
            &[
                ("manifest.toml", VALID_MANIFEST.as_bytes()),
                ("assets/a.png", &[1, 2, 3]),
            ],
        )
    }

    fn codes(r: &Report) -> Vec<&'static str> {
        r.findings.iter().map(|f| f.code).collect()
    }

    /// EL CONTROL. Sin esto, los tests de abajo pasarían aunque el validador
    /// marcara todo mal siempre.
    #[test]
    fn valid_pack_fixture_has_no_errors() {
        let d = tempfile::tempdir().unwrap();
        let r = validate_path(&valid_pack(d.path(), "sano.ay"), &SessionCtx::default());
        assert!(
            !r.has_errors(),
            "el pack sano no puede dar errores: {:?}",
            codes(&r)
        );
    }

    #[test]
    fn missing_manifest() {
        let d = tempfile::tempdir().unwrap();
        let p = pack(d.path(), "sin_manifest.ay", &[("assets/a.png", &[1])]);
        let r = validate_path(&p, &SessionCtx::default());
        assert!(codes(&r).contains(&"manifest.missing"), "{:?}", codes(&r));
    }

    #[test]
    fn invalid_toml() {
        let d = tempfile::tempdir().unwrap();
        let p = pack(
            d.path(),
            "roto.ay",
            &[("manifest.toml", b"esto no [[[ es toml")],
        );
        let r = validate_path(&p, &SessionCtx::default());
        assert!(codes(&r).contains(&"manifest.malformed"), "{:?}", codes(&r));
    }

    /// Rejects a license that requires attribution when no contributor exists.
    #[test]
    fn missing_required_provenance() {
        let d = tempfile::tempdir().unwrap();
        let man = VALID_MANIFEST.replace("CC0-1.0", "CC-BY-4.0");
        let p = pack(
            d.path(),
            "sin_creditos.ay",
            &[("manifest.toml", man.as_bytes()), ("assets/a.png", &[1])],
        );
        let r = validate_path(&p, &SessionCtx::default());
        assert!(codes(&r).contains(&"provenance.missing"), "{:?}", codes(&r));
        assert!(r.has_errors());

        // Y con los créditos puestos, el mismo pack pasa: el hallazgo es por la
        // FALTA, no por la licencia.
        let p2 = pack(
            d.path(),
            "con_creditos.ay",
            &[
                ("manifest.toml", man.as_bytes()),
                ("assets/a.png", &[1]),
                ("credits.toml", b"[[credit]]\nauthor = \"Ana\"\n"),
            ],
        );
        let r2 = validate_path(&p2, &SessionCtx::default());
        assert!(
            !codes(&r2).contains(&"provenance.missing"),
            "{:?}",
            codes(&r2)
        );
    }

    #[test]
    fn unreadable_catalog() {
        let d = tempfile::tempdir().unwrap();
        let p = pack(
            d.path(),
            "catalogo.ay",
            &[
                ("manifest.toml", VALID_MANIFEST.as_bytes()),
                ("assets/a.png", &[1]),
                ("acetatos.toml", b"[[acetato]] nombre = ROTO sin comillas ["),
            ],
        );
        let r = validate_path(&p, &SessionCtx::default());
        assert!(codes(&r).contains(&"catalog.malformed"), "{:?}", codes(&r));
    }

    /// Header of a 1x1 RGBA PNG: what the validator reads of an image.
    fn png_1x1() -> Vec<u8> {
        let mut v = vec![0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A];
        v.extend_from_slice(&[0, 0, 0, 13]);
        v.extend_from_slice(b"IHDR");
        v.extend_from_slice(&[0, 0, 0, 1, 0, 0, 0, 1, 8, 6, 0, 0, 0]);
        v.extend_from_slice(&[0x1F, 0x15, 0xC4, 0x89]);
        v
    }

    #[test]
    fn tile_rules_require_valid_hashes_and_readable_local_assets() {
        let directory = tempfile::tempdir().unwrap();
        let image = png_1x1();
        let report_for = |name: &str, rules: &str| {
            let path = pack(
                directory.path(),
                name,
                &[
                    ("manifest.toml", VALID_MANIFEST.as_bytes()),
                    ("assets/ok.png", &image),
                    ("assets/bad.png", b"not a PNG"),
                    ("tile_substitutions.toml", rules.as_bytes()),
                ],
            );
            codes(&validate_path(&path, &SessionCtx::default()))
        };
        let good = report_for("tile_good.ay", "[[sub]]\nhash='0x01'\nasset='ok.png'\n");
        assert!(
            !good.iter().any(|code| code.starts_with("tile.")),
            "{good:?}"
        );
        let invalid_hash = report_for("tile_hash.ay", "[[sub]]\nhash='bogus'\nasset='ok.png'\n");
        assert!(
            invalid_hash.contains(&"tile.hash_invalid"),
            "{invalid_hash:?}"
        );
        let escaped = report_for("tile_path.ay", "[[sub]]\nhash='0x01'\nasset='../ok.png'\n");
        assert!(escaped.contains(&"tile.asset_path_invalid"), "{escaped:?}");
        let missing = report_for(
            "tile_missing.ay",
            "[[sub]]\nhash='0x01'\nasset='missing.png'\n",
        );
        assert!(missing.contains(&"tile.asset_missing"), "{missing:?}");
        let unreadable = report_for("tile_bad.ay", "[[sub]]\nhash='0x01'\nasset='bad.png'\n");
        assert!(
            unreadable.contains(&"tile.asset_unreadable"),
            "{unreadable:?}"
        );
    }

    /// Validates a pack whose `pose_substitutions.toml` is `poses`, with
    /// `assets/ok.png` (a PNG) and `assets/roto.png` (not an image).
    fn pose_codes(dir: &std::path::Path, name: &str, poses: &str) -> Vec<&'static str> {
        let png = png_1x1();
        let p = pack(
            dir,
            name,
            &[
                ("manifest.toml", VALID_MANIFEST.as_bytes()),
                ("assets/ok.png", &png),
                ("assets/roto.png", b"no es una imagen"),
                ("assets/tiers/3/0826f5b6", &png),
                ("pose_substitutions.toml", poses.as_bytes()),
            ],
        );
        codes(&validate_path(&p, &SessionCtx::default()))
    }

    /// Spec 002, BR-087 (R7, RF-2.2, RF-9.3): the control. A pose and a
    /// variant whose assets are in the pack and readable give no pose finding,
    /// also for an asset id the engine resolves under a tier.
    #[test]
    fn pose_with_its_asset_is_clean() {
        let d = tempfile::tempdir().unwrap();
        let c = pose_codes(
            d.path(),
            "pose_ok.ay",
            "[[pose]]\nhashes = [\"0x1\"]\nasset = \"assets/ok.png\"\n\n\
             [[pose.variant]]\npalette = 1\nasset = \"ok.png\"\n\n\
             [[pose]]\nhashes = [\"0x2\"]\nasset = \"0826f5b6\"\n",
        );
        assert!(!c.iter().any(|c| c.starts_with("pose.")), "{c:?}");
    }

    /// Spec 002, BR-087: a pose whose asset is absent from the pack (or
    /// empty) is rejected, also for a variant candidate.
    #[test]
    fn pose_with_missing_asset_is_an_error() {
        let d = tempfile::tempdir().unwrap();
        for (name, poses) in [
            (
                "pose_ausente.ay",
                "[[pose]]\nhashes = [\"0x1\"]\nasset = \"assets/fantasma.png\"\n",
            ),
            (
                "pose_vacia.ay",
                "[[pose]]\nhashes = [\"0x1\"]\nasset = \"\"\n",
            ),
            (
                "variante_ausente.ay",
                "[[pose]]\nhashes = [\"0x1\"]\nasset = \"assets/ok.png\"\n\n\
                 [[pose.variant]]\npalette = 1\nasset = \"assets/fantasma.png\"\n",
            ),
        ] {
            let c = pose_codes(d.path(), name, poses);
            assert!(c.contains(&"pose.asset_missing"), "{name}: {c:?}");
        }
    }

    /// Spec 002, BR-087: a pose whose asset is in the pack but is not a
    /// readable image is rejected.
    #[test]
    fn pose_with_unreadable_asset_is_an_error() {
        let d = tempfile::tempdir().unwrap();
        let c = pose_codes(
            d.path(),
            "pose_rota.ay",
            "[[pose]]\nhashes = [\"0x1\"]\nasset = \"assets/roto.png\"\n",
        );
        assert!(c.contains(&"pose.asset_unreadable"), "{c:?}");
    }

    /// Spec 018, RF-24: an unknown technique is a warning, never a rejection;
    /// a zones file that is named and missing is an error like an asset.
    #[test]
    fn pose_technique_and_zones() {
        let d = tempfile::tempdir().unwrap();
        let c = pose_codes(
            d.path(),
            "tecnica.ay",
            "[[pose]]\nhashes = [\"0x1\"]\ntechnique = \"pbr\"\n\n\
             [[pose]]\nhashes = [\"0x2\"]\nasset = \"ok.png\"\nzones = \"ok.png\"\n\n\
             [[pose.variant]]\npalette = 1\nzone0 = \"120,0,0\"\n",
        );
        assert!(c.contains(&"pose.technique_unknown"), "{c:?}");
        assert!(!c.iter().any(|c| c.starts_with("pose.asset")), "{c:?}");
        let c = pose_codes(
            d.path(),
            "zonas.ay",
            "[[pose]]\nhashes = [\"0x2\"]\nasset = \"ok.png\"\nzones = \"fantasma.png\"\n",
        );
        assert!(c.contains(&"pose.asset_missing"), "{c:?}");
        assert!(!c.contains(&"pose.technique_unknown"), "{c:?}");
    }

    /// Spec 002, BR-087: an unreadable pose_substitutions.toml is reported
    /// like the other catalogs.
    #[test]
    fn unreadable_pose_catalog() {
        let d = tempfile::tempdir().unwrap();
        let c = pose_codes(d.path(), "poses_rotas.ay", "[[pose]] hashes = ROTO [");
        assert!(c.contains(&"catalog.malformed"), "{c:?}");
    }

    #[test]
    fn index_declares_missing_file() {
        let d = tempfile::tempdir().unwrap();
        let p = pack(
            d.path(),
            "indice.ay",
            &[
                ("manifest.toml", VALID_MANIFEST.as_bytes()),
                (
                    "integrity.toml",
                    b"[[entry]]\npath = \"assets/fantasma.png\"\nsha256 = \"00\"\nsize = 1\n",
                ),
            ],
        );
        let r = validate_path(&p, &SessionCtx::default());
        assert!(
            codes(&r).contains(&"integrity.missing_entry"),
            "{:?}",
            codes(&r)
        );
    }

    #[test]
    fn missing_author_and_assets_warns() {
        let d = tempfile::tempdir().unwrap();
        let man = VALID_MANIFEST.replace("author = \"Alguien\"", "author = \"\"");
        let p = pack(d.path(), "flaco.ay", &[("manifest.toml", man.as_bytes())]);
        let r = validate_path(&p, &SessionCtx::default());
        let c = codes(&r);
        assert!(c.contains(&"meta.author"), "{c:?}");
        assert!(c.contains(&"assets.empty"), "{c:?}");
        // Un proyecto a medio hacer se tiene que poder empaquetar y probar.
        assert!(!r.has_errors(), "no puede ser error: {c:?}");
    }

    /// Los TRES niveles existen y se distinguen. Sin esto, «tres niveles» sería
    /// una promesa del documento: bastaría con que todo saliera como Warning
    /// para que los demás tests siguieran pasando.
    #[test]
    fn three_severity_levels_are_distinct() {
        let d = tempfile::tempdir().unwrap();
        let man = VALID_MANIFEST
            .replace("description = \"Un pack de prueba\"", "description = \"\"")
            .replace("license = \"CC0-1.0\"", "license = \"\"");
        let p = pack(
            d.path(),
            "niveles.ay",
            &[
                ("manifest.toml", man.as_bytes()),
                ("assets/a.png", &[1]),
                ("acetatos.toml", b"roto ["),
            ],
        );
        let r = validate_path(&p, &SessionCtx::default());
        assert!(r.errors().count() > 0, "falta un error: {:?}", codes(&r));
        assert!(
            r.warnings().count() > 0,
            "falta una advertencia: {:?}",
            codes(&r)
        );
        assert!(
            r.infos().count() > 0,
            "falta una recomendación: {:?}",
            codes(&r)
        );
    }

    /// El JSON lleva el código, la severidad y el veredicto — que es lo que
    /// deja a una herramienta reaccionar por código y no por texto.
    #[test]
    fn json_is_machine_consumable() {
        let d = tempfile::tempdir().unwrap();
        let p = pack(d.path(), "json.ay", &[("assets/a.png", &[1])]);
        let j = validate_path(&p, &SessionCtx::default()).to_json();
        assert!(j.contains("\"codigo\": \"manifest.missing\""), "{j}");
        assert!(j.contains("\"severidad\": \"error\""), "{j}");
        assert!(j.contains("\"valido\": false"), "{j}");

        let js = validate_path(&valid_pack(d.path(), "ok.ay"), &SessionCtx::default()).to_json();
        assert!(js.contains("\"valido\": true"), "{js}");
    }

    #[test]
    fn unsafe_archive_path_is_a_security_error() {
        let d = tempfile::tempdir().unwrap();
        let p = pack(
            d.path(),
            "traversal.ay",
            &[
                ("manifest.toml", VALID_MANIFEST.as_bytes()),
                ("../outside.bin", b"hostile"),
            ],
        );
        let report = validate_path(&p, &SessionCtx::default());
        assert!(
            codes(&report).contains(&"security.policy"),
            "{:?}",
            codes(&report)
        );
    }

    #[test]
    fn duplicate_integrity_path_is_a_security_error() {
        let d = tempfile::tempdir().unwrap();
        let index = b"[[entry]]\npath='manifest.toml'\n[[entry]]\npath='MANIFEST.toml'\n";
        let p = pack(
            d.path(),
            "duplicate_index.ay",
            &[
                ("manifest.toml", VALID_MANIFEST.as_bytes()),
                ("integrity.toml", index),
            ],
        );
        let report = validate_path(&p, &SessionCtx::default());
        assert!(
            codes(&report).contains(&"security.policy"),
            "{:?}",
            codes(&report)
        );
    }
}

// ---------------------------------------------------------------------------
// Spec 014, PT-6: the identity contract 2 rules on a whole pack.
// ---------------------------------------------------------------------------
#[cfg(test)]
mod identity_v2_tests {
    use super::*;
    use crate::pack_builder::PackBuilder;
    use crate::pack_identity_v2::{
        CODE_ALL_TRANSPARENT, CODE_INDISTINGUISHABLE, CODE_LEGACY_SET, CODE_LIMIT_ELEMENTS,
        CODE_LIMIT_MEMBERS, CODE_QUORUM_OUT_OF_RANGE, IDENTITY_V2_CODES,
        transparent_cell_content_v2,
    };

    fn manifest(contract: Option<u32>, ayther_min: &str) -> String {
        let mut m = format!(
            "[pack]\nname = \"Test\"\nversion = \"1.0.0\"\ngame_id = \"crc32:7b905383\"\n\
             ayther_min = \"{ayther_min}\"\nschema = 2\n\n[compat]\nrom_crc32 = \"7b905383\"\n\
             platform = \"megadrive\"\n"
        );
        if let Some(c) = contract {
            m += &format!("\n[identity]\ncontract = {c}\n");
        }
        m
    }

    fn bake(name: &str, manifest: &str, files: &[(&str, &str)]) -> String {
        let dir = std::env::temp_dir().join("ay_validate_identity_v2");
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join(format!("{name}.ay"));
        let mut b = PackBuilder::new();
        b.add_bytes("manifest.toml", manifest.as_bytes().to_vec());
        // A readable 1x1 PNG header: signature, IHDR length, IHDR, width, height.
        let mut png = vec![0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 13];
        png.extend_from_slice(b"IHDR");
        png.extend_from_slice(&[0, 0, 0, 1, 0, 0, 0, 1, 8, 6, 0, 0, 0]);
        b.add_bytes("graphics/a.png", png);
        for (file, text) in files {
            b.add_bytes(file, text.as_bytes().to_vec());
        }
        b.finish(true, &path).unwrap();
        path.to_str().unwrap().to_string()
    }

    fn ctx<'a>() -> SessionCtx<'a> {
        SessionCtx {
            rom_crc32: Some(0x7b90_5383),
            platform: Some("megadrive"),
            ..Default::default()
        }
    }

    fn error_codes(r: &Report) -> Vec<&'static str> {
        r.errors().map(|f| f.code).collect()
    }

    const VALID_SET: &str = "[[set]]\nid = \"0x10\"\nplane = 0\nasset = \"graphics/a.png\"\n\
                             tiles = \"0x1111:0,0:2:0|0x2222:1,0:2:0\"\n";
    const LEGACY_POSE: &str =
        "[[pose]]\nhashes = [\"0xAA\", \"0xBB\"]\nasset = \"graphics/a.png\"\n";

    #[test]
    fn a_valid_contract_2_pack_has_no_identity_errors() {
        let p = bake(
            "v2_valid",
            &manifest(Some(2), "0.1.0"),
            &[
                ("plane_sets.toml", VALID_SET),
                (
                    "pose_substitutions.toml",
                    "[[pose]]\nid = \"0x1\"\nasset = \"graphics/a.png\"\nmembers = \"0xAA:1,1:0,0:0\"\n",
                ),
            ],
        );
        let r = validate_path(&p, &ctx());
        assert!(!r.has_errors(), "{:?}", r.findings);
    }

    /// IR-6.07: a legacy sprite set is an error in a contract 2 pack and
    /// stays valid in a v1 pack (R-13: v1 packs keep their behaviour).
    #[test]
    fn ir607_legacy_set_only_in_v2() {
        let files = [("pose_substitutions.toml", LEGACY_POSE)];
        let v2 = validate_path(
            &bake("legacy_v2", &manifest(Some(2), "0.1.0"), &files),
            &ctx(),
        );
        assert!(
            error_codes(&v2).contains(&CODE_LEGACY_SET),
            "{:?}",
            v2.findings
        );
        let v1 = validate_path(&bake("legacy_v1", &manifest(None, "0.1.0"), &files), &ctx());
        assert!(!v1.has_errors(), "{:?}", v1.findings);
        let v1_explicit = validate_path(
            &bake("legacy_v1c", &manifest(Some(1), "0.1.0"), &files),
            &ctx(),
        );
        assert!(!v1_explicit.has_errors(), "{:?}", v1_explicit.findings);
    }

    /// The Drawings come from elements.toml when the pack has it, as in the
    /// session; a v1-format `tiles` there is a legacy element.
    #[test]
    fn v2_rules_read_elements_toml_first() {
        let legacy_set = "[[set]]\nid = \"0x10\"\nplane = 0\nasset = \"graphics/a.png\"\n\
                          tiles = \"0x1111:0,0|0x2222:1,0\"\n";
        let p = bake(
            "elements_first",
            &manifest(Some(2), "0.1.0"),
            &[
                ("elements.toml", legacy_set),
                ("plane_sets.toml", VALID_SET),
            ],
        );
        assert!(error_codes(&validate_path(&p, &ctx())).contains(&CODE_LEGACY_SET));
    }

    /// IR-6.08: the six codes are compatibility errors, so a pack with any
    /// of them is graded incompatible and does not run.
    #[test]
    fn ir608_new_codes_block_the_load() {
        for code in IDENTITY_V2_CODES {
            assert!(
                affects_compatibility(code),
                "{code} must affect compatibility"
            );
        }
        let empty = transparent_cell_content_v2();
        let cases: [(&str, String, &str); 4] = [
            (
                CODE_QUORUM_OUT_OF_RANGE,
                format!("{VALID_SET}quorum = true\nquorum_pct = 101\n"),
                "plane_sets.toml",
            ),
            (
                CODE_ALL_TRANSPARENT,
                format!(
                    "[[set]]\nid = \"0x10\"\nplane = 0\nasset = \"graphics/a.png\"\n\
                     tiles = \"0x{empty:016x}:0,0:2:0\"\n"
                ),
                "plane_sets.toml",
            ),
            (
                CODE_INDISTINGUISHABLE,
                format!("{VALID_SET}{}", VALID_SET.replace("0x10", "0x20")),
                "plane_sets.toml",
            ),
            (
                CODE_LEGACY_SET,
                LEGACY_POSE.to_string(),
                "pose_substitutions.toml",
            ),
        ];
        for (i, (code, text, file)) in cases.iter().enumerate() {
            let p = bake(
                &format!("compat_{i}"),
                &manifest(Some(2), "0.1.0"),
                &[(file, text.as_str())],
            );
            let full = SessionCtx {
                core_build_id: Some("test-build"),
                ..ctx()
            };
            let v = compat_grade(&p, &full);
            assert!(
                error_codes(&v.report).contains(code),
                "{code}: {:?}",
                v.report.findings
            );
            assert_eq!(v.grade, CompatGrade::Incompatible, "{code}");
            assert!(!v.grade.runnable(), "{code}");
        }
        // The two limits, through the same grading.
        let many: String = (0..513)
            .map(|k| format!("0x{:x}:{},{}:0:0", k + 1, k % 32, k / 32))
            .collect::<Vec<_>>()
            .join("|");
        let big = format!(
            "[[set]]\nid = \"0x10\"\nplane = 0\nasset = \"graphics/a.png\"\ntiles = \"{many}\"\n"
        );
        let p = bake(
            "compat_members",
            &manifest(Some(2), "0.1.0"),
            &[("plane_sets.toml", &big)],
        );
        let v = compat_grade(&p, &ctx());
        assert!(error_codes(&v.report).contains(&CODE_LIMIT_MEMBERS));
        assert_eq!(v.grade, CompatGrade::Incompatible);
        let sets: String = (0..8193)
            .map(|i| {
                format!(
                    "[[set]]\nid = \"0x{:x}\"\nplane = 0\nasset = \"graphics/a.png\"\n\
                     tiles = \"0x{:x}:0,0:0:0\"\n",
                    i + 1,
                    i + 1
                )
            })
            .collect();
        let p = bake(
            "compat_elements",
            &manifest(Some(2), "0.1.0"),
            &[("plane_sets.toml", &sets)],
        );
        let v = compat_grade(&p, &ctx());
        assert!(error_codes(&v.report).contains(&CODE_LIMIT_ELEMENTS));
        assert_eq!(v.grade, CompatGrade::Incompatible);
    }

    /// IR-6.11 (T-17, E-12): an Engine older than this spec — simulated with
    /// its version and its identity contract 1 — marks a contract 2 pack with
    /// a higher `ayther_min` incompatible with both codes.
    #[test]
    fn ir611_contract_2_pack_on_an_older_engine() {
        let p = bake(
            "v2_on_old_engine",
            &manifest(Some(2), "0.2.0"),
            &[("plane_sets.toml", VALID_SET)],
        );
        let old_engine = SessionCtx {
            core_build_id: Some("test-build"),
            engine_version: Some("0.1.0"),
            identity_contract: Some(1),
            ..ctx()
        };
        let v = compat_grade(&p, &old_engine);
        let codes = error_codes(&v.report);
        assert!(codes.contains(&"engine.too_old"), "{codes:?}");
        assert!(
            codes.contains(&"pack.identity_contract_too_new"),
            "{codes:?}"
        );
        assert_eq!(v.grade, CompatGrade::Incompatible);
        // An Engine with the v1 contract does not apply the v2 rules.
        assert!(
            !codes.iter().any(|c| c.starts_with("pack.identity.")),
            "{codes:?}"
        );

        // E-12, rc.22 row: an Engine that already knows contract 2 but is older
        // than `ayther_min` only reports engine.too_old.
        let rc22 = SessionCtx {
            engine_version: Some("0.1.0"),
            identity_contract: Some(2),
            ..old_engine
        };
        let codes = error_codes(&compat_grade(&p, &rc22).report);
        assert!(codes.contains(&"engine.too_old"), "{codes:?}");
        assert!(
            !codes.contains(&"pack.identity_contract_too_new"),
            "{codes:?}"
        );
    }
}
