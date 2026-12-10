#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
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
  int failures = 0;

  const std::filesystem::path fixture_dir(AYTHER_RNF3_FIXTURE_DIR);
  const std::filesystem::path catalog_path =
      fixture_dir / "pack" / "audio" / "catalog.toml";
  const std::filesystem::path scores_path =
      fixture_dir / "pack" / "audio" / "scores.bin";
  const std::filesystem::path take_path = fixture_dir / "take_stream.bin";

  check(std::filesystem::exists(catalog_path),
        "generated catalog.toml exists in build directory", failures);
  check(std::filesystem::exists(scores_path),
        "generated scores.bin exists in build directory", failures);
  check(std::filesystem::exists(take_path),
        "generated take_stream.bin exists in build directory", failures);

  if (failures == 0) {
    check(std::filesystem::file_size(catalog_path) > 0,
          "catalog.toml is non-empty", failures);
    check(std::filesystem::file_size(scores_path) >= 20,
          "scores.bin has at least 20-byte header", failures);
    check(std::filesystem::file_size(take_path) > 8,
          "take_stream.bin is non-empty", failures);

    std::ifstream ifs(scores_path, std::ios::binary);
    char header[8]{};
    ifs.read(header, sizeof(header));
    check(ifs.good(), "read scores.bin header", failures);
    check(header[0] == 'A' && header[1] == 'Y' && header[2] == 'S' &&
              header[3] == 'C',
          "scores.bin starts with AYSC magic", failures);
    const uint16_t major = static_cast<uint16_t>(
        static_cast<uint8_t>(header[4]) |
        (static_cast<uint16_t>(static_cast<uint8_t>(header[5])) << 8));
    check(major == 2, "scores.bin major version is 2", failures);
  }

  return failures == 0 ? 0 : 1;
}
