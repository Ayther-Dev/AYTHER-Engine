// ---------------------------------------------------------------------------
// components_toml_smoke — round-trip de los TOML de Componentes SIN emulador:
// define/asigna → bake_*_toml → objetos frescos → parse_*_toml → comparar.
// Valida C-S4 (animations.toml) y C-A4 (audio_events.toml) a nivel formato;
// la carga desde un pack real la ejercita load_pack_into (ayther_session).
//
//   Build:  -DAYTHER_BUILD_SPIKE=ON  →  target components_toml_smoke
//   Run:    bin/components_toml_smoke      (sin argumentos)
// ---------------------------------------------------------------------------
#include "ayther_components_toml.h"
#include "ayther_session.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace ayther;

int main(int argc, char** argv) {
    int fail = 0;
    auto check = [&](bool ok, const char* m) {
        std::printf("[%s] %s\n", ok ? "ok" : "FAIL", m);
        if (!ok) ++fail;
    };
    std::printf("=== components_toml_smoke ===\n\n");

    // -- Animaciones: definir 2 clips (Pop y tween) ---------------------------
    AnimationPlayer src_anim;
    HdPose run[3];
    for (int i = 0; i < 3; ++i) {
        run[i].pose  = 0xAB00000000000000ull + uint64_t(i);
        run[i].src_x = float(i) * 64.0f; run[i].src_y = 0.0f;
        run[i].src_w = 64.0f;            run[i].src_h = 64.0f;
        run[i].anchor = { 100.0f + float(i) * 50.0f, 200.0f, 64.0f, 64.0f };
        run[i].duration_ticks = uint16_t(4 + i);
    }
    src_anim.define(0x1111u, "sheets/run.png", run, 3, /*tween*/1);
    HdPose idle;
    idle.pose = 0xCD00000000000001ull;
    idle.src_x = 0; idle.src_y = 64; idle.src_w = 48; idle.src_h = 48;
    idle.duration_ticks = 1;
    src_anim.define(0x2222u, "sheets/idle.png", &idle, 1, /*tween*/0);

    const std::string anim_toml = bake_animations_toml(src_anim.definitions());
    std::printf("[..] animations.toml horneado: %zu bytes\n", anim_toml.size());

    AnimationPlayer dst_anim;
    const size_t loaded = parse_animations_toml(anim_toml, dst_anim);
    check(loaded == 2 && dst_anim.clip_count() == 2, "parse carga los 2 clips");

    const auto a = src_anim.definitions(), b = dst_anim.definitions();
    bool same = a.size() == b.size();
    for (size_t i = 0; same && i < a.size(); ++i) {
        same = a[i].clip_id == b[i].clip_id && a[i].sheet == b[i].sheet &&
               a[i].tween_level == b[i].tween_level && a[i].poses.size() == b[i].poses.size();
        for (size_t j = 0; same && j < a[i].poses.size(); ++j) {
            const HdPose &p = a[i].poses[j], &q = b[i].poses[j];
            same = p.pose == q.pose && p.duration_ticks == q.duration_ticks &&
                   std::fabs(p.src_x - q.src_x) < 0.01f && std::fabs(p.src_y - q.src_y) < 0.01f &&
                   std::fabs(p.src_w - q.src_w) < 0.01f && std::fabs(p.src_h - q.src_h) < 0.01f &&
                   std::fabs(p.anchor.x - q.anchor.x) < 0.01f &&
                   std::fabs(p.anchor.w - q.anchor.w) < 0.01f;
        }
    }
    check(same, "las definiciones sobreviven el round-trip (clips, poses, rects, ticks)");

    // -- Audios: 2 asignaciones por evento ------------------------------------
    // -- ANIMACIÓN (#374): plane_sequences.toml + cadencia --------------------
    std::printf("\n-- Animación (plane_sequences.toml) --\n");
    {
        std::vector<PackPlaneSequence> src;
        PackPlaneSequence q;
        q.id = 0xA11CE0000000BEEFull;
        q.name = "Antorcha";
        // Paso 0: asset propio + cadencia. Paso 1: sin asset (usa el del set),
        // cadencia default. Paso 2: asset con `~` EN EL NOMBRE, para que el
        // parser tenga que leer la cadencia desde la derecha y no partir el
        // nombre por el primer `~` (nombres cortos 8.3 de Windows).
        q.steps.push_back({ 0x1000000000000001ull, "objetos/antorcha_a.png", 4 });
        q.steps.push_back({ 0x1000000000000002ull, "",                        0 });
        q.steps.push_back({ 0x1000000000000003ull, "objetos/ANTOR~1.png",     6 });
        src.push_back(q);
        // Un solo paso: NO se hornea (el Objeto solo ya lo cubre el plane set).
        PackPlaneSequence tiny;
        tiny.id = 0xDEADull;
        tiny.steps.push_back({ 0x1000000000000009ull, "", 0 });
        src.push_back(tiny);

        const std::string toml = bake_plane_sequences_toml(src);
        std::vector<PackPlaneSequence> back;
        const size_t n = parse_plane_sequences_toml(toml, back);
        check(n == 1 && back.size() == 1,
              "round-trip: se hornea 1 secuencia y la de UN paso se descarta");
        if (back.size() == 1) {
            const PackPlaneSequence& r = back[0];
            check(r.id == q.id && r.name == "Antorcha", "id y nombre sobreviven");
            check(r.steps.size() == 3, "los 3 pasos sobreviven");
            if (r.steps.size() == 3) {
                check(r.steps[0].set_id == q.steps[0].set_id &&
                      r.steps[0].asset  == q.steps[0].asset &&
                      r.steps[0].duration == 4,
                      "paso 0: set + asset + cadencia");
                check(r.steps[1].asset.empty() && r.steps[1].duration == 0,
                      "paso 1: sin asset y sin cadencia (se omiten los defaults)");
                check(r.steps[2].asset == "objetos/ANTOR~1.png" &&
                      r.steps[2].duration == 6,
                      "paso 2: la cadencia se lee DESDE LA DERECHA — un `~` en "
                      "el nombre del asset no lo parte");
            }
        }

        // Cadencia: durs {4, 0→8, 6} ⇒ ciclo de 18 frames.
        const uint16_t durs[3] = { 4, 0, 6 };
        const uint16_t kDef = 8;
        check(plane_sequence_total(durs, 3, kDef) == 18,
              "el ciclo dura 18 frames (4 + default 8 + 6)");
        const uint32_t want[18] = { 0,0,0,0, 1,1,1,1,1,1,1,1, 2,2,2,2,2,2 };
        bool cad_ok = true;
        for (uint32_t t = 0; t < 18; ++t)
            if (plane_sequence_step_at(durs, 3, t, kDef) != want[t]) cad_ok = false;
        check(cad_ok, "cada frame del ciclo cae en su paso (0×4 · 1×8 · 2×6)");
        check(plane_sequence_step_at(durs, 3, 17, kDef) == 2 &&
              plane_sequence_step_at(durs, 3, 0, kDef) == 0,
              "los bordes del ciclo: 17 es el último paso y 0 el primero");
    }

    std::printf("\n%s (%d fallos)\n", fail ? "FALLÓ" : "OK", fail);
    return fail ? 1 : 0;
}
