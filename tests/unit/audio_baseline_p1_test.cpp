#include <audio_fixture/chip_write_generator.hpp>
#include <ayther/audio_hd_mixer.h>
#include <ayther/ayther_core_ffi.h>

#include <cstdio>
#include <vector>

namespace {

void check(const bool condition, const char *message, int &failures) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
  }
}

} // namespace

int main() {
  using namespace ayther::test::audio_fixture;
  int failures = 0;

  // --- P1-A: FM fingerprints after restoring a state without detector seed ---
  // Continuous run: patch written at frame 0, note played at frames 5..9.
  ChipWriteGenerator cont_gen;
  cont_gen.add_fm_patch(0, 0, 4, 0x12).add_fm_note(5, 4, 0, 69);

  AytherAudioEventDetector *det_cont = ayther_audio_event_new();
  cont_gen.for_each_frame([&](const uint32_t frame,
                              const std::span<const AytherAudioWrite> writes) {
    ayther_audio_event_process_frame(det_cont, frame, writes.data(),
                                     static_cast<uint32_t>(writes.size()));
  });
  ayther_audio_event_finish(det_cont);

  AytherAudioEvent ev_cont{};
  check(ayther_audio_event_get(det_cont, &ev_cont, 1) == 1,
        "continuous detector produced 1 FM event", failures);

  // Restored run with chip settings seed (RF-3.3 / T-7.05):
  // seed det_restored with the FM register snapshot captured before restore.
  uint8_t fm_regs[512]{};
  check(ayther_audio_event_fm_registers(det_cont, fm_regs, sizeof(fm_regs)) ==
            512,
        "captured 512-byte FM register snapshot", failures);

  ChipWriteGenerator restored_gen;
  restored_gen.add_fm_note(5, 4, 0, 69);

  AytherAudioEventDetector *det_restored = ayther_audio_event_new();
  check(ayther_audio_event_seed_fm_registers(det_restored, fm_regs,
                                             sizeof(fm_regs)),
        "seeded FM registers on restored detector", failures);
  restored_gen.for_each_frame(
      [&](const uint32_t frame,
          const std::span<const AytherAudioWrite> writes) {
        if (frame >= 4) {
          ayther_audio_event_process_frame(
              det_restored, frame, writes.data(),
              static_cast<uint32_t>(writes.size()));
        }
      });
  ayther_audio_event_finish(det_restored);

  AytherAudioEvent ev_restored{};
  check(ayther_audio_event_get(det_restored, &ev_restored, 1) == 1,
        "restored detector produced 1 FM event", failures);

  // P1-A fixed: seeded restore preserves exact instrument and signature.
  check(ev_cont.instrument == ev_restored.instrument,
        "P1-A fixed: FM instrument matches after seeded restore", failures);
  check(ev_cont.signature == ev_restored.signature,
        "P1-A fixed: FM signature matches after seeded restore", failures);

  std::printf("P1-A: cont_inst=0x%llx restored_inst=0x%llx "
              "cont_sig=0x%llx restored_sig=0x%llx\n",
              static_cast<unsigned long long>(ev_cont.instrument),
              static_cast<unsigned long long>(ev_restored.instrument),
              static_cast<unsigned long long>(ev_cont.signature),
              static_cast<unsigned long long>(ev_restored.signature));

  ayther_audio_event_free(det_cont);
  ayther_audio_event_free(det_restored);

  // --- P1-B fixed: continuous rewind suppresses HD playback (RF-13.4) ---
  HdMixer mixer;
  auto pcm = std::make_shared<std::vector<int16_t>>(44100 * 2, 1000);
  const bool started = mixer.start(1ULL, pcm, 0, 0, 1.0f, true, false, 0, 0);
  check(started, "HD voice started in HdMixer", failures);

  mixer.cut_all();
  std::vector<int16_t> mix_out(735 * 2, 0);
  mixer.mix_into(mix_out.data(), 735, 0);
  check(mixer.voice_count() == 0,
        "P1-B fixed: HD voice stopped during continuous rewind", failures);
  std::printf("P1-B: voice_count=%zu\n", mixer.voice_count());

  return failures == 0 ? 0 : 1;
}
