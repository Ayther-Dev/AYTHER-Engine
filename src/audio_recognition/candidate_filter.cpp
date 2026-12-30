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
    const CatalogScore *score = catalog.score_at(pieces[pi].score_index);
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
  for (auto &[k, vec] : filter.by_instrument_) {
    std::sort(vec.begin(), vec.end());
    vec.erase(std::unique(vec.begin(), vec.end()), vec.end());
  }
  for (auto &[k, vec] : filter.by_signature_) {
    std::sort(vec.begin(), vec.end());
    vec.erase(std::unique(vec.begin(), vec.end()), vec.end());
  }
  return filter;
}

FilterResult CandidateFilter::query(const Catalog &catalog,
                                    const NoteEvent &observed) const {
  FilterResult result;
  if (!observed.trusted) {
    return result;
  }

  std::vector<size_t> merged;
  const size_t *cand_data = nullptr;
  size_t cand_size = 0;
  const auto it_inst =
      by_instrument_.find(InstrumentKey{observed.instrument, observed.chip});
  const auto it_sig = by_signature_.find(observed.signature);
  if (it_inst != by_instrument_.end() && it_sig != by_signature_.end()) {
    merged.reserve(it_inst->second.size() + it_sig->second.size());
    std::set_union(it_inst->second.begin(), it_inst->second.end(),
                   it_sig->second.begin(), it_sig->second.end(),
                   std::back_inserter(merged));
    cand_data = merged.data();
    cand_size = merged.size();
  } else if (it_inst != by_instrument_.end()) {
    cand_data = it_inst->second.data();
    cand_size = it_inst->second.size();
  } else if (it_sig != by_signature_.end()) {
    cand_data = it_sig->second.data();
    cand_size = it_sig->second.size();
  }

  std::array<size_t, 4> lane_counts{};
  const auto &pieces = catalog.pieces();

  for (size_t ci = 0; ci < cand_size; ++ci) {
    const size_t pi = cand_data[ci];
    const uint8_t lane_idx = static_cast<uint8_t>(pieces[pi].lane);
    if (lane_idx < 4 && result.lane_exceeded[lane_idx]) {
      continue;
    }
    const CatalogScore *score = catalog.score_at(pieces[pi].score_index);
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

    if (lane_idx < 4) {
      if (lane_counts[lane_idx] >= kMaxCandidatesPerLane) {
        result.lane_exceeded[lane_idx] = true;
        if (result.lane_exceeded[0] && result.lane_exceeded[1] &&
            result.lane_exceeded[2] && result.lane_exceeded[3]) {
          break;
        }
        continue;
      }
      ++lane_counts[lane_idx];
    }
    result.candidate_piece_indices.push_back(pi);
  }

  return result;
}

std::vector<CandidateFilter::NearMiss>
CandidateFilter::near_misses(const Catalog &catalog,
                             const NoteEvent &observed) const {
  std::vector<NearMiss> out;
  const auto it =
      by_instrument_.find(InstrumentKey{observed.instrument, observed.chip});
  if (!observed.trusted || it == by_instrument_.end()) {
    return out;
  }
  for (const size_t pi : it->second) {
    const CatalogScore *score =
        catalog.score_at(catalog.pieces()[pi].score_index);
    if (score == nullptr || score->notes.empty()) {
      continue;
    }
    const uint64_t first_tick = score->notes.front().start_tick;
    const ScoreNote *expected = nullptr;
    bool matched = false;
    for (const auto &note : score->notes) {
      if (note.start_tick > first_tick) {
        break;
      }
      if (match_note(note, observed).matched) {
        matched = true;
        break;
      }
      if (expected == nullptr && note.instrument == observed.instrument &&
          note.chip == observed.chip) {
        expected = &note;
      }
    }
    if (!matched && expected != nullptr) {
      out.push_back({pi, expected});
    }
  }
  return out;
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
    const CatalogScore *score = catalog.score_at(pieces[pi].score_index);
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
