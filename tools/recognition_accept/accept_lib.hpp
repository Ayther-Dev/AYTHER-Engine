#pragma once

// Recognition acceptance (spec 014, RF-19.3 to RF-19.6): compares the
// recognition of every frame of a take with its acceptance reference.

#include <ayther/engine/acceptance.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace ayther::tools::recognition_accept {

/// The elements recognized in one frame of the take.
struct FrameElements {
  std::uint32_t frame = 0;
  std::vector<std::uint64_t> elements;
};

using DiscrepancyKind = engine::AcceptanceDiscrepancyKind;

/// A run of consecutive frames with the same discrepancy (RF-19.3).
struct Discrepancy {
  DiscrepancyKind kind = DiscrepancyKind::missing;
  std::uint64_t element = 0;
  /// Corpus name, empty for an element outside the corpus list.
  std::string name;
  std::uint32_t first = 0;
  std::uint32_t last = 0;
  /// Recognized by the v2 pack and not by the v1 pack (criterion 2).
  bool new_vs_v1 = false;
  /// Reason from the reference when the discrepancy is accepted (RF-19.4).
  std::string accepted_reason;

  bool operator==(const Discrepancy &) const = default;
};

struct AcceptanceReport {
  std::string take_id;
  std::string take;
  std::uint32_t frames_compared = 0;
  std::uint32_t frames_doubtful = 0;
  /// Discrepancies nobody accepted: any of them fails the acceptance.
  std::vector<Discrepancy> open;
  /// Discrepancies covered by an `accepted` entry, with its reason.
  std::vector<Discrepancy> accepted;

  [[nodiscard]] bool passed() const noexcept { return open.empty(); }
};

/// Compares `frames` with the reference: `missing` where a corpus element is
/// inside one of its intervals and not recognized, `extra` where it is
/// recognized outside them. Doubtful frames are skipped (R-20); a reference
/// frame absent from `frames` counts as not recognized.
[[nodiscard]] AcceptanceReport
compare_with_reference(const engine::AcceptanceReference &reference,
                       std::span<const FrameElements> frames);

/// Criterion 2: elements the v2 recognition finds and the v1 one does not,
/// in non-doubtful frames, outside the reference intervals of the element.
/// Adds them to `report` as `extra` with `new_vs_v1`, applying the accepted
/// entries.
void add_new_extras_v2_vs_v1(const engine::AcceptanceReference &reference,
                             std::span<const FrameElements> v1,
                             std::span<const FrameElements> v2,
                             AcceptanceReport &report);

/// Deterministic text report: the same inputs give the same bytes (RF-19.5).
[[nodiscard]] std::string format_report(const AcceptanceReport &report);

struct AcceptArgs {
  std::string reference_path;
  std::string obs_path;
  std::string rom_path;
  std::string take_path;
  std::string pack_path;
  std::string trust_registry;
  std::string v1_obs_path;
  std::string v1_pack_path;
  std::string out_path;
};

enum class ParseOutcome {
  Ok,
  Help,
  UsageError,
};

struct ParseResult {
  ParseOutcome outcome = ParseOutcome::UsageError;
  AcceptArgs args;
  std::string message;
};

[[nodiscard]] std::string usage_text();
[[nodiscard]] ParseResult parse_accept_args(int argc, const char *const *argv);

/// Exit codes of `recognition_accept`.
inline constexpr int kExitPassed = 0;
inline constexpr int kExitDiscrepancies = 1;
inline constexpr int kExitUsage = 2;
inline constexpr int kExitInput = 3;

} // namespace ayther::tools::recognition_accept
