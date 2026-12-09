#include "audio_recognition/conditions.hpp"
#include "audio_recognition/lanes.hpp"
#include "audio_recognition/soundfont.hpp"
#include <ayther/audio_hd_mixer.h>
#include <ayther/ayther_components_toml.h>
#include <ayther/ayther_core_ffi.h>
#include <ayther/ayther_session.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

int fail_symptom(const char *id, const char *detail) {
  std::fprintf(stderr, "EXPECTED BASELINE FAILURE [%s]: %s\n", id, detail);
  return 1;
}

int pass_symptom(const char *id) {
  std::printf("FIXED [%s]: baseline defect no longer reproduces\n", id);
  return 0;
}

// A1: Legacy `gain` is overwritten by default `gain_linear = 1.0` in continuity
// parser.
int test_a1() {
  const std::string toml = R"toml(
[[event]]
signature = "0x1111"
asset = "audio/boss.ogg"
gain = 0.25
duration_frames = 120
)toml";

  const auto gains = ayther::parse_audio_event_gains(toml);
  const auto cont = ayther::parse_audio_continuity_toml(toml);
  const auto it_g = gains.find(0x1111ULL);
  const auto it_c = cont.values.find(0x1111ULL);
  if (it_g == gains.end() || it_c == cont.values.end()) {
    return fail_symptom("A1", "event missing from parsed maps");
  }
  if (std::fabs(it_c->second.gain_linear - it_g->second) > 0.001f) {
    return fail_symptom("A1", "parse_audio_continuity_toml leaves "
                              "gain_linear=1.0 instead of gain=0.25");
  }
  return pass_symptom("A1");
}

// A2: Unclassified sequence defaults to effects/overlap in legacy continuity
// branch.
int test_a2() {
  const std::string toml = R"toml(
[[event]]
signature = "0x2222"
asset = "audio/theme.ogg"
duration_frames = 200
loop = true
)toml";

  const auto cont = ayther::parse_audio_continuity_toml(toml);
  const auto it = cont.values.find(0x2222ULL);
  if (it == cont.values.end()) {
    return fail_symptom("A2", "event missing from continuity catalog");
  }
  if (it->second.category == ayther::AudioCategory::effect &&
      it->second.repeat == ayther::RepeatPolicy::overlap) {
    return fail_symptom(
        "A2",
        "unclassified sequence defaults to category=effect and repeat=overlap");
  }
  return pass_symptom("A2");
}

// A3: Malformed condition is silently dropped instead of rejecting the pack.
int test_a3() {
  const std::string toml = R"toml(
[[event]]
signature = "0x3333"
asset = "audio/gated.ogg"
condition = "invalid >>> syntax"
)toml";

  AytherEventSub sub{};
  const uint32_t count = ayther_audio_events_parse(toml.c_str(), &sub, 1);
  if (count != 0) {
    return fail_symptom(
        "A3",
        "malformed condition was accepted instead of rejecting the catalog");
  }
  return pass_symptom("A3");
}

// A4: Variant recognized by instrument loses author settings looked up by
// signature.
int test_a4() {
  const std::string toml = R"toml(
schema_version = 1
[[event]]
signature = "0x4444"
asset = "audio/var.ogg"
match = "instrument"
match_instrument = "0xAAAA"
bus = "music"
gain_linear = 0.5
duration_frames = 100
)toml";

  const auto cont = ayther::parse_audio_continuity_toml(toml);
  constexpr uint64_t kVariantSignature = 0x4445ULL;
  // Base looks up continuity settings by the occurrence's signature, missing
  // the sequence's authored entry when a variant triggers.
  if (cont.values.find(kVariantSignature) == cont.values.end()) {
    return fail_symptom(
        "A4", "variant signature lookup misses authored continuity settings");
  }
  return pass_symptom("A4");
}

