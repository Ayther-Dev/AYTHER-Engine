#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace ayther::session {

struct RecordedRecognizedElement {
  std::uint64_t element_id = 0;
  std::uint8_t kind = 0;
  std::uint8_t rank = 0;
  std::uint8_t plane = 0;
  std::uint8_t variant_flags = 0;
  std::int32_t screen_x = 0;
  std::int32_t screen_y = 0;
  std::int32_t plane_x = 0;
  std::int32_t plane_y = 0;
  std::uint32_t variant_id = 0;
  std::vector<std::uint32_t> claimed_members;

  bool operator==(const RecordedRecognizedElement &) const = default;
};

struct RecordedRecognition {
  std::vector<RecordedRecognizedElement> elements;

  bool operator==(const RecordedRecognition &) const = default;
};

struct RecordedFrameObservation {
  std::uint32_t frame_index = 0;
  std::uint8_t video_mode = 1; // 0 = H32, 1 = H40
  bool has_sprite_outcome = false;
  std::vector<std::uint8_t> vram;
  std::vector<std::uint8_t> cram;
  std::vector<std::uint8_t> vsram;
  std::vector<std::uint8_t> vdp_regs;
  std::vector<std::uint8_t> parsed_sprites;
  std::vector<std::uint8_t> sprite_outcome;
  RecordedRecognition recognition;

  bool operator==(const RecordedFrameObservation &) const = default;
};

struct RecordedObservationFile {
  static constexpr std::uint32_t kCurrentFormatVersion = 1;

  std::uint32_t format_version = kCurrentFormatVersion;
  std::vector<RecordedFrameObservation> frames;

  bool operator==(const RecordedObservationFile &) const = default;
};

struct RecordedObservationIoResult {
  bool ok = false;
  std::string error;
};

[[nodiscard]] std::vector<std::uint8_t>
serialize_recorded_observations(const RecordedObservationFile &file);

[[nodiscard]] RecordedObservationIoResult
deserialize_recorded_observations(std::span<const std::uint8_t> bytes,
                                  RecordedObservationFile &out);

[[nodiscard]] RecordedObservationIoResult
write_recorded_observations(const std::string &path,
                            const RecordedObservationFile &file);

[[nodiscard]] RecordedObservationIoResult
read_recorded_observations(const std::string &path,
                           RecordedObservationFile &out);

/// Compares two frame recognitions according to R-18 (elements, positions,
/// variants, and claimed members). Returns an empty vector when equal.
[[nodiscard]] std::vector<std::string>
diff_recognition(const RecordedRecognition &expected,
                 const RecordedRecognition &actual);

/// Spec 014 (IR-11.08, T-29): how a replayed frame differs from its
/// recording. `observation` names the captured fields that differ (the
/// emulation itself); `recognition` holds the R-18 differences.
struct RecordedFrameComparison {
  std::vector<std::string> observation;
  std::vector<std::string> recognition;

  [[nodiscard]] bool equal() const {
    return observation.empty() && recognition.empty();
  }
};

[[nodiscard]] RecordedFrameComparison
compare_recorded_frame(const RecordedFrameObservation &expected,
                       const RecordedFrameObservation &actual);

/// Generates a deterministic synthetic observation sample (with no ROM content)
/// for CI tests such as T-16.
[[nodiscard]] RecordedObservationFile
make_synthetic_recorded_observation_sample();

} // namespace ayther::session
