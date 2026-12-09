#include "audio_recognition/audio_state.hpp"

#include <cmath>
#include <cstring>

namespace ayther::audio_recognition {

namespace {

void write_u8(std::vector<uint8_t> &buf, const uint8_t v) { buf.push_back(v); }

void write_u16(std::vector<uint8_t> &buf, const uint16_t v) {
  buf.push_back(static_cast<uint8_t>(v & 0xFFu));
  buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void write_u32(std::vector<uint8_t> &buf, const uint32_t v) {
  for (int i = 0; i < 4; ++i) {
    buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
  }
}

void write_u64(std::vector<uint8_t> &buf, const uint64_t v) {
  for (int i = 0; i < 8; ++i) {
    buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
  }
}

void write_f32(std::vector<uint8_t> &buf, const float v) {
  uint32_t bits = 0;
  std::memcpy(&bits, &v, sizeof(bits));
  write_u32(buf, bits);
}

void write_str(std::vector<uint8_t> &buf, const std::string &s) {
  const uint32_t len = static_cast<uint32_t>(s.size());
  write_u32(buf, len);
  buf.insert(buf.end(), s.begin(), s.end());
}

struct Reader {
  const uint8_t *data = nullptr;
  size_t len = 0;
  size_t pos = 0;

  bool read_u8(uint8_t &out) noexcept {
    if (pos + 1 > len)
      return false;
    out = data[pos++];
    return true;
  }
  bool read_u16(uint16_t &out) noexcept {
    if (pos + 2 > len)
      return false;
    out = static_cast<uint16_t>(data[pos]) |
          (static_cast<uint16_t>(data[pos + 1]) << 8);
    pos += 2;
    return true;
  }
  bool read_u32(uint32_t &out) noexcept {
    if (pos + 4 > len)
      return false;
    out = 0;
    for (int i = 0; i < 4; ++i) {
      out |= static_cast<uint32_t>(data[pos + i]) << (i * 8);
    }
    pos += 4;
    return true;
  }
  bool read_u64(uint64_t &out) noexcept {
    if (pos + 8 > len)
      return false;
    out = 0;
    for (int i = 0; i < 8; ++i) {
      out |= static_cast<uint64_t>(data[pos + i]) << (i * 8);
    }
    pos += 8;
    return true;
  }
  bool read_f32(float &out) noexcept {
    uint32_t bits = 0;
    if (!read_u32(bits))
      return false;
    std::memcpy(&out, &bits, sizeof(out));
    return std::isfinite(out);
  }
  bool read_str(std::string &out) {
    uint32_t slen = 0;
    if (!read_u32(slen) || slen > 65536u || pos + slen > len)
      return false;
    out.assign(reinterpret_cast<const char *>(data + pos), slen);
    pos += slen;
    return true;
  }
};

} // namespace

uint32_t crc32c(const uint8_t *data, const size_t len) noexcept {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int b = 0; b < 8; ++b) {
      const uint32_t mask =
          static_cast<uint32_t>(-static_cast<int32_t>(crc & 1u));
      crc = (crc >> 1) ^ (0x82F63B78u & mask);
    }
  }
  return ~crc;
}

