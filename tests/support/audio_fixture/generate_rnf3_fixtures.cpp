#include <audio_fixture/note_stream_builder.hpp>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

extern "C" bool ayther_audio_pack_write_rnf3_fixture(const char *out_dir);

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "Usage: %s <output_dir>\n", argv[0]);
    return 1;
  }

  const std::filesystem::path out_dir(argv[1]);
  const std::filesystem::path pack_dir = out_dir / "pack";
  std::error_code ec;
  std::filesystem::create_directories(pack_dir, ec);
  if (ec) {
    std::fprintf(stderr, "Failed to create output directory: %s\n",
                 ec.message().c_str());
    return 1;
  }

  const std::string pack_dir_str = pack_dir.string();
  if (!ayther_audio_pack_write_rnf3_fixture(pack_dir_str.c_str())) {
    std::fprintf(stderr, "ayther_audio_pack_write_rnf3_fixture failed\n");
    return 1;
  }

  // Generate deterministic synthetic take streams exercising RNF-3 limits
  // (65,536 notes across channels, noise, tempo shift, pause, overlay SFX,
  // and jingle).
  using namespace ayther::test::audio_fixture;
  NoteStreamBuilder builder(0xA17B3E0000000001ULL);
  for (uint32_t i = 0; i < 65536; ++i) {
    builder.add_note(NoteSpec{
        .start_frame = i / 4,
        .start_cycle = (i % 4) * 100,
        .duration_frames = 2,
        .end_cycle = 50,
        .chip = static_cast<uint8_t>(i % 2 == 0 ? ChipKind::fm : ChipKind::psg),
        .channel = static_cast<uint8_t>(i % 4),
        .pitch = static_cast<uint8_t>(48 + (i % 36)),
        .intensity_eighth_db = -8,
        .signature = 0x1000000000000000ULL + i,
        .instrument = 0xA001ULL + (i % 32),
    });
  }
  builder.add_noise(0, 1000, 128, 0x3u);
  builder.apply_tempo_change(4000, 105, 100);
  builder.insert_pause(2000, 30);

  const NoteStream stream = builder.build();
  const std::vector<uint8_t> bytes = stream.to_canonical_bytes();

  const std::filesystem::path take_path = out_dir / "take_stream.bin";
  std::ofstream ofs(take_path, std::ios::binary | std::ios::trunc);
  if (!ofs) {
    std::fprintf(stderr, "Failed to open %s for writing\n",
                 take_path.string().c_str());
    return 1;
  }
  ofs.write(reinterpret_cast<const char *>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  if (!ofs) {
    std::fprintf(stderr, "Failed to write %s\n", take_path.string().c_str());
    return 1;
  }

  return 0;
}
