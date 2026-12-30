// Spec 015 AL-0.04 (spec 013 T-8.01, reopened 2026-12-11): a session with a
// pack whose audio is the current format runs the recognition model on the
// chip writes of every frame, and decides exactly what `RecognitionEngine`
// decides on the same notes (RF-15.1 of spec 013).
//
// The test core plays a scripted phrase (AYTHER-CHIP-SCRIPT). A first run
// without a pack records what the session hears; the score of the pack is
// built from it, so the model has something to recognize.
#include <ayther/ayther_core_ffi.h>
#include <ayther/ayther_recording.h>
#include <ayther/ayther_session.h>
#include <ayther/engine/audio_pack_builder.hpp>
#include <ayther/engine/audio_recognition.hpp>

#include "pose_pack_fixture.h"
#include <audio_fixture/chip_write_generator.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

extern "C" {
struct AytherTestScoreNote {
  uint64_t signature;
  uint64_t instrument;
  uint64_t start_tick;
  uint64_t end_tick;
  int16_t intensity_eighth_db;
  uint8_t chip;
  uint8_t channel;
  uint8_t pitch;
  uint8_t pad[3];
};
bool ayther_test_audio_pack_write_single(const char *out_dir,
                                         const AytherTestScoreNote *notes,
                                         uint32_t count);
}

