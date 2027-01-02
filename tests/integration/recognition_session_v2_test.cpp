// Spec 014, IR-5.05: the v2 recognition pipeline in the session, behind the
// pack identity contract (RF-16.4, RF-16.5, DT-9).
//
// The scene is the canonical synthetic ROM (tools/common/synth_rom.h) on the
// native Tessera provider: one red Plane A cell at (32, 32) and one green
// 1x1 sprite at (100, 64). Two packs describe the same two elements:
//   - v1: no [identity] contract, `tiles` and pose_substitutions.toml;
//   - v2: [identity] contract = 2, whose `tiles` and Pose `members` are v2.
//
// IR-5.05e (T-16 in the session): the v1 pack must give exactly the
// recognition pinned before the v2 branch existed in produce_frame.
#include <ayther/ayther_core_ffi.h>
#include <ayther/ayther_session.h>

#include "../../tools/common/synth_rom.h"
#include "../../tools/parity_bench/native_config.h"
#include "pose_pack_fixture.h"

#include <algorithm>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

int failures = 0;
void check(bool condition, const std::string &message) {
  if (!condition)
    ++failures;
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message.c_str());
}

using Session = ayther::AytherSession;

constexpr int kFrames = 40;
constexpr std::uint64_t kDrawingId = 0x0000000000D0A001ULL;

