#include "audio_recognition/lanes.hpp"

#include <ayther/ayther_core_ffi.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

// The check aborts in every build type: `assert` is compiled out in the
// RelWithDebInfo and Release presets the suite runs in.
#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "CHECK failed at line %d: %s\n", __LINE__, #cond);  \
      std::abort();                                                            \
    }                                                                          \
  } while (false)

namespace {

using namespace ayther::audio_recognition;

ScoreNote make_score_note(const GameTick tick, const uint8_t chip,
                          const uint8_t channel, const uint64_t signature,
                          const uint64_t instrument, const uint8_t pitch) {
  ScoreNote n;
  n.start_tick = tick;
  n.chip = chip;
  n.channel = channel;
  n.signature = signature;
  n.instrument = instrument;
  n.pitch = pitch;
  n.match_rule = MatchRule::exact;
  return n;
}

NoteEvent make_event(const uint32_t frame, const GameTick tick,
                     const uint8_t chip, const uint8_t channel,
                     const uint64_t signature, const uint64_t instrument,
                     const uint8_t pitch) {
  NoteEvent ev;
  ev.frame = frame;
  ev.tick = tick;
  ev.chip = chip;
  ev.channel = channel;
  ev.signature = signature;
  ev.instrument = instrument;
  ev.pitch = pitch;
  ev.initial_pitch = pitch;
  return ev;
}

CatalogScore make_score(std::string id, std::vector<ScoreNote> notes) {
  CatalogScore s;
  s.id = std::move(id);
  s.notes = std::move(notes);
  return s;
}

CatalogPiece make_piece(std::string id, std::string score_id,
                        const LaneKind lane, const uint8_t priority = 0,
                        const bool with_part = true) {
  CatalogPiece p;
  p.id = std::move(id);
  p.score_id = std::move(score_id);
  p.lane = lane;
  p.priority = priority;
  if (with_part) {
    CatalogPart part;
    part.id = 1;
    part.name = "main";
    part.fixed = true;
    p.parts.push_back(std::move(part));
  }
  return p;
}

CatalogSequence make_seq(std::string id, std::string piece_id,
                         std::string score_id, const LaneKind lane,
                         const uint8_t priority = 0,
                         const uint8_t max_copies = 32,
                         const bool independent = false,
                         std::string hd_path = "hd.flac") {
  CatalogSequence s;
  s.id = std::move(id);
  s.piece_id = std::move(piece_id);
  s.score_id = std::move(score_id);
  s.lane = lane;
  s.priority = priority;
  s.max_copies = max_copies;
  s.independent = independent;
  s.hd_asset_path = std::move(hd_path);
  return s;
}

Catalog build_lane_catalog(const uint8_t effects_limit = 8) {
  std::vector<CatalogScore> scores;
  scores.push_back(
      make_score("sc_m1", {make_score_note(0, 0, 0, 101, 10, 60),
                           make_score_note(4, 0, 1, 102, 11, 64)}));
  scores.push_back(
      make_score("sc_m1_strings", {make_score_note(0, 0, 0, 101, 10, 60)}));
  scores.push_back(
      make_score("sc_m2", {make_score_note(0, 0, 0, 101, 10, 60),
                           make_score_note(4, 0, 2, 202, 20, 67)}));
  scores.push_back(
      make_score("sc_sec", {make_score_note(0, 1, 0, 301, 30, 72)}));
  scores.push_back(
      make_score("sc_sec2", {make_score_note(0, 1, 1, 302, 31, 74)}));
  scores.push_back(
      make_score("sc_indep_drums", {make_score_note(0, 0, 1, 102, 11, 64)}));
  scores.push_back(
      make_score("sc_indep_overlap", {make_score_note(1, 0, 0, 101, 10, 60)}));
  scores.push_back(
      make_score("sc_eff_a", {make_score_note(0, 1, 2, 401, 40, 50)}));
  scores.push_back(
      make_score("sc_eff_b", {make_score_note(0, 1, 2, 402, 41, 52)}));
  scores.push_back(
      make_score("sc_voice_low", {make_score_note(0, 2, 0, 501, 50, 48)}));
  scores.push_back(
      make_score("sc_voice_high", {make_score_note(0, 2, 0, 502, 51, 55)}));
  scores.push_back(
      make_score("sc_unreplaced", {make_score_note(0, 0, 4, 601, 60, 62)}));
  scores.push_back(
      make_score("sc_shared_note", {make_score_note(0, 0, 5, 701, 70, 65)}));

  std::vector<CatalogPiece> pieces;
  pieces.push_back(make_piece("m1", "sc_m1", LaneKind::main_music));
  pieces.push_back(make_piece("m2", "sc_m2", LaneKind::main_music));
  pieces.push_back(make_piece("sec1", "sc_sec", LaneKind::secondary_music));
  pieces.push_back(make_piece("sec2", "sc_sec2", LaneKind::secondary_music));
  pieces.push_back(make_piece("unreplaced_music", "sc_unreplaced",
                              LaneKind::main_music, 0, false));
  pieces.push_back(make_piece("shared_music", "sc_shared_note",
                              LaneKind::main_music, 0, false));

  std::vector<CatalogSequence> seqs;
  seqs.push_back(
      make_seq("m1_part_strings", "m1", "sc_m1_strings", LaneKind::main_music));
  seqs.push_back(make_seq("m2_part", "m2", "sc_m2", LaneKind::main_music));
  seqs.push_back(
      make_seq("sec1_part", "sec1", "sc_sec", LaneKind::secondary_music));
  seqs.push_back(
      make_seq("sec2_part", "sec2", "sc_sec2", LaneKind::secondary_music));
  seqs.push_back(make_seq("indep_drums", "", "sc_indep_drums",
                          LaneKind::main_music, 0, 32, true));
  seqs.push_back(make_seq("indep_overlap", "", "sc_indep_overlap",
                          LaneKind::main_music, 0, 32, true));
  seqs.push_back(make_seq("eff_low", "", "sc_eff_a", LaneKind::effects, 5, 2));
  seqs.push_back(
      make_seq("eff_mid", "", "sc_eff_b", LaneKind::effects, 10, 32));
  seqs.push_back(
      make_seq("eff_high", "", "sc_eff_b", LaneKind::effects, 20, 32));
  seqs.push_back(
      make_seq("eff_shared", "", "sc_shared_note", LaneKind::effects, 0, 32));
  seqs.push_back(
      make_seq("voice_low", "", "sc_voice_low", LaneKind::voices, 10, 1));
  seqs.push_back(
      make_seq("voice_eq", "", "sc_voice_high", LaneKind::voices, 10, 1));
  seqs.push_back(
      make_seq("voice_high", "", "sc_voice_high", LaneKind::voices, 50, 1));

  return Catalog::from_data("lane-test", effects_limit, std::move(pieces),
                            std::move(seqs), std::move(scores));
}

void test_main_music_lane() {
  // T-LANE-1: single tracked piece in main_music.
  Catalog cat = build_lane_catalog();
  LaneRouter router(cat);
  auto d1 = router.open_piece(0, 0, "m1");
  CHECK(d1.size() == 1 && d1[0].kind == DecisionKind::open_piece);
  CHECK(router.main_piece().has_value() &&
        router.main_piece()->piece_id == "m1");
  CHECK(router.main_piece()->tracked);

  // T-LANE-2: replacement by another piece.
  auto d2 = router.open_piece(10, 10, "m2", false);
  CHECK(d2.size() == 1 && d2[0].kind == DecisionKind::replace_piece);
  CHECK(router.main_piece()->piece_id == "m2");
  CHECK(!router.outgoing_main_crossfade().has_value());

  // T-LANE-3: crossfade leaves outgoing piece untracked & muting only
  // non-incoming notes.
  auto d3 = router.open_piece(20, 20, "m1", true, 120);
  CHECK(d3.size() == 2);
  CHECK(d3[0].kind == DecisionKind::replace_piece);
  CHECK(d3[1].kind == DecisionKind::start_crossfade);
  CHECK(router.main_piece()->piece_id == "m1");
  CHECK(router.main_piece()->tracked);
  CHECK(router.outgoing_main_crossfade().has_value());
  CHECK(router.outgoing_main_crossfade()->piece_id == "m2");
  CHECK(!router.outgoing_main_crossfade()->tracked);

  // Event 202 belongs to outgoing m2 (and NOT incoming m1), so it must be muted
  // during crossfade.
  auto eval_xf =
      router.evaluate_frame(21, 21, {make_event(21, 21, 0, 2, 202, 20, 67)});
  CHECK(eval_xf.attributions.size() == 1);
  CHECK(eval_xf.attributions[0].muted);
  CHECK((eval_xf.mute_mask & ayther_chan_bit(0, 2)) != 0u);

  router.finish_main_crossfade();
  CHECK(!router.outgoing_main_crossfade().has_value());
}

void test_secondary_and_independents() {
  // T-LANE-4: secondary_music interruption coexists with main_music, replaces
  // previous interruption.
  Catalog cat = build_lane_catalog();
  LaneRouter router(cat);
  (void)router.open_piece(0, 0, "m1");
  auto ds1 = router.open_piece(5, 5, "sec1");
  CHECK(ds1.size() == 1 && ds1[0].kind == DecisionKind::open_piece);
  CHECK(router.main_piece()->piece_id == "m1");
  CHECK(router.secondary_piece()->piece_id == "sec1");

  auto ds2 = router.open_piece(6, 6, "sec2");
  CHECK(ds2.size() == 2);
  CHECK(ds2[0].kind == DecisionKind::close_interruption);
  CHECK(ds2[1].kind == DecisionKind::open_piece);
  CHECK(router.secondary_piece()->piece_id == "sec2");
  CHECK(router.main_piece()->piece_id == "m1");

  // T-LANE-5: independent sequence coexists with main_music and survives
  // replacement.
  auto di1 = router.open_independent(7, 7, "indep_drums");
  CHECK(di1.size() == 1 && di1[0].kind == DecisionKind::open_independent);
  CHECK(router.independents().size() == 1);

  // Replace m1 with m2 (m2_part doesn't cover note 102 on ch 1).
  auto dr = router.open_piece(8, 8, "m2");
  CHECK(!dr.empty());
  CHECK(router.independents().size() == 1);

  // T-LANE-6: independent whose notes are covered by an active main_music part
  // is blocked / closed with 100 ms fade.
  (void)router.open_piece(9, 9, "m1");
  auto di_blocked = router.open_independent(10, 10, "indep_overlap");
  CHECK(di_blocked.size() == 1);
  CHECK(di_blocked[0].kind == DecisionKind::close_independent);
  CHECK(di_blocked[0].reason == DecisionReason::independent_covered_by_part);
  CHECK(di_blocked[0].fade_ms == 100);
}

void test_effects_lane_limits(const uint8_t limit) {
  Catalog cat = build_lane_catalog(limit);
  LaneRouter router(cat);
  for (uint8_t i = 0; i < limit; ++i) {
    auto d = router.open_effect(i, i, "eff_mid");
    CHECK(d.size() == 1 && d[0].kind == DecisionKind::open_effect);
  }
  CHECK(router.effects().size() == limit);

  // Lower priority than all active (eff_low has priority 5 < 10) -> dropped.
  auto d_drop = router.open_effect(100, 100, "eff_low");
  CHECK(d_drop.size() == 1 && d_drop[0].kind == DecisionKind::drop_effect);
  CHECK(router.effects().size() == limit);

  // Equal or higher priority (eff_high has priority 20 >= 10) -> cuts oldest
  // lowest-priority and opens.
  auto d_cut = router.open_effect(101, 101, "eff_high");
  CHECK(d_cut.size() == 2);
  CHECK(d_cut[0].kind == DecisionKind::cut_effect_copy);
  CHECK(d_cut[1].kind == DecisionKind::open_effect);
  CHECK(router.effects().size() == limit);
}

void test_effects_copies_and_limits() {
  // T-LANE-7 & T-LANE-8: limits at 1, 8, and 32 + max_copies=2.
  test_effects_lane_limits(1);
  test_effects_lane_limits(8);
  test_effects_lane_limits(32);

  Catalog cat = build_lane_catalog(8);
  LaneRouter router(cat);
  // eff_low has max_copies = 2.
  CHECK(router.open_effect(0, 0, "eff_low").size() == 1);
  CHECK(router.open_effect(1, 1, "eff_low").size() == 1);
  auto d3 = router.open_effect(2, 2, "eff_low");
  CHECK(d3.size() == 2);
  CHECK(d3[0].kind == DecisionKind::cut_effect_copy);
  CHECK(d3[1].kind == DecisionKind::open_effect);
  CHECK(router.effects().size() == 2);
}

void test_voices_lane() {
  // T-LANE-9 & T-LANE-10: voices limit 1 with priority replacement & rejection.
  Catalog cat = build_lane_catalog();
  LaneRouter router(cat);

  auto v1 = router.open_voice(0, 0, "voice_high"); // priority 50
  CHECK(v1.size() == 1 && v1[0].kind == DecisionKind::open_voice);
  CHECK(router.voice()->sequence_id == "voice_high");

  // Lower priority (10 < 50) -> rejected, original plays, protected HD stays.
  auto v_rej = router.open_voice(5, 5, "voice_low");
  CHECK(v_rej.size() == 1);
  CHECK(v_rej[0].kind == DecisionKind::reject_voice_lower_priority);
  CHECK(router.voice()->sequence_id == "voice_high");

  // Finish high, open low (10), then equal priority (10 >= 10) replaces.
  router.finish_voice();
  CHECK(!router.voice().has_value());
  CHECK(router.open_voice(10, 10, "voice_low").size() == 1);
  auto v_eq = router.open_voice(12, 12, "voice_eq");
  CHECK(v_eq.size() == 1 && v_eq[0].kind == DecisionKind::replace_voice);
  CHECK(router.voice()->sequence_id == "voice_eq");
}

void test_muting_and_attribution() {
  // T-LANE-11 & T-LANE-12: per-note muting and RF-9.4 / RF-9.5 attribution.
  Catalog cat = build_lane_catalog();
  LaneRouter router(cat);
  (void)router.open_piece(0, 0, "m1"); // part covers ch 0 (101), not ch 1 (102)

  const NoteEvent part_note = make_event(1, 0, 0, 0, 101, 10, 60);
  const NoteEvent piece_only_note = make_event(1, 4, 0, 1, 102, 11, 64);
  const NoteEvent unknown_note = make_event(1, 4, 0, 3, 999, 99, 70);
  const NoteEvent shared_note = make_event(1, 0, 0, 5, 701, 70, 65);

  auto eval1 = router.evaluate_frame(
      1, 0, {part_note, piece_only_note, unknown_note, shared_note});
  CHECK(eval1.attributions.size() == 4);
  // Part note: main_music, muted.
  CHECK(eval1.attributions[0].lane == LaneKind::main_music);
  CHECK(eval1.attributions[0].muted);
  // Piece note not covered by any part: main_music, NOT muted.
  CHECK(eval1.attributions[1].lane == LaneKind::main_music);
  CHECK(!eval1.attributions[1].muted);
  // Unknown note: fallback to effects, NOT muted.
  CHECK(eval1.attributions[2].lane == LaneKind::effects);
  CHECK(!eval1.attributions[2].muted);
  // Multi-lane score note (shared_music + eff_shared) without active match ->
  // effects (RF-9.5).
  CHECK(eval1.attributions[3].lane == LaneKind::effects);
  CHECK(!eval1.attributions[3].muted);

  // RF-1.7: disabling HD playback returns original notes from the same frame.
  router.set_sequence_hd_active("m1_part_strings", false);
  auto eval_hd_off = router.evaluate_frame(2, 0, {part_note});
  CHECK(!eval_hd_off.attributions[0].muted);
  CHECK(eval_hd_off.mute_mask == 0u);

  // `assert` is off in release builds: these checks abort on their own.
  const auto require = [](const bool ok, const char *what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      std::abort();
    }
  };
  router.set_sequence_hd_active("m1_part_strings", true);
  require(router.evaluate_frame(2, 0, {part_note}).mute_mask != 0u,
          "the part mutes its note again with HD on");

