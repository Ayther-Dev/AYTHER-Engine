// Spec 014, PT-7: acceptance reference API (IR-7.04), comparator (IR-7.05,
// T-21), v2-vs-v1 extras (IR-7.06) and report determinism (IR-7.08).

#include "accept_lib.hpp"

#include <ayther/engine/acceptance.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char *message) {
  if (!condition) {
    ++failures;
  }
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

using namespace ayther::tools::recognition_accept;
using ayther::engine::AcceptanceReference;

AcceptanceReference
reference_with(std::vector<std::pair<std::uint32_t, std::uint32_t>> a,
               std::vector<std::pair<std::uint32_t, std::uint32_t>> b) {
  AcceptanceReference r;
  r.take_id = "t21";
  r.take = "T-21";
  r.elements.push_back({0xA, "Explosion 09", std::move(a)});
  r.elements.push_back({0xB, "Explosion 11", std::move(b)});
  return r;
}

std::vector<FrameElements>
frames_of(std::uint32_t count,
          std::vector<std::pair<std::uint32_t, std::uint64_t>> seen) {
  std::vector<FrameElements> frames(count);
  for (std::uint32_t f = 0; f < count; ++f) {
    frames[f].frame = f;
  }
  for (const auto &[frame, element] : seen) {
    frames[frame].elements.push_back(element);
  }
  return frames;
}

void test_t21_comparator() {
  // Explosion 09 visible 2..5; it fails at 3 (missing). Explosion 11
  // visible at 8 and recognized at 8 and 9 (extra at 9).
  auto ref = reference_with({{2, 5}}, {{8, 8}});
  const auto frames = frames_of(
      10, {{2, 0xA}, {4, 0xA}, {5, 0xA}, {8, 0xB}, {9, 0xB}, {7, 0xC}});
  AcceptanceReport rep = compare_with_reference(ref, frames);
  check(rep.frames_compared == 10 && rep.frames_doubtful == 0,
        "T-21: every frame compared");
  check(rep.open.size() == 2, "T-21: one missing and one extra");
  check(rep.open.size() == 2 && rep.open[0].kind == DiscrepancyKind::missing &&
            rep.open[0].element == 0xA && rep.open[0].first == 3 &&
            rep.open[0].last == 3,
        "T-21: missing Explosion 09 @3");
  check(rep.open.size() == 2 && rep.open[1].kind == DiscrepancyKind::extra &&
            rep.open[1].element == 0xB && rep.open[1].first == 9,
        "T-21: extra Explosion 11 @9");
  check(!rep.passed(), "T-21: open discrepancies fail the acceptance");
  // Element 0xC is outside the corpus list: never a discrepancy.

  // Doubtful: frame 3 and 9 excluded (R-20).
  ref.doubtful.push_back({3, 3, "edge"});
  ref.doubtful.push_back({9, 9, "edge"});
  rep = compare_with_reference(ref, frames);
  check(rep.open.empty() && rep.frames_doubtful == 2 &&
            rep.frames_compared == 8,
        "T-21: doubtful frames are excluded");

  // Accepted: the missing at 3 with its reason passes (RF-19.4, E-14).
  ref.doubtful.clear();
  ref.accepted.push_back(
      {0xA, 3, 3, DiscrepancyKind::missing, "mid DMA update"});
  rep = compare_with_reference(ref, frames);
  check(rep.open.size() == 1 && rep.accepted.size() == 1 &&
            rep.accepted[0].accepted_reason == "mid DMA update",
        "T-21: an accepted missing moves to the accepted list");
  // An accepted entry of the other kind does not cover it.
  ref.accepted[0].kind = DiscrepancyKind::extra;
  rep = compare_with_reference(ref, frames);
  check(rep.open.size() == 2 && rep.accepted.empty(),
        "T-21: acceptance is per kind");

  // Consecutive frames merge into one run; an appearance of one frame works.
  auto runs = reference_with({{0, 4}}, {{6, 6}});
  rep = compare_with_reference(runs, frames_of(8, {{6, 0xB}}));
  check(rep.open.size() == 1 && rep.open[0].first == 0 && rep.open[0].last == 4,
        "T-21: consecutive missing frames merge into one run");
  // A reference frame past the take counts as not recognized.
  rep = compare_with_reference(reference_with({{6, 9}}, {}),
                               frames_of(8, {{6, 0xA}, {7, 0xA}}));
  check(rep.open.size() == 1 && rep.open[0].first == 8 && rep.open[0].last == 9,
        "T-21: reference frames past the take are missing");
}

void test_new_extras_v2_vs_v1() {
  auto ref = reference_with({{2, 3}}, {});
  // v1 sees 0xD at 1; v2 sees 0xD at 1 and 5, 0xA at 2 (visible in the
  // reference) and 0xE at 4 (new, outside the corpus).
  const auto v1 = frames_of(6, {{1, 0xD}, {2, 0xA}, {3, 0xA}});
  const auto v2 =
      frames_of(6, {{1, 0xD}, {5, 0xD}, {2, 0xA}, {3, 0xA}, {4, 0xE}});
  AcceptanceReport rep = compare_with_reference(ref, v2);
  check(rep.open.empty(), "IR-7.06: the reference comparison alone passes");
  add_new_extras_v2_vs_v1(ref, v1, v2, rep);
  check(rep.open.size() == 2, "IR-7.06: only the new extras are listed");
  check(rep.open.size() == 2 && rep.open[0].element == 0xE &&
            rep.open[0].first == 4 && rep.open[0].new_vs_v1 &&
            rep.open[1].element == 0xD && rep.open[1].first == 5,
        "IR-7.06: new extras 0xE @4 and 0xD @5");
  ref.doubtful.push_back({4, 5, "transition"});
  rep = compare_with_reference(ref, v2);
  add_new_extras_v2_vs_v1(ref, v1, v2, rep);
  check(rep.open.empty(), "IR-7.06: doubtful frames are excluded");
}

