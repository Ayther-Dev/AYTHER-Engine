#include "audio_recognition/types.hpp"

#include <cstdio>

int main() {
  using namespace ayther::audio_recognition;

  FrameDecisions out;
  out.frame = 1;
  out.tick = 100;

  Decision d;
  d.frame = 1;
  d.tick = 100;
  d.lane = LaneKind::main_music;
  d.piece_id = "boss";
  d.kind = DecisionKind::open_piece;
  d.reason = DecisionReason::opening_matched;
  out.decisions.push_back(d);

  if (out.decisions.size() != 1 || out.decisions[0].tick != 100) {
    std::fprintf(stderr, "FAIL: domain types mismatch\n");
    return 1;
  }
  return 0;
}