bool serialize_audio_state_v2(const AudioStateV2 &state,
                              std::vector<uint8_t> &out) {
  out.clear();
  out.reserve(1024);

  // Header
  write_u32(out, kAudioStateMagic);
  write_u16(out, kAudioStateVersionMajor);
  write_u16(out, kAudioStateVersionMinor);

  // 1. Chip settings
  out.insert(out.end(), state.chip_settings.fm_regs,
             state.chip_settings.fm_regs + 512);
  for (size_t i = 0; i < 4; ++i) {
    write_u16(out, state.chip_settings.psg_freq[i]);
  }
  for (size_t i = 0; i < 4; ++i) {
    write_u8(out, state.chip_settings.psg_atten[i]);
  }
  write_u8(out, state.chip_settings.dac_enabled);
  write_u8(out, state.chip_settings.fm_trusted_mask);
  write_u8(out, state.chip_settings.psg_trusted_mask);
  write_u8(out, state.chip_settings.dac_trusted);

  // 2. Reconstructed chip state
  write_u32(out, state.reconstructed_frame);
  write_u8(out, state.reconstructed_fm_mask);
  write_u8(out, state.reconstructed_psg_mask);

  // 3. Recognition state
  write_u32(out, static_cast<uint32_t>(state.tracked.size()));
  for (const auto &t : state.tracked) {
    write_str(out, t.owner_id);
    write_u8(out, t.is_piece ? 1 : 0);
    write_u8(out, static_cast<uint8_t>(t.lane));
    write_u64(out, t.cursor_tick);
    write_str(out, t.active_alternative_id);
    write_u8(out, t.active_variant_index.has_value() ? 1 : 0);
    write_u32(out, t.active_variant_index.value_or(0));
    write_u64(out, t.measured_ratio_q32);
    write_u32(out, t.pending_stability_ticks);
    write_u32(out, static_cast<uint32_t>(t.active_part_ids.size()));
    for (const uint32_t pid : t.active_part_ids) {
      write_u32(out, pid);
    }
  }

  // 4. Late-entry hypotheses
  write_u32(out, static_cast<uint32_t>(state.late_hypotheses.size()));
  for (const auto &h : state.late_hypotheses) {
    write_str(out, h.owner_id);
    write_u64(out, h.cursor_tick);
    write_u64(out, h.tempo_ratio_q32);
    write_u64(out, h.fulfilled_weight);
    write_u32(out, h.distinct_instants);
  }

  // 5. Memories
  write_u32(out, static_cast<uint32_t>(state.memories.size()));
  for (const auto &m : state.memories) {
    write_str(out, m.owner_id);
    write_u8(out, m.is_piece ? 1 : 0);
    write_u8(out, static_cast<uint8_t>(m.lane));
    write_u64(out, m.detention_tick);
    write_u64(out, m.detention_hd_sample_pos);
    write_u64(out, m.closed_frame_tick);
    write_u64(out, m.measured_ratio_q32);
    write_u8(out, m.has_tempo_correspondence ? 1 : 0);
  }

  // 6. Session tempo hypothesis
  write_u8(out, state.session_tempo_hypothesis_q32.has_value() ? 1 : 0);
  write_u64(out, state.session_tempo_hypothesis_q32.value_or(kQ32One));

  // 7. Lane occupation
  write_u32(out, static_cast<uint32_t>(state.lane_occupations.size()));
  for (const auto &occ : state.lane_occupations) {
    write_u8(out, static_cast<uint8_t>(occ.lane));
    write_str(out, occ.sequence_id);
    write_u8(out, occ.priority);
    write_u32(out, occ.started_frame);
  }

  // 8. Mixer voices (positions only)
  write_u32(out, static_cast<uint32_t>(state.mixer_voices.size()));
  for (const auto &v : state.mixer_voices) {
    write_u64(out, v.key);
    write_str(out, v.asset_id);
    write_u64(out, v.native_sample_pos);
    write_u32(out, v.native_sample_rate);
    write_u32(out, v.fade_left_frames);
    write_f32(out, v.author_gain);
    write_f32(out, v.bus_gain);
    write_f32(out, v.game_gain);
    write_u8(out, v.looping ? 1 : 0);
  }

  // 9. Pack content identity
  write_str(out, state.pack_content_identity);

  const uint32_t checksum = crc32c(out.data(), out.size());
  write_u32(out, checksum);
  return out.size() <= kMaxAudioStateBytes;
}

