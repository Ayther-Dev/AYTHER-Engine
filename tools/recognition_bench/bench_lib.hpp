#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ayther::tools::recognition_bench {

struct BenchArgs {
    std::string rom_path;
    std::string take_path;
    std::string pack_path;
    std::string trust_registry;
    std::string record_obs_path;
    std::uint64_t diagnose_set_id = 0;
    bool has_diagnose_set = false;
    int runs = 5;
    std::string out_path;
};

enum class ParseOutcome {
    Ok,
    Help,
    UsageError,
};

struct ParseResult {
    ParseOutcome outcome = ParseOutcome::UsageError;
    BenchArgs args;
    std::string message;
};

[[nodiscard]] std::string usage_text();
[[nodiscard]] ParseResult parse_bench_args(int argc, const char *const *argv);

struct RunStats {
    double p50_ms = 0.0;
    double p95_ms = 0.0;
    double p99_ms = 0.0;
    double max_ms = 0.0;
    std::size_t sample_count = 0;
};

[[nodiscard]] double compute_percentile(std::vector<double> samples, double p);
[[nodiscard]] RunStats compute_run_stats(std::span<const double> samples_ms);
[[nodiscard]] double compute_median_p95(std::span<const RunStats> runs);

enum class PowerPlan {
    BestPerformance,
    Balanced,
    BestPowerEfficiency,
    Unknown,
};

struct PowerEnvironment {
    bool on_ac_power = false;
    PowerPlan plan = PowerPlan::Unknown;
    std::string plan_name;
};

struct PowerCheckResult {
    bool ok = false;
    std::string reason;
};

[[nodiscard]] std::string_view power_plan_label(PowerPlan plan) noexcept;
[[nodiscard]] PowerCheckResult validate_power_environment(const PowerEnvironment &env);
[[nodiscard]] PowerEnvironment query_power_environment();

struct BenchReportMetadata {
    std::string cpu;
    std::string ram;
    std::string os;
    std::string power_plan;
    std::string commit;
    std::string preset;
    std::string tessera_lock;
    std::string pack;
    std::uint32_t identity_version = 1;
};

[[nodiscard]] std::string format_bench_report(const BenchReportMetadata &meta,
                                              std::span<const RunStats> runs);

} // namespace ayther::tools::recognition_bench
