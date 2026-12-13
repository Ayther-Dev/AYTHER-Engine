#include "bench_lib.hpp"
#include "session/recorded_observation.h"

#include <ayther/ayther_core_ffi.h>
#include <ayther/ayther_identity_contract.h>
#include <ayther/ayther_recording.h>
#include <ayther/ayther_session.h>
#include <ayther/engine/native_emulation.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace ayther::tools::recognition_bench;

bool read_binary_file(const std::string &path, std::vector<std::uint8_t> &out,
                      std::string &error) {
  std::ifstream in(path, std::ios::binary);
  if (!in.good()) {
    error = "Failed to open file: " + path;
    return false;
  }
  out.assign(std::istreambuf_iterator<char>(in),
             std::istreambuf_iterator<char>());
  return true;
}

std::string detect_cpu_name() {
#ifdef _WIN32
  HKEY key = nullptr;
  if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                    "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0,
                    KEY_READ, &key) == ERROR_SUCCESS) {
    char buf[256]{};
    DWORD size = sizeof(buf);
    DWORD type = 0;
    if (RegQueryValueExA(key, "ProcessorNameString", nullptr, &type,
                         reinterpret_cast<LPBYTE>(buf),
                         &size) == ERROR_SUCCESS) {
      RegCloseKey(key);
      std::string s(buf);
      while (!s.empty() && s.back() == ' ') {
        s.pop_back();
      }
      return s;
    }
    RegCloseKey(key);
  }
#endif
  return "Unknown CPU";
}

std::string detect_ram_gb() {
#ifdef _WIN32
  MEMORYSTATUSEX ms{};
  ms.dwLength = sizeof(ms);
  if (GlobalMemoryStatusEx(&ms)) {
    const double gb =
        static_cast<double>(ms.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0);
    std::ostringstream os;
    os.precision(1);
    os << std::fixed << gb << " GiB";
    return os.str();
  }
#endif
  return "Unknown RAM";
}

std::string detect_os_name() {
#ifdef _WIN32
  return "Windows x64";
#else
  return "Linux x64";
#endif
}

// Spec 014 (IR-11.08, T-29): the result of comparing a replay with a
// recorded .ayob, frame by frame.
struct CompareTally {
  const ayther::session::RecordedObservationFile *expected = nullptr;
  std::uint64_t frames_compared = 0;
  std::uint64_t observation_frames = 0;
  std::uint64_t recognition_frames = 0;
  std::uint64_t missing_frames = 0; // replayed frames with no recording
  std::vector<std::string> first_diffs;

  [[nodiscard]] bool clean() const {
    return observation_frames == 0 && recognition_frames == 0 &&
           missing_frames == 0 && expected != nullptr &&
           frames_compared == expected->frames.size();
  }
};

void compare_frame(CompareTally &tally, std::uint32_t frame_idx,
                   const ayther::session::RecordedFrameObservation &actual) {
  constexpr std::size_t kMaxListed = 20;
  if (frame_idx >= tally.expected->frames.size()) {
    ++tally.missing_frames;
    return;
  }
  ++tally.frames_compared;
  const auto cmp = ayther::session::compare_recorded_frame(
      tally.expected->frames[frame_idx], actual);
  if (!cmp.observation.empty()) {
    ++tally.observation_frames;
  }
  if (!cmp.recognition.empty()) {
    ++tally.recognition_frames;
  }
  for (const auto *list : {&cmp.observation, &cmp.recognition}) {
    for (const std::string &d : *list) {
      if (tally.first_diffs.size() < kMaxListed) {
        tally.first_diffs.push_back(
            "[frame " + std::to_string(frame_idx) + "] " +
            (list == &cmp.observation ? "observation " : "") + d);
      }
    }
  }
}