  // D-8: a tempo with no variant and `no_variant = original` releases the
  // original; back at the score's tempo, the part mutes it again.
  router.set_main_tempo_fallback(true);
  require(router.evaluate_frame(2, 0, {part_note}).mute_mask == 0u,
          "tempo fallback releases the original");
  router.set_main_tempo_fallback(false);
  require(router.evaluate_frame(2, 0, {part_note}).mute_mask != 0u,
          "back at the score's tempo the part mutes again");

  // Unreplaced score: attributed to main_music via unique catalog lane, never
  // muted.
  router.reset();
  const NoteEvent unreplaced_note = make_event(3, 0, 0, 4, 601, 60, 62);
  auto eval_unrepl = router.evaluate_frame(3, 0, {unreplaced_note});
  CHECK(eval_unrepl.attributions[0].lane == LaneKind::main_music);
  CHECK(!eval_unrepl.attributions[0].muted);

  // Leading candidate attribution when no active piece is open (RF-9.4).
  auto eval_lead = router.evaluate_frame(4, 0, {unknown_note}, {}, "sec1",
                                         LaneKind::secondary_music);
  CHECK(eval_lead.attributions[0].lane == LaneKind::secondary_music);
  CHECK(eval_lead.attributions[0].owner_piece_id == "sec1");
}