std::vector<std::uint8_t> build_rom(bool still = false) {
  const auto path =
      std::filesystem::temp_directory_path() / "ayther_recognition_v2.md";
  ayther::synth::Rom rom("AYTHER RECOGNITION V2");
  ayther::synth::program_canonical(rom, true, false, still);
  if (!rom.save(path))
    return {};
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/// The CRC-32 the pack declares as its `game_id` (rom.game_id_mismatch).
std::uint32_t crc32(const std::vector<std::uint8_t> &bytes) {
  std::uint32_t c = 0xFFFFFFFFU;
  for (const std::uint8_t b : bytes) {
    c ^= b;
    for (int k = 0; k < 8; ++k)
      c = (c >> 1) ^ (0xEDB88320U & (0U - (c & 1U)));
  }
  return ~c;
}

std::unique_ptr<Session> open(const std::vector<std::uint8_t> &rom,
                              const std::string &pack = {},
                              const std::string &registry = {}) {
  auto native = ayther::parity::megadrive_native_config(
      rom, std::vector<std::uint8_t>(65536));
  if (!native) {
    check(false, "the Tessera package has a megadrive backend");
    return nullptr;
  }
  Session::Config config;
  config.provider = ayther::EmulationProvider::tessera_native;
  config.native_config = std::move(*native);
  config.enable_audio = false;
  config.derive_core_pack = false;
  config.pack_path = pack;
  config.trust_registry = registry;
  auto created = Session::create(config);
  if (!created) {
    check(false, "the session opens (" + created.error.message + ")");
    return nullptr;
  }
  return std::move(*created);
}

/// Why the session refuses `pack`, or "" when it opens.
std::string open_error(const std::vector<std::uint8_t> &rom,
                       const std::string &pack, const std::string &registry) {
  auto native = ayther::parity::megadrive_native_config(
      rom, std::vector<std::uint8_t>(65536));
  if (!native)
    return "no Tessera megadrive backend";
  Session::Config config;
  config.provider = ayther::EmulationProvider::tessera_native;
  config.native_config = std::move(*native);
  config.enable_audio = false;
  config.derive_core_pack = false;
  config.pack_path = pack;
  config.trust_registry = registry;
  auto created = Session::create(config);
  return created ? std::string{} : created.error.message;
}

/// What the pack-less session observes: the v1 identities of the red cell
/// and of the green sprite.
struct SceneIds {
  std::uint64_t cell_hash = 0;
  std::uint64_t sprite_hash = 0;
  int sprite_x = 0;
  int sprite_y = 0;
};

SceneIds observe(const std::vector<std::uint8_t> &rom) {
  SceneIds ids;
  auto s = open(rom);
  if (!s)
    return ids;
  const ayther::FrameView *fv = nullptr;
  for (int f = 0; f < 10; ++f)
    fv = &s->step();
  for (std::uint32_t i = 0; fv && i < fv->plane_cell_count; ++i) {
    const ayther::PlaneCellHit &c = fv->plane_cells[i];
    if (c.plane == 0 && c.screen_x == 32 && c.screen_y == 32)
      ids.cell_hash = c.hash;
  }
  for (std::uint32_t i = 0; fv && i < fv->sprite_occ_count; ++i) {
    ids.sprite_hash = fv->sprite_occs[i].hash;
    ids.sprite_x = fv->sprite_occs[i].screen_x;
    ids.sprite_y = fv->sprite_occs[i].screen_y;
  }
  return ids;
}

class Pack {
public:
  Pack(const char *name, std::uint32_t rom_crc) : pack_(name), crc_(rom_crc) {}

  bool bake(bool identity_v2, const std::string &plane_sets,
            const std::string &poses, std::string &error) {
    char game_id[32];
    std::snprintf(game_id, sizeof(game_id), "crc32:%08" PRIx32, crc_);
    std::string manifest =
        "[pack]\nname = \"recognition_v2\"\nversion = \"0.0.1\"\n"
        "game_id = \"" +
        std::string(game_id) +
        "\"\nayther_min = \"0.1.0\"\nauthor = \"AYTHER tests\"\nlicense = "
        "\"MIT\"\n"
        "\n[regions]\ndefault = \"NTSC\"\nsupported = [\"NTSC\"]\n";
    if (identity_v2)
      manifest += "\n[identity]\ncontract = 2\n";
    bool ok = add("manifest.toml", manifest) &&
              add("plane_sets.toml", plane_sets) &&
              add("pose_substitutions.toml", poses);
    const auto red = ayther::test::solid_png(8, 8, 0xFF0000FFU);
    const auto green = ayther::test::solid_png(8, 8, 0xFF00FF00U);
    ok = ok && pack_.add_bytes("graphics/red.png", red.data(), red.size());
    ok =
        ok && pack_.add_bytes("graphics/green.png", green.data(), green.size());
    char buffer[256] = "";
    ok = ok && pack_.finish(buffer, sizeof(buffer));
    error = buffer;
    return ok;
  }
  [[nodiscard]] std::string path() const { return pack_.pack_path(); }
  [[nodiscard]] std::string registry() const { return pack_.registry_path(); }

private:
  bool add(const char *name, const std::string &text) {
    return pack_.add_bytes(
        name, reinterpret_cast<const std::uint8_t *>(text.data()), text.size());
  }
  ayther::test::TrustedPackFixture pack_;
  std::uint32_t crc_ = 0;
};

std::string v1_plane_sets(const SceneIds &ids) {
  return "[[set]]\nid = \"" + ayther::test::hash_hex(kDrawingId) +
         "\"\nname = \"Red\"\ntype = \"drawing\"\nplane = 0\n"
         "w_cells = 1\nh_cells = 1\nasset = \"graphics/red.png\"\n"
         "tiles = \"" +
         ayther::test::hash_hex(ids.cell_hash) + ":0,0\"\n";
}

std::string v1_poses(const SceneIds &ids) {
  return "[[pose]]\nhashes = [\"" + ayther::test::hash_hex(ids.sprite_hash) +
         "\"]\nasset = \"graphics/green.png\"\nrel = \"0,0\"\ndims = \"8,8\"\n";
}

/// The v2 content of a pattern filled with one colour index (synth_rom's
/// vdp_fill_tile): what the Lab bakes into a contract 2 `tiles` (RF-12.1).
std::uint64_t filled_content(std::uint8_t index) {
  std::uint8_t tile[32];
  const std::uint8_t n = index & 0x0F;
  for (std::uint8_t &b : tile)
    b = static_cast<std::uint8_t>((n << 4) | n);
  return ayther_plane_cell_content_hash_v2(tile);
}

std::string v2_plane_sets() {
  return "[[set]]\nid = \"" + ayther::test::hash_hex(kDrawingId) +
         "\"\nname = \"Red\"\ntype = \"drawing\"\nplane = 0\n"
         "w_cells = 1\nh_cells = 1\nasset = \"graphics/red.png\"\n"
         "tiles = \"" +
         ayther::test::hash_hex(filled_content(1)) + ":0,0:0:0\"\n";
}

/// The v2 hash of the 1x1 green sprite (tile filled with colour 2).
std::uint64_t green_sprite_v2() {
  std::uint8_t tile[32];
  for (std::uint8_t &b : tile)
    b = 0x22;
  return ayther_sprite_pattern_hash_v2(tile, 32, 1, 1);
}

std::string v2_poses() {
  return "[[pose]]\nid = \"0x00000000000E0001\"\nasset = "
         "\"graphics/green.png\"\nmembers = \"" +
         ayther::test::hash_hex(green_sprite_v2()) + ":1,1:0,0:0\"\n";
}

constexpr std::uint64_t kFnvOffset = 14695981039346656037ULL;
void mix(std::uint64_t &h, std::uint64_t v, int bytes) {
  for (int i = 0; i < bytes; ++i) {
    h ^= (v >> (i * 8)) & 0xFFU;
    h *= 1099511628211ULL;
  }
}

void mix_subs(std::uint64_t &h, const AytherSpriteSub *subs, std::uint32_t n) {
  mix(h, n, 4);
  for (std::uint32_t i = 0; i < n; ++i) {
    const AytherSpriteSub &s = subs[i];
    for (const char *p = s.asset_path; *p != '\0'; ++p)
      mix(h, static_cast<unsigned char>(*p), 1);
    mix(h, static_cast<std::uint16_t>(s.screen_x), 2);
    mix(h, static_cast<std::uint16_t>(s.screen_y), 2);
    mix(h, s.w_tiles, 1);
    mix(h, s.h_tiles, 1);
    mix(h, s.w_px, 2);
    mix(h, s.h_px, 2);
    mix(h, s.mirror, 1);
  }
}

/// R-18 summary of what the session recognized and substitutes: the plane
/// substitutions and the sprite substitutions of every frame.
struct RunSummary {
  std::uint64_t digest = kFnvOffset;
  int frames_with_drawing = 0;
  int frames_with_pose = 0;
};

RunSummary run(Session &s) {
  RunSummary out;
  for (int f = 0; f < kFrames; ++f) {
    const ayther::FrameView &fv = s.step();
    mix_subs(out.digest, fv.plane_tile_subs, fv.plane_tile_sub_count);
    mix_subs(out.digest, fv.sprite_subs, fv.sprite_sub_count);
    for (std::uint32_t i = 0; i < fv.plane_tile_sub_count; ++i)
      if (std::string(fv.plane_tile_subs[i].asset_path) == "graphics/red.png") {
        ++out.frames_with_drawing;
        break;
      }
    for (std::uint32_t i = 0; i < fv.sprite_sub_count; ++i)
      if (std::string(fv.sprite_subs[i].asset_path) == "graphics/green.png") {
        ++out.frames_with_pose;
        break;
      }
  }
  return out;
}

/// Pinned on 2026-12-10 with the v1 pipeline BEFORE the v2 branch was added
/// to produce_frame (IR-5.05e, R-18): the v1 pack must keep giving it.
constexpr std::uint64_t kExpectedV1Digest = 0x8b0b380112ac11e9ULL;

void test_v1_pack_keeps_recorded_recognition(
    const std::vector<std::uint8_t> &rom, const SceneIds &ids) {
  Pack pack("recognition_v1", crc32(rom));
  std::string error;
  check(pack.bake(false, v1_plane_sets(ids), v1_poses(ids), error),
        "the v1 pack bakes " + error);
  auto s = open(rom, pack.path(), pack.registry());
  if (!s)
    return;
  check(s->recognition_identity_contract() == 1,
        "IR-5.05a: a pack without [identity] contract is contract 1");
  const RunSummary r = run(*s);
  std::printf("      v1 digest = 0x%016" PRIx64 " drawing=%d pose=%d\n",
              r.digest, r.frames_with_drawing, r.frames_with_pose);
  check(r.frames_with_drawing > 0 && r.frames_with_pose > 0,
        "IR-5.05e: the v1 pack recognizes the Drawing and the Pose");
  check(r.digest == kExpectedV1Digest,
        "IR-5.05e / T-16: the v1 recognition equals the recorded one");
  check(s->recognition_v2_frame_count() == 0,
        "IR-5.05e: the v1 pack never enters the v2 pipeline");
}

/// The red cell's HD quad of one frame, or nullptr.
const AytherSpriteSub *red_quad(const ayther::FrameView &fv) {
  for (std::uint32_t i = 0; i < fv.plane_tile_sub_count; ++i)
    if (std::string(fv.plane_tile_subs[i].asset_path) == "graphics/red.png")
      return &fv.plane_tile_subs[i];
  return nullptr;
}

void test_v2_pack_uses_v2_drawings(const std::vector<std::uint8_t> &rom) {
  Pack pack("recognition_v2_drawing", crc32(rom));
  std::string error;
  check(pack.bake(true, v2_plane_sets(), "", error),
        "the v2 Drawing pack bakes " + error);
  auto s = open(rom, pack.path(), pack.registry());
  if (!s)
    return;
  check(s->recognition_identity_contract() == 2,
        "IR-5.05a: the session reads [identity] contract = 2");
  int frames_with_quad = 0;
  bool quad_ok = true;
  for (int f = 0; f < kFrames; ++f) {
    const ayther::FrameView &fv = s->step();
    if (const AytherSpriteSub *q = red_quad(fv)) {
      ++frames_with_quad;
      quad_ok = quad_ok && q->screen_x == 32 && q->screen_y == 32 &&
                q->w_px == 8 && q->h_px == 8;
    }
  }
  std::printf("      v2 frames=%llu quads=%d\n",
              static_cast<unsigned long long>(s->recognition_v2_frame_count()),
              frames_with_quad);
  check(s->recognition_v2_frame_count() > 0,
        "IR-5.05c: the v2 pack is recognized by the v2 pipeline");
  check(frames_with_quad > 0 && quad_ok,
        "IR-5.05c: the v2 Drawing emits its HD over its complete area");
}

void test_v2_pack_uses_v2_poses(const std::vector<std::uint8_t> &rom,
                                const SceneIds &ids) {
  Pack pack("recognition_v2_pose", crc32(rom));
  std::string error;
  check(pack.bake(true, v2_plane_sets(), v2_poses(), error),
        "the v2 Drawing + Pose pack bakes " + error);
  auto s = open(rom, pack.path(), pack.registry());
  if (!s)
    return;
  int frames_with_pose = 0;
  bool quad_ok = true;
  for (int f = 0; f < kFrames; ++f) {
    const ayther::FrameView &fv = s->step();
    for (std::uint32_t i = 0; i < fv.sprite_sub_count; ++i) {
      const AytherSpriteSub &q = fv.sprite_subs[i];
      if (std::string(q.asset_path) != "graphics/green.png")
        continue;
      ++frames_with_pose;
      quad_ok = quad_ok && q.screen_x == ids.sprite_x &&
                q.screen_y == ids.sprite_y && q.w_px == 8 && q.h_px == 8;
    }
  }
  std::printf("      v2 pose frames=%d at (%d,%d)\n", frames_with_pose,
              ids.sprite_x, ids.sprite_y);
  check(
      frames_with_pose > 0 && quad_ok,
      "IR-5.05d: the v2 Pose is recognized by the v2 matcher and emits its HD");
}

/// IR-6.10 (RF-16.4, RF-16.5): the identity contract decides which rules
/// apply to the same content. Declared as v1, the pack with a legacy Pose
/// keeps loading (and gives the recorded recognition above); declared as v2,
/// the new rules reject it. A v2 pack that meets them, with its v2 options,
/// loads and is recognized; one with a threshold out of range does not.
void test_v2_rules_coexist_with_v1(const std::vector<std::uint8_t> &rom,
                                   const SceneIds &ids) {
  {
    Pack pack("coexist_legacy_as_v2", crc32(rom));
    std::string error;
    check(pack.bake(true, v2_plane_sets(), v1_poses(ids), error),
          "the v2 pack with a v1 Pose bakes " + error);
    const std::string why = open_error(rom, pack.path(), pack.registry());
    std::printf("      v2 + v1 Pose: %s\n", why.c_str());
    check(why.find("pack.identity.legacy_set") != std::string::npos,
          "IR-6.10: a v1 Pose in a contract 2 pack is rejected (legacy_set)");
  }
  {
    Pack pack("coexist_quorum_101", crc32(rom));
    std::string error;
    check(pack.bake(true, v2_plane_sets() + "quorum = true\nquorum_pct = 101\n",
                    "", error),
          "the v2 pack with quorum_pct 101 bakes " + error);
    const std::string why = open_error(rom, pack.path(), pack.registry());
    std::printf("      v2 + quorum_pct 101: %s\n", why.c_str());
    check(why.find("pack.identity.quorum_out_of_range") != std::string::npos,
          "IR-6.10: a contract 2 threshold out of range is rejected");
  }
  {
    Pack pack("coexist_v2_options", crc32(rom));
    std::string error;
    const std::string options =
        "quorum = true\nquorum_pct = 90\npalette_free = true\nmirror = true\n";
    const std::string poses = v2_poses() + "quorum = true\nquorum_pct = 75\n";
    check(pack.bake(true, v2_plane_sets() + options, poses, error),
          "the v2 pack with v2 options bakes " + error);
    auto s = open(rom, pack.path(), pack.registry());
    if (!s)
      return;
    int drawing = 0;
    int pose = 0;
    for (int f = 0; f < kFrames; ++f) {
      const ayther::FrameView &fv = s->step();
      drawing += red_quad(fv) != nullptr ? 1 : 0;
      for (std::uint32_t i = 0; i < fv.sprite_sub_count; ++i)
        pose +=
            std::string(fv.sprite_subs[i].asset_path) == "graphics/green.png"
                ? 1
                : 0;
    }
    std::printf("      v2 options: drawing frames=%d pose frames=%d\n", drawing,
                pose);
    check(drawing > 0 && pose > 0,
          "IR-6.10: a v2 pack with its v2 options loads and is recognized");
  }
}

/// IR-7.07: the acceptance runner reads the recognized elements of each frame
/// from the session. They must follow the substitutions: the Drawing id in
/// the frames with its quad, and the Pose in the frames with its sprite sub.
void test_recognized_element_ids(const std::vector<std::uint8_t> &rom,
                                 const SceneIds &ids) {
  for (const bool v2 : {false, true}) {
    Pack pack(v2 ? "accept_ids_v2" : "accept_ids_v1", crc32(rom));
    std::string error;
    check(pack.bake(v2, v2 ? v2_plane_sets() : v1_plane_sets(ids),
                    v2 ? v2_poses() : v1_poses(ids), error),
          "the acceptance-ids pack bakes " + error);
    auto s = open(rom, pack.path(), pack.registry());
    if (!s)
      return;
    int drawing_frames = 0;
    int drawing_ids = 0;
    int pose_frames = 0;
    int pose_ids = 0;
    int unsorted = 0;
    for (int f = 0; f < kFrames; ++f) {
      const ayther::FrameView &fv = s->step();
      const std::vector<std::uint64_t> got = s->recognized_element_ids();
      unsorted += std::ranges::is_sorted(got) &&
                          std::ranges::adjacent_find(got) == got.end()
                      ? 0
                      : 1;
      const bool has_drawing = red_quad(fv) != nullptr;
      drawing_frames += has_drawing ? 1 : 0;
      drawing_ids +=
          has_drawing && std::ranges::find(got, kDrawingId) != got.end() ? 1
                                                                         : 0;
      for (std::uint32_t i = 0; i < fv.sprite_sub_count; ++i) {
        if (std::string(fv.sprite_subs[i].asset_path) != "graphics/green.png")
          continue;
        ++pose_frames;
        const std::uint64_t key = fv.sprite_subs[i].pose_key;
        pose_ids += std::ranges::find(got, key) != got.end() &&
                            (!v2 || key == 0x00000000000E0001ULL)
                        ? 1
                        : 0;
        break;
      }
    }
    std::printf("      %s ids: drawing %d/%d pose %d/%d\n", v2 ? "v2" : "v1",
                drawing_ids, drawing_frames, pose_ids, pose_frames);
    check(drawing_frames > 0 && drawing_ids == drawing_frames &&
              pose_frames > 0 && pose_ids == pose_frames && unsorted == 0,
          v2 ? "IR-7.07: the v2 session reports the recognized Drawing and Pose"
             : "IR-7.07: the v1 session reports the recognized Drawing and "
               "Pose");
  }
}

/// Spec 018, DT-4: with what a Pose is drawn has one answer. The same
/// `[[pose]]` in a contract 1 and in a contract 2 pack gives the same asset,
/// mask, zones, adjustments, facing and tint.
void test_both_contracts_draw_a_pose_alike(const std::vector<std::uint8_t> &rom,
                                           const SceneIds &ids) {
  // The palette of the scene once it holds still, for a variant by content.
  constexpr int kLong = 90;
  constexpr std::uint16_t kSlots = 0x000E; // colours 1-3
  std::uint64_t sig = 0;
  int still = 0;
  if (auto s = open(rom)) {
    std::vector<std::uint8_t> last;
    for (int f = 0; f < kLong && still < 40; ++f) {
      const ayther::FrameView &fv = s->step();
      std::vector<std::uint8_t> now(fv.scene_cram,
                                    fv.scene_cram + fv.scene_cram_size);
      still = now == last ? still + 1 : 0;
      last = std::move(now);
    }
    if (still >= 40 && last.size() >= 128) {
      std::uint16_t words[64];
      std::copy_n(last.data(), 128, reinterpret_cast<std::uint8_t *>(words));
      sig = ayther_palette_signature(words, 64, 0, kSlots);
    }
  }
  check(sig != 0, "the palette of the scene holds still");

  struct Case {
    const char *name;
    std::string body;
    std::string asset;
    bool zoned;
  };
  const std::string by_content =
      "slots = \"1|2|3\"\nsig = \"" + ayther::test::hash_hex(sig) + "\"\n";
  const std::vector<Case> cases{
      {"image drawn mirrored, tint reference",
       "asset = \"graphics/green.png\"\nflip = \"h\"\nref = \"40,90,20\"\n",
       "graphics/green.png", false},
      {"tint mask",
       "asset = \"graphics/green.png\"\nref = \"40,90,20\"\n"
       "mask = \"graphics/red.png\"\n",
       "graphics/green.png", false},
      {"colour of a palette line",
       "asset = \"graphics/green.png\"\nref = \"40,90,20\"\n"
       "zones = \"graphics/red.png\"\n"
       "[[pose.variant]]\nasset = \"graphics/green.png\"\n"
       "[[pose.variant]]\npalette = 0\nref = \"10,20,30\"\n"
       "zone0 = \"120,-20,10\"\n",
       "graphics/green.png", true},
      {"colour of a palette by content",
       "asset = \"graphics/green.png\"\n"
       "[[pose.variant]]\nasset = \"graphics/green.png\"\n"
       "[[pose.variant]]\nasset = \"graphics/red.png\"\n" +
           by_content,
       "graphics/red.png", false},
      {"unknown technique",
       "asset = \"graphics/green.png\"\ntechnique = \"pbr\"\n",
       "graphics/green.png", false},
  };
  int n = 0;
  for (const Case &c : cases) {
    struct Seen {
      AytherSpriteSub sub{};
      std::uint8_t tint[3] = {0, 0, 0};
      std::uint8_t flip = 0;
      bool drawn = false;
    } seen[2];
    for (const int contract : {1, 2}) {
      // `id` is the one of the v1 channel, so both name the Pose alike.
      const std::string poses =
          "[[pose]]\nhashes = [\"" + ayther::test::hash_hex(ids.sprite_hash) +
          "\"]\nrel = \"0,0\"\ndims = \"8,8\"\nflips = \"0\"\nmembers = \"" +
          ayther::test::hash_hex(green_sprite_v2()) + ":1,1:0,0:0\"\n" + c.body;
      const std::string name = "alike_" + std::to_string(n++);
      Pack pack(name.c_str(), crc32(rom));
      std::string error;
      if (!pack.bake(contract == 2, contract == 2 ? v2_plane_sets() : "", poses,
                     error)) {
        check(false, std::string(c.name) + ": the pack bakes " + error);
        return;
      }
      auto s = open(rom, pack.path(), pack.registry());
      if (!s)
        return;
      const ayther::FrameView *fv = nullptr;
      for (int f = 0; f < kLong; ++f)
        fv = &s->step();
      Seen &out = seen[contract - 1];
      if (fv->sprite_sub_count > 0) {
        out.sub = fv->sprite_subs[0];
        std::copy_n(fv->sprite_sub_tint, 3, out.tint);
        out.flip = fv->sprite_sub_flips[0];
        out.drawn = true;
      }
    }
    const AytherSpriteSub &a = seen[0].sub;
    const AytherSpriteSub &b = seen[1].sub;
    std::printf("      %s: v1 %s m=%s z=%s mirror=%d tint=%d,%d,%d | v2 %s "
                "m=%s z=%s mirror=%d tint=%d,%d,%d\n",
                c.name, a.asset_path, a.mask_path, a.zones_path, a.mirror,
                seen[0].tint[0], seen[0].tint[1], seen[0].tint[2], b.asset_path,
                b.mask_path, b.zones_path, b.mirror, seen[1].tint[0],
                seen[1].tint[1], seen[1].tint[2]);
    check(seen[0].drawn && seen[1].drawn && c.asset == a.asset_path &&
              (a.zone[0].hue != 0) == c.zoned,
          std::string("control: ") + c.name + " is what the pack asks for");
    const auto text = [](const char *x, const char *y) {
      return std::string(x) == y;
    };
    const auto zone_equal = [&] {
      for (int z = 0; z < 4; ++z)
        if (a.zone[z].hue != b.zone[z].hue || a.zone[z].sat != b.zone[z].sat ||
            a.zone[z].val != b.zone[z].val)
          return false;
      return true;
    };
    check(text(a.asset_path, b.asset_path) && text(a.mask_path, b.mask_path) &&
              text(a.zones_path, b.zones_path) && zone_equal() &&
              a.mirror == b.mirror && seen[0].flip == seen[1].flip &&
              std::equal(seen[0].tint, seen[0].tint + 3, seen[1].tint),
          std::string("DT-4: both contracts draw it alike: ") + c.name);
  }
}

} // namespace

