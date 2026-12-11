#include "frame_obs_fixture/frame_obs_fixture.hpp"

#include <array>
#include <cstdio>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char *message) {
    if (!condition) {
        ++failures;
    }
    std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

std::array<std::uint8_t, 32> make_solid_tile(std::uint8_t nibble) {
    std::array<std::uint8_t, 32> bytes{};
    const std::uint8_t packed = static_cast<std::uint8_t>((nibble << 4) | (nibble & 0x0F));
    bytes.fill(packed);
    return bytes;
}

} // namespace

int main() {
    using ayther::test::FrameObsFixture;
    using ayther::test::VideoWidthMode;

    FrameObsFixture fixture;
    fixture.set_mode(VideoWidthMode::H40)
        .set_window(0, 0, 320, 32);

    const auto tile_a = make_solid_tile(1);
    const auto tile_b = make_solid_tile(2);

    fixture.add_cell(0, 10, tile_a, 0, false, false, 16, 40)
        .add_cell(0, 11, tile_b, 1, true, false, 24, 40)
        .add_cell(1, 12, tile_a, 2, false, true, 32, 48)
        .add_cell(1, 13, tile_b, 3, true, true, 40, 48);

    std::vector<std::uint8_t> sprite_2x2(4 * 32, 0x33);
    std::vector<std::uint8_t> sprite_1x2(2 * 32, 0x55);
    fixture.add_sprite(2, 2, sprite_2x2, false, false, 100, 120)
        .add_sprite(1, 2, sprite_1x2, true, false, 140, 128);

    const auto &obs = fixture.build();
    check(obs.mode == VideoWidthMode::H40 && obs.active_width() == 320,
          "H40 mode reports 320px active width");
    check(obs.window.width == 320 && obs.window.height == 32,
          "window rectangle is preserved");
    check(obs.cells.size() == 4, "frame contains 4 cells");
    check(obs.sprites.size() == 2, "frame contains 2 sprites");

    int cell_count = 0;
    for (const auto &cell : obs.cells) {
        ++cell_count;
        check(cell.pattern >= 10 && cell.palette < 4, "cell has valid pattern and palette");
    }
    check(cell_count == 4, "traversed all 4 cells");

    int sprite_count = 0;
    for (const auto &sprite : obs.sprites) {
        ++sprite_count;
        check(sprite.tile_bytes.size() ==
                  static_cast<std::size_t>(sprite.width_tiles) * sprite.height_tiles * 32,
              "sprite tile byte count matches dimensions");
    }
    check(sprite_count == 2, "traversed all 2 sprites");

    FrameObsFixture h32_fixture;
    h32_fixture.set_mode(VideoWidthMode::H32);
    check(h32_fixture.build().active_width() == 256,
          "H32 mode reports 256px active width");

    const auto real_obs = fixture.build_frame_observation();
    check(real_obs.mode.h40 && real_obs.mode.active_width == 320,
          "FrameObservation preserves H40 active width");
    check(real_obs.cells.size() == 4, "FrameObservation preserves 4 cells");
    check(real_obs.cells[0].content_hash != 0 && real_obs.cells[0].visible,
          "FrameObservation computes v2 cell hash and visibility");
    check(real_obs.sprites.size() == 2 && real_obs.sprites[0].content_hash != 0 &&
              real_obs.sprites[0].drawn,
          "FrameObservation computes v2 sprite hash and drawn state");

    return failures == 0 ? 0 : 1;
}
