#include "session/plane_set_match_v2.h"

#include <algorithm>
#include <array>
#include <limits>
#include <unordered_set>

namespace ayther::session {

namespace {

constexpr int kCellPx = 8;
constexpr std::size_t kNoMember = static_cast<std::size_t>(-1);
constexpr std::size_t kNoBandSize = DrawingEntryV2::kNoBand;

/// Add the band (x, y) unless one reaching as far on both axes is there;
/// drop those it reaches farther than (DT-13).
void add_band(std::vector<DrawingEntryV2::FallbackBandV2> &bands, std::size_t x,
              std::size_t y) {
  const auto bx = static_cast<std::uint16_t>(std::min<std::size_t>(x, 0xFFFFU));
  const auto by = static_cast<std::uint16_t>(std::min<std::size_t>(y, 0xFFFFU));
  for (const auto &b : bands) {
    if (b.x >= bx && b.y >= by) {
      return;
    }
  }
  std::erase_if(bands, [&](const DrawingEntryV2::FallbackBandV2 &b) {
    return b.x <= bx && b.y <= by;
  });
  bands.push_back(DrawingEntryV2::FallbackBandV2{bx, by});
}

[[nodiscard]] constexpr int wrap_coord(int v, int size) noexcept {
  if (size <= 0) {
    return 0;
  }
  const int m = v % size;
  return m < 0 ? m + size : m;
}

[[nodiscard]] constexpr bool
is_better_match(const DrawingMatchResultV2 &a,
                const DrawingMatchResultV2 &b) noexcept {
  if (a.kind != b.kind) {
    return static_cast<std::uint8_t>(a.kind) >
           static_cast<std::uint8_t>(b.kind);
  }
  if (a.matched_count != b.matched_count) {
    return a.matched_count > b.matched_count;
  }
  if (a.plane != b.plane) {
    return a.plane < b.plane;
  }
  if (a.screen_y != b.screen_y) {
    return a.screen_y < b.screen_y;
  }
  if (a.screen_x != b.screen_x) {
    return a.screen_x < b.screen_x;
  }
  // The same place in both orientations: the unmirrored one, whatever the
  // order the placements are tried in (DT-13).
  return !a.mirrored && b.mirrored;
}

[[nodiscard]] MatchResultKind
classify_match(std::size_t matched, std::size_t visible,
               const DrawingOptionsV2 &options) noexcept {
  if (visible == 0) {
    return MatchResultKind::None;
  }
  if (matched == visible) {
    return MatchResultKind::Complete;
  }
  if (options.quorum_enabled && options.quorum_percent < 100) {
    const std::uint32_t req = ayther_quorum_required(
        static_cast<std::uint32_t>(visible), options.quorum_percent);
    if (matched >= req) {
      return MatchResultKind::Partial;
    }
  }
  return MatchResultKind::None;
}

struct PlacementEvalOutput {
  bool aborted_early = false;
  std::size_t matched_count = 0;
  std::size_t visible_count = 0;
  std::vector<std::uint32_t> matched_cells;
  std::vector<MemberDiagV2> member_diags;
};

void evaluate_placement_impl(const DrawingEntryV2 &entry,
                             const FrameCellIndexV2 &index, std::uint8_t plane,
                             int origin_px, int origin_py, int origin_sx,
                             int origin_sy, bool mirrored,
                             std::span<const std::uint8_t> consumed_cells,
                             std::span<const OccupiedOwner> cell_owners,
                             bool diag_mode, DrawingEvalStatsV2 *stats,
                             PlacementEvalOutput &out, bool early_exit = true) {
  out.aborted_early = false;
  if (stats != nullptr) {
    ++stats->placements;
  }
  out.matched_count = 0;
  out.visible_count = 0;
  out.matched_cells.clear();
  out.member_diags.clear();

  const bool use_quorum =
      entry.options.quorum_enabled && entry.options.quorum_percent < 100;
  std::size_t failed_count = 0;
  std::size_t excused_count = 0;
  std::array<std::int8_t, 4> pal_map{-1, -1, -1, -1};

  if (diag_mode) {
    out.member_diags.reserve(entry.members.size());
  }

  for (std::size_t mi = 0; mi < entry.members.size(); ++mi) {
    const auto &m = entry.members[mi];
    if (stats != nullptr) {
      ++stats->members_evaluated;
    }

    const int mcx = mirrored ? (entry.width_cells - 1 - m.cx) : m.cx;
    const int mcy = m.cy;
    const bool exp_h_flip = mirrored ? !m.h_flip : m.h_flip;
    const bool exp_v_flip = m.v_flip;
    const int exp_sx = origin_sx + mcx * kCellPx;
    const int exp_sy = origin_sy + mcy * kCellPx;

    std::size_t cell_idx = 0;
    const ObservedCellV2 *cell =
        index.find_at(plane, origin_px + mcx, origin_py + mcy, &cell_idx);

    if (m.transparent) {
      if (diag_mode) {
        MemberDiagV2 d{};
        d.member_index = mi;
        d.cx = m.cx;
        d.cy = m.cy;
        d.screen_x = exp_sx;
        d.screen_y = exp_sy;
        d.expected_hash = m.content_hash;
        d.expected_palette = m.palette;
        d.expected_h_flip = exp_h_flip;
        d.expected_v_flip = exp_v_flip;
        if (cell != nullptr && cell->visible && !cell->transparent) {
          d.status = MemberDiagStatusV2::TransparentWithScreenContent;
          d.actual_hash = cell->content_hash;
          d.actual_palette = cell->palette;
          d.actual_h_flip = cell->h_flip;
          d.actual_v_flip = cell->v_flip;
        } else {
          d.status = MemberDiagStatusV2::ExcusedTransparent;
        }
        out.member_diags.push_back(d);
      }
      continue;
    }

    const bool not_visible =
        (cell == nullptr) ||
        (!cell->visible &&
         (cell->visibility_reason == CellVisibilityReason::OffScreen ||
          cell->visibility_reason == CellVisibilityReason::Window));

    if (not_visible) {
      ++excused_count;
      if (diag_mode) {
        MemberDiagV2 d{};
        d.member_index = mi;
        d.cx = m.cx;
        d.cy = m.cy;
        d.screen_x = exp_sx;
        d.screen_y = exp_sy;
        d.status = MemberDiagStatusV2::NotVisible;
        d.not_visible_reason = (cell != nullptr)
                                   ? cell->visibility_reason
                                   : CellVisibilityReason::OffScreen;
        d.expected_hash = m.content_hash;
        d.expected_palette = m.palette;
        d.expected_h_flip = exp_h_flip;
        d.expected_v_flip = exp_v_flip;
        out.member_diags.push_back(d);
      }
      continue;
    }

    ++out.visible_count;
    MemberDiagStatusV2 status = MemberDiagStatusV2::Matched;
    std::uint64_t occ_id = 0;
    std::uint8_t occ_rank = 0;

    if (cell_idx < consumed_cells.size() && consumed_cells[cell_idx] != 0) {
      status = MemberDiagStatusV2::Occupied;
      if (cell_idx < cell_owners.size()) {
        occ_id = cell_owners[cell_idx].element_id;
        occ_rank = cell_owners[cell_idx].rank;
      }
    } else if (!cell->visible || cell->content_hash != m.content_hash) {
      status = MemberDiagStatusV2::DifferentContent;
    } else if (cell->deformed &&
               (cell->screen_x != exp_sx || cell->screen_y != exp_sy)) {
      status = MemberDiagStatusV2::DifferentContent;
    } else if (cell->h_flip != exp_h_flip || cell->v_flip != exp_v_flip) {
      status = MemberDiagStatusV2::DifferentFlip;
    } else if (!entry.options.free_palette) {
      if (cell->palette != m.palette) {
        status = MemberDiagStatusV2::DifferentPalette;
      }
    } else {
      const std::uint8_t src_pal = m.palette & 3U;
      const std::int8_t dst_pal = static_cast<std::int8_t>(cell->palette & 3U);
      if (pal_map[src_pal] == -1) {
        pal_map[src_pal] = dst_pal;
      } else if (pal_map[src_pal] != dst_pal) {
        status = MemberDiagStatusV2::DifferentPalette;
      }
    }

    if (status == MemberDiagStatusV2::Matched) {
      ++out.matched_count;
      out.matched_cells.push_back(static_cast<std::uint32_t>(cell_idx));
    } else {
      ++failed_count;
      if (!diag_mode) {
        if (!use_quorum) {
          out.aborted_early = true;
          if (!early_exit) {
            continue;
          }
          if (stats != nullptr) {
            ++stats->early_exits;
          }
          return;
        }
        const std::size_t max_vis =
            (entry.significant_count >= excused_count)
                ? (entry.significant_count - excused_count)
                : 0;
        const std::uint32_t min_req = ayther_quorum_required(
            static_cast<std::uint32_t>(max_vis), entry.options.quorum_percent);
        const std::size_t max_fail =
            (max_vis >= min_req) ? (max_vis - min_req) : 0;
        if (failed_count > max_fail) {
          out.aborted_early = true;
          if (!early_exit) {
            continue;
          }
          if (stats != nullptr) {
            ++stats->early_exits;
          }
          return;
        }
      }
    }

    if (diag_mode) {
      MemberDiagV2 d{};
      d.member_index = mi;
      d.cx = m.cx;
      d.cy = m.cy;
      d.screen_x = exp_sx;
      d.screen_y = exp_sy;
      d.status = status;
      d.expected_hash = m.content_hash;
      d.actual_hash = cell->content_hash;
      d.expected_palette = m.palette;
      d.actual_palette = cell->palette;
      d.expected_h_flip = exp_h_flip;
      d.expected_v_flip = exp_v_flip;
      d.actual_h_flip = cell->h_flip;
      d.actual_v_flip = cell->v_flip;
      d.occupied_by_id = occ_id;
      d.occupied_by_rank = occ_rank;
      out.member_diags.push_back(d);
    }
  }
}

struct PlacementKey {
  std::uint64_t element_id = 0;
  std::uint8_t plane = 0;
  int px = 0;
  int py = 0;
  bool mirrored = false;

