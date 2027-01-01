#pragma once

#include "audio_recognition/catalog.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ayther::audio_recognition {

/// Only one of the two Sequences sounds at a time. In a piece with an order the
/// author's lane says so; without it, sharing an instrument does.
[[nodiscard]] bool take_turns(const Catalog &catalog, const CatalogSequence &a,
                              const CatalogSequence &b) noexcept;

/// Where the music is in the author's order (D-33), per lane. It is a hint: it
/// follows what is recognized, and nothing waits for it.
///
/// A block is named by what opens it: its piece, or the Sequence itself when it
/// is independent.
class OrderTracker {
public:
  static constexpr size_t kNone = SIZE_MAX;

  explicit OrderTracker(const Catalog &catalog);

  /// The lane of `id`, or `kNone` when no order names it.
  [[nodiscard]] size_t lane_of(const std::string &id) const;
  [[nodiscard]] bool same_piece(size_t lane_a, size_t lane_b) const noexcept;
  /// `id` is the block that comes next in `lane`.
  [[nodiscard]] bool expects(size_t lane, const std::string &id) const noexcept;

  /// What comes after `id`, when that is where its lane is; empty if nothing.
  [[nodiscard]] std::string next_after(const std::string &id) const;

  /// What the order writes after `id`, wherever the music is; empty if nothing.
  [[nodiscard]] std::string written_after(const std::string &id) const;
  /// `id` is a section of a song, and not its first one.
  [[nodiscard]] bool is_later_section(const std::string &id) const;

  /// A main piece started. The first section starts the other lanes again, and
  /// so does the music of another piece.
  void main_opened(const std::string &id);
  /// A main piece was found inside its score: it may be the one that was
  /// playing already.
  void main_found(const std::string &id);
  /// The last main piece was not the one playing.
  void undo_main();
  /// A Sequence over the main piece started, or was not the one playing.
  void over_opened(const std::string &id);
  void undo_over(const std::string &id);

  /// A block that started when the order says another one.
  struct Deviation {
    std::string id;
    std::string expected;
  };
  /// Those since the last call, for the trace. Music that starts again, or
  /// comes back after another piece, is not one.
  [[nodiscard]] std::vector<Deviation> take_deviations();

  /// The game starts again: every lane is at its start.
  void rewind();
  /// The game jumped somewhere: no hint until something is recognized.
  void forget();

private:
  /// Before the first block, and somewhere unknown.
  static constexpr size_t kStart = SIZE_MAX - 1;
  static constexpr size_t kUnknown = SIZE_MAX - 2;

  struct Lane {
    std::string piece_id;
    bool sections = false;
    std::vector<std::string> blocks;
    std::optional<std::pair<size_t, size_t>> repeat;
    size_t at = kStart;
    size_t before = kStart;
    uint64_t moved_by = 0; ///< the opening that moved it; 0: nothing to undo
  };

  [[nodiscard]] static size_t next(const Lane &lane, size_t at) noexcept;
  [[nodiscard]] static size_t find(const Lane &lane, const std::string &id,
                                   bool may_stay) noexcept;
  void move(Lane &lane, size_t to) noexcept;
  void main_moved(const std::string &id, bool may_stay);
  void note_deviation(const Lane &lane, const std::string &id);

  std::vector<Lane> lanes_;
  std::unordered_map<std::string, size_t> lane_of_;
  std::vector<Deviation> deviations_;
  uint64_t opening_ = 0;
  uint64_t last_main_ = 0;
};

} // namespace ayther::audio_recognition
