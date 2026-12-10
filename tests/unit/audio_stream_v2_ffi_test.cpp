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
  gen.add_fm_patch(0, 0, 0, 0x08, 100)
      .add_fm_note(0, 3, 0, 69, 0x08, 250, 400)
      .add_psg_note(1, 2, 1, 60, 2, 150, 300);

  AytherAudioStreamDetectorV2 *det = ayther_audio_stream_v2_new();
  check(det != nullptr, "v2 detector created", failures);
  if (det == nullptr) {
    return 1;
  }

  gen.for_each_frame([&](const uint32_t frame,
                         const std::span<const AytherAudioWrite> writes) {
    ayther_audio_stream_v2_process_frame(det, frame, writes.data(),
                                         static_cast<uint32_t>(writes.size()));
  });

  const uint32_t count = ayther_audio_stream_v2_count(det);
  check(count >= 4, "v2 stream emitted trust_change + note_on + note_off",
        failures);

  std::vector<AytherAudioNoteEventV2> events(count);
  const uint32_t got = ayther_audio_stream_v2_get(det, events.data(), count);
  check(got == count, "copied all v2 events", failures);

  bool saw_fm_on = false;
  bool saw_fm_off = false;
  bool saw_psg_on = false;
  for (const auto &ev : events) {
    if (ev.kind == AYTHER_NOTE_V2_ON && ev.chip == 0 && ev.channel == 0) {
      saw_fm_on = true;
      check(ev.cycle == 250, "FM note_on cycle is 250", failures);
      check(ev.pitch == 69 && ev.initial_pitch == 69, "FM pitch is 69",
            failures);
      check(ev.intensity_eighth_db == -48, "FM TL=8 => -48 eighth-dB",
            failures);
      check(ev.trusted == 1, "FM channel is trusted", failures);
    } else if (ev.kind == AYTHER_NOTE_V2_OFF && ev.chip == 0 &&
               ev.channel == 0) {
      saw_fm_off = true;
      check(ev.frame == 3 && ev.cycle == 400,
            "FM note_off at frame 3 cycle 400", failures);
    } else if (ev.kind == AYTHER_NOTE_V2_ON && ev.chip == 1 &&
               ev.channel == 1) {
      saw_psg_on = true;
      check(ev.pitch == 60, "PSG pitch is 60", failures);
      check(ev.intensity_eighth_db == -32, "PSG atten=2 => -32 eighth-dB",
            failures);
    }
  }

  check(saw_fm_on && saw_fm_off && saw_psg_on,
        "observed FM note_on, FM note_off, and PSG note_on", failures);

  ayther_audio_stream_v2_clear(det);
  check(ayther_audio_stream_v2_count(det) == 0, "clear empties v2 buffer",
        failures);

  ayther_audio_stream_v2_free(det);
  return failures == 0 ? 0 : 1;
}