AudioStateRestoreResult restore_audio_state_transactional(
    const uint8_t *data, const size_t len, const std::string &expected_pack_id,
    AudioStateV2 &target_state, const ChipSettingsProvider *chip_provider,
    AytherAudioStreamDetectorV2 *detector) {
  AudioStateRestoreResult res;

  auto apply_clean_fallback = [&](const RestoreOutcome outcome,
                                  const char *code) {
    AudioStateV2 clean;
    clean.pack_content_identity = expected_pack_id;
    res.outcome = outcome;
    res.clean_fallback_applied = true;
    res.error_code = code;
    res.chip_seed_result =
        request_and_seed_chip_settings(chip_provider, detector);
    clean.chip_settings = res.chip_seed_result.snapshot;
    target_state = std::move(clean);
    return res;
  };

  if (data == nullptr || len == 0) {
    return apply_clean_fallback(RestoreOutcome::missing_audio_state,
                                "STATE_MISSING_AUDIO");
  }
  if (len < 12) {
    return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                "STATE_TRUNCATED");
  }

  // Verify CRC32C before parsing payload.
  const size_t payload_len = len - 4;
  uint32_t stored_crc = 0;
  for (int i = 0; i < 4; ++i) {
    stored_crc |= static_cast<uint32_t>(data[payload_len + i]) << (i * 8);
  }
  if (crc32c(data, payload_len) != stored_crc) {
    return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                "STATE_CRC_MISMATCH");
  }

  Reader r{data, payload_len, 0};
  uint32_t magic = 0;
  uint16_t maj = 0;
  uint16_t min = 0;
  if (!r.read_u32(magic) || !r.read_u16(maj) || !r.read_u16(min) ||
      magic != kAudioStateMagic) {
    return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                "STATE_BAD_MAGIC");
  }
  if (maj != kAudioStateVersionMajor) {
    return apply_clean_fallback(RestoreOutcome::unknown_version,
                                "STATE_UNKNOWN_VERSION");
  }

  // Prepare complete copy transactionally (RF-13.2).
  AudioStateV2 staged;
  if (r.pos + 512 > r.len) {
    return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                "STATE_TRUNCATED_CHIP");
  }
  std::memcpy(staged.chip_settings.fm_regs, r.data + r.pos, 512);
  r.pos += 512;
  for (size_t i = 0; i < 4; ++i) {
    if (!r.read_u16(staged.chip_settings.psg_freq[i]))
      return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                  "STATE_BAD_PSG");
  }
  for (size_t i = 0; i < 4; ++i) {
    if (!r.read_u8(staged.chip_settings.psg_atten[i]))
      return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                  "STATE_BAD_PSG");
  }
  if (!r.read_u8(staged.chip_settings.dac_enabled) ||
      !r.read_u8(staged.chip_settings.fm_trusted_mask) ||
      !r.read_u8(staged.chip_settings.psg_trusted_mask) ||
      !r.read_u8(staged.chip_settings.dac_trusted)) {
    return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                "STATE_BAD_TRUST");
  }
  if (!validate_chip_settings(staged.chip_settings).ok) {
    return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                "STATE_INVALID_CHIP");
  }

  // 2. Reconstructed chip state
  if (!r.read_u32(staged.reconstructed_frame) ||
      !r.read_u8(staged.reconstructed_fm_mask) ||
      !r.read_u8(staged.reconstructed_psg_mask)) {
    return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                "STATE_BAD_RECON");
  }

  // 3. Recognition state
  uint32_t trk_count = 0;
  if (!r.read_u32(trk_count) || trk_count > 1024u)
    return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                "STATE_BAD_TRACKED");
  staged.tracked.resize(trk_count);
  for (auto &t : staged.tracked) {
    uint8_t is_p = 0, lane = 0, has_v = 0;
    uint32_t var_idx = 0, part_count = 0;
    if (!r.read_str(t.owner_id) || !r.read_u8(is_p) || !r.read_u8(lane) ||
        !r.read_u64(t.cursor_tick) || !r.read_str(t.active_alternative_id) ||
        !r.read_u8(has_v) || !r.read_u32(var_idx) ||
        !r.read_u64(t.measured_ratio_q32) ||
        !r.read_u32(t.pending_stability_ticks) || !r.read_u32(part_count) ||
        part_count > 64u || lane > 3u) {
      return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                  "STATE_BAD_TRACKED_ENTRY");
    }
    t.is_piece = is_p != 0;
    t.lane = static_cast<LaneKind>(lane);
    if (has_v != 0)
      t.active_variant_index = var_idx;
    t.active_part_ids.resize(part_count);
    for (uint32_t &pid : t.active_part_ids) {
      if (!r.read_u32(pid))
        return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                    "STATE_BAD_PART");
    }
  }

  // 4. Late-entry hypotheses
  uint32_t late_count = 0;
  if (!r.read_u32(late_count) || late_count > 4096u)
    return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                "STATE_BAD_LATE");
  staged.late_hypotheses.resize(late_count);
  for (auto &h : staged.late_hypotheses) {
    if (!r.read_str(h.owner_id) || !r.read_u64(h.cursor_tick) ||
        !r.read_u64(h.tempo_ratio_q32) || !r.read_u64(h.fulfilled_weight) ||
        !r.read_u32(h.distinct_instants)) {
      return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                  "STATE_BAD_LATE_ENTRY");
    }
  }

  // 5. Memories
  uint32_t mem_count = 0;
  if (!r.read_u32(mem_count) || mem_count > 1024u)
    return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                "STATE_BAD_MEM");
  staged.memories.resize(mem_count);
  for (auto &m : staged.memories) {
    uint8_t is_p = 0, lane = 0, has_corr = 0;
    if (!r.read_str(m.owner_id) || !r.read_u8(is_p) || !r.read_u8(lane) ||
        !r.read_u64(m.detention_tick) ||
        !r.read_u64(m.detention_hd_sample_pos) ||
        !r.read_u64(m.closed_frame_tick) || !r.read_u64(m.measured_ratio_q32) ||
        !r.read_u8(has_corr) || lane > 3u) {
      return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                  "STATE_BAD_MEM_ENTRY");
    }
    m.is_piece = is_p != 0;
    m.lane = static_cast<LaneKind>(lane);
    m.has_tempo_correspondence = has_corr != 0;
  }

  // 6. Session tempo hypothesis
  uint8_t has_hyp = 0;
  uint64_t hyp_q32 = kQ32One;
  if (!r.read_u8(has_hyp) || !r.read_u64(hyp_q32))
    return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                "STATE_BAD_HYP");
  if (has_hyp != 0)
    staged.session_tempo_hypothesis_q32 = hyp_q32;

  // 7. Lane occupation
  uint32_t occ_count = 0;
  if (!r.read_u32(occ_count) || occ_count > 128u)
    return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                "STATE_BAD_OCC");
  staged.lane_occupations.resize(occ_count);
  for (auto &o : staged.lane_occupations) {
    uint8_t lane = 0;
    if (!r.read_u8(lane) || !r.read_str(o.sequence_id) ||
        !r.read_u8(o.priority) || !r.read_u32(o.started_frame) || lane > 3u) {
      return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                  "STATE_BAD_OCC_ENTRY");
    }
    o.lane = static_cast<LaneKind>(lane);
  }

  // 8. Mixer voices
  uint32_t voice_count = 0;
  if (!r.read_u32(voice_count) || voice_count > 128u)
    return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                "STATE_BAD_VOICES");
  staged.mixer_voices.resize(voice_count);
  for (auto &v : staged.mixer_voices) {
    uint8_t looping = 0;
    if (!r.read_u64(v.key) || !r.read_str(v.asset_id) ||
        !r.read_u64(v.native_sample_pos) || !r.read_u32(v.native_sample_rate) ||
        !r.read_u32(v.fade_left_frames) || !r.read_f32(v.author_gain) ||
        !r.read_f32(v.bus_gain) || !r.read_f32(v.game_gain) ||
        !r.read_u8(looping)) {
      return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                  "STATE_BAD_VOICE_ENTRY");
    }
    v.looping = looping != 0;
  }

  // 9. Pack content identity
  if (!r.read_str(staged.pack_content_identity) || r.pos != r.len) {
    return apply_clean_fallback(RestoreOutcome::corrupted_crc_or_format,
                                "STATE_BAD_PACK_ID");
  }
  if (staged.pack_content_identity != expected_pack_id) {
    return apply_clean_fallback(RestoreOutcome::pack_mismatch,
                                "STATE_PACK_MISMATCH");
  }

  // Atomic commit of prepared state and detector seeding.
  if (detector != nullptr) {
    (void)ayther_audio_stream_v2_seed_chip(detector, &staged.chip_settings);
  }
  target_state = std::move(staged);
  res.outcome = RestoreOutcome::restored;
  return res;
}

