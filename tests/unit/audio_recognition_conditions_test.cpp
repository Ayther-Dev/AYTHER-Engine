#include "audio_recognition/conditions.hpp"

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

void test_conditions_all_lanes_and_weights() {
  // T-COND-1, T-COND-2, T-COND-4:
  const std::vector<ConditionSpec> specs = {{"hp_low", 5}, {"boss_phase2", 3}};
  const ConditionValues all_true = {{"hp_low", true}, {"boss_phase2", true}};
  const ConditionValues one_false = {{"hp_low", true}, {"boss_phase2", false}};

  for (const LaneKind lane : {LaneKind::main_music, LaneKind::secondary_music,
                              LaneKind::effects, LaneKind::voices}) {
    AdaptiveConditionController ctrl("owner", lane, "seq_base", specs);
    TEST_CHECK(ctrl.evaluate_on_start(all_true).hd_allowed);
    TEST_CHECK(!ctrl.evaluate_on_start(one_false).hd_allowed);
  }

  TEST_CHECK(satisfied_condition_weight(specs, all_true) == 8);
  TEST_CHECK(satisfied_condition_weight(specs, one_false) == 0);
  // Clamping to 1..=8 (RNF-3).
  TEST_CHECK(satisfied_condition_weight({{"a", 0}, {"b", 99}},
                                        {{"a", true}, {"b", true}}) == 9);
}

void test_adaptive_stability_and_flicker() {
  // T-COND-5 & T-COND-6: 250 ms (15 frames at 60 fps) stability; flickering
  // condition does NOT switch; default crossfade 100 ms.
  const std::vector<AlternativeSpec> alts = {
      AlternativeSpec{"alt_intense", "seq_intense", {{"boss_phase2", 4}}}};
  AdaptiveConditionController ctrl("boss", LaneKind::main_music, "seq_base", {},
                                   alts, 0 /* default 100 ms */);
  (void)ctrl.evaluate_on_start({{"boss_phase2", false}});
  TEST_CHECK(ctrl.active_sequence_id() == "seq_base");

  // Flicker true for 10 frames (< 15), then false at frame 10 -> must NOT
  // switch!
  for (uint32_t f = 0; f < 10; ++f) {
    auto r = ctrl.process_frame(f, f, {{"boss_phase2", true}});
    TEST_CHECK(!r.changed);
  }
  TEST_CHECK(!ctrl.process_frame(10, 10, {{"boss_phase2", false}}).changed);
  TEST_CHECK(ctrl.active_sequence_id() == "seq_base");

  // Stay true for 15 frames (ticks 11..26) -> switches at tick 26 with 100 ms
  // crossfade!
  bool switched = false;
  for (uint32_t f = 11; f <= 26; ++f) {
    auto r = ctrl.process_frame(f, f, {{"boss_phase2", true}});
    if (r.changed) {
      switched = true;
      TEST_CHECK(r.active_sequence_id == "seq_intense");
      TEST_CHECK(r.crossfade_ms == 100);
      TEST_CHECK(r.decisions.size() == 1);
      TEST_CHECK(r.decisions[0].kind == DecisionKind::condition_change);
    }
  }
  TEST_CHECK(switched);
}

void test_per_part_conditions_and_effects_invariance() {
  // T-COND-7 & T-COND-8:
  AdaptiveConditionController music("p1", LaneKind::main_music, "seq_p1", {});
  music.add_part_conditions(2, {{"drums_on", 2}}, {{"drums_on", false}});
  TEST_CHECK(!music.parts()[0].hd_allowed);

  bool part_enabled = false;
  for (uint32_t f = 0; f <= 15; ++f) {
    auto r = music.process_frame(f, f, {{"drums_on", true}});
    if (!r.decisions.empty() && r.decisions[0].part_id == 2) {
      part_enabled = true;
    }
  }
  TEST_CHECK(part_enabled);
  TEST_CHECK(music.parts()[0].hd_allowed);

  // T-COND-8: effects and voices evaluate conditions ONLY at start.
  AdaptiveConditionController eff("sfx1", LaneKind::effects, "sfx1",
                                  {{"can_play", 1}});
  TEST_CHECK(eff.evaluate_on_start({{"can_play", true}}).hd_allowed);
  for (uint32_t f = 0; f <= 30; ++f) {
    auto r = eff.process_frame(f, f, {{"can_play", false}});
    TEST_CHECK(!r.changed);
    TEST_CHECK(r.hd_allowed);
  }
}

void test_author_settings_all_entry_paths() {
  // T-5.06 (RF-11.1): parameterized check across all entry paths.
  CatalogPiece piece;
  piece.id = "p_boss";
  piece.score_id = "sc_boss";
  piece.lane = LaneKind::main_music;
  piece.priority = 25;
  piece.crossfade_ms = 80;

  CatalogSequence seq;
  seq.id = "seq_boss";
  seq.piece_id = "p_boss";
  seq.score_id = "sc_boss";
  seq.lane = LaneKind::main_music;
  seq.fixed = false;
  seq.independent = false;
  seq.volume_eighth_db = -6;
  seq.entry_point_samples = 4410;
  seq.fade_in_ms = 20;
  seq.fade_out_ms = 120;
  seq.no_variant = NoVariantPolicy::original;
  seq.tempo_variants = {TempoVariant{"v1", 3579139413ULL, "v1.flac", {}}};
  seq.correspondence_points = {{0, 0}, {60, 48000}};

  CatalogScore sc;
  sc.id = "sc_boss";

  Catalog cat = Catalog::from_data("settings-test", 8, {piece}, {seq}, {sc});

  const EntryPath paths[] = {
      EntryPath::exact_opening,        EntryPath::instrument_match,
      EntryPath::variant_match,        EntryPath::part_entry,
      EntryPath::late_entry,           EntryPath::resumption,
      EntryPath::tempo_variant_return, EntryPath::hd_reenabled,
  };
  for (const EntryPath p : paths) {
    const AuthorSettings s = resolve_author_settings(cat, "seq_boss", p);
    TEST_CHECK(s.found);
    TEST_CHECK(s.lane == LaneKind::main_music);
    TEST_CHECK(s.priority == 25);
    TEST_CHECK(!s.fixed);
    TEST_CHECK(s.volume_eighth_db == -6);
    TEST_CHECK(s.entry_point_samples == 4410);
    TEST_CHECK(s.fade_in_ms == 20);
    TEST_CHECK(s.fade_out_ms == 120);
    TEST_CHECK(s.crossfade_ms == 80);
    TEST_CHECK(s.no_variant == NoVariantPolicy::original);
    TEST_CHECK(s.tempo_variants.size() == 1);
    TEST_CHECK(s.correspondence_points.size() == 2);
  }
}

} // namespace

int main() {
  test_conditions_all_lanes_and_weights();
  test_adaptive_stability_and_flicker();
  test_per_part_conditions_and_effects_invariance();
  test_author_settings_all_entry_paths();
  std::printf("audio_recognition_conditions_test: ALL PASSED\n");
  return 0;
}
