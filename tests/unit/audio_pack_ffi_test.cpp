#include <ayther/ayther_core_ffi.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

void check(const bool condition, const char *message, int &failures) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
  }
}

std::string read_text_file(const std::filesystem::path &path) {
  std::ifstream ifs(path);
  std::ostringstream ss;
  ss << ifs.rdbuf();
  return ss.str();
}

std::vector<uint8_t> read_binary_file(const std::filesystem::path &path) {
  std::ifstream ifs(path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(ifs),
                              std::istreambuf_iterator<char>());
}

} // namespace

int main() {
  int failures = 0;

  // 1. Open generated RNF-3 synthetic pack through the single FFI entry point.
  const std::filesystem::path base(AYTHER_RNF3_FIXTURE_DIR);
  const std::string catalog_toml =
      read_text_file(base / "pack" / "audio" / "catalog.toml");
  const std::vector<uint8_t> scores_bin =
      read_binary_file(base / "pack" / "audio" / "scores.bin");

  char err_code[128]{};
  char err_msg[512]{};
  AytherAudioPack *pack = ayther_audio_pack_open(
      catalog_toml.c_str(), false, scores_bin.data(), scores_bin.size(), "es",
      err_code, sizeof(err_code), err_msg, sizeof(err_msg));
  check(pack != nullptr, "ayther_audio_pack_open succeeds on valid RNF-3 pack",
        failures);
  if (pack != nullptr) {
    check(ayther_audio_pack_effects_limit(pack) == 32, "effects limit is 32",
          failures);
    check(ayther_audio_pack_piece_count(pack) == 1, "piece count is 1",
          failures);
    // The pack is at its limit of 4096 entries: one piece, the rest Sequences.
    check(ayther_audio_pack_sequence_count(pack) == 4095,
          "sequence count is 4095", failures);
    check(ayther_audio_pack_score_count(pack) == 16, "score count is 16",
          failures);

    AytherAudioPackPieceInfo piece{};
    check(ayther_audio_pack_piece_at(pack, 0, &piece), "piece_at(0) succeeds",
          failures);
    check(std::strcmp(piece.id, "piece_rnf3_max") == 0,
          "piece id matches piece_rnf3_max", failures);
    check(piece.part_count == 32, "piece has 32 parts", failures);

    AytherAudioPackScoreInfo score{};
    check(ayther_audio_pack_score_at(pack, 0, &score), "score_at(0) succeeds",
          failures);
    check(score.note_count == 65536, "score 0 has 65536 notes", failures);

    ayther_audio_pack_free(pack);
  }

  // 2. Invalid pack returns error code and NULL without leaking memory.
  std::memset(err_code, 0, sizeof(err_code));
  std::memset(err_msg, 0, sizeof(err_msg));
  AytherAudioPack *legacy = ayther_audio_pack_open(
      nullptr, true, scores_bin.data(), scores_bin.size(), "es", err_code,
      sizeof(err_code), err_msg, sizeof(err_msg));
  check(legacy == nullptr, "legacy pack returns NULL", failures);
  check(std::strcmp(err_code, "PACK_LEGACY_FORMAT_UNSUPPORTED") == 0,
        "legacy pack returns PACK_LEGACY_FORMAT_UNSUPPORTED", failures);
  check(std::strlen(err_msg) > 0, "localized error message populated",
        failures);

  return failures == 0 ? 0 : 1;
}
