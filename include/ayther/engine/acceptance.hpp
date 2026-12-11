#pragma once

#include <ayther/ayther_result.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace ayther::engine {

/// Kind of a recognition discrepancy (spec 014, RF-19.3).
enum class AcceptanceDiscrepancyKind : std::uint8_t {
  /// The reference marks the element visible and it was not recognized.
  missing = 0,
  /// The element was recognized outside its reference intervals.
  extra = 1,
};

/// A corpus element with the frames where it is visible, both inclusive,
/// one interval per appearance (RF-19.1).
struct AcceptanceElement {
  std::uint64_t id{};
  std::string name;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> intervals;
};

/// Frames excluded from the comparison for every element (R-20).
struct AcceptanceDoubtful {
  std::uint32_t first{};
  std::uint32_t last{};
  std::string note;
};

/// A discrepancy the owner confirmed, with its reason (RF-19.4).
struct AcceptanceAccepted {
  std::uint64_t element{};
  std::uint32_t first{};
  std::uint32_t last{};
  AcceptanceDiscrepancyKind kind{AcceptanceDiscrepancyKind::missing};
  std::string reason;
};

/// Acceptance reference of one corpus take, format 1
/// (docs/ACCEPTANCE_REFERENCE.md). The provider is always `tessera`.
struct AcceptanceReference {
  std::string take_id;
  std::string take;
  std::string provider{"tessera"};
  std::vector<AcceptanceElement> elements;
  std::vector<AcceptanceDoubtful> doubtful;
  std::vector<AcceptanceAccepted> accepted;
};

/// Reads and validates a reference. On failure the error message starts with
/// the stable code (`reference.truncated: ...`).
[[nodiscard]] Result<AcceptanceReference>
read_acceptance_reference(const std::filesystem::path &path);

/// Validates `reference` and writes it atomically: a temporary file, flushed
/// to disk, renamed over `path`. A failure leaves the previous file intact.
[[nodiscard]] Result<void>
write_acceptance_reference(const std::filesystem::path &path,
                           const AcceptanceReference &reference);

} // namespace ayther::engine
