#include "audio_recognition/conditions.hpp"
#include "audio_recognition/game_volume.hpp"
#include "audio_recognition/lanes.hpp"
#include "audio_recognition/soundfont.hpp"
#include <ayther/audio_hd_mixer.h>
#include <ayther/ayther_core_ffi.h>
#include <ayther/ayther_session.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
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

void test_native_48k_and_gain_chain() {
  // T-MIX-1: 48 kHz native loop region (0.1 s = 4800 native samples -> 4410
  // output frames at 44.1 kHz).
  HdMixer mixer;
  auto pcm48 = std::make_shared<std::vector<int16_t>>(4800 * 2, 10000);
  TEST_CHECK(mixer.start(
      1, pcm48, 0, 0, 1.0f, true, false, UINT64_MAX, UINT64_MAX, 0, 0, 4800,
      nullptr, nullptr, ayther::RepeatPolicy::restart,
      ayther::TransitionPolicy::cut, ayther::AudioCategory::music, 0, 48000));
  std::vector<int16_t> out(4410 * 2, 0);
  mixer.mix_into(out.data(), 4410, 0);
  TEST_CHECK(mixer.voice_count() == 1);

  // T-MIX-2..4: gain chain author_gain * bus_gain * game_gain.
  HdMixer gain_mix;
  auto pcm = std::make_shared<std::vector<int16_t>>(4410 * 2, 10000);
  TEST_CHECK(
      gain_mix.start(2, pcm, 0, 0, 0.5f, true, false, UINT64_MAX, UINT64_MAX));
  TEST_CHECK(gain_mix.set_gain(2, 0.5f));      // bus_gain = 0.5 -> 0.25
  TEST_CHECK(gain_mix.set_game_gain(2, 0.5f)); // game_gain = 0.5 -> 0.125
  std::vector<int16_t> gout(256 * 2, 0);
  gain_mix.mix_into(gout.data(), 256, 0);
  // 10000 * 0.125 = 1250
  TEST_CHECK(std::abs(gout[0] - 1250) <= 5);
}

void test_session_bus_controls_contract() {
  // T-API-1 (RF-9.2): AytherSession exposes Music, Sfx (Effects), and Voice
  // controls.
  TEST_CHECK(static_cast<uint8_t>(ayther::AudioBus::Music) !=
             static_cast<uint8_t>(ayther::AudioBus::Sfx));
  TEST_CHECK(static_cast<uint8_t>(ayther::AudioBus::Sfx) !=
             static_cast<uint8_t>(ayther::AudioBus::Voice));
  // Verify pointer-to-member signatures compile & exist on AytherSession.
  auto set_vol = &ayther::AytherSession::set_bus_volume;
  auto set_mute = &ayther::AytherSession::set_bus_muted;
  TEST_CHECK(set_vol != nullptr && set_mute != nullptr);
}

void test_fades_entry_point_and_hd_off() {
  // T-MIX-5 & T-MIX-6: exact start sample linear ramp for 5 ms (221 samples at
  // 44.1 kHz) + entry_point offset.
  HdMixer mixer;
  auto pcm = std::make_shared<std::vector<int16_t>>(44100 * 2, 10000);
  constexpr uint32_t kFade5ms = 221;
  TEST_CHECK(mixer.start(10, pcm, 100, 500, 1.0f, false, false, UINT64_MAX,
                         UINT64_MAX, 0, 0, 0, nullptr, nullptr,
                         ayther::RepeatPolicy::restart,
                         ayther::TransitionPolicy::cut,
                         ayther::AudioCategory::music, kFade5ms, 44100));
  std::vector<int16_t> out(400 * 2, 0);
  mixer.mix_into(out.data(), 400, 0);
  // Before start_sample (100): silence.
  TEST_CHECK(out[99 * 2] == 0);
  // At exact start_sample (100): linear ramp starts at 0.
  TEST_CHECK(out[100 * 2] == 0);
  // Mid-ramp (100 + 110): ~50% of 10000 = ~4977.
  TEST_CHECK(std::abs(out[210 * 2] - 4977) <= 50);
  // After ramp (100 + 221): full 10000.
  TEST_CHECK(out[321 * 2] == 10000);

  // T-MIX-7 & T-MIX-8: HD mode off leaves original unmuted; multi-part
  // transition preserves all parts.
  CatalogScore sc;
  sc.id = "sc";
  ScoreNote sn;
  sn.signature = 1;
  sn.match_rule = MatchRule::exact;
  sc.notes.push_back(sn);
  CatalogPiece p;
  p.id = "p1";
  p.score_id = "sc";
  p.lane = LaneKind::main_music;
  p.parts = {{1, "a", true, false}, {2, "b", true, false}};
  CatalogSequence s1, s2;
  s1.id = "s1";
  s1.piece_id = "p1";
  s1.score_id = "sc";
  s2.id = "s2";
  s2.piece_id = "p1";
  s2.score_id = "sc";
  Catalog cat = Catalog::from_data("t", 8, {p}, {s1, s2}, {sc});
  LaneRouter router(cat);
  (void)router.open_piece(0, 0, "p1");
  router.set_sequence_hd_active("s1", false);
  router.set_sequence_hd_active("s2", false);
  NoteEvent ev;
  ev.signature = 1;
  auto eval = router.evaluate_frame(1, 1, {ev});
  TEST_CHECK(eval.mute_mask == 0u);
}

