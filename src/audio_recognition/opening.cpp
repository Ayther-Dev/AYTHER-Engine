#include "audio_recognition/opening.hpp"
#include "audio_recognition/note_match.hpp"

#include <algorithm>
#include <unordered_set>

namespace ayther::audio_recognition {

namespace {

uint32_t count_opening_notes(const CatalogScore &score,
                             const GameTick window_span_ticks) {
  if (score.notes.empty()) {
    return 0;
  }
  const GameTick first = score.notes.front().start_tick;
  uint32_t count = 0;
  for (const auto &n : score.notes) {
    if (n.start_tick > first + window_span_ticks) {
      break;
    }
    ++count;
  }
  return count;
}

} // namespace

OpeningRecognizer::OpeningRecognizer(const Catalog &catalog,
                                     const GameTick tolerance_ticks)
    : catalog_(catalog), filter_(CandidateFilter::build(catalog)),
      tolerance_ticks_(tolerance_ticks) {}

void OpeningRecognizer::reset() { windows_.clear(); }

void OpeningRecognizer::discard_windows_of(const std::string &piece_id) {
  const auto &pieces = catalog_.pieces();
  std::erase_if(windows_, [&](const PendingWindow &w) {
    return w.piece_index < pieces.size() &&
           pieces[w.piece_index].id == piece_id;
  });
}

OpeningResult
OpeningRecognizer::process_frame(const uint32_t frame,
                                 const GameTick frame_tick,
                                 const std::vector<NoteEvent> &events,
                                 const std::string &active_main_piece_id) {
  OpeningResult result;

  // 1. Seed new candidate windows from note_on events via CandidateFilter.
  for (const auto &ev : events) {
    if (ev.kind != NoteEventKind::note_on || !ev.trusted) {
      continue;
    }
    const FilterResult fres = filter_.query(catalog_, ev);
    for (uint8_t l = 0; l < 4; ++l) {
      if (fres.lane_exceeded[l]) {
        Decision ex;
        ex.frame = frame;
        ex.tick = frame_tick;
        ex.lane = static_cast<LaneKind>(l);
        ex.kind = DecisionKind::candidate_excess;
        ex.reason = DecisionReason::candidate_limit_128_exceeded;
        ex.candidate_count = static_cast<uint32_t>(kMaxCandidatesPerLane);
        result.excess_decisions.push_back(std::move(ex));
      }
    }

    std::unordered_set<size_t> active_pieces;
    active_pieces.reserve(windows_.size() +
                          fres.candidate_piece_indices.size());
    for (const auto &w : windows_) {
      active_pieces.insert(w.piece_index);
    }
    for (const size_t pi : fres.candidate_piece_indices) {
      if (!active_pieces.insert(pi).second) {
        continue;
      }
      const auto &piece = catalog_.pieces()[pi];
      const CatalogScore *score = catalog_.score_at(piece.score_index);
      if (score == nullptr || score->notes.empty()) {
        continue;
      }
      // Opening span covers up to 4 notes or 2 instants.
      const uint32_t opening_n =
          std::min<uint32_t>(static_cast<uint32_t>(score->notes.size()), 4u);
      uint64_t total_w = 0;
      for (uint32_t i = 0; i < opening_n; ++i) {
        total_w += specificity_weight(score->notes[i].match_rule);
      }
      PendingWindow w;
      w.piece_index = pi;
      w.anchor_tick = ev.tick;
      w.opening_note_count = opening_n;
      w.total_weight = total_w;
      w.note_matched.assign(opening_n, false);
      windows_.push_back(std::move(w));
    }
  }

  // 2. Match incoming trusted note_on events against active candidate windows.
  bool any_instant = false;
  for (const auto &ev : events) {
    if (ev.kind != NoteEventKind::note_on || !ev.trusted) {
      continue;
    }
    any_instant = true;
    for (auto &w : windows_) {
      const auto &piece = catalog_.pieces()[w.piece_index];
      const CatalogScore *score = catalog_.score_at(piece.score_index);
      if (score == nullptr || score->notes.empty()) {
        continue;
      }
      const GameTick score_base = score->notes.front().start_tick;
      for (uint32_t i = 0; i < w.opening_note_count; ++i) {
        if (w.note_matched[i]) {
          continue;
        }
        const auto &exp = score->notes[i];
        const GameTick expected_tick =
            w.anchor_tick + (exp.start_tick - score_base);
        const GameTick diff = ev.tick >= expected_tick
                                  ? (ev.tick - expected_tick)
                                  : (expected_tick - ev.tick);
        if (diff > tolerance_ticks_) {
          continue;
        }
        const auto m = match_note(exp, ev);
        if (m.matched) {
          w.note_matched[i] = true;
          w.fulfilled_notes += 1;
          w.fulfilled_weight += m.weight;
          if (w.fulfilled_notes == 1 || ev.tick != w.last_matched_tick) {
            w.distinct_instants += 1;
            w.last_matched_tick = ev.tick;
          }
          break;
        }
      }
    }
  }

  if (windows_.empty()) {
    return result;
  }

  // 3. Rank candidates by completeness (A-3) in a single linear pass (top 2).
  auto score_of = [&](const size_t wi) {
    const auto &w = windows_[wi];
    const auto &piece = catalog_.pieces()[w.piece_index];
    CandidateScore cs;
    cs.lane = piece.lane;
    cs.fulfilled_weight = w.fulfilled_weight;
    cs.total_weight = w.total_weight;
    cs.fulfilled_notes = w.fulfilled_notes;
    cs.distinct_instants = w.distinct_instants;
    cs.lead_instants = w.lead_instants;
    cs.priority = piece.priority;
    return cs;
  };
  size_t best1_wi = 0;
  CandidateScore best1_cs = score_of(0);
  size_t best2_wi = SIZE_MAX;
  CandidateScore best2_cs{};
  for (size_t wi = 1; wi < windows_.size(); ++wi) {
    CandidateScore cs = score_of(wi);
    if (compare_completeness(cs, best1_cs) > 0) {
      best2_wi = best1_wi;
      best2_cs = best1_cs;
      best1_wi = wi;
      best1_cs = cs;
    } else if (best2_wi == SIZE_MAX || compare_completeness(cs, best2_cs) > 0) {
      best2_wi = wi;
      best2_cs = cs;
    }
  }

  const size_t leader_wi = best1_wi;
  if (any_instant) {
    const bool strictly_ahead =
        best2_wi == SIZE_MAX || compare_completeness(best1_cs, best2_cs) > 0;
    for (size_t wi = 0; wi < windows_.size(); ++wi) {
      if (wi == leader_wi) {
        if (strictly_ahead) {
          windows_[wi].lead_instants += 1;
        }
      } else {
        windows_[wi].lead_instants = 0;
      }
    }
  }

  auto &leader_w = windows_[leader_wi];
  CandidateScore leader_score = best1_cs;
  leader_score.lead_instants = leader_w.lead_instants;

  const bool full_short_opening =
      leader_w.opening_note_count < 4 &&
      leader_w.fulfilled_notes == leader_w.opening_note_count;
  const bool unambiguous_single_instant =
      windows_.size() == 1 && leader_w.distinct_instants == 1 &&
      leader_w.fulfilled_notes >= 2 &&
      (active_main_piece_id.empty() ||
       active_main_piece_id != catalog_.pieces()[leader_w.piece_index].id);

  if (full_short_opening || unambiguous_single_instant ||
      has_required_margin(leader_score, leader_w.opening_note_count)) {
    const auto &piece = catalog_.pieces()[leader_w.piece_index];
    result.decided = true;
    result.is_restart =
        (!active_main_piece_id.empty() && active_main_piece_id == piece.id);
    result.decided_by_priority =
        (best2_wi != SIZE_MAX &&
         best1_cs.fulfilled_weight == best2_cs.fulfilled_weight &&
         best1_cs.total_weight == best2_cs.total_weight &&
         best1_cs.priority != best2_cs.priority);
    result.piece_id = piece.id;
    result.lane = piece.lane;
    result.anchor_tick = leader_w.anchor_tick;
    result.candidate_count = static_cast<uint32_t>(windows_.size());
    windows_.clear();
  }

  (void)count_opening_notes;
  return result;
}

} // namespace ayther::audio_recognition
