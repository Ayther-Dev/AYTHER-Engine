#include "audio_recognition/chip_settings.hpp"

#include <cstring>

namespace ayther::audio_recognition {

ChipSettingsValidation
validate_chip_settings(const AytherChipSettingsSnapshot &snap) {
  for (size_t i = 0; i < 4; ++i) {
    if (snap.psg_freq[i] > 0x03FFu) {
      return {false, "CHIP_INVALID_PSG_FREQ",
              "PSG frequency exceeds 10-bit range (0..1023)"};
    }
    if (snap.psg_atten[i] > 0x0Fu) {
      return {false, "CHIP_INVALID_PSG_ATTEN",
              "PSG attenuation exceeds 4-bit range (0..15)"};
    }
  }
  if (snap.dac_enabled > 1u) {
    return {false, "CHIP_INVALID_DAC_FLAG", "DAC enabled flag must be 0 or 1"};
  }
  if ((snap.fm_trusted_mask & ~0x3Fu) != 0u) {
    return {false, "CHIP_INVALID_TRUST_MASK",
            "FM trust mask has bits outside 0..5"};
  }
  if ((snap.psg_trusted_mask & ~0x0Fu) != 0u) {
    return {false, "CHIP_INVALID_TRUST_MASK",
            "PSG trust mask has bits outside 0..3"};
  }
  if (snap.dac_trusted > 1u) {
    return {false, "CHIP_INVALID_TRUST_MASK", "DAC trust flag must be 0 or 1"};
  }
  return {true, {}, {}};
}

AytherChipSettingsSnapshot
sanitize_chip_settings(const AytherChipSettingsSnapshot &snap) {
  AytherChipSettingsSnapshot clean = snap;
  if (!validate_chip_settings(snap).ok) {
    // RF-3.1: invalid settings leave channels untrusted until rewritten.
    clean.fm_trusted_mask = 0;
    clean.psg_trusted_mask = 0;
    clean.dac_trusted = 0;
    for (size_t i = 0; i < 4; ++i) {
      clean.psg_freq[i] &= 0x03FFu;
      clean.psg_atten[i] &= 0x0Fu;
    }
    clean.dac_enabled = clean.dac_enabled ? 1u : 0u;
  }
  return clean;
}

ChipSettingsRequestResult
request_and_seed_chip_settings(const ChipSettingsProvider *provider,
                               AytherAudioStreamDetectorV2 *detector) {
  ChipSettingsRequestResult res;
  if (provider == nullptr || !provider->supported ||
      provider->query_snapshot == nullptr ||
      provider->contract_major != kChipSettingsContractVersionMajor) {
    res.capability_missing = true;
    res.error_code = "CHIP_PROVIDER_UNSUPPORTED";
    res.localized_warning =
        "El proveedor de emulación no entrega los ajustes del chip; se aplica "
        "RF-3.1 hasta que el juego reescriba los instrumentos.";
    std::memset(&res.snapshot, 0, sizeof(res.snapshot));
    if (detector != nullptr) {
      ayther_audio_stream_v2_seed_chip(detector, &res.snapshot);
    }
    return res;
  }

  AytherChipSettingsSnapshot raw{};
  if (!provider->query_snapshot(provider->context, &raw)) {
    res.capability_missing = true;
    res.error_code = "CHIP_PROVIDER_QUERY_FAILED";
    res.localized_warning =
        "No se pudieron leer los ajustes del chip desde el proveedor; se "
        "aplica RF-3.1.";
    std::memset(&res.snapshot, 0, sizeof(res.snapshot));
    if (detector != nullptr) {
      ayther_audio_stream_v2_seed_chip(detector, &res.snapshot);
    }
    return res;
  }

  const auto val = validate_chip_settings(raw);
  if (!val.ok) {
    res.validation_failed = true;
    res.error_code = val.error_code;
    res.localized_warning = val.detail;
    res.snapshot = sanitize_chip_settings(raw);
    if (detector != nullptr) {
      ayther_audio_stream_v2_seed_chip(detector, &res.snapshot);
    }
    return res;
  }

  res.snapshot = raw;
  if (detector != nullptr) {
    res.seeded = ayther_audio_stream_v2_seed_chip(detector, &res.snapshot);
  } else {
    res.seeded = true;
  }
  return res;
}

} // namespace ayther::audio_recognition
