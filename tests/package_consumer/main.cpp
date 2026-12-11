// ---------------------------------------------------------------------------
// The out-of-tree consumer: what a frontend gets when it installs the package.
//
// It has two modes, and the second is the one that matters for a release
// candidate.
//
//   LINK MODE (no arguments). Proves the installed package configures, links,
//   and runs. This is what the per-platform matrix uses on every push.
//
//   RUN MODE (a core and a ROM). Actually drives the product: creates a
//   session, opens a trusted pack, steps frames, and asks the renderer and the
//   audio device whether they are there. It prints a report.
//
// The report deliberately carries NO absolute paths. A release report that
// quotes the producer's build directory cannot be reproduced by the person
// reading it, and it silently proves the artifact was consumed from the source
// tree rather than from an install. Only basenames are printed.
//
// Anything that could not be exercised is printed as "unavailable" with the
// reason. A frontend report that omits the audio device because there was none
// reads, later, exactly like one where audio worked.
// ---------------------------------------------------------------------------
#include <ayther/ayther_components_toml.h>
#include <ayther/ayther_sdk.h>
#include <ayther/ayther_sdk_version.h>
#include <ayther/ayther_session.h>
#include <ayther/engine/acceptance.hpp>
#include <ayther/engine/engine.hpp>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <system_error>
#include <type_traits>

namespace {

/// The last path component. Everything printed goes through this, so the report
/// says "ayther_test_core.dll" and never where it happened to live.
std::string basename_of(const std::string &path) {
  if (path.empty())
    return "(none)";
  return std::filesystem::path(path).filename().string();
}

std::string env_or_empty(const char *name) {
  const char *value = std::getenv(name);
  return value != nullptr ? value : std::string{};
}

void line(const char *key, const std::string &value) {
  std::cout << "  " << key << ": " << value << '\n';
}

} // namespace