void AudioSessionLifecycle::set_rewinding(const bool rewinding) {
  if (rewinding_ && !rewinding) {
    pending_resume_fade_ms_ = 5; // RF-13.4
  }
  rewinding_ = rewinding;
}

void AudioSessionLifecycle::set_speed(const float multiplier) {
  const bool now_one = std::fabs(multiplier - 1.0f) < 0.001f;
  if (!speed_is_one_ && now_one) {
    pending_resume_fade_ms_ = 5; // RF-13.6
  }
  speed_is_one_ = now_one;
}

void AudioSessionLifecycle::on_game_reset() {
  // RF-13.5 + regla 15: discard all audio state & session tempo hypothesis,
  // 5 ms fade out, keep one-time session warnings (`warned_ids`).
  const std::string pack_id = state.pack_content_identity;
  state = AudioStateV2{};
  state.pack_content_identity = pack_id;
  session_tempo.confirmed_ratio_q32.reset();
  pending_resume_fade_ms_ = 5;
}

void AudioSessionLifecycle::on_pack_changed(
    const std::string &new_pack_identity) {
  // RF-13.7: discard all audio state AND start a new session.
  state = AudioStateV2{};
  state.pack_content_identity = new_pack_identity;
  session_tempo.reset_all();
  pending_resume_fade_ms_ = 0;
}

} // namespace ayther::audio_recognition
