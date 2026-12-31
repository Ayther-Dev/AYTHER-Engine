#include "audio_recognition/tracker.hpp"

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

ScoreNote make_sn(const GameTick start_tick, const GameTick end_tick,
                  const uint8_t chip, const uint8_t channel, const uint64_t sig,
                  const uint64_t instr, const uint8_t pitch,
                  const uint32_t part_id = 1) {
  ScoreNote n;
  n.start_tick = start_tick;
  n.end_tick = end_tick;
  n.chip = chip;
  n.channel = channel;
  n.signature = sig;
  n.instrument = instr;
  n.pitch = pitch;
  n.part_id = part_id;
  n.match_rule = MatchRule::exact;
  return n;
}

NoteEvent make_ev(const uint32_t frame, const GameTick tick, const uint8_t chip,
                  const uint8_t channel, const uint64_t sig,
                  const uint64_t instr, const uint8_t pitch) {
  NoteEvent ev;
  ev.frame = frame;
  ev.tick = tick;
  ev.chip = chip;
  ev.channel = channel;
  ev.signature = sig;
  ev.instrument = instr;
  ev.pitch = pitch;
  ev.initial_pitch = pitch;
  return ev;
}

Catalog build_tracker_catalog() {
  std::vector<CatalogScore> scores;

  // Score 1: notes at 0, 10, 40 (with written rest between 13 and 37), plus
  // loop.
  CatalogScore s1;
  s1.id = "s1";
  s1.notes = {
      make_sn(0, 5, 0, 0, 101, 10, 60, 1),
      make_sn(10, 15, 0, 0, 102, 10, 62, 1),
      make_sn(40, 45, 0, 0, 103, 10, 64, 1),
  };
  s1.loop_region = ScoreLoop{0, 0, 0};
  scores.push_back(std::move(s1));

  // Score 2: 2 segments, non-looping.
  CatalogScore s2;
  s2.id = "s2";
  s2.notes = {
      make_sn(0, 4, 0, 0, 201, 20, 60, 1),
      make_sn(10, 14, 0, 0, 202, 20, 62, 1),
  };
  ayther::engine::SequenceSegment seg0{};
  seg0.id = ayther::engine::SequenceSegmentId{0};
  ayther::engine::SequenceSegment seg1{};
  seg1.id = ayther::engine::SequenceSegmentId{1};
  s2.segments = {seg0, seg1};
  s2.segment_start_ticks = {0, 8};
  s2.segment_end_ticks = {7, 15};
  scores.push_back(std::move(s2));

  // Score 3: multi-part piece (part 1 fixed, part 2 dynamic).
  CatalogScore s3;
  s3.id = "s3";
  s3.notes = {
      make_sn(0, 4, 0, 0, 301, 30, 60, 1),
      make_sn(0, 4, 0, 1, 302, 31, 48, 2),
      make_sn(8, 12, 0, 0, 303, 30, 64, 1),
      make_sn(8, 12, 0, 1, 304, 31, 50, 2),
      make_sn(16, 20, 0, 0, 305, 30, 67, 1),
      make_sn(16, 20, 0, 1, 306, 31, 52, 2),
  };
  s3.loop_region = ScoreLoop{0, 0, 0};
  scores.push_back(std::move(s3));

  // Score 4: regular notes every 10 ticks for tempo/relocation tests.
  CatalogScore s4;
  s4.id = "s4";
  for (uint32_t i = 0; i < 12; ++i) {
    s4.notes.push_back(make_sn(i * 10, i * 10 + 4, 0, 0, 400 + i, 40,
                               static_cast<uint8_t>(60 + i), 1));
  }
  s4.loop_region = ScoreLoop{0, 0, 0};
  scores.push_back(std::move(s4));

  CatalogPiece p1;
  p1.id = "p1";
  p1.score_id = "s1";
  p1.parts.push_back(CatalogPart{1, "lead", true, false});

  CatalogPiece p2;
  p2.id = "p2";
  p2.score_id = "s2";
  p2.parts.push_back(CatalogPart{1, "lead", true, false});

  CatalogPiece p3;
  p3.id = "p3";
  p3.score_id = "s3";
  p3.parts.push_back(CatalogPart{1, "strings", true, false});
  p3.parts.push_back(CatalogPart{2, "drums", false, false});

  CatalogPiece p4;
  p4.id = "p4";
  p4.score_id = "s4";
  p4.parts.push_back(CatalogPart{1, "lead", true, false});

  CatalogSequence seq4;
  seq4.id = "seq4";
  seq4.piece_id = "p4";
  seq4.score_id = "s4";
  seq4.no_variant = NoVariantPolicy::hd_unsynced;
  // 0.833333 (50/60 PAL) in Q32.32
  seq4.tempo_variants.push_back(
      TempoVariant{"pal_50", q32_ratio(5, 6), "hd_pal.flac", {}});

  return Catalog::from_data("tracker-test", 8, {p1, p2, p3, p4}, {seq4},
                            scores);
}

