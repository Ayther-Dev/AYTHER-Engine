#include "ayther_core_ffi.h"
#include "session/frame_observation.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

using ayther::session::CellVisibilityReason;
using ayther::session::ObservedCellV2;
using ayther::session::VideoMode;
using ayther::session::WindowRect;

int failures = 0;

void check(bool condition, const char *message) {
  if (!condition) {
    ++failures;
  }
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

void write_le16(std::vector<std::uint8_t> &buf, std::size_t offset,
                std::uint16_t val) {
  buf[offset] = static_cast<std::uint8_t>(val & 0xFFU);
  buf[offset + 1] = static_cast<std::uint8_t>((val >> 8U) & 0xFFU);
}

void write_tile(std::vector<std::uint8_t> &vram, std::uint16_t pattern,
                std::uint8_t fill_byte) {
  const std::size_t off = static_cast<std::size_t>(pattern) * 32U;
  std::fill(vram.begin() + static_cast<std::ptrdiff_t>(off),
            vram.begin() + static_cast<std::ptrdiff_t>(off + 32U), fill_byte);
}

// Plane A at 0xC000 (reg[2] = 0x30), Plane B at 0xE000 (reg[4] = 0x07),
// Hscroll table at 0xF000 (reg[13] = 0x3C).
std::array<std::uint8_t, 0x20> make_base_regs(bool h40 = true, bool v30 = false,
                                              std::uint8_t plane_sz = 0x01) {
  std::array<std::uint8_t, 0x20> regs{};
  regs[0x01] = v30 ? 0x08U : 0x00U;
  regs[0x02] = 0x30U; // Plane A = 0xC000
  regs[0x04] = 0x07U; // Plane B = 0xE000
  regs[0x0B] = 0x00U; // full-screen hscroll, full-screen vscroll
  regs[0x0C] = h40 ? 0x01U : 0x00U;
  regs[0x0D] = 0x3CU; // Hscroll = 0xF000
  regs[0x10] = plane_sz;
  return regs;
}

std::uint16_t make_nt_entry(std::uint16_t pattern, std::uint8_t palette,
                            bool hflip, bool vflip) {
  return static_cast<std::uint16_t>(
      (pattern & 0x7FFU) | ((hflip ? 1U : 0U) << 11U) |
      ((vflip ? 1U : 0U) << 12U) | ((palette & 3U) << 13U));
}

const ObservedCellV2 *find_cell(const std::vector<ObservedCellV2> &cells,
                                std::uint8_t plane, int plane_x, int plane_y) {
  for (const auto &c : cells) {
    if (c.plane == plane && c.plane_x == plane_x && c.plane_y == plane_y) {
      return &c;
    }
  }
  return nullptr;
}

void test_v2_cell_metadata_and_transparency() {
  std::vector<std::uint8_t> vram(0x10000, 0);
  std::vector<std::uint8_t> vsram(80, 0);
  auto regs = make_base_regs(true, false, 0x01); // 64x32 plane

  write_tile(vram, 5, 0x2A);
  // Pattern 0 at (0,0), Pattern 5 with palette=2, hflip=true, vflip=false at
  // (1,0)
  write_le16(vram, 0xC000 + 0, make_nt_entry(0, 1, false, false));
  write_le16(vram, 0xC000 + 2, make_nt_entry(5, 2, true, false));
  // Pattern 6 with all-zero bytes at (2,0) -> transparent even if pattern != 0
  write_le16(vram, 0xC000 + 4, make_nt_entry(6, 0, false, false));

  const auto mode = ayther::session::compute_video_mode(regs);
  const auto win = ayther::session::compute_window_rect(regs, mode);
  const auto cells =
      ayther::session::build_plane_cells_v2(vram, vsram, regs, mode, win);

  const auto *c0 = find_cell(cells, 0, 0, 0);
  const auto *c1 = find_cell(cells, 0, 1, 0);
  const auto *c2 = find_cell(cells, 0, 2, 0);
  check(c0 != nullptr && c0->transparent && !c0->visible &&
            c0->visibility_reason == CellVisibilityReason::Transparent,
        "pattern 0 cell is marked transparent and not visible (R-3)");
  check(c2 != nullptr && c2->transparent &&
            c2->visibility_reason == CellVisibilityReason::Transparent,
        "all-zero pattern cell is marked transparent (R-3)");

  const std::uint64_t expected_hash =
      ayther_plane_cell_content_hash_v2(vram.data() + 5 * 32);
  check(c1 != nullptr && c1->content_hash == expected_hash &&
            c1->palette == 2 && c1->h_flip && !c1->v_flip && c1->visible,
        "v2 cell carries content_hash, palette, flips, and visible=true");
}

void test_window_all_orientations_h32_and_h40() {
  for (bool h40 : {false, true}) {
    const int width = h40 ? 320 : 256;
    auto regs = make_base_regs(h40, false, 0x01);
    const auto mode = ayther::session::compute_video_mode(regs);
    check(mode.active_width == width && mode.active_height == 224,
          "compute_video_mode matches H32/H40");

    // Top 3 rows (24px): vdown=0, vbound=3
    regs[0x11] = 0x00U;
    regs[0x12] = 0x03U;
    auto w = ayther::session::compute_window_rect(regs, mode);
    check(w.x == 0 && w.y == 0 && w.width == width && w.height == 24,
          "Window top rows in H32/H40 (F-8)");

    // Bottom rows from row 20 (y=160..224): vdown=1, vbound=20
    regs[0x12] = 0x80U | 20U;
    w = ayther::session::compute_window_rect(regs, mode);
    check(w.x == 0 && w.y == 160 && w.width == width && w.height == 64,
          "Window bottom rows in H32/H40 (F-8)");

    // Left 6 cells (48px): hright=0, hbound=3 (*2=6)
    regs[0x12] = 0x00U;
    regs[0x11] = 0x03U;
    w = ayther::session::compute_window_rect(regs, mode);
    check(w.x == 0 && w.y == 0 && w.width == 48 && w.height == 224,
          "Window left columns in H32/H40 (F-8)");

    // Right side from col 24 (x=192..width): hright=1, hbound=12 (*2=24)
    regs[0x11] = 0x80U | 12U;
    w = ayther::session::compute_window_rect(regs, mode);
    check(w.x == 192 && w.y == 0 && w.width == (width - 192) && w.height == 224,
          "Window right columns in H32/H40 (F-8)");
  }

  // Plane A under Window -> Window reason; Plane B under Window -> Visible!
  std::vector<std::uint8_t> vram(0x10000, 0);
  std::vector<std::uint8_t> vsram(80, 0);
  auto regs = make_base_regs(true, false, 0x01);
  regs[0x12] = 0x04U; // top 32px Window
  write_tile(vram, 7, 0x44);
  write_le16(vram, 0xC000 + 2, make_nt_entry(7, 0, false, false)); // A(1,0)
  write_le16(vram, 0xE000 + 2, make_nt_entry(7, 0, false, false)); // B(1,0)

  const auto mode = ayther::session::compute_video_mode(regs);
  const auto win = ayther::session::compute_window_rect(regs, mode);
  const auto cells =
      ayther::session::build_plane_cells_v2(vram, vsram, regs, mode, win);

  const auto *pa = find_cell(cells, 0, 1, 0);
  const auto *pb = find_cell(cells, 1, 1, 0);
  check(pa != nullptr && !pa->visible &&
            pa->visibility_reason == CellVisibilityReason::Window,
        "Plane A cell under Window is marked Window and not visible (R-11)");
  check(pb != nullptr && pb->visible &&
            pb->visibility_reason == CellVisibilityReason::Visible,
        "Plane B cell under Window stays visible (R-11)");
}

void test_scroll_h_deformed_and_vscroll_modes() {
  std::vector<std::uint8_t> vram(0x10000, 0);
  std::vector<std::uint8_t> vsram(80, 0);
  write_tile(vram, 9, 0x77);

  // 1) Per-line hscroll (reg[11] & 3 == 3): line 0..7 constant (h=16),
  //    line 8..15 varies (line 8=8, line 10=12) -> row 0 not deformed, row 1
  //    deformed (F-9, DT-6)
  auto regs = make_base_regs(true, false, 0x01);
  regs[0x0B] = 0x03U; // per-line hscroll
  for (int y = 0; y < 8; ++y) {
    write_le16(vram, 0xF000 + static_cast<std::size_t>(y) * 4U, 16U);
  }
  for (int y = 8; y < 16; ++y) {
    write_le16(vram, 0xF000 + static_cast<std::size_t>(y) * 4U,
               y == 10 ? 12U : 8U);
  }
  // Place pattern 9 at plane (0,0) and (0,1)
  write_le16(vram, 0xC000 + 0, make_nt_entry(9, 0, false, false));
  write_le16(vram, 0xC000 + 64 * 2, make_nt_entry(9, 0, false, false));

  const auto mode = ayther::session::compute_video_mode(regs);
  const auto cells =
      ayther::session::build_plane_cells_v2(vram, vsram, regs, mode, {});

  const auto *r0 = find_cell(cells, 0, 0, 0);
  const auto *r1 = find_cell(cells, 0, 0, 1);
  check(r0 != nullptr && !r0->deformed && r0->screen_x == 16 &&
            r0->screen_y == 0,
        "constant hscroll across 8 lines has deformed=false (F-9)");
  check(r1 != nullptr && r1->deformed && r1->screen_x == 8 && r1->screen_y == 8,
        "varying hscroll within 8 lines marks deformed=true and uses first "
        "line (DT-6, F-9)");

  // 2) 2-cell column vscroll (reg[11] bit 2 = 1): col 0 v=0, col 1 v=4
  regs[0x0B] = 0x04U;
  write_le16(vram, 0xF000, 0);
  write_le16(vsram, 0, 0);
  write_le16(vsram, 4, 4);
  write_le16(vram, 0xC000 + 2 * 2,
             make_nt_entry(9, 0, false, false)); // cell(2,0) in col 1
  const auto v_cells =
      ayther::session::build_plane_cells_v2(vram, vsram, regs, mode, {});
  const auto *col1_cell = find_cell(v_cells, 0, 2, 0);
  check(col1_cell != nullptr && col1_cell->screen_y == -4,
        "2-cell column vscroll shifts column 1 by -4px (F-9)");
}

void test_plane_wrap_sizes_32_64_128() {
  for (std::uint8_t sz_bits : {0x00U, 0x01U, 0x03U}) {
    const int dim = (sz_bits == 0x00U) ? 32 : ((sz_bits == 0x01U) ? 64 : 128);
    const std::uint8_t reg10 =
        static_cast<std::uint8_t>(sz_bits | (sz_bits << 4U));
    std::vector<std::uint8_t> vram(0x10000, 0);
    std::vector<std::uint8_t> vsram(80, 0);
    auto regs = make_base_regs(true, false, reg10);
    // Scroll h = 8 -> cell = -1 wraps to dim - 1; v = 8 -> row = 0 wraps or row
    // = dim
    write_le16(vram, 0xF000, 8U);
    write_tile(vram, 12, 0x55);
    write_le16(vram, 0xC000 + static_cast<std::size_t>(dim - 1) * 2U,
               make_nt_entry(12, 0, false, false));

    const auto mode = ayther::session::compute_video_mode(regs);
    const auto cells =
        ayther::session::build_plane_cells_v2(vram, vsram, regs, mode, {});
    const auto *wrapped = find_cell(cells, 0, dim - 1, 0);
    check(wrapped != nullptr && wrapped->screen_x == 0 && wrapped->visible,
          "plane coordinates wrap modulo 32/64/128 (DT-5)");
  }
}

void test_active_area_edge_visibility_r2() {
  VideoMode m40{true, 320, 224, 224};
  check(ayther::session::is_cell_in_active_area(-7, 0, m40),
        "R-2: 1px inside left edge (-7, 0) is visible");
  check(!ayther::session::is_cell_in_active_area(-8, 0, m40),
        "R-2: 0px inside left edge (-8, 0) is off-screen");
  check(ayther::session::is_cell_in_active_area(319, 0, m40),
        "R-2: 1px inside right edge (319, 0) is visible");
  check(!ayther::session::is_cell_in_active_area(320, 0, m40),
        "R-2: 0px inside right edge (320, 0) is off-screen");
  check(ayther::session::is_cell_in_active_area(0, -7, m40),
        "R-2: 1px inside top edge (0, -7) is visible");
  check(!ayther::session::is_cell_in_active_area(0, -8, m40),
        "R-2: 0px inside top edge (0, -8) is off-screen");
  check(ayther::session::is_cell_in_active_area(0, 223, m40),
        "R-2: 1px inside bottom edge (0, 223) is visible");
  check(!ayther::session::is_cell_in_active_area(0, 224, m40),
        "R-2: 0px inside bottom edge (0, 224) is off-screen");

  VideoMode v30{false, 256, 240, 240};
  check(ayther::session::is_cell_in_active_area(255, 239, v30),
        "R-2: H32 V30 (255, 239) is visible");
  check(!ayther::session::is_cell_in_active_area(256, 239, v30),
        "R-2: H32 V30 (256, 239) is off-screen");
  check(!ayther::session::is_cell_in_active_area(0, 240, v30),
        "R-2: H32 V30 (0, 240) is off-screen");
}

} // namespace

