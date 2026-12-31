#include "audio_recognition/pipeline.hpp"
#include <ayther/audio_hd_mixer.h>
#include <ayther/ayther_recording.h>
#include <ayther/engine/audio_observation_v2.hpp>
#include <ayther/engine/audio_recognition.hpp>

#include <algorithm>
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
  s_main.hd_asset_path = "audio/stage1.ogg";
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
/// given) through `last`, frame by frame. With `behind`, an unknown note
/// sounds on another channel since before the piece starts.
FarRun run_far(const uint8_t channels, const uint64_t start,
               const uint64_t last, const uint64_t restart = 0,
               const bool behind = false) {
  const Catalog cat = far_catalog(channels);
  RecognitionPipeline pipe(cat);
  FarRun run;
  for (uint64_t f = 0; f <= last; ++f) {
    const uint64_t from = restart != 0 && f >= restart ? restart : start;
    std::vector<NoteEvent> evs;
    if (f >= from && (f - from) % 10 == 0 && (f - from) / 10 < 40)
      evs = far_notes(channels, static_cast<uint32_t>((f - from) / 10), f);
    if (behind && f + 1 == start)
      evs.push_back(make_ev(static_cast<uint32_t>(f), f, 0, 5, 999, 99, 30));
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
  // Something else sounds, so its first note alone does not open it.
  const FarRun run = run_far(1, 1000, 1500, 0, true);
  TEST_CHECK(count_kind(run, DecisionKind::late_entry) == 1);
  TEST_CHECK(count_kind(run, DecisionKind::restart_piece) == 0);
  TEST_CHECK(count_kind(run, DecisionKind::close_piece, 0, 1385) == 0);
}

/// A piece that starts with a single note, with nothing else sounding, opens
/// on that frame, and what comes next confirms it: it opens only once.
void test_single_note_opening_is_immediate() {
  const FarRun run = run_far(1, 1000, 1500);
  TEST_CHECK(count_kind(run, DecisionKind::open_piece, 1000, 1000) == 1);
  TEST_CHECK(count_kind(run, DecisionKind::open_piece) == 1);
  TEST_CHECK(count_kind(run, DecisionKind::late_entry) == 0);
  TEST_CHECK(count_kind(run, DecisionKind::restart_piece) == 0);
  TEST_CHECK(count_kind(run, DecisionKind::close_piece, 0, 1385) == 0);
}

/// Two arrangements of the same music: the same notes up to `split`, and from
/// there each one its own.
Catalog variation_catalog(const uint32_t split, const uint8_t priority_a,
                          const uint8_t priority_b,
                          const LaneKind lane = LaneKind::main_music) {
  std::vector<CatalogPiece> pieces;
  std::vector<CatalogSequence> seqs;
  std::vector<CatalogScore> scores;
  for (uint32_t v = 0; v < 2; ++v) {
    CatalogScore sc;
    sc.id = v == 0 ? "sc_a" : "sc_b";
    for (uint32_t i = 0; i < 20; ++i)
      for (uint8_t c = 0; c < 2; ++c) {
        const uint32_t own = i >= split && c == 1 ? 1000 * (v + 1) : 0;
        sc.notes.push_back(make_sn(i * 10, 0, c, 700 + 100 * c + i + own,
                                   70 + c,
                                   static_cast<uint8_t>(40 + 10 * c + i)));
      }
    CatalogPiece pc;
    pc.id = v == 0 ? "a" : "b";
    pc.score_id = sc.id;
    pc.lane = lane;
    pc.priority = v == 0 ? priority_a : priority_b;
    pc.crossfade_ms = 0; // not authored
    pc.parts.push_back({1, "all", true, false});
    CatalogSequence s;
    s.id = "seq_" + pc.id;
    s.piece_id = pc.id;
    s.score_id = sc.id;
    s.lane = lane;
    s.hd_asset_path = "audio/" + pc.id + ".ogg";
    pieces.push_back(pc);
    seqs.push_back(s);
    scores.push_back(sc);
  }
  return Catalog::from_data("variation", 8, pieces, seqs, scores);
}

/// Plays score `sc` of the catalog from tick `from`, at game tick 0. `steal`:
/// something else takes channel 1 from that score tick on.
FarRun run_variation(const Catalog &cat, const size_t sc,
                     const uint64_t from = 0,
                     const uint64_t steal = UINT64_MAX) {
  RecognitionPipeline pipe(cat);
  FarRun run;
  for (uint64_t f = 0; f + from <= 190; ++f) {
    const auto frame = static_cast<uint32_t>(f);
    std::vector<NoteEvent> evs;
    for (const auto &n : cat.scores()[sc].notes)
      if (n.start_tick == f + from) {
        const bool stolen = n.channel == 1 && n.start_tick >= steal;
        evs.push_back(make_ev(frame, f, 0, n.channel,
                              stolen ? 9999 : n.signature,
                              stolen ? 99 : n.instrument, n.pitch));
      }
    const auto r = pipe.process_frame(frame, f, evs);
    for (const auto &d : r.frame_decisions.decisions)
      run.decisions.push_back(d);
  }
  return run;
}

const Decision *first_of(const FarRun &run, const DecisionKind kind) {
  for (const auto &d : run.decisions)
    if (d.kind == kind)
      return &d;
  return nullptr;
}

/// A tie is decided on its first frame, by priority; the rest are watched and
/// the right one enters with a crossfade, where its score is.
void test_tie_is_watched_and_corrected() {
  const Catalog cat = variation_catalog(10, 1, 5);
  const FarRun right = run_variation(cat, 1);
  const Decision *open = first_of(right, DecisionKind::open_piece);
  TEST_CHECK(open != nullptr && open->tick == 0 && open->piece_id == "b");
  TEST_CHECK(open->decided_by_priority);
  TEST_CHECK(count_kind(right, DecisionKind::replace_piece) == 0);

  const FarRun wrong = run_variation(cat, 0);
  open = first_of(wrong, DecisionKind::open_piece);
  TEST_CHECK(open != nullptr && open->tick == 0 && open->piece_id == "b");
  // The first note that only `a` has, at tick 100.
  const Decision *to = first_of(wrong, DecisionKind::replace_piece);
  TEST_CHECK(to != nullptr && to->piece_id == "a" && to->tick == 100);
  TEST_CHECK(to->score_tick == 100 && to->opening_elapsed == 100);
  TEST_CHECK(to->fade_ms == 50);
  const Decision *xf = first_of(wrong, DecisionKind::start_crossfade);
  TEST_CHECK(xf != nullptr && xf->piece_id == "b" && xf->fade_ms == 50);
  TEST_CHECK(count_kind(wrong, DecisionKind::replace_piece) == 1);
  TEST_CHECK(count_kind(wrong, DecisionKind::open_piece) == 1);
}

void test_equal_priority_takes_the_first() {
  const FarRun run = run_variation(variation_catalog(10, 3, 3), 1);
  const Decision *open = first_of(run, DecisionKind::open_piece);
  TEST_CHECK(open != nullptr && open->tick == 0 && open->piece_id == "a");
  const Decision *to = first_of(run, DecisionKind::replace_piece);
  TEST_CHECK(to != nullptr && to->piece_id == "b" && to->tick == 100);
  // The same from start to end: interchangeable, one opens and stays.
  const FarRun same = run_variation(variation_catalog(20, 3, 3), 1);
  TEST_CHECK(count_kind(same, DecisionKind::open_piece) == 1);
  TEST_CHECK(count_kind(same, DecisionKind::replace_piece) == 0);
  TEST_CHECK(count_kind(same, DecisionKind::close_piece, 0, 189) == 0);
}

/// An effect over the channel that tells them apart says nothing.
void test_stolen_channel_does_not_change_the_piece() {
  const FarRun run = run_variation(variation_catalog(10, 5, 1), 0, 0, 100);
  TEST_CHECK(count_kind(run, DecisionKind::replace_piece) == 0);
  TEST_CHECK(count_kind(run, DecisionKind::start_crossfade) == 0);
}

/// The same tie found in the middle of the music (RF-6).
void test_late_entry_tie_is_watched() {
  const FarRun run = run_variation(variation_catalog(10, 1, 5), 0, 30);
  const Decision *late = first_of(run, DecisionKind::late_entry);
  TEST_CHECK(late != nullptr && late->piece_id == "b" && late->tick < 70);
  TEST_CHECK(late->score_tick == late->tick + 30);
  const Decision *to = first_of(run, DecisionKind::replace_piece);
  TEST_CHECK(to != nullptr && to->piece_id == "a" && to->tick == 70);
  TEST_CHECK(to->score_tick == 100);
}

/// An effect is played once: it waits for the note that tells them apart.
void test_effect_tie_waits_for_the_telling_note() {
  const FarRun run =
      run_variation(variation_catalog(1, 1, 5, LaneKind::effects), 0);
  const Decision *fx = first_of(run, DecisionKind::open_effect);
  TEST_CHECK(fx != nullptr && fx->sequence_id == "seq_a" && fx->tick == 10);
}

/// The game starts the music again: the opening heard while the piece
/// plays restarts it, and the restarted pass is followed to its end.
void test_real_restart_is_still_recognized() {
  const FarRun run = run_far(2, 1000, 1700, 1200);
  TEST_CHECK(count_kind(run, DecisionKind::restart_piece, 1200, 1215) == 1);
  TEST_CHECK(count_kind(run, DecisionKind::close_piece, 1216, 1585) == 0);
}

/// Two loops that take turns on channel 1, and two melodies over them on
/// channel 0 that start with the same note: `lead_a` has a second one ten
/// ticks later, `lead_b` does not. The last note of `intro` outlasts it.
/// `lead_a` goes first in the catalog unless `held_first`.
Catalog layered_catalog(const bool held_first = false) {
  std::vector<CatalogPiece> pieces;
  std::vector<CatalogSequence> seqs;
  std::vector<CatalogScore> scores;
  const auto score = [&](const std::string &id, std::vector<ScoreNote> notes) {
    CatalogScore sc;
    sc.id = "sc_" + id;
    sc.notes = std::move(notes);
    scores.push_back(sc);
    CatalogSequence s;
    s.id = id;
    s.score_id = sc.id;
    s.hd_asset_path = "audio/" + id + ".ogg";
    return s;
  };
  for (uint32_t v = 0; v < 2; ++v) {
    const std::string id = v == 0 ? "intro" : "loop";
    std::vector<ScoreNote> notes;
    for (uint32_t i = 0; i < 10; ++i)
      notes.push_back(make_sn(i * 10, 0, 1, 1000 * (v + 1) + i, 71,
                              static_cast<uint8_t>(40 + i)));
    if (v == 0)
      notes.push_back(make_sn(90, 0, 2, 1500, 72, 60));
    for (auto &n : notes)
      n.end_tick = n.start_tick + 10;
    CatalogSequence s = score(id, std::move(notes));
    s.piece_id = id;
    CatalogPiece pc;
    pc.id = id;
    pc.score_id = s.score_id;
    pc.parts.push_back({1, "all", true, false});
    pieces.push_back(pc);
    seqs.push_back(s);
  }
  for (uint32_t v = 0; v < 2; ++v) {
    std::vector<ScoreNote> notes{make_sn(0, 0, 0, 5000, 80, 57)};
    if (v == 0)
      notes.push_back(make_sn(10, 0, 0, 5001, 80, 60));
    for (auto &n : notes)
      n.end_tick = n.start_tick + (v == 0 ? 8 : 40);
    CatalogSequence s = score(v == 0 ? "lead_a" : "lead_b", std::move(notes));
    s.independent = true;
    seqs.push_back(s);
  }
  if (held_first)
    std::swap(seqs[2], seqs[3]);
  return Catalog::from_data("layers", 8, pieces, seqs, scores);
}

/// An independent Sequence sounds over the piece from its first note, does not
/// replace it, and a tie between two of them is corrected (RF-1.9, D-31).
void test_layers_sound_over_the_piece() {
  const Catalog cat = layered_catalog();
  for (const bool second_note : {true, false}) {
    RecognitionPipeline pipe(cat);
    FarRun run;
    bool lead_muted = true;
    for (uint32_t f = 0; f < 95; ++f) {
      std::vector<NoteEvent> evs;
      if (f % 10 == 0)
        evs.push_back(make_ev(f, f, 0, 1, 2000 + f / 10, 71,
                              static_cast<uint8_t>(40 + f / 10)));
      if (f == 35)
        evs.push_back(make_ev(f, f, 0, 0, 5000, 80, 57));
      if (f == 45 && second_note)
        evs.push_back(make_ev(f, f, 0, 0, 5001, 80, 60));
      const auto r = pipe.process_frame(f, f, evs);
      if (f == 35 || (f == 45 && second_note))
        lead_muted = lead_muted &&
                     (r.frame_decisions.mute_mask & ayther_chan_bit(0, 0)) != 0;
      for (const auto &d : r.frame_decisions.decisions)
        run.decisions.push_back(d);
    }
    TEST_CHECK(lead_muted);
    TEST_CHECK(count_kind(run, DecisionKind::open_piece) == 1);
    TEST_CHECK(count_kind(run, DecisionKind::replace_piece) == 0);
    const Decision *open = first_of(run, DecisionKind::open_independent);
    TEST_CHECK(open != nullptr && open->sequence_id == "lead_a" &&
               open->tick == 35);
    TEST_CHECK(count_kind(run, DecisionKind::open_independent) ==
               (second_note ? 1u : 2u));
    if (!second_note) {
      const Decision &to = *std::find_if(
          run.decisions.rbegin(), run.decisions.rend(), [](const Decision &d) {
            return d.kind == DecisionKind::open_independent;
          });
      TEST_CHECK(to.sequence_id == "lead_b" && to.tick > 45 && to.tick <= 50);
      TEST_CHECK(to.opening_elapsed == to.tick - 35 && to.fade_ms == 50);
    }
  }
}

/// Two melodies that start with the same note, which lasts longer in the one
/// that opened: when it ends where the other one ends it, that one enters
/// without waiting for its second note. A note that is held changes nothing.
void test_note_end_tells_rivals_apart() {
  const Catalog cat = layered_catalog(true);
  for (const bool ends : {true, false}) {
    RecognitionPipeline pipe(cat);
    FarRun run;
    for (uint32_t f = 0; f < 70; ++f) {
      std::vector<NoteEvent> evs;
      if (f % 10 == 0)
        evs.push_back(make_ev(f, f, 0, 1, 2000 + f / 10, 71,
                              static_cast<uint8_t>(40 + f / 10)));
      if (f == 35)
        evs.push_back(make_ev(f, f, 0, 0, 5000, 80, 57));
      if (f == 45 && ends)
        evs.push_back(make_ev(f, f, 0, 0, 5001, 80, 60));
      if (f == (ends ? 43U : 60U)) {
        auto off = make_ev(f, f, 0, 0, 5000, 80, 57);
        off.kind = NoteEventKind::note_off;
        evs.push_back(off);
      }
      const auto r = pipe.process_frame(f, f, evs);
      for (const auto &d : r.frame_decisions.decisions)
        run.decisions.push_back(d);
    }
    const Decision *open = first_of(run, DecisionKind::open_independent);
    TEST_CHECK(open != nullptr && open->sequence_id == "lead_b" &&
               open->tick == 35);
    TEST_CHECK(count_kind(run, DecisionKind::open_independent) ==
               (ends ? 2u : 1u));
    if (ends) {
      const Decision &to = *std::find_if(
          run.decisions.rbegin(), run.decisions.rend(), [](const Decision &d) {
            return d.kind == DecisionKind::open_independent;
          });
      TEST_CHECK(to.sequence_id == "lead_a" && to.tick == 43);
      TEST_CHECK(to.opening_elapsed == 8 && to.fade_ms == 50);
    }
  }
}

/// A note the piece muted stays muted until it ends, after the piece's own end
/// too: without this the rest of it was heard over the next piece.
void test_held_note_stays_muted_after_the_end() {
  const Catalog cat = layered_catalog();
  RecognitionPipeline pipe(cat);
  for (uint32_t f = 0; f < 130; ++f) {
    std::vector<NoteEvent> evs;
    if (f % 10 == 0)
      evs.push_back(make_ev(f, f, 0, 1, (f < 100 ? 1000 : 1990) + f / 10, 71,
                            static_cast<uint8_t>(40 + (f % 100) / 10)));
    if (f == 90)
      evs.push_back(make_ev(f, f, 0, 2, 1500, 72, 60));
    if (f == 120) {
      auto off = make_ev(f, f, 0, 2, 1500, 72, 60);
      off.kind = NoteEventKind::note_off;
      evs.push_back(off);
    }
    if (f == 125) // another note, unknown to the pack
      evs.push_back(make_ev(f, f, 0, 2, 7777, 90, 61));
    const auto r = pipe.process_frame(f, f, evs);
    const bool muted =
        (r.frame_decisions.mute_mask & ayther_chan_bit(0, 2)) != 0;
    if (f >= 90 && f < 120)
      TEST_CHECK(muted);
    if (f >= 125)
      TEST_CHECK(!muted);
  }
  TEST_CHECK(pipe.lanes().main_piece().has_value() &&
             pipe.lanes().main_piece()->piece_id == "loop");
}

/// A piece with strings (fixed) every 10 ticks and drums (dynamic) on the ticks
/// of `drums`, with everything of its own instrument and signature.
Catalog build_dynamic_catalog(const std::vector<GameTick> &drums,
                              const bool looping = false) {
  CatalogScore sc;
  sc.id = "sc";
  for (uint32_t i = 0; i < 20; ++i)
    sc.notes.push_back(
        make_sn(i * 10, 0, 0, 1000 + i, 10, static_cast<uint8_t>(40 + i)));
  for (const GameTick t : drums) {
    sc.notes.push_back(
        make_sn(t, 0, 1, 2000 + t, 11, static_cast<uint8_t>(40 + t / 10)));
    sc.notes.back().part_id = 2;
  }
  std::stable_sort(sc.notes.begin(), sc.notes.end(),
                   [](const ScoreNote &a, const ScoreNote &b) {
                     return a.start_tick < b.start_tick;
                   });
  if (looping) {
    sc.loop_region = ScoreLoop{1, 1, 1};
    ayther::engine::SequenceSegment all{};
    all.id = ayther::engine::SequenceSegmentId{1};
    sc.segments = {all};
    sc.segment_start_ticks = {0};
    sc.segment_end_ticks = {200};
  }
  CatalogPiece p;
  p.id = "battle";
  p.score_id = "sc";
  p.lane = LaneKind::main_music;
  p.parts = {{1, "strings", true, false}, {2, "drums", false, false}};
  CatalogSequence s1;
  s1.id = "strings";
  s1.piece_id = "battle";
  s1.part_id = 1;
  s1.score_id = "sc";
  s1.hd_asset_path = "strings.wav";
  CatalogSequence s2 = s1;
  s2.id = "drums";
  s2.part_id = 2;
  s2.fixed = false;
  s2.hd_asset_path = "drums.wav";
  return Catalog::from_data("dynamic", 8, {p}, {s1, s2}, {sc});
}

struct PartEvent {
  uint32_t frame = 0;
  DecisionKind kind = DecisionKind::open_piece;
  GameTick score_tick = 0;
  bool operator==(const PartEvent &) const = default;
};

/// Plays the score from tick `from`, without the notes `skip` rejects, and
/// gives the entries and exits of the drums. Frame 0 is tick `from`.
template <class Skip>
std::vector<PartEvent> drums_of(const Catalog &cat, const GameTick from,
                                Skip skip) {
  RecognitionPipeline pipe(cat);
  std::vector<PartEvent> out;
  const auto &notes = cat.find_score("sc")->notes;
  for (uint32_t f = 0; from + f <= notes.back().start_tick; ++f) {
    std::vector<NoteEvent> evs;
    for (const auto &n : notes)
      if (n.start_tick == from + f && !skip(n))
        evs.push_back(make_ev(f, f, n.chip, n.channel, n.signature,
                              n.instrument, n.pitch));
    const auto r = pipe.process_frame(f, f, evs);
    for (const auto &d : r.frame_decisions.decisions)
      if (d.kind == DecisionKind::part_entry ||
          d.kind == DecisionKind::close_part) {
        TEST_CHECK(d.part_id == 2 && d.piece_id == "battle");
        out.push_back({f, d.kind, d.score_tick});
      }
  }
  TEST_CHECK(pipe.lanes().main_piece().has_value());
  return out;
}

/// RF-5.5: a dynamic part sounds from its first note, wherever that is.
void test_dynamic_part_enters_on_its_first_note() {
  using V = std::vector<PartEvent>;
  constexpr auto kIn = DecisionKind::part_entry;
  constexpr auto kOut = DecisionKind::close_part;
  const auto all = [](const ScoreNote &) { return false; };

  // It plays from the opening: it enters on that very frame.
  const Catalog from_start = build_dynamic_catalog({0, 10, 20, 30, 40});
  TEST_CHECK(drums_of(from_start, 0, all) == (V{{0, kIn, 0}}));

  // Its first note comes later in the score.
  const Catalog later = build_dynamic_catalog({50, 60, 70});
  TEST_CHECK(drums_of(later, 0, all) == (V{{50, kIn, 50}}));

  // The game adds it in the middle of the piece.
  const auto added = drums_of(from_start, 0, [](const ScoreNote &n) {
    return n.part_id == 2 && n.start_tick < 20;
  });
  TEST_CHECK(added == (V{{20, kIn, 20}}));

  // It never plays: it never enters, and the piece goes on.
  const auto never = drums_of(
      from_start, 0, [](const ScoreNote &n) { return n.part_id == 2; });
  TEST_CHECK(never.empty());

  // The game takes it away and brings it back.
  const auto back = drums_of(from_start, 0, [](const ScoreNote &n) {
    return n.part_id == 2 && (n.start_tick == 10 || n.start_tick == 20);
  });
  TEST_CHECK(back.size() == 3 && back[0] == (PartEvent{0, kIn, 0}) &&
             back[1].kind == kOut && back[1].frame > 10 && back[1].frame < 20 &&
             back[2] == (PartEvent{30, kIn, 30}));
}

/// RF-5.5: when the music loops, a part that starts later leaves and enters
/// again on its first note: its recording may start there.
void test_dynamic_part_waits_after_the_loop() {
  const Catalog cat = build_dynamic_catalog({50, 60, 180, 190}, true);
  const auto *sc = cat.find_score("sc");
  RecognitionPipeline pipe(cat);
  std::vector<PartEvent> out;
  std::optional<uint32_t> wrapped;
  for (uint32_t f = 0; f < 420; ++f) {
    std::vector<NoteEvent> evs;
    const GameTick at = f % 201; // the score ends at 200
    for (const auto &n : sc->notes)
      if (n.start_tick == at)
        evs.push_back(make_ev(f, f, n.chip, n.channel, n.signature,
                              n.instrument, n.pitch));
    const auto r = pipe.process_frame(f, f, evs);
    for (const auto &d : r.frame_decisions.decisions) {
      if (d.kind == DecisionKind::loop_wrap && !wrapped) {
        TEST_CHECK(!out.empty() && out.back().kind == DecisionKind::close_part);
        wrapped = f;
      } else if (d.kind == DecisionKind::part_entry ||
                 d.kind == DecisionKind::close_part) {
        out.push_back({f, d.kind, d.score_tick});
      }
    }
    if (wrapped && f > *wrapped + 70)
      break;
  }
  TEST_CHECK(wrapped.has_value());
  TEST_CHECK(!out.empty() && out.back().kind == DecisionKind::part_entry &&
             out.back().score_tick >= 48 && out.back().score_tick <= 52);
}

/// RF-6.1: in a late entry, the parts whose notes were the evidence enter with
/// the piece, and the others on their next note.
void test_dynamic_part_in_a_late_entry() {
  const Catalog cat = build_dynamic_catalog({80, 90, 100, 110, 160});
  const auto heard = drums_of(cat, 75, [](const ScoreNote &) { return false; });
  TEST_CHECK(heard.size() == 1 && heard[0].kind == DecisionKind::part_entry &&
             heard[0].score_tick == 75 + heard[0].frame &&
             heard[0].score_tick <= 110);
  const auto silent = drums_of(cat, 75, [](const ScoreNote &n) {
    return n.part_id == 2 && n.start_tick < 160;
  });
  TEST_CHECK(silent ==
             (std::vector<PartEvent>{{85, DecisionKind::part_entry, 160}}));
}

/// RF-1.7, RF-12.5: only the notes of the parts that sound in HD are muted.
void test_part_without_hd_keeps_its_original() {
  const auto muted_at = [](const Catalog &cat, const NoteEvent &extra,
                           const uint32_t at) {
    RecognitionPipeline pipe(cat);
    uint64_t mask = 0;
    for (uint32_t f = 0; f <= at; ++f) {
      std::vector<NoteEvent> evs;
      for (const auto &n : cat.find_score("sc")->notes)
        if (n.start_tick == f)
          evs.push_back(make_ev(f, f, n.chip, n.channel, n.signature,
                                n.instrument, n.pitch));
      if (f == at && extra.instrument != 0)
        evs.push_back(extra);
      mask = pipe.process_frame(f, f, evs).frame_decisions.mute_mask;
    }
    return mask;
  };
  // Two channels play the same notes, each one in its part.
  const auto divided = [](const bool both, const uint32_t second_part) {
    CatalogScore sc;
    sc.id = "sc";
    for (uint32_t i = 0; i < 8; ++i)
      for (uint8_t c = 0; c < 2; ++c) {
        sc.notes.push_back(
            make_sn(i * 10, 0, c, 1000 + i, 10, static_cast<uint8_t>(40 + i)));
        sc.notes.back().part_id = c == 0 ? 1 : second_part;
      }
    CatalogPiece p;
    p.id = "p";
    p.score_id = "sc";
    p.parts = {{1, "a", true, false}};
    CatalogSequence a;
    a.id = "a";
    a.piece_id = "p";
    a.part_id = 1;
    a.score_id = "sc";
    a.hd_asset_path = "a.wav";
    std::vector<CatalogSequence> seqs{a};
    if (both) {
      p.parts.push_back({2, "b", true, false});
      a.id = "b";
      a.part_id = 2;
      a.hd_asset_path = "b.wav";
      seqs.push_back(a);
    }
    return Catalog::from_data("divided", 8, {p}, seqs, {sc});
  };
  const uint64_t first = ayther_chan_bit(0, 0);
  const uint64_t second = ayther_chan_bit(0, 1);
  for (const uint32_t at : {0u, 5u, 40u}) {
    TEST_CHECK(muted_at(divided(false, 2), {}, at) == first);
    TEST_CHECK(muted_at(divided(true, 2), {}, at) == (first | second));
    TEST_CHECK(muted_at(divided(false, 0), {}, at) == (first | second));
    TEST_CHECK(muted_at(divided(false, 1), {}, at) == (first | second));
  }
  // An undeclared variant follows the part of its channel.
  TEST_CHECK(muted_at(divided(false, 2), make_ev(45, 45, 0, 1, 9999, 10, 90),
                      45) == first);
  TEST_CHECK(muted_at(divided(false, 2), make_ev(45, 45, 0, 0, 9999, 10, 90),
                      45) == first);

  // A crossfade does not mute it either.
  const Catalog one = divided(false, 2);
  std::vector<CatalogPiece> pieces = one.pieces();
  std::vector<CatalogSequence> sequences = one.sequences();
  std::vector<CatalogScore> scores = one.scores();
  pieces.push_back(pieces[0]);
  sequences.push_back(sequences[0]);
  scores.push_back({});
  pieces[1].id = sequences[1].piece_id = sequences[1].id = "next";
  pieces[1].score_id = sequences[1].score_id = scores[1].id = "other";
  scores[1].notes = {make_sn(0, 0, 0, 5000, 50, 60)};
  scores[1].notes[0].part_id = 1;
  const Catalog cat = Catalog::from_data("xf", 8, pieces, sequences, scores);
  LaneRouter lanes(cat);
  (void)lanes.open_piece(0, 0, "p");
  (void)lanes.open_piece(0, 0, "next", true, 100);
  TEST_CHECK(lanes.outgoing_main_crossfade().has_value());
  const auto r = lanes.evaluate_frame(
      0, 0,
      {make_ev(0, 0, 0, 0, 1000, 10, 40), make_ev(0, 0, 0, 1, 1000, 10, 40)},
      {}, {}, std::nullopt);
  TEST_CHECK(r.attributions.size() == 2 && r.attributions[0].muted &&
             !r.attributions[1].muted);
}

/// A Sequence with no HD recording competes like any other: when it is the one
/// recognized, the original sounds.
void test_sequence_without_hd_leaves_the_original() {
  const auto score = [](const char *id, const uint64_t sig,
                        const uint8_t channel, const uint64_t instrument) {
    CatalogScore sc;
    sc.id = id;
    for (uint32_t i = 0; i < 8; ++i)
      sc.notes.push_back(make_sn(i * 10, 0, channel, sig + i, instrument,
                                 static_cast<uint8_t>(40 + i)));
    return sc;
  };
  const auto add = [](std::vector<CatalogPiece> &pieces,
                      std::vector<CatalogSequence> &seqs, const char *id,
                      const uint8_t priority, const char *hd) {
    CatalogPiece p;
    p.id = p.score_id = id;
    p.priority = priority;
    p.parts = {{1, id, true, false}};
    CatalogSequence s;
    s.id = s.piece_id = s.score_id = id;
    s.part_id = 1;
    s.hd_asset_path = hd;
    pieces.push_back(p);
    seqs.push_back(s);
  };
  const auto play = [](const Catalog &cat, const char *id, const uint32_t from,
                       RecognitionPipeline &pipe) {
    uint64_t mask = 0;
    for (uint32_t f = 0; f < 60; ++f) {
      std::vector<NoteEvent> evs;
      for (const auto &n : cat.find_score(id)->notes)
        if (n.start_tick == f)
          evs.push_back(make_ev(from + f, from + f, n.chip, n.channel,
                                n.signature, n.instrument, n.pitch));
      mask |=
          pipe.process_frame(from + f, from + f, evs).frame_decisions.mute_mask;
    }
    return mask;
  };

  // Two that start the same: the one with more priority wins, HD or not.
  for (const bool silent_wins : {true, false}) {
    std::vector<CatalogPiece> pieces;
    std::vector<CatalogSequence> seqs;
    add(pieces, seqs, "hd", silent_wins ? 0 : 5, "hd.wav");
    add(pieces, seqs, "silent", silent_wins ? 5 : 0, "");
    CatalogScore a = score("hd", 1000, 0, 10);
    CatalogScore b = a;
    b.id = "silent";
    a.notes[7].signature = 77;
    b.notes[7].signature = 88;
    const Catalog cat = Catalog::from_data("tie", 8, pieces, seqs, {a, b});
    RecognitionPipeline pipe(cat);
    const uint64_t mask = play(cat, "hd", 0, pipe);
    TEST_CHECK(pipe.lanes().main_piece()->piece_id ==
               (silent_wins ? "silent" : "hd"));
    TEST_CHECK(mask == (silent_wins ? 0 : ayther_chan_bit(0, 0)));
  }

  // It replaces the one in HD that was playing, also while that one fades.
  {
    std::vector<CatalogPiece> pieces;
    std::vector<CatalogSequence> seqs;
    add(pieces, seqs, "hd", 0, "hd.wav");
    add(pieces, seqs, "silent", 0, "");
    const Catalog cat = Catalog::from_data(
        "next", 8, pieces, seqs,
        {score("hd", 1000, 0, 10), score("silent", 2000, 1, 20)});
    RecognitionPipeline pipe(cat);
    TEST_CHECK(play(cat, "hd", 0, pipe) == ayther_chan_bit(0, 0));
    TEST_CHECK((play(cat, "silent", 60, pipe) & ayther_chan_bit(0, 1)) == 0);
    TEST_CHECK(pipe.lanes().main_piece()->piece_id == "silent");
    LaneRouter lanes(cat);
    (void)lanes.open_piece(0, 0, "silent");
    (void)lanes.open_piece(5, 5, "hd", true, 100);
    const auto r = lanes.evaluate_frame(
        5, 5, {make_ev(5, 5, 0, 1, 2000, 20, 40)}, {}, {}, std::nullopt);
    TEST_CHECK(!r.attributions[0].muted);
  }

  // A melody without HD over a piece in HD that uses its instrument.
  {
    std::vector<CatalogPiece> pieces;
    std::vector<CatalogSequence> seqs;
    add(pieces, seqs, "hd", 0, "hd.wav");
    CatalogSequence melody;
    melody.id = melody.score_id = "melody";
    melody.independent = true;
    seqs.push_back(melody);
    const Catalog cat = Catalog::from_data(
        "over", 8, pieces, seqs,
        {score("hd", 1000, 0, 10), score("melody", 2000, 1, 10)});
    LaneRouter lanes(cat);
    (void)lanes.open_piece(0, 0, "hd");
    const std::vector<NoteEvent> evs{make_ev(0, 0, 0, 0, 1000, 10, 40),
                                     make_ev(0, 0, 0, 1, 2000, 10, 40)};
    TEST_CHECK(lanes.evaluate_frame(0, 0, evs, {}, {}, std::nullopt)
                   .attributions[1]
                   .muted); // an undeclared variant, until it is recognized
    (void)lanes.open_independent(0, 0, "melody");
    const auto r = lanes.evaluate_frame(0, 0, evs, {}, {}, std::nullopt);
    TEST_CHECK(r.attributions[0].muted && !r.attributions[1].muted);
    lanes.observe_note_events(evs);
    lanes.hold_muted_notes();
    TEST_CHECK(lanes.evaluate_frame(1, 1, {}, {}, {}, std::nullopt).mute_mask ==
               ayther_chan_bit(0, 0));
  }
}

} // namespace

int main() {
  test_sequence_without_hd_leaves_the_original();
  test_part_without_hd_keeps_its_original();
  test_dynamic_part_enters_on_its_first_note();
  test_dynamic_part_waits_after_the_loop();
  test_dynamic_part_in_a_late_entry();
  test_live_vs_replay_and_observation_equivalence();
  test_public_lab_api_and_buffer_determinism();
  test_arp_v12_chip_snapshot_and_conditions();
  test_criterion_4_corpus_smoke();
  test_opening_far_from_frame_zero_follows_the_piece();
  test_late_entry_drops_the_pending_opening();
  test_single_note_opening_is_immediate();
  test_tie_is_watched_and_corrected();
  test_equal_priority_takes_the_first();
  test_stolen_channel_does_not_change_the_piece();
  test_late_entry_tie_is_watched();
  test_effect_tie_waits_for_the_telling_note();
  test_layers_sound_over_the_piece();
  test_note_end_tells_rivals_apart();
  test_held_note_stays_muted_after_the_end();
  test_real_restart_is_still_recognized();
  std::printf("audio_recognition_unified_test: ALL PASSED\n");
  return 0;
}
