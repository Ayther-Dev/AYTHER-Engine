#include "audio_recognition/candidate_filter.hpp"

#include <algorithm>
#include <unordered_set>

namespace ayther::audio_recognition {

namespace {

void add_unique_piece(std::vector<size_t> &vec, const size_t piece_idx) {
  if (std::find(vec.begin(), vec.end(), piece_idx) == vec.end()) {
    vec.push_back(piece_idx);
  }
}

void index_note_refs(
    const ScoreNote &note, const size_t piece_idx,
    std::unordered_map<CandidateFilter::InstrumentKey, std::vector<size_t>,
                       CandidateFilter::InstrumentKeyHash> &by_inst,
    std::unordered_map<uint64_t, std::vector<size_t>> &by_sig) {
  add_unique_piece(by_inst[{note.instrument, note.chip}], piece_idx);
  if (note.match_rule == MatchRule::exact) {
    add_unique_piece(by_sig[note.signature], piece_idx);
  }
  for (const auto &var : note.variants) {
    add_unique_piece(by_inst[{var.instrument, note.chip}], piece_idx);
    if (var.match_rule == MatchRule::exact) {
      add_unique_piece(by_sig[var.signature], piece_idx);
    }
  }
}

} // namespace

CandidateFilter CandidateFilter::build(const Catalog &catalog) {
  CandidateFilter filter;
  const auto &pieces = catalog.pieces();
  for (size_t pi = 0; pi < pieces.size(); ++pi) {
    const CatalogScore *score = catalog.find_score(pieces[pi].score_id);
    if (score == nullptr || score->notes.empty()) {
      continue;
    }
    // Index opening notes (notes starting at the score's first tick).
    const uint64_t first_tick = score->notes.front().start_tick;
    for (const auto &note : score->notes) {
      if (note.start_tick > first_tick) {
        break;
      }
      index_note_refs(note, pi, filter.by_instrument_, filter.by_signature_);
    }
  }
  return filter;
}

FilterResult CandidateFilter::query(const Catalog &catalog,
                                    const NoteEvent &observed) const {
  FilterResult result;
  if (!observed.trusted) {
    return result;
  }

  std::vector<size_t> candidates;
  const auto it_inst =
      by_instrument_.find(InstrumentKey{observed.instrument, observed.chip});
  if (it_inst != by_instrument_.end()) {
    candidates.insert(candidates.end(), it_inst->second.begin(),
                      it_inst->second.end());
  }
  const auto it_sig = by_signature_.find(observed.signature);
  if (it_sig != by_signature_.end()) {
    candidates.insert(candidates.end(), it_sig->second.begin(),
                      it_sig->second.end());
  }

  std::sort(candidates.begin(), candidates.end());
  candidates.erase(std::unique(candidates.begin(), candidates.end()),
                   candidates.end());

  std::array<size_t, 4> lane_counts{};
  const auto &pieces = catalog.pieces();

  for (const size_t pi : candidates) {
    const CatalogScore *score = catalog.find_score(pieces[pi].score_id);
    if (score == nullptr || score->notes.empty()) {
      continue;
    }
    const uint64_t first_tick = score->notes.front().start_tick;
    bool matched = false;
    for (const auto &note : score->notes) {
      if (note.start_tick > first_tick) {
        break;
      }
      if (match_note(note, observed).matched) {
        matched = true;
        break;
      }
    }
    if (!matched) {
      continue;
    }

    const uint8_t lane_idx = static_cast<uint8_t>(pieces[pi].lane);
    if (lane_idx < 4) {
      if (lane_counts[lane_idx] >= kMaxCandidatesPerLane) {
        result.lane_exceeded[lane_idx] = true;
        continue;
      }
      ++lane_counts[lane_idx];
    }
    result.candidate_piece_indices.push_back(pi);
  }

  return result;
}

std::vector<size_t>
CandidateFilter::exhaustive_query(const Catalog &catalog,
                                  const NoteEvent &observed) {
  std::vector<size_t> out;
  if (!observed.trusted) {
    return out;
  }
  const auto &pieces = catalog.pieces();
  for (size_t pi = 0; pi < pieces.size(); ++pi) {
    const CatalogScore *score = catalog.find_score(pieces[pi].score_id);
    if (score == nullptr || score->notes.empty()) {
      continue;
    }
    const uint64_t first_tick = score->notes.front().start_tick;
    for (const auto &note : score->notes) {
      if (note.start_tick > first_tick) {
        break;
      }
      if (match_note(note, observed).matched) {
        out.push_back(pi);
        break;
      }
    }
  }
  return out;
}

} // namespace ayther::audio_recognition