// IR-8.05: the tile hash cache recomputes only the tile whose 32 bytes
// changed, and gives the same cells as hashing every cell.
void test_tile_hash_cache_recomputes_only_changed_tiles() {
  std::vector<std::uint8_t> vram(65536, 0);
  const auto regs = make_base_regs();
  for (std::uint16_t p = 1; p <= 8; ++p)
    write_tile(vram, p, static_cast<std::uint8_t>(0x10U * p + 1U));
  // Plane A uses patterns 1..8 over and over; plane B stays on pattern 0.
  for (std::size_t i = 0; i < 64U * 32U; ++i)
    write_le16(vram, 0xC000U + i * 2U,
               make_nt_entry(static_cast<std::uint16_t>(1U + i % 8U), 0, false,
                             false));
  const std::vector<std::uint8_t> vsram(80, 0);
  const VideoMode mode = ayther::session::compute_video_mode(regs);
  const WindowRect window = ayther::session::compute_window_rect(regs, mode);
  ayther::session::TileHashCacheV2 cache;

  const auto first = ayther::session::build_plane_cells_v2(
      vram, vsram, regs, mode, window, &cache);
  check(cache.recomputed() == 9,
        "IR-8.05: the first frame hashes each used tile once (8 + blank)");
  cache.reset_counter();
  const auto same = ayther::session::build_plane_cells_v2(vram, vsram, regs,
                                                          mode, window, &cache);
  check(cache.recomputed() == 0, "IR-8.05: an unchanged frame hashes no tile");
  write_tile(vram, 3, 0x77);
  cache.reset_counter();
  const auto changed = ayther::session::build_plane_cells_v2(
      vram, vsram, regs, mode, window, &cache);
  check(cache.recomputed() == 1,
        "IR-8.05: rewriting one tile recomputes only that tile");
  const auto plain =
      ayther::session::build_plane_cells_v2(vram, vsram, regs, mode, window);
  bool equal = plain.size() == changed.size() && first.size() == same.size();
  for (std::size_t i = 0; equal && i < plain.size(); ++i)
    equal = plain[i].content_hash == changed[i].content_hash &&
            plain[i].transparent == changed[i].transparent &&
            plain[i].visible == changed[i].visible;
  check(equal, "IR-8.05: the cached cells equal the uncached ones");
}

int main() {
  test_v2_cell_metadata_and_transparency();
  test_window_all_orientations_h32_and_h40();
  test_scroll_h_deformed_and_vscroll_modes();
  test_plane_wrap_sizes_32_64_128();
  test_active_area_edge_visibility_r2();
  test_tile_hash_cache_recomputes_only_changed_tiles();
  return failures == 0 ? 0 : 1;
}