int main(int argc, char **argv) {
  static_assert(sizeof(AySessionConfig) > 0);
  static_assert(sizeof(ayther::FrameView) > 0);
  static_assert(std::is_standard_layout_v<ayther::engine::RenderImageView>);
  static_assert(std::is_standard_layout_v<ayther::engine::VulkanContextView>);
  static_assert(
      std::is_same_v<std::underlying_type_t<ayther::engine::RetroPadButton>,
                     std::uint8_t>);
  static_assert(ayther::engine::input_mask(ayther::engine::RetroPadButton::b) ==
                0x0001U);
  static_assert(ayther::engine::input_mask(
                    ayther::engine::RetroPadButton::r3) == 0x8000U);
  static_assert(std::is_trivially_copyable_v<ayther::engine::PackView>);
  static_assert(!std::is_copy_constructible_v<ayther::engine::PackWatcher>);

  auto *const detector_v2 = ayther_audio_stream_v2_new();
  if (detector_v2 == nullptr ||
      ayther_audio_stream_v2_count(detector_v2) != 0U) {
    if (detector_v2 != nullptr) {
      ayther_audio_stream_v2_free(detector_v2);
    }
    std::cerr << "installed audio stream v2 FFI is invalid\n";
    return 1;
  }
  ayther_audio_stream_v2_free(detector_v2);

  const ayther::engine::VulkanContextView empty_context{};
  if (empty_context.is_valid()) {
    std::cerr << "empty VulkanContextView unexpectedly reports valid\n";
    return 1;
  }

  const ayther::engine::PackView empty_pack{};
  const auto linked_core_abi = ayther::engine::core_abi_revision();
  if (empty_pack.is_valid() || !empty_pack.render_tiers().is_legacy() ||
      linked_core_abi == 0U || linked_core_abi != AYTHER_CORE_C_ABI_REVISION) {
    std::cerr << "installed typed pack/core contract is invalid\n";
    return 1;
  }

  const ayther::engine::RenderImageView empty_render_image{};
  if (empty_render_image.is_valid()) {
    std::cerr << "empty RenderImageView unexpectedly reports valid\n";
    return 1;
  }

  const auto engine_version = ayther::engine::version();
  const auto headers_version = ayther::sdk_headers_version();
  if (engine_version.major != headers_version.major ||
      engine_version.minor != headers_version.minor ||
      engine_version.patch != headers_version.patch) {
    std::cerr << "installed Engine version differs from its headers\n";
    return 1;
  }
  const auto engine_capabilities = ayther::engine::probe_capabilities();
  if (engine_capabilities.renderer != ayther::engine::RendererBackend::vulkan ||
      !engine_capabilities.hardware_acceleration ||
      !engine_capabilities.libretro_video ||
      !engine_capabilities.libretro_audio) {
    std::cerr << "installed Engine capability contract is incomplete\n";
    return 1;
  }

  const ayther::engine::CoreInfo serialization_contract{
      .api_version = 1U,
      .library_name = "installed-package",
  };
  if (serialization_contract.serialize().find(
          "\"library_name\":\"installed-package\"") == std::string::npos) {
    std::cerr << "installed Engine CoreInfo serialization is unavailable\n";
    return 1;
  }

  const auto error = ayther::sdk_version_check();
  if (!error.empty()) {
    std::cerr << error << '\n';
    return 1;
  }

  // Identity v2 & quorum API contract for Lab/consumers (IR-1.09).
  {
    const std::uint8_t zero_tile[32]{};
    const std::uint8_t four_tiles[4 * 32]{};
    if (ayther_plane_cell_content_hash_v2(zero_tile) == 0U ||
        ayther_sprite_pattern_hash_v2(four_tiles, sizeof(four_tiles), 2, 2) ==
            0U ||
        !ayther_is_pattern_transparent(zero_tile) ||
        !ayther_is_sprite_transparent(four_tiles, sizeof(four_tiles)) ||
        ayther_count_opaque_pixels(zero_tile, 32) != 0U ||
        ayther_is_nearly_transparent(zero_tile, 32) ||
        ayther_quorum_required(7, 90) != 7U || !ayther_quorum_met(7, 7, 90)) {
      std::cerr << "installed identity v2 FFI contract failed\n";
      return 1;
    }
  }

  // Identity contract 2 validation codes for the Lab (spec 014, IR-6.12):
  // a contract 2 pack with a quorum threshold of 101 % reaches the installed
  // validation API as pack.identity.quorum_out_of_range, a blocking error,
  // with its user-facing text in English and Spanish.
  {
    const auto pack_path = std::filesystem::temp_directory_path() /
                           "ayther_consumer_identity_v2.ay";
    const std::string manifest =
        "[pack]\nname = \"Consumer\"\nversion = \"1.0.0\"\n"
        "ayther_min = \"0.1.0\"\nschema = 2\n\n[identity]\ncontract = 2\n";
    const std::string sets =
        "[[set]]\nid = \"0x10\"\nplane = 0\nasset = \"a.png\"\n"
        "tiles = \"0x1111:0,0:2:0\"\nquorum = true\nquorum_pct = 101\n";
    AytherPackBuilder *builder = ayther_pack_builder_new();
    char build_error[256] = "";
    const bool built =
        builder != nullptr &&
        ayther_pack_builder_add_bytes(
            builder, "manifest.toml",
            reinterpret_cast<const std::uint8_t *>(manifest.data()),
            manifest.size()) &&
        ayther_pack_builder_add_bytes(
            builder, "plane_sets.toml",
            reinterpret_cast<const std::uint8_t *>(sets.data()), sets.size()) &&
        ayther_pack_builder_finish(builder, false, pack_path.string().c_str(),
                                   build_error, sizeof(build_error));
    ayther_pack_builder_free(builder);
    if (!built) {
      std::cerr << "installed pack builder failed: " << build_error << '\n';
      return 1;
    }
    const auto report = ayther::engine::validate_pack(pack_path);
    std::error_code removed;
    std::filesystem::remove(pack_path, removed);
    bool found = false;
    if (report) {
      for (const auto &finding : report->findings)
        found = found || (finding.code == "pack.identity.quorum_out_of_range" &&
                          finding.is_error());
    }
    const char *en =
        ayther_pack_code_message("pack.identity.quorum_out_of_range", "en");
    const char *es =
        ayther_pack_code_message("pack.identity.quorum_out_of_range", "es");
    if (!report || !found || !report->has_errors() || en == nullptr ||
        es == nullptr || std::string(en) == es) {
      std::cerr << "installed identity v2 validation contract failed\n";
      return 1;
    }
    std::cout << "  identity v2 validation: pack.identity.quorum_out_of_range "
                 "(blocking, en/es)\n";
  }

  // Acceptance reference for the Lab (spec 014, IR-7.04): write, read back,
  // edit and write again through the installed API.
  {
    namespace eng = ayther::engine;
    const auto path = std::filesystem::temp_directory_path() /
                      "ayther_consumer_acceptance.toml";
    eng::AcceptanceReference reference;
    reference.take_id = "consumer";
    reference.take = "Consumer take";
    reference.elements.push_back({0x0E0911, "Explosion 11", {{24700, 24745}}});
    reference.doubtful.push_back({24700, 24700, "edge"});
    reference.accepted.push_back({0x0E0911, 24701, 24701,
                                  eng::AcceptanceDiscrepancyKind::missing,
                                  "frame in the middle of a DMA update"});
    const auto written = eng::write_acceptance_reference(path, reference);
    auto read = eng::read_acceptance_reference(path);
    bool ok = static_cast<bool>(written) && static_cast<bool>(read) &&
              read->take_id == "consumer" && read->elements.size() == 1 &&
              read->elements[0].intervals.size() == 1 &&
              read->accepted.size() == 1 && read->provider == "tessera";
    if (ok) {
      read->elements[0].intervals.push_back({31002, 31002});
      const auto rewritten = eng::write_acceptance_reference(path, *read);
      const auto again = eng::read_acceptance_reference(path);
      ok = static_cast<bool>(rewritten) && static_cast<bool>(again) &&
           again->elements[0].intervals.size() == 2 &&
           again->elements[0].intervals[1].first == 31002;
    }
    std::error_code removed;
    std::filesystem::remove(path, removed);
    if (!ok) {
      std::cerr << "installed acceptance reference round trip failed\n";
      return 1;
    }
    std::cout
        << "  acceptance reference: write, read, edit, write (format 1)\n";
  }

  std::cout << "AYTHER SDK " << ayther::sdk_version().str() << " / Engine "
            << engine_version.major << '.' << engine_version.minor << '.'
            << engine_version.patch << '\n';

  // argv wins over the environment so a human can drive this by hand without
  // exporting anything.
  const std::string core =
      argc > 1 ? argv[1] : env_or_empty("AYTHER_CONSUMER_CORE");
  const std::string rom =
      argc > 2 ? argv[2] : env_or_empty("AYTHER_CONSUMER_ROM");
  const std::string pack =
      argc > 3 ? argv[3] : env_or_empty("AYTHER_CONSUMER_PACK");
  const std::string registry =
      argc > 4 ? argv[4] : env_or_empty("AYTHER_CONSUMER_TRUST_REGISTRY");

  if (core.empty() || rom.empty()) {
    std::cout << "  mode: link only (no core/ROM given)\n";
    return 0;
  }

  std::cout << "\n=== consumer report ===\n";
  line("mode", "run");
  line("core", basename_of(core));
  line("rom", basename_of(rom));
  line("pack", basename_of(pack));
  line("trust registry", basename_of(registry));

  {
    auto probed = ayther::engine::probe_core(core);
    if (!probed) {
      line("core probe", "FAILED: " + probed.error.message);
      std::cout << "=== consumer FAILED ===\n";
      return 1;
    }
    line("core probe",
         probed->info().library_name + " " + probed->info().library_version);
  }

  ayther::AytherSession::Config config;
  config.core_path = core;
  config.rom_path = rom;
  config.pack_path = pack;
  config.trust_registry = registry;
  config.derive_core_pack = false;
  // Asked for on purpose. A machine with no sound card reports the device as
  // unavailable below rather than the run pretending audio was not wanted.
  config.enable_audio = true;

  auto created = ayther::AytherSession::create(config);
  if (!created) {
    line("session", "FAILED to create");
    std::cout << "=== consumer FAILED ===\n";
    return 1;
  }
  auto &session = *created;
  line("session", "created");

  // --- Pack -------------------------------------------------------------
  if (pack.empty()) {
    line("pack status", "not requested");
  } else if (session->has_pack()) {
    const std::string game =
        session->game_id() != nullptr ? session->game_id() : "";
    line("pack status", "open, trusted");
    line("pack game_id", game.empty() ? "(none)" : game);
    line("pack profiles", std::to_string(session->profile_count()));
  } else {
    // A pack that was asked for and did not open is a failure of the thing
    // being demonstrated, not a detail to mention in passing.
    line("pack status", "REQUESTED BUT NOT OPEN");
    std::cout << "=== consumer FAILED ===\n";
    return 1;
  }

  // --- Session + renderer ----------------------------------------------
  constexpr int kFrames = 60;
  uint32_t width = 0;
  uint32_t height = 0;
  bool produced_pixels = false;
  for (int frame = 0; frame < kFrames; ++frame) {
    const ayther::FrameView &view = session->step();
    if (view.fb_pixels != nullptr) {
      produced_pixels = true;
      width = view.fb_width;
      height = view.fb_height;
    }
  }
  line("frames stepped", std::to_string(kFrames));
  line("frame size", std::to_string(width) + "x" + std::to_string(height));
  line("emulator pixels", produced_pixels ? "produced" : "NONE");
  if (!produced_pixels) {
    std::cout << "=== consumer FAILED ===\n";
    return 1;
  }

  // The renderer is part of the installed package whether or not this machine
  // has a GPU to run it on. Saying which of the two happened is the whole
  // point: a report that stayed silent would read like a GPU run.
  line("renderer", "linked from the installed package");
  line("renderer device", "not initialised (no surface in this consumer)");

  // --- Audio ------------------------------------------------------------
  // `audio_audible` is false both when no device opened and when everything
  // is muted, so it is reported as what it is -- a reading, not a verdict on
  // the hardware. Overstating it would be the same omission-as-approval this
  // report exists to avoid.
  line("audio requested", "yes");
  line("audio audible", session->audio_audible() ? "yes" : "no");
  line("audio muted", session->audio_muted() ? "yes" : "no");

  std::cout << "=== consumer OK ===\n";
  return 0;
}
