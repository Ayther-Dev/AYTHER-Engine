#include "audio_recognition/completeness.hpp"
#include "audio_recognition/opening.hpp"

#include <cstdio>
#include <string>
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

    const Catalog cat =
        Catalog::from_data("open-test", 8, {p1, p2}, {}, {s1, s2});
    OpeningRecognizer rec(cat, 2);

    // Frame 0 (tick 0): 2 notes arrive matching both p1 and p2 -> the one with
    // more priority opens at once and the other is watched (T-OPEN-4).
    NoteEvent e0{0x1000ULL, 0xA001ULL, 0,  0,  0,    NoteEventKind::note_on,
                 0,         0,         60, 60, true, 0};
    NoteEvent e1{0x1001ULL, 0xA001ULL, 0,  0,  0,    NoteEventKind::note_on,
                 0,         1,         61, 61, true, 0};
    const auto r0 = rec.process_frame(0, 0, {e0, e1});
    check(r0.decided && r0.piece_id == "boss" && r0.decided_by_priority &&
              r0.rivals.size() == 1 && r0.rivals[0].piece_id == "boss_alt",
          "T-OPEN-4: a tie is decided by priority and leaves a rival",
          failures);

    NoteEvent e2{0x1002ULL, 0xA001ULL, 6,  0,  6,    NoteEventKind::note_on,
                 0,         0,         62, 62, true, 0};
    NoteEvent e3{0x1003ULL, 0xA001ULL, 6,  0,  6,    NoteEventKind::note_on,
                 0,         1,         63, 63, true, 0};
    const auto r1 = rec.process_frame(6, 6, {e2, e3}, "boss", {true, true});
    check(!r1.decided, "T-OPEN-5: what follows of that opening opens nothing",
          failures);

    // T-OPEN-8: same opening arrives again while `boss` is active ->
    // self-restart.
    NoteEvent r_e0{0x1000ULL, 0xA001ULL, 20, 0,  20,   NoteEventKind::note_on,
                   0,         0,         60, 60, true, 0};
    NoteEvent r_e1{0x1001ULL, 0xA001ULL, 20, 0,  20,   NoteEventKind::note_on,
                   0,         1,         61, 61, true, 0};
    const auto r_first = rec.process_frame(20, 20, {r_e0, r_e1}, "boss");
    NoteEvent r_e2{0x1002ULL, 0xA001ULL, 25, 0,  25,   NoteEventKind::note_on,
                   0,         0,         62, 62, true, 0};
    NoteEvent r_e3{0x1003ULL, 0xA001ULL, 25, 0,  25,   NoteEventKind::note_on,
                   0,         1,         63, 63, true, 0};
    const auto r_restart = rec.process_frame(25, 25, {r_e2, r_e3}, "boss");
    check(r_first.decided && r_first.is_restart && r_first.piece_id == "boss" &&
              !r_restart.decided,
          "T-OPEN-8: its opening while active triggers self-restart, once",
          failures);

    // T-OPEN-9: unambiguous single candidate with >= 2 simultaneous notes
    // decides immediately on instant 1 (0 ms opening leak).
    const Catalog single_cat =
        Catalog::from_data("open-single", 8, {p1}, {}, {s1});
    OpeningRecognizer single_rec(single_cat, 2);
    const auto r_single = single_rec.process_frame(0, 0, {e0, e1});
    check(r_single.decided && r_single.piece_id == "boss" &&
              !r_single.is_restart,
          "T-OPEN-9: unambiguous single candidate with 2+ notes decides on "
          "instant 1",
          failures);
  }

  // --- T-OPEN-10..14: two pieces that differ in one note of a 5-note chord
  // (Golden Axe, The Battle), and RF-5.2 ---
  {
    const auto note = [](const uint8_t channel, const uint8_t pitch,
                         const GameTick tick) {
      ScoreNote n;
      n.signature = 0x3000ULL + channel * 256u + pitch;
      n.instrument = 0xB000ULL + channel;
      n.channel = channel;
      n.pitch = pitch;
      n.match_rule = MatchRule::exact;
      n.start_tick = tick;
      n.end_tick = tick + 4;
      return n;
    };
    const auto played = [](const ScoreNote &n, const uint32_t frame) {
      return NoteEvent{n.signature, n.instrument, frame,
                       0,           frame,        NoteEventKind::note_on,
                       0,           n.channel,    n.pitch,
                       n.pitch,     true,         0};
    };
    const auto piece = [](const char *id) {
      CatalogPiece p;
      p.id = id;
      p.score_id = id;
      p.lane = LaneKind::main_music;
      return p;
    };
    CatalogScore one;
    one.id = "loop1";
    for (uint8_t c = 0; c < 5; ++c)
      one.notes.push_back(note(c, static_cast<uint8_t>(40 + c), 0));
    one.notes.push_back(note(3, 60, 5));
    CatalogScore two = one;
    two.id = "loop2";
    two.notes[4] = note(4, 50, 0); // the fifth note of the chord
    const Catalog cat = Catalog::from_data(
        "open-chord", 8, {piece("loop1"), piece("loop2")}, {}, {one, two});

    const auto play = [&](OpeningRecognizer &rec, const CatalogScore &s,
                          const uint32_t at) {
      std::vector<NoteEvent> chord;
      for (size_t i = 0; i < 5; ++i)
        chord.push_back(played(s.notes[i], at));
      const auto first = rec.process_frame(at, at, chord);
      const bool early = first.decided;
      const std::string early_id = first.piece_id;
      const auto r =
          rec.process_frame(at + 5, at + 5, {played(s.notes[5], at + 5)});
      return early && !r.decided ? early_id : std::string("late");
    };
    OpeningRecognizer rec(cat, 2);
    check(play(rec, one, 0) == "loop1",
          "T-OPEN-10: a whole opening chord decides on its frame", failures);
    check(play(rec, two, 100) == "loop2",
          "T-OPEN-11: one note of the chord tells two pieces apart", failures);

    // An attempt that failed leaves the place to the real opening.
    (void)rec.process_frame(200, 200, {played(one.notes[1], 200)});
    (void)rec.process_frame(210, 210, {});
    check(play(rec, one, 220) == "loop1",
          "T-OPEN-12: a failed attempt does not hide the opening", failures);

    // RF-5.2: what the followed piece expects opens nothing.
    OpeningRecognizer held(cat, 2);
    std::vector<NoteEvent> chord;
    for (size_t i = 0; i < 5; ++i)
      chord.push_back(played(one.notes[i], 0));
    const std::vector<bool> all(5, true);
    (void)held.process_frame(0, 0, chord, "other", all);
    check(!held.process_frame(5, 5, {played(one.notes[5], 5)}, "other", {true})
               .decided,
          "T-OPEN-13: an opening the followed piece explains starts nothing",
          failures);
    std::vector<bool> four = all;
    four[4] = false;
    // loop2 only heard expected notes, so loop1 has no rival.
    check(held.process_frame(50, 50, chord, "other", four).piece_id == "loop1",
          "T-OPEN-14: with one unexpected note it does", failures);

    // --- T-OPEN-15..20: an intro that starts with one note of that chord (the
    // hi-hat of The Battle). Up to that moment it is complete, and the loops
    // are missing 4 of their 5 notes (D-30).
    CatalogScore intro;
    intro.id = "intro";
    for (const GameTick t : {0, 17, 26, 44, 49})
      intro.notes.push_back(note(4, 44, t));
    const Catalog battle = Catalog::from_data(
        "open-intro", 8, {piece("loop1"), piece("loop2"), piece("intro")}, {},
        {one, two, intro});
    const NoteEvent hat = played(intro.notes[0], 0);
    const auto at = [](NoteEvent e, const uint32_t f) {
      e.frame = f;
      e.tick = f;
      return e;
    };
    {
      OpeningRecognizer r(battle, 2);
      const auto res = r.process_frame(0, 0, {hat});
      check(res.decided && res.piece_id == "intro" && res.provisional,
            "T-OPEN-15: the intro opens on its first note", failures);
      check(play(r, one, 100) == "loop1",
            "T-OPEN-16: the whole chord is the loop, not the intro", failures);
    }
    {
      OpeningRecognizer r(battle, 2);
      (void)r.process_frame(0, 0, {played(note(1, 90, 0), 0)});
      check(!r.process_frame(5, 5, {at(hat, 5)}).decided,
            "T-OPEN-17: one note inside other music opens nothing", failures);
      // That music stops and the intro starts: its anchor is this note.
      NoteEvent off = played(note(1, 90, 0), 22);
      off.kind = NoteEventKind::note_off;
      NoteEvent hat_off = at(hat, 22);
      hat_off.kind = NoteEventKind::note_off;
      const auto res = r.process_frame(22, 22, {off, hat_off, at(hat, 22)});
      check(res.decided && res.piece_id == "intro" && res.anchor_tick == 22,
            "T-OPEN-18: heard alone, the note is the start", failures);
    }
    {
      OpeningRecognizer r(battle, 2);
      check(!r.process_frame(0, 0, {hat}, {}, {}, true).decided,
            "T-OPEN-19: a closed piece may be coming back: it waits", failures);
    }
    {
      // The note that tells the loops apart comes a frame late.
      OpeningRecognizer r(battle, 2);
      std::vector<NoteEvent> part;
      for (size_t i = 0; i < 4; ++i)
        part.push_back(played(two.notes[i], 0));
      check(!r.process_frame(0, 0, part).decided &&
                r.process_frame(1, 1, {played(two.notes[4], 1)}).piece_id ==
                    "loop2",
            "T-OPEN-20: a late note of the chord still decides", failures);
    }
  }

  return failures == 0 ? 0 : 1;
}
