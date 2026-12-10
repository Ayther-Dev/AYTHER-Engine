#include "audio_recognition/audio_state.hpp"
#include "audio_recognition/chip_settings.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#if defined(__has_feature)
#define AYTHER_ASAN_OR_UBSAN                                                   \
  (__has_feature(address_sanitizer) ||                                         \
   __has_feature(undefined_behavior_sanitizer))
#elif defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_UNDEFINED__)
#define AYTHER_ASAN_OR_UBSAN 1
#else
#define AYTHER_ASAN_OR_UBSAN 0
#endif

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

bool mock_provider_query(void *ctx, AytherChipSettingsSnapshot *out) {
  const auto *src = static_cast<const AytherChipSettingsSnapshot *>(ctx);
  *out = *src;
  return true;
}

void test_chip_settings_validation_and_contract() {
  // T-7.01: valid snapshot passes, invalid fields fail with stable codes.
  AytherChipSettingsSnapshot snap{};
  snap.fm_regs[0x40] = 0x10;
  snap.psg_freq[0] = 512;
  snap.psg_atten[0] = 4;
  snap.dac_enabled = 1;
  snap.fm_trusted_mask = 0x3F;
  snap.psg_trusted_mask = 0x0F;
  snap.dac_trusted = 1;
  TEST_CHECK(validate_chip_settings(snap).ok);

  AytherChipSettingsSnapshot bad_psg = snap;
  bad_psg.psg_freq[2] = 2000; // > 1023
  auto v1 = validate_chip_settings(bad_psg);
  TEST_CHECK(!v1.ok && v1.error_code == "CHIP_INVALID_PSG_FREQ");
  const auto sanitized = sanitize_chip_settings(bad_psg);
  TEST_CHECK(sanitized.fm_trusted_mask == 0); // RF-3.1

  AytherChipSettingsSnapshot bad_atten = snap;
  bad_atten.psg_atten[1] = 20; // > 15
  TEST_CHECK(validate_chip_settings(bad_atten).error_code ==
             "CHIP_INVALID_PSG_ATTEN");

  // T-7.02 (T-CHIP-1..3): simulated provider + unsupported provider fallback.
  AytherAudioStreamDetectorV2 *det = ayther_audio_stream_v2_new();
  TEST_CHECK(det != nullptr);

  ChipSettingsProvider sim{1, 0, true, &snap, &mock_provider_query};
  auto res_ok = request_and_seed_chip_settings(&sim, det);
  TEST_CHECK(res_ok.seeded && !res_ok.capability_missing);
  TEST_CHECK(res_ok.snapshot.fm_regs[0x40] == 0x10);

  ChipSettingsProvider unsupported{1, 0, false, nullptr, nullptr};
  auto res_unsup = request_and_seed_chip_settings(&unsupported, det);
  TEST_CHECK(!res_unsup.seeded && res_unsup.capability_missing);
  TEST_CHECK(res_unsup.error_code == "CHIP_PROVIDER_UNSUPPORTED");
  TEST_CHECK(!res_unsup.localized_warning.empty());
  TEST_CHECK(res_unsup.snapshot.fm_trusted_mask == 0);

  ayther_audio_stream_v2_free(det);
}

