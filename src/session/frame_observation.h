#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ayther::session {

enum class PlaneId : std::uint8_t {
  PlaneA = 0,
  PlaneB = 1,
  Window = 2,
};

enum class CellVisibilityReason : std::uint8_t {
  Visible = 0,
  OffScreen = 1,
  Window = 2,
  Transparent = 3,
};

enum class SpriteExcuseReason : std::uint8_t {
  None = 0,
  DropLine = 1,
  DropPixel = 2,
  MaskedX0 = 3,
};

struct VideoMode {
  bool h40 = true;
  int active_width = 320;
  int active_height = 224;
  int total_lines = 224;
};

struct WindowRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  [[nodiscard]] constexpr bool empty() const noexcept {
    return width <= 0 || height <= 0;
  }

  [[nodiscard]] constexpr bool overlaps(int px, int py, int pw,
                                        int ph) const noexcept {
    if (empty() || pw <= 0 || ph <= 0) {
      return false;
    }
    return px < (x + width) && (px + pw) > x && py < (y + height) &&
           (py + ph) > y;
  }
};

struct ObservedCellV2 {
  std::uint64_t content_hash = 0;
  std::uint16_t pattern = 0;
  std::uint8_t plane = 0;   // 0 = Plane A, 1 = Plane B, 2 = Window
  std::uint8_t palette = 0; // 0..3
  bool h_flip = false;
  bool v_flip = false;
  int plane_x = 0;
  int plane_y = 0;
  int screen_x = 0;
  int screen_y = 0;
  bool deformed = false;
  bool transparent = false;
  bool visible = true;
  CellVisibilityReason visibility_reason = CellVisibilityReason::Visible;
  /// VDP priority bit: the composition pass of the HD (IR-5.05c). Last, so
  /// positional initializers of the earlier fields keep their meaning.
  bool priority = false;
};

struct ObservedSpriteV2 {
  std::uint64_t content_hash = 0;
  std::uint8_t slot = 0;
  std::uint8_t chain_pos = 0;
  std::uint8_t width_tiles = 1;
  std::uint8_t height_tiles = 1;
  std::uint8_t palette = 0;
  bool h_flip = false;
  bool v_flip = false;
  int screen_x = 0;
  int screen_y = 0;
  bool transparent = false;
  bool drawn = false;
  std::int16_t drawn_y0 = 0;
  std::int16_t drawn_y1 = 0;
  bool partial_line_drop = false;
  bool excused = false;
  SpriteExcuseReason excuse_reason = SpriteExcuseReason::None;
  std::uint8_t outcome_flags = 0;
  bool has_outcome = false;
};

struct FrameObservation {
  VideoMode mode{};
  WindowRect window{};
  bool sprite_outcome_available = false;
  std::vector<ObservedCellV2> cells;
  std::vector<ObservedSpriteV2> sprites;
};

/// Compute active area dimensions from VDP registers (R12 bit 0 = H40,
/// R1 bit 3 = V30 / 240 lines in PAL).
[[nodiscard]] VideoMode compute_video_mode(std::span<const std::uint8_t> regs);

/// Compute the Window plane screen-space rectangle from VDP registers
/// R17 (WHP) and R18 (WVP) and the active video mode.
[[nodiscard]] WindowRect compute_window_rect(std::span<const std::uint8_t> regs,
                                             const VideoMode &mode);

/// Returns true if an 8x8 cell at (screen_x, screen_y) has at least 1 pixel
/// inside [0, mode.active_width) x [0, mode.active_height) (R-2).
[[nodiscard]] constexpr bool
is_cell_in_active_area(int screen_x, int screen_y,
                       const VideoMode &mode) noexcept {
  return screen_x < mode.active_width && (screen_x + 8) > 0 &&
         screen_y < mode.active_height && (screen_y + 8) > 0;
}

/// Content hash and transparency of each VRAM tile, kept between frames
/// (spec 014, IR-8.05). A tile is recomputed only when its 32 bytes change;
/// the bytes are compared once per frame and pattern index, however many
/// cells use it.
class TileHashCacheV2 {
public:
  static constexpr std::size_t kPatterns = 2048;

  struct Value {
    std::uint64_t content_hash = 0;
    bool transparent = false;
  };

  /// Starts a frame: every tile is compared again on its first use.
  void begin_frame() noexcept;
  /// The hash of `tile` (32 bytes) at `pattern` (< kPatterns).
  [[nodiscard]] Value lookup(std::uint16_t pattern,
                             std::span<const std::uint8_t> tile);
  /// Tiles hashed since the cache was created or the counter was reset.
  [[nodiscard]] std::uint64_t recomputed() const noexcept {
    return recomputed_;
  }
  void reset_counter() noexcept { recomputed_ = 0; }

private:
  struct Slot {
    std::array<std::uint8_t, 32> bytes{};
    Value value{};
    std::uint32_t checked_generation = 0;
    bool valid = false;
  };
  std::vector<Slot> slots_ = std::vector<Slot>(kPatterns);
  std::uint32_t generation_ = 1;
  std::uint64_t recomputed_ = 0;
};

/// Build v2 observed cells for Plane A and Plane B from VDP memory.
/// Does not modify legacy v1 collect() (DT-9). With `cache`, tile hashes
/// come from it (IR-8.05); the cells are the same either way.
[[nodiscard]] std::vector<ObservedCellV2> build_plane_cells_v2(
    std::span<const std::uint8_t> vram, std::span<const std::uint8_t> vsram,
    std::span<const std::uint8_t> regs, const VideoMode &mode,
    const WindowRect &window, TileHashCacheV2 *cache = nullptr);

/// Translate raw SPRITE_OUTCOME flags for a single sprite into excuse status
/// and reason (IR-2.12). Only non-drawn sprites with DROP_LINE, DROP_PIXEL, or
/// MASKED_X0 are excused.
[[nodiscard]] SpriteExcuseReason
excuse_reason_from_outcome(std::uint8_t outcome_flags) noexcept;

/// Build v2 observed sprites from parsed sprite records, VRAM, active mode,
/// and optional SPRITE_OUTCOME flags indexed by SAT slot.
[[nodiscard]] std::vector<ObservedSpriteV2>
build_observed_sprites_v2(std::span<const std::uint8_t> parsed_sprites_le,
                          std::span<const std::uint8_t> vram,
                          const VideoMode &mode, bool sprite_outcome_available,
                          std::span<const std::uint8_t> sprite_outcome_slots);

} // namespace ayther::session
