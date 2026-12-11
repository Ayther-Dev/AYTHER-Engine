#pragma once

#include "ayther_core_ffi.h"
#include "session/frame_observation.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace ayther::test {

enum class VideoWidthMode : std::uint8_t {
    H32 = 0,
    H40 = 1,
};

struct WindowRect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

struct SyntheticCell {
    std::uint8_t plane = 0; // 0 = Plane A, 1 = Plane B
    std::uint16_t pattern = 0;
    std::array<std::uint8_t, 32> tile_bytes{};
    std::uint8_t palette = 0; // 0..3
    bool h_flip = false;
    bool v_flip = false;
    int plane_x = 0;  // cell coordinate in plane
    int plane_y = 0;  // cell coordinate in plane
    int screen_x = 0; // pixel coordinate on screen
    int screen_y = 0; // pixel coordinate on screen
    bool deformed = false;
};

struct SyntheticSprite {
    std::uint8_t slot = 0;
    std::uint8_t width_tiles = 1;  // 1..4
    std::uint8_t height_tiles = 1; // 1..4
    std::vector<std::uint8_t> tile_bytes; // 32 * width_tiles * height_tiles
    bool h_flip = false;
    bool v_flip = false;
    int screen_x = 0;
    int screen_y = 0;
    std::uint8_t palette = 0;
};

struct SyntheticFrameObservation {
    VideoWidthMode mode = VideoWidthMode::H40;
    int active_height = 224;
    WindowRect window{};
    std::vector<SyntheticCell> cells;
    std::vector<SyntheticSprite> sprites;

    [[nodiscard]] int active_width() const noexcept {
        return mode == VideoWidthMode::H32 ? 256 : 320;
    }
};

class FrameObsFixture {
  public:
    FrameObsFixture &set_mode(VideoWidthMode mode, int active_height = 224) {
        obs_.mode = mode;
        obs_.active_height = active_height;
        return *this;
    }

    FrameObsFixture &set_window(int x, int y, int width, int height) {
        obs_.window = WindowRect{x, y, width, height};
        return *this;
    }

    FrameObsFixture &add_cell(const SyntheticCell &cell) {
        obs_.cells.push_back(cell);
        return *this;
    }

    FrameObsFixture &add_cell(std::uint8_t plane, std::uint16_t pattern,
                              std::span<const std::uint8_t, 32> tile_bytes,
                              std::uint8_t palette, bool h_flip, bool v_flip,
                              int screen_x, int screen_y) {
        SyntheticCell cell{};
        cell.plane = plane;
        cell.pattern = pattern;
        std::copy(tile_bytes.begin(), tile_bytes.end(), cell.tile_bytes.begin());
        cell.palette = palette;
        cell.h_flip = h_flip;
        cell.v_flip = v_flip;
        cell.plane_x = screen_x / 8;
        cell.plane_y = screen_y / 8;
        cell.screen_x = screen_x;
        cell.screen_y = screen_y;
        obs_.cells.push_back(cell);
        return *this;
    }

    FrameObsFixture &add_sprite(const SyntheticSprite &sprite) {
        obs_.sprites.push_back(sprite);
        return *this;
    }

    FrameObsFixture &add_sprite(std::uint8_t width_tiles, std::uint8_t height_tiles,
                                std::span<const std::uint8_t> tile_bytes,
                                bool h_flip, bool v_flip,
                                int screen_x, int screen_y,
                                std::uint8_t palette = 0) {
        SyntheticSprite sprite{};
        sprite.slot = static_cast<std::uint8_t>(obs_.sprites.size());
        sprite.width_tiles = width_tiles;
        sprite.height_tiles = height_tiles;
        sprite.tile_bytes.assign(tile_bytes.begin(), tile_bytes.end());
        sprite.h_flip = h_flip;
        sprite.v_flip = v_flip;
        sprite.screen_x = screen_x;
        sprite.screen_y = screen_y;
        sprite.palette = palette;
        obs_.sprites.push_back(std::move(sprite));
        return *this;
    }

    [[nodiscard]] const SyntheticFrameObservation &build() const noexcept {
        return obs_;
    }

    [[nodiscard]] SyntheticFrameObservation take() {
        return std::move(obs_);
    }

    [[nodiscard]] ayther::session::FrameObservation
    build_frame_observation() const {
        ayther::session::FrameObservation out{};
        out.mode.h40 = (obs_.mode == VideoWidthMode::H40);
        out.mode.active_width = obs_.active_width();
        out.mode.active_height = obs_.active_height;
        out.mode.total_lines = obs_.active_height;
        out.window = ayther::session::WindowRect{
            obs_.window.x, obs_.window.y, obs_.window.width, obs_.window.height};

        out.cells.reserve(obs_.cells.size());
        for (const auto &src : obs_.cells) {
            ayther::session::ObservedCellV2 dst{};
            dst.content_hash =
                ayther_plane_cell_content_hash_v2(src.tile_bytes.data());
            dst.pattern = src.pattern;
            dst.plane = src.plane;
            dst.palette = src.palette;
            dst.h_flip = src.h_flip;
            dst.v_flip = src.v_flip;
            dst.plane_x = src.plane_x;
            dst.plane_y = src.plane_y;
            dst.screen_x = src.screen_x;
            dst.screen_y = src.screen_y;
            dst.deformed = src.deformed;
            dst.transparent =
                (src.pattern == 0) ||
                ayther_is_pattern_transparent(src.tile_bytes.data());
            if (dst.transparent) {
                dst.visible = false;
                dst.visibility_reason =
                    ayther::session::CellVisibilityReason::Transparent;
            } else if (!ayther::session::is_cell_in_active_area(
                           dst.screen_x, dst.screen_y, out.mode)) {
                dst.visible = false;
                dst.visibility_reason =
                    ayther::session::CellVisibilityReason::OffScreen;
            } else if (dst.plane == 0 &&
                       out.window.overlaps(dst.screen_x, dst.screen_y, 8, 8)) {
                dst.visible = false;
                dst.visibility_reason =
                    ayther::session::CellVisibilityReason::Window;
            } else {
                dst.visible = true;
                dst.visibility_reason =
                    ayther::session::CellVisibilityReason::Visible;
            }
            out.cells.push_back(dst);
        }

        out.sprites.reserve(obs_.sprites.size());
        for (const auto &src : obs_.sprites) {
            ayther::session::ObservedSpriteV2 dst{};
            const std::uint32_t byte_count =
                static_cast<std::uint32_t>(src.tile_bytes.size());
            dst.content_hash = ayther_sprite_pattern_hash_v2(
                src.tile_bytes.data(), byte_count, src.width_tiles,
                src.height_tiles);
            dst.slot = src.slot;
            dst.chain_pos = src.slot;
            dst.width_tiles = src.width_tiles;
            dst.height_tiles = src.height_tiles;
            dst.palette = src.palette;
            dst.h_flip = src.h_flip;
            dst.v_flip = src.v_flip;
            dst.screen_x = src.screen_x;
            dst.screen_y = src.screen_y;
            dst.transparent =
                ayther_is_sprite_transparent(src.tile_bytes.data(), byte_count);
            dst.drawn = !dst.transparent &&
                        src.screen_y < out.mode.active_height &&
                        (src.screen_y + static_cast<int>(src.height_tiles) * 8) >
                            0;
            out.sprites.push_back(dst);
        }
        return out;
    }

  private:
    SyntheticFrameObservation obs_{};
};

} // namespace ayther::test
