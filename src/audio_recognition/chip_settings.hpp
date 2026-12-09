#pragma once

#include <ayther/ayther_core_ffi.h>

#include <cstdint>
#include <string>

namespace ayther::audio_recognition {

inline constexpr uint32_t kChipSettingsContractVersionMajor = 1;
inline constexpr uint32_t kChipSettingsContractVersionMinor = 0;

struct ChipSettingsValidation {
  bool ok = true;
  std::string error_code;
  std::string detail;
};

/// Validates `AytherChipSettingsSnapshot` fields (FM 512 B, PSG 4x10-bit freq
/// and 4x4-bit atten, DAC 0/1, trust masks; RF-3, DT-8, RNF-9).
[[nodiscard]] ChipSettingsValidation
validate_chip_settings(const AytherChipSettingsSnapshot &snap);

/// Returns a sanitized copy where invalid or untrusted channels have their
/// trust bits cleared per RF-3.1.
[[nodiscard]] AytherChipSettingsSnapshot
sanitize_chip_settings(const AytherChipSettingsSnapshot &snap);

/// Capability-based provider contract 1.0 for querying current chip settings
/// from an emulation provider (libretro AYTHER region or Tessera observation
/// region; RF-3.3, RF-3.4, D-14).
struct ChipSettingsProvider {
  uint32_t contract_major = kChipSettingsContractVersionMajor;
  uint32_t contract_minor = kChipSettingsContractVersionMinor;
  bool supported = false;
  void *context = nullptr;
  bool (*query_snapshot)(void *context,
                         AytherChipSettingsSnapshot *out) = nullptr;
};

struct ChipSettingsRequestResult {
  bool seeded = false;
  bool capability_missing = false;
  bool validation_failed = false;
  std::string error_code;
  std::string localized_warning;
  AytherChipSettingsSnapshot snapshot{};
};

/// Requests chip settings from `provider` and seeds `detector` via
/// `ayther_audio_stream_v2_seed_chip`. When `provider` is null or unsupported,
/// applies RF-3.1 (zero trust masks) and returns a localized warning.
[[nodiscard]] ChipSettingsRequestResult
request_and_seed_chip_settings(const ChipSettingsProvider *provider,
                               AytherAudioStreamDetectorV2 *detector);

} // namespace ayther::audio_recognition
