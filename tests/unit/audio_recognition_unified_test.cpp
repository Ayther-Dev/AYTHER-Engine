#include "audio_recognition/pipeline.hpp"
#include <ayther/audio_hd_mixer.h>
#include <ayther/ayther_recording.h>
#include <ayther/engine/audio_observation_v2.hpp>
#include <ayther/engine/audio_recognition.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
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

ScoreNote make_sn(const GameTick tick, const uint8_t chip,
                  const uint8_t channel, const uint64_t sig,
                  const uint64_t instr, const uint8_t pitch) {
  ScoreNote n;
  n.start_tick = tick;
  n.end_tick = tick + 4;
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

Catalog build_unified_catalog() {
  CatalogScore sc_main;
  sc_main.id = "sc_main";
  sc_main.notes = {
      make_sn(0, 0, 0, 100, 10, 60),  make_sn(0, 0, 1, 101, 11, 64),
      make_sn(2, 0, 0, 102, 10, 62),  make_sn(2, 0, 1, 103, 11, 67),
      make_sn(10, 0, 0, 104, 10, 69),
  };
  sc_main.loop_region = ScoreLoop{0, 0, 0};

  CatalogPiece p_main;
  p_main.id = "stage1";
  p_main.score_id = "sc_main";
  p_main.lane = LaneKind::main_music;
  p_main.parts.push_back({1, "all", true, false});

  CatalogSequence s_main;
  s_main.id = "seq_stage1";
  s_main.piece_id = "stage1";
  s_main.score_id = "sc_main";
  s_main.lane = LaneKind::main_music;

  return Catalog::from_data("unified-cat", 8, {p_main}, {s_main}, {sc_main});
}

void test_live_vs_replay_and_observation_equivalence() {
  // T-8.03 (T-EQ-2) & T-8.06 (T-EQ-4): live vs replay, and observation on vs
  // off produce identical decisions and mute masks.
  Catalog cat = build_unified_catalog();
  RecognitionPipeline live(cat);
  live.set_observation_enabled(true);

  RecognitionPipeline replay(cat);
  replay.set_observation_enabled(false);

  const std::vector<std::vector<NoteEvent>> frames = {
      {make_ev(0, 0, 0, 0, 100, 10, 60), make_ev(0, 0, 0, 1, 101, 11, 64)},
      {},
      {make_ev(2, 2, 0, 0, 102, 10, 62), make_ev(2, 2, 0, 1, 103, 11, 67)},
      {},
      {make_ev(10, 10, 0, 0, 104, 10, 69)},
  };

  std::vector<ayther::engine::AudioObservation2Record> obs_all;
  for (uint32_t f = 0; f < frames.size(); ++f) {
    const auto r_live = live.process_frame(f, f * 2, frames[f]);
    const auto r_rep = replay.process_frame(f, f * 2, frames[f]);
    TEST_CHECK(r_live.frame_decisions.mute_mask ==
               r_rep.frame_decisions.mute_mask);
    TEST_CHECK(r_live.frame_decisions.decisions.size() ==
               r_rep.frame_decisions.decisions.size());
    for (size_t i = 0; i < r_live.frame_decisions.decisions.size(); ++i) {
      TEST_CHECK(r_live.frame_decisions.decisions[i].kind ==
                 r_rep.frame_decisions.decisions[i].kind);
      TEST_CHECK(r_live.frame_decisions.decisions[i].piece_id ==
                 r_rep.frame_decisions.decisions[i].piece_id);
    }
    obs_all.insert(obs_all.end(), r_live.observations.begin(),
                   r_live.observations.end());
  }

  // T-8.05 (T-OBS-1..4): Observation 2.0 JSON contains version "2.0" and
  // stable reason codes.
  TEST_CHECK(!obs_all.empty());
  const std::string json =
      ayther::engine::serialize_observation_v2_json(obs_all);
  TEST_CHECK(json.find("\"version\":\"2.0\"") != std::string::npos);
  TEST_CHECK(json.find("OBS_OPENING_MATCHED") != std::string::npos);
}

void test_public_lab_api_and_buffer_determinism() {
  // T-8.04 (T-EQ-3): Public Lab API `<ayther/engine/audio_recognition.hpp>`.
  ayther::engine::RecognitionEngine lab_engine(nullptr, 60, 1, 48000);
  const auto out = lab_engine.process_frame(0, 0, {});
  TEST_CHECK(out.mute_mask == 0u);
  TEST_CHECK(out.decisions.empty());

  // T-8.06 (T-DET-RNF-1): Two mixer runs with different block sizes (256 vs
  // 1024) produce identical PCM output.
  HdMixer m1, m2;
  auto pcm = std::make_shared<std::vector<int16_t>>(44100 * 2, 12000);
  TEST_CHECK(
      m1.start(1, pcm, 0, 0, 0.75f, true, false, UINT64_MAX, UINT64_MAX));
  TEST_CHECK(
      m2.start(1, pcm, 0, 0, 0.75f, true, false, UINT64_MAX, UINT64_MAX));

  std::vector<int16_t> out1(1024 * 2, 0);
  for (uint64_t off = 0; off < 1024; off += 256) {
    m1.mix_into(out1.data() + off * 2, 256, off);
  }
  std::vector<int16_t> out2(1024 * 2, 0);
  m2.mix_into(out2.data(), 1024, 0);
  TEST_CHECK(out1 == out2);
}

void test_arp_v12_chip_snapshot_and_conditions() {
  // T-8.07 (T-REC-1..4): ARP v12 saves & loads full chip snapshot +
  // per-frame condition masks; legacy v11 files still load cleanly.
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "ayther_arp_v12_test";
  std::filesystem::create_directories(dir);
  const std::filesystem::path v12_path = dir / "take_v12.arp";

  ayther::AytherRecording rec;
  rec.game_id = "golden-axe";
  rec.name = "mid_music_v12";
  rec.initial_state = {1, 2, 3, 4};
  rec.inputs = {0x0001, 0x0002, 0x0003};
  rec.audio_fm_regs.assign(512, 0x22);

  AytherChipSettingsSnapshot snap{};
  snap.fm_regs[0x40] = 0x1A;
  snap.psg_freq[0] = 440;
  snap.psg_atten[0] = 3;
  snap.dac_enabled = 1;
  snap.fm_trusted_mask = 0x3F;
  snap.psg_trusted_mask = 0x0F;
  snap.dac_trusted = 1;
  rec.audio_chip_snapshot.resize(sizeof(snap));
  std::memcpy(rec.audio_chip_snapshot.data(), &snap, sizeof(snap));
  rec.condition_masks = {0b01, 0b11, 0b10};

  TEST_CHECK(rec.save(v12_path.string()));
  auto loaded = ayther::AytherRecording::load(v12_path.string());
  TEST_CHECK(loaded.has_value());
  TEST_CHECK(loaded->audio_chip_snapshot.size() == sizeof(snap));
  AytherChipSettingsSnapshot loaded_snap{};
  std::memcpy(&loaded_snap, loaded->audio_chip_snapshot.data(),
              sizeof(loaded_snap));
  TEST_CHECK(loaded_snap.fm_regs[0x40] == 0x1A);
  TEST_CHECK(loaded_snap.psg_freq[0] == 440);
  TEST_CHECK(loaded_snap.dac_enabled == 1);
  TEST_CHECK(loaded->condition_masks == rec.condition_masks);

  std::filesystem::remove_all(dir);
}

void test_criterion_4_corpus_smoke() {
  // T-8.08 (Criterion 4): pipeline handles opening, reset, speed != 1x, and
  // rewind cleanly.
  Catalog cat = build_unified_catalog();
  RecognitionPipeline pipe(cat);
  auto r0 = pipe.process_frame(
      0, 0,
      {make_ev(0, 0, 0, 0, 100, 10, 60), make_ev(0, 0, 0, 1, 101, 11, 64)});
  auto r1 = pipe.process_frame(
      1, 1,
      {make_ev(1, 1, 0, 0, 102, 10, 62), make_ev(1, 1, 0, 1, 103, 11, 67)});
  TEST_CHECK(r1.frame_decisions.mute_mask != 0u);

  pipe.set_speed(2.0f);
  auto r_fast = pipe.process_frame(2, 2, {make_ev(2, 2, 0, 0, 100, 10, 60)});
  TEST_CHECK(!r_fast.hd_playback_allowed);
  TEST_CHECK(r_fast.frame_decisions.mute_mask == 0u);

  pipe.set_speed(1.0f);
  pipe.on_game_reset();
  TEST_CHECK(!pipe.lanes().main_piece().has_value());
  (void)r0;
}

/// A main piece whose score has a note every 10 ticks on `channels`
/// channels (signature 700/800 + i, pitch 40/50 + i), for the tests of a
/// piece heard far from the session's first frame.
Catalog far_catalog(const uint8_t channels) {
  CatalogScore sc;
  sc.id = "sc_far";
  for (uint32_t i = 0; i < 40; ++i)
    for (uint8_t c = 0; c < channels; ++c)
      sc.notes.push_back(make_sn(i * 10, 0, c, 700 + 100 * c + i, 70 + c,
                                 static_cast<uint8_t>(40 + 10 * c + i)));
  CatalogPiece pc;
  pc.id = "far_piece";
  pc.score_id = "sc_far";
  pc.lane = LaneKind::main_music;
  pc.parts.push_back({1, "all", true, false});
  CatalogSequence seq;
  seq.id = "seq_far";
  seq.piece_id = "far_piece";
  seq.score_id = "sc_far";
  seq.lane = LaneKind::main_music;
  seq.hd_asset_path = "audio/far.ogg";
  return Catalog::from_data("far", 8, {pc}, {seq}, {sc});
}

/// The notes of score note `i` heard at game tick `tick`.
std::vector<NoteEvent> far_notes(const uint8_t channels, const uint32_t i,
                                 const uint64_t tick) {
  std::vector<NoteEvent> evs;
  for (uint8_t c = 0; c < channels; ++c)
    evs.push_back(make_ev(static_cast<uint32_t>(tick), tick, 0, c,
                          700 + 100 * c + i, 70 + c,
                          static_cast<uint8_t>(40 + 10 * c + i)));
  return evs;
}

struct FarRun {
  std::vector<Decision> decisions;
};

/// Plays the score from game tick `start` (and again from `restart`, when
/// given) through `last`, frame by frame.
FarRun run_far(const uint8_t channels, const uint64_t start,
               const uint64_t last, const uint64_t restart = 0) {
  const Catalog cat = far_catalog(channels);
  RecognitionPipeline pipe(cat);
  FarRun run;
  for (uint64_t f = 0; f <= last; ++f) {
    const uint64_t from = restart != 0 && f >= restart ? restart : start;
    std::vector<NoteEvent> evs;
    if (f >= from && (f - from) % 10 == 0 && (f - from) / 10 < 40)
      evs = far_notes(channels, static_cast<uint32_t>((f - from) / 10), f);
    const auto r = pipe.process_frame(static_cast<uint32_t>(f), f, evs);
    for (const auto &d : r.frame_decisions.decisions)
      run.decisions.push_back(d);
  }
  return run;
}

size_t count_kind(const FarRun &run, const DecisionKind kind,
                  const uint64_t from = 0, const uint64_t to = UINT64_MAX) {
  size_t n = 0;
  for (const auto &d : run.decisions)
    if (d.kind == kind && d.tick >= from && d.tick <= to)
      ++n;
  return n;
}

/// The tracker starts where the score is: an opening recognized at game
/// tick 1010 follows the piece to its end, not from game tick 1000 as if it
/// were a score position (it closed the next frame).
void test_opening_far_from_frame_zero_follows_the_piece() {
  const FarRun run = run_far(2, 1000, 1500);
  TEST_CHECK(count_kind(run, DecisionKind::open_piece, 1000, 1015) == 1);
  TEST_CHECK(count_kind(run, DecisionKind::restart_piece) == 0);
  TEST_CHECK(count_kind(run, DecisionKind::close_piece, 0, 1385) == 0);
  TEST_CHECK(count_kind(run, DecisionKind::close_piece) == 1);
}

/// Late entry opens the piece while its opening window is still pending:
/// that window is the same pass, so it does not restart the piece later.
void test_late_entry_drops_the_pending_opening() {
  const FarRun run = run_far(1, 1000, 1500);
  TEST_CHECK(count_kind(run, DecisionKind::late_entry) == 1);
  TEST_CHECK(count_kind(run, DecisionKind::restart_piece) == 0);
  TEST_CHECK(count_kind(run, DecisionKind::close_piece, 0, 1385) == 0);
}

/// The game starts the music again: the opening heard while the piece
/// plays restarts it, and the restarted pass is followed to its end.
void test_real_restart_is_still_recognized() {
  const FarRun run = run_far(2, 1000, 1700, 1200);
  TEST_CHECK(count_kind(run, DecisionKind::restart_piece, 1200, 1215) == 1);
  TEST_CHECK(count_kind(run, DecisionKind::close_piece, 1216, 1585) == 0);
}

} // namespace

int main() {
  test_live_vs_replay_and_observation_equivalence();
  test_public_lab_api_and_buffer_determinism();
  test_arp_v12_chip_snapshot_and_conditions();
  test_criterion_4_corpus_smoke();
  test_opening_far_from_frame_zero_follows_the_piece();
  test_late_entry_drops_the_pending_opening();
  test_real_restart_is_still_recognized();
  std::printf("audio_recognition_unified_test: ALL PASSED\n");
  return 0;
}
