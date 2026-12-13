#pragma once

/// @file
/// C++ wrapper of the audio pack builder (spec 015 RF-2, DT-2, E-1, E-2).
///
/// The Lab describes its audio with this builder and the Engine writes
/// `audio/catalog.toml` and `audio/scores.bin`: the Lab never writes or reads
/// the bytes of the format itself (RF-2.2). Every write is validated as
/// `ayther_audio_pack_open` reads it, so a rejected pack fails with the stable
/// code of `AUDIO_PACK_FORMAT.md` section 6, and a written pack opens.

#include <ayther/ayther_core_ffi.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace ayther::engine {

/// The outcome of a validation or a write: the stable code and the localized
/// message when it fails.
struct AudioPackBuildResult {
  bool ok = false;
  std::string code;
  std::string message;
  explicit operator bool() const noexcept { return ok; }
};

/// The two files of an audio pack, in memory (the Lab's preview, DT-4).
struct AudioPackFiles {
  std::string catalog_toml;
  std::vector<std::uint8_t> scores_bin;
};

class AudioPackBuilder {
public:
  /// An empty `content_identity` derives it from the content (RF-14.1).
  explicit AudioPackBuilder(const std::string &content_identity = {},
                            std::uint8_t effects_limit = 8)
      : b_(ayther_audio_pack_builder_new(content_identity.c_str(),
                                         effects_limit)) {}
  ~AudioPackBuilder() { ayther_audio_pack_builder_free(b_); }
  AudioPackBuilder(const AudioPackBuilder &) = delete;
  AudioPackBuilder &operator=(const AudioPackBuilder &) = delete;
  AudioPackBuilder(AudioPackBuilder &&o) noexcept : b_(o.b_) { o.b_ = nullptr; }
  AudioPackBuilder &operator=(AudioPackBuilder &&o) noexcept {
    if (this != &o) {
      ayther_audio_pack_builder_free(b_);
      b_ = o.b_;
      o.b_ = nullptr;
    }
    return *this;
  }

  /// The C handle, for the functions this wrapper does not cover.
  [[nodiscard]] AytherAudioPackBuilder *handle() const noexcept { return b_; }

  bool add_piece(const AytherAudioPackPieceInfo &info) {
    return ayther_audio_pack_builder_add_piece(b_, &info);
  }
  bool add_part(const std::string &piece_id,
                const AytherAudioPackPartInfo &part) {
    return ayther_audio_pack_builder_add_piece_part(b_, piece_id.c_str(),
                                                    &part);
  }
  bool add_alternative(const std::string &piece_id,
                       const std::string &alternative_id,
                       const std::string &sequence_id) {
    return ayther_audio_pack_builder_add_alternative(
        b_, piece_id.c_str(), alternative_id.c_str(), sequence_id.c_str());
  }
  bool add_alternative_condition(const std::string &piece_id,
                                 const std::string &alternative_id,
                                 const std::string &expression,
                                 std::uint8_t weight) {
    return ayther_audio_pack_builder_add_alternative_condition(
        b_, piece_id.c_str(), alternative_id.c_str(), expression.c_str(),
        weight);
  }
  bool add_sequence(const AytherAudioPackSequenceInfo &info) {
    return ayther_audio_pack_builder_add_sequence(b_, &info);
  }
  bool add_sequence_condition(const std::string &sequence_id,
                              const std::string &expression,
                              std::uint8_t weight) {
    return ayther_audio_pack_builder_add_sequence_condition(
        b_, sequence_id.c_str(), expression.c_str(), weight);
  }
  bool add_correspondence(const std::string &sequence_id,
                          std::uint64_t score_tick,
                          std::uint64_t hd_sample_pos) {
    return ayther_audio_pack_builder_add_correspondence(
        b_, sequence_id.c_str(), score_tick, hd_sample_pos);
  }
  bool add_tempo_variant(const std::string &sequence_id,
                         const std::string &variant_id,
                         const std::string &hd_asset_path,
                         std::uint32_t ratio_num, std::uint32_t ratio_den) {
    return ayther_audio_pack_builder_add_tempo_variant(
        b_, sequence_id.c_str(), variant_id.c_str(), hd_asset_path.c_str(),
        ratio_num, ratio_den);
  }
  bool add_tempo_variant_correspondence(const std::string &sequence_id,
                                        const std::string &variant_id,
                                        std::uint64_t score_tick,
                                        std::uint64_t hd_sample_pos) {
    return ayther_audio_pack_builder_add_tempo_variant_correspondence(
        b_, sequence_id.c_str(), variant_id.c_str(), score_tick, hd_sample_pos);
  }
  bool add_unreplaced_score(const std::string &id, const std::string &score_id,
                            std::uint8_t lane) {
    return ayther_audio_pack_builder_add_unreplaced_score(
        b_, id.c_str(), score_id.c_str(), lane);
  }
  bool add_soundfont(const std::string &id, std::uint64_t instrument_hash,
                     std::uint16_t bank, std::uint16_t preset,
                     std::int16_t gain_eighth_db, std::uint8_t lane) {
    return ayther_audio_pack_builder_add_soundfont(
        b_, id.c_str(), instrument_hash, bank, preset, gain_eighth_db, lane);
  }
  bool add_score(const AytherAudioPackScoreInfo &info) {
    return ayther_audio_pack_builder_add_score(b_, &info);
  }
  bool add_note(const std::string &score_id,
                const AytherAudioPackNoteInfo &note) {
    return ayther_audio_pack_builder_add_note(b_, score_id.c_str(), &note);
  }
  bool add_intensity_change(const std::string &score_id,
                            std::uint32_t note_index, std::uint64_t tick,
                            std::int16_t intensity_eighth_db) {
    return ayther_audio_pack_builder_add_intensity_change(
        b_, score_id.c_str(), note_index, tick, intensity_eighth_db);
  }
  bool add_note_variant(const std::string &score_id, std::uint32_t note_index,
                        const AytherAudioPackNoteVariantInfo &variant) {
    return ayther_audio_pack_builder_add_note_variant(b_, score_id.c_str(),
                                                      note_index, &variant);
  }
  bool add_segment(const std::string &score_id,
                   const AytherAudioPackSegmentInfo &segment) {
    return ayther_audio_pack_builder_add_segment(b_, score_id.c_str(),
                                                 &segment);
  }
  bool add_traversal(const std::string &score_id, std::uint32_t traversal_id,
                     std::span<const std::uint32_t> segment_ids) {
    return ayther_audio_pack_builder_add_traversal(
        b_, score_id.c_str(), traversal_id, segment_ids.data(),
        static_cast<std::uint32_t>(segment_ids.size()));
  }
  /// E-2: the score from the note events of a captured stretch.
  bool add_score_from_notes(const std::string &score_id,
                            std::uint32_t capture_fps_num,
                            std::uint32_t capture_fps_den,
                            std::uint32_t first_frame,
                            std::span<const AytherAudioNoteEventV2> events,
                            std::uint32_t part_id = 0) {
    return ayther_audio_pack_builder_add_score_from_notes(
        b_, score_id.c_str(), capture_fps_num, capture_fps_den, first_frame,
        events.data(), static_cast<std::uint32_t>(events.size()), part_id);
  }
  bool add_extension(const std::string &name, bool required,
                     const std::string &body_toml) {
    return ayther_audio_pack_builder_add_extension(b_, name.c_str(), required,
                                                   body_toml.c_str());
  }
  bool set_asset_length(const std::string &hd_asset_path,
                        std::uint64_t samples) {
    return ayther_audio_pack_builder_set_asset_length(b_, hd_asset_path.c_str(),
                                                      samples);
  }