namespace {
namespace fs = std::filesystem;
using ayther::test::audio_fixture::ChipWriteGenerator;

int failures = 0;
void check(bool condition, const char *message) {
  if (!condition)
    ++failures;
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

constexpr uint32_t kFrames = 48;

/// Two FM channels, three instants of two notes; at most 8 writes a frame.
ChipWriteGenerator phrase() {
  ChipWriteGenerator gen;
  gen.add_fm_patch(1, 0, 0, 0x08).add_fm_patch(1, 1, 4, 0x10);
  const unsigned starts[] = {4, 10, 16};
  const unsigned char low[] = {48, 50, 52};
  const unsigned char high[] = {60, 64, 67};
  for (int i = 0; i < 3; ++i) {
    gen.add_fm_note(starts[i], 4, 0, low[i], 0x08);
    gen.add_fm_note(starts[i], 4, 1, high[i], 0x10);
  }
  gen.set_min_frames(30);
  return gen;
}

/// The test core's script ROM for `gen` (see AYTHER-CHIP-SCRIPT).
fs::path write_script_rom(const ChipWriteGenerator &gen,
                          const char *name = "ayther_audio_script.md") {
  std::vector<uint8_t> rom;
  const char tag[] = "AYTHER-CHIP-SCRIPT";
  rom.insert(rom.end(), tag, tag + sizeof(tag) - 1);
  std::vector<uint8_t> records;
  uint32_t count = 0;
  gen.for_each_frame(
      [&](uint32_t frame, std::span<const AytherAudioWrite> writes) {
        for (const AytherAudioWrite &w : writes) {
          uint8_t r[12];
          std::memcpy(r, &frame, 4);
          std::memcpy(r + 4, &w.cycle, 4);
          std::memcpy(r + 8, &w.addr, 2);
          r[10] = w.data;
          r[11] = w.chip;
          records.insert(records.end(), r, r + 12);
          ++count;
        }
      });
  rom.insert(rom.end(), reinterpret_cast<uint8_t *>(&count),
             reinterpret_cast<uint8_t *>(&count) + 4);
  rom.insert(rom.end(), records.begin(), records.end());
  rom.resize(std::max<size_t>(rom.size(), 512), 0);
  const fs::path path = fs::temp_directory_path() / name;
  std::ofstream(path, std::ios::binary)
      .write(reinterpret_cast<const char *>(rom.data()),
             static_cast<std::streamsize>(rom.size()));
  return path;
}

/// The chip writes the session published, frame by frame.
using Heard = std::vector<std::pair<uint32_t, std::vector<AytherAudioWrite>>>;

/// The v2 notes of `heard`, from a detector of the test's own.
std::vector<std::vector<AytherAudioNoteEventV2>> notes_of(const Heard &heard) {
  std::vector<std::vector<AytherAudioNoteEventV2>> out;
  AytherAudioStreamDetectorV2 *det = ayther_audio_stream_v2_new();
  for (const auto &[frame, writes] : heard) {
    ayther_audio_stream_v2_process_frame(det, frame, writes.data(),
                                         static_cast<uint32_t>(writes.size()));
    std::vector<AytherAudioNoteEventV2> ev(ayther_audio_stream_v2_count(det));
    ayther_audio_stream_v2_get(det, ev.data(),
                               static_cast<uint32_t>(ev.size()));
    ayther_audio_stream_v2_clear(det);
    out.push_back(std::move(ev));
  }
  ayther_audio_stream_v2_free(det);
  return out;
}

std::string describe(const ayther::engine::AudioObservation2Record &r) {
  return std::to_string(r.frame) + ":" + std::to_string(r.tick) + ":" +
         std::to_string(r.lane) + ":" + r.piece_id + ":" + r.sequence_id + ":" +
         std::to_string(r.part_id) + ":" + std::to_string(r.kind) + ":" +
         r.reason_code + ":" + std::to_string(r.score_tick) + ":" +
         std::to_string(r.hd_sample_pos) + ":" +
         std::to_string(r.candidate_count);
}

/// Same note events, field by field (the struct has padding).
bool same_events(const AytherAudioNoteEventV2 *a, uint32_t count,
                 const std::vector<AytherAudioNoteEventV2> &b) {
  if (count != b.size() || (count != 0 && a == nullptr))
    return false;
  for (uint32_t i = 0; i < count; ++i) {
    const auto &x = a[i];
    const auto &y = b[i];
    if (x.signature != y.signature || x.instrument != y.instrument ||
        x.frame != y.frame || x.cycle != y.cycle || x.kind != y.kind ||
        x.chip != y.chip || x.channel != y.channel || x.pitch != y.pitch ||
        x.initial_pitch != y.initial_pitch || x.trusted != y.trusted ||
        x.intensity_eighth_db != y.intensity_eighth_db)
      return false;
  }
  return true;
}

std::vector<uint8_t> read_file(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}
} // namespace

int main() try {
  const fs::path rom_path = write_script_rom(phrase());
  ayther::AytherSession::Config config;
  config.core_path = AYTHER_TEST_CORE_PATH;
  config.rom_path = rom_path.string();
  config.enable_audio = false;
  config.derive_core_pack = false;

  // 1. Without a pack: what the session hears.
  Heard heard;
  {
    auto created = ayther::AytherSession::create(config);
    check(static_cast<bool>(created), "a session over the script ROM opens");
    if (!created) {
      std::fprintf(stderr, "  %s\n", created.error.message.c_str());
      return 1;
    }
    bool silent = true;
    for (uint32_t i = 0; i < kFrames; ++i) {
      const ayther::FrameView &fv = (*created)->step();
      silent = silent && fv.audio_decision_count == 0 &&
               fv.audio_decisions == nullptr && fv.audio_note_count == 0;
      heard.emplace_back(
          static_cast<uint32_t>(fv.frame_index),
          std::vector<AytherAudioWrite>(fv.chip_writes,
                                        fv.chip_writes + fv.chip_write_count));
    }
    check(silent, "without a pack the session publishes no decisions");
  }
  const auto heard_notes = notes_of(heard);

  // 1b. Spec 015 AL-1.08 (E-3): with note capture on, a session without a
  // pack and without HD audio publishes the note events of every frame: the
  // ones a detector gives for the same writes.
  std::vector<AytherAudioNoteEventV2> captured;
  {
    auto created = ayther::AytherSession::create(config);
    if (!created)
      return 1;
    (*created)->set_audio_note_capture(true);
    check((*created)->audio_note_capture(), "note capture turns on");
    bool same = true;
    bool decides = false;
    for (uint32_t i = 0; i < kFrames; ++i) {
      const ayther::FrameView &fv = (*created)->step();
      same = same &&
             same_events(fv.audio_notes, fv.audio_note_count, heard_notes[i]);
      decides = decides || fv.audio_decision_count != 0 ||
                fv.audio_model_voice_count != 0;
      captured.insert(captured.end(), fv.audio_notes,
                      fv.audio_notes + fv.audio_note_count);
    }
    check(same, "E-3: capture publishes the notes of every frame, without HD");
    check(!decides, "E-3: capture alone decides and plays nothing");
    check(!captured.empty(), "E-3: the capture is not empty");
  }

  // 2. A pack whose score is the phrase as heard.
  std::vector<AytherTestScoreNote> score;
  std::map<int, size_t> open;
  for (size_t i = 0; i < heard.size(); ++i) {
    const uint64_t tick = heard[i].first;
    for (const auto &e : heard_notes[i]) {
      if (e.kind == AYTHER_NOTE_V2_ON) {
        AytherTestScoreNote n{};
        n.signature = e.signature;
        n.instrument = e.instrument;
        n.start_tick = tick;
        n.end_tick = tick + 1;
        n.intensity_eighth_db = e.intensity_eighth_db;
        n.chip = e.chip;
        n.channel = e.channel;
        n.pitch = e.initial_pitch;
        open[e.chip * 8 + e.channel] = score.size();
        score.push_back(n);
      } else if (e.kind == AYTHER_NOTE_V2_OFF &&
                 open.count(e.chip * 8 + e.channel) != 0) {
        score[open[e.chip * 8 + e.channel]].end_tick = tick;
        open.erase(e.chip * 8 + e.channel);
      }
    }
  }
  check(score.size() == 6, "the session hears the six notes of the phrase");

  const fs::path audio_dir =
      fs::temp_directory_path() / "ayther_audio_recognition_session";
  fs::remove_all(audio_dir);
  check(ayther_test_audio_pack_write_single(
            audio_dir.string().c_str(), score.data(),
            static_cast<uint32_t>(score.size())),
        "the single-piece audio pack is written");
  const auto catalog = read_file(audio_dir / "audio" / "catalog.toml");
  const auto scores = read_file(audio_dir / "audio" / "scores.bin");

  ayther::test::PosePackFixture pack("audio_recognition_session");
  pack.add_asset("graphics/a.png", ayther::test::solid_png(8, 8, 0x00FF00FFU));
  pack.add_asset("audio/catalog.toml", catalog);
  pack.add_asset("audio/scores.bin", scores);
  std::string error;
  check(pack.bake("", error), "the pack bakes");

  // 3. The reference: RecognitionEngine over the same audio pack.
  const std::string catalog_text(catalog.begin(), catalog.end());
  char err_code[64] = {};
  char err_msg[256] = {};
  AytherAudioPack *audio = ayther_audio_pack_open(
      catalog_text.c_str(), false, scores.data(), scores.size(), "en", err_code,
      sizeof(err_code), err_msg, sizeof(err_msg));
  check(audio != nullptr, "the audio pack opens on its own");
  if (audio == nullptr)
    std::fprintf(stderr, "  %s: %s\n", err_code, err_msg);
  if (audio == nullptr)
    return 1;
  ayther::engine::RecognitionEngine reference(audio, 60, 1, 48000);

  // 4. The session with the pack decides the same.
  config.pack_path = pack.pack_path();
  config.trust_registry = pack.registry_path();
  auto created = ayther::AytherSession::create(config);
  check(static_cast<bool>(created), "a session with the v2 pack opens");
  if (!created) {
    std::fprintf(stderr, "  %s\n", created.error.message.c_str());
    return 1;
  }
  std::vector<std::string> expected;
  std::vector<std::string> got;
  Heard heard_again;
  uint32_t max_voices = 0;
  uint32_t muted_frames = 0;
  std::vector<std::vector<AytherAudioNoteEventV2>> published;
  for (uint32_t i = 0; i < kFrames; ++i) {
    const ayther::FrameView &fv = (*created)->step();
    published.emplace_back(fv.audio_notes,
                           fv.audio_notes + fv.audio_note_count);
    for (uint32_t d = 0; d < fv.audio_decision_count; ++d)
      got.push_back(describe(fv.audio_decisions[d]));
    max_voices = std::max(max_voices, fv.audio_model_voice_count);
    muted_frames += fv.audio_model_mute_mask != 0 ? 1U : 0U;
    heard_again.emplace_back(
        static_cast<uint32_t>(fv.frame_index),
        std::vector<AytherAudioWrite>(fv.chip_writes,
                                      fv.chip_writes + fv.chip_write_count));
  }
  const auto notes = notes_of(heard_again);
  // T-4 (spec 015 AL-1.07, DT-3): the notes the session publishes are the
  // ones the reference model below consumes, which decides what the session
  // decides: the Lab captures from the source that decides in the game.
  bool published_same = published.size() == notes.size();
  for (size_t i = 0; published_same && i < notes.size(); ++i)
    published_same =
        same_events(published[i].data(),
                    static_cast<uint32_t>(published[i].size()), notes[i]);
  check(published_same,
        "T-4: the session publishes the notes the model consumes");
  for (size_t i = 0; i < heard_again.size(); ++i) {
    std::vector<ayther::engine::RecognitionNoteEvent> events;
    for (const auto &e : notes[i]) {
      ayther::engine::RecognitionNoteEvent r;
      r.signature = e.signature;
      r.instrument = e.instrument;
      r.frame = e.frame;
      r.cycle = e.cycle;
      r.tick = e.frame;
      r.kind = e.kind;
      r.chip = e.chip;
      r.channel = e.channel;
      r.pitch = e.pitch;
      r.initial_pitch = e.initial_pitch;
      r.trusted = e.trusted != 0;
      r.intensity_eighth_db = e.intensity_eighth_db;
      events.push_back(r);
    }
    const uint32_t frame = heard_again[i].first;
    for (const auto &d :
         reference.process_frame(frame, frame, events).decisions)
      expected.push_back(describe(d));
  }
  bool opens = false;
  for (const std::string &e : expected)
    opens = opens || e.find("piece_single") != std::string::npos;
  check(opens, "the model recognizes the phrase (the test is not vacuous)");
  std::printf("  %zu decisions\n", expected.size());
  check(got == expected,
        "the session decides what RecognitionEngine decides on the same notes");
  // Spec 015 AL-0.05: what the model decides plays. The recognized piece
  // keeps an HD voice, and its notes are claimed from the original.
  check(max_voices == 1, "the recognized piece plays one HD voice");
  check(muted_frames > 0, "the model mutes the original notes it replaces");
  std::printf("  %u frames with the original muted\n", muted_frames);
  if (got != expected) {
    std::printf("  expected:\n");
    for (const auto &e : expected)
      std::printf("    %s\n", e.c_str());
    std::printf("  got:\n");
    for (const auto &g : got)
      std::printf("    %s\n", g.c_str());
  }
  ayther_audio_pack_free(audio);

  // 5. Spec 015 AL-0.06 (T-EQ-2, spec 013 T-8.03): the live game recorded as
  // a take, and the replay of that take in another session, decide the same
  // in every frame and play the same.
  struct FrameAudio {
    std::vector<std::string> decisions;
    uint32_t voices = 0;
    uint32_t mute = 0;
    bool operator==(const FrameAudio &) const = default;
  };
  // A live step publishes its frame as `frame_index` after the step, and a
  // replay as the take's frame: the same instant has another number, so
  // the decisions are compared relative to the frame they are published in.
  const auto frame_audio = [](const ayther::FrameView &fv) {
    FrameAudio f;
    for (uint32_t d = 0; d < fv.audio_decision_count; ++d) {
      ayther::engine::AudioObservation2Record r = fv.audio_decisions[d];
      r.frame -= static_cast<uint32_t>(fv.frame_index);
      r.tick -= fv.frame_index;
      f.decisions.push_back(describe(r));
    }
    f.voices = fv.audio_model_voice_count;
    f.mute = fv.audio_model_mute_mask;
    return f;
  };
  std::vector<FrameAudio> live;
  ayther::AytherRecording take;
  {
    auto session = ayther::AytherSession::create(config);
    check(static_cast<bool>(session), "the live session opens");
    if (!session)
      return 1;
    (*session)->record_start();
    for (uint32_t i = 0; i < kFrames; ++i)
      live.push_back(frame_audio((*session)->step()));
    (*session)->record_stop();
    take = (*session)->take_recording();
  }
  check(take.frame_count() == kFrames, "the take holds every live frame");
  size_t live_decisions = 0;
  for (const FrameAudio &f : live)
    live_decisions += f.decisions.size();
  check(live_decisions > 0, "the live game decides (not vacuous)");

  std::vector<FrameAudio> replayed;
  {
    auto session = ayther::AytherSession::create(config);
    check(static_cast<bool>(session), "the replay session opens");
    if (!session)
      return 1;
    for (uint32_t f = 0; f < take.frame_count(); ++f) {
      const ayther::FrameView *fv = (*session)->replay_seek(take, f);
      replayed.push_back(fv != nullptr ? frame_audio(*fv) : FrameAudio{});
    }
  }
  check(replayed == live,
        "the replay of the take decides and plays what the live game did");
  if (replayed != live)
    for (size_t i = 0; i < std::min(live.size(), replayed.size()); ++i)
      if (!(live[i] == replayed[i]))
        std::printf("  frame %zu: live %zu decisions %u voices %08x, "
                    "replay %zu decisions %u voices %08x\n",
                    i, live[i].decisions.size(), live[i].voices, live[i].mute,
                    replayed[i].decisions.size(), replayed[i].voices,
                    replayed[i].mute);
  if (replayed != live)
    for (size_t i = 0; i < std::min(live.size(), replayed.size()); ++i)
      if (live[i].decisions != replayed[i].decisions) {
        for (const auto &d : live[i].decisions)
          std::printf("    live   %s\n", d.c_str());
        for (const auto &d : replayed[i].decisions)
          std::printf("    replay %s\n", d.c_str());
      }

  // 6. Spec 015 AL-0.07: the replay's catch-up runs frames bare, and the
  // model hears them too: advancing three frames at a time, what sounds in
  // each produced frame is what sounded live.
  {
    auto session = ayther::AytherSession::create(config);
    if (!session)
      return 1;
    bool same = true;
    (void)(*session)->replay_seek(take, 0);
    for (uint32_t f = 3; f < take.frame_count(); f += 3) {
      const ayther::FrameView *fv = (*session)->replay_seek(take, f);
      const FrameAudio got_f = fv != nullptr ? frame_audio(*fv) : FrameAudio{};
      if (got_f.voices != live[f].voices || got_f.mute != live[f].mute ||
          got_f.decisions != live[f].decisions) {
        same = false;
        std::printf("  catch-up frame %u differs\n", f);
      }
    }
    check(same, "the catch-up of a replay hears every frame");
  }

  // 7. Spec 015 AL-1.09 (DT-4) with E-1 and E-2: the Lab's flow. The score
  // is built from the captured notes (E-2), the pack is described with the
  // builder and serialized to memory (E-1), and a session without a pack
  // plays it by the game's path: the model recognizes the phrase.
  {
    ayther::engine::AudioPackBuilder builder("al-1.09-preview", 8);
    const uint32_t first_frame = heard.front().first;
    check(builder.add_score_from_notes("score_captured", 60, 1, first_frame,
                                       captured, 1),
          "E-2: the score is built from the captured notes");
    AytherAudioPackPieceInfo piece{};
    std::snprintf(piece.id, sizeof piece.id, "piece_captured");
    std::snprintf(piece.score_id, sizeof piece.score_id, "score_captured");
    piece.priority = 10;
    piece.crossfade_ms = 50;
    builder.add_piece(piece);
    AytherAudioPackPartInfo part{};
    part.id = 1;
    part.fixed = 1;
    std::snprintf(part.name, sizeof part.name, "all");
    builder.add_part("piece_captured", part);
    AytherAudioPackSequenceInfo seq{};
    std::snprintf(seq.id, sizeof seq.id, "seq_captured");
    std::snprintf(seq.piece_id, sizeof seq.piece_id, "piece_captured");
    std::snprintf(seq.score_id, sizeof seq.score_id, "score_captured");
    std::snprintf(seq.hd_asset_path, sizeof seq.hd_asset_path,
                  "audio/hd/captured.ogg");
    seq.fixed = 1;
    seq.fade_in_ms = 5;
    seq.fade_out_ms = 100;
    builder.add_sequence(seq);
    ayther::engine::AudioPackBuildResult built;
    const auto files = builder.serialize(&built);
    check(files.has_value(), "E-1: the preview pack serializes");
    if (!files) {
      std::printf("  %s %s\n", built.code.c_str(), built.message.c_str());
      return 1;
    }

    ayther::AytherSession::Config bare = config;
    bare.pack_path.clear();
    bare.trust_registry.clear();
    auto session = ayther::AytherSession::create(bare);
    if (!session)
      return 1;
    // A rejected preview leaves the session as it was.
    const std::string broken = "[format]\nversion_major = 9\n";
    const auto rejected =
        (*session)->set_audio_pack_memory(broken, nullptr, 0, "");
    check(!rejected && rejected.error.message.rfind("FORMAT_", 0) == 0 &&
              !(*session)->audio_pack_memory_active(),
          "DT-4: a rejected preview fails with its code and changes nothing");
    const auto loaded = (*session)->set_audio_pack_memory(
        files->catalog_toml, files->scores_bin.data(), files->scores_bin.size(),
        fs::temp_directory_path().string());
    check(static_cast<bool>(loaded) && (*session)->audio_pack_memory_active(),
          "DT-4: the session takes the audio pack from memory");
    if (!loaded)
      std::printf("  %s\n", loaded.error.message.c_str());
    bool recognized = false;
    uint32_t voices = 0;
    for (uint32_t i = 0; i < kFrames; ++i) {
      const ayther::FrameView &fv = (*session)->step();
      for (uint32_t d = 0; d < fv.audio_decision_count; ++d)
        recognized =
            recognized ||
            std::string(fv.audio_decisions[d].piece_id) == "piece_captured";
      voices = std::max(voices, fv.audio_model_voice_count);
    }
    check(recognized, "DT-4: the preview recognizes the captured phrase");
    check(voices == 1, "DT-4: and plays its HD voice");
    (*session)->clear_audio_pack_memory();
    const ayther::FrameView &after = (*session)->step();
    check(!(*session)->audio_pack_memory_active() &&
              after.audio_decision_count == 0 && after.audio_note_count == 0,
          "DT-4: cleared, the session is back to no audio");
  }

  // 7b. RF-16.1 of spec 013: the diagnosis trace. With it on, the session
  // decides and mutes the same, frame by frame, and says why.
  {
    auto run = [&](bool traced, std::vector<std::string> &lines,
                   std::vector<ayther::engine::AudioTraceRecord> &trace) {
      auto session = ayther::AytherSession::create(config);
      if (!session)
        return false;
      (*session)->set_audio_trace(traced);
      for (uint32_t i = 0; i < kFrames; ++i) {
        const ayther::FrameView &fv = (*session)->step();
        std::string line = std::to_string(fv.audio_model_mute_mask);
        for (uint32_t d = 0; d < fv.audio_decision_count; ++d)
          line += "|" + describe(fv.audio_decisions[d]);
        lines.push_back(line);
        auto batch = (*session)->drain_audio_trace();
        for (auto &r : batch.records)
          trace.push_back(std::move(r));
      }
      return (*session)->audio_trace() == traced;
    };
    std::vector<std::string> plain;
    std::vector<std::string> traced;
    std::vector<ayther::engine::AudioTraceRecord> none;
    std::vector<ayther::engine::AudioTraceRecord> trace;
    check(run(false, plain, none) && run(true, traced, trace),
          "RF-16.1: the diagnosis turns on and off");
    check(plain == traced, "RNF-1: the diagnosis changes no decision or mute");
    check(none.empty(), "RF-16.1: off, the session records nothing");
    bool opened = false;
    bool named = false;
    for (const auto &r : trace) {
      opened = opened || r.code == "TRACE_PIECE_OPENED";
      named =
          named || (r.stage == ayther::engine::AudioTraceStage::opening &&
                    r.verdict == ayther::engine::AudioTraceVerdict::selected &&
                    !r.candidates.empty());
    }
    check(opened && named,
          "RF-16.1: the trace says what opened and against whom");
  }

  // 8. Spec 015 (.arp v12): a take started while the music sounds carries
  // the full chip settings, PSG included, and so do its crops.
  {
    ChipWriteGenerator gen;
    gen.add_fm_patch(1, 0, 0, 0x08);
    gen.add_psg_note(3, 40, 0, 69, 2); // the PSG tone sounds through the take
    gen.add_fm_note(4, 30, 0, 60, 0x08);
    gen.set_min_frames(50);
    ayther::AytherSession::Config cfg = config;
    cfg.rom_path = write_script_rom(gen, "ayther_audio_script_v12.md").string();
    auto session = ayther::AytherSession::create(cfg);
    check(static_cast<bool>(session), "v12: the session opens");
    if (!session)
      return 1;
    for (int i = 0; i < 10; ++i)
      (void)(*session)->step();
    (*session)->record_start();
    for (int i = 0; i < 20; ++i)
      (void)(*session)->step();
    (*session)->record_stop();
    const ayther::AytherRecording v12 = (*session)->take_recording();
    AytherChipSettingsSnapshot snap{};
    const bool has = v12.audio_chip_snapshot.size() == sizeof(snap);
    if (has)
      std::memcpy(&snap, v12.audio_chip_snapshot.data(), sizeof(snap));
    check(has, "v12: the take carries the chip snapshot");
    check(has && (snap.psg_trusted_mask & 1u) != 0 && snap.psg_atten[0] == 2,
          "v12: the sounding PSG tone is in it, trusted");
    check(has && (snap.fm_trusted_mask & 1u) != 0 &&
              v12.audio_fm_regs.size() == 512 &&
              std::memcmp(snap.fm_regs, v12.audio_fm_regs.data(), 512) == 0,
          "v12: FM agrees with the take's FM shadow");

    // The file keeps it.
    const fs::path arp = fs::temp_directory_path() / "ayther_v12_take.arp";
    check(v12.save(arp.string()), "v12: the take saves");
    const auto loaded = ayther::AytherRecording::load(arp.string());
    check(loaded.has_value() &&
              loaded->audio_chip_snapshot == v12.audio_chip_snapshot,
          "v12: the snapshot survives save and load");
    fs::remove(arp);

    // A crop starts later: its snapshot is the chip at its first frame.
    ayther::AytherRecording head;
    ayther::AytherRecording tail;
    check((*session)->split_recording(v12, 8, head, tail),
          "v12: the take splits");
    check(head.audio_chip_snapshot == v12.audio_chip_snapshot,
          "v12: the head keeps the take's snapshot");
    AytherChipSettingsSnapshot later{};
    const bool tail_has = tail.audio_chip_snapshot.size() == sizeof(later);
    if (tail_has)
      std::memcpy(&later, tail.audio_chip_snapshot.data(), sizeof(later));
    check(tail_has && (later.psg_trusted_mask & 1u) != 0 &&
              later.psg_atten[0] == 2,
          "v12: the tail starts with the chip as it was at its first frame");
    ayther::AytherRecording cropped;
    check((*session)->crop_recording(v12, 5, 15, cropped) &&
              cropped.audio_chip_snapshot.size() == sizeof(later),
          "v12: a crop carries its own snapshot");
  }

  std::printf("%s\n", failures == 0 ? "OK" : "FAILED");
  return failures == 0 ? 0 : 1;
} catch (const std::exception &e) {
  std::fprintf(stderr, "exception: %s\n", e.what());
  return 1;
}