  bool operator==(const PlacementKey &o) const noexcept {
    return element_id == o.element_id && plane == o.plane && px == o.px &&
           py == o.py && mirrored == o.mirrored;
  }
};

struct PlacementHash {
  std::size_t operator()(const PlacementKey &k) const noexcept {
    return (k.element_id * 11400714819323198485ULL) ^
           (static_cast<std::size_t>(k.plane) << 33U) ^
           (static_cast<std::size_t>(k.mirrored) << 32U) ^
           (static_cast<std::size_t>(static_cast<std::uint16_t>(k.px)) << 16U) ^
           static_cast<std::uint16_t>(k.py);
  }
};

} // namespace

DrawingEntryV2 make_drawing_entry_v2(std::uint64_t id, std::string name,
                                     int width_cells, int height_cells,
                                     DrawingOptionsV2 options,
                                     std::vector<DrawingMemberV2> members) {
  DrawingEntryV2 entry{};
  entry.id = id;
  entry.name = std::move(name);
  entry.width_cells = width_cells;
  entry.height_cells = height_cells;
  entry.options = options;
  entry.members = std::move(members);

  const std::array<std::uint8_t, 32> zero_tile{};
  const std::uint64_t transparent_hash =
      ayther_plane_cell_content_hash_v2(zero_tile.data());
  entry.significant_indices.reserve(entry.members.size());
  for (std::size_t i = 0; i < entry.members.size(); ++i) {
    auto &m = entry.members[i];
    if (m.content_hash == transparent_hash) {
      m.transparent = true;
    }
    if (!m.transparent) {
      entry.significant_indices.push_back(i);
    }
  }
  entry.significant_count = entry.significant_indices.size();
  if (width_cells > 0 && height_cells > 0) {
    entry.member_at.assign(static_cast<std::size_t>(width_cells) *
                               static_cast<std::size_t>(height_cells),
                           DrawingEntryV2::kNoMemberAt);
    for (std::size_t i = 0; i < entry.members.size(); ++i) {
      const auto &m = entry.members[i];
      if (m.cx < 0 || m.cy < 0 || m.cx >= width_cells || m.cy >= height_cells) {
        entry.member_at.clear(); // out of its rectangle: no lookup
        break;
      }
      std::int32_t &at =
          entry.member_at[static_cast<std::size_t>(m.cy * width_cells + m.cx)];
      at = at == DrawingEntryV2::kNoMemberAt ? static_cast<std::int32_t>(i)
                                             : DrawingEntryV2::kManyMembersAt;
    }
  }

  // IR-8.09: per corner, the layer of each significant member is 1 plus the
  // greatest layer among the members of the rectangle between it and the
  // corner, read from a running maximum over that rectangle (w x h cells).
  if (entry.width_cells > 0 && entry.height_cells > 0) {
    const auto w = static_cast<std::size_t>(entry.width_cells);
    const auto h = static_cast<std::size_t>(entry.height_cells);
    std::vector<std::size_t> grid(w * h, kNoMember);
    for (std::size_t i : entry.significant_indices) {
      const auto &m = entry.members[i];
      if (m.cx >= 0 && m.cy >= 0 && m.cx < entry.width_cells &&
          m.cy < entry.height_cells) {
        grid[static_cast<std::size_t>(m.cy) * w +
             static_cast<std::size_t>(m.cx)] = i;
      }
    }
    std::vector<std::uint32_t> layer(entry.members.size(),
                                     std::numeric_limits<std::uint32_t>::max());
    std::vector<std::uint32_t> running(w * h, 0);
    for (int corner = 0; corner < 4; ++corner) {
      const bool from_right = (corner & 1) != 0;
      const bool from_bottom = (corner & 2) != 0;
      for (std::size_t r = 0; r < h; ++r) {
        for (std::size_t c = 0; c < w; ++c) {
          const std::size_t x = from_right ? (w - 1 - c) : c;
          const std::size_t y = from_bottom ? (h - 1 - r) : r;
          const std::uint32_t left = c > 0 ? running[r * w + c - 1] : 0;
          const std::uint32_t up = r > 0 ? running[(r - 1) * w + c] : 0;
          std::uint32_t best = std::max(left, up);
          const std::size_t i = grid[y * w + x];
          if (i != kNoMember) {
            const std::uint32_t own = best + 1;
            layer[i] = std::min(layer[i], own);
            best = own;
          }
          running[r * w + c] = best;
        }
      }
    }
    entry.corner_layer_order = entry.significant_indices;
    std::stable_sort(
        entry.corner_layer_order.begin(), entry.corner_layer_order.end(),
        [&](std::size_t a, std::size_t b) { return layer[a] < layer[b]; });
    entry.corner_layer_of_order.reserve(entry.corner_layer_order.size());
    for (std::size_t i : entry.corner_layer_order) {
      entry.corner_layer_of_order.push_back(layer[i]);
    }

    // DT-13: the significant neighbours of every member, and a greedy
    // matching of the adjacent significant pairs (row-major, right first).
    entry.neighbor_first.assign(entry.members.size() + 1, 0);
    const auto at = [&](long long x, long long y) {
      if (x < 0 || y < 0 || x >= static_cast<long long>(w) ||
          y >= static_cast<long long>(h)) {
        return kNoMember;
      }
      return grid[static_cast<std::size_t>(y) * w +
                  static_cast<std::size_t>(x)];
    };
    for (std::size_t i = 0; i < entry.members.size(); ++i) {
      entry.neighbor_first[i] =
          static_cast<std::uint32_t>(entry.neighbors.size());
      const auto &m = entry.members[i];
      const bool placed = !m.transparent && m.cx >= 0 && m.cy >= 0 &&
                          m.cx < entry.width_cells && m.cy < entry.height_cells;
      if (!placed) {
        continue;
      }
      constexpr int kDx[4] = {-1, 1, 0, 0};
      constexpr int kDy[4] = {0, 0, -1, 1};
      for (int d = 0; d < 4; ++d) {
        const std::size_t j = at(m.cx + kDx[d], m.cy + kDy[d]);
        if (j != kNoMember) {
          entry.neighbors.push_back(static_cast<std::uint32_t>(j));
        }
      }
    }
    entry.neighbor_first[entry.members.size()] =
        static_cast<std::uint32_t>(entry.neighbors.size());
    // Greedy disjoint pairs and significant members of the rectangle
    // [x0, x1) x [y0, y1), row-major, right first.
    std::vector<std::uint8_t> used(w * h, 0);
    const auto rect_stats = [&](std::size_t x0, std::size_t x1, std::size_t y0,
                                std::size_t y1, std::size_t &significant,
                                std::size_t &pairs) {
      std::fill(used.begin(), used.end(), 0);
      significant = 0;
      pairs = 0;
      for (std::size_t y = y0; y < y1; ++y) {
        for (std::size_t x = x0; x < x1; ++x) {
          if (grid[y * w + x] == kNoMember) {
            continue;
          }
          ++significant;
          if (used[y * w + x] != 0) {
            continue;
          }
          if (x + 1 < x1 && grid[y * w + x + 1] != kNoMember &&
              used[y * w + x + 1] == 0) {
            used[y * w + x] = used[y * w + x + 1] = 1;
            ++pairs;
          } else if (y + 1 < y1 && grid[(y + 1) * w + x] != kNoMember &&
                     used[(y + 1) * w + x] == 0) {
            used[y * w + x] = used[(y + 1) * w + x] = 1;
            ++pairs;
          }
        }
      }
    };
    std::size_t full_significant = 0;
    rect_stats(0, w, 0, h, full_significant, entry.disjoint_pairs);
    entry.corner_significant.assign(4 * w * h, 0);
    entry.corner_disjoint_pairs.assign(4 * w * h, 0);
    for (std::size_t c = 0; c < 4; ++c) {
      const bool right = (c & 1U) != 0;
      const bool bottom = (c & 2U) != 0;
      for (std::size_t ey = 1; ey <= h; ++ey) {
        for (std::size_t ex = 1; ex <= w; ++ex) {
          std::size_t sig = 0;
          std::size_t pairs = 0;
          rect_stats(right ? w - ex : 0, right ? w : ex, bottom ? h - ey : 0,
                     bottom ? h : ey, sig, pairs);
          const std::size_t at = (c * h + ey - 1) * w + ex - 1;
          entry.corner_significant[at] =
              static_cast<std::uint16_t>(std::min<std::size_t>(sig, 0xFFFFU));
          entry.corner_disjoint_pairs[at] =
              static_cast<std::uint16_t>(std::min<std::size_t>(pairs, 0xFFFFU));
          const bool quorum = entry.options.quorum_enabled &&
                              entry.options.quorum_percent < 100;
          const std::size_t allowed =
              (quorum && sig != 0)
                  ? sig -
                        ayther_quorum_required(static_cast<std::uint32_t>(sig),
                                               entry.options.quorum_percent)
                  : 0U;
          if (sig != 0 && pairs <= allowed) {
            if (ex == w && ey == h) {
              entry.fallback_everywhere = true;
            }
            add_band(entry.fallback_bands, ex < w ? ex : kNoBandSize,
                     ey < h ? ey : kNoBandSize);
          }
        }
      }
    }
    // Splits by the plane's wrap: the first `a` and the last `b` rows (or
    // columns), a + b < size, each with the same span on the other axis:
    // all of it, or a prefix or suffix of k cells.
    const bool quorum =
        entry.options.quorum_enabled && entry.options.quorum_percent < 100;
    const auto uncovered = [&](std::size_t sig, std::size_t pairs) {
      if (sig == 0) {
        return false;
      }
      const std::size_t allowed =
          quorum ? sig - ayther_quorum_required(static_cast<std::uint32_t>(sig),
                                                entry.options.quorum_percent)
                 : 0U;
      return pairs <= allowed;
    };
    const auto table = [&](std::size_t c, std::size_t ex, std::size_t ey,
                           std::size_t &sig, std::size_t &pairs) {
      const std::size_t at = (c * h + ey - 1) * w + ex - 1;
      sig += entry.corner_significant[at];
      pairs += entry.corner_disjoint_pairs[at];
    };
    // Rows split (first a rows at the bottom of the screen, last b at the
    // top); the column span is all (k = w, corner bit 0 either way) or a
    // prefix (left corners) or suffix (right corners) of k columns.
    for (std::size_t a = 1; a + 1 < h; ++a) {
      for (std::size_t b = 1; a + b < h; ++b) {
        for (std::size_t k = 1; k <= w; ++k) {
          for (std::size_t right = 0; right < (k == w ? 1U : 2U); ++right) {
            std::size_t sig = 0;
            std::size_t pairs = 0;
            table(right, k, a, sig, pairs);     // top rows: corners 0/1
            table(2 + right, k, b, sig, pairs); // bottom rows: corners 2/3
            if (uncovered(sig, pairs)) {
              add_band(entry.split_bands_rows, k < w ? k : kNoBandSize,
                       std::max(a, b));
            }
          }
        }
      }
    }
    for (std::size_t a = 1; a + 1 < w; ++a) {
      for (std::size_t b = 1; a + b < w; ++b) {
        for (std::size_t k = 1; k <= h; ++k) {
          for (std::size_t bottom = 0; bottom < (k == h ? 1U : 2U); ++bottom) {
            std::size_t sig = 0;
            std::size_t pairs = 0;
            table(2 * bottom, a, k, sig, pairs);     // left columns
            table(2 * bottom + 1, b, k, sig, pairs); // right columns
            if (uncovered(sig, pairs)) {
              add_band(entry.split_bands_columns, std::max(a, b),
                       k < h ? k : kNoBandSize);
            }
          }
        }
      }
    }
  }
  return entry;
}

namespace {

[[nodiscard]] constexpr std::uint64_t
pair_key(std::uint64_t first, std::uint64_t second, bool right) noexcept {
  const std::uint64_t mixed =
      (first * 0x9E3779B97F4A7C15ULL) ^
      ((second << 31U) | (second >> 33U)) * 0xC2B2AE3D27D4EB4FULL;
  return right ? mixed : ~mixed;
}

} // namespace

DrawingPairIndexV2::DrawingPairIndexV2(const DrawingCatalogV2 &catalog) {
  const auto &entries = catalog.entries();
  {
    std::unordered_map<std::uint64_t, std::uint32_t> ids;
    member_first_.reserve(entries.size() + 1);
    for (const DrawingEntryV2 &entry : entries) {
      member_first_.push_back(static_cast<std::uint32_t>(member_ids_.size()));
      for (const DrawingMemberV2 &m : entry.members) {
        const auto [it, added] = ids.try_emplace(
            m.content_hash, static_cast<std::uint32_t>(member_hashes_.size()));
        if (added) {
          member_hashes_.push_back(m.content_hash);
        }
        member_ids_.push_back(it->second);
      }
    }
    member_first_.push_back(static_cast<std::uint32_t>(member_ids_.size()));
  }
  for (std::size_t e = 0; e < entries.size(); ++e) {
    const DrawingEntryV2 &entry = entries[e];
    if (entry.neighbor_first.size() != entry.members.size() + 1) {
      continue;
    }
    const int passes = entry.options.allow_mirror ? 2 : 1;
    for (int mp = 0; mp < passes; ++mp) {
      const bool mirrored = mp == 1;
      for (std::size_t i : entry.significant_indices) {
        const auto &a = entry.members[i];
        const int acx = mirrored ? entry.width_cells - 1 - a.cx : a.cx;
        for (std::uint32_t k = entry.neighbor_first[i];
             k < entry.neighbor_first[i + 1]; ++k) {
          const auto &b = entry.members[entry.neighbors[k]];
          const int bcx = mirrored ? entry.width_cells - 1 - b.cx : b.cx;
          // Each pair once, from its left or upper member.
          const bool right = bcx == acx + 1 && b.cy == a.cy;
          const bool down = bcx == acx && b.cy == a.cy + 1;
          if (!right && !down) {
            continue;
          }
          by_key_[pair_key(a.content_hash, b.content_hash, right)].push_back(
              DrawingPairRefV2{static_cast<std::uint32_t>(e),
                               static_cast<std::int16_t>(acx),
                               static_cast<std::int16_t>(a.cy), mirrored});
        }
      }
    }
  }
}

std::span<const DrawingPairRefV2>
DrawingPairIndexV2::find(std::uint64_t first, std::uint64_t second,
                         bool right) const noexcept {
  const auto it = by_key_.find(pair_key(first, second, right));
  if (it == by_key_.end()) {
    return {};
  }
  return it->second;
}

FrameCellIndexV2::FrameCellIndexV2(const FrameObservation &obs, int plane_w_a,
                                   int plane_h_a, int plane_w_b, int plane_h_b)
    : obs_(&obs), plane_w_{plane_w_a, plane_w_b},
      plane_h_{plane_h_a, plane_h_b} {
  for (int p = 0; p < 2; ++p) {
    grid_[p].assign(static_cast<std::size_t>(std::max(plane_w_[p], 0)) *
                        static_cast<std::size_t>(std::max(plane_h_[p], 0)),
                    kNoCell);
  }
  by_hash_.reserve(obs.cells.size());
  for (std::size_t i = 0; i < obs.cells.size(); ++i) {
    const auto &c = obs.cells[i];
    if (c.plane > 1) {
      continue;
    }
    const int pw = plane_width(c.plane);
    const int ph = plane_height(c.plane);
    const int px = wrap_coord(c.plane_x, pw);
    const int py = wrap_coord(c.plane_y, ph);
    auto &grid = grid_[c.plane];
    const std::size_t slot =
        static_cast<std::size_t>(py) * static_cast<std::size_t>(pw) +
        static_cast<std::size_t>(px);
    if (slot < grid.size() && (grid[slot] == kNoCell ||
                               (c.visible && !obs.cells[grid[slot]].visible))) {
      grid[slot] = static_cast<std::uint32_t>(i);
    }

    if (c.visible && !c.transparent) {
      by_hash_[c.content_hash].push_back(i);
    }
  }

  // DT-13: one scroll per plane, read from its first cell, then checked.
  bool seen[2] = {false, false};
  uniform_[0] = uniform_[1] = true;
  for (const auto &c : obs.cells) {
    if (c.plane > 1 || !uniform_[c.plane]) {
      continue;
    }
    const int pw = plane_width(c.plane) * kCellPx;
    const int ph = plane_height(c.plane) * kCellPx;
    if (pw <= 0 || ph <= 0) {
      uniform_[c.plane] = false;
      continue;
    }
    if (!seen[c.plane]) {
      seen[c.plane] = true;
      scroll_x_[c.plane] = wrap_coord(c.plane_x * kCellPx - c.screen_x, pw);
      scroll_y_[c.plane] = wrap_coord(c.plane_y * kCellPx - c.screen_y, ph);
    }
    const auto on_screen = [](int v, int size) {
      return v >= size - kCellPx ? v - size : v;
    };
    if (c.deformed ||
        on_screen(wrap_coord(c.plane_x * kCellPx - scroll_x_[c.plane], pw),
                  pw) != c.screen_x ||
        on_screen(wrap_coord(c.plane_y * kCellPx - scroll_y_[c.plane], ph),
                  ph) != c.screen_y) {
      uniform_[c.plane] = false;
    }
  }
  uniform_[0] = uniform_[0] && seen[0];
  uniform_[1] = uniform_[1] && seen[1];

  // DT-14 (IR-8.18): edge rank of every cell, and each hash's cells in
  // increasing rank (stable), so the fallback stops at its Drawing's reach.
  const int aw = obs.mode.active_width;
  const int ah = obs.mode.active_height;
  const auto floor_div8 = [](int v) { return v >= 0 ? v / 8 : -((7 - v) / 8); };
  const auto axis_rank = [&](int v, int active) {
    return std::max(
        0, std::min(floor_div8(v) + 1, floor_div8(active - kCellPx - v) + 1));
  };
  edge_rank_.assign(obs.cells.size(), 0);
  for (std::size_t i = 0; i < obs.cells.size(); ++i) {
    const auto &c = obs.cells[i];
    if (c.plane > 1 || !uniform_[c.plane] ||
        (c.plane == 0 && !obs.window.empty())) {
      continue;
    }
    const int rank =
        std::min(axis_rank(c.screen_x, aw), axis_rank(c.screen_y, ah));
    edge_rank_[i] = static_cast<std::uint16_t>(std::min(rank, 0xFFFE));
  }
  for (auto &[hash, cells] : by_hash_) {
    std::stable_sort(cells.begin(), cells.end(),
                     [&](std::size_t a, std::size_t b) {
                       return edge_rank_[a] < edge_rank_[b];
                     });
  }
}

std::span<const std::size_t>
FrameCellIndexV2::cells_with_hash(std::uint64_t content_hash) const noexcept {
  const auto it = by_hash_.find(content_hash);
  if (it == by_hash_.end()) {
    return {};
  }
  return it->second;
}

const ObservedCellV2 *
FrameCellIndexV2::find_at(std::uint8_t plane, int plane_x, int plane_y,
                          std::size_t *out_cell_index) const noexcept {
  if (obs_ == nullptr || plane > 1) {
    return nullptr;
  }
  const int px = wrap_coord(plane_x, plane_width(plane));
  const int py = wrap_coord(plane_y, plane_height(plane));
  const auto &grid = grid_[plane];
  const std::size_t slot = static_cast<std::size_t>(py) *
                               static_cast<std::size_t>(plane_width(plane)) +
                           static_cast<std::size_t>(px);
  if (slot >= grid.size() || grid[slot] == kNoCell) {
    return nullptr;
  }
  if (out_cell_index != nullptr) {
    *out_cell_index = grid[slot];
  }
  return &obs_->cells[grid[slot]];
}

namespace {

/// The cells of each member's content in the frame: through the catalog's
/// dense ids when given (DT-14), else through the index's hash map.
struct MemberOccsV2 {
  const FrameCellIndexV2 *index = nullptr;
  const std::uint32_t *ids = nullptr;
  std::span<const std::span<const std::size_t>> by_id;
  /// DT-14 (IR-8.19): the cells the anchors walk, when the frame only
  /// re-evaluates a zone; empty means all of them. The anchor choice still
  /// uses the whole frame's frequencies (`of`).
  std::span<const std::span<const std::size_t>> walk_by_id = {};
  [[nodiscard]] std::span<const std::size_t>
  of(const DrawingEntryV2 &entry, std::size_t member) const noexcept {
    return ids != nullptr
               ? by_id[ids[member]]
               : index->cells_with_hash(entry.members[member].content_hash);
  }
  [[nodiscard]] std::span<const std::size_t>
  walk(const DrawingEntryV2 &entry, std::size_t member) const noexcept {
    return ids != nullptr && !walk_by_id.empty() ? walk_by_id[ids[member]]
                                                 : of(entry, member);
  }
};

std::vector<std::size_t>
select_anchor_members_impl(const DrawingEntryV2 &entry, const MemberOccsV2 &occ,
                           const MatchTuningV2 &tuning);

} // namespace

std::vector<std::size_t> select_anchor_members_v2(const DrawingEntryV2 &entry,
                                                  const FrameCellIndexV2 &index,
                                                  const MatchTuningV2 &tuning) {
  return select_anchor_members_impl(entry, MemberOccsV2{&index, nullptr, {}},
                                    tuning);
}

namespace {

std::vector<std::size_t>
select_anchor_members_impl(const DrawingEntryV2 &entry, const MemberOccsV2 &occ,
                           const MatchTuningV2 &tuning) {
  // Each member's frequency in the frame is read once (DT-13, IR-8.15).
  struct Candidate {
    std::size_t member;
    std::size_t frequency;
  };
  std::vector<Candidate> found;
  found.reserve(entry.members.size());
  const auto consider = [&](std::size_t idx) {
    const std::size_t n = occ.of(entry, idx).size();
    if (n != 0) {
      found.push_back(Candidate{idx, n});
    }
  };
  if (tuning.skip_transparent_anchors) {
    for (std::size_t idx : entry.significant_indices) {
      consider(idx);
    }
  } else {
    for (std::size_t idx = 0; idx < entry.members.size(); ++idx) {
      consider(idx);
    }
  }
  if (found.empty()) {
    return {};
  }

  if (tuning.least_frequent_anchor) {
    std::stable_sort(found.begin(), found.end(),
                     [](const Candidate &a, const Candidate &b) {
                       return a.frequency < b.frequency;
                     });
  }
  std::vector<std::size_t> candidates;
  candidates.reserve(found.size());
  for (const Candidate &c : found) {
    candidates.push_back(c.member);
  }

  const bool use_quorum =
      entry.options.quorum_enabled && entry.options.quorum_percent < 100;
  if (!use_quorum) {
    candidates.resize(1);
    return candidates;
  }

  const std::uint32_t req = ayther_quorum_required(
      static_cast<std::uint32_t>(entry.significant_count),
      entry.options.quorum_percent);
  const std::size_t k = (entry.significant_count >= req)
                            ? (entry.significant_count - req + 1U)
                            : 1U;
  if (candidates.size() > k) {
    candidates.resize(k);
  }
  return candidates;
}

/// A placement proposed by a pair of adjacent members (DT-13).
struct PairSeedV2 {
  std::uint32_t entry = 0;
  std::uint8_t plane = 0;
  bool mirrored = false;
  int origin_px = 0;
  int origin_py = 0;
  int origin_sx = 0;
  int origin_sy = 0;
};

/// The plane positions whose state changed since the previous frame (DT-14,
/// IR-8.19), with a summed-area table per plane to test a wrapped rectangle.
struct DirtyZoneV2 {
  int w[2] = {0, 0};
  int h[2] = {0, 0};
  std::vector<std::uint32_t> sat[2]; // (h + 1) x (w + 1)

