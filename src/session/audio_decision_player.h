#pragma once

// Spec 015 AL-0.05 (spec 013 T-8.01, M-20): turns the decisions of the audio
// recognition model into commands for the HD mixer. It decides nothing: it
// only translates what the model decided (open, close, resume, relocate,
// fades, game volume) into voice starts and stops. It holds no SDL state, so
// it is tested without an audio device; the session executes the commands.

#include "audio_recognition/catalog.hpp"
#include "audio_recognition/pipeline.hpp"
#include "audio_recognition/types.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ayther::session {

/// One command for the HD mixer.
struct AudioMixCommand {
  enum class Kind : std::uint8_t {
    /// Start (or restart) the voice `key` with `asset_path`.
    start,
    /// Stop the voice `key` with a fade of `fade_ms` (0 = hard cut).
    stop,
    /// Set the game-volume factor `gain` on the voice `key` (RF-9.7).
    game_gain,
  };
  Kind kind = Kind::start;
  std::uint64_t key = 0;
  std::string sequence_id;
  std::string asset_path;
  /// Start: position in samples of the asset at its native rate (RF-14.4).
  std::uint64_t offset_samples = 0;
  /// Start: fade-in. Stop: fade-out.
  std::uint32_t fade_ms = 0;
  /// Start: authored gain (linear). Game gain: the factor.
  float gain = 1.0f;
  audio_recognition::LaneKind lane = audio_recognition::LaneKind::main_music;
};

class AudioDecisionPlayer {
public:
  /// `sample_rate` and the frame rate are the ones the model computes
  /// positions with: the same as the pipeline's (AudioRecognitionAdapter).
  explicit AudioDecisionPlayer(const audio_recognition::Catalog &catalog,
                               std::uint32_t sample_rate = 48000,
                               std::uint32_t fps_num = 60,
                               std::uint32_t fps_den = 1);

  /// Forgets every voice. The caller cuts the mixer itself.
  void reset();

  /// Native sample rate of an HD asset, 0 if unknown. Positions are in the
  /// asset's native samples (entry points and correspondence points), so the
  /// time the score or the game advanced is converted at that rate. Without
  /// a lookup, or when it returns 0, the model's `sample_rate` is used.
  using AssetRateLookup = std::function<std::uint32_t(const std::string &)>;
  void set_asset_rate_lookup(AssetRateLookup lookup) {
    rate_of_ = std::move(lookup);
  }

  /// The commands for one frame of the model.
  ///
  /// The player keeps the voices the model decided even while nothing can
  /// be heard: with HD playback not allowed (HD mode off, rewinding) or a
  /// frame that is not `heard` (the re-simulation of a seek), every sounding
  /// voice stops and nothing starts, but the decisions still count. When the
  /// frames are heard again, the voices the model keeps resume where the
  /// music is by then (RF-9.6 of spec 013), as if they had kept playing.
  [[nodiscard]] std::vector<AudioMixCommand>
  apply(const audio_recognition::PipelineFrameResult &result,
        bool heard = true);

  /// Stops every voice with `fade_ms` and forgets them.
  [[nodiscard]] std::vector<AudioMixCommand> stop_all(std::uint32_t fade_ms);

  /// The mixer key of a Sequence. `copy` tells apart the simultaneous copies
  /// of an effect (RF-1.5 of spec 013); it is 0 for everything else.
  [[nodiscard]] static std::uint64_t voice_key(const std::string &sequence_id,
                                               std::uint32_t copy = 0) noexcept;

  [[nodiscard]] bool playing(const std::string &sequence_id) const noexcept;
  /// Voices the model keeps, heard or not.
  [[nodiscard]] std::size_t voice_count() const noexcept {
    return voices_.size();
  }
  /// Voices started on the mixer and not stopped since.
  [[nodiscard]] std::size_t sounding_count() const noexcept {
    return sounding_.size();
  }
  [[nodiscard]] float game_volume_factor() const noexcept {
    return game_factor_;
  }

private:
  struct Voice {
    std::string sequence_id;
    std::string piece_id;
    std::uint64_t key = 0;
    audio_recognition::LaneKind lane = audio_recognition::LaneKind::main_music;
    /// Where it started: the frame and the position in the asset.
    std::uint32_t start_frame = 0;
    std::uint64_t start_offset = 0;
    std::uint32_t fade_in_ms = 0;
    float gain = 1.0f;
    std::string asset_path;
    /// The tempo variant it plays (-1: the Sequence's own recording).
    std::int32_t variant = -1;
    /// Kept by the model but silent: no variant for the game's tempo and
    /// `no_variant = original` (D-8 of spec 013).
    bool suppressed = false;
    /// The model closed it at the end of its score: the recording ends by
    /// itself, or when its melody goes on.
    bool ringing = false;
  };

