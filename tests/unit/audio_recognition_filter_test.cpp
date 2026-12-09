#include "audio_recognition/candidate_filter.hpp"
#include "audio_recognition/note_match.hpp"

#include <cstdio>
#include <vector>

namespace {

void check(const bool condition, const char *message, int &failures) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
  }
}

} // namespace

int main() {
  using namespace ayther::audio_recognition;
  int failures = 0;

  // --- T-2.02: Table test for note matching rules & variants ---
  {
    ScoreNote expected;
    expected.signature = 0x1001ULL;
    expected.instrument = 0xA001ULL;
    expected.pitch = 60;
    expected.match_rule = MatchRule::exact;
    expected.variants = {
        NoteVariant{0x2001ULL, 0xA001ULL, 62, MatchRule::instrument_and_pitch},
        NoteVariant{0x3001ULL, 0xB001ULL, 65, MatchRule::instrument_only},
    };

    // Exact match (weight 3), even if current pitch drifted via vibrato.
    NoteEvent obs_exact;
    obs_exact.signature = 0x1001ULL;
    obs_exact.instrument = 0xA001ULL;
    obs_exact.initial_pitch = 60;
    obs_exact.pitch = 61; // vibrato drift after key-on
    const auto r_exact = match_note(expected, obs_exact);
    check(r_exact.matched && !r_exact.via_variant && r_exact.weight == 3,
          "exact rule matches initial_pitch with weight 3", failures);

    // Variant 1: instrument_and_pitch (weight 2).
    NoteEvent obs_var1;
    obs_var1.signature = 0x9999ULL;
    obs_var1.instrument = 0xA001ULL;
    obs_var1.initial_pitch = 62;
    const auto r_var1 = match_note(expected, obs_var1);
    check(r_var1.matched && r_var1.via_variant && r_var1.weight == 2,
          "variant instrument_and_pitch matches with weight 2", failures);

    // Variant 2: instrument_only (weight 1), different pitch.
    NoteEvent obs_var2;
    obs_var2.signature = 0x8888ULL;
    obs_var2.instrument = 0xB001ULL;
    obs_var2.initial_pitch = 72;
    const auto r_var2 = match_note(expected, obs_var2);
    check(r_var2.matched && r_var2.via_variant && r_var2.weight == 1,
          "variant instrument_only matches transposed pitch with weight 1",
          failures);

    // Untrusted channel never matches (RF-3.1).
    obs_exact.trusted = false;
    check(!match_note(expected, obs_exact).matched,
          "untrusted note never matches", failures);

    // Non-matching instrument & signature.
    NoteEvent obs_miss;
    obs_miss.signature = 0x7777ULL;
    obs_miss.instrument = 0xC001ULL;
    obs_miss.initial_pitch = 60;
    check(!match_note(expected, obs_miss).matched,
          "unrelated note does not match", failures);
  }

  // --- T-2.03 (T-EQ-1): Inverted index filter == exhaustive search + 128 cap
  // ---
  {
    std::vector<CatalogPiece> pieces;
    std::vector<CatalogScore> scores;

    // 100 pieces in main_music sharing instrument 0xA001 (within 128 cap).
    for (int i = 0; i < 100; ++i) {
      const std::string sid = "s_" + std::to_string(i);
      const std::string pid = "p_" + std::to_string(i);
      CatalogPiece pc;
      pc.id = pid;
      pc.score_id = sid;
      pc.lane = LaneKind::main_music;
      pieces.push_back(std::move(pc));

      CatalogScore sc;
      sc.id = sid;
      ScoreNote n;
      n.signature = 0x5000ULL + static_cast<uint64_t>(i);
      n.instrument = (i % 2 == 0) ? 0xA001ULL : 0xA002ULL;
      n.chip = 0;
      n.pitch = 60;
      n.match_rule = MatchRule::instrument_and_pitch;
      sc.notes.push_back(n);
      scores.push_back(std::move(sc));
    }

    const Catalog cat = Catalog::from_data("eq-1", 8, pieces, {}, scores);
    const CandidateFilter filter = CandidateFilter::build(cat);

    NoteEvent ev;
    ev.instrument = 0xA001ULL;
    ev.chip = 0;
    ev.initial_pitch = 60;
    ev.signature = 0x5000ULL;

    const FilterResult fres = filter.query(cat, ev);
    const std::vector<size_t> exh = CandidateFilter::exhaustive_query(cat, ev);
    check(!fres.lane_exceeded[0], "100 candidates does not exceed 128 cap",
          failures);
    check(fres.candidate_piece_indices == exh,
          "T-EQ-1: filter matches exhaustive search (50 candidates)", failures);

    // Now test 130 matching pieces in main_music -> capped at 128 &
    // lane_exceeded=true.
    std::vector<CatalogPiece> big_pieces;
    std::vector<CatalogScore> big_scores;
    for (int i = 0; i < 130; ++i) {
      const std::string sid = "bs_" + std::to_string(i);
      CatalogPiece pc;
      pc.id = "bp_" + std::to_string(i);
      pc.score_id = sid;
      pc.lane = LaneKind::main_music;
      big_pieces.push_back(std::move(pc));

      CatalogScore sc;
      sc.id = sid;
      ScoreNote n;
      n.signature = 0x9000ULL;
      n.instrument = 0xA001ULL;
      n.chip = 0;
      n.pitch = 60;
      n.match_rule = MatchRule::exact;
      sc.notes.push_back(n);
      big_scores.push_back(std::move(sc));
    }
    const Catalog big_cat =
        Catalog::from_data("cap-128", 8, big_pieces, {}, big_scores);
    const CandidateFilter big_filter = CandidateFilter::build(big_cat);
    NoteEvent ev_big;
    ev_big.signature = 0x9000ULL;
    ev_big.instrument = 0xA001ULL;
    ev_big.chip = 0;
    ev_big.initial_pitch = 60;
    const FilterResult big_res = big_filter.query(big_cat, ev_big);
    check(big_res.candidate_piece_indices.size() == kMaxCandidatesPerLane,
          "candidates capped at 128 per lane", failures);
    check(big_res.lane_exceeded[0],
          "lane_exceeded flagged when > 128 candidates in lane (RF-4.2)",
          failures);
  }

  return failures == 0 ? 0 : 1;
}
