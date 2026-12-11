#include "ayther_core_ffi.h"
#include "log.h"
#include "session/emulation_observer.h"
#include "session/frame_observation.h"
#include "session/parsed_sprite_join.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using ayther::ObservationFn;
using ayther::ObservationInfo;
using ayther::ObservationSource;
using ayther::session::EmulationObserver;
using ayther::session::SpriteExcuseReason;
using ayther::session::VideoMode;

int failures = 0;

void check(bool condition, const char *message) {
  if (!condition) {
    ++failures;
  }
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

void append_sprite_record(std::vector<std::uint8_t> &out, std::uint16_t yr,
                          std::uint16_t xr, std::uint16_t attr, std::uint8_t w,
                          std::uint8_t h, std::uint8_t sat_idx,
                          std::uint8_t chain_pos) {
  ayther_sprite_v1 s{};
  s.yr = yr;
  s.xr = xr;
  s.attr = attr;
  s.w = w;
  s.h = h;
  s.sat_idx = sat_idx;
  s.chain_pos = chain_pos;
  const auto bytes = ayther::session::parsed_sprite_le_bytes(s);
  out.insert(out.end(), bytes.begin(), bytes.end());
}

class MockSpriteOutcomeSource final : public ObservationSource {
public:
  explicit MockSpriteOutcomeSource(bool with_outcome_cap)
      : with_outcome_cap_(with_outcome_cap) {
    info_.abi_version = AYTHER_ABI_VERSION_LATEST;
    info_.capabilities = with_outcome_cap_ ? AYTHER_CAP_SPRITE_OUTCOME_V1 : 0U;
    info_.region_info_size = sizeof(ayther_region_info_v1);
    info_.frame_snapshot_size = sizeof(ayther_frame_snapshot_v1);
    info_.sprite_size = sizeof(ayther_sprite_v1);
    outcomes_.fill(0);
    outcomes_[0] = AYTHER_SPR_OUT_PARSED | AYTHER_SPR_OUT_DRAWN;
    outcomes_[1] = AYTHER_SPR_OUT_PARSED | AYTHER_SPR_OUT_DROP_LINE;
    outcomes_[2] = AYTHER_SPR_OUT_PARSED | AYTHER_SPR_OUT_DROP_PIXEL;
    outcomes_[3] = AYTHER_SPR_OUT_PARSED | AYTHER_SPR_OUT_MASKED_X0;
  }

  const ObservationInfo *observation_info() const override { return &info_; }
  bool provides(ObservationFn fn) const override {
    return fn == ObservationFn::query_region ||
           fn == ObservationFn::read_region ||
           fn == ObservationFn::capture_snapshot;
  }

  std::int32_t query_region(std::uint32_t region_id,
                            ayther_region_info_v1 *out,
                            std::uint32_t out_size) const override {
    if (out == nullptr || out_size < sizeof(ayther_region_info_v1)) {
      return AYTHER_STATUS_BUFFER_TOO_SMALL;
    }
    if (region_id == AYTHER_REGION_SPRITE_OUTCOME && with_outcome_cap_) {
      *out = ayther_region_info_v1{};
      out->struct_size = sizeof(ayther_region_info_v1);
      out->region_id = AYTHER_REGION_SPRITE_OUTCOME;
      out->byte_size = static_cast<std::uint32_t>(outcomes_.size());
      out->element_size = 1;
      out->capacity = static_cast<std::uint32_t>(outcomes_.size());
      return AYTHER_STATUS_OK;
    }
    return AYTHER_STATUS_UNSUPPORTED;
  }

  std::int32_t read_region(std::uint32_t region_id, std::uint32_t offset,
                           void *out, std::uint32_t byte_count,
                           std::uint64_t expected_generation,
                           std::uint64_t *actual_generation) const override {
    if (actual_generation != nullptr) {
      *actual_generation = generation_;
    }
    if (expected_generation != AYTHER_GENERATION_ANY &&
        expected_generation != generation_) {
      return AYTHER_STATUS_STALE_GENERATION;
    }
    if (region_id == AYTHER_REGION_SPRITE_OUTCOME && with_outcome_cap_) {
      if (offset + byte_count > outcomes_.size()) {
        return AYTHER_STATUS_INVALID_ARGUMENT;
      }
      std::memcpy(out, outcomes_.data() + offset, byte_count);
      return AYTHER_STATUS_OK;
    }
    return AYTHER_STATUS_UNSUPPORTED;
  }

  std::int32_t write_control(std::uint32_t, std::uint32_t, const void *,
                             std::uint32_t, std::uint64_t,
                             std::uint64_t *) const override {
    return AYTHER_STATUS_UNSUPPORTED;
  }

  std::int32_t capture_snapshot(ayther_frame_snapshot_v1 *out,
                                std::uint32_t out_size) const override {
    if (out == nullptr || out_size < sizeof(ayther_frame_snapshot_v1)) {
      return AYTHER_STATUS_BUFFER_TOO_SMALL;
    }
    *out = ayther_frame_snapshot_v1{};
    out->struct_size = sizeof(ayther_frame_snapshot_v1);
    out->snapshot_generation = generation_;
    out->frame_generation = generation_;
    return AYTHER_STATUS_OK;
  }

  std::int32_t recompose_frame(std::uint16_t *, std::uint32_t, std::uint32_t,
                               std::uint32_t *,
                               std::uint32_t *) const override {
    return AYTHER_STATUS_UNSUPPORTED;
  }
  std::int32_t poll_audio_events(ayther_audio_event_v1 *, std::uint32_t,
                                 std::uint32_t *) const override {
    return AYTHER_STATUS_UNSUPPORTED;
  }
  std::int32_t get_audio_transport_stats(ayther_audio_transport_stats_v1 *,
                                         std::uint32_t) const override {
    return AYTHER_STATUS_UNSUPPORTED;
  }
  std::int32_t get_subscriptions(ayther_subscription_state_v1 *,
                                 std::uint32_t) const override {
    return AYTHER_STATUS_UNSUPPORTED;
  }
  std::int32_t set_subscriptions(std::uint32_t) const override {
    return AYTHER_STATUS_UNSUPPORTED;
  }
  std::int32_t poll_frame_delta(ayther_frame_delta_v1 *,
                                std::uint32_t) const override {
    return AYTHER_STATUS_UNSUPPORTED;
  }
  std::int32_t get_recompose_stats(ayther_recompose_stats_v1 *,
                                   std::uint32_t) const override {
    return AYTHER_STATUS_UNSUPPORTED;
  }
  std::int32_t recompose_multilayer(std::uint16_t *, std::uint16_t *,
                                    std::uint16_t *, std::uint16_t *,
                                    std::uint16_t *, std::uint32_t,
                                    std::uint32_t, std::uint32_t *,
                                    std::uint32_t *) const override {
    return AYTHER_STATUS_UNSUPPORTED;
  }
  std::int32_t frame_delta_since(std::uint64_t, ayther_frame_delta_v1 *,
                                 std::uint32_t) const override {
    return AYTHER_STATUS_UNSUPPORTED;
  }

  void advance_frame() { ++generation_; }

private:
  bool with_outcome_cap_ = false;
  ObservationInfo info_{};
  std::uint64_t generation_ = 1;
  std::array<std::uint8_t, AYTHER_SPRITE_SAT_SLOTS> outcomes_{};
};

void test_sprite_metadata_and_transparency() {
  std::vector<std::uint8_t> vram(0x10000, 0);
  // Pattern 2 (2x2 tiles = 128 bytes) filled with non-zero bytes
  std::fill_n(vram.data() + 2 * 32, 4 * 32, 0x44);
  // Pattern 10 (1x1 tile = 32 bytes) all zero -> transparent

  std::vector<std::uint8_t> parsed;
  // Sprite 0: pattern 2, palette 3, hflip=1, vflip=0, pos (160, 140) -> screen (32, 12)
  const std::uint16_t attr0 = static_cast<std::uint16_t>(2U | (1U << 11U) | (3U << 13U));
  append_sprite_record(parsed, 140, 160, attr0, 2, 2, 7, 0);
  // Sprite 1: pattern 10 (zero bytes)
  append_sprite_record(parsed, 148, 176, 10U, 1, 1, 8, 1);

  VideoMode mode{true, 320, 224, 224};
  const auto sprites =
      ayther::session::build_observed_sprites_v2(parsed, vram, mode, false, {});
  check(sprites.size() == 2, "built 2 observed sprites");

  const std::uint64_t expected_hash =
      ayther_sprite_pattern_hash_v2(vram.data() + 2 * 32, 4 * 32, 2, 2);
  check(sprites[0].content_hash == expected_hash &&
            sprites[0].width_tiles == 2 && sprites[0].height_tiles == 2 &&
            sprites[0].h_flip && !sprites[0].v_flip &&
            sprites[0].palette == 3 && sprites[0].screen_x == 32 &&
            sprites[0].screen_y == 12 && sprites[0].slot == 7 &&
            sprites[0].chain_pos == 0 && !sprites[0].transparent,
        "sprite 0 carries v2 hash, size, flips, palette, coords, slot, chain");
  check(sprites[1].transparent, "all-zero sprite pattern is marked transparent (R-3)");
}

void test_drawn_rows_line_limits_f6() {
  std::vector<std::uint8_t> vram(0x10000, 0x11);
  // 21 sprites on line y=20 (yr=148) in H40 -> 20 drawn, 21st not drawn
  std::vector<std::uint8_t> parsed_h40;
  for (std::uint8_t i = 0; i < 21; ++i) {
    append_sprite_record(parsed_h40, 148, static_cast<std::uint16_t>(128 + i * 8),
                         1U, 1, 1, i, i);
  }
  const auto h40_sprites = ayther::session::build_observed_sprites_v2(
      parsed_h40, vram, VideoMode{true, 320, 224, 224}, false, {});
  int h40_drawn = 0;
  for (std::size_t i = 0; i < 20; ++i) {
    if (h40_sprites[i].drawn) {
      ++h40_drawn;
    }
  }
  check(h40_drawn == 20 && !h40_sprites[20].drawn,
        "F-6: H40 draws 20 sprites on a line and drops the 21st");

  // 17 sprites on line y=20 in H32 -> 16 drawn, 17th not drawn
  std::vector<std::uint8_t> parsed_h32;
  for (std::uint8_t i = 0; i < 17; ++i) {
    append_sprite_record(parsed_h32, 148, static_cast<std::uint16_t>(128 + i * 8),
                         1U, 1, 1, i, i);
  }
  const auto h32_sprites = ayther::session::build_observed_sprites_v2(
      parsed_h32, vram, VideoMode{false, 256, 224, 224}, false, {});
  int h32_drawn = 0;
  for (std::size_t i = 0; i < 16; ++i) {
    if (h32_sprites[i].drawn) {
      ++h32_drawn;
    }
  }
  check(h32_drawn == 16 && !h32_sprites[16].drawn,
        "F-6: H32 draws 16 sprites on a line and drops the 17th");
}

void test_outcome_translation_f7() {
  using ayther::session::excuse_reason_from_outcome;
  check(excuse_reason_from_outcome(AYTHER_SPR_OUT_PARSED |
                                   AYTHER_SPR_OUT_DROP_LINE) ==
            SpriteExcuseReason::DropLine,
        "F-7: !DRAWN + DROP_LINE -> DropLine");
  check(excuse_reason_from_outcome(AYTHER_SPR_OUT_PARSED |
                                   AYTHER_SPR_OUT_DROP_PIXEL) ==
            SpriteExcuseReason::DropPixel,
        "F-7: !DRAWN + DROP_PIXEL -> DropPixel");
  check(excuse_reason_from_outcome(AYTHER_SPR_OUT_PARSED |
                                   AYTHER_SPR_OUT_MASKED_X0) ==
            SpriteExcuseReason::MaskedX0,
        "F-7: !DRAWN + MASKED_X0 -> MaskedX0");
  check(excuse_reason_from_outcome(AYTHER_SPR_OUT_PARSED |
                                   AYTHER_SPR_OUT_DRAWN |
                                   AYTHER_SPR_OUT_DROP_LINE) ==
            SpriteExcuseReason::None,
        "F-7: DRAWN sprite is never excused even if DROP_LINE is set");
  check(excuse_reason_from_outcome(AYTHER_SPR_OUT_PARSED |
                                   AYTHER_SPR_OUT_SUPPRESSED) ==
            SpriteExcuseReason::None,
        "F-7: SUPPRESSED sprite is not excused");

  // Without SPRITE_OUTCOME, no sprite is ever excused
  std::vector<std::uint8_t> vram(0x10000, 0x22);
  std::vector<std::uint8_t> parsed;
  append_sprite_record(parsed, 148, 140, 1U, 1, 1, 1, 0);
  const auto no_out = ayther::session::build_observed_sprites_v2(
      parsed, vram, VideoMode{true, 320, 224, 224}, false, {});
  check(!no_out[0].has_outcome && !no_out[0].excused,
        "without SPRITE_OUTCOME, excused is always false");
}

void test_observer_sprite_outcome_and_log_once_e9() {
  // 1) With capability: reads SPRITE_OUTCOME per slot
  MockSpriteOutcomeSource with_cap(true);
  EmulationObserver obs_with;
  obs_with.refresh(with_cap);
  const auto view = obs_with.sprite_outcome(with_cap);
  check(view.available && view.data != nullptr &&
            view.count == AYTHER_SPRITE_SAT_SLOTS &&
            (view.data[1] & AYTHER_SPR_OUT_DROP_LINE) != 0,
        "EmulationObserver::sprite_outcome reads SPRITE_OUTCOME when capable");

  // 2) Without capability across 100 frames: unavailable and logs ONCE (E-9)
  static std::vector<std::string> warnings;
  warnings.clear();
  ayther::log::set_sink([](const ayther::log::Record &record) {
    if (record.message.find("sprite outcome unavailable") != std::string::npos) {
      warnings.emplace_back(record.message);
    }
  });

  MockSpriteOutcomeSource without_cap(false);
  EmulationObserver obs_without;
  bool any_available = false;
  for (int f = 0; f < 100; ++f) {
    obs_without.refresh(without_cap);
    const auto missing = obs_without.sprite_outcome(without_cap);
    if (missing.available) {
      any_available = true;
    }
    without_cap.advance_frame();
  }
  ayther::log::set_sink(nullptr);

  check(!any_available,
        "without capability, sprite_outcome is never available");
  check(warnings.size() == 1 &&
            warnings[0] == "sprite outcome unavailable: line-drop tolerance disabled",
        "E-9: logs 'sprite outcome unavailable: line-drop tolerance disabled' once in 100 frames");
}

} // namespace

int main() {
  test_sprite_metadata_and_transparency();
  test_drawn_rows_line_limits_f6();
  test_outcome_translation_f7();
  test_observer_sprite_outcome_and_log_once_e9();
  return failures == 0 ? 0 : 1;
}
