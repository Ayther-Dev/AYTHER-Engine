#include "session/recorded_observation.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char *message) {
  if (!condition) {
    ++failures;
  }
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

} // namespace

int main() {
  using namespace ayther::session;

  // IR-0.12: write 3 synthetic frames without error
  const RecordedObservationFile sample =
      make_synthetic_recorded_observation_sample();
  check(sample.frames.size() == 3, "synthetic sample has 3 frames");

  const std::filesystem::path out_path =
      std::filesystem::current_path() / "recorded_obs_test.ayob";
  const auto write_res = write_recorded_observations(out_path.string(), sample);
  check(write_res.ok, "writer writes 3 synthetic frames without error");

  // IR-0.13: roundtrip gives identical bytes, truncated and future version fail
  RecordedObservationFile loaded;
  const auto read_res = read_recorded_observations(out_path.string(), loaded);
  check(read_res.ok && loaded == sample,
        "roundtrip read produces identical recorded observation");

  const auto raw_bytes = serialize_recorded_observations(sample);
  const auto roundtrip_bytes = serialize_recorded_observations(loaded);
  check(raw_bytes == roundtrip_bytes, "roundtrip bytes are identical");

  // Truncated file
  std::vector<std::uint8_t> truncated(raw_bytes.begin(),
                                      raw_bytes.begin() + raw_bytes.size() / 2);
  RecordedObservationFile dummy;
  const auto trunc_res = deserialize_recorded_observations(truncated, dummy);
  check(!trunc_res.ok, "truncated file is rejected");

  // Future version
  std::vector<std::uint8_t> future = raw_bytes;
  future[4] = 99;
  future[5] = 0;
  future[6] = 0;
  future[7] = 0;
  const auto future_res = deserialize_recorded_observations(future, dummy);
  check(!future_res.ok, "future version is rejected");

  // IR-0.14: R-18 recognition comparison detects a single-member difference
  const auto &rec_a = sample.frames[0].recognition;
  auto rec_b = rec_a;
  check(diff_recognition(rec_a, rec_b).empty(),
        "identical recognitions produce no diff");

  rec_b.elements[0].claimed_members[2] = 999;
  const auto diffs = diff_recognition(rec_a, rec_b);
  check(!diffs.empty(),
        "single-member difference is detected by R-18 comparison");

  // IR-11.08 (T-29): a replayed frame against its recording. Equal frames
  // compare equal; one VRAM byte names only `vram`; one claimed member
  // gives an R-18 difference and leaves the observation equal.
  const auto &frame = sample.frames[1];
  check(compare_recorded_frame(frame, frame).equal(),
        "IR-11.08: a frame compares equal to itself");
  auto vram_changed = frame;
  if (vram_changed.vram.empty()) {
    vram_changed.vram.push_back(0);
  } else {
    vram_changed.vram[vram_changed.vram.size() / 2] ^= 0x01;
  }
  const auto by_vram = compare_recorded_frame(frame, vram_changed);
  check(by_vram.observation == std::vector<std::string>{"vram"} &&
            by_vram.recognition.empty(),
        "IR-11.08: one VRAM byte names only the vram field");
  auto member_changed = sample.frames[0];
  member_changed.recognition.elements[0].claimed_members[0] ^= 1U;
  const auto by_member =
      compare_recorded_frame(sample.frames[0], member_changed);
  check(by_member.observation.empty() && by_member.recognition.size() == 1,
        "IR-11.08: one claimed member is one R-18 difference");
  auto outcome_dropped = frame;
  outcome_dropped.has_sprite_outcome = !outcome_dropped.has_sprite_outcome;
  check(compare_recorded_frame(frame, outcome_dropped).observation ==
            std::vector<std::string>{"sprite_outcome"},
        "IR-11.08: a missing SPRITE_OUTCOME is an observation difference");

  std::error_code ec;
  std::filesystem::remove(out_path, ec);
  return failures == 0 ? 0 : 1;
}