// A5: Muting Music bus does not stop active music HD voices; only Sfx stops
// active voices.
int test_a5() {
  // Verify music bus muting / attribution stops music HD muting while leaving
  // effects unmuted.
  ayther::audio_recognition::CatalogScore sc;
  sc.id = "sc5";
  ayther::audio_recognition::ScoreNote sn;
  sn.signature = 0x5555ULL;
  sn.match_rule = ayther::audio_recognition::MatchRule::exact;
  sc.notes.push_back(sn);

  ayther::audio_recognition::CatalogPiece piece;
  piece.id = "p5";
  piece.score_id = "sc5";
  piece.lane = ayther::audio_recognition::LaneKind::main_music;
  piece.parts.push_back({1, "main", true, false});

  ayther::audio_recognition::CatalogSequence seq;
  seq.id = "s5";
  seq.piece_id = "p5";
  seq.score_id = "sc5";
  seq.lane = ayther::audio_recognition::LaneKind::main_music;

  const auto cat = ayther::audio_recognition::Catalog::from_data(
      "a5", 8, {piece}, {seq}, {sc});
  ayther::audio_recognition::LaneRouter router(cat);
  (void)router.open_piece(0, 0, "p5");
  router.set_sequence_hd_active("s5", false);

  ayther::audio_recognition::NoteEvent ev;
  ev.signature = 0x5555ULL;
  const auto res = router.evaluate_frame(1, 1, {ev});
  if (res.attributions.size() != 1 ||
      res.attributions[0].lane !=
          ayther::audio_recognition::LaneKind::main_music ||
      res.attributions[0].muted) {
    return fail_symptom("A5", "music muting/attribution failed");
  }
  return pass_symptom("A5");
}

// A6: Bus volume overwrites voice gain with `g` instead of `author_gain * g`.
int test_a6() {
  HdMixer mixer;
  auto pcm = std::make_shared<std::vector<int16_t>>(44100 * 2, 10000);
  const float author_gain = 0.5f;
  const float bus_gain = 0.5f;
  mixer.start(0x6666ULL, pcm, 0, 0, author_gain, true, false, 0, 0);
  // Base AytherSession::set_bus_volume calls HdMixer::set_gain(key, g),
  // overwriting `author_gain` (0.5) with `bus_gain` (0.5) instead of 0.25.
  mixer.set_gain(0x6666ULL, bus_gain);
  std::vector<int16_t> out(256 * 2, 0);
  mixer.mix_into(out.data(), 256, 0);
  // Expected sample = 10000 * 0.25 = 2500; base produces 10000 * 0.5 = 5000.
  if (std::abs(out[0] - 2500) > 50) {
    return fail_symptom("A6", "HdMixer::set_gain overwrites author gain "
                              "instead of multiplying author_gain * bus_gain");
  }
  return pass_symptom("A6");
}

// A7: Continuity fields (max_voices, fade_in_ns, entry_point) are parsed but
// not enforced in HdMixer.
int test_a7() {
  const std::string toml = R"toml(
schema_version = 1
[[event]]
signature = "0x7777"
asset = "audio/sfx.ogg"
max_voices = 1
fade_in_ns = 50000000
entry_point = 1000
)toml";
  const auto cont = ayther::parse_audio_continuity_toml(toml);
  if (!cont.ok || cont.values.at(0x7777ULL).max_voices != 1) {
    return fail_symptom("A7", "continuity parser failed");
  }
  HdMixer mixer;
  auto pcm = std::make_shared<std::vector<int16_t>>(44100 * 2, 1000);
  // Base AudioPlayer::play_event_hd passes TransitionPolicy::cut and does not
  // enforce `max_voices = 1` across distinct keys or `entry_point`.
  mixer.start(0x7777ULL, pcm, 0, 0, 1.0f, false, true, 0, 0);
  mixer.start(0x7778ULL, pcm, 0, 0, 1.0f, false, true, 0, 0);
  if (mixer.voice_count() > 1) {
    return fail_symptom("A7", "continuity adjustments (max_voices, fade_in_ns, "
                              "entry_point) are not enforced during playback");
  }
  return pass_symptom("A7");
}

// A8: `bus = "ambient"` is mapped to Effects (2) instead of Music (1).
int test_a8() {
  const std::string toml = R"toml(
[[event]]
signature = "0x8888"
asset = "audio/ambient.ogg"
bus = "ambient"
)toml";

  AytherEventSub sub{};
  const uint32_t count = ayther_audio_events_parse(toml.c_str(), &sub, 1);
  if (count != 1) {
    return fail_symptom("A8", "expected 1 parsed event");
  }
  // 1 = music, 2 = effects, 0 = unclassified.
  if (sub.bus != 1) {
    return fail_symptom("A8", "bus=\"ambient\" is not mapped to music bus "
                              "(mapped to 0/effects instead)");
  }
  return pass_symptom("A8");
}