void test_arbitrator_order() {
  // T-OPEN-9 & T-OPEN-10: RF-7.10 5-tier order, deduplication, and stable
  // game-event order within each tier.
  Decision d5_a;
  d5_a.kind = DecisionKind::late_entry;
  d5_a.sequence_id = "s5a";
  Decision d5_b;
  d5_b.kind = DecisionKind::resumption;
  d5_b.sequence_id = "s5b";
  Decision d4;
  d4.kind = DecisionKind::relocate;
  d4.sequence_id = "s4";
  Decision d3;
  d3.kind = DecisionKind::segment_transition;
  d3.sequence_id = "s3";
  Decision d2;
  d2.kind = DecisionKind::replace_piece;
  d2.piece_id = "p2";
  Decision d1;
  d1.kind = DecisionKind::restore_state;
  d1.piece_id = "p1";

  // Include a duplicate of d3 to verify single application.
  auto ordered = arbitrate_frame_decisions({d5_a, d4, d3, d5_b, d2, d3, d1});
  CHECK(ordered.size() == 6);
  CHECK(ordered[0].kind == DecisionKind::restore_state);
  CHECK(ordered[1].kind == DecisionKind::replace_piece);
  CHECK(ordered[2].kind == DecisionKind::segment_transition);
  CHECK(ordered[3].kind == DecisionKind::relocate);
  CHECK(ordered[4].kind == DecisionKind::late_entry);
  CHECK(ordered[5].kind == DecisionKind::resumption);
}

} // namespace

int main() {
  test_main_music_lane();
  test_secondary_and_independents();
  test_effects_copies_and_limits();
  test_voices_lane();
  test_muting_and_attribution();
  test_arbitrator_order();
  std::printf("audio_recognition_lanes_test: ALL PASSED\n");
  return 0;
}
