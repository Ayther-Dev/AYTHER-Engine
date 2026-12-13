#include "bench_lib.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// powrprof.h needs the types from windows.h: keep it in its own block.
#include <powrprof.h>
#endif

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace ayther::tools::recognition_bench {

std::string usage_text() {
  return "Usage: recognition_bench --rom <path> --take <path> --pack <path> "
         "[--trust-registry <path>] [--runs <n>] [--out <path>]\n"
         "\n"
         "Options:\n"
         "  --rom <path>             Path to the Mega Drive ROM\n"
         "  --take <path>            Path to the recorded .arp/.ayr take\n"
         "  --pack <path>            Path to the .ay HD pack\n"
         "  --trust-registry <path>  Optional TOML trust registry for signed "
         "packs\n"
         "  --runs <n>               Number of replay runs (default: 5)\n"
         "  --record-obs <path>      Record the observations and recognition "
         "of\n"
         "                           the first run (.ayob)\n"
         "  --compare-obs <path>     Non-regression (T-29): compare the first "
         "run,\n"
         "                           frame by frame, with a recorded .ayob: "
         "the\n"
         "                           observation bytes and the recognition "
         "(R-18).\n"
         "                           Any difference exits with code 3\n"
         "  --diagnose-set <id>      Print the v1 diagnosis of a plane set per "
         "frame\n"
         "  --out <path>             Output Markdown report path (default: "
         "stdout)\n"
         "  -h, --help               Show this help message\n";
}

ParseResult parse_bench_args(int argc, const char *const *argv) {
  ParseResult result;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i] ? argv[i] : "";
    if (arg == "-h" || arg == "--help") {
      result.outcome = ParseOutcome::Help;
      result.message = usage_text();
      return result;
    }
    auto next_value = [&](const char *flag) -> const char * {
      if (i + 1 >= argc || argv[i + 1] == nullptr) {
        result.outcome = ParseOutcome::UsageError;
        result.message = std::string("Missing value for ") + flag;
        return nullptr;
      }
      return argv[++i];
    };
    if (arg == "--rom") {
      const char *val = next_value("--rom");
      if (!val) {
        return result;
      }
      result.args.rom_path = val;
    } else if (arg == "--take") {
      const char *val = next_value("--take");
      if (!val) {
        return result;
      }
      result.args.take_path = val;
    } else if (arg == "--pack") {
      const char *val = next_value("--pack");
      if (!val) {
        return result;
      }
      result.args.pack_path = val;
    } else if (arg == "--trust-registry") {
      const char *val = next_value("--trust-registry");
      if (!val) {
        return result;
      }
      result.args.trust_registry = val;
    } else if (arg == "--record-obs") {
      const char *val = next_value("--record-obs");
      if (!val) {
        return result;
      }
      result.args.record_obs_path = val;
    } else if (arg == "--compare-obs") {
      const char *val = next_value("--compare-obs");
      if (!val) {
        return result;
      }
      result.args.compare_obs_path = val;
    } else if (arg == "--diagnose-set") {
      const char *val = next_value("--diagnose-set");
      if (!val) {
        return result;
      }
      try {
        result.args.diagnose_set_id = std::stoull(val, nullptr, 0);
        result.args.has_diagnose_set = true;
      } catch (...) {
        result.outcome = ParseOutcome::UsageError;
        result.message = "--diagnose-set must be an integer or 0x hex id";
        return result;
      }
    } else if (arg == "--out") {
      const char *val = next_value("--out");
      if (!val) {
        return result;
      }
      result.args.out_path = val;
    } else if (arg == "--runs") {
      const char *val = next_value("--runs");
      if (!val) {
        return result;
      }
      try {
        std::size_t parsed_len = 0;
        const int runs = std::stoi(val, &parsed_len);
        if (parsed_len != std::char_traits<char>::length(val) || runs < 1) {
          result.outcome = ParseOutcome::UsageError;
          result.message = "--runs must be a positive integer";
          return result;
        }
        result.args.runs = runs;
      } catch (...) {
        result.outcome = ParseOutcome::UsageError;
        result.message = "--runs must be a positive integer";
        return result;
      }
    } else {
      result.outcome = ParseOutcome::UsageError;
      result.message = std::string("Unknown argument: ") + std::string(arg);
      return result;
    }
  }

  if (result.args.rom_path.empty() || result.args.take_path.empty() ||
      result.args.pack_path.empty()) {
    result.outcome = ParseOutcome::UsageError;
    result.message = "--rom, --take, and --pack are required";
    return result;
  }

  if (!result.args.compare_obs_path.empty() &&
      result.args.compare_obs_path == result.args.record_obs_path) {
    result.outcome = ParseOutcome::UsageError;
    result.message = "--compare-obs and --record-obs must be different files";
    return result;
  }

  result.outcome = ParseOutcome::Ok;
  return result;
}