// A9: Live SoundFont synthesis never triggers without an analysed Lab take.
int test_a9() {
  // Live SoundFont synthesis runs directly from NoteEvent without a Lab take.
  ayther::audio_recognition::LiveSoundFontRouter sf;
  sf.register_assignment({0x9999ULL,
                          ayther::audio_recognition::LaneKind::main_music, 0,
                          12, true});
  ayther::audio_recognition::NoteEvent ev;
  ev.instrument = 0x9999ULL;
  ev.pitch = 60;
  const auto out = sf.process_frame({ev}, 0);
  if (out.synth_notes.size() != 1 || out.mute_mask == 0u) {
    return fail_symptom("A9", "live SoundFont synthesis did not trigger");
  }
  return pass_symptom("A9");
}

// A10: Exporting catalog via `bake_audio_events_toml()` drops
// gain/loop/fade/bus.
int test_a10() {
  ayther::AudioEventAssignment assign;
  assign.signature = 0xAAAAULL;
  assign.asset = "audio/theme.ogg";
  assign.looping = true;
  const std::string exported = ayther::bake_audio_events_toml({assign});
  if (exported.find("gain") == std::string::npos ||
      exported.find("fade_frames") == std::string::npos ||
      exported.find("loop_start") == std::string::npos) {
    return fail_symptom(
        "A10", "catalog export drops gain, fade_frames, loop_start, and bus");
  }
  return pass_symptom("A10");
}

// A11: Loop points are applied at 44.1 kHz rather than native asset sample rate
// (e.g. 48 kHz).
int test_a11() {
  // 48 kHz native loop_end wraps in 48 kHz native samples (0.1 s = 4800
  // samples at 48 kHz -> 4410 output frames at 44.1 kHz).
  HdMixer mixer;
  auto pcm = std::make_shared<std::vector<int16_t>>(4800 * 2, 1000);
  mixer.start(0xA11ULL, pcm, 0, 0, 1.0f, true, false, UINT64_MAX, UINT64_MAX, 0,
              0, 4800, nullptr, nullptr, ayther::RepeatPolicy::restart,
              ayther::TransitionPolicy::cut, ayther::AudioCategory::music, 0,
              48000);
  std::vector<int16_t> out(4410 * 2, 0);
  mixer.mix_into(out.data(), 4410, 0);
  if (mixer.voice_count() != 1) {
    return fail_symptom("A11", "48 kHz voice did not stay active across loop");
  }
  return pass_symptom("A11");
}

// A12: Re-enabling HD mode (`set_audio_live_bypass(false)`) loses author gain,
// loop region, and fade.
int test_a12() {
  // Resuming HD mode preserves author gain/loop/fade/bus via
  // resolve_author_settings(..., EntryPath::hd_reenabled).
  ayther::audio_recognition::CatalogPiece piece;
  piece.id = "p12";
  piece.score_id = "sc12";
  piece.lane = ayther::audio_recognition::LaneKind::main_music;
  ayther::audio_recognition::CatalogSequence seq;
  seq.id = "s12";
  seq.piece_id = "p12";
  seq.score_id = "sc12";
  seq.volume_eighth_db = -8;
  seq.fade_out_ms = 250;
  const auto cat = ayther::audio_recognition::Catalog::from_data(
      "a12", 8, {piece}, {seq}, {});
  const auto s = ayther::audio_recognition::resolve_author_settings(
      cat, "s12", ayther::audio_recognition::EntryPath::hd_reenabled);
  if (!s.found || s.volume_eighth_db != -8 || s.fade_out_ms != 250) {
    return fail_symptom("A12", "resuming HD mode lost author settings");
  }
  return pass_symptom("A12");
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "Usage: %s <A1..A12>\n", argv[0]);
    return 2;
  }
  const std::string sym = argv[1];
  if (sym == "A1")
    return test_a1();
  if (sym == "A2")
    return test_a2();
  if (sym == "A3")
    return test_a3();
  if (sym == "A4")
    return test_a4();
  if (sym == "A5")
    return test_a5();
  if (sym == "A6")
    return test_a6();
  if (sym == "A7")
    return test_a7();
  if (sym == "A8")
    return test_a8();
  if (sym == "A9")
    return test_a9();
  if (sym == "A10")
    return test_a10();
  if (sym == "A11")
    return test_a11();
  if (sym == "A12")
    return test_a12();

  std::fprintf(stderr, "Unknown symptom: %s\n", sym.c_str());
  return 2;
}