void test_cursor_tolerance_and_written_rest() {
  // T-TRK-1 & T-TRK-2: ±2 frame tolerance and written rests do not deviate.
  Catalog cat = build_tracker_catalog();
  SessionTempoState st;
  ScoreTracker trk(cat, "p1", true);

  // Frame 0: note 101 arrives on time at tick 0.
  auto r0 = trk.process_frame(0, 0, {make_ev(0, 0, 0, 0, 101, 10, 60)}, {}, st);
  TEST_CHECK(r0.active && !r0.closed);

  // Advance to tick 8 (2 frames early for note at 10) -> within ±2 tolerance.
  for (uint32_t f = 1; f < 8; ++f) {
    auto r = trk.process_frame(f, f, {}, {}, st);
    TEST_CHECK(r.active && !r.closed);
  }
  auto r8 = trk.process_frame(8, 8, {make_ev(8, 8, 0, 0, 102, 10, 62)}, {}, st);
  TEST_CHECK(r8.active && !r8.closed);

  // Advance through written rest (ticks 9..39) with no notes -> must NOT close.
  for (uint32_t f = 9; f < 40; ++f) {
    auto r = trk.process_frame(f, f, {}, {}, st);
    TEST_CHECK(r.active && !r.closed);
  }
  auto r40 =
      trk.process_frame(40, 40, {make_ev(40, 40, 0, 0, 103, 10, 64)}, {}, st);
  TEST_CHECK(r40.active && !r40.closed);
}

void test_deviation_close_250ms() {
  // T-TRK-3: >250 ms (15 frames at 60 fps) missing expected note closes with
  // 100 ms fade and records detention tick.
  Catalog cat = build_tracker_catalog();
  SessionTempoState st;
  ScoreTracker trk(cat, "p1", true);
  (void)trk.process_frame(0, 0, {make_ev(0, 0, 0, 0, 101, 10, 60)}, {}, st);

  bool closed = false;
  uint32_t close_frame = 0;
  for (uint32_t f = 1; f <= 35; ++f) {
    auto r = trk.process_frame(f, f, {}, {}, st);
    if (r.closed) {
      closed = true;
      close_frame = f;
      TEST_CHECK(!r.decisions.empty());
      TEST_CHECK(r.decisions.back().kind == DecisionKind::close_piece);
      TEST_CHECK(r.decisions.back().fade_ms == 100);
      break;
    }
  }
  TEST_CHECK(closed);
  // Note 102 expected at 10 (+2 tol = 12) + 15 frames (250 ms) -> closes ~28.
  TEST_CHECK(close_frame >= 27 && close_frame <= 30);
}

void test_provisional_closes_on_the_first_missing_note() {
  // A piece opened by a single note is dropped as soon as the next one does
  // not come (note 102 at tick 10, +2 of tolerance), without the 250 ms.
  Catalog cat = build_tracker_catalog();
  SessionTempoState st;
  ScoreTracker trk(cat, "p1", true, 1);
  trk.mark_opening_heard();
  trk.set_provisional();
  uint32_t closed_at = 0;
  for (uint32_t f = 1; f <= 35 && closed_at == 0; ++f)
    if (trk.process_frame(f, f, {}, {}, st).closed)
      closed_at = f;
  TEST_CHECK(closed_at == 13);
}

