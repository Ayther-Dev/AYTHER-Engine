#include "audio_recognition/order.hpp"

#include "audio_recognition/layers.hpp"

#include <algorithm>
#include <utility>

namespace ayther::audio_recognition {

bool take_turns(const Catalog &catalog, const CatalogSequence &a,
                const CatalogSequence &b) noexcept {
  const CatalogOrderLane *la = catalog.order_lane_of(a.id);
  const CatalogOrderLane *lb = catalog.order_lane_of(b.id);
  if (la != nullptr && lb != nullptr && la->piece_id == lb->piece_id) {
    return la == lb;
  }
  const CatalogScore *sa = catalog.score_at(a.score_index);
  const CatalogScore *sb = catalog.score_at(b.score_index);
  return sa == nullptr || sb == nullptr || same_melody(*sa, *sb);
}

OrderTracker::OrderTracker(const Catalog &catalog) {
  for (const auto &source : catalog.order()) {
    Lane lane;
    lane.piece_id = source.piece_id;
    lane.sections = source.lane == 0;
    // Several parts of one piece open together: they are one block.
    std::vector<size_t> block_of;
    const std::string *previous = nullptr;
    for (const auto &sequence_id : source.sequences) {
      const CatalogSequence *seq = catalog.find_sequence(sequence_id);
      if (seq == nullptr || seq->lane != LaneKind::main_music) {
        break;
      }
      const std::string &owner =
          seq->piece_id.empty() ? seq->id : seq->piece_id;
      const bool same_block = previous != nullptr && *previous != sequence_id &&
                              lane.blocks.back() == owner;
      if (!same_block) {
        lane.blocks.push_back(owner);
      }
      block_of.push_back(lane.blocks.size() - 1);
      previous = &sequence_id;
    }
    if (block_of.size() != source.sequences.size() || block_of.empty()) {
      continue;
    }
    if (source.repeat.has_value() && source.repeat->second < block_of.size() &&
        source.repeat->first <= source.repeat->second) {
      lane.repeat = {block_of[source.repeat->first],
                     block_of[source.repeat->second]};
    }
    for (const auto &id : lane.blocks) {
      lane_of_.emplace(id, lanes_.size());
    }
    lanes_.push_back(std::move(lane));
  }
}

size_t OrderTracker::lane_of(const std::string &id) const {
  const auto it = lane_of_.find(id);
  return it == lane_of_.end() ? kNone : it->second;
}

bool OrderTracker::same_piece(const size_t lane_a,
                              const size_t lane_b) const noexcept {
  return lane_a < lanes_.size() && lane_b < lanes_.size() &&
         lanes_[lane_a].piece_id == lanes_[lane_b].piece_id;
}

size_t OrderTracker::next(const Lane &lane, const size_t at) noexcept {
  if (at == kStart) {
    return 0;
  }
  if (at == kUnknown) {
    return kNone;
  }
  if (lane.repeat.has_value() && at == lane.repeat->second) {
    return lane.repeat->first;
  }
  return at + 1 < lane.blocks.size() ? at + 1 : kNone;
}

bool OrderTracker::expects(const size_t lane,
                           const std::string &id) const noexcept {
  if (lane >= lanes_.size()) {
    return false;
  }
  const size_t n = next(lanes_[lane], lanes_[lane].at);
  return n != kNone && lanes_[lane].blocks[n] == id;
}

std::string OrderTracker::next_after(const std::string &id) const {
  const size_t own = lane_of(id);
  if (own == kNone || lanes_[own].at >= lanes_[own].blocks.size() ||
      lanes_[own].blocks[lanes_[own].at] != id) {
    return {};
  }
  const size_t n = next(lanes_[own], lanes_[own].at);
  return n == kNone ? std::string{} : lanes_[own].blocks[n];
}

std::string OrderTracker::written_after(const std::string &id) const {
  const size_t own = lane_of(id);
  if (own == kNone) {
    return {};
  }
  const Lane &lane = lanes_[own];
  const auto it = std::find(lane.blocks.begin(), lane.blocks.end(), id);
  const size_t n =
      next(lane, static_cast<size_t>(std::distance(lane.blocks.begin(), it)));
  return n == kNone ? std::string{} : lane.blocks[n];
}

bool OrderTracker::is_later_section(const std::string &id) const {
  const size_t own = lane_of(id);
  return own != kNone && lanes_[own].sections && lanes_[own].blocks[0] != id;
}

size_t OrderTracker::find(const Lane &lane, const std::string &id,
                          const bool may_stay) noexcept {
  if (may_stay && lane.at < lane.blocks.size() && lane.blocks[lane.at] == id) {
    return lane.at;
  }
  // Something was missed: the next time it comes. Then, wherever it is.
  size_t at = lane.at;
  for (size_t steps = 0; steps < lane.blocks.size(); ++steps) {
    at = next(lane, at);
    if (at == kNone) {
      break;
    }
    if (lane.blocks[at] == id) {
      return at;
    }
  }
  const auto it = std::find(lane.blocks.begin(), lane.blocks.end(), id);
  return it == lane.blocks.end()
             ? static_cast<size_t>(kUnknown)
             : static_cast<size_t>(std::distance(lane.blocks.begin(), it));
}

void OrderTracker::move(Lane &lane, const size_t to) noexcept {
  lane.before = lane.at;
  lane.at = to;
  lane.moved_by = opening_;
}

void OrderTracker::main_moved(const std::string &id, const bool may_stay) {
  if (lanes_.empty()) {
    return;
  }
  last_main_ = ++opening_;
  const size_t own = lane_of(id);
  bool starts = false;
  if (own != kNone) {
    Lane &lane = lanes_[own];
    const size_t from = lane.at;
    const size_t to = find(lane, id, may_stay);
    const bool around = lane.repeat.has_value() && from < lane.blocks.size() &&
                        lane.repeat->first == 0 && from <= lane.repeat->second;
    starts = lane.sections && to == 0 && !around && !(may_stay && from == to);
    if (!may_stay && !starts) {
      note_deviation(lane, id);
    }
    move(lane, to);
  }
  for (size_t i = 0; i < lanes_.size(); ++i) {
    const bool other_piece = own == kNone || !same_piece(own, i);
    if (i != own && (other_piece || starts) && lanes_[i].at != kStart) {
      move(lanes_[i], kStart);
    }
  }
}

void OrderTracker::note_deviation(const Lane &lane, const std::string &id) {
  if (lane.sections && lane.at == kStart) {
    return; // it comes back wherever it was
  }
  const size_t n = next(lane, lane.at);
  if (n != kNone && lane.blocks[n] != id) {
    deviations_.push_back({id, lane.blocks[n]});
  }
}

std::vector<OrderTracker::Deviation> OrderTracker::take_deviations() {
  return std::exchange(deviations_, {});
}

void OrderTracker::main_opened(const std::string &id) { main_moved(id, false); }

void OrderTracker::main_found(const std::string &id) { main_moved(id, true); }

void OrderTracker::undo_main() {
  for (auto &lane : lanes_) {
    if (last_main_ != 0 && lane.moved_by == last_main_) {
      lane.at = lane.before;
      lane.moved_by = 0;
    }
  }
}

void OrderTracker::over_opened(const std::string &id) {
  if (const size_t own = lane_of(id); own != kNone) {
    ++opening_;
    note_deviation(lanes_[own], id);
    move(lanes_[own], find(lanes_[own], id, false));
  }
}

void OrderTracker::undo_over(const std::string &id) {
  const size_t own = lane_of(id);
  if (own == kNone) {
    return;
  }
  // Since then the music may have started again: that move is not its own.
  Lane &lane = lanes_[own];
  if (lane.moved_by != 0 && lane.at < lane.blocks.size() &&
      lane.blocks[lane.at] == id) {
    lane.at = lane.before;
    lane.moved_by = 0;
  }
}

void OrderTracker::rewind() {
  for (auto &lane : lanes_) {
    lane.at = kStart;
    lane.moved_by = 0;
  }
}

void OrderTracker::forget() {
  for (auto &lane : lanes_) {
    lane.at = kUnknown;
    lane.moved_by = 0;
  }
}

} // namespace ayther::audio_recognition
