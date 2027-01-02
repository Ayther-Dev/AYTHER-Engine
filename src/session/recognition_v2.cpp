#include "session/recognition_v2.h"

#include "ayther_components_toml.h"
#include "ayther_core_ffi.h"

#include <toml++/toml.hpp>

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace ayther::session {

namespace {

constexpr int kCellPx = 8;
constexpr std::uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

inline void fnv_mix_u8(std::uint64_t &h, std::uint8_t b) noexcept {
  h ^= b;
  h *= kFnvPrime;
}

inline void fnv_mix_u32(std::uint64_t &h, std::uint32_t v) noexcept {
  for (int i = 0; i < 4; ++i) {
    fnv_mix_u8(h, static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
  }
}

inline void fnv_mix_i32(std::uint64_t &h, int v) noexcept {
  fnv_mix_u32(h, static_cast<std::uint32_t>(v));
}

inline void fnv_mix_u64(std::uint64_t &h, std::uint64_t v) noexcept {
  for (int i = 0; i < 8; ++i) {
    fnv_mix_u8(h, static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
  }
}

/// One evaluation: a placement against the free set of one claims epoch.
struct EvalKey {
  ElementKindV2 kind_type = ElementKindV2::Drawing;
  std::uint64_t element_id = 0;
  std::uint8_t plane = 0;
  int origin_x = 0;
  int origin_y = 0;
  bool mirrored = false;
  std::uint8_t pose_orientation = 0;
  std::size_t epoch = 0;

  bool operator==(const EvalKey &o) const noexcept {
    return kind_type == o.kind_type && element_id == o.element_id &&
           plane == o.plane && origin_x == o.origin_x &&
           origin_y == o.origin_y && mirrored == o.mirrored &&
           pose_orientation == o.pose_orientation && epoch == o.epoch;
  }
};

struct EvalKeyHash {
  std::size_t operator()(const EvalKey &k) const noexcept {
    std::uint64_t h = kFnvOffset;
    fnv_mix_u8(h, static_cast<std::uint8_t>(k.kind_type));
    fnv_mix_u64(h, k.element_id);
    fnv_mix_u8(h, k.plane);
    fnv_mix_i32(h, k.origin_x);
    fnv_mix_i32(h, k.origin_y);
    fnv_mix_u8(h, k.mirrored ? 1U : 0U);
    fnv_mix_u8(h, k.pose_orientation);
    fnv_mix_u64(h, static_cast<std::uint64_t>(k.epoch));
    return static_cast<std::size_t>(h);
  }
};

[[nodiscard]] bool passes(std::size_t matched, std::size_t visible,
                          bool quorum_enabled, std::uint8_t quorum_percent,
                          bool &complete) noexcept {
  complete = visible > 0 && matched == visible;
  if (complete) {
    return true;
  }
  if (!quorum_enabled || quorum_percent >= 100 || visible == 0) {
    return false;
  }
  const std::uint32_t required = ayther_quorum_required(
      static_cast<std::uint32_t>(visible), quorum_percent);
  return matched >= required;
}

/// Re-evaluate a Drawing at the same placement over the free cells. Claimed
/// cells count as not matched (RF-4.8). Returns false when it no longer
/// passes the exact rule or its quorum.
bool reevaluate_drawing(RecognitionCandidateV2 &cand,
                        const DrawingEntryV2 &entry,
                        const FrameCellIndexV2 &index,
                        std::span<const std::uint8_t> consumed,
                        std::span<const OccupiedOwner> owners) {
  const auto diag = diagnose_drawing_placement_v2(
      entry, index, cand.plane, cand.origin_px, cand.origin_py, cand.origin_x,
      cand.origin_y, cand.mirrored, consumed, owners);
  std::vector<std::uint32_t> claimed;
  claimed.reserve(diag.matched_count);
  for (const auto &m : diag.members) {
    if (m.status != MemberDiagStatusV2::Matched) {
      continue;
    }
    const int mcx = cand.mirrored ? (entry.width_cells - 1 - m.cx) : m.cx;
    std::size_t cell_idx = 0;
    if (index.find_at(cand.plane, cand.origin_px + mcx, cand.origin_py + m.cy,
                      &cell_idx) != nullptr) {
      claimed.push_back(static_cast<std::uint32_t>(cell_idx));
    }
  }
  bool complete = false;
  if (!passes(diag.matched_count, diag.visible_count, cand.quorum_enabled,
              cand.quorum_percent, complete)) {
    return false;
  }
  cand.complete = complete;
  cand.matched_count = diag.matched_count;
  cand.visible_count = diag.visible_count;
  cand.claimed_indices = std::move(claimed);
  return true;
}

/// Re-evaluate a Pose over the free sprites: the matched sprites that are
/// still free remain, the denominator does not change (RF-4.8).
bool reevaluate_pose(RecognitionCandidateV2 &cand,
                     std::span<const std::uint8_t> consumed) {
  std::vector<std::uint32_t> claimed;
  std::vector<PoseMemberClipV2> clips;
  const bool has_clips = cand.pose_clips.size() == cand.claimed_indices.size();
  for (std::size_t i = 0; i < cand.claimed_indices.size(); ++i) {
    const std::uint32_t si = cand.claimed_indices[i];
    if (si < consumed.size() && consumed[si] == 0) {
      claimed.push_back(si);
      if (has_clips) {
        clips.push_back(cand.pose_clips[i]);
      }
    }
  }
  bool complete = false;
  if (!passes(claimed.size(), cand.visible_count, cand.quorum_enabled,
              cand.quorum_percent, complete)) {
    return false;
  }
  cand.complete = complete;
  cand.matched_count = claimed.size();
  cand.claimed_indices = std::move(claimed);
  if (has_clips) {
    cand.pose_clips = std::move(clips);
  }
  return true;
}

/// The v1 identity of a `[[pose]]`: its `hashes` (strings "0x…") and its
/// `flips` ("1|0|…", optional). 0 when `hashes` is missing or malformed.
std::uint64_t pose_key_of_entry(const toml::table &pose) {
  const toml::array *list = pose["hashes"].as_array();
  if (list == nullptr || list->empty()) {
    return 0;
  }
  std::vector<std::uint64_t> hashes;
  hashes.reserve(list->size());
  for (const toml::node &h : *list) {
    const auto text = h.value<std::string>();
    if (!text) {
      return 0;
    }
    char *end = nullptr;
    const std::uint64_t v = std::strtoull(text->c_str(), &end, 0);
    if (end == text->c_str() || *end != '\0') {
      return 0;
    }
    hashes.push_back(v);
  }
  std::vector<std::uint8_t> flips;
  if (const auto text = pose["flips"].value<std::string>()) {
    const char *p = text->c_str();
    while (*p != '\0') {
      char *end = nullptr;
      const unsigned long f = std::strtoul(p, &end, 10);
      if (end == p) {
        flips.clear();
        break;
      }
      flips.push_back(static_cast<std::uint8_t>(f & 3U));
      p = *end == '|' ? end + 1 : end;
      if (*end != '|' && *end != '\0') {
        flips.clear();
        break;
      }
    }
  }
  const bool with_flips = flips.size() == hashes.size();
  return ayther_pose_key(hashes.data(), with_flips ? flips.data() : nullptr,
                         static_cast<std::uint32_t>(hashes.size()));
}

} // namespace

std::uint64_t transparent_content_hash_v2() noexcept {
  static const std::uint64_t hash = [] {
    const std::uint8_t zero[32] = {};
    return ayther_plane_cell_content_hash_v2(zero);
  }();
  return hash;
}

DrawingCatalogV2 build_drawing_catalog_v2(std::span<const PackPlaneSet> sets) {
  DrawingCatalogV2 catalog;
  const std::uint64_t transparent = transparent_content_hash_v2();
  for (const PackPlaneSet &s : sets) {
    if (s.members_v2.empty()) {
      continue;
    }
    std::vector<DrawingMemberV2> members;
    members.reserve(s.members_v2.size());
    for (const PackPlaneSetMemberV2 &m : s.members_v2) {
      DrawingMemberV2 member{};
      member.content_hash = m.content;
      member.palette = m.palette;
      member.h_flip = m.h_flip;
      member.v_flip = m.v_flip;
      member.cx = m.cx;
      member.cy = m.cy;
      member.transparent = m.content == transparent;
      members.push_back(member);
    }
    DrawingOptionsV2 options{};
    options.free_palette = s.palette_free;
    options.allow_mirror = s.mirror;
    options.quorum_enabled = s.quorum;
    options.quorum_percent = s.quorum_pct;
    catalog.add(make_drawing_entry_v2(s.id, s.name, s.w_cells, s.h_cells,
                                      options, std::move(members)));
  }
  return catalog;
}

namespace {

/// The box of its members.
void set_pose_size_v2(PackPoseV2 &pose) {
  int x0 = pose.members[0].dx;
  int y0 = pose.members[0].dy;
  int x1 = x0;
  int y1 = y0;
  for (const auto &m : pose.members) {
    x0 = (std::min)(x0, int(m.dx));
    y0 = (std::min)(y0, int(m.dy));
    x1 = (std::max)(x1, m.dx + m.w_tiles * 8);
    y1 = (std::max)(y1, m.dy + m.h_tiles * 8);
  }
  pose.width_px = x1 - x0;
  pose.height_px = y1 - y0;
}

} // namespace

PackPoseV2 pose_with_members_v2(std::vector<AytherPoseMemberV2> members) {
  PackPoseV2 pose;
  pose.members = std::move(members);
  if (!pose.members.empty())
    set_pose_size_v2(pose);
  return pose;
}

std::vector<PackPoseV2> parse_poses_v2_toml(std::string_view text) {
  std::vector<PackPoseV2> out;
  toml::table tbl;
  try {
    tbl = toml::parse(text);
  } catch (...) {
    return out;
  }
  const toml::array *poses = tbl["pose"].as_array();
  if (poses == nullptr) {
    return out;
  }
  std::uint64_t position = 0;
  std::unordered_set<std::uint64_t> used_ids;
  for (const toml::node &node : *poses) {
    ++position;
    const toml::table *t = node.as_table();
    if (t == nullptr) {
      continue;
    }
    const auto members = (*t)["members"].value<std::string>();
    const auto asset = (*t)["asset"].value<std::string>();
    if (!members || members->empty() || !asset || asset->empty()) {
      continue;
    }
    PackPoseV2 pose;
    pose.asset = *asset;
    pose.id = position;
    pose.position = static_cast<std::uint32_t>(position);
    pose.v1_key = pose_key_of_entry(*t);
    if (const auto id = (*t)["id"].value<std::string>()) {
      pose.id = std::strtoull(id->c_str(), nullptr, 0);
    } else if (pose.v1_key != 0 && used_ids.count(pose.v1_key) == 0) {
      // IR-11.11: without an `id`, the identity the v1 channel gives the
      // same `[[pose]]`, so a v2-vs-v1 comparison names it alike. The
      // position stays for an entry without `hashes` or a repeated key.
      pose.id = pose.v1_key;
    }
    used_ids.insert(pose.id);
    pose.rank =
        static_cast<std::uint8_t>((*t)["rank"].value<std::int64_t>().value_or(
            PackPoseV2::kRankPoseDefault));
    // IR-6.01: the v2 options; the validator rejects an out-of-range
    // quorum_pct, so it is only clamped here.
    pose.quorum = (*t)["quorum"].value<bool>().value_or(false);
    pose.quorum_pct = static_cast<std::uint8_t>(std::clamp<std::int64_t>(
        (*t)["quorum_pct"].value<std::int64_t>().value_or(90), 50, 100));
    const char *p = members->c_str();
    bool ok = true;
    while (*p != '\0' && ok) {
      char *end = nullptr;
      AytherPoseMemberV2 m{};
      long v[7] = {};
      m.hash = std::strtoull(p, &end, 0);
      ok = end != p && *end == ':';
      p = end + (ok ? 1 : 0);
      // w,h:dx,dy:flags
      const char seps[4] = {',', ':', ',', ':'};
      for (int k = 0; ok && k < 5; ++k) {
        v[k] = std::strtol(p, &end, 10);
        ok = end != p &&
             (k == 4 ? (*end == '\0' || *end == '|') : *end == seps[k]);
        p = end + ((ok && k < 4) ? 1 : 0);
      }
      if (!ok) {
        break;
      }
      m.w_tiles = static_cast<std::uint8_t>(std::clamp<long>(v[0], 1, 4));
      m.h_tiles = static_cast<std::uint8_t>(std::clamp<long>(v[1], 1, 4));
      m.dx = static_cast<std::int16_t>(v[2]);
      m.dy = static_cast<std::int16_t>(v[3]);
      m.h_flip = static_cast<std::uint8_t>((v[4] & 1) != 0);
      m.v_flip = static_cast<std::uint8_t>((v[4] & 2) != 0);
      m.transparent = static_cast<std::uint8_t>((v[4] & 4) != 0);
      pose.members.push_back(m);
      if (*p == '|') {
        ++p;
      }
    }
    if (!ok || pose.members.empty()) {
      continue;
    }
    set_pose_size_v2(pose);
    out.push_back(std::move(pose));
  }
  return out;
}

std::uint32_t read_identity_contract(std::string_view manifest_toml) noexcept {
  try {
    const toml::table manifest = toml::parse(manifest_toml);
    const auto contract =
        manifest["identity"]["contract"].value<std::int64_t>();
    if (!contract || *contract < 1 || *contract > 0xFFFF) {
      return 1;
    }
    return static_cast<std::uint32_t>(*contract);
  } catch (...) {
    return 1;
  }
}

RecognitionCandidateV2
make_drawing_candidate_v2(const DrawingEntryV2 &entry,
                          const DrawingMatchResultV2 &match) {
  RecognitionCandidateV2 c{};
  c.kind_type = ElementKindV2::Drawing;
  c.rank = entry.options.rank;
  c.complete = match.kind == MatchResultKind::Complete;
  c.matched_count = match.matched_count;
  c.visible_count = match.visible_count;
  c.area = static_cast<std::uint32_t>(match.area_cells) * kCellPx * kCellPx;
  c.element_id = entry.id;
  c.quorum_enabled = entry.options.quorum_enabled;
  c.quorum_percent = entry.options.quorum_percent;
  c.plane = match.plane;
  c.origin_x = match.screen_x;
  c.origin_y = match.screen_y;
  c.width_px = entry.width_cells * kCellPx;
  c.height_px = entry.height_cells * kCellPx;
  c.origin_px = match.origin_px;
  c.origin_py = match.origin_py;
  c.mirrored = match.mirrored;
  c.claimed_indices = match.matched_cell_indices;
  return c;
}

const char *tie_criterion_label(TieCriterionV2 c) noexcept {
  switch (c) {
  case TieCriterionV2::Rank:
    return "higher rank";
  case TieCriterionV2::CompleteBeforePartial:
    return "complete match";
  case TieCriterionV2::MoreMatched:
    return "more matched members";
  case TieCriterionV2::LargerArea:
    return "larger area";
  case TieCriterionV2::LowerId:
    return "lower identifier";
  case TieCriterionV2::Placement:
    return "placement order";
  }
  return "unknown";
}

TieCriterionV2 deciding_criterion_v2(const RecognitionCandidateV2 &a,
                                     const RecognitionCandidateV2 &b) noexcept {
  if (a.rank != b.rank) {
    return TieCriterionV2::Rank;
  }
  if (a.complete != b.complete) {
    return TieCriterionV2::CompleteBeforePartial;
  }
  if (a.matched_count != b.matched_count) {
    return TieCriterionV2::MoreMatched;
  }
  if (a.area != b.area) {
    return TieCriterionV2::LargerArea;
  }
  if (a.element_id != b.element_id) {
    return TieCriterionV2::LowerId;
  }
  return TieCriterionV2::Placement;
}

bool is_candidate_better_v2(const RecognitionCandidateV2 &a,
                            const RecognitionCandidateV2 &b) noexcept {
  if (a.complete != b.complete) {
    return a.complete;
  }
  if (a.matched_count != b.matched_count) {
    return a.matched_count > b.matched_count;
  }
  if (a.area != b.area) {
    return a.area > b.area;
  }
  if (a.element_id != b.element_id) {
    return a.element_id < b.element_id;
  }
  if (a.plane != b.plane) {
    return a.plane < b.plane;
  }
  if (a.origin_y != b.origin_y) {
    return a.origin_y < b.origin_y;
  }
  if (a.origin_x != b.origin_x) {
    return a.origin_x < b.origin_x;
  }
  if (a.mirrored != b.mirrored) {
    return !a.mirrored;
  }
  return a.pose_orientation < b.pose_orientation;
}

ResolutionResultV2
resolve_candidates_v2(std::vector<RecognitionCandidateV2> candidates,
                      const DrawingCatalogV2 &drawing_catalog,
                      const FrameCellIndexV2 &cell_index,
                      std::size_t total_cells, std::size_t total_sprites) {
  ResolutionResultV2 out{};
  out.consumed_cells.assign(total_cells, 0);
  out.consumed_sprites.assign(total_sprites, 0);
  out.cell_owners.resize(total_cells);
  out.sprite_owners.resize(total_sprites);

  std::unordered_map<std::uint64_t, const DrawingEntryV2 *> drawing_by_id;
  for (const auto &e : drawing_catalog.entries()) {
    drawing_by_id.emplace(e.id, &e);
  }

  // R-6: ranks from highest to lowest.
  std::vector<std::uint8_t> ranks;
  for (const auto &c : candidates) {
    if (std::find(ranks.begin(), ranks.end(), c.rank) == ranks.end()) {
      ranks.push_back(c.rank);
    }
  }
  std::sort(ranks.begin(), ranks.end(), std::greater<>{});

  std::unordered_set<EvalKey, EvalKeyHash> evaluated;
  std::size_t epoch = 0; // +1 per acceptance: the free set only shrinks

  for (const std::uint8_t rank : ranks) {
    std::vector<RecognitionCandidateV2> pool;
    for (auto &c : candidates) {
      if (c.rank == rank) {
        pool.push_back(std::move(c));
      }
    }
    std::sort(pool.begin(), pool.end(), is_candidate_better_v2);

    std::size_t next = 0;
    while (next < pool.size()) {
      RecognitionCandidateV2 cand = std::move(pool[next]);
      ++next;
      ++out.stats.evaluations;

      const bool is_drawing = cand.kind_type == ElementKindV2::Drawing;
      auto &consumed = is_drawing ? out.consumed_cells : out.consumed_sprites;
      auto &owners = is_drawing ? out.cell_owners : out.sprite_owners;

      const OccupiedOwner *conflict = nullptr;
      for (const std::uint32_t idx : cand.claimed_indices) {
        if (idx < consumed.size() && consumed[idx] != 0) {
          conflict = &owners[idx];
          break;
        }
      }

      if (conflict == nullptr) {
        for (const std::uint32_t idx : cand.claimed_indices) {
          if (idx < consumed.size()) {
            consumed[idx] = 1;
            owners[idx] = OccupiedOwner{cand.element_id, cand.rank};
          }
        }
        out.accepted.push_back(std::move(cand));
        ++epoch;
        continue;
      }

      const OccupiedOwner winner_owner = *conflict;
      const EvalKey key{cand.kind_type,
                        cand.element_id,
                        cand.plane,
                        cand.origin_x,
                        cand.origin_y,
                        cand.mirrored,
                        cand.pose_orientation,
                        epoch};
      if (!evaluated.insert(key).second) {
        ++out.stats.repeated_evaluations;
        continue;
      }
      ++out.stats.reevaluations;

      const RecognitionCandidateV2 before = cand;
      bool still_passes = false;
      if (is_drawing) {
        const auto it = drawing_by_id.find(cand.element_id);
        still_passes =
            it != drawing_by_id.end() &&
            reevaluate_drawing(cand, *it->second, cell_index, consumed, owners);
      } else {
        still_passes = reevaluate_pose(cand, consumed);
      }

      if (still_passes) {
        pool.push_back(std::move(cand));
        std::sort(pool.begin() + static_cast<std::ptrdiff_t>(next), pool.end(),
                  is_candidate_better_v2);
        continue;
      }

      ResolutionLossDiagV2 loss{};
      loss.loser_id = before.element_id;
      loss.loser_rank = before.rank;
      loss.winner_id = winner_owner.element_id;
      loss.winner_rank = winner_owner.rank;
      loss.criterion = TieCriterionV2::Rank;
      for (const auto &w : out.accepted) {
        if (w.element_id == winner_owner.element_id &&
            w.rank == winner_owner.rank) {
          loss.criterion = deciding_criterion_v2(w, before);
          break;
        }
      }
      out.losses.push_back(loss);
    }
  }

  return out;
}

std::vector<ScreenRectV2> subtract_rect(ScreenRectV2 rect, ScreenRectV2 cut) {
  std::vector<ScreenRectV2> out;
  if (rect.empty()) {
    return out;
  }
  if (!rect.intersects(cut)) {
    out.push_back(rect);
    return out;
  }
  const int rx0 = rect.x;
  const int ry0 = rect.y;
  const int rx1 = rect.x + rect.width;
  const int ry1 = rect.y + rect.height;
  const int cx0 = (std::max)(rx0, cut.x);
  const int cy0 = (std::max)(ry0, cut.y);
  const int cx1 = (std::min)(rx1, cut.x + cut.width);
  const int cy1 = (std::min)(ry1, cut.y + cut.height);

  if (cy0 > ry0) {
    out.push_back(ScreenRectV2{rx0, ry0, rx1 - rx0, cy0 - ry0}); // above
  }
  if (ry1 > cy1) {
    out.push_back(ScreenRectV2{rx0, cy1, rx1 - rx0, ry1 - cy1}); // below
  }
  if (cx0 > rx0) {
    out.push_back(ScreenRectV2{rx0, cy0, cx0 - rx0, cy1 - cy0}); // left
  }
  if (rx1 > cx1) {
    out.push_back(ScreenRectV2{cx1, cy0, rx1 - cx1, cy1 - cy0}); // right
  }
  return out;
}

std::vector<ScreenRectV2> subtract_rect(std::span<const ScreenRectV2> rects,
                                        ScreenRectV2 cut) {
  std::vector<ScreenRectV2> out;
  for (const auto &r : rects) {
    auto pieces = subtract_rect(r, cut);
    out.insert(out.end(), pieces.begin(), pieces.end());
  }
  return out;
}

CompositionPlanV2
build_composition_plan_v2(const FrameObservation &obs,
                          const ResolutionResultV2 &resolved) {
  CompositionPlanV2 plan{};
  plan.suppressed_cells.assign(obs.cells.size(), 0);
  plan.suppressed_sprites.assign(obs.sprites.size(), 0);

  for (const auto &c : resolved.accepted) {
    HdDrawCmdV2 cmd{};
    cmd.element_id = c.element_id;
    cmd.kind_type = c.kind_type;
    cmd.rank = c.rank;
    cmd.plane = c.plane;
    cmd.full_rect =
        ScreenRectV2{c.origin_x, c.origin_y, c.width_px, c.height_px};
    std::vector<ScreenRectV2> visible{cmd.full_rect};

    if (c.kind_type == ElementKindV2::Drawing) {
      // R-7: only claimed members lose their original.
      for (const std::uint32_t ci : c.claimed_indices) {
        if (ci < plan.suppressed_cells.size()) {
          plan.suppressed_cells[ci] = 1;
        }
      }
      // RF-14.2: Plane A HD never draws inside the Window.
      if (c.plane == 0 && !obs.window.empty()) {
        visible = subtract_rect(
            visible, ScreenRectV2{obs.window.x, obs.window.y, obs.window.width,
                                  obs.window.height});
      }
    } else {
      for (const std::uint32_t si : c.claimed_indices) {
        if (si < plan.suppressed_sprites.size()) {
          plan.suppressed_sprites[si] = 1;
        }
      }
      // RF-8.3, DT-2: cut each member's undrawn lines (outside its hull).
      for (const auto &clip : c.pose_clips) {
        const ScreenRectV2 &r = clip.rect;
        if (clip.drawn_y1 <= clip.drawn_y0) {
          visible = subtract_rect(visible, r);
          continue;
        }
        if (clip.drawn_y0 > r.y) {
          visible = subtract_rect(
              visible, ScreenRectV2{r.x, r.y, r.width, clip.drawn_y0 - r.y});
        }
        if (clip.drawn_y1 < r.y + r.height) {
          visible = subtract_rect(visible,
                                  ScreenRectV2{r.x, clip.drawn_y1, r.width,
                                               r.y + r.height - clip.drawn_y1});
        }
      }
    }
    cmd.visible_rects = std::move(visible);
    plan.hd_draws.push_back(std::move(cmd));
  }
  return plan;
}

PlaneDimsV2 plane_dims_from_regs(std::span<const std::uint8_t> regs) noexcept {
  const auto cells = [](unsigned code) {
    return code == 1U ? 64 : (code == 3U ? 128 : 32);
  };
  PlaneDimsV2 dims{};
  if (regs.size() > 0x10) {
    dims.width = cells(regs[0x10] & 3U);
    dims.height = cells((regs[0x10] >> 4U) & 3U);
  }
  return dims;
}

std::vector<RecognitionCandidateV2>
pose_candidates_v2(const AytherPoseCatalogV2 *catalog,
                   const FrameObservation &obs) {
  if (catalog == nullptr || obs.sprites.empty())
    return {};
  std::vector<AytherSpriteAppearanceV2> apps(obs.sprites.size());
  for (size_t i = 0; i < obs.sprites.size(); ++i) {
    const ObservedSpriteV2 &sp = obs.sprites[i];
    AytherSpriteAppearanceV2 &a = apps[i];
    a.hash = sp.content_hash;
    a.screen_x = static_cast<int16_t>(sp.screen_x);
    a.screen_y = static_cast<int16_t>(sp.screen_y);
    a.drawn_y0 = sp.drawn_y0;
    a.drawn_y1 = sp.drawn_y1;
    a.slot = sp.slot;
    a.w_tiles = sp.width_tiles;
    a.h_tiles = sp.height_tiles;
    a.h_flip = sp.h_flip ? 1 : 0;
    a.v_flip = sp.v_flip ? 1 : 0;
    a.palette = sp.palette;
    a.transparent = sp.transparent ? 1 : 0;
    a.drawn = sp.drawn ? 1 : 0;
    a.partial_line_drop = sp.partial_line_drop ? 1 : 0;
    a.excused_by_outcome = sp.excused ? 1 : 0;
  }
  std::vector<AytherPoseMatchV2> matches(apps.size());
  std::vector<uint32_t> claims(apps.size());
  const uint32_t n_matches = ayther_pose_resolve_v2(
      catalog, apps.data(), static_cast<uint32_t>(apps.size()),
      static_cast<int16_t>(obs.mode.active_width),
      static_cast<int16_t>(obs.mode.active_height),
      obs.sprite_outcome_available ? 1 : 0, matches.data(),
      static_cast<uint32_t>(matches.size()), claims.data(),
      static_cast<uint32_t>(claims.size()));

  std::vector<RecognitionCandidateV2> candidates;
  candidates.reserve(n_matches);
  for (uint32_t m = 0; m < n_matches; ++m) {
    const AytherPoseMatchV2 &r = matches[m];
    RecognitionCandidateV2 c{};
    c.kind_type = ElementKindV2::Pose;
    c.rank = r.rank;
    c.complete = r.complete != 0;
    c.matched_count = r.matched_count;
    c.visible_count = r.visible_count;
    c.area = uint32_t(r.width_px) * r.height_px;
    c.element_id = r.element_id;
    c.quorum_enabled = r.quorum_enabled != 0;
    c.quorum_percent = r.quorum_percent;
    c.origin_x = r.origin_x;
    c.origin_y = r.origin_y;
    c.width_px = r.width_px;
    c.height_px = r.height_px;
    c.pose_orientation = r.orientation;
    for (uint32_t k = 0; k < r.claimed_count; ++k) {
      const uint32_t si = claims[r.claimed_first + k];
      const ObservedSpriteV2 &sp = obs.sprites[si];
      c.claimed_indices.push_back(si);
      PoseMemberClipV2 clip{};
      clip.rect = ScreenRectV2{sp.screen_x, sp.screen_y, sp.width_tiles * 8,
                               sp.height_tiles * 8};
      clip.drawn_y0 = sp.drawn ? sp.drawn_y0 : 0;
      clip.drawn_y1 = sp.drawn ? sp.drawn_y1 : 0;
      c.pose_clips.push_back(clip);
    }
    candidates.push_back(std::move(c));
  }
  return candidates;
}

FrameRecognitionV2 recognize_frame_v2(FrameObservation obs,
                                      const DrawingCatalogV2 &drawings,
                                      const DrawingPairIndexV2 &pairs,
                                      PlaneDimsV2 dims,
                                      std::vector<RecognitionCandidateV2> extra,
                                      DrawingMatchStateV2 *state) {
  FrameRecognitionV2 out;
  out.obs = std::move(obs);
  const FrameCellIndexV2 index(out.obs, dims.width, dims.height, dims.width,
                               dims.height);
  const std::vector<std::uint8_t> none(out.obs.cells.size(), 0);
  std::vector<RecognitionCandidateV2> candidates = std::move(extra);
  for (const CatalogMatchV2 &m :
       match_catalog_v2(drawings, pairs, index, none, nullptr, {}, state)) {
    candidates.push_back(
        make_drawing_candidate_v2(drawings.entries()[m.entry_index], m.match));
  }
  out.resolved =
      resolve_candidates_v2(std::move(candidates), drawings, index,
                            out.obs.cells.size(), out.obs.sprites.size());
  out.plan = build_composition_plan_v2(out.obs, out.resolved);
  return out;
}

std::uint64_t
digest_recognition_and_composition_v2(const ResolutionResultV2 &resolved,
                                      const CompositionPlanV2 &plan) noexcept {
  std::uint64_t h = kFnvOffset;
  fnv_mix_u32(h, static_cast<std::uint32_t>(resolved.accepted.size()));
  for (const auto &c : resolved.accepted) {
    fnv_mix_u8(h, static_cast<std::uint8_t>(c.kind_type));
    fnv_mix_u8(h, c.rank);
    fnv_mix_u8(h, c.complete ? 1U : 0U);
    fnv_mix_u64(h, c.element_id);
    fnv_mix_u32(h, static_cast<std::uint32_t>(c.matched_count));
    fnv_mix_u32(h, static_cast<std::uint32_t>(c.visible_count));
    fnv_mix_i32(h, c.origin_x);
    fnv_mix_i32(h, c.origin_y);
    fnv_mix_i32(h, c.width_px);
    fnv_mix_i32(h, c.height_px);
    fnv_mix_u8(h, c.mirrored ? 1U : 0U);
    fnv_mix_u8(h, c.pose_orientation);
    fnv_mix_u32(h, static_cast<std::uint32_t>(c.claimed_indices.size()));
    for (const std::uint32_t idx : c.claimed_indices) {
      fnv_mix_u32(h, idx);
    }
  }
  fnv_mix_u32(h, static_cast<std::uint32_t>(resolved.losses.size()));
  for (const auto &l : resolved.losses) {
    fnv_mix_u64(h, l.loser_id);
    fnv_mix_u64(h, l.winner_id);
    fnv_mix_u8(h, static_cast<std::uint8_t>(l.criterion));
  }
  for (const std::uint8_t s : plan.suppressed_cells) {
    fnv_mix_u8(h, s);
  }
  for (const std::uint8_t s : plan.suppressed_sprites) {
    fnv_mix_u8(h, s);
  }
  fnv_mix_u32(h, static_cast<std::uint32_t>(plan.hd_draws.size()));
  for (const auto &d : plan.hd_draws) {
    fnv_mix_u64(h, d.element_id);
    fnv_mix_u32(h, static_cast<std::uint32_t>(d.visible_rects.size()));
    for (const auto &r : d.visible_rects) {
      fnv_mix_i32(h, r.x);
      fnv_mix_i32(h, r.y);
      fnv_mix_i32(h, r.width);
      fnv_mix_i32(h, r.height);
    }
  }
  return h;
}

} // namespace ayther::session
