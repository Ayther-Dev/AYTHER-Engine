// Spec 013 RF-14.2 / T-1.10 (reopened 2026-12-11, spec 015 AL-0.02): the
// session rejects a pack whose audio is of the previous format, with the
// stable code, and keeps the session as it was before the load. Literal cut:
// a pack without audio carries an empty catalog, which the Engine's bake adds
// (PackBuilder::ensure_audio_catalog), and loads.
#include <ayther/ayther_session.h>

#include "../../tools/common/synth_rom.h"
#include "pose_pack_fixture.h"

#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {
int failures = 0;
void check(bool condition, const char *message) {
  if (!condition)
    ++failures;
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

std::vector<std::uint8_t> bytes(const std::string &text) {
  return {text.begin(), text.end()};
}

/// A pack with one graphic and, optionally, one more file.
void bake(ayther::test::PosePackFixture &pack, const char *extra_path,
          const std::string &extra) {
  pack.add_asset("graphics/a.png", ayther::test::solid_png(8, 8, 0x00FF00FFU));
  if (extra_path != nullptr)
    pack.add_asset(extra_path, bytes(extra));
  std::string error;
  check(pack.bake("", error), "the fixture pack bakes");
}
} // namespace

int main() try {
  ayther::test::PosePackFixture plain("audio_legacy_plain");
  bake(plain, nullptr, "");
  ayther::test::PosePackFixture events("audio_legacy_events");
  bake(events, "audio_events.toml", "# previous format\n");
  ayther::test::PosePackFixture major1("audio_legacy_major1");
  bake(major1, "audio/catalog.toml",
       "[format]\nversion_major = 1\nversion_minor = 0\n"
       "fingerprint_contract = \"ayther-fp-v1\"\n"
       "content_identity = \"legacy\"\n");

  const auto rom_path =
      std::filesystem::temp_directory_path() / "ayther_audio_legacy.md";
  {
    ayther::synth::Rom rom("AYTHER AUDIO LEGACY");
    ayther::synth::program_canonical(rom, true);
    if (!rom.save(rom_path))
      return 1;
  }
  ayther::AytherSession::Config config;
  config.core_path = AYTHER_TEST_CORE_PATH;
  config.rom_path = rom_path.string();
  config.enable_audio = false;
  config.derive_core_pack = false;
  config.pack_path = plain.pack_path();
  config.trust_registry = plain.registry_path();
  auto created = ayther::AytherSession::create(config);
  check(static_cast<bool>(created),
        "a pack without audio (empty catalog added by the bake) loads");
  if (!created) {
    std::fprintf(stderr, "  %s\n", created.error.message.c_str());
    return 1;
  }
  std::unique_ptr<ayther::AytherSession> s = std::move(*created);
  check(s->has_pack(), "the pack without audio is active");

  for (ayther::test::PosePackFixture *legacy : {&events, &major1}) {
    // The fixtures sign with the same deterministic test key, so the
    // registry the session was created with vouches for every one.
    const auto rejected = s->set_pack(legacy->pack_path());
    const std::string message = rejected ? "" : rejected.error.message;
    std::printf("  %s -> %s\n", legacy->pack_path().c_str(), message.c_str());
    check(!rejected, "a pack with audio of the previous format is rejected");
    check(message.find("PACK_LEGACY_FORMAT_UNSUPPORTED") != std::string::npos,
          "the rejection carries the stable code");
    check(s->has_pack(), "the session keeps the pack it had (RF-14.2)");
  }

  std::printf("%s\n", failures == 0 ? "OK" : "FAILED");
  return failures == 0 ? 0 : 1;
} catch (const std::exception &e) {
  std::fprintf(stderr, "exception: %s\n", e.what());
  return 1;
}