double compute_percentile(std::vector<double> samples, double p) {
  if (samples.empty()) {
    return 0.0;
  }
  std::sort(samples.begin(), samples.end());
  if (p <= 0.0) {
    return samples.front();
  }
  if (p >= 1.0) {
    return samples.back();
  }
  const double pos = p * static_cast<double>(samples.size() - 1);
  const auto lo = static_cast<std::size_t>(std::floor(pos));
  const auto hi = static_cast<std::size_t>(std::ceil(pos));
  const double frac = pos - static_cast<double>(lo);
  return samples[lo] + (samples[hi] - samples[lo]) * frac;
}

RunStats compute_run_stats(std::span<const double> samples_ms) {
  RunStats stats;
  stats.sample_count = samples_ms.size();
  if (samples_ms.empty()) {
    return stats;
  }
  std::vector<double> sorted(samples_ms.begin(), samples_ms.end());
  std::sort(sorted.begin(), sorted.end());
  stats.p50_ms = compute_percentile(sorted, 0.50);
  stats.p95_ms = compute_percentile(sorted, 0.95);
  stats.p99_ms = compute_percentile(sorted, 0.99);
  stats.max_ms = sorted.back();
  return stats;
}

double compute_median_p95(std::span<const RunStats> runs) {
  if (runs.empty()) {
    return 0.0;
  }
  std::vector<double> p95s;
  p95s.reserve(runs.size());
  for (const auto &run : runs) {
    p95s.push_back(run.p95_ms);
  }
  return compute_percentile(std::move(p95s), 0.50);
}

std::string_view power_plan_label(PowerPlan plan) noexcept {
  switch (plan) {
  case PowerPlan::BestPerformance:
    return "Mejor rendimiento";
  case PowerPlan::Balanced:
    return "Equilibrado";
  case PowerPlan::BestPowerEfficiency:
    return "Mejor eficiencia energetica";
  case PowerPlan::Unknown:
    return "Desconocido";
  }
  return "Desconocido";
}

PowerCheckResult validate_power_environment(const PowerEnvironment &env) {
  if (!env.on_ac_power) {
    return {false,
            "Measurement rejected: device is on battery; connect AC power."};
  }
  if (env.plan != PowerPlan::BestPerformance) {
    const std::string_view label = env.plan_name.empty()
                                       ? power_plan_label(env.plan)
                                       : std::string_view(env.plan_name);
    return {false, std::string("Measurement rejected: power plan must be "
                               "'Mejor rendimiento', got '") +
                       std::string(label) + "'."};
  }
  return {true, "Power environment OK (AC power, Mejor rendimiento)."};
}

