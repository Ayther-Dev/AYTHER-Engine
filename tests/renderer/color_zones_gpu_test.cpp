// Spec 018, PT-4 (DT-2, DT-3, acceptance criterion 2), on a GPU.
//
// One image, one tint mask and one zone file give an enemy in three colours:
// each colour is a list of numbers applied while drawing. Every pixel is
// compared with the same change done on the CPU. Synthetic images, no ROM or
// pack. What does not adjust anything keeps the previous shaders, so it must
// give the same bytes as a replacement that knows nothing of zones.
#include <ayther/ayther_layers.h>
#include <ayther/ayther_renderer.h>
#include <ayther/ayther_session.h>

#include "vulkan_test_context.h"

#include <SDL3/SDL.h>
#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool condition, const std::string &message) {
  if (!condition)
    ++failures;
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message.c_str());
}

constexpr std::uint32_t kW = 320;
constexpr std::uint32_t kH = 240; // what a view without frame is
constexpr int kSize = 40;         // 5 strips of 8 px
constexpr int kStrip = 8;

using Rgb = std::array<double, 3>;
using Zones = std::array<AytherColorAdjust, 4>;

// One strip per zone (red, green, blue, black) and a soft edge: half red and
// half rest. The mask lets the tint through in the upper half only.
constexpr std::array<std::array<int, 3>, 5> kImage{{{200, 60, 40},
                                                    {40, 160, 90},
                                                    {90, 80, 220},
                                                    {150, 140, 60},
                                                    {120, 90, 30}}};
constexpr std::array<std::array<int, 3>, 5> kZones{
    {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {0, 0, 0}, {128, 0, 0}}};
constexpr int kMaskRow = kSize / 2;

/// Hue, saturation and brightness change, written from the definition and not
/// from the shader.
Rgb adjust(const Rgb &c, const AytherColorAdjust &a) {
  const double hi = std::max({c[0], c[1], c[2]});
  const double lo = std::min({c[0], c[1], c[2]});
  const double d = hi - lo;
  double h = 0.0; // degrees
  if (d > 0.0) {
    if (hi == c[0])
      h = 60.0 * (c[1] - c[2]) / d;
    else if (hi == c[1])
      h = 60.0 * (c[2] - c[0]) / d + 120.0;
    else
      h = 60.0 * (c[0] - c[1]) / d + 240.0;
  }
  h = std::fmod(h + a.hue + 720.0, 360.0);
  const double s =
      std::min(1.0, (hi > 0.0 ? d / hi : 0.0) * (1.0 + a.sat / 100.0));
  const double v = std::min(1.0, hi * (1.0 + a.val / 100.0));
  const double chroma = v * s;
  const double x = chroma * (1.0 - std::fabs(std::fmod(h / 60.0, 2.0) - 1.0));
  Rgb out{};
  switch (static_cast<int>(h / 60.0) % 6) {
  case 0:
    out = {chroma, x, 0};
    break;
  case 1:
    out = {x, chroma, 0};
    break;
  case 2:
    out = {0, chroma, x};
    break;
  case 3:
    out = {0, x, chroma};
    break;
  case 4:
    out = {x, 0, chroma};
    break;
  default:
    out = {chroma, 0, x};
    break;
  }
  for (double &k : out)
    k += v - chroma;
  return out;
}

struct Look {
  Zones zone{};
  bool zones = true;
  bool mask = false;
  std::uint8_t flip = 0;
  std::array<std::uint8_t, 3> tint{64, 64, 64}; // Q2.6
};

Rgb expected(const Look &k, int x, int y) {
  if ((k.flip & 1U) != 0)
    x = kSize - 1 - x;
  if ((k.flip & 2U) != 0)
    y = kSize - 1 - y;
  const std::size_t strip = static_cast<std::size_t>(x / kStrip);
  Rgb c{};
  for (std::size_t i = 0; i < 3; ++i)
    c[i] = kImage[strip][i] / 255.0;
  std::array<double, 4> w{0, 0, 0, 1};
  if (k.zones)
    for (std::size_t i = 0; i < 3; ++i) {
      w[i] = kZones[strip][i] / 255.0;
      w[3] -= w[i];
    }
  Rgb mixed{};
  for (std::size_t z = 0; z < 4; ++z) {
    const Rgb a = adjust(c, k.zone[z]);
    for (std::size_t i = 0; i < 3; ++i)
      mixed[i] += w[z] * a[i];
  }
  Rgb t{};
  for (std::size_t i = 0; i < 3; ++i)
    t[i] = k.tint[i] / 64.0;
  const double luma = 0.299 * t[0] + 0.587 * t[1] + 0.114 * t[2];
  const bool tinted = !k.mask || y < kMaskRow;
  for (std::size_t i = 0; i < 3; ++i)
    mixed[i] = std::clamp(mixed[i] * (tinted ? t[i] : luma), 0.0, 1.0) * 255.0;
  return mixed;
}

