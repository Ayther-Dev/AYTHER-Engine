#include <audio_fixture/synthetic_pack_builder.hpp>

#include <utility>

namespace ayther::test::audio_fixture {

const PieceSpec *SyntheticPackModel::find_piece(const std::string &id) const {
  for (const auto &piece : pieces) {
    if (piece.id == id) {
      return &piece;
    }
  }
  return nullptr;
}

const ScoreModel *SyntheticPackModel::find_score(const std::string &id) const {
  for (const auto &score : scores) {
    if (score.id == id) {
      return &score;
    }
  }
  return nullptr;
}

const SequenceSpec *
SyntheticPackModel::find_sequence(const std::string &id) const {
  for (const auto &seq : sequences) {
    if (seq.id == id) {
      return &seq;
    }
  }
  return nullptr;
}

SyntheticPackBuilder &
SyntheticPackBuilder::set_format(const FormatHeaderSpec &format) {
  model_.format = format;
  return *this;
}

SyntheticPackBuilder &
SyntheticPackBuilder::set_effects_lane_limit(const uint8_t limit) {
  model_.effects_lane_limit = limit;
  return *this;
}

SyntheticPackBuilder &SyntheticPackBuilder::add_score(ScoreModel score) {
  model_.scores.push_back(std::move(score));
  return *this;
}

SyntheticPackBuilder &SyntheticPackBuilder::add_piece(PieceSpec piece) {
  model_.pieces.push_back(std::move(piece));
  return *this;
}

SyntheticPackBuilder &
SyntheticPackBuilder::add_sequence(SequenceSpec sequence) {
  model_.sequences.push_back(std::move(sequence));
  return *this;
}

SyntheticPackBuilder &
SyntheticPackBuilder::add_unreplaced_score(UnreplacedScoreSpec unreplaced) {
  model_.unreplaced_scores.push_back(std::move(unreplaced));
  return *this;
}

SyntheticPackBuilder &
SyntheticPackBuilder::add_soundfont(SoundFontAssignmentSpec soundfont) {
  model_.soundfonts.push_back(std::move(soundfont));
  return *this;
}

SyntheticPackModel SyntheticPackBuilder::build() const { return model_; }

} // namespace ayther::test::audio_fixture