/// Spec 018, RF-20: a live pose with v2 members is recognized as the pack does.
void test_live_poses_use_v2_members(const std::vector<std::uint8_t> &rom,
                                    const SceneIds &ids) {
  const std::string v1 = ayther::test::hash_hex(ids.sprite_hash);
  Pack pack("recognition_v2_live", crc32(rom));
  std::string error;
  check(pack.bake(true, v2_plane_sets(),
                  "[[pose]]\nhashes = [\"" + v1 +
                      "\"]\nrel = \"0,0\"\ndims = \"8,8\"\nmembers = \"" +
                      ayther::test::hash_hex(green_sprite_v2()) +
                      ":1,1:0,0:0\"\nasset = \"graphics/green.png\"\n",
                  error),
        "the pack of the live poses bakes " + error);
  // What each frame draws, and the pose it names.
  const auto drawn = [](Session &s) {
    std::vector<std::string> out;
    for (int f = 0; f < kFrames; ++f) {
      const ayther::FrameView &fv = s.step();
      std::string &line = out.emplace_back();
      for (std::uint32_t i = 0; i < fv.sprite_sub_count; ++i) {
        const AytherSpriteSub &q = fv.sprite_subs[i];
        line += std::string(q.asset_path) + " " + std::to_string(q.screen_x) +
                "," + std::to_string(q.screen_y) + " " +
                std::to_string(q.w_px) + "x" + std::to_string(q.h_px) + " " +
                std::to_string(q.mirror) + " " + std::to_string(q.palette) +
                " " + std::to_string(q.pose_key) + " " +
                std::to_string(fv.sprite_sub_slot[i]) + ";";
      }
    }
    return out;
  };
  const auto frames = [](const std::vector<std::string> &lines) {
    return std::count_if(lines.begin(), lines.end(),
                         [](const std::string &l) { return !l.empty(); });
  };
  Session::PosePreview pose;
  pose.hashes = {ids.sprite_hash};
  pose.rel_x = pose.rel_y = {0};
  pose.dim_w = pose.dim_h = {8};
  pose.bbox_w = pose.bbox_h = 8;
  pose.asset = "graphics/green.png";
  pose.hd = true;
  AytherPoseMemberV2 member{};
  member.hash = green_sprite_v2();
  member.w_tiles = member.h_tiles = 1;
  Session::PosePreview with = pose;
  with.members_v2 = {member};

  const auto live = [&](const std::vector<Session::PosePreview> &poses) {
    auto s = open(rom);
    if (!s)
      return std::vector<std::string>{};
    s->set_pose_preview(poses);
    return drawn(*s);
  };
  auto packed = open(rom, pack.path(), pack.registry());
  if (!packed)
    return;
  const auto expected = drawn(*packed);
  check(frames(expected) > 0 && live({with}) == expected,
        "RF-20: a live pose with v2 members draws every frame as the pack");

  Session::PosePreview other = with;
  other.members_v2[0].hash ^= 1;
  check(frames(live({other})) == 0,
        "RF-20: only its v2 members decide, not its v1 hashes");
  const auto both = live({other, pose});
  check(frames(both) > 0 && both == live({pose}),
        "RF-20: a pose without them keeps the v1 rules beside it");

  auto s = open(rom);
  if (!s)
    return;
  s->set_pose_preview({with});
  const auto before = frames(drawn(*s));
  s->set_pose_preview({});
  check(before > 0 && frames(drawn(*s)) == 0,
        "RF-20: removing the preview removes its v2 poses");
}

int main() try {
  const std::vector<std::uint8_t> rom = build_rom();
  check(!rom.empty(), "the synthetic ROM builds");
  if (rom.empty())
    return 1;
  const SceneIds ids = observe(rom);
  check(ids.cell_hash != 0 && ids.sprite_hash != 0,
        "the scene shows the red cell and the green sprite");
  if (ids.cell_hash == 0 || ids.sprite_hash == 0)
    return 1;

  test_v1_pack_keeps_recorded_recognition(rom, ids);
  test_v2_pack_uses_v2_drawings(rom);
  test_v2_pack_uses_v2_poses(rom, ids);
  test_v2_rules_coexist_with_v1(rom, ids);
  test_recognized_element_ids(rom, ids);
  test_live_poses_use_v2_members(rom, ids);
  // Its palette holds still, as a variant by content needs.
  test_both_contracts_draw_a_pose_alike(build_rom(true), ids);
  return failures == 0 ? 0 : 1;
} catch (const std::exception &e) {
  std::fprintf(stderr, "[FAIL] exception: %s\n", e.what());
  return 1;
}
