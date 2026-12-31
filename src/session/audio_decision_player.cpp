#include "session/audio_decision_player.h"

#include "audio_recognition/late_entry.hpp"
#include "audio_recognition/layers.hpp"

#include <algorithm>
#include <cmath>

namespace ayther::session {

namespace {

using audio_recognition::CatalogSequence;
using audio_recognition::Decision;
using audio_recognition::DecisionKind;
using audio_recognition::LaneKind;
using audio_recognition::TempoMode;
using audio_recognition::TempoVariant;

/// A restart cuts the previous pass short, like the lanes' restart fade.
constexpr std::uint32_t kRestartFadeMs = 20;

float gain_of(const std::int16_t eighth_db) {
  return std::pow(10.0f, static_cast<float>(eighth_db) / 8.0f / 20.0f);
}

std::uint32_t fade_or(const std::uint32_t fade_ms,
                      const std::uint32_t fallback) {
  return fade_ms > 0 ? fade_ms : fallback;
}

} // namespace

AudioDecisionPlayer::AudioDecisionPlayer(
    const audio_recognition::Catalog &catalog, const std::uint32_t sample_rate,
    const std::uint32_t fps_num, const std::uint32_t fps_den)
    : catalog_(catalog), sample_rate_(sample_rate > 0 ? sample_rate : 48000),
      fps_num_(fps_num > 0 ? fps_num : 60),
      fps_den_(fps_den > 0 ? fps_den : 1) {}

void AudioDecisionPlayer::reset() {
  voices_.clear();
  sounding_.clear();
  next_copy_ = 0;
  frame_ = 0;
  audible_ = true;
  game_factor_ = 1.0f;
  tempo_.clear();
}

std::uint32_t
AudioDecisionPlayer::rate_of(const std::string &asset_path) const {
  if (rate_of_) {
    if (const std::uint32_t rate = rate_of_(asset_path); rate > 0)
      return rate;
  }
  return sample_rate_;
}

std::uint64_t AudioDecisionPlayer::elapsed_position(const Voice &v) const {
  const std::uint64_t frames =
      frame_ > v.start_frame ? frame_ - v.start_frame : 0U;
  return v.start_offset + frames * rate_of(v.asset_path) * fps_den_ /
                              static_cast<std::uint64_t>(fps_num_);
}

std::uint64_t
AudioDecisionPlayer::voice_key(const std::string &sequence_id,
                               const std::uint32_t copy) noexcept {
  // FNV-1a over the id and the copy. The top bit keeps these keys apart from
  // the chip signatures the other audio paths use as keys.
  std::uint64_t h = 0xcbf29ce484222325ULL;
  for (const char c : sequence_id) {
    h ^= static_cast<unsigned char>(c);
    h *= 0x100000001b3ULL;
  }
  for (int i = 0; i < 4; ++i) {
    h ^= (copy >> (8 * i)) & 0xffU;
    h *= 0x100000001b3ULL;
  }
  return h | (1ULL << 63);
}

bool AudioDecisionPlayer::playing(
    const std::string &sequence_id) const noexcept {
  return std::any_of(voices_.begin(), voices_.end(), [&](const Voice &v) {
    return v.sequence_id == sequence_id && !v.ringing;
  });
}

std::uint64_t AudioDecisionPlayer::position_of(
    const CatalogSequence &seq,
    const audio_recognition::GameTick score_tick) const {
  const audio_recognition::CatalogScore *score =
      catalog_.score_at(seq.score_index);
  if (score == nullptr)
    score = catalog_.find_score(seq.score_id);
  if (score != nullptr)
    return audio_recognition::compute_hd_sample_pos(
        seq.entry_point_samples, *score, score_tick, rate_of(seq.hd_asset_path),
        seq.correspondence_points);
  return audio_recognition::compute_hd_sample_pos(
      seq.entry_point_samples, score_tick, rate_of(seq.hd_asset_path), 60U, 1U,
      seq.correspondence_points);
}

const CatalogSequence *
AudioDecisionPlayer::part_sequence(const std::string &piece_id,
                                   const std::uint32_t part_id) const {
  const auto *piece = catalog_.find_piece(piece_id);
  if (piece == nullptr)
    return nullptr;
  // Each Sequence names the part it plays (`part_id`); the pack validator
  // requires it when the piece has more than one part. With a single part,
  // a Sequence without `part_id` plays it.
  const bool single = piece->parts.size() == 1 && piece->parts[0].id == part_id;
  const CatalogSequence *fallback = nullptr;
  for (const auto &seq : catalog_.sequences()) {
    if (seq.piece_id != piece_id)
      continue;
    if (seq.part_id.has_value()) {
      if (*seq.part_id == part_id && !seq.is_alternative)
        return &seq;
    } else if (single && fallback == nullptr && !seq.is_alternative) {
      fallback = &seq;
    }
  }
  return fallback;
}

std::vector<const CatalogSequence *>
AudioDecisionPlayer::sequences_of(const Decision &d) const {
  std::vector<const CatalogSequence *> out;
  if (!d.sequence_id.empty()) {
    if (const auto *seq = catalog_.find_sequence(d.sequence_id))
      out.push_back(seq);
    return out;
  }
  const auto *piece = catalog_.find_piece(d.piece_id);
  if (piece == nullptr)
    return out;
  const auto &seqs = catalog_.sequences();
  for (const std::size_t si : piece->sequence_indices)
    if (si < seqs.size())
      out.push_back(&seqs[si]);
  return out;
}

std::string AudioDecisionPlayer::owner_of(const CatalogSequence &seq) {
  return seq.piece_id.empty() ? seq.id : seq.piece_id;
}

std::string AudioDecisionPlayer::owner_of(const Voice &v) {
  return v.piece_id.empty() ? v.sequence_id : v.piece_id;
}

AudioDecisionPlayer::OwnerTempo
AudioDecisionPlayer::tempo_of(const std::string &owner) const {
  const auto it = tempo_.find(owner);
  return it != tempo_.end() ? it->second : OwnerTempo{};
}

const TempoVariant *
AudioDecisionPlayer::variant_of(const CatalogSequence &seq,
                                const OwnerTempo &tempo) const {
  if (tempo.mode != TempoMode::variant || tempo.variant < 0 ||
      static_cast<std::size_t>(tempo.variant) >= seq.tempo_variants.size())
    return nullptr;
  return &seq.tempo_variants[static_cast<std::size_t>(tempo.variant)];
}

std::uint64_t AudioDecisionPlayer::variant_position(
    const CatalogSequence &seq, const TempoVariant &variant,
    const audio_recognition::GameTick score_tick) const {
  // The variant recording follows the game's tempo: a score tick lasts
  // `ratio` game ticks in it. Its own correspondence points anchor it; with
  // none, its first note is its first sample, like any recording's.
  const audio_recognition::CatalogScore *score =
      catalog_.score_at(seq.score_index);
  if (score == nullptr)
    score = catalog_.find_score(seq.score_id);
  const std::uint64_t num = score != nullptr ? score->capture_fps_num : 60U;
  const std::uint64_t den = score != nullptr ? score->capture_fps_den : 1U;
  std::uint64_t anchor_tick = 0;
  std::uint64_t anchor_pos = 0;
  if (variant.correspondence_points.empty() && score != nullptr &&
      !score->notes.empty())
    anchor_tick = (std::min)(score->notes.front().start_tick, score_tick);
  for (const auto &pt : variant.correspondence_points)
    if (pt.score_tick <= score_tick && pt.score_tick >= anchor_tick) {
      anchor_tick = pt.score_tick;
      anchor_pos = pt.hd_sample_pos;
    }
  const std::uint64_t samples =
      (score_tick - anchor_tick) * rate_of(variant.hd_asset_path) * den / num;
  // Rounded: the Q32.32 ratio is a truncated fraction (5/6 = 0.8333...).
  return anchor_pos + ((samples * variant.ratio_q32 + (1ULL << 31)) >> 32);
}

void AudioDecisionPlayer::start_sequence(
    const CatalogSequence &seq,
    const std::optional<audio_recognition::GameTick> score_tick,
    const std::uint32_t fade_in_ms, const bool new_copy,
    std::vector<AudioMixCommand> &out) {
  if (seq.hd_asset_path.empty())
    return;
  const OwnerTempo tempo = tempo_of(owner_of(seq));
  const TempoVariant *variant = variant_of(seq, tempo);
  const bool suppressed = tempo.mode == TempoMode::original_fallback;
  const std::string &asset =
      variant != nullptr ? variant->hd_asset_path : seq.hd_asset_path;
  std::uint64_t offset = seq.entry_point_samples;
  if (variant != nullptr)
    offset = variant_position(seq, *variant, score_tick.value_or(0));
  else if (score_tick.has_value())
    offset = position_of(seq, *score_tick);
  std::uint64_t key = variant != nullptr ? voice_key(seq.id + "@" + variant->id)
                                         : voice_key(seq.id);
  if (new_copy) {
    key = voice_key(seq.id, ++next_copy_);
  } else {
    // Two starts of one Sequence in the same frame (an opening followed by
    // its late entry) are one start, at the last position decided.
    for (AudioMixCommand &c : out)
      if (c.kind == AudioMixCommand::Kind::start && c.key == key) {
        c.offset_samples = offset;
        c.fade_ms = fade_in_ms;
        for (Voice &v : voices_)
          if (v.key == key) {
            v.start_offset = offset;
            v.fade_in_ms = fade_in_ms;
          }
        return;
      }
    // The Sequence on another recording (a tempo variant, or silent) goes
    // with the fade the new one comes in with.
    for (std::size_t i = voices_.size(); i-- > 0;)
      if (voices_[i].sequence_id == seq.id && voices_[i].key != key)
        stop_voice_at(i, fade_in_ms, out);
    // A start of a Sequence that already plays replaces that voice: the
    // mixer retriggers the same key, so the old entry goes.
    voices_.erase(std::remove_if(voices_.begin(), voices_.end(),
                                 [&](const Voice &v) { return v.key == key; }),
                  voices_.end());
  }
  Voice v;
  v.sequence_id = seq.id;
  v.piece_id = seq.piece_id;
  v.key = key;
  v.lane = seq.lane;
  v.start_frame = frame_;
  v.start_offset = offset;
  v.fade_in_ms = fade_in_ms;
  v.gain = gain_of(seq.volume_eighth_db);
  v.asset_path = asset;
  v.variant = variant != nullptr ? tempo.variant : -1;
  v.suppressed = suppressed;
  if (!suppressed) {
    AudioMixCommand c;
    c.kind = AudioMixCommand::Kind::start;
    c.key = key;
    c.sequence_id = seq.id;
    c.asset_path = asset;
    c.offset_samples = offset;
    c.fade_ms = fade_in_ms;
    c.gain = v.gain;
    c.lane = seq.lane;
    out.push_back(std::move(c));
  }
  voices_.push_back(std::move(v));
}

void AudioDecisionPlayer::open_sequence(
    const CatalogSequence &seq, const audio_recognition::GameTick elapsed,
    const std::uint32_t fade_ms, std::vector<AudioMixCommand> &out) {
  start_sequence(seq, std::nullopt, fade_or(fade_ms, seq.fade_in_ms), false,
                 out);
  if (elapsed == 0 || voices_.empty() || voices_.back().sequence_id != seq.id)
    return;
  const audio_recognition::CatalogScore *score =
      catalog_.score_at(seq.score_index);
  const audio_recognition::GameTick first =
      score != nullptr && !score->notes.empty()
          ? score->notes.front().start_tick
          : 0;
  // From the entry point, by what the recording advances in that time.
  Voice &v = voices_.back();
  v.start_offset += position_of(seq, first + elapsed) - position_of(seq, first);
  constexpr std::uint32_t kLateFadeMs = 5; // it does not start at its attack
  v.fade_in_ms = fade_or(v.fade_in_ms, kLateFadeMs);
  for (AudioMixCommand &c : out)
    if (c.kind == AudioMixCommand::Kind::start && c.key == v.key) {
      c.offset_samples = v.start_offset;
      c.fade_ms = v.fade_in_ms;
    }
}

void AudioDecisionPlayer::apply_tempo_change(
    const Decision &d, std::vector<AudioMixCommand> &out) {
  const std::string owner = d.piece_id.empty() ? d.sequence_id : d.piece_id;
  if (owner.empty())
    return;
  tempo_[owner] = OwnerTempo{d.tempo_mode, d.variant_index};
  // Every voice of the owner moves to the recording the new tempo asks for,
  // at the score's position: a variant, its own recording, or silence. A
  // voice already on it stays (hd_unsynced keeps what plays).
  std::vector<std::string> moving;
  for (const Voice &v : voices_) {
    if (owner_of(v) != owner)
      continue;
    const auto *seq = catalog_.find_sequence(v.sequence_id);
    if (seq == nullptr)
      continue;
    const OwnerTempo tempo = tempo_of(owner);
    const TempoVariant *variant = variant_of(*seq, tempo);
    const std::int32_t want = variant != nullptr ? tempo.variant : -1;
    const bool silent = tempo.mode == TempoMode::original_fallback;
    const bool keep =
        tempo.mode == TempoMode::hd_unsynced && v.variant < 0 && !v.suppressed;
    if (!keep && (v.variant != want || v.suppressed != silent))
      if (std::find(moving.begin(), moving.end(), v.sequence_id) ==
          moving.end())
        moving.push_back(v.sequence_id);
  }
  for (const std::string &id : moving) {
    const auto *seq = catalog_.find_sequence(id);
    if (tempo_of(owner).mode == TempoMode::original_fallback) {
      // The HD goes with the fade the model gives; the voice stays, silent.
      for (std::size_t i = voices_.size(); i-- > 0;)
        if (voices_[i].sequence_id == id && !voices_[i].suppressed) {
          Voice kept = voices_[i];
          stop_voice_at(i, d.fade_ms, out);
          kept.suppressed = true;
          kept.variant = -1;
          voices_.push_back(std::move(kept));
        }
      continue;
    }
    start_sequence(*seq, d.score_tick, d.fade_ms, false, out);
  }
}

void AudioDecisionPlayer::stop_voice_at(const std::size_t index,
                                        const std::uint32_t fade_ms,
                                        std::vector<AudioMixCommand> &out) {
  if (voices_[index].suppressed) {
    // A silent voice has nothing on the mixer.
    voices_.erase(voices_.begin() + static_cast<std::ptrdiff_t>(index));
    return;
  }
  AudioMixCommand c;
  c.kind = AudioMixCommand::Kind::stop;
  c.key = voices_[index].key;
  c.sequence_id = voices_[index].sequence_id;
  c.fade_ms = fade_ms;
  c.lane = voices_[index].lane;
  out.push_back(std::move(c));
  voices_.erase(voices_.begin() + static_cast<std::ptrdiff_t>(index));
}

void AudioDecisionPlayer::stop_ringing(const CatalogSequence &next,
                                       std::vector<AudioMixCommand> &out) {
  for (std::size_t i = voices_.size(); i-- > 0;) {
    if (!voices_[i].ringing || voices_[i].sequence_id == next.id)
      continue; // a start of the same one replaces it
    const auto *seq = catalog_.find_sequence(voices_[i].sequence_id);
    if (seq == nullptr || audio_recognition::take_turns(catalog_, next, *seq))
      stop_voice_at(i, kRestartFadeMs, out);
  }
}

void AudioDecisionPlayer::stop_where(const std::string &piece_id,
                                     const std::string &sequence_id,
                                     const std::uint32_t fade_ms,
                                     std::vector<AudioMixCommand> &out) {
  for (std::size_t i = voices_.size(); i-- > 0;) {
    const Voice &v = voices_[i];
    const bool match = !sequence_id.empty() ? v.sequence_id == sequence_id
                                            : v.piece_id == piece_id;
    if (!match)
      continue;
    const auto *seq = catalog_.find_sequence(v.sequence_id);
    stop_voice_at(i, fade_or(fade_ms, seq != nullptr ? seq->fade_out_ms : 0U),
                  out);
  }
}

void AudioDecisionPlayer::stop_lane_pieces_except(
    const LaneKind lane, const std::string &keep_piece,
    const std::uint32_t fade_ms, std::vector<AudioMixCommand> &out) {
  for (std::size_t i = voices_.size(); i-- > 0;) {
    const Voice &v = voices_[i];
    if (v.lane != lane || v.piece_id.empty() || v.piece_id == keep_piece)
      continue;
    const auto *seq = catalog_.find_sequence(v.sequence_id);
    stop_voice_at(i, fade_or(fade_ms, seq != nullptr ? seq->fade_out_ms : 0U),
                  out);
  }
}

std::vector<AudioMixCommand>
AudioDecisionPlayer::stop_all(const std::uint32_t fade_ms) {
  std::vector<AudioMixCommand> out;
  while (!voices_.empty())
    stop_voice_at(voices_.size() - 1, fade_ms, out);
  // Only what the mixer plays needs a command.
  std::erase_if(out, [&](const AudioMixCommand &c) {
    return std::find(sounding_.begin(), sounding_.end(), c.key) ==
           sounding_.end();
  });
  sounding_.clear();
  return out;
}

void AudioDecisionPlayer::filter_heard(const bool audible,
                                       std::vector<AudioMixCommand> &out) {
  if (!audible) {
    // Nothing may sound: HD mode off or rewinding means the original
    // sounds alone (RF-9.6, RF-13 of spec 013), and a re-simulated frame
    // is not heard. The decisions already counted in `voices_`.
    out.clear();
    for (const std::uint64_t key : sounding_) {
      AudioMixCommand c;
      c.kind = AudioMixCommand::Kind::stop;
      c.key = key;
      out.push_back(std::move(c));
    }
    sounding_.clear();
    std::erase_if(voices_, [](const Voice &v) { return v.ringing; });
    audible_ = false;
    return;
  }
  if (!audible_) {
    // Heard again: what the model keeps resumes where the music is now.
    constexpr std::uint32_t kResumeFadeMs = 5;
    for (const Voice &v : voices_) {
      const bool started_now =
          std::any_of(out.begin(), out.end(), [&](const AudioMixCommand &c) {
            return c.kind == AudioMixCommand::Kind::start && c.key == v.key;
          });
      if (started_now || v.suppressed)
        continue;
      AudioMixCommand c;
      c.kind = AudioMixCommand::Kind::start;
      c.key = v.key;
      c.sequence_id = v.sequence_id;
      c.asset_path = v.asset_path;
      c.offset_samples = elapsed_position(v);
      c.fade_ms = kResumeFadeMs;
      c.gain = v.gain;
      c.lane = v.lane;
      out.push_back(std::move(c));
    }
    audible_ = true;
  }
  for (const AudioMixCommand &c : out) {
    const auto it = std::find(sounding_.begin(), sounding_.end(), c.key);
    if (c.kind == AudioMixCommand::Kind::start && it == sounding_.end())
      sounding_.push_back(c.key);
    else if (c.kind == AudioMixCommand::Kind::stop && it != sounding_.end())
      sounding_.erase(it);
  }
}

std::vector<AudioMixCommand>
AudioDecisionPlayer::apply(const audio_recognition::PipelineFrameResult &result,
                           const bool heard) {
  std::vector<AudioMixCommand> out;
  frame_ = result.frame_decisions.frame;

  for (const Decision &d : result.frame_decisions.decisions) {
    switch (d.kind) {
    case DecisionKind::open_piece:
    case DecisionKind::restart_piece:
    case DecisionKind::replace_piece: {
      // A new piece replaces the previous one of its lane (RF-1.2); a
      // restart starts its own parts again from the entry point (RF-5.3).
      // With `fade_ms`, both sound together for that time (a crossfade).
      stop_lane_pieces_except(d.lane, d.piece_id, d.fade_ms, out);
      // A new pass is tracked afresh, at the score's tempo.
      tempo_.erase(d.piece_id);
      if (d.kind == DecisionKind::restart_piece)
        stop_where(d.piece_id, {}, kRestartFadeMs, out);
      // Only the main music is followed note by note: elsewhere no decision
      // would bring a dynamic part in, so it sounds from the start.
      for (const CatalogSequence *seq : sequences_of(d))
        if (seq->fixed || d.lane != LaneKind::main_music)
          open_sequence(*seq, d.opening_elapsed, d.fade_ms, out);
      break;
    }
    case DecisionKind::late_entry:
    case DecisionKind::resumption:
    case DecisionKind::relocate:
    case DecisionKind::loop_wrap: {
      // The model knows where the music is: every Sequence of the owner
      // goes to that position (RF-6.3, RF-8.2, RF-7). A Sequence starts at
      // its own position, computed from its correspondence points.
      for (const CatalogSequence *seq : sequences_of(d)) {
        // A dynamic part that is not playing stays out until it enters.
        if (d.sequence_id.empty() && !seq->fixed && !playing(seq->id))
          continue;
        start_sequence(*seq, d.score_tick, fade_or(d.fade_ms, seq->fade_in_ms),
                       false, out);
      }
      break;
    }
    case DecisionKind::part_entry: {
      // A dynamic part enters at the current position (RF-5.5).
      if (const auto *seq = part_sequence(d.piece_id, d.part_id))
        start_sequence(*seq, d.score_tick, fade_or(d.fade_ms, seq->fade_in_ms),
                       false, out);
      break;
    }
    case DecisionKind::close_part: {
      if (const auto *seq = part_sequence(d.piece_id, d.part_id))
        stop_where({}, seq->id, d.fade_ms, out);
      break;
    }
    case DecisionKind::close_piece:
      if (d.rings_out) {
        for (Voice &v : voices_)
          v.ringing = v.ringing || v.sequence_id == d.sequence_id;
        break;
      }
      stop_where(d.piece_id, d.sequence_id, d.fade_ms, out);
      break;
    case DecisionKind::close_interruption:
    case DecisionKind::close_independent:
    case DecisionKind::start_crossfade:
      stop_where(d.piece_id, d.sequence_id, d.fade_ms, out);
      break;
    case DecisionKind::open_independent:
      if (const auto *seq = catalog_.find_sequence(d.sequence_id)) {
        stop_ringing(*seq, out);
        open_sequence(*seq, d.opening_elapsed, d.fade_ms, out);
      }
      break;
    case DecisionKind::open_voice:
      if (const auto *seq = catalog_.find_sequence(d.sequence_id))
        start_sequence(*seq, std::nullopt, seq->fade_in_ms, false, out);
      break;
    case DecisionKind::replace_voice: {
      // The voices lane holds one voice (D-13): the new one replaces it.
      for (std::size_t i = voices_.size(); i-- > 0;)
        if (voices_[i].lane == LaneKind::voices &&
            voices_[i].sequence_id != d.sequence_id)
          stop_voice_at(i, d.fade_ms, out);
      if (const auto *seq = catalog_.find_sequence(d.sequence_id))
        start_sequence(*seq, std::nullopt, seq->fade_in_ms, false, out);
      break;
    }
    case DecisionKind::open_effect:
      // Copies of an effect overlap: each one is its own voice (RF-1.5).
      if (const auto *seq = catalog_.find_sequence(d.sequence_id))
        start_sequence(*seq, std::nullopt, seq->fade_in_ms, true, out);
      break;
    case DecisionKind::tempo_variant_change:
      // D-8: the variant, the original or the recording again (RF-2.5).
      apply_tempo_change(d, out);
      break;
    case DecisionKind::cut_effect_copy: {
      // The oldest copy of that Sequence goes (D-13).
      for (std::size_t i = 0; i < voices_.size(); ++i)
        if (voices_[i].sequence_id == d.sequence_id) {
          stop_voice_at(i, d.fade_ms, out);
          break;
        }
      break;
    }
    case DecisionKind::drop_effect:
    case DecisionKind::reject_voice_lower_priority:
    case DecisionKind::candidate_excess:
    case DecisionKind::mute_note:
    case DecisionKind::attribute_note:
    case DecisionKind::restore_state:
    case DecisionKind::segment_transition:
    case DecisionKind::condition_change:
      // Nothing to play: the original keeps sounding (drop, reject), the
      // mute goes by the mask, and a segment change keeps the same voice.
      break;
    }
  }

  filter_heard(heard && result.hd_playback_allowed, out);

  // Game volume (RF-9.7): the factor goes to every voice when it changes,
  // and every new voice starts with it.
  const float factor = result.game_volume_factor;
  const bool changed = std::fabs(factor - game_factor_) > 1e-4f;
  game_factor_ = factor;
  if (!audible_)
    return out;
  for (const Voice &v : voices_) {
    const bool started_now =
        std::any_of(out.begin(), out.end(), [&](const AudioMixCommand &c) {
          return c.kind == AudioMixCommand::Kind::start && c.key == v.key;
        });
    if (v.suppressed || (!changed && !started_now))
      continue;
    if (!changed && factor == 1.0f)
      continue;
    AudioMixCommand c;
    c.kind = AudioMixCommand::Kind::game_gain;
    c.key = v.key;
    c.sequence_id = v.sequence_id;
    c.gain = factor;
    c.lane = v.lane;
    out.push_back(std::move(c));
  }
  return out;
}

} // namespace ayther::session
