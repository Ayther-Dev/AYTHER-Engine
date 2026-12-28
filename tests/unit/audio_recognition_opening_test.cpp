#include "audio_recognition/completeness.hpp"
#include "audio_recognition/opening.hpp"

#include <cstdio>
#include <vector>

namespace {

void check(const bool condition, const char *message, int &failures) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
  }
}

} // namespace

int main() {
  using namespace ayther::audio_recognition;
  int failures = 0;

  // --- T-2.04 (T-OPEN-1..3): Completeness, cross-product, life example ---
  {
    // 100% (4/4) vs 80% (4/5) with unit weights -> 100% wins.
    CandidateScore full_cand;
    full_cand.piece_id = "full";
    full_cand.fulfilled_weight = 4;
    full_cand.total_weight = 4;
    full_cand.priority = 0;

    CandidateScore partial_cand;
    partial_cand.piece_id = "partial";
    partial_cand.fulfilled_weight = 4;
    partial_cand.total_weight = 5;
    partial_cand.priority = 255;

    check(compare_completeness(full_cand, partial_cand) > 0,
          "T-OPEN-1: 100% beats 80% regardless of priority", failures);

    // Equal ratio (3/3 vs 6/6) -> higher fulfilled_weight wins.
    CandidateScore more_w;
    more_w.piece_id = "more";
    more_w.fulfilled_weight = 6;
    more_w.total_weight = 6;

    CandidateScore less_w;
    less_w.piece_id = "less";
    less_w.fulfilled_weight = 3;
    less_w.total_weight = 3;

    check(compare_completeness(more_w, less_w) > 0,
          "T-OPEN-2: equal ratio breaks tie by higher fulfilled_weight",
          failures);

    // Equal ratio & weight -> resume_window > priority.
    CandidateScore res_w = less_w;
    res_w.piece_id = "res";
    res_w.in_resume_window = true;
    res_w.priority = 1;

    CandidateScore prio_w = less_w;
    prio_w.piece_id = "prio";
    prio_w.in_resume_window = false;
    prio_w.priority = 100;

    check(compare_completeness(res_w, prio_w) > 0,
          "T-OPEN-3: resume window ranks above priority", failures);
  }

  // --- T-2.05 & T-2.06 (T-OPEN-4..8): Margin (2 instants), tolerance +-2,
  // restart ---
  {
    CatalogPiece p1;
    p1.id = "boss";
    p1.score_id = "s_boss";
    p1.lane = LaneKind::main_music;
    p1.priority = 10;

    CatalogScore s1;
    s1.id = "s_boss";
    for (uint32_t i = 0; i < 4; ++i) {
      ScoreNote n;
      n.signature = 0x1000ULL + i;
      n.instrument = 0xA001ULL;
      n.chip = 0;
      n.channel = static_cast<uint8_t>(i % 2);
      n.pitch = static_cast<uint8_t>(60 + i);
      n.match_rule = MatchRule::exact;
      n.start_tick =
          (i / 2) * 5; // 2 instants: tick 0 and tick 5 (2 notes each)
      n.end_tick = n.start_tick + 4;
      s1.notes.push_back(n);
    }

    CatalogPiece p2;
    p2.id = "boss_alt";
    p2.score_id = "s_boss_alt";
    p2.lane = LaneKind::main_music;
    p2.priority = 5;

    CatalogScore s2 = s1;
    s2.id = "s_boss_alt";
    // Shares instant 0 notes (0x1000, 0x1001) so instant 0 is ambiguous, then
    // diverges on instant 1.
    s2.notes[2].signature = 0x2002ULL;
    s2.notes[3].signature = 0x2003ULL;

    const Catalog cat = Catalog::from_data("open-test", 8, {p1, p2}, {}, {s1, s2});
    OpeningRecognizer rec(cat, 2);

    // Frame 0 (tick 0): 2 notes arrive matching both p1 and p2 -> ambiguous,
    // no decision yet (T-OPEN-4).
    NoteEvent e0{0x1000ULL, 0xA001ULL, 0,  0,  0,    NoteEventKind::note_on,
                 0,         0,         60, 60, true, 0};
    NoteEvent e1{0x1001ULL, 0xA001ULL, 0,  0,  0,    NoteEventKind::note_on,
                 0,         1,         61, 61, true, 0};
    const auto r0 = rec.process_frame(0, 0, {e0, e1});
    check(!r0.decided,
          "T-OPEN-4: ambiguous candidates on 1 instant do not decide yet", failures);

    // Frame 6 (tick 6, within +1 tolerance of expected tick 5): 2 more notes ->
    // 4 notes across 2 instants for p1 -> decides! (T-OPEN-4, T-OPEN-5).
    NoteEvent e2{0x1002ULL, 0xA001ULL, 6,  0,  6,    NoteEventKind::note_on,
                 0,         0,         62, 62, true, 0};
    NoteEvent e3{0x1003ULL, 0xA001ULL, 6,  0,  6,    NoteEventKind::note_on,
                 0,         1,         63, 63, true, 0};
    const auto r1 = rec.process_frame(6, 6, {e2, e3});
    check(r1.decided && r1.piece_id == "boss" && !r1.is_restart,
          "T-OPEN-5: decides at second instant within tolerance +-2", failures);

    // T-OPEN-8: same opening arrives again while `boss` is active ->
    // self-restart.
    NoteEvent r_e0{0x1000ULL, 0xA001ULL, 20, 0,  20,   NoteEventKind::note_on,
                   0,         0,         60, 60, true, 0};
    NoteEvent r_e1{0x1001ULL, 0xA001ULL, 20, 0,  20,   NoteEventKind::note_on,
                   0,         1,         61, 61, true, 0};
    (void)rec.process_frame(20, 20, {r_e0, r_e1}, "boss");
    NoteEvent r_e2{0x1002ULL, 0xA001ULL, 25, 0,  25,   NoteEventKind::note_on,
                   0,         0,         62, 62, true, 0};
    NoteEvent r_e3{0x1003ULL, 0xA001ULL, 25, 0,  25,   NoteEventKind::note_on,
                   0,         1,         63, 63, true, 0};
    const auto r_restart = rec.process_frame(25, 25, {r_e2, r_e3}, "boss");
    check(r_restart.decided && r_restart.is_restart &&
              r_restart.piece_id == "boss",
          "T-OPEN-8: full opening while active triggers self-restart",
          failures);

    // T-OPEN-9: unambiguous single candidate with >= 2 simultaneous notes
    // decides immediately on instant 1 (0 ms opening leak).
    const Catalog single_cat = Catalog::from_data("open-single", 8, {p1}, {}, {s1});
    OpeningRecognizer single_rec(single_cat, 2);
    const auto r_single = single_rec.process_frame(0, 0, {e0, e1});
    check(r_single.decided && r_single.piece_id == "boss" && !r_single.is_restart,
          "T-OPEN-9: unambiguous single candidate with 2+ notes decides on instant 1",
          failures);
  }

  return failures == 0 ? 0 : 1;
}
