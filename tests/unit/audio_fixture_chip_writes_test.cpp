#include <audio_fixture/chip_write_generator.hpp>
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

  ChipWriteGenerator gen;
  gen.add_fm_patch(0, 0, 0, 0x10)
      .add_fm_note(1, 5, 0, 69)  // FM ch0, A4 (MIDI 69)
      .add_psg_note(2, 4, 1, 60) // PSG ch1, C4 (MIDI 60)
      .add_dac_burst(10, 4);     // DAC on FM6 (ch 5)

  AytherAudioEventDetector *detector = ayther_audio_event_new();
  check(detector != nullptr, "detector created", failures);
  if (detector == nullptr) {
    return 1;
  }

  gen.for_each_frame([&](const uint32_t frame,
                         const std::span<const AytherAudioWrite> writes) {
    ayther_audio_event_process_frame(detector, frame, writes.data(),
                                     static_cast<uint32_t>(writes.size()));
  });
  ayther_audio_event_finish(detector);

  const uint32_t count = ayther_audio_event_count(detector);
  check(count == 3, "detector produces 3 events (FM, PSG, DAC)", failures);

  std::vector<AytherAudioEvent> events(count);
  const uint32_t copied =
      ayther_audio_event_get(detector, events.data(), count);
  check(copied == 3, "copied 3 events from detector", failures);

  bool saw_fm = false;
  bool saw_psg = false;
  bool saw_dac = false;

  for (const auto &ev : events) {
    if (ev.chip == 0 && ev.channel == 0) {
      saw_fm = true;
      check(ev.pitch == 69, "FM note pitch is MIDI 69 (A4)", failures);
      check(ev.start_frame == 1 && ev.end_frame == 5,
            "FM note spans frames [1, 5]", failures);
      check(ev.signature != 0, "FM note has non-zero signature", failures);
    } else if (ev.chip == 1 && ev.channel == 1) {
      saw_psg = true;
      check(ev.pitch == 60, "PSG note pitch is MIDI 60 (C4)", failures);
      check(ev.start_frame == 2 && ev.end_frame == 5,
            "PSG note spans frames [2, 5]", failures);
    } else if (ev.chip == 0 && ev.channel == 5) {
      saw_dac = true;
      check(ev.pitch == 255, "DAC burst has NO_PITCH (255)", failures);
      check(ev.start_frame == 10 && ev.end_frame == 13,
            "DAC burst spans frames [10, 13]", failures);
    }
  }

  check(saw_fm, "saw FM event", failures);
  check(saw_psg, "saw PSG event", failures);
  check(saw_dac, "saw DAC event", failures);

  ayther_audio_event_free(detector);
  return failures == 0 ? 0 : 1;
}