std::vector<double>
run_take_once(const std::vector<std::uint8_t> &rom_bytes,
              const ayther::AytherRecording &rec, const std::string &pack_path,
              const std::string &trust_registry,
              const std::string &record_obs_path, bool has_diagnose_set,
              std::uint64_t diagnose_set_id, CompareTally *compare,
              std::uint32_t &out_identity_version, std::string &error) {
  using Bytes = std::vector<std::uint8_t>;
  auto put = [](Bytes &out, std::uint64_t value, unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
      out.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
    }
  };
  auto field = [&](Bytes &out, std::uint32_t tag, std::uint32_t encoding,
                   std::span<const std::uint8_t> data) {
    put(out, tag, 4);
    put(out, encoding, 4);
    put(out, data.size(), 8);
    out.insert(out.end(), data.begin(), data.end());
  };
  auto scalar = [&](Bytes &out, std::uint32_t tag, std::uint32_t encoding,
                    std::uint32_t value) {
    Bytes data;
    put(data, value, 4);
    field(out, tag, encoding, data);
  };

  std::vector<ayther::engine::NativeBackendInfo> backends;
  if (ayther::engine::NativeEmulation::backends(backends).code != 0) {
    error = "Failed to enumerate Tessera native backends";
    return {};
  }
  const ayther::engine::NativeBackendInfo *md_backend = nullptr;
  for (const auto &b : backends) {
    if (b.id == "megadrive") {
      md_backend = &b;
      break;
    }
  }
  if (!md_backend) {
    error = "Tessera megadrive backend is not available";
    return {};
  }

  ayther::engine::NativeConfig native_cfg;
  native_cfg.backend_id = md_backend->id;
  native_cfg.content = rom_bytes;
  native_cfg.initial_persistent_memory.assign(65536, 0);
  native_cfg.system_override = 1; // TESSERA_SYSTEM_MEGA_DRIVE
  scalar(native_cfg.config, 1, 1, 1U);
  field(native_cfg.config, 2, 6,
        Bytes(native_cfg.backend_id.begin(), native_cfg.backend_id.end()));
  field(native_cfg.config, 3, 5, md_backend->build_id);
  scalar(native_cfg.config, 4, 1, 1U);
  scalar(native_cfg.config, 5, 1, 48000);
  Bytes controls_blob;
  put(controls_blob, 24, 8);
  for (unsigned i = 0; i < 24; ++i) {
    Bytes entry;
    scalar(entry, 1, 1, i / 12);
    scalar(entry, 2, 1, i % 12);
    scalar(entry, 3, 1, 1);
    scalar(entry, 4, 2, 0);
    scalar(entry, 5, 2, 1);
    put(controls_blob, entry.size(), 8);
    controls_blob.insert(controls_blob.end(), entry.begin(), entry.end());
  }
  field(native_cfg.config, 6, 8, controls_blob);
  std::array<char, 65> digest{};
  if (!ayther_sha256_hex(native_cfg.initial_persistent_memory.data(),
                         native_cfg.initial_persistent_memory.size(),
                         digest.data())) {
    error = "Failed to hash initial persistent memory";
    return {};
  }
  auto nibble = [](char c) -> std::uint8_t {
    if (c >= '0' && c <= '9')
      return static_cast<std::uint8_t>(c - '0');
    if (c >= 'a' && c <= 'f')
      return static_cast<std::uint8_t>(c - 'a' + 10);
    return static_cast<std::uint8_t>(c - 'A' + 10);
  };
  Bytes sram_hash(32);
  for (std::size_t i = 0; i < sram_hash.size(); ++i) {
    sram_hash[i] = static_cast<std::uint8_t>((nibble(digest[i * 2]) << 4) |
                                             nibble(digest[i * 2 + 1]));
  }
  field(native_cfg.config, 7, 5, sram_hash);

  ayther::AytherSession::Config config;
  config.provider = ayther::EmulationProvider::tessera_native;
  config.pack_path = pack_path;
  config.trust_registry = trust_registry;
  config.enable_audio = false;
  config.derive_core_pack = false;
  config.native_config = std::move(native_cfg);

  ayther::engine::NativeResult result;
  auto created = ayther::AytherSession::create(config, result);
  if (!created) {
    error = "Failed to create Tessera session (code " +
            std::to_string(result.code) + ")";
    return {};
  }
  auto &session = *created;

  if (const auto pack_view = session->pack(); pack_view.is_valid()) {
    out_identity_version = AYTHER_IDENTITY_CONTRACT;
  }

  if (!rec.initial_state.empty()) {
    auto res = session->unserialize(rec.initial_state);
    if (!res) {
      std::ostringstream hex_id;
      for (std::uint8_t b : md_backend->build_id) {
        char buf[3];
        std::snprintf(buf, sizeof(buf), "%02x", b);
        hex_id << buf;
      }
      error = "Failed to unserialize initial take state (emulator_id=" +
              rec.emulator_id + ", emulator_version=" + rec.emulator_version +
              ", backend_build_id=" + hex_id.str() + "): " + res.error.message;
      return {};
    }
  }

  ayther::session::RecordedObservationFile recorded_file;
  const bool should_record = !record_obs_path.empty();
  if (should_record) {
    recorded_file.frames.reserve(rec.inputs.size());
  }

  session->clear_recognition_timer_samples();
  session->set_recognition_timer_enabled(true);
  std::uint32_t frame_idx = 0;
  // Spec 014 (IR-8.01): what the timed path recognized, so that a measure
  // of the v2 path cannot pass with a pack that recognizes nothing. Read
  // outside the timed region.
  std::uint64_t frames_with_elements = 0;
  std::uint64_t element_frames = 0;
  for (const std::uint16_t input : rec.inputs) {
    session->set_input(0, input);
    (void)session->step();
    {
      const auto ids = session->recognized_element_ids();
      frames_with_elements += ids.empty() ? 0U : 1U;
      element_frames += ids.size();
    }
    if (should_record || compare != nullptr) {
      ayther::session::RecordedFrameObservation obs;
      session->capture_recorded_observation(frame_idx, obs);
      if (compare != nullptr) {
        compare_frame(*compare, frame_idx, obs);
      }
      if (should_record) {
        recorded_file.frames.push_back(std::move(obs));
      }
    }
    if (has_diagnose_set) {
      const std::string diag = session->diagnose_plane_set_v1(diagnose_set_id);
      if (!diag.empty()) {
        std::printf("[frame %u] %s\n", frame_idx, diag.c_str());
      }
    }
    ++frame_idx;
  }
  if (should_record) {
    const auto wres = ayther::session::write_recorded_observations(
        record_obs_path, recorded_file);
    if (!wres.ok) {
      error = "Failed to write recorded observations: " + wres.error;
      return {};
    }
  }
  std::printf(
      "Recognition: pack identity contract %u, %llu v2 frames, "
      "%llu frames with recognized elements, %llu element-frames\n",
      session->recognition_identity_contract(),
      static_cast<unsigned long long>(session->recognition_v2_frame_count()),
      static_cast<unsigned long long>(frames_with_elements),
      static_cast<unsigned long long>(element_frames));
  return session->recognition_timer_samples_ms();
}

} // namespace

