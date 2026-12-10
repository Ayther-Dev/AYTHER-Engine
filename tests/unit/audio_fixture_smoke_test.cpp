#include <audio_fixture/note_stream_builder.hpp>

#include <cstdio>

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

  NoteStreamBuilder builder;
  builder
      .add_note(NoteSpec{
          .start_frame = 0,
          .start_cycle = 120,
          .duration_frames = 3,
          .end_cycle = 64,
          .chip = static_cast<uint8_t>(ChipKind::fm),
          .channel = 0,
          .pitch = 60,
          .intensity_eighth_db = -16,
          .signature = 0x1111ULL,
          .instrument = 0xAAAAULL,
      })
      .add_note(NoteSpec{
          .start_frame = 2,
          .start_cycle = 300,
          .duration_frames = 2,
          .end_cycle = 90,
          .chip = static_cast<uint8_t>(ChipKind::psg),
          .channel = 1,
          .pitch = 64,
          .intensity_eighth_db = -8,
          .signature = 0x2222ULL,
          .instrument = 0xBBBBULL,
      })
      .add_note(NoteSpec{
          .start_frame = 5,
          .start_cycle = 50,
          .duration_frames = 4,
          .end_cycle = 200,
          .chip = static_cast<uint8_t>(ChipKind::fm),
          .channel = 2,
          .pitch = 67,
          .intensity_eighth_db = 0,
          .signature = 0x3333ULL,
          .instrument = 0xCCCCULL,
      });

  const NoteStream stream = builder.build();
  check(stream.total_frames() == 10, "stream spans frames 0 through 9",
        failures);
  check(stream.events().size() == 6, "three notes produce six events",
        failures);

  uint32_t visited_frames = 0;
  uint32_t note_on_count = 0;
  uint32_t note_off_count = 0;

  stream.for_each_frame(
      [&](const uint32_t frame,
          const std::span<const SyntheticNoteEvent> frame_events) {
        ++visited_frames;
        for (const auto &ev : frame_events) {
          check(ev.frame == frame, "event frame matches visited frame",
                failures);
          if (ev.kind == NoteEventKind::note_on) {
            ++note_on_count;
          } else if (ev.kind == NoteEventKind::note_off) {
            ++note_off_count;
          }
        }
      });

  check(visited_frames == 10, "for_each_frame visits all 10 frames", failures);
  check(note_on_count == 3, "three note_on events observed", failures);
  check(note_off_count == 3, "three note_off events observed", failures);

  const auto f0 = stream.events_at_frame(0);
  check(f0.size() == 1 && f0[0].pitch == 60 && f0[0].cycle == 120 &&
            f0[0].intensity_eighth_db == -16,
        "frame 0 carries first note_on with expected attributes", failures);

  const auto f2 = stream.events_at_frame(2);
  check(f2.size() == 1 && f2[0].chip == static_cast<uint8_t>(ChipKind::psg) &&
            f2[0].channel == 1 && f2[0].signature == 0x2222ULL,
        "frame 2 carries PSG note_on with expected signature", failures);

  const auto f9 = stream.events_at_frame(9);
  check(f9.size() == 1 && f9[0].kind == NoteEventKind::note_off &&
            f9[0].instrument == 0xCCCCULL,
        "frame 9 carries final note_off", failures);

  return failures == 0 ? 0 : 1;
}
