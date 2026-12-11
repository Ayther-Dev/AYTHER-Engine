// recognition_accept: headless acceptance of the recognition of a corpus take
// (spec 014, RF-19.6, DT-12). Commands in docs/RECOGNITION_ACCEPT.md.

#include "accept_lib.hpp"
#include "native_config.h"
#include "session/recorded_observation.h"

#include <ayther/ayther_recording.h>
#include <ayther/ayther_session.h>
#include <ayther/engine/acceptance.hpp>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

using namespace ayther::tools::recognition_accept;

bool load_recorded(const std::string &path, std::vector<FrameElements> &out,
                   std::string &error) {
  ayther::session::RecordedObservationFile file;
  const auto r = ayther::session::read_recorded_observations(path, file);
  if (!r.ok) {
    error = "cannot read recorded observation '" + path + "': " + r.error;
    return false;
  }
  out.clear();
  out.reserve(file.frames.size());
  for (const auto &frame : file.frames) {
    FrameElements f;
    f.frame = frame.frame_index;
    for (const auto &e : frame.recognition.elements) {
      f.elements.push_back(e.element_id);
    }
    std::ranges::sort(f.elements);
    f.elements.erase(std::unique(f.elements.begin(), f.elements.end()),
                     f.elements.end());
    out.push_back(std::move(f));
  }
  return true;
}

/// Replays the take with Tessera, no window, no audio, and collects the
/// elements recognized in each frame.
bool replay_take(const std::vector<std::uint8_t> &rom,
                 const std::string &rom_path,
                 const ayther::AytherRecording &take,
                 const std::string &pack_path,
                 const std::string &trust_registry,
                 std::vector<FrameElements> &out, std::string &error) {
  auto native = ayther::parity::megadrive_native_config(
      rom, std::vector<std::uint8_t>(65536, 0), rom_path);
  if (!native) {
    error = "the installed Tessera has no backend for this ROM";
    return false;
  }
  ayther::AytherSession::Config config;
  config.provider = ayther::EmulationProvider::tessera_native;
  config.pack_path = pack_path;
  config.trust_registry = trust_registry;
  config.enable_audio = false;
  config.derive_core_pack = false;
  config.native_config = std::move(*native);
  ayther::engine::NativeResult result;
  auto session = ayther::AytherSession::create(config, result);
  if (!session) {
    error = "cannot open a Tessera session with pack '" + pack_path +
            "' (code " + std::to_string(result.code) + ")";
    return false;
  }
  if (!take.initial_state.empty()) {
    if (auto res = (*session)->unserialize(take.initial_state); !res) {
      error =
          "cannot restore the initial state of the take: " + res.error.message;
      return false;
    }
  }
  out.clear();
  out.reserve(take.inputs.size());
  std::uint32_t frame = 0;
  for (const std::uint16_t input : take.inputs) {
    (*session)->set_input(0, input);
    (void)(*session)->step();
    out.push_back(FrameElements{frame++, (*session)->recognized_element_ids()});
  }
  return true;
}

} // namespace

int main(int argc, char **argv) {
  const ParseResult parsed = parse_accept_args(argc, argv);
  if (parsed.outcome == ParseOutcome::Help) {
    std::printf("%s", parsed.message.c_str());
    return kExitPassed;
  }
  if (parsed.outcome == ParseOutcome::UsageError) {
    std::fprintf(stderr, "Error: %s\n\n%s", parsed.message.c_str(),
                 usage_text().c_str());
    return kExitUsage;
  }
  const AcceptArgs &args = parsed.args;

  const auto reference =
      ayther::engine::read_acceptance_reference(args.reference_path);
  if (!reference) {
    std::fprintf(stderr, "Error: %s\n", reference.error.message.c_str());
    return kExitInput;
  }

  std::vector<FrameElements> frames;
  std::vector<FrameElements> v1_frames;
  std::string error;
  if (!args.obs_path.empty()) {
    if (!load_recorded(args.obs_path, frames, error) ||
        (!args.v1_obs_path.empty() &&
         !load_recorded(args.v1_obs_path, v1_frames, error))) {
      std::fprintf(stderr, "Error: %s\n", error.c_str());
      return kExitInput;
    }
  } else {
    std::ifstream in(args.rom_path, std::ios::binary);
    if (!in.good()) {
      std::fprintf(stderr, "Error: cannot read ROM '%s'\n",
                   args.rom_path.c_str());
      return kExitInput;
    }
    const std::vector<std::uint8_t> rom{std::istreambuf_iterator<char>(in),
                                        std::istreambuf_iterator<char>()};
    const auto take = ayther::AytherRecording::load(args.take_path);
    if (!take) {
      std::fprintf(stderr, "Error: cannot read take '%s'\n",
                   args.take_path.c_str());
      return kExitInput;
    }
    if (!replay_take(rom, args.rom_path, *take, args.pack_path,
                     args.trust_registry, frames, error) ||
        (!args.v1_pack_path.empty() &&
         !replay_take(rom, args.rom_path, *take, args.v1_pack_path,
                      args.trust_registry, v1_frames, error))) {
      std::fprintf(stderr, "Error: %s\n", error.c_str());
      return kExitInput;
    }
  }

  AcceptanceReport report = compare_with_reference(*reference, frames);
  if (!args.v1_obs_path.empty() || !args.v1_pack_path.empty()) {
    add_new_extras_v2_vs_v1(*reference, v1_frames, frames, report);
  }
  const std::string text = format_report(report);
  if (args.out_path.empty()) {
    std::printf("%s", text.c_str());
  } else {
    std::ofstream out(args.out_path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!out.good()) {
      std::fprintf(stderr, "Error: cannot write report '%s'\n",
                   args.out_path.c_str());
      return kExitInput;
    }
  }
  return report.passed() ? kExitPassed : kExitDiscrepancies;
}