  /// How the HD audio of a piece or independent Sequence follows the game's
  /// tempo (D-8 of spec 013), as the last `tempo_variant_change` said.
  struct OwnerTempo {
    audio_recognition::TempoMode mode =
        audio_recognition::TempoMode::score_tempo;
    std::int32_t variant = -1;
  };

  /// Starts `seq` where the score is at `score_tick` (its entry point when
  /// empty), on the recording its owner's tempo asks for.
  void start_sequence(const audio_recognition::CatalogSequence &seq,
                      std::optional<audio_recognition::GameTick> score_tick,
                      std::uint32_t fade_in_ms, bool new_copy,
                      std::vector<AudioMixCommand> &out);
  /// Starts `seq` with its piece, `elapsed` score ticks after the piece's
  /// first note: that far into the recording (RF-5.1).
  void open_sequence(const audio_recognition::CatalogSequence &seq,
                     audio_recognition::GameTick elapsed, std::uint32_t fade_ms,
                     std::vector<AudioMixCommand> &out);
  void apply_tempo_change(const audio_recognition::Decision &d,
                          std::vector<AudioMixCommand> &out);
  [[nodiscard]] static std::string
  owner_of(const audio_recognition::CatalogSequence &seq);
  [[nodiscard]] static std::string owner_of(const Voice &v);
  [[nodiscard]] OwnerTempo tempo_of(const std::string &owner) const;
  [[nodiscard]] const audio_recognition::TempoVariant *
  variant_of(const audio_recognition::CatalogSequence &seq,
             const OwnerTempo &tempo) const;
  [[nodiscard]] std::uint64_t
  variant_position(const audio_recognition::CatalogSequence &seq,
                   const audio_recognition::TempoVariant &variant,
                   audio_recognition::GameTick score_tick) const;
  void stop_where(const std::string &piece_id, const std::string &sequence_id,
                  std::uint32_t fade_ms, std::vector<AudioMixCommand> &out);
  void stop_ringing(const audio_recognition::CatalogSequence &next,
                    std::vector<AudioMixCommand> &out);
  void stop_voice_at(std::size_t index, std::uint32_t fade_ms,
                     std::vector<AudioMixCommand> &out);
  void stop_lane_pieces_except(audio_recognition::LaneKind lane,
                               const std::string &keep_piece,
                               std::uint32_t fade_ms,
                               std::vector<AudioMixCommand> &out);
  [[nodiscard]] std::uint64_t elapsed_position(const Voice &v) const;
  [[nodiscard]] std::uint32_t rate_of(const std::string &asset_path) const;
  void filter_heard(bool audible, std::vector<AudioMixCommand> &out);
  [[nodiscard]] std::uint64_t
  position_of(const audio_recognition::CatalogSequence &seq,
              audio_recognition::GameTick score_tick) const;
  [[nodiscard]] std::vector<const audio_recognition::CatalogSequence *>
  sequences_of(const audio_recognition::Decision &d) const;
  [[nodiscard]] const audio_recognition::CatalogSequence *
  part_sequence(const std::string &piece_id, std::uint32_t part_id) const;

  const audio_recognition::Catalog &catalog_;
  std::uint32_t sample_rate_ = 48000;
  std::uint32_t fps_num_ = 60;
  std::uint32_t fps_den_ = 1;
  std::uint32_t frame_ = 0;
  bool audible_ = true;
  std::vector<Voice> voices_;
  std::vector<std::uint64_t> sounding_;
  std::uint32_t next_copy_ = 0;
  float game_factor_ = 1.0f;
  AssetRateLookup rate_of_;
  std::unordered_map<std::string, OwnerTempo> tempo_;
};

} // namespace ayther::session