  /// Validates as the reader would. `locale` is "en" or "es".
  [[nodiscard]] AudioPackBuildResult
  validate(const std::string &locale = "en") const {
    Errors e;
    AudioPackBuildResult r;
    r.ok = ayther_audio_pack_builder_validate(b_, locale.c_str(), e.code,
                                              sizeof(e.code), e.message,
                                              sizeof(e.message));
    return e.fill(r);
  }
  /// Validates and writes `<dir>/audio/catalog.toml` and `scores.bin`.
  [[nodiscard]] AudioPackBuildResult
  write(const std::string &dir, const std::string &locale = "en") const {
    Errors e;
    AudioPackBuildResult r;
    r.ok = ayther_audio_pack_builder_write(b_, dir.c_str(), locale.c_str(),
                                           e.code, sizeof(e.code), e.message,
                                           sizeof(e.message));
    return e.fill(r);
  }
  /// Validates and returns the files in memory; `error` gets the failure.
  [[nodiscard]] std::optional<AudioPackFiles>
  serialize(AudioPackBuildResult *error = nullptr,
            const std::string &locale = "en") const {
    Errors e;
    AytherAudioPackBytes *bytes = ayther_audio_pack_builder_serialize(
        b_, locale.c_str(), e.code, sizeof(e.code), e.message,
        sizeof(e.message));
    if (bytes == nullptr) {
      if (error != nullptr) {
        AudioPackBuildResult r;
        *error = e.fill(r);
      }
      return std::nullopt;
    }
    AudioPackFiles files;
    files.catalog_toml = ayther_audio_pack_bytes_catalog(bytes);
    std::size_t len = 0;
    const std::uint8_t *scores = ayther_audio_pack_bytes_scores(bytes, &len);
    files.scores_bin.assign(scores, scores + len);
    ayther_audio_pack_bytes_free(bytes);
    if (error != nullptr)
      *error = AudioPackBuildResult{true, {}, {}};
    return files;
  }

private:
  struct Errors {
    char code[64] = {};
    char message[512] = {};
    AudioPackBuildResult &fill(AudioPackBuildResult &r) const {
      if (!r.ok) {
        r.code = code;
        r.message = message;
      }
      return r;
    }
  };

  AytherAudioPackBuilder *b_ = nullptr;
};

} // namespace ayther::engine
