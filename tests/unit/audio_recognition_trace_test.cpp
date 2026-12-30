// RF-16.1 of spec 013: the trace explains what the recognition model does
// with the notes, by the same functions that decide, and changes nothing it
// decides (RNF-1).
#include "audio_recognition/completeness.hpp"
#include "audio_recognition/pipeline.hpp"
#include "audio_recognition/trace.hpp"

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace ayther::audio_recognition;

int failures = 0;
void check(const bool condition, const char *message) {
  if (!condition)
    ++failures;
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

ScoreNote note(const GameTick tick, const uint64_t sig) {
  ScoreNote n;
  n.start_tick = tick;
  n.end_tick = tick + 3;
  n.signature = sig;
  n.instrument = sig / 100;
  n.pitch = 60;
  n.part_id = 1;
  n.match_rule = MatchRule::exact;
  return n;
}

NoteEvent on(const uint32_t frame, const uint64_t sig,
             const uint8_t channel = 0) {
  NoteEvent e;
  e.frame = frame;
  e.tick = frame;
  e.signature = sig;
  e.instrument = sig / 100;
  e.channel = channel;
  e.pitch = 60;
  e.initial_pitch = 60;
  return e;
}

/// Adds a piece with its Sequence and a score of one note per 4 ticks.
struct Builder {
  std::vector<CatalogPiece> pieces;
  std::vector<CatalogSequence> sequences;
  std::vector<CatalogScore> scores;

  void add(const std::string &id, const std::vector<uint64_t> &signatures,
           const uint8_t priority = 0,
           const LaneKind lane = LaneKind::main_music,
           const bool correspondence = true) {
    CatalogScore sc;
    sc.id = "sc_" + id;
    for (size_t i = 0; i < signatures.size(); ++i)
      sc.notes.push_back(note(i * 4, signatures[i]));
    CatalogPiece p;
    p.id = id;
    p.score_id = sc.id;
    p.lane = lane;
    p.priority = priority;
    p.parts.push_back({1, "all", true, false});
    CatalogSequence s;
    s.id = "seq_" + id;
    s.piece_id = id;
    s.score_id = sc.id;
    s.lane = lane;
    s.priority = priority;
    s.hd_asset_path = id + ".wav";
    s.has_tempo_correspondence = correspondence;
    scores.push_back(sc);
    pieces.push_back(p);
    sequences.push_back(s);
  }
  Catalog build(const uint8_t effects = 8) const {
    return Catalog::from_data("trace", effects, pieces, sequences, scores);
  }
};

struct Run {
  std::vector<AudioTraceRecord> trace;
  std::vector<std::string> decisions;
};

using Script = std::vector<std::pair<uint32_t, uint64_t>>; // frame, signature

Run play(const Catalog &cat, const Script &script, const uint32_t frames,
         const bool traced = true, const bool heard = true) {
  RecognitionPipeline pipe(cat);
  TraceSink sink;
  sink.set_heard(heard);
  if (traced)
    pipe.set_trace(&sink);
  Run run;
  for (uint32_t f = 0; f < frames; ++f) {
    std::vector<NoteEvent> events;
    for (const auto &[frame, sig] : script)
      if (frame == f)
        events.push_back(on(f, sig, static_cast<uint8_t>(events.size())));
    const auto r = pipe.process_frame(f, f, events);
    std::string s = std::to_string(r.frame_decisions.mute_mask);
    for (const auto &d : r.frame_decisions.decisions)
      s += "|" + std::to_string(static_cast<int>(d.kind)) + d.piece_id +
           d.sequence_id + std::to_string(d.score_tick);
    run.decisions.push_back(s);
  }
  run.trace = sink.drain().records;
  return run;
}

const AudioTraceRecord *find(const Run &run, const std::string_view code) {
  for (const auto &r : run.trace)
    if (r.code == code)
      return &r;
  return nullptr;
}

void criteria() {
  CandidateScore a;
  a.fulfilled_weight = 6;
  a.total_weight = 6;
  CandidateScore b = a;
  check(rank_candidates(a, b).criterion == RankCriterion::none,
        "equal candidates are tied");
  b.fulfilled_weight = 3;
  check(rank_candidates(a, b).criterion == RankCriterion::completeness,
        "completeness is the first criterion");
  b = a;
  b.fulfilled_weight = b.total_weight = 3;
  check(rank_candidates(a, b).criterion == RankCriterion::fulfilled_weight,
        "then the fulfilled weight");
  b = a;
  a.in_resume_window = true;
  check(rank_candidates(a, b).criterion == RankCriterion::resume_window,
        "then the resumption window");
  a.in_resume_window = false;
  a.priority = 1;
  const RankResult prio = rank_candidates(a, b);
  check(prio.criterion == RankCriterion::priority && prio.order > 0 &&
            compare_completeness(a, b) == prio.order,
        "then the priority, and the comparison agrees");
}

void openings() {
  const Script intro = {{0, 101}, {4, 202}, {8, 303}, {12, 404}, {16, 505}};
  const std::vector<uint64_t> score = {101, 202, 303, 404, 505};

  // Without tempo correspondence, so late entry does not open the piece
  // before its opening does.
  Builder one;
  one.add("a", score, 0, LaneKind::main_music, false);
  one.add("other", {101, 299, 398, 497}, 0, LaneKind::main_music, false);
  const Run won = play(one.build(), intro, 20);
  const auto *sel = find(won, "TRACE_OPENING_MARGIN");
  check(sel != nullptr && sel->piece_id == "a" && sel->rival_id == "other" &&
            sel->candidate_count == 2 && sel->candidates.size() == 2 &&
            sel->candidates[1].code == "TRACE_LOST_COMPLETENESS" &&
            sel->candidates[0].fulfilled_notes >
                sel->candidates[1].fulfilled_notes,
        "the winner carries who it beat and by which criterion");
  check(find(won, "TRACE_WAIT_EVIDENCE") != nullptr,
        "until then the record says the evidence is short");
  const auto *lost_note = find(won, "TRACE_OPENING_INCOMPLETE");
  check(lost_note == nullptr || lost_note->piece_id == "other",
        "only the piece that did not play is incomplete");

  Builder tie;
  tie.add("a", score);
  tie.add("b", score);
  const Run tied = play(tie.build(), intro, 20);
  const auto *wait = find(tied, "TRACE_WAIT_TIE");
  check(wait != nullptr && wait->candidates.size() == 2 &&
            wait->candidates[1].code == "TRACE_LOST_TIE",
        "two equal openings with equal priority are reported as a tie");
  check(find(tied, "TRACE_OPENING_MARGIN") == nullptr,
        "and neither opens by its opening");

  Builder prio;
  prio.add("a", score, 1);
  prio.add("b", score, 9);
  const Run ranked = play(prio.build(), intro, 20);
  const auto *by_prio = find(ranked, "TRACE_OPENING_MARGIN");
  check(by_prio != nullptr && by_prio->piece_id == "b" &&
            by_prio->candidates[1].code == "TRACE_LOST_PRIORITY" &&
            by_prio->candidates[1].priority == 1,
        "with different priorities the loser says it lost by priority");

  Builder brief;
  brief.add("short", {101, 202});
  const Run shorted = play(brief.build(), intro, 8);
  check(find(shorted, "TRACE_OPENING_SHORT_COMPLETE") != nullptr,
        "an opening under four notes opens when complete");

  Builder differs;
  differs.add("a", score, 0, LaneKind::main_music, false);
  const Run missed = play(differs.build(), {{0, 102}, {4, 102}}, 6);
  const auto *miss = find(missed, "TRACE_OPENING_NOTE_DIFFERS");
  size_t misses = 0;
  for (const auto &r : missed.trace)
    misses += r.code == "TRACE_OPENING_NOTE_DIFFERS" ? 1U : 0U;
  check(miss != nullptr && miss->note.signature == 102 &&
            miss->expected.signature == 101 && misses == 1,
        "the same instrument with another note is explained once");

  const Run stale = play(differs.build(), {{0, 101}, {4, 202}}, 30);
  const auto *inc = find(stale, "TRACE_OPENING_INCOMPLETE");
  check(inc != nullptr && inc->candidates.size() == 1 &&
            inc->candidates[0].stale && inc->has_expected &&
            inc->expected.signature == 303,
        "an opening that stopped halfway names the note it missed");
}

void late_and_tracking() {
  Builder b;
  b.add("a", {101, 202, 303, 404, 505, 606, 707, 808});
  b.add("nosync", {901, 902, 903, 904}, 0, LaneKind::main_music, false);
  // From the fifth note on: the opening was never heard.
  const Run late =
      play(b.build(), {{0, 505}, {4, 606}, {8, 707}, {12, 808}}, 16);
  check(find(late, "TRACE_LATE_EVIDENCE") != nullptr,
        "late entry says it needs more notes");
  const auto *sel = find(late, "TRACE_LATE_SELECTED");
  check(sel != nullptr && sel->piece_id == "a" && sel->score_tick >= 20,
        "and which position it chose");
  const auto *no = find(late, "TRACE_LATE_NO_CORRESPONDENCE");
  check(no != nullptr && no->piece_id == "nosync",
        "a piece without tempo correspondence cannot enter late");

  Builder rep;
  rep.add("a", {101, 202, 101, 202, 101, 202, 101, 202});
  const Run amb = play(rep.build(), {{0, 202}, {4, 101}, {8, 202}}, 12);
  check(find(amb, "TRACE_LATE_AMBIGUOUS") != nullptr,
        "a repeated bar is ambiguous");

  const Run gone = play(b.build(), {{0, 505}}, 200);
  check(find(gone, "TRACE_LATE_EXPIRED") != nullptr,
        "a search with no more notes expires");

  const Run closed =
      play(b.build(), {{0, 101}, {4, 202}, {8, 303}, {12, 404}}, 60);
  const auto *end = find(closed, "TRACE_CLOSED_NOTES_MISSING");
  check(end != nullptr && end->piece_id == "a" && end->has_expected &&
            end->expected.signature >= 505,
        "a close names the note that was missing");
}

void lanes_and_notes() {
  Builder fx;
  fx.add("low", {1101, 1202}, 1, LaneKind::effects);
  fx.add("high", {1301, 1402}, 9, LaneKind::effects);
  fx.add("vlow", {2101, 2202}, 1, LaneKind::voices);
  fx.add("vhigh", {2301, 2402}, 9, LaneKind::voices);
  const Run r = play(fx.build(1),
                     {{0, 1301},
                      {4, 1402},
                      {10, 1101},
                      {14, 1202},
                      {20, 2301},
                      {24, 2402},
                      {30, 2101},
                      {34, 2202}},
                     40);
  const auto *drop = find(r, "TRACE_EFFECT_REJECTED_PRIORITY");
  check(drop != nullptr && drop->sequence_id == "seq_low" &&
            drop->candidates.size() == 1 && drop->candidates[0].priority == 9,
        "a rejected effect shows what filled the lane");
  const auto *voice = find(r, "TRACE_VOICE_REJECTED_PRIORITY");
  check(voice != nullptr && voice->sequence_id == "seq_vlow" &&
            voice->rival_id == "seq_vhigh",
        "a rejected voice names the one that stays");

  Builder m;
  m.add("a", {101, 202, 303, 404, 505});
  const Script intro = {{0, 101},  {4, 202},  {8, 303},
                        {12, 404}, {16, 505}, {16, 999}};
  const Run notes = play(m.build(), intro, 20);
  bool owned = false;
  bool unclaimed = false;
  for (const auto &t : notes.trace) {
    owned = owned || (t.code == "TRACE_NOTE_OWNED" && t.piece_id == "a" &&
                      t.muted && t.note.signature == 505);
    unclaimed = unclaimed ||
                (t.code == "TRACE_NOTE_UNCLAIMED" && t.note.signature == 999);
  }
  check(owned && unclaimed, "each note says who owns it and if it is muted");
  const Run silent = play(m.build(), intro, 20, true, false);
  bool any_note = false;
  bool all_unheard = !silent.trace.empty();
  for (const auto &t : silent.trace) {
    any_note = any_note || t.stage == AudioTraceStage::note;
    all_unheard = all_unheard && !t.heard;
  }
  check(!any_note && all_unheard,
        "a frame nobody hears keeps its decisions and drops its notes");
}

void neutrality() {
  Builder b;
  b.add("a", {101, 202, 303, 404, 505, 606});
  b.add("b", {101, 202, 303, 404, 598, 697}, 3);
  b.add("fx", {1101, 1202}, 1, LaneKind::effects);
  const Catalog cat = b.build();
  Script script;
  // A long pseudo-random take over every note of the catalog.
  const uint64_t all[] = {101, 202, 303, 404,  505,  606, 598,
                          697, 102, 777, 1101, 1202, 201};
  uint32_t seed = 7;
  for (uint32_t f = 0; f < 4000; f += 1 + seed % 5) {
    seed = seed * 1103515245U + 12345U;
    script.emplace_back(f, all[(seed >> 16) % std::size(all)]);
  }
  for (uint32_t i = 0; i < 6; ++i)
    script.emplace_back(4100 + i * 4, all[i]);
  const Run off = play(cat, script, 4200, false);
  const Run on_run = play(cat, script, 4200, true);
  check(off.trace.empty() && !on_run.trace.empty(), "the trace is opt-in");
  check(off.decisions == on_run.decisions,
        "RNF-1: the decisions and mutes are the same with and without trace");
}

void bounded() {
  TraceSink sink;
  for (size_t i = 0; i < TraceSink::kCapacity + 5; ++i) {
    AudioTraceRecord r;
    r.frame = static_cast<uint32_t>(i);
    sink.push(std::move(r));
  }
  auto batch = sink.drain();
  check(batch.records.size() == TraceSink::kCapacity && batch.dropped == 5 &&
            batch.records.front().frame == 5,
        "a full queue loses the oldest records and counts them");
  batch = sink.drain();
  check(batch.records.empty() && batch.dropped == 0, "reading empties it");
}
} // namespace

int main() {
  criteria();
  openings();
  late_and_tracking();
  lanes_and_notes();
  neutrality();
  bounded();
  std::printf("%d failure(s)\n", failures);
  return failures == 0 ? 0 : 1;
}
