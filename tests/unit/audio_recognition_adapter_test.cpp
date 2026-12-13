// Spec 015 AL-0.04 (spec 013 T-8.01, reopened 2026-12-11): the session's
// audio adapter turns the chip writes of each frame into the v2 note stream
// and runs the recognition model on them. It must decide exactly what the
// model decides on the same notes, and it must publish those notes (DT-3).
#include "audio_recognition/pipeline.hpp"
#include "session/audio_recognition_adapter.h"

#include <audio_fixture/chip_write_generator.hpp>
#include <ayther/ayther_core_ffi.h>

#include <cstdio>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace {
using namespace ayther::audio_recognition;
using ayther::test::audio_fixture::ChipWriteGenerator;

int failures = 0;
void check(bool condition, const char *message) {
  if (!condition)
    ++failures;
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

/// Two FM channels playing a short phrase: three instants of two notes.
ChipWriteGenerator phrase() {
  ChipWriteGenerator gen;
  gen.add_fm_patch(0, 0, 0, 0x08).add_fm_patch(0, 1, 4, 0x10);
  const unsigned starts[] = {2, 8, 14};
  const unsigned char low[] = {48, 50, 52};
  const unsigned char high[] = {60, 64, 67};
  for (int i = 0; i < 3; ++i) {
    gen.add_fm_note(starts[i], 4, 0, low[i], 0x08);
    gen.add_fm_note(starts[i], 4, 1, high[i], 0x10);
  }
  gen.set_min_frames(40);
  return gen;
}

/// The v2 note stream of `gen`, by frame, from a detector of its own.
std::map<uint32_t, std::vector<AytherAudioNoteEventV2>>
stream_of(const ChipWriteGenerator &gen) {
  std::map<uint32_t, std::vector<AytherAudioNoteEventV2>> out;
  AytherAudioStreamDetectorV2 *det = ayther_audio_stream_v2_new();
  gen.for_each_frame([&](uint32_t frame,
                         std::span<const AytherAudioWrite> writes) {
    ayther_audio_stream_v2_process_frame(det, frame, writes.data(),
                                         static_cast<uint32_t>(writes.size()));
    std::vector<AytherAudioNoteEventV2> ev(ayther_audio_stream_v2_count(det));
    ayther_audio_stream_v2_get(det, ev.data(),
                               static_cast<uint32_t>(ev.size()));
    ayther_audio_stream_v2_clear(det);
    out[frame] = std::move(ev);
  });
  ayther_audio_stream_v2_free(det);
  return out;
}

NoteEvent to_domain(const AytherAudioNoteEventV2 &e) {
  NoteEvent n;
  n.signature = e.signature;
  n.instrument = e.instrument;
  n.frame = e.frame;
  n.cycle = e.cycle;
  n.tick = e.frame;
  n.kind = static_cast<NoteEventKind>(e.kind);
  n.chip = e.chip;
  n.channel = e.channel;
  n.pitch = e.pitch;
  n.initial_pitch = e.initial_pitch;
  n.trusted = e.trusted != 0;
  n.intensity_eighth_db = e.intensity_eighth_db;
  return n;
}

/// A main-music piece whose score is the phrase as the detector heard it.
Catalog catalog_of(
    const std::map<uint32_t, std::vector<AytherAudioNoteEventV2>> &stream) {
  CatalogScore score;
  score.id = "sc_phrase";
  std::map<int, std::size_t> open; // channel -> note index
  for (const auto &[frame, events] : stream) {
    for (const auto &e : events) {
      if (e.kind == 0) { // note_on
        ScoreNote n;
        n.start_tick = frame;
        n.end_tick = frame + 1;
        n.chip = e.chip;
        n.channel = e.channel;
        n.signature = e.signature;
        n.instrument = e.instrument;
        n.pitch = e.initial_pitch;
        n.intensity_eighth_db = e.intensity_eighth_db;
        n.part_id = 1;
        n.match_rule = MatchRule::exact;
        open[e.channel] = score.notes.size();
        score.notes.push_back(n);
      } else if (e.kind == 2 && open.count(e.channel) != 0) { // note_off
        score.notes[open[e.channel]].end_tick = frame;
        open.erase(e.channel);
      }
    }
  }
  CatalogPiece piece;
  piece.id = "phrase";
  piece.score_id = "sc_phrase";
  piece.lane = LaneKind::main_music;
  piece.parts.push_back({1, "all", true, false});
  CatalogSequence seq;
  seq.id = "seq_phrase";
  seq.piece_id = "phrase";
  seq.score_id = "sc_phrase";
  seq.lane = LaneKind::main_music;
  return Catalog::from_data("adapter-test", 8, {piece}, {seq}, {score});
}

std::string describe(const FrameDecisions &d) {
  std::string s = std::to_string(d.mute_mask);
  for (const Decision &x : d.decisions) {
    s += "|" + std::to_string(static_cast<int>(x.kind)) + ":" +
         std::to_string(static_cast<int>(x.reason)) + ":" + x.piece_id + ":" +
         x.sequence_id + ":" + std::to_string(x.score_tick) + ":" +
         std::to_string(x.hd_sample_pos);
  }
  return s;
}
} // namespace

int main() {
  const ChipWriteGenerator gen = phrase();
  const auto stream = stream_of(gen);
  std::size_t notes_on = 0;
  for (const auto &[frame, events] : stream)
    for (const auto &e : events)
      notes_on += e.kind == 0 ? 1U : 0U;
  check(notes_on == 6, "the detector hears the six notes of the phrase");

  // Reference: the model, fed the detector's notes directly.
  const Catalog ref_catalog = catalog_of(stream);
  RecognitionPipeline reference(ref_catalog);
  std::vector<std::string> expected;
  bool opened = false;
  for (const auto &[frame, events] : stream) {
    std::vector<NoteEvent> notes;
    for (const auto &e : events)
      notes.push_back(to_domain(e));
    const auto r = reference.process_frame(frame, frame, notes);
    expected.push_back(describe(r.frame_decisions));
    for (const Decision &d : r.frame_decisions.decisions)
      opened = opened || d.kind == DecisionKind::open_piece;
  }
  check(opened, "the model opens the phrase (the test is not vacuous)");

  // The adapter, fed the chip writes.
  ayther::session::AudioRecognitionAdapter adapter(catalog_of(stream));
  std::vector<std::string> got;
  bool published = true;
  gen.for_each_frame(
      [&](uint32_t frame, std::span<const AytherAudioWrite> writes) {
        const auto &out = adapter.process_frame(frame, writes);
        got.push_back(describe(out.result.frame_decisions));
        const auto it = stream.find(frame);
        const std::size_t want = it == stream.end() ? 0 : it->second.size();
        published = published && out.notes.size() == want;
      });
  check(got == expected,
        "the adapter decides what the model decides on the same notes");
  check(published, "the adapter publishes each frame's notes (DT-3)");

  adapter.reset();
  std::vector<std::string> again;
  gen.for_each_frame([&](uint32_t frame,
                         std::span<const AytherAudioWrite> writes) {
    again.push_back(
        describe(adapter.process_frame(frame, writes).result.frame_decisions));
  });
  check(again == expected, "after reset the adapter decides the same again");

  std::printf("%s\n", failures == 0 ? "OK" : "FAILED");
  return failures == 0 ? 0 : 1;
}