PowerEnvironment query_power_environment() {
  PowerEnvironment env;
#ifdef _WIN32
  SYSTEM_POWER_STATUS sps{};
  if (GetSystemPowerStatus(&sps)) {
    env.on_ac_power = (sps.ACLineStatus == 1);
  }

  // Windows 11 power mode overlay GUIDs:
  // Best Performance: {DED574B5-45A0-4F42-8737-46345C09C238}
  // Better Performance / Balanced: {00000000-0000-0000-0000-000000000000}
  // Best Power Efficiency: {961CC777-2547-4F9D-8174-7D86181B8A7A}
  static constexpr GUID kOverlayBestPerformance = {
      0xDED574B5,
      0x45A0,
      0x4F42,
      {0x87, 0x37, 0x46, 0x34, 0x5C, 0x09, 0xC2, 0x38}};
  static constexpr GUID kOverlayBestEfficiency = {
      0x961CC777,
      0x2547,
      0x4F9D,
      {0x81, 0x74, 0x7D, 0x86, 0x18, 0x1B, 0x8A, 0x7A}};

  GUID *active_scheme = nullptr;
  if (PowerGetActiveScheme(nullptr, &active_scheme) == ERROR_SUCCESS &&
      active_scheme != nullptr) {
    if (IsEqualGUID(*active_scheme, GUID_MIN_POWER_SAVINGS)) {
      env.plan = PowerPlan::BestPerformance;
      env.plan_name = "Mejor rendimiento (Alto rendimiento)";
    } else if (IsEqualGUID(*active_scheme, GUID_MAX_POWER_SAVINGS)) {
      env.plan = PowerPlan::BestPowerEfficiency;
      env.plan_name = "Mejor eficiencia energetica (Economizador)";
    } else {
      env.plan = PowerPlan::Balanced;
      env.plan_name = "Equilibrado";
    }
    LocalFree(active_scheme);
  }

  // Check Windows 10/11 effective power overlay if available in powrprof.
  using GetOverlayFn = DWORD(WINAPI *)(GUID *);
  if (HMODULE mod = GetModuleHandleW(L"powrprof.dll")) {
    auto fn = reinterpret_cast<GetOverlayFn>(
        GetProcAddress(mod, "PowerGetEffectiveOverlayPolicy"));
    if (fn) {
      GUID overlay{};
      if (fn(&overlay) == ERROR_SUCCESS) {
        if (IsEqualGUID(overlay, kOverlayBestPerformance)) {
          env.plan = PowerPlan::BestPerformance;
          env.plan_name = "Mejor rendimiento";
        } else if (IsEqualGUID(overlay, kOverlayBestEfficiency)) {
          env.plan = PowerPlan::BestPowerEfficiency;
          env.plan_name = "Mejor eficiencia energetica";
        }
      }
    }
  }
#endif
  return env;
}

std::string format_bench_report(const BenchReportMetadata &meta,
                                std::span<const RunStats> runs) {
  std::ostringstream out;
  out << std::fixed << std::setprecision(4);
  out << "# Informe de rendimiento de reconocimiento\n\n";
  out << "## Entorno y configuracion\n\n";
  out << "| Campo | Valor |\n";
  out << "| --- | --- |\n";
  out << "| Equipo (CPU) | " << meta.cpu << " |\n";
  out << "| Equipo (RAM) | " << meta.ram << " |\n";
  out << "| Sistema operativo | " << meta.os << " |\n";
  out << "| Plan de energia | " << meta.power_plan << " |\n";
  out << "| Commit | `" << meta.commit << "` |\n";
  out << "| Preset | `" << meta.preset << "` |\n";
  out << "| Lock de Tessera | `" << meta.tessera_lock << "` |\n";
  out << "| Pack | `" << meta.pack << "` |\n";
  out << "| Version de identidad | " << meta.identity_version << " |\n\n";

  out << "## Resumen\n\n";
  out << "- **Ejecuciones:** " << runs.size() << "\n";
  out << "- **Mediana de los p95:** " << compute_median_p95(runs) << " ms\n\n";

  out << "## Detalle por ejecucion\n\n";
  out << "| Ejecucion | Fotogramas | p50 (ms) | p95 (ms) | p99 (ms) | Max (ms) "
         "|\n";
  out << "| --- | --- | --- | --- | --- | --- |\n";
  for (std::size_t i = 0; i < runs.size(); ++i) {
    const auto &r = runs[i];
    out << "| " << (i + 1) << " | " << r.sample_count << " | " << r.p50_ms
        << " | " << r.p95_ms << " | " << r.p99_ms << " | " << r.max_ms
        << " |\n";
  }
  return out.str();
}

} // namespace ayther::tools::recognition_bench
