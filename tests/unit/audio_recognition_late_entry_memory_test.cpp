#include "audio_recognition/late_entry.hpp"
#include "audio_recognition/memory.hpp"
#include "audio_recognition/tracker.hpp"

#include <chrono>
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

ScoreNote make_sn(const GameTick start_tick, const uint8_t chip,
                  const uint8_t channel, const uint64_t sig,
                  const uint64_t instr, const uint8_t pitch) {
  ScoreNote n;
  n.start_tick = start_tick;
  n.end_tick = start_tick + 4;
  n.chip = chip;
  n.channel = channel;
  n.signature = sig;
  n.instrument = instr;
  n.pitch = pitch;
  n.part_id = 1;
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

Catalog build_late_entry_catalog() {
  // Repeated bar pattern (bar 1 at 0..20, bar 2 identical at 40..60, unique
  // continuation at 70).
  CatalogScore sc_rep;
  sc_rep.id = "sc_rep";
  sc_rep.notes = {
      make_sn(0, 0, 0, 100, 10, 60),  make_sn(10, 0, 0, 101, 10, 62),
      make_sn(40, 0, 0, 100, 10, 60), make_sn(50, 0, 0, 101, 10, 62),
      make_sn(60, 0, 0, 102, 10, 67), // unique note disambiguating bar 2!
  };

  // Effect and voice scores (must NEVER trigger late entry, RF-6.5).
  CatalogScore sc_eff;
  sc_eff.id = "sc_eff";
  sc_eff.notes = {make_sn(0, 1, 0, 200, 20, 50), make_sn(5, 1, 0, 201, 20, 52)};

  CatalogScore sc_voice;
  sc_voice.id = "sc_voice";
  sc_voice.notes = {make_sn(0, 2, 0, 300, 30, 55),
                    make_sn(5, 2, 0, 301, 30, 57)};

  // No-correspondence piece (must NEVER trigger late entry, RF-6.3).
  CatalogScore sc_nocorr;
  sc_nocorr.id = "sc_nocorr";
  sc_nocorr.notes = {make_sn(0, 0, 1, 400, 40, 70),
                     make_sn(10, 0, 1, 401, 40, 72)};

  CatalogPiece p_rep;
  p_rep.id = "p_rep";
  p_rep.score_id = "sc_rep";
  p_rep.lane = LaneKind::main_music;

  CatalogPiece p_nocorr;
  p_nocorr.id = "p_nocorr";
  p_nocorr.score_id = "sc_nocorr";
  p_nocorr.lane = LaneKind::main_music;

  CatalogSequence s_rep;
  s_rep.id = "s_rep";
  s_rep.piece_id = "p_rep";
  s_rep.score_id = "sc_rep";
  s_rep.lane = LaneKind::main_music;
  s_rep.entry_point_samples = 48000;
  s_rep.tempo_variants = {TempoVariant{"v1", q32_ratio(5, 6), "v1.flac", {}}};

  CatalogSequence s_eff;
  s_eff.id = "s_eff";
  s_eff.score_id = "sc_eff";
  s_eff.lane = LaneKind::effects;

  CatalogSequence s_voice;
  s_voice.id = "s_voice";
  s_voice.score_id = "sc_voice";
  s_voice.lane = LaneKind::voices;

  CatalogSequence s_nocorr;
  s_nocorr.id = "s_nocorr";
  s_nocorr.piece_id = "p_nocorr";
  s_nocorr.score_id = "sc_nocorr";
  s_nocorr.lane = LaneKind::main_music;
  s_nocorr.has_tempo_correspondence = false;

  return Catalog::from_data("late-test", 8, {p_rep, p_nocorr},
                            {s_rep, s_eff, s_voice, s_nocorr},
                            {sc_rep, sc_eff, sc_voice, sc_nocorr});
}

void test_late_entry_repeated_bars_and_staggered_variants() {
  // T-LATE-1, T-LATE-2, T-LATE-3, T-LATE-4:
  Catalog cat = build_late_entry_catalog();
  LateEntryRecognizer rec60(cat, 60, 1, 48000, 2);

  // Play bar 2 (ticks 40, 50) -> matches both bar 1 (0, 10) and bar 2 (40,
  // 50) -> ambiguous! Must NOT decide yet.
  auto r0 = rec60.process_frame(0, 0, {make_ev(0, 0, 0, 0, 100, 10, 60)},
                                LaneKind::main_music);
  TEST_CHECK(!r0.decided);
  for (uint32_t f = 1; f < 10; ++f) {
    TEST_CHECK(!rec60.process_frame(f, f, {}, LaneKind::main_music).decided);
  }
  auto r10 = rec60.process_frame(10, 10, {make_ev(10, 10, 0, 0, 101, 10, 62)},
                                 LaneKind::main_music);
  TEST_CHECK(!r10.decided);

  // At frame 20, unique note 102 (tick 60) arrives -> disambiguates bar 2!
  for (uint32_t f = 11; f < 20; ++f) {
    TEST_CHECK(!rec60.process_frame(f, f, {}, LaneKind::main_music).decided);
  }
  auto r20 = rec60.process_frame(20, 20, {make_ev(20, 20, 0, 0, 102, 10, 67)},
                                 LaneKind::main_music);
  TEST_CHECK(r20.decided);
  TEST_CHECK(r20.owner_id == "p_rep");
  TEST_CHECK(r20.score_tick == 60);
  TEST_CHECK(r20.fade_ms == 5);
  // 60 ticks at 60 fps = 1 second = 48000 samples + entry_point(48000) = 96000.
  TEST_CHECK(r20.hd_sample_pos == 96000);

  // T-LATE-4: 50 Hz session tests variants immediately from frame 0.
  LateEntryRecognizer rec50(cat, 50, 1, 48000, 2);
  auto r50 = rec50.process_frame(0, 0, {make_ev(0, 0, 0, 0, 100, 10, 60)},
                                 LaneKind::main_music);
  TEST_CHECK(!r50.decided);
  // With 1.0 + 1 variant seeded on 2 positions -> >2 hypotheses seeded
  // immediately!
  TEST_CHECK(r50.active_hypotheses >= 4);
}

void test_late_entry_correspondence_and_exclusions() {
  // T-LATE-5, T-LATE-6, T-LATE-7, T-LATE-8:
  const std::vector<CorrespondencePoint> pts = {{0, 1000}, {60, 50000}};
  const uint64_t pos = compute_hd_sample_pos(1000, 90, 48000, 60, 1, pts, 0);
  // Nearest prior point is tick 60 (50000 samples) + 30 ticks (0.5 s = 24000
  // samples) = 74000.
  TEST_CHECK(pos == 74000);
  // Without them, sample 0 is the first note, as when the piece opens.
  CatalogScore late_start;
  late_start.capture_fps_num = 60;
  late_start.capture_fps_den = 1;
  late_start.notes.resize(1);
  late_start.notes.front().start_tick = 1;
  TEST_CHECK(compute_hd_sample_pos(1000, late_start, 1, 48000, {}) == 1000);
  TEST_CHECK(compute_hd_sample_pos(1000, late_start, 31, 48000, {}) == 25000);
  TEST_CHECK(compute_hd_sample_pos(1000, late_start, 90, 48000, pts) == 74000);

  Catalog cat = build_late_entry_catalog();
  LateEntryRecognizer rec(cat, 60, 1, 48000, 2);

  // T-LATE-7: no correspondence piece never triggers late entry.
  TEST_CHECK(!rec.process_frame(0, 0, {make_ev(0, 0, 0, 1, 400, 40, 70)},
                                LaneKind::main_music)
                  .decided);
  TEST_CHECK(!rec.process_frame(10, 10, {make_ev(10, 10, 0, 1, 401, 40, 72)},
                                LaneKind::main_music)
                  .decided);

  // T-LATE-8: effects & voices never trigger late entry.
  TEST_CHECK(!rec.process_frame(0, 0, {make_ev(0, 0, 1, 0, 200, 20, 50)},
                                LaneKind::effects)
                  .decided);
  TEST_CHECK(!rec.process_frame(0, 0, {make_ev(0, 0, 2, 0, 300, 30, 55)},
                                LaneKind::voices)
                  .decided);
}

void test_late_entry_performance_at_limits() {
  // T-4.05 (R-1, RNF-2): 128 pieces x 9 tempos (1.0 + 8 variants), worst frame
  // must stay < 2 ms (2000 us).
  std::vector<CatalogScore> scores;
  std::vector<CatalogPiece> pieces;
  std::vector<CatalogSequence> seqs;
  for (uint32_t i = 0; i < 128; ++i) {
    CatalogScore sc;
    sc.id = "sc_" + std::to_string(i);
    // Give each piece distinct signatures except shared initial note on first 4
    // to exercise hypothesis seeding + matching.
    sc.notes = {make_sn(0, 0, 0, 10000 + i, 100 + i, 60),
                make_sn(10, 0, 0, 20000 + i, 100 + i, 62),
                make_sn(20, 0, 0, 30000 + i, 100 + i, 64)};
    scores.push_back(std::move(sc));

    CatalogPiece p;
    p.id = "p_" + std::to_string(i);
    p.score_id = "sc_" + std::to_string(i);
    p.lane = LaneKind::main_music;
    pieces.push_back(std::move(p));

    CatalogSequence s;
    s.id = "s_" + std::to_string(i);
    s.piece_id = "p_" + std::to_string(i);
    s.score_id = "sc_" + std::to_string(i);
    s.lane = LaneKind::main_music;
    for (uint32_t v = 1; v <= 8; ++v) {
      s.tempo_variants.push_back(TempoVariant{
          "v" + std::to_string(v), q32_ratio(100 + v, 100), "v.flac", {}});
    }
    seqs.push_back(std::move(s));
  }

  Catalog cat = Catalog::from_data("perf-128", 8, pieces, seqs, scores);
  LateEntryRecognizer rec(cat, 50, 1, 48000, 2); // 50 Hz forces all 9 tempos!

  long long worst_us = 0;
  for (uint32_t f = 0; f < 30; ++f) {
    std::vector<NoteEvent> evs;
    if (f == 0) {
      evs.push_back(make_ev(0, 0, 0, 0, 10000, 100, 60));
    } else if (f == 10) {
      evs.push_back(make_ev(10, 10, 0, 0, 20000, 100, 62));
    }
    const auto t0 = std::chrono::steady_clock::now();
    (void)rec.process_frame(f, f, evs, LaneKind::main_music);
    const auto t1 = std::chrono::steady_clock::now();
    const auto us =
        std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
    if (us > worst_us) {
      worst_us = us;
    }
  }
  std::printf(
      "T-4.05 worst late_entry frame (128 candidates x 9 tempos): %lld us\n",
      worst_us);
  TEST_CHECK(worst_us < 2000);
}

void test_memory_and_am_example() {
  // T-MEM-1..7: A-M example (1 s = 60 ticks per note).
  CatalogScore sc_am;
  sc_am.id = "sc_am";
  for (uint32_t i = 0; i < 13; ++i) {
    sc_am.notes.push_back(
        make_sn(i * 60, 0, 0, 5000 + i, 50, static_cast<uint8_t>(60 + i)));
  }

  // Stop at G (index 6 -> 360 ticks = 6 s) for 3 s (180 ticks).
  auto run_am_resume = [&](const uint32_t resume_idx,
                           const GameTick expected_tick) {
    AudioMemoryStore store(2);
    AudioMemoryEntry mem;
    mem.owner_id = "am";
    mem.is_piece = true;
    mem.lane = LaneKind::main_music;
    mem.score = &sc_am;
    mem.detention_tick = 360; // G (6 s)
    mem.closed_frame_tick = 360;
    mem.max_score_tick = 720;
    store.save_memory(mem);

    const GameTick resume_frame_tick = 360 + 180; // 3 s jingle -> 540 (J = 9 s)
    const NoteEvent ev = make_ev(static_cast<uint32_t>(resume_frame_tick),
                                 resume_frame_tick, 0, 0, 5000 + resume_idx, 50,
                                 static_cast<uint8_t>(60 + resume_idx));
    const auto res = store.try_resume(static_cast<uint32_t>(resume_frame_tick),
                                      resume_frame_tick, "am", {ev});
    TEST_CHECK(res.resumed);
    TEST_CHECK(res.score_tick == expected_tick);
    TEST_CHECK(res.fade_ms == 5);
  };

  run_am_resume(6, 360); // G -> 6 s
  run_am_resume(7, 420); // H -> 7 s
  run_am_resume(8, 480); // I -> 8 s
  run_am_resume(9, 540); // J -> 9 s

  // Unknown note does not discard memory; another piece in same lane discards
  // piece memory but preserves independent memory.
  AudioMemoryStore store(2);
  AudioMemoryEntry m_piece;
  m_piece.owner_id = "p1";
  m_piece.is_piece = true;
  m_piece.lane = LaneKind::main_music;
  m_piece.score = &sc_am;
  m_piece.max_score_tick = 720;
  AudioMemoryEntry m_indep;
  m_indep.owner_id = "indep1";
  m_indep.is_piece = false;
  m_indep.lane = LaneKind::main_music;
  m_indep.score = &sc_am;
  m_indep.max_score_tick = 720;
  store.save_memory(m_piece);
  store.save_memory(m_indep);

  const auto unk =
      store.try_resume(10, 10, "p1", {make_ev(10, 10, 0, 0, 9999, 99, 80)});
  TEST_CHECK(!unk.resumed && !unk.memory_discarded);
  TEST_CHECK(store.has_memory("p1"));

  store.on_piece_started(LaneKind::main_music, "p2");
  TEST_CHECK(!store.has_memory("p1"));
  TEST_CHECK(store.has_memory("indep1"));
}

/// The same hi-hat fits several positions: the next one tells them apart by
/// the time between both, and the piece resumes where the game is.
void test_ambiguous_resume_follows_the_game() {
  CatalogScore sc;
  sc.id = "hat";
  for (const GameTick t : {100, 118, 127, 145, 150}) {
    ScoreNote n;
    n.signature = 700;
    n.instrument = 70;
    n.pitch = 60;
    n.match_rule = MatchRule::exact;
    n.start_tick = t;
    n.end_tick = t + 5;
    sc.notes.push_back(n);
  }
  AudioMemoryEntry mem;
  mem.owner_id = "hat";
  mem.is_piece = true;
  mem.score = &sc;
  mem.detention_tick = 100;
  mem.closed_frame_tick = 1000;
  mem.max_score_tick = 150;
  AudioMemoryStore store(2);
  store.save_memory(mem);
  // The music went on underneath: frame 1027 is score tick 127.
  const auto first = store.try_resume(1027, 1027, "hat",
                                      {make_ev(1027, 1027, 0, 0, 700, 70, 60)});
  TEST_CHECK(!first.resumed && first.ambiguous_waiting);
  NoteEvent off = make_ev(1032, 1032, 0, 0, 700, 70, 60);
  off.kind = NoteEventKind::note_off;
  TEST_CHECK(!store.try_resume(1032, 1032, "hat", {off}).resumed);
  const auto second = store.try_resume(
      1045, 1045, "hat", {make_ev(1045, 1045, 0, 0, 700, 70, 60)});
  TEST_CHECK(!second.resumed); // 100 and 127 have a note 18 ticks later
  const auto third = store.try_resume(1050, 1050, "hat",
                                      {make_ev(1050, 1050, 0, 0, 700, 70, 60)});
  TEST_CHECK(third.resumed && third.score_tick == 150);
}

void test_interruptions_pauses_and_no_correspondence_resume() {
  // T-MEM-8, T-MEM-9, T-MEM-10:
  InterruptionEvalInput in;
  in.main_piece_active = true;
  in.main_piece_no_events = true;
  in.main_piece_in_written_rest = false;
  in.independents_no_events = {{"amb", true}};
  in.secondary_active = true;
  in.secondary_has_events = true;

  auto out1 = evaluate_interruption_frame(10, 10, "main1", "jingle1", in);
  TEST_CHECK(out1.close_main_piece);
  TEST_CHECK(out1.close_independents.size() == 1 &&
             out1.close_independents[0] == "amb");

  // Written rest in main_music: must NOT close main_piece.
  in.main_piece_in_written_rest = true;
  auto out_rest = evaluate_interruption_frame(11, 11, "main1", "jingle1", in);
  TEST_CHECK(!out_rest.close_main_piece);

  // Main music resumes while jingle HD tail is playing -> closes jingle with
  // 100 ms fade.
  InterruptionEvalInput in2;
  in2.main_has_events = true;
  in2.secondary_active = true;
  in2.secondary_score_finished_hd_tail = true;
  auto out2 = evaluate_interruption_frame(50, 50, "main1", "jingle1", in2);
  TEST_CHECK(out2.close_secondary_interruption);
  TEST_CHECK(out2.decisions[0].fade_ms == 100);

  // T-MEM-10 (RF-8.5): resumption without tempo correspondence uses
  // detention_hd_sample_pos at detention_tick, and rejects intermediate ticks.
  CatalogScore sc;
  sc.id = "sc_nc";
  sc.notes = {make_sn(0, 0, 0, 700, 70, 60), make_sn(60, 0, 0, 701, 70, 62),
              make_sn(120, 0, 0, 702, 70, 64)};
  AudioMemoryStore store(2);
  AudioMemoryEntry mem;
  mem.owner_id = "nc";
  mem.is_piece = true;
  mem.lane = LaneKind::main_music;
  mem.score = &sc;
  mem.detention_tick = 0;
  mem.detention_hd_sample_pos = 12345;
  mem.closed_frame_tick = 0;
  mem.max_score_tick = 120;
  mem.has_tempo_correspondence = false;
  store.save_memory(mem);

  // Intermediate tick 60 is rejected/discarded when !has_tempo_correspondence.
  auto mid =
      store.try_resume(120, 120, "nc", {make_ev(120, 120, 0, 0, 701, 70, 62)});
  TEST_CHECK(!mid.resumed && mid.memory_discarded);

  store.save_memory(mem);
  auto det =
      store.try_resume(120, 120, "nc", {make_ev(120, 120, 0, 0, 700, 70, 60)});
  TEST_CHECK(det.resumed);
  TEST_CHECK(det.hd_sample_pos == 12345);
}

} // namespace

int main() {
  test_late_entry_repeated_bars_and_staggered_variants();
  test_late_entry_correspondence_and_exclusions();
  test_late_entry_performance_at_limits();
  test_memory_and_am_example();
  test_ambiguous_resume_follows_the_game();
  test_interruptions_pauses_and_no_correspondence_resume();
  std::printf("audio_recognition_late_entry_memory_test: ALL PASSED\n");
  return 0;
}