void test_note_end_is_not_the_note() {
  // The end of a note carries its signature: it fulfils nothing.
  Catalog cat = build_tracker_catalog();
  SessionTempoState st;
  ScoreTracker trk(cat, "p1", true);
  (void)trk.process_frame(0, 0, {make_ev(0, 0, 0, 0, 101, 10, 60)}, {}, st);
  bool closed = false;
  for (uint32_t f = 1; f <= 35 && !closed; ++f) {
    std::vector<NoteEvent> evs;
    if (f == 10) {
      evs.push_back(make_ev(10, 10, 0, 0, 102, 10, 62));
      evs.back().kind = NoteEventKind::note_off;
    }
    closed = trk.process_frame(f, f, evs, {}, st).closed;
  }
  TEST_CHECK(closed);
}

void test_excused_occupied_channels() {
  // T-TRK-4: known shorter effect excuses channel indefinitely without close.
  Catalog cat = build_tracker_catalog();
  SessionTempoState st;
  ScoreTracker trk(cat, "p1", true);
  (void)trk.process_frame(0, 0, {make_ev(0, 0, 0, 0, 101, 10, 60)}, {}, st);

  const std::vector<ChannelOccupation> known_occ = {
      ChannelOccupation{0, 0, OccupationKind::known_shorter}};
  for (uint32_t f = 1; f <= 35; ++f) {
    auto r = trk.process_frame(f, f, {}, known_occ, st);
    TEST_CHECK(r.active && !r.closed);
  }
}

void test_relocation_50ms() {
  // T-TRK-5: sudden 4-frame offset across 2 consecutive note instants relocates
  // with 50 ms crossfade.
  Catalog cat = build_tracker_catalog();
  SessionTempoState st;
  ScoreTracker trk(cat, "p4", true, 0);

  // Frame 0: note 400 at tick 0 on time.
  (void)trk.process_frame(0, 0, {make_ev(0, 0, 0, 0, 400, 40, 60)}, {}, st);
  // Advance to frame 14 (4 frames late for note 401 at tick 10).
  for (uint32_t f = 1; f < 14; ++f) {
    (void)trk.process_frame(f, f, {}, {}, st);
  }
  auto r14 =
      trk.process_frame(14, 14, {make_ev(14, 14, 0, 0, 401, 40, 61)}, {}, st);
  TEST_CHECK(!r14.closed);

  // Advance to frame 24 (still 4 frames late for note 402 at tick 20) -> 2nd
  // consecutive instant -> relocate!
  for (uint32_t f = 15; f < 24; ++f) {
    (void)trk.process_frame(f, f, {}, {}, st);
  }
  auto r24 =
      trk.process_frame(24, 24, {make_ev(24, 24, 0, 0, 402, 40, 62)}, {}, st);
  bool relocated = false;
  for (const auto &d : r24.decisions) {
    if (d.kind == DecisionKind::relocate) {
      relocated = true;
      TEST_CHECK(d.fade_ms == 50);
    }
  }
  TEST_CHECK(relocated);
}

void test_segment_successors_and_non_looping_end() {
  // T-TRK-6 & T-TRK-7: segment transition and non-looping end of score.
  Catalog cat = build_tracker_catalog();
  SessionTempoState st;
  ScoreTracker trk(cat, "p2", true);
  (void)trk.process_frame(0, 0, {make_ev(0, 0, 0, 0, 201, 20, 60)}, {}, st);

  bool saw_seg_transition = false;
  bool saw_end_tail = false;
  for (uint32_t f = 1; f <= 20; ++f) {
    std::vector<NoteEvent> evs;
    if (f == 10) {
      evs.push_back(make_ev(10, 10, 0, 0, 202, 20, 62));
    }
    auto r = trk.process_frame(f, f, evs, {}, st);
    for (const auto &d : r.decisions) {
      if (d.kind == DecisionKind::segment_transition) {
        saw_seg_transition = true;
      }
    }
    if (r.end_of_score_tail) {
      saw_end_tail = true;
      TEST_CHECK(r.closed);
      break;
    }
  }
  TEST_CHECK(saw_seg_transition);
  TEST_CHECK(saw_end_tail);
}