int main(int argc, char **argv) {
  const ParseResult parsed = parse_bench_args(argc, argv);
  if (parsed.outcome == ParseOutcome::Help) {
    std::printf("%s", parsed.message.c_str());
    return 0;
  }
  if (parsed.outcome == ParseOutcome::UsageError) {
    std::fprintf(stderr, "Error: %s\n\n%s", parsed.message.c_str(),
                 usage_text().c_str());
    return 2;
  }

  const PowerEnvironment power = query_power_environment();
  const PowerCheckResult power_check = validate_power_environment(power);
  if (!power_check.ok) {
    std::fprintf(stderr, "%s\n", power_check.reason.c_str());
    return 1;
  }

  std::vector<std::uint8_t> rom_bytes;
  std::string io_error;
  if (!read_binary_file(parsed.args.rom_path, rom_bytes, io_error)) {
    std::fprintf(stderr, "%s\n", io_error.c_str());
    return 1;
  }

  const auto rec = ayther::AytherRecording::load(parsed.args.take_path);
  if (!rec) {
    std::fprintf(stderr, "Failed to load take: %s\n",
                 parsed.args.take_path.c_str());
    return 1;
  }

  // IR-11.08 (T-29): the recording to compare the first run against.
  ayther::session::RecordedObservationFile compare_file;
  CompareTally compare_tally;
  if (!parsed.args.compare_obs_path.empty()) {
    const auto rres = ayther::session::read_recorded_observations(
        parsed.args.compare_obs_path, compare_file);
    if (!rres.ok) {
      std::fprintf(stderr, "Failed to read %s: %s\n",
                   parsed.args.compare_obs_path.c_str(), rres.error.c_str());
      return 1;
    }
    compare_tally.expected = &compare_file;
  }

  std::vector<RunStats> runs;
  runs.reserve(static_cast<std::size_t>(parsed.args.runs));
  std::uint32_t identity_version = 1;
  for (int i = 0; i < parsed.args.runs; ++i) {
    std::string run_error;
    const std::string rec_path =
        (i == 0) ? parsed.args.record_obs_path : std::string{};
    const bool diag_this = (i == 0) && parsed.args.has_diagnose_set;
    const auto samples = run_take_once(
        rom_bytes, *rec, parsed.args.pack_path, parsed.args.trust_registry,
        rec_path, diag_this, parsed.args.diagnose_set_id,
        (i == 0 && compare_tally.expected != nullptr) ? &compare_tally
                                                      : nullptr,
        identity_version, run_error);
    if (!run_error.empty()) {
      std::fprintf(stderr, "Run %d failed: %s\n", i + 1, run_error.c_str());
      return 1;
    }
    runs.push_back(compute_run_stats(samples));
  }

  BenchReportMetadata meta;
  meta.cpu = detect_cpu_name();
  meta.ram = detect_ram_gb();
  meta.os = detect_os_name();
  meta.power_plan = power.plan_name.empty()
                        ? std::string(power_plan_label(power.plan))
                        : power.plan_name;
#ifdef AYTHER_BENCH_GIT_COMMIT
  meta.commit = AYTHER_BENCH_GIT_COMMIT;
#else
  meta.commit = "unknown";
#endif
#ifdef AYTHER_BENCH_PRESET
  meta.preset = AYTHER_BENCH_PRESET;
#else
  meta.preset = "windows-native";
#endif
#ifdef AYTHER_BENCH_TESSERA_LOCK
  meta.tessera_lock = AYTHER_BENCH_TESSERA_LOCK;
#else
  meta.tessera_lock = "dependencies/tessera.lock.json";
#endif
  meta.pack = parsed.args.pack_path;
  meta.identity_version = identity_version;

  const std::string report = format_bench_report(meta, runs);
  if (parsed.args.out_path.empty()) {
    std::printf("%s", report.c_str());
  } else {
    std::ofstream out(parsed.args.out_path, std::ios::binary | std::ios::trunc);
    if (!out.good()) {
      std::fprintf(stderr, "Failed to write report to: %s\n",
                   parsed.args.out_path.c_str());
      return 1;
    }
    out.write(report.data(), static_cast<std::streamsize>(report.size()));
  }
  if (compare_tally.expected != nullptr) {
    std::printf(
        "Non-regression (T-29, R-18) against %s: %llu of %llu recorded frames "
        "compared, %llu replayed frames beyond the recording; %llu frames with "
        "observation differences, %llu frames with recognition differences: "
        "%s\n",
        parsed.args.compare_obs_path.c_str(),
        static_cast<unsigned long long>(compare_tally.frames_compared),
        static_cast<unsigned long long>(compare_file.frames.size()),
        static_cast<unsigned long long>(compare_tally.missing_frames),
        static_cast<unsigned long long>(compare_tally.observation_frames),
        static_cast<unsigned long long>(compare_tally.recognition_frames),
        compare_tally.clean() ? "EQUAL" : "DIFFERENT");
    for (const std::string &d : compare_tally.first_diffs) {
      std::printf("  %s\n", d.c_str());
    }
    if (!compare_tally.clean()) {
      return 3;
    }
  }
  return 0;
}