  std::vector<std::uint8_t> changed[2];    // by plane position
  std::vector<std::uint32_t> positions[2]; // the changed ones

  void build(int plane, int pw, int ph, const std::vector<std::uint8_t> &d) {
    w[plane] = pw;
    h[plane] = ph;
    changed[plane] = d;
    positions[plane].clear();
    for (std::size_t i = 0; i < d.size(); ++i) {
      if (d[i] != 0) {
        positions[plane].push_back(static_cast<std::uint32_t>(i));
      }
    }
    auto &t = sat[plane];
    t.assign(
        static_cast<std::size_t>(pw + 1) * static_cast<std::size_t>(ph + 1), 0);
    const auto at = [&](int x, int y) -> std::uint32_t & {
      return t[static_cast<std::size_t>(y) * static_cast<std::size_t>(pw + 1) +
               static_cast<std::size_t>(x)];
    };
    for (int y = 0; y < ph; ++y) {
      for (int x = 0; x < pw; ++x) {
        at(x + 1, y + 1) = d[static_cast<std::size_t>(y * pw + x)] +
                           at(x, y + 1) + at(x + 1, y) - at(x, y);
      }
    }
  }
  [[nodiscard]] std::uint32_t sum(int plane, int x0, int y0, int x1,
                                  int y1) const noexcept {
    const auto &t = sat[plane];
    const std::size_t stride = static_cast<std::size_t>(w[plane] + 1);
    const auto at = [&](int x, int y) {
      return t[static_cast<std::size_t>(y) * stride +
               static_cast<std::size_t>(x)];
    };
    return at(x1, y1) - at(x0, y1) - at(x1, y0) + at(x0, y0);
  }
  /// True when the rectangle of `rw` x `rh` plane cells at (x, y), wrapped
  /// on the plane, holds a changed position.
  [[nodiscard]] bool rect_dirty(std::uint8_t plane, int x, int y, int rw,
                                int rh) const noexcept {
    if (plane > 1 || w[plane] <= 0 || h[plane] <= 0) {
      return false;
    }
    const auto ranges = [](int v, int len, int size, int out[4]) {
      if (len >= size) {
        out[0] = 0;
        out[1] = size;
        return 1;
      }
      v = wrap_coord(v, size);
      if (v + len <= size) {
        out[0] = v;
        out[1] = v + len;
        return 1;
      }
      out[0] = v;
      out[1] = size;
      out[2] = 0;
      out[3] = v + len - size;
      return 2;
    };
    int xs[4];
    int ys[4];
    const int nx = ranges(x, rw, w[plane], xs);
    const int ny = ranges(y, rh, h[plane], ys);
    for (int i = 0; i < nx; ++i) {
      for (int j = 0; j < ny; ++j) {
        if (sum(plane, xs[2 * i], ys[2 * j], xs[2 * i + 1], ys[2 * j + 1]) !=
            0) {
          return true;
        }
      }
    }
    return false;
  }
};

/// The placements a Drawing already tried this frame: one bit per plane
/// position and orientation, cleared word by word (DT-14). Reused across
/// calls on a thread, so a call allocates nothing.
struct TriedSetV2 {
  std::vector<std::uint64_t> bits;
  std::vector<std::uint32_t> touched;
  std::size_t base1 = 0;
  int pw[2] = {0, 0};
  int ph[2] = {0, 0};