void test_tracking_with_hd_off() {
  // T-TRK-8: tracking continues with HD off and reports exact position on
  // re-enable.
  Catalog cat = build_tracker_catalog();
  SessionTempoState st;
  ScoreTracker trk(cat, "p1", true);
  trk.set_hd_enabled(false);
  (void)trk.process_frame(0, 0, {make_ev(0, 0, 0, 0, 101, 10, 60)}, {}, st);
  for (uint32_t f = 1; f <= 10; ++f) {
    std::vector<NoteEvent> evs;
    if (f == 10) {
      evs.push_back(make_ev(10, 10, 0, 0, 102, 10, 62));
    }
    auto r = trk.process_frame(f, f, evs, {}, st);
    TEST_CHECK(r.active);
  }
  trk.set_hd_enabled(true);
  TEST_CHECK(trk.current_hd_position_tick() == 11);
}

void test_tempo_theil_sen_variants_and_50hz() {
  // T-TRK-9: Theil-Sen Q32 over 8 instants (deterministic integer math).
  std::vector<TempoPair> slow_pairs;
  for (uint64_t i = 0; i < 8; ++i) {
    // 1.25x observed ticks per score tick (20% slower).
    slow_pairs.push_back(TempoPair{i * 40, i * 50});
  }
  const uint64_t slope = theil_sen_slope_q32(slow_pairs);
  TEST_CHECK(slope == q32_ratio(5, 4));

  // T-TRK-10 & T-TRK-11: variant matching + no-variant policy + one-time
  // warning.
  const std::vector<TempoVariant> vars = {
      TempoVariant{"pal", q32_ratio(5, 6), "pal.flac", {}}};
  TEST_CHECK(find_matching_variant(vars, q32_ratio(5, 6)) == 0);
  TEST_CHECK(!find_matching_variant(vars, q32_ratio(3, 2)).has_value());

  SessionTempoState session;
  TempoMonitor mon("p_novar", NoVariantPolicy::original, {}, 2);
  bool warned = false;
  for (uint64_t i = 0; i < 8; ++i) {
    // 17% slower (~1.20x observed ticks per score tick)
    const auto upd = mon.observe_instant(i * 50, i * 60, session);
    if (upd.emit_warning) {
      warned = true;
    }
  }
  TEST_CHECK(warned);
  TEST_CHECK(mon.mode() == TempoMode::original_fallback);
  TEST_CHECK(session.confirmed_ratio_q32.has_value());

  // T-TRK-12: 50 Hz session hypothesis & compensating 50 Hz game.
  TEST_CHECK(convert_ticks_to_capture_fps(50, 50, 1, 60, 1) == 60);
  TempoMonitor mon_hyp("p_hyp", NoVariantPolicy::hd_unsynced, vars, 2,
                       q32_ratio(5, 6));
  TEST_CHECK(mon_hyp.mode() == TempoMode::variant);
  TEST_CHECK(mon_hyp.active_variant_index() == 0);
}

void test_fixed_and_dynamic_parts() {
  // T-TRK-13 & T-TRK-14: dynamic part closes immediately on sin_eventos
  // without closing the piece, and re-opens on its next note.
  Catalog cat = build_tracker_catalog();
  SessionTempoState st;
  ScoreTracker trk(cat, "p3", true);

  // Frame 0: both parts active.
  (void)trk.process_frame(
      0, 0,
      {make_ev(0, 0, 0, 0, 301, 30, 60), make_ev(0, 0, 0, 1, 302, 31, 48)}, {},
      st);

  // Advance to frame 11 (past tolerance 8+2=10 for tick 8 notes): only fixed
  // part 1 plays, dynamic part 2 drops out!
  bool part2_closed = false;
  for (uint32_t f = 1; f <= 12; ++f) {
    std::vector<NoteEvent> evs;
    if (f == 8) {
      evs.push_back(make_ev(8, 8, 0, 0, 303, 30, 64));
    }
    auto r = trk.process_frame(f, f, evs, {}, st);
    TEST_CHECK(r.active && !r.closed);
    for (const auto &d : r.decisions) {
      if (d.kind == DecisionKind::close_part && d.part_id == 2) {
        part2_closed = true;
        TEST_CHECK(d.fade_ms == 100);
      }
      TEST_CHECK(!(d.kind == DecisionKind::close_part && d.part_id == 1));
    }
  }
  TEST_CHECK(part2_closed);
  TEST_CHECK(trk.parts()[0].active);
  TEST_CHECK(!trk.parts()[1].active);

  // At tick 16, dynamic part 2 returns -> re-opens with part_entry!
  bool part2_reopened = false;
  for (uint32_t f = 13; f <= 16; ++f) {
    std::vector<NoteEvent> evs;
    if (f == 16) {
      evs.push_back(make_ev(16, 16, 0, 0, 305, 30, 67));
      evs.push_back(make_ev(16, 16, 0, 1, 306, 31, 52));
    }
    auto r = trk.process_frame(f, f, evs, {}, st);
    for (const auto &d : r.decisions) {
      if (d.kind == DecisionKind::part_entry && d.part_id == 2) {
        part2_reopened = true;
      }
    }
  }
  TEST_CHECK(part2_reopened);
  TEST_CHECK(trk.parts()[1].active);
}

} // namespace

