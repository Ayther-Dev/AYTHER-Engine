#include "bench_lib.hpp"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char *message) {
  if (!condition) {
    ++failures;
  }
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

bool approx(double a, double b, double eps = 1e-6) {
  return std::fabs(a - b) <= eps;
}

} // namespace

int main() {
  using namespace ayther::tools::recognition_bench;

  // IR-0.05: CLI parsing, help, defaults, and usage errors
  {
    const char *argv_help[] = {"recognition_bench", "--help"};
    const auto res = parse_bench_args(2, argv_help);
    check(res.outcome == ParseOutcome::Help &&
              res.message.find("--rom") != std::string::npos &&
              res.message.find("--take") != std::string::npos &&
              res.message.find("--pack") != std::string::npos &&
              res.message.find("--runs") != std::string::npos &&
              res.message.find("--out") != std::string::npos,
          "--help lists all required arguments");
  }
  {
    const char *argv_bad[] = {"recognition_bench", "--bogus"};
    const auto res = parse_bench_args(2, argv_bad);
    check(res.outcome == ParseOutcome::UsageError,
          "unknown argument produces usage error");
  }
  {
    const char *argv_ok[] = {"recognition_bench",
                             "--rom",
                             "r.md",
                             "--take",
                             "t.arp",
                             "--pack",
                             "p.ay"};
    const auto res = parse_bench_args(7, argv_ok);
    check(res.outcome == ParseOutcome::Ok && res.args.runs == 5,
          "valid arguments parse with default runs = 5");
  }

  // IR-11.08 (T-29): --compare-obs parses, and cannot be the recording.
  {
    const char *argv_cmp[] = {"recognition_bench",
                              "--rom",
                              "r.md",
                              "--take",
                              "t.ayr",
                              "--pack",
                              "p.ay",
                              "--compare-obs",
                              "base.ayob"};
    const auto res = parse_bench_args(9, argv_cmp);
    check(res.outcome == ParseOutcome::Ok &&
              res.args.compare_obs_path == "base.ayob",
          "IR-11.08: --compare-obs takes the recorded observation path");
    const char *argv_same[] = {"recognition_bench",
                               "--rom",
                               "r.md",
                               "--take",
                               "t.ayr",
                               "--pack",
                               "p.ay",
                               "--compare-obs",
                               "x.ayob",
                               "--record-obs",
                               "x.ayob"};
    check(parse_bench_args(11, argv_same).outcome == ParseOutcome::UsageError,
          "IR-11.08: comparing with the file being recorded is a usage error");
    const char *argv_help[] = {"recognition_bench", "-h"};
    check(parse_bench_args(2, argv_help).message.find("--compare-obs") !=
              std::string::npos,
          "IR-11.08: --help documents --compare-obs");
  }

  // IR-0.08: p50, p95, p99, max, and median of p95s across 5 runs
  {
    std::vector<double> samples;
    for (int i = 0; i <= 100; ++i) {
      samples.push_back(static_cast<double>(i));
    }
    const RunStats stats = compute_run_stats(samples);
    check(approx(stats.p50_ms, 50.0) && approx(stats.p95_ms, 95.0) &&
              approx(stats.p99_ms, 99.0) && approx(stats.max_ms, 100.0),
          "fixed 0..100 samples yield exact p50=50, p95=95, p99=99, max=100");

    std::vector<RunStats> five_runs(5);
    five_runs[0].p95_ms = 3.2;
    five_runs[1].p95_ms = 2.8;
    five_runs[2].p95_ms = 3.5;
    five_runs[3].p95_ms = 3.0;
    five_runs[4].p95_ms = 3.1;
    check(approx(compute_median_p95(five_runs), 3.1),
          "median of 5 run p95s is exact (3.1)");
  }

  // IR-0.09: power plan and AC power validation
  {
    const PowerEnvironment battery{false, PowerPlan::BestPerformance,
                                   "Mejor rendimiento"};
    check(!validate_power_environment(battery).ok,
          "battery power is rejected even on Best Performance");

    const PowerEnvironment eco{true, PowerPlan::BestPowerEfficiency,
                               "Mejor eficiencia energetica"};
    check(!validate_power_environment(eco).ok,
          "Best Power Efficiency plan is rejected");

    const PowerEnvironment ok{true, PowerPlan::BestPerformance,
                              "Mejor rendimiento"};
    check(validate_power_environment(ok).ok,
          "AC power + Best Performance plan is accepted");
  }

  // IR-0.10: Markdown report contains all plan §2.5 fields
  {
    BenchReportMetadata meta;
    meta.cpu = "AMD Ryzen 9";
    meta.ram = "32.0 GiB";
    meta.os = "Windows x64";
    meta.power_plan = "Mejor rendimiento";
    meta.commit = "e9bef7d";
    meta.preset = "windows-native";
    meta.tessera_lock = "tessera-0.2.0";
    meta.pack = "golden_axe.ay";
    meta.identity_version = 1;

    std::vector<RunStats> runs(5, RunStats{1.1, 2.2, 2.8, 3.4, 1000});
    const std::string md = format_bench_report(meta, runs);
    check(md.find("AMD Ryzen 9") != std::string::npos &&
              md.find("32.0 GiB") != std::string::npos &&
              md.find("Windows x64") != std::string::npos &&
              md.find("Mejor rendimiento") != std::string::npos &&
              md.find("e9bef7d") != std::string::npos &&
              md.find("windows-native") != std::string::npos &&
              md.find("tessera-0.2.0") != std::string::npos &&
              md.find("golden_axe.ay") != std::string::npos &&
              md.find("2.2000") != std::string::npos,
          "Markdown report contains all required metadata and measured values");
  }

  return failures == 0 ? 0 : 1;
}
