// Integration test for AytherSession audio span preview, incremental export,
// event-isolated capture, and replay/transport helpers added in audio-seq
// anchoring work.
#include "ayther_sound_track.h"
#include <ayther/ayther_recording.h>
#include <ayther/ayther_session.h>

#include "../../tools/common/synth_rom.h"

#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace {
int failures = 0;
void check(bool condition, const char *message) {
  if (!condition)
    ++failures;
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

AytherAudioEvent make_event(uint64_t sig, uint32_t start, uint32_t end,
                            uint8_t chip, uint8_t channel, uint8_t pitch) {
  AytherAudioEvent e{};
  e.signature = sig;
  e.instrument = sig ^ 0x1234u;
  e.start_frame = start;
  e.end_frame = end;
  e.chip = chip;
  e.channel = channel;
  e.pitch = pitch;
  e.velocity = 100;
  return e;
}
} // namespace

int main() try {
  using ayther::AytherSession;

  const std::string rom = ayther::synth::canonical_rom_path();
  check(!rom.empty(), "synthetic ROM path is available");
  if (rom.empty())
    return 1;

  AytherSession::Config config;
  config.core_path = AYTHER_TEST_CORE_PATH;
  config.rom_path = rom;
  config.enable_audio = false;
  auto created = AytherSession::create(config);
  check(static_cast<bool>(created), "session opens with test core");
  if (!created)
    return 1;
  AytherSession &session = **created;

  session.record_start();
  for (int f = 0; f < 24; ++f) {
    session.set_input(0, static_cast<std::uint16_t>(f & 0xFF));
    (void)session.step();
  }
  session.record_stop();
  const ayther::AytherRecording take = session.take_recording();
  check(take.frame_count() == 24, "recorded 24 frames");

  (void)session.analyze_audio_events(take);

  const std::vector<AytherAudioEvent> events = {
      make_event(0xAAAA1111ULL, 2, 16, 0, 1, 60),
      make_event(0xBBBB2222ULL, 4, 14, 1, 2, 64),
      make_event(0xCCCC3333ULL, 6, 12, 0, 5, 160),
  };
  session.set_audio_events(events.data(), static_cast<uint32_t>(events.size()));
  const std::vector<uint64_t> sigs = {0xAAAA1111ULL, 0xBBBB2222ULL};

  // Edge cases on idle/invalid inputs.
  session.cancel_preview_audio_span();
  const auto idle_status = session.step_preview_audio_span(8.0);
  check(idle_status.done && idle_status.progress == 1.0f,
        "step_preview_audio_span when idle returns done");

  ayther::AytherRecording empty_take;
  session.start_preview_audio_span(empty_take, 0, 1);
  session.start_preview_audio_span(take, 999, 1000);

  // Incremental preview with member_sigs + solo_mask, pumping with budget=0
  // first and then finishing.
  session.start_preview_audio_span(take, 2, 16, 0x3FFu, &sigs, false);
  const auto mid_status = session.step_preview_audio_span(0.0);
  check(mid_status.active || mid_status.done,
        "first step_preview_audio_span advances or completes");
  auto end_status = mid_status;
  for (int guard = 0; !end_status.done && guard < 128; ++guard)
    end_status = session.step_preview_audio_span(1000.0);
  check(end_status.done && end_status.progress == 1.0f,
        "incremental preview_audio_span finishes");

  // Re-trigger same span key to exercise cache hit branch.
  session.start_preview_audio_span(take, 2, 16, 0x3FFu, &sigs, false);

  // Start and cancel mid-flight.
  session.start_preview_audio_span(take, 16, 2, 0u, nullptr, true);
  (void)session.step_preview_audio_span(0.0);
  session.cancel_preview_audio_span();

  // Incremental WAV export.
  const auto temp_dir = std::filesystem::temp_directory_path();
  const auto wav1 = temp_dir / "ayther_span_preview_test_1.wav";
  const auto wav2 = temp_dir / "ayther_span_preview_test_2.wav";
  std::error_code ec;
  std::filesystem::remove(wav1, ec);
  std::filesystem::remove(wav2, ec);

  session.start_export_audio_wav(empty_take, 0, 1, wav1.string().c_str());
  session.start_export_audio_wav(take, 2, 16, wav1.string().c_str(), 2, 0x3FFu,
                                 &sigs, 18000u);
  AytherSession::AudioSpanPreviewStatus exp_status;
  for (int guard = 0; !exp_status.done && guard < 128; ++guard)
    exp_status = session.step_preview_audio_span(1000.0);
  check(exp_status.done, "incremental WAV export finishes");

  // A take exported before it plays gives the same file, and another take in
  // the same object does not inherit the first one's sound.
  const auto bytes = [](const std::filesystem::path &p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
  };
  const auto export_to = [&](const ayther::AytherRecording &rec,
                             const std::filesystem::path &p) {
    std::error_code gone;
    std::filesystem::remove(p, gone);
    session.start_export_audio_wav(rec, 2, 16, p.string().c_str(), 0, 0x3FFu,
                                   &sigs);
    for (int guard = 0; guard < 128; ++guard)
      if (session.step_preview_audio_span(1000.0).done)
        break;
    return bytes(p);
  };
  (void)session.replay_seek(take, 20);
  const std::string played = export_to(take, wav1);
  check(played.size() > 44, "the take exports after playing");
  session.replay_reset();
  check(export_to(take, wav2) == played,
        "it exports the same after a reset, before it plays");
  ayther::AytherRecording other = take;
  session.replay_reset();
  check(export_to(other, wav2) == played,
        "it exports the same from another object with the same take");
  for (auto &pad : other.inputs)
    pad = static_cast<std::uint16_t>(~pad);
  session.replay_reset();
  const std::string swapped = export_to(other, wav2);
  const ayther::AytherRecording fresh = other;
  session.replay_reset();
  check(export_to(fresh, wav1) == swapped,
        "a take loaded in the same object exports as itself");

  // A sound track gives the same file with no session.
  {
    ayther::SoundTrack track;
    track.pal = session.timing_fps() < 55.0;
    track.settings = ayther::sound_track_settings(take);
    session.replay_reset();
    for (std::uint32_t f = 0; f < take.frame_count(); ++f) {
      const auto *fv = session.replay_seek(take, f, true);
      track.push_frame(fv ? fv->chip_writes : nullptr,
                       fv ? fv->chip_write_count : 0);
    }
    ayther::SoundSpan span;
    span.first = 2;
    span.last = 16;
    span.solo_mask = 0x3FFu;
    std::filesystem::remove(wav2, ec);
    const std::vector<AytherAudioEvent> known(session.audio_events(),
                                              session.audio_events() +
                                                  session.audio_event_count());
    if (!known.empty())
      span.signatures = sigs;
    check(ayther::write_sound_wav(
              wav2, ayther::render_sound_span(track, known, span)) &&
              bytes(wav2) == played,
          "a sound track exports the same file as the take");
  }

  // Blocking preview and capture helpers.
  session.preview_audio_span(take, 2, 12, 0u, nullptr, true);
  session.preview_audio_span(take, 2, 12, 0x3FFu, &sigs, false);
  session.preview_audio_span(take, 2, 12, 0u, nullptr, false);

  std::vector<int16_t> pcm;
  (void)session.capture_channel_pcm(take, 2, 8, 0x1u, pcm);
  (void)session.capture_events_pcm(take, 2, 8, sigs, pcm);
  (void)session.export_mixdown_wav(take, 2, 12, wav2.string().c_str(), false);

  session.set_transport_playing(false);
  session.set_transport_playing(true);
  const auto *seeked = session.replay_seek(take, 6);
  check(seeked != nullptr, "replay_seek returns a frame");
  session.replay_reset();

  std::filesystem::remove(wav1, ec);
  std::filesystem::remove(wav2, ec);
  return failures == 0 ? 0 : 1;
} catch (const std::exception &e) {
  std::fprintf(stderr, "[FAIL] Unexpected exception: %s\n", e.what());
  return 1;
}
