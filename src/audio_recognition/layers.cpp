#include "audio_recognition/layers.hpp"

#include "audio_recognition/note_match.hpp"

#include <algorithm>
#include <utility>

namespace ayther::audio_recognition {

namespace {

constexpr uint32_t kRestartFadeMs = 20;
constexpr uint32_t kCorrectionFadeMs = 50;

/// The independent Sequences of `lane`; null: those without an order.
Catalog layers_of(const Catalog &catalog, const CatalogOrderLane *lane) {
  std::vector<CatalogPiece> pieces;
  std::vector<CatalogSequence> sequences;
  std::vector<CatalogScore> scores;
  for (const auto &s : catalog.sequences()) {
    const CatalogScore *score = catalog.score_at(s.score_index);
    if (!s.independent || !s.piece_id.empty() ||
        s.lane != LaneKind::main_music || score == nullptr ||
        score->notes.empty() || catalog.order_lane_of(s.id) != lane) {
      continue;
    }
    CatalogPiece p;
    p.id = s.id;
    p.score_id = s.score_id;
    p.lane = LaneKind::main_music;
    p.priority = s.priority;
    p.no_variant = s.no_variant;
    p.parts.push_back({1, s.id, true, false});
    pieces.push_back(std::move(p));
    CatalogSequence own = s;
    own.piece_id = s.id;
    own.part_id = 1;
    own.independent = false; // or the catalog would not link it to its piece
    sequences.push_back(std::move(own));
    if (std::none_of(scores.begin(), scores.end(),
                     [&](const auto &sc) { return sc.id == score->id; })) {
      scores.push_back(*score);
    }
  }
  return Catalog::from_data(catalog.content_identity(), catalog.effects_limit(),
                            std::move(pieces), std::move(sequences),
                            std::move(scores));
}

} // namespace

bool same_melody(const CatalogScore &a, const CatalogScore &b) noexcept {
  return std::any_of(a.notes.begin(), a.notes.end(), [&](const auto &n) {
    return std::any_of(b.notes.begin(), b.notes.end(), [&](const auto &m) {
      return m.chip == n.chip && m.instrument == n.instrument;
    });
  });
}

LayerRecognizer::LayerRecognizer(const Catalog &catalog,
                                 const uint32_t session_fps_num,
                                 const uint32_t session_fps_den,
                                 const GameTick tolerance_ticks,
                                 OrderTracker &order)
    : catalog_(catalog), session_fps_num_(session_fps_num),
      session_fps_den_(session_fps_den), tolerance_ticks_(tolerance_ticks),
      order_(order) {
  std::vector<const CatalogOrderLane *> lanes{nullptr};
  for (const auto &lane : catalog.order()) {
    lanes.push_back(&lane);
  }
  for (const CatalogOrderLane *lane : lanes) {
    Voice v;
    v.catalog = std::make_unique<Catalog>(layers_of(catalog, lane));
    if (v.catalog->pieces().empty()) {
      continue;
    }
    v.opening =
        std::make_unique<OpeningRecognizer>(*v.catalog, tolerance_ticks);
    v.opening->set_order(&order_);
    for (const auto &score : v.catalog->scores()) {
      for (const auto &n : score.notes) {
        v.channels.insert({n.chip, n.channel});
      }
    }
    voices_.push_back(std::move(v));
  }
}

void LayerRecognizer::reset() {
  for (auto &v : voices_) {
    v.opening->reset();
  }
  active_.clear();
}

void LayerRecognizer::open(const uint32_t frame, const GameTick frame_tick,
                           const size_t voice, const std::string &id,
                           const GameTick cursor_tick, const uint32_t fade_ms,
                           const bool provisional, RivalMonitor rivals,
                           LaneRouter &lanes, std::vector<Decision> &decisions,
                           const SessionTempoState &session_tempo) {
  const CatalogSequence *seq = catalog_.find_sequence(id);
  const CatalogScore *score =
      seq != nullptr ? catalog_.score_at(seq->score_index) : nullptr;
  if (score == nullptr) {
    return;
  }
  const GameTick first = score->notes.front().start_tick;
  bool opened = false;
  for (auto &d : lanes.open_independent(frame, frame_tick, id)) {
    if (d.kind == DecisionKind::open_independent) {
      opened = true;
      d.fade_ms = fade_ms;
      // The cursor is the next frame's.
      d.opening_elapsed = cursor_tick > first + 1 ? cursor_tick - first - 1 : 0;
    }
    decisions.push_back(std::move(d));
  }
  if (!opened) {
    return; // the main piece covers its notes
  }
  order_.over_opened(id);
  auto a = std::make_unique<Active>(
      Active{id, voice,
             ScoreTracker(catalog_, id, false, cursor_tick, session_fps_num_,
                          session_fps_den_, tolerance_ticks_,
                          session_tempo.confirmed_ratio_q32),
             std::move(rivals)});
  a->tracker.mark_opening_heard();
  if (provisional) {
    a->tracker.set_provisional();
  }
  active_.push_back(std::move(a));
}

void LayerRecognizer::close(const uint32_t frame, const GameTick frame_tick,
                            const std::string &id, const uint32_t fade_ms,
                            LaneRouter &lanes,
                            std::vector<Decision> &decisions) {
  lanes.close_independent(id);
  Decision d;
  d.frame = frame;
  d.tick = frame_tick;
  d.lane = LaneKind::main_music;
  d.sequence_id = id;
  d.kind = DecisionKind::close_piece;
  d.fade_ms = fade_ms;
  decisions.push_back(std::move(d));
}

void LayerRecognizer::change(const uint32_t frame, const GameTick frame_tick,
                             const size_t index, const RivalSwitch &to,
                             LaneRouter &lanes,
                             std::vector<Decision> &decisions,
                             const SessionTempoState &session_tempo,
                             TraceSink *trace) {
  const std::string replaced = active_[index]->id;
  const size_t voice = active_[index]->voice;
  RivalMonitor rivals = std::move(active_[index]->rivals);
  active_.erase(active_.begin() + static_cast<std::ptrdiff_t>(index));
  close(frame, frame_tick, replaced, kCorrectionFadeMs, lanes, decisions);
  if (trace != nullptr) {
    trace->push(trace_correction(frame, to, replaced));
  }
  order_.undo_over(replaced);
  open(frame, frame_tick, voice, to.piece_id, to.cursor_tick, kCorrectionFadeMs,
       false, std::move(rivals), lanes, decisions, session_tempo);
}

void LayerRecognizer::process_frame(
    const uint32_t frame, const GameTick frame_tick,
    const std::vector<NoteEvent> &events, std::vector<bool> explained,
    const std::vector<ChannelOccupation> &occupied,
    SessionTempoState &session_tempo, LaneRouter &lanes,
    std::vector<Decision> &decisions, TraceSink *trace) {
  if (empty()) {
    return;
  }
  explained.resize(events.size(), false);

  // 1. The ones that sound follow their score.
  for (size_t i = active_.size(); i-- > 0;) {
    Active &a = *active_[i];
    const auto &open_ones = lanes.independents();
    if (std::none_of(open_ones.begin(), open_ones.end(),
                     [&](const auto &s) { return s.sequence_id == a.id; })) {
      active_.erase(active_.begin() + static_cast<std::ptrdiff_t>(i));
      continue; // a new main piece covers it (RF-1.9)
    }
    std::optional<RivalSwitch> to = a.rivals.process_frame(events);
    const bool provisional = a.tracker.is_provisional();
    auto step = a.tracker.process_frame(frame, frame_tick, events, occupied,
                                        session_tempo);
    for (size_t e = 0; e < step.explained.size() && e < explained.size(); ++e) {
      explained[e] = explained[e] || step.explained[e];
    }
    if (!to.has_value() && step.closed && !step.end_of_score_tail) {
      to = a.rivals.concede();
    }
    if (to.has_value()) {
      for (size_t e = 0; e < events.size(); ++e) {
        explained[e] =
            explained[e] || (to->note.has_value() &&
                             events[e].signature == to->note->signature);
      }
      // Its tracker starts on the next frame.
      to->cursor_tick = a.rivals.cursor_tick();
      change(frame, frame_tick, i, *to, lanes, decisions, session_tempo, trace);
      continue;
    }
    if (step.closed) {
      if (provisional && !step.end_of_score_tail) {
        voices_[a.voice].opening->distrust_single_note(a.id);
        order_.undo_over(a.id);
      }
      lanes.close_independent(a.id);
      active_.erase(active_.begin() + static_cast<std::ptrdiff_t>(i));
    } else if (std::any_of(step.decisions.begin(), step.decisions.end(),
                           [](const Decision &d) {
                             return d.kind == DecisionKind::relocate ||
                                    d.kind == DecisionKind::loop_wrap;
                           })) {
      a.rivals.rebase(a.tracker.cursor_tick());
    }
    for (auto &d : step.decisions) {
      d.rings_out =
          d.kind == DecisionKind::close_piece && step.end_of_score_tail;
      decisions.push_back(std::move(d));
    }
  }

  // 2. The ones that start.
  for (size_t v = 0; v < voices_.size(); ++v) {
    look_for_start(frame, frame_tick, v, events, explained, session_tempo,
                   lanes, decisions);
  }
}

void LayerRecognizer::look_for_start(
    const uint32_t frame, const GameTick frame_tick, const size_t voice,
    const std::vector<NoteEvent> &events, const std::vector<bool> &explained,
    const SessionTempoState &session_tempo, LaneRouter &lanes,
    std::vector<Decision> &decisions) {
  const Voice &v = voices_[voice];
  const Catalog &own_catalog = *v.catalog;
  // Over a followed piece only the channels the Sequences use matter; with no
  // piece, anything else that sounds is music their first note may belong to.
  const bool over_piece = lanes.main_piece().has_value();
  std::vector<NoteEvent> rest;
  for (size_t e = 0; e < events.size(); ++e) {
    const bool theirs =
        !over_piece || v.channels.contains({events[e].chip, events[e].channel});
    if ((!explained[e] && theirs) ||
        events[e].kind == NoteEventKind::note_off) {
      rest.push_back(events[e]);
    }
  }
  const OpeningResult res = v.opening->process_frame(frame, frame_tick, rest);
  if (!res.decided) {
    return;
  }
  const auto cursor_of = [&](const std::string &id, const GameTick anchor) {
    const CatalogPiece *p = own_catalog.find_piece(id);
    const CatalogScore *sc =
        p != nullptr ? own_catalog.score_at(p->score_index) : nullptr;
    return sc != nullptr ? score_cursor(*sc, anchor, frame_tick,
                                        session_fps_num_, session_fps_den_)
                         : GameTick{0};
  };
  std::vector<RivalSeed> seeds;
  for (const auto &r : res.rivals) {
    seeds.push_back({r.piece_id, cursor_of(r.piece_id, r.anchor_tick), r.heard,
                     r.unexplained});
  }
  const GameTick cursor = cursor_of(res.piece_id, res.anchor_tick);
  RivalMonitor rivals(own_catalog, session_fps_num_, session_fps_den_,
                      tolerance_ticks_);
  rivals.start({res.piece_id, cursor, res.heard, 0}, seeds);
  // Two that take turns: the new one replaces the previous one, and also itself
  // when it starts again.
  const CatalogSequence *own = catalog_.find_sequence(res.piece_id);
  for (size_t i = active_.size(); i-- > 0;) {
    const CatalogSequence *other = catalog_.find_sequence(active_[i]->id);
    if (take_turns(catalog_, *own, *other)) {
      const std::string id = active_[i]->id;
      active_.erase(active_.begin() + static_cast<std::ptrdiff_t>(i));
      close(frame, frame_tick, id, kRestartFadeMs, lanes, decisions);
    }
  }
  open(frame, frame_tick, voice, res.piece_id, cursor, 0, res.provisional,
       std::move(rivals), lanes, decisions, session_tempo);
}

} // namespace ayther::audio_recognition