void test_report_determinism() {
  auto ref = reference_with({{2, 5}}, {{8, 8}});
  ref.accepted.push_back(
      {0xA, 3, 3, DiscrepancyKind::missing, "mid DMA update"});
  const auto frames =
      frames_of(10, {{2, 0xA}, {4, 0xA}, {5, 0xA}, {8, 0xB}, {9, 0xB}});
  const std::string a = format_report(compare_with_reference(ref, frames));
  // Same data in another order.
  auto shuffled = frames;
  std::reverse(shuffled.begin(), shuffled.end());
  const std::string b = format_report(compare_with_reference(ref, shuffled));
  check(a == b, "IR-7.08: two runs give identical reports");
  check(a.find("- extra 0x000000000000000b Explosion 11 @9\n") !=
                std::string::npos &&
            a.find("- missing 0x000000000000000a Explosion 09 @3 -- mid DMA "
                   "update\n") != std::string::npos &&
            a.find("result: FAIL\n") != std::string::npos,
        "IR-7.08: report lists element, frame and kind");
}

void test_cli_parse() {
  const char *ok[] = {"x", "--reference", "r.toml", "--obs", "o.ayob"};
  check(parse_accept_args(5, ok).outcome == ParseOutcome::Ok,
        "CLI: --reference + --obs");
  const char *live[] = {"x", "--reference", "r", "--rom",     "a", "--take",
                        "b", "--pack",      "c", "--v1-pack", "d"};
  check(parse_accept_args(11, live).outcome == ParseOutcome::Ok,
        "CLI: live take with v1 pack");
  const char *both[] = {"x", "--reference", "r", "--obs", "o", "--rom", "a"};
  check(parse_accept_args(7, both).outcome == ParseOutcome::UsageError,
        "CLI: --obs and --rom are exclusive");
  const char *partial[] = {"x", "--reference", "r", "--rom", "a"};
  check(parse_accept_args(5, partial).outcome == ParseOutcome::UsageError,
        "CLI: --rom needs --take and --pack");
  const char *noref[] = {"x", "--obs", "o"};
  check(parse_accept_args(3, noref).outcome == ParseOutcome::UsageError,
        "CLI: --reference is required");
  const char *help[] = {"x", "--help"};
  check(parse_accept_args(2, help).outcome == ParseOutcome::Help, "CLI: help");
}

void test_api_round_trip(const std::filesystem::path &dir) {
  namespace fs = std::filesystem;
  const fs::path path = dir / "pt7_api_round_trip.toml";
  std::error_code ec;
  fs::remove(path, ec);
  AcceptanceReference r = reference_with({{24700, 24745}}, {{3, 3}, {9, 12}});
  r.doubtful.push_back({24700, 24700, "edge"});
  r.accepted.push_back({0xA, 24701, 24701, DiscrepancyKind::missing, "DMA"});
  check(static_cast<bool>(ayther::engine::write_acceptance_reference(path, r)),
        "IR-7.04: write");
  const auto back = ayther::engine::read_acceptance_reference(path);
  check(static_cast<bool>(back) && back->elements.size() == 2 &&
            back->elements[1].intervals.size() == 2 &&
            back->elements[1].intervals[1].second == 12 &&
            back->doubtful.size() == 1 && back->accepted.size() == 1 &&
            back->accepted[0].reason == "DMA" && back->provider == "tessera",
        "IR-7.04: read back what was written");
  // Edit: an inverted interval is refused and the file stays as it was.
  std::ifstream before_in(path, std::ios::binary);
  const std::string before{std::istreambuf_iterator<char>(before_in), {}};
  before_in.close();
  r.elements[0].intervals.push_back({50, 40});
  const auto bad = ayther::engine::write_acceptance_reference(path, r);
  std::ifstream after_in(path, std::ios::binary);
  const std::string after{std::istreambuf_iterator<char>(after_in), {}};
  after_in.close();
  check(!bad &&
            bad.error.message.rfind("reference.interval_inverted", 0) == 0 &&
            after == before,
        "IR-7.04: a refused write keeps the previous file");
  const auto missing =
      ayther::engine::read_acceptance_reference(dir / "pt7_none.toml");
  check(!missing && missing.error.code == ayther::ErrorCode::Io,
        "IR-7.04: missing file is Io");
  fs::remove(path, ec);
}

} // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  test_t21_comparator();
  test_new_extras_v2_vs_v1();
  test_report_determinism();
  test_cli_parse();
  test_api_round_trip(std::filesystem::temp_directory_path());
  std::printf("%s (%d failures)\n", failures == 0 ? "OK" : "FAILED", failures);
  return failures == 0 ? 0 : 1;
}