void test_audio_state_v2_three_restores_and_transactional_errors() {
  // T-7.03 (T-STATE-1, CL-1): 3 sequential capture/restore cycles mid-music,
  // mid-effect, and mid-voice with 1-sample precision.
  AudioStateV2 s;
  s.pack_content_identity = "golden-axe-v2";
  s.chip_settings.fm_regs[0xB0] = 0x24;
  s.chip_settings.fm_trusted_mask = 0x3F;
  s.session_tempo_hypothesis_q32 = q32_ratio(5, 6);
  s.tracked.push_back({"stage1",
                       true,
                       LaneKind::main_music,
                       1200,
                       "alt1",
                       0,
                       kQ32One,
                       5,
                       {1, 2}});
  s.memories.push_back(
      {"stage1", true, LaneKind::main_music, 600, 288000, 600, kQ32One, true});
  s.lane_occupations.push_back({LaneKind::effects, "sfx_hit", 10, 1190});
  s.mixer_voices.push_back(
      {1001, "audio/stage1.flac", 529201ULL, 44100, 0, 0.8f, 0.9f, 0.5f, true});
  s.mixer_voices.push_back(
      {1002, "audio/hit.wav", 1234ULL, 48000, 120, 1.0f, 1.0f, 1.0f, false});
  s.mixer_voices.push_back(
      {1003, "audio/voice.ogg", 7777ULL, 44100, 0, 1.0f, 0.8f, 1.0f, false});

  std::vector<uint8_t> blob;
  TEST_CHECK(serialize_audio_state_v2(s, blob));
  TEST_CHECK(blob.size() <= kMaxAudioStateBytes);

  AytherAudioStreamDetectorV2 *det = ayther_audio_stream_v2_new();
  for (int cycle = 0; cycle < 3; ++cycle) {
    AudioStateV2 restored;
    auto rr = restore_audio_state_transactional(
        blob.data(), blob.size(), "golden-axe-v2", restored, nullptr, det);
    TEST_CHECK(rr.outcome == RestoreOutcome::restored);
    TEST_CHECK(!rr.clean_fallback_applied);
    TEST_CHECK(restored.mixer_voices.size() == 3);
    TEST_CHECK(restored.mixer_voices[0].native_sample_pos == 529201ULL);
    TEST_CHECK(restored.mixer_voices[1].native_sample_pos == 1234ULL);
    TEST_CHECK(restored.mixer_voices[2].native_sample_pos == 7777ULL);
    TEST_CHECK(restored.session_tempo_hypothesis_q32 == q32_ratio(5, 6));
  }

  // T-7.04 (T-STATE-2..5, CL-2): missing, pack mismatch, unknown version,
  // corrupted CRC.
  AudioStateV2 target;
  TEST_CHECK(restore_audio_state_transactional(nullptr, 0, "golden-axe-v2",
                                               target, nullptr, det)
                 .outcome == RestoreOutcome::missing_audio_state);

  TEST_CHECK(restore_audio_state_transactional(
                 blob.data(), blob.size(), "other-pack", target, nullptr, det)
                 .outcome == RestoreOutcome::pack_mismatch);

  std::vector<uint8_t> bad_crc = blob;
  bad_crc[10] ^= 0xFFu;
  TEST_CHECK(restore_audio_state_transactional(bad_crc.data(), bad_crc.size(),
                                               "golden-axe-v2", target, nullptr,
                                               det)
                 .outcome == RestoreOutcome::corrupted_crc_or_format);

  // Unknown version (major = 99) with valid CRC.
  std::vector<uint8_t> bad_ver = blob;
  bad_ver[4] = 99;
  bad_ver[5] = 0;
  const uint32_t new_crc = crc32c(bad_ver.data(), bad_ver.size() - 4);
  for (int i = 0; i < 4; ++i) {
    bad_ver[bad_ver.size() - 4 + i] =
        static_cast<uint8_t>((new_crc >> (i * 8)) & 0xFFu);
  }
  TEST_CHECK(restore_audio_state_transactional(bad_ver.data(), bad_ver.size(),
                                               "golden-axe-v2", target, nullptr,
                                               det)
                 .outcome == RestoreOutcome::unknown_version);

  ayther_audio_stream_v2_free(det);
}

void test_session_lifecycle_and_ci_smoke() {
  // T-7.05 & T-7.06 (T-STATE-6..9, regla 15):
  AudioSessionLifecycle lc;
  lc.state.pack_content_identity = "pack-a";
  lc.session_tempo.confirmed_ratio_q32 = q32_ratio(5, 6);
  (void)lc.session_tempo.mark_warned_once("piece1");

  TEST_CHECK(lc.hd_playback_allowed());
  lc.set_rewinding(true);
  TEST_CHECK(!lc.hd_playback_allowed());
  lc.set_rewinding(false);
  TEST_CHECK(lc.hd_playback_allowed());
  TEST_CHECK(lc.pending_resume_fade_ms() == 5);
  lc.clear_pending_fade();

  lc.set_speed(2.0f);
  TEST_CHECK(!lc.hd_playback_allowed());
  lc.set_speed(1.0f);
  TEST_CHECK(lc.hd_playback_allowed());
  TEST_CHECK(lc.pending_resume_fade_ms() == 5);
  lc.clear_pending_fade();

  // Game reset discards state + tempo hypothesis, 5 ms fade, keeps one-time
  // warnings.
  lc.on_game_reset();
  TEST_CHECK(!lc.session_tempo.confirmed_ratio_q32.has_value());
  TEST_CHECK(lc.pending_resume_fade_ms() == 5);
  TEST_CHECK(!lc.session_tempo.mark_warned_once("piece1"));

  // Pack change discards everything and starts a new session.
  lc.on_pack_changed("pack-b");
  TEST_CHECK(lc.state.pack_content_identity == "pack-b");
  TEST_CHECK(lc.session_tempo.mark_warned_once("piece1"));

  // T-7.07 (T-STATE-10, RNF-7, RNF-2): reference consumer smoke <= 256 KiB
  // and < 500 us capture.
  AudioStateV2 perf_state;
  perf_state.pack_content_identity = "perf-pack";
  for (uint32_t i = 0; i < 16; ++i) {
    perf_state.mixer_voices.push_back(
        {i, "audio/v.flac", i * 1000, 48000, 0, 1.0f, 1.0f, 1.0f, true});
  }
  std::vector<uint8_t> buf;
  const auto t0 = std::chrono::steady_clock::now();
  const bool ok = serialize_audio_state_v2(perf_state, buf);
  const auto t1 = std::chrono::steady_clock::now();
  const auto us =
      std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
  std::printf("T-7.07 AudioStateV2 capture: %zu bytes in %lld us\n", buf.size(),
              static_cast<long long>(us));
  TEST_CHECK(ok && buf.size() <= kMaxAudioStateBytes);
#if !AYTHER_ASAN_OR_UBSAN
  TEST_CHECK(us < 500);
#endif
}

} // namespace

int main() {
  test_chip_settings_validation_and_contract();
  test_audio_state_v2_three_restores_and_transactional_errors();
  test_session_lifecycle_and_ci_smoke();
  std::printf("audio_recognition_state_chip_test: ALL PASSED\n");
  return 0;
}
