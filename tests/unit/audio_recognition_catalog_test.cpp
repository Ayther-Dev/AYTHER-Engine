#include "audio_recognition/catalog.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

void check(const bool condition, const char *message, int &failures) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
  }
}

std::string read_text(const std::filesystem::path &path) {
  std::ifstream ifs(path);
  return std::string(std::istreambuf_iterator<char>(ifs),
                     std::istreambuf_iterator<char>());
}

std::vector<uint8_t> read_bin(const std::filesystem::path &path) {
  std::ifstream ifs(path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(ifs),
                              std::istreambuf_iterator<char>());
}

} // namespace

int main() {
  using namespace ayther::audio_recognition;
  int failures = 0;

  const std::filesystem::path base(AYTHER_RNF3_FIXTURE_DIR);
  const std::string catalog_toml =
      read_text(base / "pack" / "audio" / "catalog.toml");
  const std::vector<uint8_t> scores_bin =
      read_bin(base / "pack" / "audio" / "scores.bin");

  char err_code[128]{};
  char err_msg[512]{};
  AytherAudioPack *pack = ayther_audio_pack_open(
      catalog_toml.c_str(), false, scores_bin.data(), scores_bin.size(), "en",
      err_code, sizeof(err_code), err_msg, sizeof(err_msg));
  check(pack != nullptr, "open RNF-3 pack via FFI", failures);
  if (pack == nullptr) {
    return 1;
  }

  // T-1.18: build C++ catalog from FFI and query pieces by lane.
  const Catalog cat = Catalog::from_ffi(pack);
  check(cat.content_identity() == "rnf3-max-fixture",
        "catalog content identity matches", failures);
  check(cat.effects_limit() == 32, "catalog effects limit is 32", failures);

  const auto main_pieces = cat.pieces_in_lane(LaneKind::main_music);
  check(main_pieces.size() == 1, "1 piece in main_music lane", failures);
  check(cat.pieces_in_lane(LaneKind::effects).empty(),
        "0 pieces in effects lane", failures);

  const CatalogPiece *piece = cat.find_piece("piece_rnf3_max");
  check(piece != nullptr && piece->parts.size() == 32,
        "piece_rnf3_max found with 32 parts", failures);

  const CatalogScore *score0 = cat.find_score("score_0");
  check(score0 != nullptr && score0->notes.size() == 65536 &&
            score0->segments.size() == 256 && score0->traversals.size() == 256,
        "score_0 loaded with 65536 notes, 256 segments, 256 traversals",
        failures);

  // T-1.19 (T-FMT-9): export catalog and reload to verify round-trip equality.
  const std::string exported = Catalog::export_catalog_toml(pack);
  check(!exported.empty(), "exported catalog TOML is non-empty", failures);

  AytherAudioPack *reloaded_pack = ayther_audio_pack_open(
      exported.c_str(), false, scores_bin.data(), scores_bin.size(), "en",
      err_code, sizeof(err_code), err_msg, sizeof(err_msg));
  check(reloaded_pack != nullptr, "reopen exported catalog via FFI", failures);
  if (reloaded_pack != nullptr) {
    const Catalog reloaded_cat = Catalog::from_ffi(reloaded_pack);
    check(reloaded_cat.content_identity() == cat.content_identity(),
          "T-FMT-9 content_identity identical", failures);
    check(reloaded_cat.effects_limit() == cat.effects_limit(),
          "T-FMT-9 effects_limit identical", failures);
    check(reloaded_cat.pieces().size() == cat.pieces().size(),
          "T-FMT-9 piece count identical", failures);
    check(reloaded_cat.sequences().size() == cat.sequences().size(),
          "T-FMT-9 sequence count identical", failures);
    check(reloaded_cat.scores().size() == cat.scores().size(),
          "T-FMT-9 score count identical", failures);
    ayther_audio_pack_free(reloaded_pack);
  }

  ayther_audio_pack_free(pack);
  return failures == 0 ? 0 : 1;
}