  void reset(const FrameCellIndexV2 &index) {
    for (const std::uint32_t w : touched) {
      bits[w] = 0;
    }
    touched.clear();
    std::size_t total = 0;
    for (std::uint8_t p = 0; p < 2; ++p) {
      pw[p] = std::max(index.plane_width(p), 1);
      ph[p] = std::max(index.plane_height(p), 1);
      if (p == 0) {
        base1 = 2U * static_cast<std::size_t>(pw[0]) *
                static_cast<std::size_t>(ph[0]);
        total = base1;
      } else {
        total += 2U * static_cast<std::size_t>(pw[1]) *
                 static_cast<std::size_t>(ph[1]);
      }
    }
    const std::size_t words = (total + 63U) / 64U;
    if (bits.size() < words) {
      bits.resize(words, 0);
    }
  }
  /// True the first time a placement is seen.
  bool insert(std::uint8_t plane, int px, int py, bool mirrored) {
    const int p = plane == 1 ? 1 : 0;
    const std::size_t bit = (p == 1 ? base1 : 0U) +
                            ((static_cast<std::size_t>(mirrored ? 1 : 0) *
                                  static_cast<std::size_t>(ph[p]) +
                              static_cast<std::size_t>(wrap_coord(py, ph[p]))) *
                                 static_cast<std::size_t>(pw[p]) +
                             static_cast<std::size_t>(wrap_coord(px, pw[p])));
    const std::size_t w = bit / 64U;
    const std::uint64_t mask = 1ULL << (bit % 64U);
    if ((bits[w] & mask) != 0) {
      return false;
    }
    if (bits[w] == 0) {
      touched.push_back(static_cast<std::uint32_t>(w));
    }
    bits[w] |= mask;
    return true;
  }
};

/// The screen origin of a placement: from its first visible significant
/// member, in member order (R-18, DT-13). False if none is visible.
bool placement_screen_origin(const DrawingEntryV2 &entry,
                             const FrameCellIndexV2 &index, std::uint8_t plane,
                             int origin_px, int origin_py, bool mirrored,
                             int &origin_sx, int &origin_sy) {
  for (std::size_t i : entry.significant_indices) {
    const auto &m = entry.members[i];
    const int mcx = mirrored ? (entry.width_cells - 1 - m.cx) : m.cx;
    const ObservedCellV2 *c =
        index.find_at(plane, origin_px + mcx, origin_py + m.cy);
    if (c != nullptr && c->visible) {
      origin_sx = c->screen_x - mcx * kCellPx;
      origin_sy = c->screen_y - m.cy * kCellPx;
      return true;
    }
  }
  return false;
}

/// match_drawing_v2, and its DT-13 form (`pair_mode`): the seeds are tried
/// first, and the anchors only try the placements no pair can find: those
/// where the anchor has no neighbour of matching content and, when a matching
/// pair is certain on a fully visible placement, those not fully visible.
std::optional<DrawingMatchResultV2>
match_drawing_impl(const DrawingEntryV2 &entry, const FrameCellIndexV2 &index,
                   std::span<const std::uint8_t> consumed_cells,
                   DrawingEvalStatsV2 *stats, const MatchTuningV2 &tuning,
                   std::span<const PairSeedV2> seeds, bool pair_mode,
                   const MemberOccsV2 &occ, const DirtyZoneV2 *dirty = nullptr,
                   std::vector<DrawingMatchStateV2::Passing> *passing = nullptr,
                   bool anchors_idle = false,
                   std::span<const DrawingMatchStateV2::Passing> stored = {}) {
  if (entry.significant_count == 0 ||
      consumed_cells.size() != index.cell_count()) {
    return std::nullopt;
  }

  // `anchors_idle`: no anchor occurrence to walk (DT-14), so the anchors,
  // primary or secondary, would try nothing.
  const bool run_anchors =
      (!pair_mode || tuning.pair_fallback) && !anchors_idle;
  const auto anchors = run_anchors
                           ? select_anchor_members_impl(entry, occ, tuning)
                           : std::vector<std::size_t>{};
  if (anchors.empty() && seeds.empty()) {
    return std::nullopt;
  }

  const int mirror_pass_count = entry.options.allow_mirror ? 2 : 1;
  thread_local TriedSetV2 tried;
  tried.reset(index);
  std::optional<DrawingMatchResultV2> best;
  thread_local PlacementEvalOutput eval_out;

  // True when a selected anchor of the placement lies off screen or under
  // the Window (the rule evaluate_placement_impl excuses).
  const auto an_anchor_not_visible = [&](std::uint8_t plane, int origin_px,
                                         int origin_py, bool mirrored) {
    for (std::size_t anchor_idx : anchors) {
      const auto &a = entry.members[anchor_idx];
      const int acx = mirrored ? (entry.width_cells - 1 - a.cx) : a.cx;
      const ObservedCellV2 *cell =
          index.find_at(plane, origin_px + acx, origin_py + a.cy);
      if (cell == nullptr ||
          (!cell->visible &&
           (cell->visibility_reason == CellVisibilityReason::OffScreen ||
            cell->visibility_reason == CellVisibilityReason::Window))) {
        return true;
      }
    }
    return false;
  };

  // True when every cell of the placement is on screen and out of the
  // Window, by the rule of build_plane_cells_v2: then all its members are
  // visible, and so are the selected anchors. Arithmetic only.
  const FrameObservation *obs = index.observation();
  const auto fully_on_screen = [&](std::uint8_t plane, int origin_sx,
                                   int origin_sy) {
    if (obs == nullptr) {
      return false;
    }
    const int w = entry.width_cells * kCellPx;
    const int h = entry.height_cells * kCellPx;
    const bool in_area = origin_sx + kCellPx > 0 &&
                         origin_sx + w - kCellPx < obs->mode.active_width &&
                         origin_sy + kCellPx > 0 &&
                         origin_sy + h - kCellPx < obs->mode.active_height;
    return in_area &&
           (plane != 0 || !obs->window.overlaps(origin_sx, origin_sy, w, h));
  };

  // DT-14 (IR-8.17): a placement that did not pass on the previous frame
  // (not in `stored`) can pass now only if one of its significant members
  // at a changed position helps now: its cell is missing, excused (off
  // screen or under the Window) or holds its content. Otherwise those
  // members fail now; without quorum one failure fails it, and with quorum
  // and a fixed palette the matched cannot grow while the visible cannot
  // shrink. With quorum and a free palette a changed member can stop
  // fixing the palette, so those Drawings are always evaluated.
  const bool can_discard =
      dirty != nullptr && !entry.member_at.empty() &&
      !(entry.options.quorum_enabled && entry.options.quorum_percent < 100 &&
        entry.options.free_palette);
  const auto was_passing = [&](std::uint8_t plane, int origin_px, int origin_py,
                               bool mirrored) {
    for (const auto &pp : stored) {
      if (pp.plane == plane && pp.mirrored == mirrored &&
          pp.origin_px == origin_px && pp.origin_py == origin_py) {
        return true;
      }
    }
    return false;
  };
  const auto may_pass_now = [&](std::uint8_t plane, int origin_px,
                                int origin_py, bool mirrored) {
    const int pw = index.plane_width(plane);
    const int ph = index.plane_height(plane);
    const int w = entry.width_cells;
    const int h = entry.height_cells;
    if (plane > 1 || w > pw || h > ph) {
      return true;
    }
    const auto helps = [&](int x, int y) {
      const int dx = wrap_coord(x - origin_px, pw);
      const int dy = wrap_coord(y - origin_py, ph);
      if (dx >= w || dy >= h) {
        return false;
      }
      const int cx = mirrored ? w - 1 - dx : dx;
      const std::int32_t mi =
          entry.member_at[static_cast<std::size_t>(dy * w + cx)];
      if (mi == DrawingEntryV2::kNoMemberAt) {
        return false;
      }
      if (mi == DrawingEntryV2::kManyMembersAt) {
        return true;
      }
      const DrawingMemberV2 &m = entry.members[static_cast<std::size_t>(mi)];
      if (m.transparent) {
        return false; // never read by the evaluation
      }
      const ObservedCellV2 *cell = index.find_at(plane, x, y);
      if (cell == nullptr) {
        return true;
      }
      if (!cell->visible) {
        return cell->visibility_reason == CellVisibilityReason::OffScreen ||
               cell->visibility_reason == CellVisibilityReason::Window;
      }
      return cell->content_hash == m.content_hash;
    };
    const auto &list = dirty->positions[plane];
    if (list.size() < static_cast<std::size_t>(w * h)) {
      for (const std::uint32_t at : list) {
        if (helps(static_cast<int>(at) % pw, static_cast<int>(at) / pw)) {
          return true;
        }
      }
      return false;
    }
    const auto &changed = dirty->changed[plane];
    for (int dy = 0; dy < h; ++dy) {
      const int y = wrap_coord(origin_py + dy, ph);
      for (int dx = 0; dx < w; ++dx) {
        const int x = wrap_coord(origin_px + dx, pw);
        if (changed[static_cast<std::size_t>(y * pw + x)] != 0 && helps(x, y)) {
          return true;
        }
      }
    }
    return false;
  };

  // Try one placement: once, then keep it if it is the best so far.
  const auto try_placement = [&](std::uint8_t plane, int origin_px,
                                 int origin_py, int origin_sx, int origin_sy,
                                 bool mirrored) {
    // DT-14 (IR-8.19): only the placements touching a changed position.
    if (dirty != nullptr &&
        !dirty->rect_dirty(plane, origin_px, origin_py, entry.width_cells,
                           entry.height_cells)) {
      return;
    }
    if (!tried.insert(plane, origin_px, origin_py, mirrored)) {
      return;
    }
    if (can_discard && !was_passing(plane, origin_px, origin_py, mirrored) &&
        !may_pass_now(plane, origin_px, origin_py, mirrored)) {
      return;
    }
    // The screen position comes from the first visible significant member,
    // in member order, not from the cell that proposed the placement: across
    // the plane's wrap the visible members disagree, and the result must not
    // depend on which anchor or pair found it (R-18, DT-13). The proposer is
    // a visible significant member, so there is always one.
    placement_screen_origin(entry, index, plane, origin_px, origin_py, mirrored,
                            origin_sx, origin_sy);
    evaluate_placement_impl(entry, index, plane, origin_px, origin_py,
                            origin_sx, origin_sy, mirrored, consumed_cells, {},
                            false, stats, eval_out, tuning.early_exit);
    if (eval_out.aborted_early) {
      return;
    }
    const MatchResultKind kind = classify_match(
        eval_out.matched_count, eval_out.visible_count, entry.options);
    if (kind == MatchResultKind::None) {
      return;
    }
    DrawingMatchResultV2 cand{};
    cand.kind = kind;
    cand.element_id = entry.id;
    cand.plane = plane;
    cand.origin_px = origin_px;
    cand.origin_py = origin_py;
    cand.screen_x = origin_sx;
    cand.screen_y = origin_sy;
    cand.mirrored = mirrored;
    cand.matched_count = eval_out.matched_count;
    cand.visible_count = eval_out.visible_count;
    cand.area_cells = entry.area_cells();
    cand.matched_cell_indices = eval_out.matched_cells;
    if (passing != nullptr) {
      passing->push_back(DrawingMatchStateV2::Passing{
          plane, mirrored, kind, origin_px, origin_py,
          static_cast<std::uint32_t>(eval_out.matched_count),
          static_cast<std::uint32_t>(eval_out.visible_count)});
    }
    if (!best.has_value() || is_better_match(cand, *best)) {
      best = std::move(cand);
    }
  };

  if (stats != nullptr) {
    stats->pair_seeds += seeds.size();
  }
  for (const PairSeedV2 &seed : seeds) {
    try_placement(seed.plane, seed.origin_px, seed.origin_py, seed.origin_sx,
                  seed.origin_sy, seed.mirrored);
  }

  // DT-13 (IR-8.15): with one scroll on the plane, the visible part of a
  // placement follows from its position. When that part is a rectangle R at
  // a corner of the Drawing (no Window on plane A), the visible significant
  // members are those of R: the others are off screen and excused, or fail,
  // which only lowers what may fail in R (n - required(n) grows by at most 1
  // per member). A recognized placement fails at most v - required(v) of the
  // v members of R; with more disjoint pairs in R than that, one pair matches
  // whole and the seeds already hold the placement.
  const bool quorum_rule =
      entry.options.quorum_enabled && entry.options.quorum_percent < 100;
  const FrameObservation *obs_for_rect = index.observation();
  const bool rect_tables =
      pair_mode && obs_for_rect != nullptr &&
      entry.corner_significant.size() ==
          4U * static_cast<std::size_t>(entry.area_cells());
  // The visible range [first, last] of `cells` plane cells from `origin`
  // along one axis; false unless it is one range touching an end.
  const auto visible_range = [](int origin, int cells, int plane_cells,
                                int scroll, int active, int &first, int &last) {
    const int size = plane_cells * kCellPx;
    first = -1;
    last = -1;
    bool closed = false;
    int v = wrap_coord(origin * kCellPx - scroll, size);
    if (v >= size - kCellPx) {
      v -= size;
    }
    for (int r = 0; r < cells; ++r, v += kCellPx) {
      if (v >= size - kCellPx) {
        v -= size;
      }
      const bool visible = v + kCellPx > 0 && v < active;
      if (visible) {
        if (closed) {
          return false; // two separate visible ranges
        }
        if (first < 0) {
          first = r;
        }
        last = r;
      } else if (first >= 0) {
        closed = true;
      }
    }
    return first < 0 || first == 0 || last == cells - 1;
  };
  const auto pairs_cover = [&](std::uint8_t plane, int origin_px, int origin_py,
                               bool mirrored) {
    if (!rect_tables || !index.uniform_scroll(plane) ||
        (plane == 0 && !obs_for_rect->window.empty())) {
      return false;
    }
    int x0 = 0;
    int x1 = 0;
    int y0 = 0;
    int y1 = 0;
    if (!visible_range(origin_px, entry.width_cells, index.plane_width(plane),
                       index.scroll_x(plane), obs_for_rect->mode.active_width,
                       x0, x1) ||
        !visible_range(origin_py, entry.height_cells, index.plane_height(plane),
                       index.scroll_y(plane), obs_for_rect->mode.active_height,
                       y0, y1)) {
      return false;
    }
    if (x0 < 0 || y0 < 0) {
      return true; // nothing visible: never recognized
    }
    // The rectangle in Drawing coordinates (the mirror flips x).
    const bool right = mirrored ? (x1 < entry.width_cells - 1) : (x0 > 0);
    const bool bottom = y0 > 0;
    const std::size_t ex = static_cast<std::size_t>(x1 - x0 + 1);
    const std::size_t ey = static_cast<std::size_t>(y1 - y0 + 1);
    const std::size_t corner = (right ? 1U : 0U) | (bottom ? 2U : 0U);
    const std::size_t at =
        (corner * static_cast<std::size_t>(entry.height_cells) + ey - 1) *
            static_cast<std::size_t>(entry.width_cells) +
        ex - 1;
    const std::size_t v = entry.corner_significant[at];
    if (v == 0) {
      return true;
    }
    const std::size_t allowed =
        quorum_rule ? v - ayther_quorum_required(static_cast<std::uint32_t>(v),
                                                 entry.options.quorum_percent)
                    : 0U;
    return entry.corner_disjoint_pairs[at] > allowed;
  };

  // DT-13 (IR-8.15): an anchor cell farther from the screen edges than any
  // uncovered rectangle reaches cannot need the fallback. A Drawing that may
  // show on both sides of the plane's wrap reaches its whole size from the
  // edges (the two parts touch opposite edges).
  const auto outside_band = [&](const ObservedCellV2 &ac) {
    if (!rect_tables || entry.fallback_everywhere ||
        !index.uniform_scroll(ac.plane) ||
        (ac.plane == 0 && !obs_for_rect->window.empty())) {
      return false;
    }
    const int aw = obs_for_rect->mode.active_width;
    const int ah = obs_for_rect->mode.active_height;
    // A Drawing about as large as the screen can show only its middle.
    if (entry.width_cells * kCellPx > aw - kCellPx ||
        entry.height_cells * kCellPx > ah - kCellPx) {
      return false;
    }
    // Within `n` cells of the near or far edge of an axis.
    const auto near = [](int v, int active, std::uint16_t n) {
      if (n == DrawingEntryV2::kNoBand) {
        return true;
      }
      return v < n * kCellPx || v > active - n * kCellPx - kCellPx;
    };
    const auto any_near =
        [&](const std::vector<DrawingEntryV2::FallbackBandV2> &bands) {
          for (const auto &b : bands) {
            if (near(ac.screen_x, aw, b.x) && near(ac.screen_y, ah, b.y)) {
              return true;
            }
          }
          return false;
        };
    if (any_near(entry.fallback_bands)) {
      return false;
    }
    if (index.plane_height(ac.plane) * kCellPx <
            ah + entry.height_cells * kCellPx + kCellPx &&
        any_near(entry.split_bands_rows)) {
      return false;
    }
    if (index.plane_width(ac.plane) * kCellPx <
            aw + entry.width_cells * kCellPx + kCellPx &&
        any_near(entry.split_bands_columns)) {
      return false;
    }
    return true;
  };

  // DT-13: true when a significant neighbour of `member` holds its content at
  // the placement in a cell a pair can use; then the pair proposes it.
  const auto has_matching_neighbor = [&](std::size_t member, std::uint8_t plane,
                                         int origin_px, int origin_py,
                                         bool mirrored) {
    if (entry.neighbor_first.size() != entry.members.size() + 1) {
      return false;
    }
    for (std::uint32_t k = entry.neighbor_first[member];
         k < entry.neighbor_first[member + 1]; ++k) {
      const auto &b = entry.members[entry.neighbors[k]];
      const int bcx = mirrored ? (entry.width_cells - 1 - b.cx) : b.cx;
      std::size_t cell_idx = 0;
      const ObservedCellV2 *cell =
          index.find_at(plane, origin_px + bcx, origin_py + b.cy, &cell_idx);
      if (cell != nullptr && cell->visible && !cell->transparent &&
          cell->content_hash == b.content_hash &&
          consumed_cells[cell_idx] == 0) {
        return true;
      }
    }
    return false;
  };

  // DT-14 (IR-8.18): the largest edge rank `outside_band` can keep. A cell
  // of higher rank is outside every band (it needs n_x <= x and n_y <= y,
  // so min(n_x, n_y) <= min(x, y)); the cells of each hash come in
  // increasing rank, so the fallback stops at the first one.
  std::uint32_t reach = 0xFFFFFFFFU;
  if (rect_tables && !entry.fallback_everywhere &&
      entry.width_cells * kCellPx <=
          obs_for_rect->mode.active_width - kCellPx &&
      entry.height_cells * kCellPx <=
          obs_for_rect->mode.active_height - kCellPx) {
    const int aw = obs_for_rect->mode.active_width;
    const int ah = obs_for_rect->mode.active_height;
    reach = 0;
    const auto widen =
        [&](const std::vector<DrawingEntryV2::FallbackBandV2> &bands) {
          for (const auto &b : bands) {
            reach = std::max<std::uint32_t>(reach, std::min(b.x, b.y));
          }
        };
    widen(entry.fallback_bands);
    for (std::uint8_t pl = 0; pl < 2; ++pl) {
      if (index.plane_height(pl) * kCellPx <
          ah + entry.height_cells * kCellPx + kCellPx) {
        widen(entry.split_bands_rows);
      }
      if (index.plane_width(pl) * kCellPx <
          aw + entry.width_cells * kCellPx + kCellPx) {
        widen(entry.split_bands_columns);
      }
    }
  }

  const auto try_anchor = [&](std::size_t anchor_member, bool secondary) {
    const DrawingMemberV2 &anchor = entry.members[anchor_member];
    const auto occs = occ.walk(entry, anchor_member);
    for (std::size_t anchor_cell_idx : occs) {
      if (pair_mode && index.edge_rank(anchor_cell_idx) > reach) {
        break;
      }
      if (consumed_cells[anchor_cell_idx] != 0) {
        continue;
      }
      const auto &ac = index.cell_at(anchor_cell_idx);
      if (secondary && !ac.visible) {
        // A secondary anchor only covers placements where it matches.
        continue;
      }
      if (pair_mode && outside_band(ac)) {
        continue;
      }
      if (pair_mode && stats != nullptr) {
        ++stats->fallback_occurrences;
      }
      const int pw = index.plane_width(ac.plane);
      const int ph = index.plane_height(ac.plane);

      for (int mp = 0; mp < mirror_pass_count; ++mp) {
        const bool mirrored = (mp == 1);
        const int acx =
            mirrored ? (entry.width_cells - 1 - anchor.cx) : anchor.cx;
        const int acy = anchor.cy;
        const int origin_px = wrap_coord(ac.plane_x - acx, pw);
        const int origin_py = wrap_coord(ac.plane_y - acy, ph);
        const int origin_sx = ac.screen_x - acx * kCellPx;
        const int origin_sy = ac.screen_y - acy * kCellPx;

        // IR-8.09: with every selected anchor visible, the selected anchors
        // already cover the placement (one of them must match), so a
        // secondary anchor only tries the others.
        if (secondary && (fully_on_screen(ac.plane, origin_sx, origin_sy) ||
                          !an_anchor_not_visible(ac.plane, origin_px, origin_py,
                                                 mirrored))) {
          continue;
        }

        if (pair_mode &&
            (pairs_cover(ac.plane, origin_px, origin_py, mirrored) ||
             has_matching_neighbor(anchor_member, ac.plane, origin_px,
                                   origin_py, mirrored))) {
          continue;
        }
        if (pair_mode && stats != nullptr) {
          ++stats->fallback_placements;
        }

        try_placement(ac.plane, origin_px, origin_py, origin_sx, origin_sy,
                      mirrored);
      }
    }
  };

  for (std::size_t anchor_idx : anchors) {
    try_anchor(anchor_idx, false);
  }

  // IR-8.09: a placement clipped by the screen or the Window can leave every
  // selected anchor out of view, holding other content, while the visible
  // members match. Any visible significant member that matches finds it.
  if (tuning.cover_clipped && !anchors.empty()) {
    // With the Drawing inside the active area and no Window, the visible part
    // of a placement is a rectangle at a corner; holding n significant
    // members it holds min(n, t) of the corner layers 1..t. With t = 1
    // without quorum, and t = significant - required + 1 with quorum (the
    // anchors selected for quorum), one of them matches whenever the
    // placement is recognized. Otherwise every significant member is a
    // secondary anchor.
    const bool use_quorum =
        entry.options.quorum_enabled && entry.options.quorum_percent < 100;
    const bool fits = obs != nullptr &&
                      entry.width_cells * kCellPx <= obs->mode.active_width &&
                      entry.height_cells * kCellPx <= obs->mode.active_height &&
                      obs->window.empty();
    std::uint32_t layers = 1;
    if (use_quorum) {
      const std::uint32_t req = ayther_quorum_required(
          static_cast<std::uint32_t>(entry.significant_count),
          entry.options.quorum_percent);
      layers = static_cast<std::uint32_t>(entry.significant_count) - req + 1U;
    }
    std::span<const std::size_t> secondaries = entry.significant_indices;
    if (fits) {
      const auto end =
          std::upper_bound(entry.corner_layer_of_order.begin(),
                           entry.corner_layer_of_order.end(), layers);
      secondaries = std::span<const std::size_t>(entry.corner_layer_order)
                        .first(static_cast<std::size_t>(
                            end - entry.corner_layer_of_order.begin()));
    }
    for (std::size_t idx : secondaries) {
      if (std::find(anchors.begin(), anchors.end(), idx) != anchors.end()) {
        continue;
      }
      try_anchor(idx, true);
    }
  }

  return best;
}

} // namespace

std::optional<DrawingMatchResultV2>
match_drawing_v2(const DrawingEntryV2 &entry, const FrameCellIndexV2 &index,
                 std::span<const std::uint8_t> consumed_cells,
                 DrawingEvalStatsV2 *stats, const MatchTuningV2 &tuning) {
  return match_drawing_impl(entry, index, consumed_cells, stats, tuning, {},
                            false, MemberOccsV2{&index, nullptr, {}});
}

std::vector<CatalogMatchV2>
match_catalog_v2(const DrawingCatalogV2 &catalog,
                 const DrawingPairIndexV2 &pairs, const FrameCellIndexV2 &index,
                 std::span<const std::uint8_t> consumed_cells,
                 DrawingEvalStatsV2 *stats, const MatchTuningV2 &tuning,
                 DrawingMatchStateV2 *state) {
  std::vector<CatalogMatchV2> out;
  const auto &entries = catalog.entries();
  if (!tuning.pair_candidates) {
    if (state != nullptr) {
      state->invalidate();
    }
    for (std::size_t e = 0; e < entries.size(); ++e) {
      if (auto m = match_drawing_v2(entries[e], index, consumed_cells, stats,
                                    tuning)) {
        out.push_back(CatalogMatchV2{e, std::move(*m)});
      }
    }
    return out;
  }
  if (consumed_cells.size() != index.cell_count()) {
    if (state != nullptr) {
      state->invalidate();
    }
    return out;
  }

  const bool dense = pairs.member_first().size() == entries.size() + 1;
  const FrameObservation *obs = index.observation();
  // DT-14 (IR-8.19): the state applies with free cells only (no consumption
  // between Drawings, plan 3.3.2), the catalog's dense ids and an observation.
  const bool stateful =
      state != nullptr && dense && obs != nullptr &&
      std::none_of(consumed_cells.begin(), consumed_cells.end(),
                   [](std::uint8_t c) { return c != 0; });
  if (state != nullptr && !stateful) {
    state->invalidate();
  }

  using CellState = DrawingMatchStateV2::CellState;
  std::vector<CellState> now[2];
  bool cold = true;
  std::size_t dirty_count = 0;
  DirtyZoneV2 zone;
  std::vector<std::uint8_t> in_zone; // by cell index
  bool any_overflow = false;
  bool frame_uniform = false;
  if (stateful) {
    bool has_cells[2] = {false, false};
    std::size_t positions = 0;
    for (std::uint8_t p = 0; p < 2; ++p) {
      const int pw = std::max(index.plane_width(p), 0);
      const int ph = std::max(index.plane_height(p), 0);
      positions += static_cast<std::size_t>(pw) * static_cast<std::size_t>(ph);
      now[p].resize(static_cast<std::size_t>(pw) *
                    static_cast<std::size_t>(ph));
      for (int y = 0; y < ph; ++y) {
        for (int x = 0; x < pw; ++x) {
          const ObservedCellV2 *c = index.find_at(p, x, y);
          CellState &cs = now[p][static_cast<std::size_t>(y * pw + x)];
          if (c == nullptr) {
            continue;
          }
          has_cells[p] = true;
          cs.content_hash = c->content_hash;
          cs.flags = static_cast<std::uint8_t>(
              1U | (c->visible ? 2U : 0U) | (c->transparent ? 4U : 0U) |
              (c->h_flip ? 8U : 0U) | (c->v_flip ? 16U : 0U) |
              (c->deformed ? 32U : 0U));
          cs.palette = c->palette;
          cs.reason = static_cast<std::uint8_t>(c->visibility_reason);
          if (c->deformed) {
            cs.screen_x = static_cast<std::int16_t>(c->screen_x);
            cs.screen_y = static_cast<std::int16_t>(c->screen_y);
          }
        }
      }
    }
    const bool uniform = (!has_cells[0] || index.uniform_scroll(0)) &&
                         (!has_cells[1] || index.uniform_scroll(1));
    frame_uniform = uniform;
    const auto same_mode = [](const VideoMode &a, const VideoMode &b) {
      return a.h40 == b.h40 && a.active_width == b.active_width &&
             a.active_height == b.active_height &&
             a.total_lines == b.total_lines;
    };
    const auto same_window = [](const WindowRect &a, const WindowRect &b) {
      return a.x == b.x && a.y == b.y && a.width == b.width &&
             a.height == b.height;
    };
    cold = !state->valid || state->catalog != &catalog ||
           state->pairs != &pairs || state->entry_count != entries.size() ||
           state->drawings.size() != entries.size() || !uniform ||
           !state->uniform_scroll || !same_mode(state->mode, obs->mode) ||
           !same_window(state->window, obs->window);
    for (std::uint8_t p = 0; p < 2 && !cold; ++p) {
      cold = state->plane_w[p] != index.plane_width(p) ||
             state->plane_h[p] != index.plane_height(p) ||
             state->cells[p].size() != now[p].size();
    }
    if (!cold) {
      std::vector<std::uint8_t> d;
      for (std::uint8_t p = 0; p < 2; ++p) {
        d.assign(now[p].size(), 0);
        for (std::size_t i = 0; i < now[p].size(); ++i) {
          if (!(now[p][i] == state->cells[p][i])) {
            d[i] = 1;
            ++dirty_count;
          }
        }
        zone.build(p, index.plane_width(p), index.plane_height(p), d);
      }
      // A scene cut: more than half the positions changed (plan 3.3.2).
      cold = dirty_count * 2 > positions;
    }
    if (cold) {
      state->drawings.assign(entries.size(), {});
      ++state->cold_frames;
    } else {
      ++state->warm_frames;
      for (const auto &pd : state->drawings) {
        any_overflow = any_overflow || pd.overflow;
      }
      // The cells a placement touching a changed position can hold: within
      // the largest Drawing's size of one.
      int max_w = 1;
      int max_h = 1;
      for (const auto &en : entries) {
        max_w = std::max(max_w, en.width_cells);
        max_h = std::max(max_h, en.height_cells);
      }
      in_zone.assign(index.cell_count(), 0);
      if (dirty_count != 0) {
        for (std::size_t i = 0; i < index.cell_count(); ++i) {
          const ObservedCellV2 &c = index.cell_at(i);
          in_zone[i] =
              c.plane <= 1 && zone.rect_dirty(c.plane, c.plane_x - (max_w - 1),
                                              c.plane_y - (max_h - 1),
                                              2 * max_w - 1, 2 * max_h - 1)
                  ? 1
                  : 0;
        }
      }
    }
    // The changes reach most of the frame: the whole computation is cheaper
    // than the incremental one, and gives the same result (DT-14).
    if (!cold && dirty_count != 0) {
      std::size_t reached = 0;
      for (const std::uint8_t z : in_zone) {
        reached += z;
      }
      if (reached * 2 > index.cell_count()) {
        cold = true;
        --state->warm_frames;
        ++state->cold_frames;
        state->drawings.assign(entries.size(), {});
      }
    }
    state->last_dirty = dirty_count;
  }
  const bool warm = stateful && !cold;

  // DT-13: every visible cell with its right and lower neighbours proposes
  // the placements of the pairs with that content. A warm frame only needs
  // the cells near a change, unless a Drawing is recomputed whole.
  const bool all_seeds_needed = !warm || any_overflow;
  std::vector<PairSeedV2> seeds;
  if (all_seeds_needed || dirty_count != 0) {
    for (std::size_t i = 0; i < index.cell_count(); ++i) {
      const ObservedCellV2 &c = index.cell_at(i);
      if (c.plane > 1 || !c.visible || c.transparent ||
          consumed_cells[i] != 0 || (!all_seeds_needed && in_zone[i] == 0)) {
        continue;
      }
      const int pw = index.plane_width(c.plane);
      const int ph = index.plane_height(c.plane);
      for (const bool right : {true, false}) {
        std::size_t ni = 0;
        const ObservedCellV2 *n =
            index.find_at(c.plane, c.plane_x + (right ? 1 : 0),
                          c.plane_y + (right ? 0 : 1), &ni);
        if (n == nullptr || !n->visible || n->transparent ||
            consumed_cells[ni] != 0) {
          continue;
        }
        for (const DrawingPairRefV2 &ref :
             pairs.find(c.content_hash, n->content_hash, right)) {
          seeds.push_back(PairSeedV2{ref.entry, c.plane, ref.mirrored,
                                     wrap_coord(c.plane_x - ref.cx, pw),
                                     wrap_coord(c.plane_y - ref.cy, ph),
                                     c.screen_x - ref.cx * kCellPx,
                                     c.screen_y - ref.cy * kCellPx});
        }
      }
    }
  }
  std::sort(seeds.begin(), seeds.end(),
            [](const PairSeedV2 &a, const PairSeedV2 &b) {
              return a.entry < b.entry;
            });

  // DT-14 (IR-8.18): each distinct member content looked up once.
  std::vector<std::span<const std::size_t>> occ_by_id;
  if (dense) {
    occ_by_id.reserve(pairs.member_hashes().size());
    for (const std::uint64_t h : pairs.member_hashes()) {
      occ_by_id.push_back(index.cells_with_hash(h));
    }
  }
  // DT-14 (IR-8.19): on a warm frame the anchors walk only the zone.
  std::vector<std::vector<std::size_t>> walk_lists;
  std::vector<std::span<const std::size_t>> walk_by_id;
  if (warm && dirty_count != 0) {
    walk_lists.resize(occ_by_id.size());
    walk_by_id.reserve(occ_by_id.size());
    for (std::size_t id = 0; id < occ_by_id.size(); ++id) {
      for (const std::size_t cell : occ_by_id[id]) {
        if (in_zone[cell] != 0) {
          walk_lists[id].push_back(cell);
        }
      }
      walk_by_id.emplace_back(walk_lists[id]);
    }
  }

  // The best of a Drawing's passing placements on this frame, with its
  // matched cells (DT-14): the placements keep their evaluation, their
  // screen position follows the frame.
  PlacementEvalOutput eval_out;
  const auto best_of = [&](const DrawingEntryV2 &entry,
                           const std::vector<DrawingMatchStateV2::Passing> &ps)
      -> std::optional<DrawingMatchResultV2> {
    std::optional<DrawingMatchResultV2> best;
    for (const auto &pp : ps) {
      DrawingMatchResultV2 cand{};
      cand.kind = pp.kind;
      cand.element_id = entry.id;
      cand.plane = pp.plane;
      cand.origin_px = pp.origin_px;
      cand.origin_py = pp.origin_py;
      placement_screen_origin(entry, index, pp.plane, pp.origin_px,
                              pp.origin_py, pp.mirrored, cand.screen_x,
                              cand.screen_y);
      cand.mirrored = pp.mirrored;
      cand.matched_count = pp.matched_count;
      cand.visible_count = pp.visible_count;
      cand.area_cells = entry.area_cells();
      if (!best.has_value() || is_better_match(cand, *best)) {
        best = std::move(cand);
      }
    }
    if (best.has_value()) {
      evaluate_placement_impl(entry, index, best->plane, best->origin_px,
                              best->origin_py, best->screen_x, best->screen_y,
                              best->mirrored, consumed_cells, {}, false,
                              nullptr, eval_out, tuning.early_exit);
      best->matched_cell_indices = eval_out.matched_cells;
    }
    return best;
  };

  const std::span<const PairSeedV2> all_seeds(seeds);
  std::size_t first = 0;
  std::vector<DrawingMatchStateV2::Passing> passing;
  for (std::size_t e = 0; e < entries.size(); ++e) {
    std::size_t last = first;
    while (last < all_seeds.size() && all_seeds[last].entry == e) {
      ++last;
    }
    const auto entry_seeds = all_seeds.subspan(first, last - first);
    first = last;
    MemberOccsV2 occ{&index,
                     dense ? pairs.member_ids().data() + pairs.member_first()[e]
                           : nullptr,
                     occ_by_id};
    std::optional<DrawingMatchResultV2> m;
    if (!stateful) {
      m = match_drawing_impl(entries[e], index, consumed_cells, stats, tuning,
                             entry_seeds, true, occ);
    } else {
      DrawingMatchStateV2::PerDrawing &pd = state->drawings[e];
      passing.clear();
      if (cold || pd.overflow) {
        if (!cold) {
          ++state->overflow_recomputes;
        }
        m = match_drawing_impl(entries[e], index, consumed_cells, stats, tuning,
                               entry_seeds, true, occ, nullptr, &passing);
      } else {
        // The anchors are significant members: with none of them in the
        // zone, only the seeds can propose a placement.
        bool walkers = false;
        if (dirty_count != 0) {
          const std::uint32_t *ids =
              pairs.member_ids().data() + pairs.member_first()[e];
          for (const std::size_t mi : entries[e].significant_indices) {
            if (!walk_by_id[ids[mi]].empty()) {
              walkers = true;
              break;
            }
          }
        }
        if (dirty_count != 0 && (walkers || !entry_seeds.empty())) {
          occ.walk_by_id = walk_by_id;
          (void)match_drawing_impl(entries[e], index, consumed_cells, stats,
                                   tuning, entry_seeds, true, occ, &zone,
                                   &passing, !walkers, pd.placements);
        }
        for (const auto &pp : pd.placements) {
          if (dirty_count == 0 ||
              !zone.rect_dirty(pp.plane, pp.origin_px, pp.origin_py,
                               entries[e].width_cells,
                               entries[e].height_cells)) {
            passing.push_back(pp);
          }
        }
        m = best_of(entries[e], passing);
      }
      pd.overflow = passing.size() > DrawingMatchStateV2::kMaxPlacements;
      if (pd.overflow) {
        pd.placements.clear();
      } else {
        pd.placements = passing;
      }
    }
    if (m) {
      out.push_back(CatalogMatchV2{e, std::move(*m)});
    }
  }

  if (stateful) {
    state->valid = true;
    state->catalog = &catalog;
    state->pairs = &pairs;
    state->entry_count = entries.size();
    state->mode = obs->mode;
    state->window = obs->window;
    state->uniform_scroll = frame_uniform;
    for (std::uint8_t p = 0; p < 2; ++p) {
      state->plane_w[p] = index.plane_width(p);
      state->plane_h[p] = index.plane_height(p);
      state->cells[p] = std::move(now[p]);
    }
  }
  return out;
}

NearMatchV2
diagnose_drawing_placement_v2(const DrawingEntryV2 &entry,
                              const FrameCellIndexV2 &index, std::uint8_t plane,
                              int origin_px, int origin_py, int origin_screen_x,
                              int origin_screen_y, bool mirrored,
                              std::span<const std::uint8_t> consumed_cells,
                              std::span<const OccupiedOwner> cell_owners) {
  PlacementEvalOutput eval_out;
  evaluate_placement_impl(entry, index, plane, origin_px, origin_py,
                          origin_screen_x, origin_screen_y, mirrored,
                          consumed_cells, cell_owners, true, nullptr, eval_out);

  NearMatchV2 report{};
  report.element_id = entry.id;
  report.element_name = entry.name;
  report.rank = entry.options.rank;
  report.plane = plane;
  report.screen_x = origin_screen_x;
  report.screen_y = origin_screen_y;
  report.plane_x = origin_px;
  report.plane_y = origin_py;
  report.mirrored = mirrored;
  report.matched_count = eval_out.matched_count;
  report.visible_count = eval_out.visible_count;
  report.members = std::move(eval_out.member_diags);
  return report;
}

NearMatchListV2
collect_near_matches_v2(const DrawingCatalogV2 &catalog,
                        const FrameCellIndexV2 &index,
                        std::span<const std::uint8_t> consumed_cells,
                        std::span<const OccupiedOwner> cell_owners) {
  NearMatchListV2 list{};
  std::unordered_set<PlacementKey, PlacementHash> seen;
  std::vector<NearMatchV2> all;

  for (const auto &entry : catalog.entries()) {
    const int mirror_pass_count = entry.options.allow_mirror ? 2 : 1;
    for (std::size_t mi : entry.significant_indices) {
      const auto &anchor = entry.members[mi];
      const auto occs = index.cells_with_hash(anchor.content_hash);
      for (std::size_t cell_idx : occs) {
        const auto &ac = index.cell_at(cell_idx);
        const int pw = index.plane_width(ac.plane);
        const int ph = index.plane_height(ac.plane);

        for (int mp = 0; mp < mirror_pass_count; ++mp) {
          const bool mirrored = (mp == 1);
          const int acx =
              mirrored ? (entry.width_cells - 1 - anchor.cx) : anchor.cx;
          const int acy = anchor.cy;
          const int origin_px = wrap_coord(ac.plane_x - acx, pw);
          const int origin_py = wrap_coord(ac.plane_y - acy, ph);
          const int origin_sx = ac.screen_x - acx * kCellPx;
          const int origin_sy = ac.screen_y - acy * kCellPx;

          if (!seen.emplace(PlacementKey{entry.id, ac.plane, origin_px,
                                         origin_py, mirrored})
                   .second) {
            continue;
          }

          auto report = diagnose_drawing_placement_v2(
              entry, index, ac.plane, origin_px, origin_py, origin_sx,
              origin_sy, mirrored, consumed_cells, cell_owners);
          if (report.matched_count == 0) {
            continue;
          }
          if (classify_match(report.matched_count, report.visible_count,
                             entry.options) != MatchResultKind::None) {
            continue;
          }
          all.push_back(std::move(report));
        }
      }
    }
  }

  std::sort(all.begin(), all.end(),
            [](const NearMatchV2 &a, const NearMatchV2 &b) {
              if (a.matched_count != b.matched_count) {
                return a.matched_count > b.matched_count;
              }
              if (a.element_id != b.element_id) {
                return a.element_id < b.element_id;
              }
              if (a.plane != b.plane) {
                return a.plane < b.plane;
              }
              if (a.screen_y != b.screen_y) {
                return a.screen_y < b.screen_y;
              }
              return a.screen_x < b.screen_x;
            });

  list.total_candidates = all.size();
  if (all.size() > NearMatchListV2::kMaxNearMatches) {
    all.resize(NearMatchListV2::kMaxNearMatches);
  }
  list.items = std::move(all);
  return list;
}

ayther::engine::RecognitionNearMatchList
to_public_near_match_list_v1(std::span<const PlaneSetMatchDiag> v1_diags,
                             std::uint64_t element_id,
                             const std::string &element_name) {
  using ayther::engine::RecognitionMemberDiag;
  using ayther::engine::RecognitionMemberStatus;
  using ayther::engine::RecognitionNearMatch;
  using ayther::engine::RecognitionNearMatchList;

  RecognitionNearMatchList out{};
  out.identity_contract_version = 1;
  out.total_candidates = v1_diags.size();
  const std::size_t limit =
      (std::min)(v1_diags.size(), RecognitionNearMatchList::kMaxNearMatches);
  out.items.reserve(limit);

  for (std::size_t i = 0; i < limit; ++i) {
    const auto &src = v1_diags[i];
    RecognitionNearMatch dst{};
    dst.element_id = element_id;
    dst.element_name = element_name;
    dst.rank = 2;
    dst.plane = src.occurrence ? src.occurrence->plane : 0;
    dst.screen_x = src.occurrence ? src.occurrence->origin_x : 0;
    dst.screen_y = src.occurrence ? src.occurrence->origin_y : 0;
    dst.plane_x = dst.screen_x / kCellPx;
    dst.plane_y = dst.screen_y / kCellPx;
    dst.matched_count = src.matched_count;
    dst.visible_count = src.visible_count;
    dst.members.reserve(src.members.size());

    for (const auto &m : src.members) {
      RecognitionMemberDiag dm{};
      dm.member_index = m.member_index;
      dm.cx = m.cx;
      dm.cy = m.cy;
      dm.screen_x = m.screen_x;
      dm.screen_y = m.screen_y;
      dm.expected_hash = m.expected_hash;
      dm.actual_hash = m.actual_hash;
      switch (m.status) {
      case PlaneSetMemberStatus::Matched:
        dm.status = RecognitionMemberStatus::Matched;
        break;
      case PlaneSetMemberStatus::DifferentContent:
        dm.status = RecognitionMemberStatus::DifferentContent;
        break;
      case PlaneSetMemberStatus::Occupied:
        dm.status = RecognitionMemberStatus::Occupied;
        break;
      case PlaneSetMemberStatus::NotVisible:
        dm.status = RecognitionMemberStatus::NotVisible;
        break;
      }
      dst.members.push_back(dm);
    }
    out.items.push_back(std::move(dst));
  }
  return out;
}

ayther::engine::RecognitionNearMatchList
to_public_near_match_list_v2(const NearMatchListV2 &v2_list) {
  using ayther::engine::RecognitionMemberDiag;
  using ayther::engine::RecognitionMemberStatus;
  using ayther::engine::RecognitionNearMatch;
  using ayther::engine::RecognitionNearMatchList;

  RecognitionNearMatchList out{};
  out.identity_contract_version = 2;
  out.total_candidates = v2_list.total_candidates;
  out.items.reserve(v2_list.items.size());

  for (const auto &src : v2_list.items) {
    RecognitionNearMatch dst{};
    dst.element_id = src.element_id;
    dst.element_name = src.element_name;
    dst.rank = src.rank;
    dst.plane = src.plane;
    dst.screen_x = src.screen_x;
    dst.screen_y = src.screen_y;
    dst.plane_x = src.plane_x;
    dst.plane_y = src.plane_y;
    dst.mirrored = src.mirrored;
    dst.matched_count = src.matched_count;
    dst.visible_count = src.visible_count;
    dst.members.reserve(src.members.size());

    for (const auto &m : src.members) {
      RecognitionMemberDiag dm{};
      dm.member_index = m.member_index;
      dm.cx = m.cx;
      dm.cy = m.cy;
      dm.screen_x = m.screen_x;
      dm.screen_y = m.screen_y;
      dm.status = static_cast<RecognitionMemberStatus>(m.status);
      dm.not_visible_reason = static_cast<std::uint8_t>(m.not_visible_reason);
      dm.expected_hash = m.expected_hash;
      dm.actual_hash = m.actual_hash;
      dm.expected_palette = m.expected_palette;
      dm.actual_palette = m.actual_palette;
      dm.expected_h_flip = m.expected_h_flip;
      dm.expected_v_flip = m.expected_v_flip;
      dm.actual_h_flip = m.actual_h_flip;
      dm.actual_v_flip = m.actual_v_flip;
      dm.occupied_by_id = m.occupied_by_id;
      dm.occupied_by_rank = m.occupied_by_rank;
      dst.members.push_back(dm);
    }
    out.items.push_back(std::move(dst));
  }
  return out;
}

} // namespace ayther::session
