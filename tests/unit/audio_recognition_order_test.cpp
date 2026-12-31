// The author's order (D-33 of spec 013): where each lane is, how it breaks a
// tie, and which Sequences sound together.
#include "audio_recognition/completeness.hpp"
#include "audio_recognition/order.hpp"
#include "audio_recognition/pipeline.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

#define TEST_CHECK(cond)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "TEST_CHECK failed at line %d: %s\n", __LINE__,     \
                   #cond);                                                     \
      std::abort();                                                            \
    }                                                                          \
  } while (false)

namespace {

using namespace ayther::audio_recognition;

struct Tune {
  std::string id;
  bool over = false; ///< an independent Sequence, not a section
  uint8_t channel = 0;
  uint64_t instrument = 0;
  std::vector<std::pair<GameTick, uint8_t>> notes; ///< tick and pitch
  uint8_t priority = 0;
};

Catalog catalog_of(const std::vector<Tune> &tunes,
                   std::vector<CatalogOrderLane> order) {
  std::vector<CatalogPiece> pieces;
  std::vector<CatalogSequence> seqs;
  std::vector<CatalogScore> scores;
  for (const auto &t : tunes) {
    CatalogScore sc;
    sc.id = "sc_" + t.id;
    for (const auto &[tick, pitch] : t.notes) {
      ScoreNote n;
      n.start_tick = tick;
      n.end_tick = tick + 8;
      n.channel = t.channel;
      n.signature = t.instrument * 100 + pitch;
      n.instrument = t.instrument;
      n.pitch = pitch;
      n.part_id = 1;
      sc.notes.push_back(n);
    }
    CatalogSequence s;
    s.id = t.id;
    s.score_id = sc.id;
    s.hd_asset_path = "audio/" + t.id + ".ogg";
    s.independent = t.over;
    scores.push_back(std::move(sc));
    if (!t.over) {
      CatalogPiece p;
      p.id = s.piece_id = t.id;
      p.score_id = s.score_id;
      p.priority = t.priority;
      p.parts.push_back({1, "all", true, false});
      s.part_id = 1;
      pieces.push_back(std::move(p));
    }
    seqs.push_back(std::move(s));
  }
  return Catalog::from_data("order", 8, std::move(pieces), std::move(seqs),
                            std::move(scores), std::move(order));
}

/// Plays the tunes at their ticks; `frame:id` of everything that opens.
std::string play(const std::vector<Tune> &tunes, const Catalog &cat,
                 const std::vector<std::pair<GameTick, std::string>> &score,
                 std::vector<std::string> *codes = nullptr) {
  std::map<uint32_t, std::vector<NoteEvent>> frames;
  uint32_t last = 0;
  for (const auto &[start, id] : score) {
    for (const auto &t : tunes) {
      if (t.id != id) {
        continue;
      }
      for (const auto &[tick, pitch] : t.notes) {
        NoteEvent ev;
        ev.frame = static_cast<uint32_t>(start + tick);
        ev.tick = ev.frame;
        ev.channel = t.channel;
        ev.signature = t.instrument * 100 + pitch;
        ev.instrument = t.instrument;
        ev.pitch = ev.initial_pitch = pitch;
        frames[ev.frame].push_back(ev);
        ev.kind = NoteEventKind::note_off;
        ev.frame += 8;
        ev.tick += 8;
        auto &end = frames[ev.frame];
        end.insert(end.begin(), ev);
        last = std::max(last, ev.frame);
      }
    }
  }
  RecognitionPipeline pipe(cat);
  TraceSink trace;
  if (codes != nullptr) {
    pipe.set_trace(&trace);
  }
  std::string out;
  for (uint32_t f = 0; f <= last; ++f) {
    const auto r = pipe.process_frame(f, f, frames[f]);
    for (const auto &d : r.frame_decisions.decisions) {
      if (d.kind == DecisionKind::open_piece ||
          d.kind == DecisionKind::restart_piece ||
          d.kind == DecisionKind::replace_piece ||
          d.kind == DecisionKind::open_independent) {
        out += (out.empty() ? "" : " ") + std::to_string(f) + ":" +
               (d.piece_id.empty() ? d.sequence_id : d.piece_id);
      }
    }
    if (codes != nullptr) {
      for (const auto &rec : trace.drain().records) {
        if (rec.code == "TRACE_OUT_OF_ORDER") {
          codes->push_back(std::to_string(rec.frame) + ":" + rec.piece_id +
                           "<" + rec.rival_id);
        }
        for (const auto &c : rec.candidates) {
          if (!c.code.empty()) {
            codes->push_back(std::string(c.code));
          }
        }
      }
    }
  }
  return out;
}

void expect(const std::string &got, const std::string &want, const int line) {
  if (got != want) {
    std::fprintf(stderr, "line %d\n  got  %s\n  want %s\n", line, got.c_str(),
                 want.c_str());
    std::abort();
  }
}
#define EXPECT(got, want) expect((got), (want), __LINE__)

void test_position() {
  const std::vector<Tune> tunes{
      {"intro", false, 1, 7, {{0, 40}}}, {"a", false, 1, 7, {{0, 41}}},
      {"b", false, 1, 7, {{0, 42}}},     {"m1", true, 0, 8, {{0, 50}}},
      {"m2", true, 0, 8, {{0, 51}}},     {"other", false, 1, 7, {{0, 43}}}};
  const Catalog cat =
      catalog_of(tunes, {{"p", 0, {"intro", "a", "a", "b"}, {{2, 3}}},
                         {"p", 1, {"m1", "m2"}, std::nullopt}});
  OrderTracker o(cat);
  const size_t s = o.lane_of("intro");
  const size_t m = o.lane_of("m1");
  TEST_CHECK(s != m && o.same_piece(s, m) && o.lane_of("a") == s);
  TEST_CHECK(o.lane_of("other") == OrderTracker::kNone);
  TEST_CHECK(!o.expects(OrderTracker::kNone, "other"));
  TEST_CHECK(o.expects(s, "intro") && o.expects(m, "m1"));
  o.main_opened("intro");
  TEST_CHECK(o.expects(s, "a") && !o.expects(s, "b"));
  o.over_opened("m1");
  TEST_CHECK(o.expects(m, "m2"));
  o.main_opened("a");
  TEST_CHECK(o.expects(s, "a"));
  o.main_opened("a");
  o.main_opened("b"); // and around
  TEST_CHECK(o.expects(s, "a") && o.expects(m, "m2"));
  // `b` when `a` was expected: it moves there.
  o.main_opened("b");
  TEST_CHECK(o.expects(s, "a"));
  // The one that plays, found again, stays where it was.
  o.main_found("b");
  TEST_CHECK(o.expects(s, "a"));
  // A wrong opening leaves no mark, nor in the lanes it started again.
  o.main_opened("intro");
  TEST_CHECK(o.expects(m, "m1"));
  o.undo_main();
  o.undo_main();
  TEST_CHECK(o.expects(s, "a") && o.expects(m, "m2"));
  o.over_opened("m2");
  TEST_CHECK(!o.expects(m, "m1") && !o.expects(m, "m2")); // the last one
  o.undo_over("m2");
  TEST_CHECK(o.expects(m, "m2"));
  // The music starts again.
  o.main_opened("intro");
  TEST_CHECK(o.expects(s, "a") && o.expects(m, "m1"));
  // The melody that was playing closes after that: its lane stays at the start.
  o.over_opened("m1");
  o.main_opened("a");
  o.main_opened("intro");
  o.undo_over("m1");
  TEST_CHECK(o.expects(m, "m1"));
  // Another piece: this one, if it comes back, starts.
  o.main_opened("a");
  o.main_opened("other");
  TEST_CHECK(o.expects(s, "intro"));
  o.forget();
  TEST_CHECK(!o.expects(s, "intro") && !o.expects(m, "m1"));
  o.main_found("b");
  TEST_CHECK(o.expects(s, "a"));
  o.rewind();
  TEST_CHECK(o.expects(s, "intro") && o.expects(m, "m1"));
}

/// The first section also closes the round: going around is not a start.
void test_a_loop_is_not_a_restart() {
  const std::vector<Tune> tunes{{"a", false, 1, 7, {{0, 41}}},
                                {"b", false, 1, 7, {{0, 42}}},
                                {"m1", true, 0, 8, {{0, 50}}},
                                {"m2", true, 0, 8, {{0, 51}}}};
  const Catalog cat = catalog_of(tunes, {{"p", 0, {"a", "b"}, {{0, 1}}},
                                         {"p", 1, {"m1", "m2"}, {{0, 1}}}});
  OrderTracker o(cat);
  o.main_opened("a");
  o.over_opened("m1");
  o.main_opened("b");
  o.main_opened("a");
  TEST_CHECK(o.expects(o.lane_of("m1"), "m2"));
}

/// What does not follow the order is told, and only that.
void test_deviations() {
  const std::vector<Tune> tunes{
      {"intro", false, 1, 7, {{0, 40}}}, {"a", false, 1, 7, {{0, 41}}},
      {"b", false, 1, 7, {{0, 42}}},     {"m1", true, 0, 8, {{0, 50}}},
      {"m2", true, 0, 8, {{0, 51}}},     {"other", false, 1, 7, {{0, 43}}}};
  const Catalog cat =
      catalog_of(tunes, {{"p", 0, {"intro", "a", "b"}, {{1, 2}}},
                         {"p", 1, {"m1", "m2"}, std::nullopt}});
  OrderTracker o(cat);
  const auto told = [&] {
    std::string out;
    for (const auto &d : o.take_deviations()) {
      out += (out.empty() ? "" : " ") + d.id + "<" + d.expected;
    }
    return out;
  };
  for (const char *id : {"intro", "a", "b", "a"}) {
    o.main_opened(id);
  }
  o.over_opened("m1");
  o.over_opened("m2");
  o.over_opened("m2"); // after the last one nothing is expected
  EXPECT(told(), "");
  o.main_opened("a");
  EXPECT(told(), "a<b");
  EXPECT(told(), "");
  // The music starts again, or is found inside.
  o.main_opened("intro");
  o.main_found("b");
  EXPECT(told(), "");
  o.over_opened("m2");
  EXPECT(told(), "m2<m1");
  // Back from another piece, or from nowhere known.
  o.main_opened("other");
  o.main_opened("b");
  o.forget();
  o.main_opened("b");
  o.over_opened("m2");
  EXPECT(told(), "");
}

void test_rank() {
  const auto score = [](const uint8_t priority, const bool next,
                        const uint8_t turns) {
    CandidateScore c;
    c.fulfilled_weight = c.total_weight = 4;
    c.priority = priority;
    c.expected_next = next;
    c.turns_priority = turns;
    return c;
  };
  const CandidateScore next = score(1, true, 5);
  const CandidateScore turn = score(5, false, 5);
  const CandidateScore outside = score(3, false, 0);
  const CandidateScore above = score(9, false, 0);
  // No cycle: next > turn > outside, and next > outside too.
  TEST_CHECK(rank_candidates(next, turn).order > 0 &&
             rank_candidates(next, turn).criterion == RankCriterion::order);
  TEST_CHECK(rank_candidates(turn, next).order < 0 &&
             rank_candidates(turn, next).criterion == RankCriterion::order);
  TEST_CHECK(compare_completeness(turn, outside) > 0 &&
             compare_completeness(next, outside) > 0);
  // The author's priority over the whole piece still counts.
  TEST_CHECK(compare_completeness(above, next) > 0);
  CandidateScore heard = score(0, false, 0);
  heard.fulfilled_weight = heard.total_weight = 8;
  TEST_CHECK(compare_completeness(heard, next) > 0); // what was heard first
}

/// Two loops that start alike and are told apart 30 ticks later.
void test_ties_between_sections() {
  std::vector<Tune> tunes{
      {"intro", false, 1, 7, {{0, 40}, {10, 41}, {20, 42}, {30, 43}, {40, 44}}},
      {"a", false, 1, 7, {{0, 60}, {10, 61}, {20, 62}, {30, 63}, {40, 64}}},
      {"b", false, 1, 7, {{0, 60}, {10, 61}, {20, 62}, {30, 73}, {40, 74}}}};
  const std::vector<std::pair<GameTick, std::string>> music{
      {0, "intro"}, {50, "a"}, {100, "b"}, {150, "a"}, {200, "b"}};
  const Catalog plain = catalog_of(tunes, {});
  // Without an order the first of the catalog enters, and is corrected. To
  // start itself again it takes a second note.
  EXPECT(play(tunes, plain, music),
         "0:intro 50:a 110:a 130:b 150:a 210:a 230:b");
  const Catalog ordered =
      catalog_of(tunes, {{"p", 0, {"intro", "a", "b"}, {{1, 2}}}});
  std::vector<std::string> codes;
  EXPECT(play(tunes, ordered, music, &codes), "0:intro 50:a 100:b 150:a 200:b");
  TEST_CHECK(std::find(codes.begin(), codes.end(), "TRACE_LOST_ORDER") !=
             codes.end());
  // The hint goes before the author's priority.
  tunes[1].priority = 9;
  EXPECT(play(tunes, catalog_of(tunes, ordered.order()), music),
         "0:intro 50:a 100:b 150:a 200:b");
  // A wrong order costs a correction, not the piece.
  const Catalog wrong =
      catalog_of(tunes, {{"p", 0, {"intro", "b", "a"}, {{1, 2}}}});
  codes.clear();
  EXPECT(play(tunes, wrong, music, &codes),
         "0:intro 50:b 80:a 100:b 150:a 200:b");
  std::erase_if(codes, [](const std::string &c) { return c[0] == 'T'; });
  TEST_CHECK(codes == std::vector<std::string>{"80:a<b"});
}

void test_lanes_of_melodies() {
  // `m1` and `m2` share the instrument on different channels; `m3` has another.
  const std::vector<Tune> tunes{
      {"loop", false, 1, 7, {{0, 40}, {10, 41}, {20, 42}, {30, 43}, {90, 44}}},
      {"m1", true, 0, 8, {{0, 50}, {10, 51}, {20, 52}}},
      {"m2", true, 2, 8, {{0, 55}, {10, 56}, {20, 57}}},
      {"m3", true, 3, 9, {{0, 58}, {10, 59}, {20, 60}}}};
  const std::vector<std::pair<GameTick, std::string>> music{
      {0, "loop"}, {35, "m1"}, {35, "m2"}};
  // In two lanes they sound at the same time, even from the same frame.
  EXPECT(play(tunes,
              catalog_of(tunes, {{"p", 0, {"loop"}, std::nullopt},
                                 {"p", 1, {"m1"}, std::nullopt},
                                 {"p", 2, {"m2"}, std::nullopt}}),
              music),
         "0:loop 35:m1 35:m2");
  const Catalog turns = catalog_of(tunes, {{"p", 0, {"loop"}, std::nullopt},
                                           {"p", 1, {"m1", "m3"}, {{0, 1}}}});
  TEST_CHECK(take_turns(turns, *turns.find_sequence("m1"),
                        *turns.find_sequence("m3")));
  TEST_CHECK(!take_turns(turns, *turns.find_sequence("m1"),
                         *turns.find_sequence("loop")));
  // Outside the order the instrument still decides.
  TEST_CHECK(take_turns(turns, *turns.find_sequence("m1"),
                        *turns.find_sequence("m2")));
  const Catalog none = catalog_of(tunes, {});
  TEST_CHECK(
      take_turns(none, *none.find_sequence("m1"), *none.find_sequence("m2")));
  TEST_CHECK(
      !take_turns(none, *none.find_sequence("m1"), *none.find_sequence("m3")));
}

} // namespace

int main() {
  test_position();
  test_a_loop_is_not_a_restart();
  test_deviations();
  test_rank();
  test_ties_between_sections();
  test_lanes_of_melodies();
  std::puts("audio_recognition_order_test: ok");
  return 0;
}
