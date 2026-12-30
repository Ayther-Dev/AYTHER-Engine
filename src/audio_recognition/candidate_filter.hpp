#pragma once

#include "audio_recognition/note_match.hpp"
#include "audio_recognition/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace ayther::audio_recognition {

inline constexpr size_t kMaxCandidatesPerLane = 128;

struct FilterResult {
  /// Piece indices into `Catalog::pieces()` matching the observed note.
  std::vector<size_t> candidate_piece_indices;
  /// True for each lane whose active candidate count exceeded 128 (RF-4.2).
  std::array<bool, 4> lane_exceeded{};
};

/// Inverted index candidate filter (M-5, A-2, RF-4.1, RF-4.2).
class CandidateFilter {
public:
  struct InstrumentKey {
    uint64_t instrument = 0;
    uint8_t chip = 0;
    bool operator==(const InstrumentKey &) const = default;
  };
  struct InstrumentKeyHash {
    size_t operator()(const InstrumentKey &k) const noexcept {
      return std::hash<uint64_t>{}(k.instrument ^
                                   (static_cast<uint64_t>(k.chip) << 56));
    }
  };

  static CandidateFilter build(const Catalog &catalog);

  /// Queries candidate pieces using the inverted index and optional
  /// pitch-interval second sieve on the same `(chip, channel)`.
  [[nodiscard]] FilterResult query(const Catalog &catalog,
                                   const NoteEvent &observed) const;

  /// Exhaustive reference search used to verify equivalence (T-EQ-1, RF-4.1).
  [[nodiscard]] static std::vector<size_t>
  exhaustive_query(const Catalog &catalog, const NoteEvent &observed);

  /// Diagnosis: the pieces whose first instant uses the observed note's
  /// instrument but no note of it matches. `query` discards them.
  struct NearMiss {
    size_t piece_index = 0;
    /// The first note of the first instant with that instrument.
    const ScoreNote *expected = nullptr;
  };
  [[nodiscard]] std::vector<NearMiss>
  near_misses(const Catalog &catalog, const NoteEvent &observed) const;

private:
  std::unordered_map<InstrumentKey, std::vector<size_t>, InstrumentKeyHash>
      by_instrument_;
  std::unordered_map<uint64_t, std::vector<size_t>> by_signature_;
};

} // namespace ayther::audio_recognition
