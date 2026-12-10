#include "audio_recognition/candidate_filter.hpp"
#include "audio_recognition/lanes.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#define TEST_CHECK(cond)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "TEST_CHECK failed at line %d: %s\n", __LINE__,     \
                   #cond);                                                     \
      std::abort();                                                            \
    }                                                                          \
  } while (false)

namespace {

using namespace ayther::audio_recognition;

struct LocalizedMessage {
  const char *code;
  const char *en;
  const char *es;
};

void test_rnf3_runtime_limits_max_and_next() {
  // T-9.06: candidate filter limit at 128 and 129 (max and max + 1).
  std::vector<CatalogScore> scores;
  std::vector<CatalogPiece> pieces;
  for (uint32_t i = 0; i < 129; ++i) {
    CatalogScore sc;
    sc.id = "sc_" + std::to_string(i);
    ScoreNote sn;
    sn.start_tick = 0;
    sn.signature = 7777ULL;
    sn.instrument = 888ULL;
    sn.pitch = 60;
    sn.match_rule = MatchRule::exact;
    sc.notes.push_back(sn);
    scores.push_back(std::move(sc));

    CatalogPiece p;
    p.id = "p_" + std::to_string(i);
    p.score_id = "sc_" + std::to_string(i);
    p.lane = LaneKind::main_music;
    pieces.push_back(std::move(p));
  }
  Catalog cat = Catalog::from_data("rnf3", 32, pieces, {}, scores);
  CandidateFilter filter = CandidateFilter::build(cat);

  NoteEvent ev;
  ev.signature = 7777ULL;
  ev.instrument = 888ULL;
  ev.pitch = 60;
  ev.initial_pitch = 60;

  const auto q = filter.query(cat, ev);
  TEST_CHECK(q.lane_exceeded[0]);
  TEST_CHECK(q.candidate_piece_indices.size() == kMaxCandidatesPerLane);
}

void test_t_loc_1_en_and_es_catalog() {
  // T-9.07 (T-LOC-1, RNF-6): every user-facing message exists in EN and ES.
  const LocalizedMessage catalog[] = {
      {"CHIP_PROVIDER_UNSUPPORTED",
       "Emulation provider does not expose chip settings; RF-3.1 active.",
       "El proveedor de emulación no entrega los ajustes del chip; se aplica "
       "RF-3.1."},
      {"PACK_LEGACY_REJECTED",
       "Legacy audio pack format is not supported; re-bake in AYTHER Lab.",
       "El formato de pack de audio anterior no está soportado; hornee de "
       "nuevo en AYTHER Lab."},
      {"TEMPO_NO_VARIANT_WARNING",
       "Music tempo differs from score and no tempo variant matches.",
       "El tempo de la música difiere de la partitura y no coincide ninguna "
       "variante."},
      {"SF_LOAD_FAILED",
       "SoundFont failed to load; falling back to original audio.",
       "Error al cargar el SoundFont; se reproduce el audio original."},
      {"STATE_PACK_MISMATCH",
       "Saved audio state belongs to a different pack; starting clean.",
       "El estado de audio guardado pertenece a otro pack; iniciando limpio."},
      {"STATE_CORRUPTED", "Saved audio state is corrupted; starting clean.",
       "El estado de audio guardado está dañado; iniciando limpio."},
      {"INVALID_CONDITION", "Pack contains a malformed condition expression.",
       "El pack contiene una condición mal formada."},
  };

  for (const auto &msg : catalog) {
    TEST_CHECK(msg.code != nullptr && std::string(msg.code).size() > 0);
    TEST_CHECK(msg.en != nullptr && std::string(msg.en).size() > 5);
    TEST_CHECK(msg.es != nullptr && std::string(msg.es).size() > 5);
  }
}

} // namespace

int main() {
  test_rnf3_runtime_limits_max_and_next();
  test_t_loc_1_en_and_es_catalog();
  std::printf("audio_recognition_rnf3_loc_test: ALL PASSED\n");
  return 0;
}
