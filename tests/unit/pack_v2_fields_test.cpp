// Spec 014, IR-6.01: the v2 options of each pack element (plan 2.2).
//
// Drawings (`[[set]]` of plane_sets.toml / elements.toml) carry `quorum`,
// `quorum_pct`, `palette_free` and `mirror`; Poses (`[[pose]]` of
// pose_substitutions.toml) carry `quorum` and `quorum_pct`. Only a pack with
// `[identity] contract = 2` reads them; absent keys take their defaults
// (false, 90, false, false), and the baker writes only non-default values.
#include "ayther_components_toml.h"
#include "session/plane_set_match_v2.h"
#include "session/recognition_v2.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

using namespace ayther::session;

int failures = 0;

void check(bool condition, const char *message) {
  if (!condition)
    ++failures;
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

constexpr const char *kTwoSets =
    "[[set]]\nid = \"0x10\"\nname = \"Plain\"\nplane = 0\nw_cells = 1\n"
    "h_cells = 1\nasset = \"graphics/plain.png\"\n"
    "tiles = \"0x1111:0,0:2:0\"\n"
    "[[set]]\nid = \"0x20\"\nname = \"Options\"\nplane = 1\nw_cells = 1\n"
    "h_cells = 1\nasset = \"graphics/options.png\"\n"
    "tiles = \"0x2222:0,0:1:1\"\n"
    "quorum = true\nquorum_pct = 75\npalette_free = true\nmirror = true\n";

void test_drawing_fields_defaults_and_values() {
  std::vector<ayther::PackPlaneSet> sets;
  std::vector<ayther::PackPlaneFont> fonts;
  const std::size_t n = ayther::parse_plane_sets_toml(kTwoSets, sets, fonts, 2);
  check(n == 2, "IR-6.01: both contract 2 sets load");
  if (n != 2)
    return;
  const ayther::PackPlaneSet &plain = sets[0];
  check(!plain.quorum && plain.quorum_pct == 90 && !plain.palette_free &&
            !plain.mirror,
        "IR-6.01: a Drawing without v2 fields takes the defaults "
        "(quorum false, quorum_pct 90, palette_free false, mirror false)");
  const ayther::PackPlaneSet &opt = sets[1];
  check(opt.quorum && opt.quorum_pct == 75 && opt.palette_free && opt.mirror,
        "IR-6.01: a Drawing with v2 fields keeps them");

  const DrawingCatalogV2 catalog = build_drawing_catalog_v2(sets);
  const bool mapped = catalog.size() == 2 &&
                      !catalog.entries()[0].options.quorum_enabled &&
                      !catalog.entries()[0].options.free_palette &&
                      !catalog.entries()[0].options.allow_mirror &&
                      catalog.entries()[1].options.quorum_enabled &&
                      catalog.entries()[1].options.quorum_percent == 75 &&
                      catalog.entries()[1].options.free_palette &&
                      catalog.entries()[1].options.allow_mirror;
  check(mapped, "IR-6.01: the v2 Drawing catalog applies each set's options");

  std::vector<ayther::PackPlaneSet> v1_sets;
  (void)ayther::parse_plane_sets_toml(kTwoSets, v1_sets, fonts, 1);
  bool v1_defaults = true;
  for (const ayther::PackPlaneSet &s : v1_sets)
    v1_defaults = v1_defaults && !s.quorum && s.quorum_pct == 90 &&
                  !s.palette_free && !s.mirror;
  check(v1_defaults, "IR-6.01: a contract 1 pack never reads the v2 fields");
}

void test_drawing_fields_bake_round_trip() {
  std::vector<ayther::PackPlaneSet> sets;
  std::vector<ayther::PackPlaneFont> fonts;
  (void)ayther::parse_plane_sets_toml(kTwoSets, sets, fonts, 2);
  const std::string baked = ayther::bake_plane_sets_toml(sets, fonts, 2);
  const std::size_t second = baked.find("[[set]]", baked.find("[[set]]") + 1);
  const std::string first_set = baked.substr(0, second);
  check(first_set.find("quorum") == std::string::npos &&
            first_set.find("palette_free") == std::string::npos &&
            first_set.find("mirror") == std::string::npos,
        "IR-6.01: default options are not baked");
  std::vector<ayther::PackPlaneSet> again;
  (void)ayther::parse_plane_sets_toml(baked, again, fonts, 2);
  check(again.size() == 2 && again[1].quorum && again[1].quorum_pct == 75 &&
            again[1].palette_free && again[1].mirror && !again[0].quorum &&
            again[0].quorum_pct == 90,
        "IR-6.01: baked options read back unchanged");

  std::vector<ayther::PackPlaneSet> elements_sets;
  std::vector<ayther::PackScreen> scr;
  std::vector<ayther::PackPanorama> pans;
  std::vector<ayther::PackKinematic> kins;
  std::vector<ayther::PackPlaneSequence> seqs;
  const std::string doc =
      ayther::bake_elements_toml({}, {}, {}, {}, sets, fonts, {}, 2);
  (void)ayther::parse_elements_toml(doc, scr, pans, kins, seqs, elements_sets,
                                    fonts, nullptr, 2);
  check(elements_sets.size() == 2 && elements_sets[1].mirror &&
            elements_sets[1].quorum_pct == 75,
        "IR-6.01: elements.toml carries the same options");
}

void test_pose_fields_defaults_and_values() {
  const std::string text =
      "[[pose]]\nid = \"0x1\"\nasset = \"graphics/a.png\"\n"
      "members = \"0xAA:1,1:0,0:0\"\n"
      "[[pose]]\nid = \"0x2\"\nasset = \"graphics/b.png\"\n"
      "members = \"0xBB:1,1:0,0:0\"\nquorum = true\nquorum_pct = 60\n";
  const auto poses = parse_poses_v2_toml(text);
  check(poses.size() == 2 && !poses[0].quorum && poses[0].quorum_pct == 90,
        "IR-6.01: a Pose without v2 fields takes the defaults "
        "(quorum false, quorum_pct 90)");
  check(poses.size() == 2 && poses[1].quorum && poses[1].quorum_pct == 60,
        "IR-6.01: a Pose with v2 fields keeps them");
}

} // namespace

int main() {
  test_drawing_fields_defaults_and_values();
  test_drawing_fields_bake_round_trip();
  test_pose_fields_defaults_and_values();
  return failures == 0 ? 0 : 1;
}
