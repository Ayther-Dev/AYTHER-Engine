#include "session/plane_set_match_v2.h"

#include <algorithm>
#include <array>
#include <unordered_set>

namespace ayther::session {

namespace {

constexpr int kCellPx = 8;

[[nodiscard]] constexpr int wrap_coord(int v, int size) noexcept {
  if (size <= 0) {
    return 0;
  }
  const int m = v % size;
  return m < 0 ? m + size : m;
}

[[nodiscard]] constexpr std::uint64_t grid_key(std::uint8_t plane, int px,
                                               int py) noexcept {
  return (static_cast<std::uint64_t>(plane) << 32U) |
         (static_cast<std::uint64_t>(static_cast<std::uint16_t>(px)) << 16U) |
         static_cast<std::uint16_t>(py);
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
  return a.screen_x < b.screen_x;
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
                             PlacementEvalOutput &out) {
  out.aborted_early = false;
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
           (static_cast<std::size_t>(static_cast<std::uint16_t>(k.px))
            << 16U) ^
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
  return entry;
}

FrameCellIndexV2::FrameCellIndexV2(const FrameObservation &obs, int plane_w_a,
                                   int plane_h_a, int plane_w_b,
                                   int plane_h_b)
    : obs_(&obs), plane_w_{plane_w_a, plane_w_b},
      plane_h_{plane_h_a, plane_h_b} {
  by_grid_.reserve(obs.cells.size());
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
    const std::uint64_t gk = grid_key(c.plane, px, py);

    auto [it, inserted] = by_grid_.emplace(gk, i);
    if (!inserted && c.visible && !obs.cells[it->second].visible) {
      it->second = i;
    }

    if (c.visible && !c.transparent) {
      by_hash_[c.content_hash].push_back(i);
    }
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
  const auto it = by_grid_.find(grid_key(plane, px, py));
  if (it == by_grid_.end()) {
    return nullptr;
  }
  if (out_cell_index != nullptr) {
    *out_cell_index = it->second;
  }
  return &obs_->cells[it->second];
}

std::vector<std::size_t>
select_anchor_members_v2(const DrawingEntryV2 &entry,
                         const FrameCellIndexV2 &index) {
  std::vector<std::size_t> candidates;
  candidates.reserve(entry.significant_indices.size());
  for (std::size_t idx : entry.significant_indices) {
    if (!index.cells_with_hash(entry.members[idx].content_hash).empty()) {
      candidates.push_back(idx);
    }
  }
  if (candidates.empty()) {
    return {};
  }

  std::stable_sort(candidates.begin(), candidates.end(),
                   [&](std::size_t a, std::size_t b) {
                     const std::size_t fa =
                         index.cells_with_hash(entry.members[a].content_hash)
                             .size();
                     const std::size_t fb =
                         index.cells_with_hash(entry.members[b].content_hash)
                             .size();
                     return fa < fb;
                   });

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

std::optional<DrawingMatchResultV2>
match_drawing_v2(const DrawingEntryV2 &entry, const FrameCellIndexV2 &index,
                 std::span<const std::uint8_t> consumed_cells,
                 DrawingEvalStatsV2 *stats) {
  if (entry.significant_count == 0 ||
      consumed_cells.size() != index.cell_count()) {
    return std::nullopt;
  }

  const auto anchors = select_anchor_members_v2(entry, index);
  if (anchors.empty()) {
    return std::nullopt;
  }

  const int mirror_pass_count = entry.options.allow_mirror ? 2 : 1;
  std::unordered_set<PlacementKey, PlacementHash> tried;
  std::optional<DrawingMatchResultV2> best;
  PlacementEvalOutput eval_out;

  for (std::size_t anchor_idx : anchors) {
    const auto &anchor = entry.members[anchor_idx];
    const auto occs = index.cells_with_hash(anchor.content_hash);
    for (std::size_t anchor_cell_idx : occs) {
      if (consumed_cells[anchor_cell_idx] != 0) {
        continue;
      }
      const auto &ac = index.cell_at(anchor_cell_idx);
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

        if (!tried
                 .emplace(PlacementKey{entry.id, ac.plane, origin_px, origin_py,
                                       mirrored})
                 .second) {
          continue;
        }

        evaluate_placement_impl(entry, index, ac.plane, origin_px, origin_py,
                                origin_sx, origin_sy, mirrored, consumed_cells,
                                {}, false, stats, eval_out);
        if (eval_out.aborted_early) {
          continue;
        }

        const MatchResultKind kind = classify_match(
            eval_out.matched_count, eval_out.visible_count, entry.options);
        if (kind == MatchResultKind::None) {
          continue;
        }

        DrawingMatchResultV2 cand{};
        cand.kind = kind;
        cand.element_id = entry.id;
        cand.plane = ac.plane;
        cand.origin_px = origin_px;
        cand.origin_py = origin_py;
        cand.screen_x = origin_sx;
        cand.screen_y = origin_sy;
        cand.mirrored = mirrored;
        cand.matched_count = eval_out.matched_count;
        cand.visible_count = eval_out.visible_count;
        cand.area_cells = entry.area_cells();
        cand.matched_cell_indices = eval_out.matched_cells;

        if (!best.has_value() || is_better_match(cand, *best)) {
          best = std::move(cand);
        }
      }
    }
  }

  return best;
}

NearMatchV2 diagnose_drawing_placement_v2(
    const DrawingEntryV2 &entry, const FrameCellIndexV2 &index,
    std::uint8_t plane, int origin_px, int origin_py, int origin_screen_x,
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

NearMatchListV2 collect_near_matches_v2(
    const DrawingCatalogV2 &catalog, const FrameCellIndexV2 &index,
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
