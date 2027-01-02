// Spec 018, PT-1 (DT-1): a colour variant of a pose is already drawn in its own
// colour, so its tint is measured against the reference of ITS palette. In that
// colour it has no tint, and when the palette dims it dims. Measured against
// the reference of the pose it would be recoloured a second time.
#include <ayther/ayther_session.h>

#include "../../tools/common/synth_rom.h"
#include "pose_anchor_scene.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <string>
#include <vector>

namespace {
using ayther::AytherSession;
using ayther::FrameView;
using Rgb = std::array<double, 3>;

int failures = 0;
void check(bool condition, const char *message) {
  if (!condition)
    ++failures;
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

// Average of colours 1-15 of a palette line, 0-255: how the references are
// authored.
Rgb average(const FrameView &v, int line) {
  Rgb out{};
  if (!v.scene_cram || v.scene_cram_size < 128)
    return out;
  for (int i = 1; i < 16; ++i) {
    const std::uint8_t *c = v.scene_cram + (line * 16 + i) * 2;
    const unsigned w = c[0] | (c[1] << 8);
    for (int k = 0; k < 3; ++k)
      out[k] += ((w >> (3 * k)) & 7) * 255.0 / (15.0 * 7.0);
  }
  return out;
}
} // namespace

int main() try {
  const auto path =
      std::filesystem::temp_directory_path() / "ayther_pose_variant_tint.md";
  ayther::synth::Rom rom("AYTHER POSE VARIANT TINT");
  ayther::synth::program_canonical(rom, true);
  check(rom.save(path), "the ROM is written");
  auto s = ayther::test::open_pose_session(path.string());
  if (!s)
    return 1;

  // The palette of the test core brightens over the first frames: frame 400
  // is the normal colour and frame 200, the same one dimmed.
  std::vector<std::uint8_t> dim, normal;
  for (int f = 1; f < 200; ++f)
    (void)s->step();
  (void)s->serialize(dim);
  for (int f = 200; f < 400; ++f)
    (void)s->step();
  (void)s->serialize(normal);

  struct Shot {
    std::array<int, 3> tint{};
    Rgb live{};
    bool drawn = false;
  };
  const auto shoot = [&](const std::vector<std::uint8_t> &state,
                         const std::uint8_t *variant_ref) {
    Shot r;
    s->set_pose_preview({});
    (void)s->unserialize(state);
    const FrameView &seen = s->step();
    if (seen.sprite_occ_count == 0)
      return r;
    const AytherSpriteOccurrence occ = seen.sprite_occs[0];
    AytherSession::PosePreview pose;
    pose.hashes = {occ.hash};
    pose.rel_x = pose.rel_y = {0};
    pose.asset = "graphics/base.png";
    pose.ref_rgb[0] = 20; // the pose was captured in quite another colour
    pose.ref_rgb[1] = 200;
    pose.ref_rgb[2] = 20;
    AytherSession::PoseVariant own;
    own.palette = static_cast<std::int8_t>(occ.palette);
    own.asset = "graphics/own.png";
    if (variant_ref)
      std::copy_n(variant_ref, 3, own.ref_rgb);
    pose.candidates = {own};
    s->set_pose_preview({pose});
    (void)s->unserialize(state);
    const FrameView &v = s->step();
    for (std::uint32_t i = 0; i < v.sprite_sub_count; ++i)
      if (std::string(v.sprite_subs[i].asset_path) == own.asset) {
        r.drawn = true;
        r.live = average(v, occ.palette & 3);
        for (int c = 0; c < 3; ++c)
          r.tint[c] = v.sprite_sub_tint[i * 3 + c];
        break;
      }
    return r;
  };
  const auto show = [](const char *name, const Shot &x) {
    std::printf("  %s: tint %d,%d,%d; live %.0f,%.0f,%.0f\n", name, x.tint[0],
                x.tint[1], x.tint[2], x.live[0], x.live[1], x.live[2]);
  };

  const Shot before = shoot(normal, nullptr);
  show("without its reference", before);
  check(before.drawn, "the variant is drawn");
  check(before.tint != std::array<int, 3>{64, 64, 64},
        "control: against the reference of the pose it is recoloured");

  std::uint8_t ref[3];
  for (int c = 0; c < 3; ++c)
    ref[c] = static_cast<std::uint8_t>(before.live[c] + 0.5);
  const Shot own = shoot(normal, ref);
  show("in its own colour", own);
  // The palette of the test core is red: a channel it does not have has no
  // reference to be measured against.
  bool neutral = own.drawn && ref[0] > 0;
  for (int c = 0; c < 3; ++c)
    neutral = neutral && (ref[c] == 0 || std::abs(own.tint[c] - 64) <= 1);
  check(neutral, "in its own colour it has no tint");

  const Shot faded = shoot(dim, ref);
  show("dimmed", faded);
  bool dims = faded.drawn && faded.tint[0] < 60;
  for (int c = 0; c < 3; ++c)
    dims = dims &&
           (ref[c] == 0 ||
            std::abs(faded.tint[c] - 64.0 * faded.live[c] / ref[c]) <= 1.0);
  check(dims, "a fade dims it as much as the palette");

  std::printf("%d failure(s)\n", failures);
  return failures == 0 ? 0 : 1;
} catch (const std::exception &error) {
  std::fprintf(stderr, "[FAIL] unexpected exception: %s\n", error.what());
  return 1;
}
