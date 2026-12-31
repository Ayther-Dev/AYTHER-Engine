#include "audio_recognition/completeness.hpp"

#include <algorithm>

namespace ayther::audio_recognition {

namespace {

struct U128 {
  uint64_t hi = 0;
  uint64_t lo = 0;
};

U128 mul_u64(const uint64_t a, const uint64_t b) noexcept {
  const uint64_t a_lo = a & 0xFFFFFFFFULL;
  const uint64_t a_hi = a >> 32;
  const uint64_t b_lo = b & 0xFFFFFFFFULL;
  const uint64_t b_hi = b >> 32;

  const uint64_t p00 = a_lo * b_lo;
  const uint64_t p01 = a_lo * b_hi;
  const uint64_t p10 = a_hi * b_lo;
  const uint64_t p11 = a_hi * b_hi;

  const uint64_t mid =
      (p00 >> 32) + (p01 & 0xFFFFFFFFULL) + (p10 & 0xFFFFFFFFULL);
  const uint64_t lo = (p00 & 0xFFFFFFFFULL) | (mid << 32);
  const uint64_t hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
  return U128{hi, lo};
}

int cmp_u128(const U128 &a, const U128 &b) noexcept {
  if (a.hi != b.hi) {
    return a.hi > b.hi ? 1 : -1;
  }
  if (a.lo != b.lo) {
    return a.lo > b.lo ? 1 : -1;
  }
  return 0;
}

} // namespace

RankResult rank_candidates(const CandidateScore &a,
                           const CandidateScore &b) noexcept {
  if (a.total_weight == 0 && b.total_weight > 0) {
    return {-1, RankCriterion::completeness};
  }
  if (b.total_weight == 0 && a.total_weight > 0) {
    return {1, RankCriterion::completeness};
  }
  if (a.total_weight > 0 && b.total_weight > 0) {
    const U128 lhs = mul_u64(a.fulfilled_weight, b.total_weight);
    const U128 rhs = mul_u64(b.fulfilled_weight, a.total_weight);
    const int ratio_cmp = cmp_u128(lhs, rhs);
    if (ratio_cmp != 0) {
      return {ratio_cmp, RankCriterion::completeness};
    }
  }
  if (a.fulfilled_weight != b.fulfilled_weight) {
    return {a.fulfilled_weight > b.fulfilled_weight ? 1 : -1,
            RankCriterion::fulfilled_weight};
  }
  if (a.in_resume_window != b.in_resume_window) {
    return {a.in_resume_window ? 1 : -1, RankCriterion::resume_window};
  }
  // The expected one goes first among those it takes turns with, and keeps its
  // place against the others: so the ranking has no cycles.
  const auto priority_of = [](const CandidateScore &c) {
    return c.expected_next ? std::max(c.priority, c.turns_priority)
                           : c.priority;
  };
  const int by_order =
      static_cast<int>(a.expected_next) - static_cast<int>(b.expected_next);
  const int by_priority =
      static_cast<int>(priority_of(a)) - static_cast<int>(priority_of(b));
  if (const int order = by_priority != 0 ? by_priority : by_order; order != 0) {
    const bool own_priority =
        order > 0 ? a.priority > b.priority : b.priority > a.priority;
    return {order > 0 ? 1 : -1,
            own_priority ? RankCriterion::priority : RankCriterion::order};
  }
  if (a.piece_id != b.piece_id) {
    return {a.piece_id < b.piece_id ? 1 : -1, RankCriterion::piece_id};
  }
  return {};
}

int compare_completeness(const CandidateScore &a,
                         const CandidateScore &b) noexcept {
  return rank_candidates(a, b).order;
}

bool has_minimum_evidence(const CandidateScore &c,
                          const uint32_t opening_note_count) noexcept {
  if (opening_note_count > 0 && opening_note_count < 4) {
    return c.fulfilled_notes >= opening_note_count;
  }
  // An opening longer than 4 notes starts with a chord, and part of a chord is
  // heard again and again inside the piece: only all of it is its start.
  return c.fulfilled_notes >= std::max(opening_note_count, 4u) &&
         c.distinct_instants >= 2;
}

bool has_required_margin(const CandidateScore &leader,
                         const uint32_t opening_note_count) noexcept {
  return leader.lead_instants >= 2 &&
         has_minimum_evidence(leader, opening_note_count);
}

} // namespace ayther::audio_recognition