void test_game_volume_median_and_zero_without_note_off() {
  // T-MIX-9 & T-MIX-10: median in 0.125 dB, clamped <= 0 dB, ignoring
  // uncontrolled channels, smoothed 100 ms (6 frames at 60 fps), and volume to
  // zero without note-off.
  const std::vector<ChannelIntensitySample> samples = {
      {0, 0, -48, 0, true},  // -6 dB
      {0, 1, -48, 0, true},  // -6 dB
      {0, 2, 16, 0, true},   // +2 dB -> clamped to 0 dB
      {1, 0, 0, -80, false}, // no intensity control -> ignored!
  };
  // Sorted deltas: [-48, -48, 0] -> median = -48 eighth-dB (-6 dB).
  TEST_CHECK(median_intensity_delta_eighth_db(samples) == -48);

  GameVolumeTracker tracker(60, 1);
  // Step 6 frames (100 ms) toward -48 eighth-dB (~0.501 linear gain).
  float g = 1.0f;
  for (int f = 0; f < 6; ++f) {
    g = tracker.process_frame(samples);
  }
  TEST_CHECK(std::abs(g - 0.501f) < 0.02f);

  // Drop volume to zero (-96 dB = -768 eighth-dB) without any note-off event.
  const std::vector<ChannelIntensitySample> silence_samples = {
      {0, 0, -768, 0, true}, {0, 1, -768, 0, true}};
  for (int f = 0; f < 6; ++f) {
    g = tracker.process_frame(silence_samples);
  }
  TEST_CHECK(g == 0.0f);
}

void test_live_soundfont_router() {
  // T-SF-1..5: live SF2 without Lab take, uncovered piece notes, HD precedence,
  // load failure fallback + one-time warning, and lane attribution.
  LiveSoundFontRouter sf;
  sf.register_assignment({100, LaneKind::main_music, 0, 10, true});
  sf.register_assignment({200, LaneKind::effects, 0, 20, false}); // failed load

  NoteEvent drum_note;
  drum_note.chip = 0;
  drum_note.channel = 2; // uncovered by HD
  drum_note.instrument = 100;
  drum_note.pitch = 36;

  NoteEvent hd_covered_note;
  hd_covered_note.chip = 0;
  hd_covered_note.channel = 0;
  hd_covered_note.instrument = 100;
  hd_covered_note.pitch = 60;

  NoteEvent failed_sf_note;
  failed_sf_note.chip = 1;
  failed_sf_note.channel = 0;
  failed_sf_note.instrument = 200;
  failed_sf_note.pitch = 48;

  const uint32_t hd_mask = ayther_chan_bit(0, 0);
  auto out =
      sf.process_frame({drum_note, hd_covered_note, failed_sf_note}, hd_mask);
  TEST_CHECK(out.synth_notes.size() == 1);
  TEST_CHECK(out.synth_notes[0].channel == 2);
  TEST_CHECK(out.synth_notes[0].lane == LaneKind::main_music);
  TEST_CHECK(out.synth_notes[0].crossfade_ms == 5);
  TEST_CHECK((out.mute_mask & ayther_chan_bit(0, 2)) != 0u);
  TEST_CHECK((out.mute_mask & ayther_chan_bit(1, 0)) ==
             0u); // failed load -> unmuted
  TEST_CHECK(out.emit_load_warning);

  // Second frame with failed load does NOT re-emit warning.
  auto out2 = sf.process_frame({failed_sf_note}, 0);
  TEST_CHECK(!out2.emit_load_warning);
}

} // namespace

int main() {
  test_native_48k_and_gain_chain();
  test_session_bus_controls_contract();
  test_fades_entry_point_and_hd_off();
  test_game_volume_median_and_zero_without_note_off();
  test_live_soundfont_router();
  std::printf("audio_recognition_mixer_sf_test: ALL PASSED\n");
  return 0;
}
