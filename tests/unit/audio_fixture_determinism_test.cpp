#include <audio_fixture/note_stream_builder.hpp>

#include <cstdio>
#include <vector>

namespace {

void check(const bool condition, const char *message, int &failures) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
  }
}

ayther::test::audio_fixture::NoteStream
build_complex_stream(const uint64_t seed) {
  using namespace ayther::test::audio_fixture;

  NoteStreamBuilder builder(seed);
  builder
      .add_note(NoteSpec{
          .start_frame = 10,
          .start_cycle = 40,
          .duration_frames = 20,
          .end_cycle = 80,
          .chip = static_cast<uint8_t>(ChipKind::fm),
          .channel = 0,
          .pitch = 60,
          .intensity_eighth_db = -8,
          .signature = 0x1001ULL,
          .instrument = 0xA001ULL,
      })
      .add_note(NoteSpec{
          .start_frame = 40,
          .start_cycle = 100,
          .duration_frames = 15,
          .end_cycle = 200,
          .chip = static_cast<uint8_t>(ChipKind::fm),
          .channel = 1,
          .pitch = 64,
          .intensity_eighth_db = -4,
          .signature = 0x1002ULL,
          .instrument = 0xA001ULL,
      })
      .add_noise(0, 60, 5, 0x3u)
      .add_timing_jitter(1, 32)
      .apply_tempo_change(30, 110, 100)
      .insert_pause(25, 12)
      .add_overlay_sfx({NoteSpec{
                           .start_frame = 0,
                           .start_cycle = 10,
                           .duration_frames = 4,
                           .end_cycle = 20,
                           .chip = static_cast<uint8_t>(ChipKind::psg),
                           .channel = 2,
                           .pitch = 72,
                           .intensity_eighth_db = 0,
                           .signature = 0x2001ULL,
                           .instrument = 0xB001ULL,
                       }},
                       18)
      .add_jingle({NoteSpec{
                      .start_frame = 0,
                      .start_cycle = 0,
                      .duration_frames = 10,
                      .end_cycle = 0,
                      .chip = static_cast<uint8_t>(ChipKind::fm),
                      .channel = 4,
                      .pitch = 67,
                      .intensity_eighth_db = -2,
                      .signature = 0x3001ULL,
                      .instrument = 0xC001ULL,
                  }},
                  50);

  return builder.build();
}

} // namespace

int main() {
  using namespace ayther::test::audio_fixture;
  int failures = 0;

  constexpr uint64_t kSeedA = 0xCAFEBABE12345678ULL;
  constexpr uint64_t kSeedB = 0xDEADBEEF87654321ULL;

  const NoteStream run1 = build_complex_stream(kSeedA);
  const NoteStream run2 = build_complex_stream(kSeedA);
  const NoteStream other_seed = build_complex_stream(kSeedB);

  const std::vector<uint8_t> bytes1 = run1.to_canonical_bytes();
  const std::vector<uint8_t> bytes2 = run2.to_canonical_bytes();
  const std::vector<uint8_t> bytes_other = other_seed.to_canonical_bytes();

  check(!bytes1.empty(), "canonical byte stream is non-empty", failures);
  check(bytes1 == bytes2,
        "same seed produces byte-for-byte identical stream across runs",
        failures);
  check(bytes1 != bytes_other, "different seed produces different byte stream",
        failures);

  // Verify pause and tempo transform behavior directly.
  NoteStreamBuilder transform_builder(1);
  transform_builder.add_note(NoteSpec{
      .start_frame = 10,
      .start_cycle = 100,
      .duration_frames = 10,
      .end_cycle = 100,
      .chip = static_cast<uint8_t>(ChipKind::fm),
      .channel = 0,
      .pitch = 60,
  });
  transform_builder.apply_tempo_change(10, 2, 1); // doubles delta from frame 10
  transform_builder.insert_pause(15, 5);          // shifts frame >= 15 by +5
  const NoteStream transformed = transform_builder.build();
  check(transformed.events().size() == 2, "transformed stream has 2 events",
        failures);
  check(transformed.events()[0].frame == 10 &&
            transformed.events()[0].cycle == 200,
        "tempo change scales cycle at boundary frame", failures);
  check(transformed.events()[1].frame == 35,
        "tempo change (10->30) + pause (+5) yields frame 35", failures);

  return failures == 0 ? 0 : 1;
}