bool write_png(const std::string &path,
               const std::array<std::array<int, 3>, 5> &strips) {
  std::vector<std::uint8_t> px;
  for (int y = 0; y < kSize; ++y)
    for (int x = 0; x < kSize; ++x)
      for (const int v : strips[static_cast<std::size_t>(x / kStrip)])
        px.push_back(static_cast<std::uint8_t>(v));
  return stbi_write_png(path.c_str(), kSize, kSize, 3, px.data(), kSize * 3) !=
         0;
}

} // namespace

int main() try {
  std::printf("=== color_zones_gpu_test (spec 018 PT-4) ===\n");
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path dir = fs::temp_directory_path() / "ayther_color_zones";
  fs::create_directories(dir, ec);
  const std::string image = (dir / "enemy.png").string();
  const std::string zones = (dir / "zones.png").string();
  const std::string mask = (dir / "mask.png").string();
  const std::string broken = (dir / "broken.png").string();
  std::vector<std::uint8_t> m;
  for (int i = 0; i < kSize * kSize; ++i)
    m.push_back(i / kSize < kMaskRow ? 255 : 0);
  if (!write_png(image, kImage) || !write_png(zones, kZones) ||
      stbi_write_png(mask.c_str(), kSize, kSize, 1, m.data(), kSize) == 0) {
    std::fprintf(stderr, "[FAIL] cannot write the images\n");
    return 1;
  }
  std::ofstream(broken, std::ios::binary) << "not an image";

  if (!SDL_Init(SDL_INIT_VIDEO)) {
    std::fprintf(stderr, "[FAIL] SDL_Init\n");
    return 1;
  }
  SDL_Window *window = SDL_CreateWindow("color_zones_gpu_test", 64, 64,
                                        SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN);
  VulkanTestContext ctx;
  ayther::AytherRenderer renderer;
  const std::string shaders = std::string(AYTHER_SOURCE_DIR) + "/shaders/";
  if (window == nullptr || !ctx.init(window) ||
      !renderer.init(ctx, kW, kH, shaders.c_str()) ||
      !renderer.readback_init(ctx)) {
    std::fprintf(stderr, "[FAIL] renderer (shaders in %s)\n", shaders.c_str());
    return 1;
  }
  AytherLayerStack stack;
  for (const AytherLayer &l : stack.layers())
    (void)stack.set_visible(l.id, l.kind == AytherLayerKind::SpritesHd);

  // Draws the looks side by side and returns each one's pixels (RGB).
  using Shot = std::vector<std::array<std::uint8_t, 3>>;
  const auto draw = [&](const std::vector<Look> &looks,
                        const std::string &zone_file) {
    std::vector<AytherSpriteSub> subs(looks.size());
    std::vector<std::uint8_t> flips;
    std::vector<std::uint8_t> tint;
    for (std::size_t i = 0; i < looks.size(); ++i) {
      AytherSpriteSub &s = subs[i];
      const Look &k = looks[i];
      std::snprintf(s.asset_path, sizeof(s.asset_path), "%s", image.c_str());
      if (k.mask)
        std::snprintf(s.mask_path, sizeof(s.mask_path), "%s", mask.c_str());
      if (k.zones)
        std::snprintf(s.zones_path, sizeof(s.zones_path), "%s",
                      zone_file.c_str());
      std::copy(k.zone.begin(), k.zone.end(), s.zone);
      s.screen_x = static_cast<std::int16_t>(8 + i * (kSize + 8));
      s.screen_y = 16;
      s.w_px = s.h_px = kSize;
      s.w_tiles = s.h_tiles = kSize / 8;
      s.palette = s.synth_pal = 0xFF;
      s.uw = s.vh = 1.0F;
      flips.push_back(k.flip);
      tint.insert(tint.end(), k.tint.begin(), k.tint.end());
    }
    ayther::FrameView fv{};
    fv.sprite_subs = subs.data();
    fv.sprite_sub_count = static_cast<std::uint32_t>(subs.size());
    fv.sprite_sub_flips = flips.data();
    fv.sprite_sub_tint = tint.data();
    // The mask keeps its asynchronous load, as before zones: a few frames.
    const std::uint8_t *px = nullptr;
    for (int i = 0; i < 30; ++i) {
      px = renderer.export_frame(ctx, fv, nullptr, true, &stack);
      SDL_Delay(2);
    }
    std::vector<Shot> out(looks.size());
    for (std::size_t i = 0; px != nullptr && i < looks.size(); ++i)
      for (int y = 0; y < kSize; ++y)
        for (int x = 0; x < kSize; ++x) {
          const std::uint8_t *p =
              px + ((static_cast<std::size_t>(subs[i].screen_y) + y) * kW +
                    static_cast<std::size_t>(subs[i].screen_x) + x) *
                       4;
          out[i].push_back({p[2], p[1], p[0]});
        }
    return out;
  };
  const auto worst = [](const Shot &got, const Look &k) {
    double w = got.size() == static_cast<std::size_t>(kSize) * kSize ? 0 : 255;
    for (std::size_t i = 0; i < got.size(); ++i) {
      const Rgb e =
          expected(k, static_cast<int>(i) % kSize, static_cast<int>(i) / kSize);
      for (std::size_t c = 0; c < 3; ++c)
        w = std::max(w, std::fabs(got[i][c] - e[c]));
    }
    return w;
  };
  const auto matches = [&](const Shot &got, const Look &k,
                           const std::string &what) {
    const double w = worst(got, k);
    check(w <= 1.6, what + " (worst channel off by " + std::to_string(w) + ")");
  };

  // 1. Criterion 2: three colours, one image, one mask, one zone file.
  {
    Look a;
    a.zone = {{{120, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}}};
    Look b;
    b.zone = {{{-90, 40, -30}, {60, -50, 20}, {0, 0, 0}, {0, 0, 0}}};
    Look c;
    c.zone = {{{180, -100, 0}, {0, 100, 100}, {-45, 0, -100}, {30, 10, 10}}};
    a.mask = b.mask = c.mask = true;
    const auto got = draw({a, b, c}, zones);
    matches(got[0], a, "first colour");
    matches(got[1], b, "second colour");
    matches(got[2], c, "third colour");
    check(got[0] != got[1] && got[1] != got[2] && got[0] != got[2],
          "the three differ on screen");
  }

  // 2. What adjusts nothing is drawn by the previous shaders, byte by byte.
  {
    Look plain;
    plain.zones = false;
    plain.tint = {90, 40, 64};
    Look neutral = plain;
    neutral.zones = true;
    Look masked = plain;
    masked.mask = true;
    Look masked_neutral = neutral;
    masked_neutral.mask = true;
    const auto got = draw({plain, neutral, masked, masked_neutral}, zones);
    check(got[0] == got[1], "without adjustments, the same bytes as sprite");
    check(got[2] == got[3], "without adjustments, the same bytes as the mask");
    matches(got[0], plain, "control: the plain replacement is drawn");
  }

  // 3. The tint comes after the adjustment: fades, flashes, mask and flips.
  {
    Look fade;
    fade.zone = {{{120, 0, 0}, {0, 0, 0}, {0, 0, 0}, {-60, 0, 0}}};
    fade.tint = {32, 32, 32};
    Look flash = fade;
    flash.tint = {110, 50, 20};
    flash.mask = true;
    Look mirrored = flash;
    mirrored.flip = 3;
    const auto got = draw({fade, flash, mirrored}, zones);
    matches(got[0], fade, "a fade dims the adjusted colour");
    matches(got[1], flash, "a flash tints it where the mask allows");
    matches(got[2], mirrored, "mirrored, image, mask and zones turn together");
  }

  // 4. Without a zone file the whole image is one zone.
  {
    Look whole;
    whole.zones = false;
    whole.zone = {{{0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {75, 25, -20}}};
    matches(draw({whole}, zones)[0], whole, "no zone file: the whole image");
  }

  // 5. RF-4: with a zone file that cannot be read, the image keeps its colours.
  {
    Look lost;
    lost.zone = {{{120, 0, 0}, {0, 0, 0}, {0, 0, 0}, {75, 0, 0}}};
    Look base;
    base.zones = false;
    const auto got = draw({lost}, broken);
    matches(got[0], base, "unreadable zone file: the image as drawn");
  }

  vkDeviceWaitIdle(ctx.device());
  renderer.readback_shutdown(ctx);
  renderer.shutdown(ctx);
  ctx.shutdown();
  SDL_DestroyWindow(window);
  SDL_Quit();
  fs::remove_all(dir, ec);
  std::printf("%d failure(s)\n", failures);
  return failures == 0 ? 0 : 1;
} catch (const std::exception &error) {
  std::fprintf(stderr, "[FAIL] unexpected exception: %s\n", error.what());
  return 1;
}