/// D-8 of spec 013: the decision that the game changed tempo carries the
/// mode and the variant, so the session can play the variant's recording or
/// let the original sound.
void test_tempo_change_decision_carries_mode_and_variant() {
  const auto run = [](const NoVariantPolicy policy, const bool with_variant,
                      const uint64_t spacing) {
    CatalogScore sc;
    sc.id = "s_tempo";
    for (uint32_t i = 0; i < 40; ++i)
      sc.notes.push_back(make_sn(i * 10, i * 10 + 4, 0, 0, 900 + i, 90,
                                 static_cast<uint8_t>(40 + i), 1));
    CatalogPiece pc;
    pc.id = "p_tempo";
    pc.score_id = "s_tempo";
    pc.parts.push_back(CatalogPart{1, "all", true, false});
    CatalogSequence seq;
    seq.id = "seq_tempo";
    seq.piece_id = "p_tempo";
    seq.score_id = "s_tempo";
    seq.no_variant = policy;
    if (with_variant)
      seq.tempo_variants.push_back(
          TempoVariant{"slow", q32_ratio(spacing, 10), "slow.flac", {}});
    const Catalog cat =
        Catalog::from_data("tempo-change", 8, {pc}, {seq}, {sc});
    SessionTempoState st;
    ScoreTracker trk(cat, "p_tempo", true, 0);
    std::vector<Decision> changes;
    // Ten notes at the score's tempo, then the game slows down.
    uint64_t at = 0;
    for (uint32_t i = 0; i < 40; ++i) {
      const uint64_t next = i < 10 ? i * 10 : at + spacing;
      for (uint64_t f = (i == 0 ? 0 : at + 1); f <= next; ++f) {
        std::vector<NoteEvent> evs;
        if (f == next)
          evs.push_back(make_ev(static_cast<uint32_t>(f), f, 0, 0, 900 + i, 90,
                                static_cast<uint8_t>(40 + i)));
        auto r = trk.process_frame(static_cast<uint32_t>(f), f, evs, {}, st);
        for (const auto &d : r.decisions)
          if (d.kind == DecisionKind::tempo_variant_change)
            changes.push_back(d);
      }
      at = next;
    }
    return changes;
  };

  const auto to_variant = run(NoVariantPolicy::original, true, 12);
  TEST_CHECK(!to_variant.empty());
  TEST_CHECK(to_variant.front().tempo_mode == TempoMode::variant);
  TEST_CHECK(to_variant.front().variant_index == 0);
  TEST_CHECK(to_variant.front().piece_id == "p_tempo");

  const auto to_original = run(NoVariantPolicy::original, false, 12);
  TEST_CHECK(!to_original.empty());
  TEST_CHECK(to_original.front().tempo_mode == TempoMode::original_fallback);
  TEST_CHECK(to_original.front().variant_index == -1);
  TEST_CHECK(to_original.front().fade_ms == 100);
}

int main() {
  test_cursor_tolerance_and_written_rest();
  test_deviation_close_250ms();
  test_provisional_closes_on_the_first_missing_note();
  test_note_end_is_not_the_note();
  test_excused_occupied_channels();
  test_relocation_50ms();
  test_segment_successors_and_non_looping_end();
  test_tracking_with_hd_off();
  test_tempo_theil_sen_variants_and_50hz();
  test_fixed_and_dynamic_parts();
  test_tempo_change_decision_carries_mode_and_variant();
  std::printf("audio_recognition_tracker_test: ALL PASSED\n");
  return 0;
}
