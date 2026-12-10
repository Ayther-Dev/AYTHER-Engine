#include <audio_fixture/synthetic_pack_builder.hpp>

#include <cstdio>

namespace {

void check(const bool condition, const char *message, int &failures) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
  }
}

} // namespace

int main() {
  using namespace ayther::test::audio_fixture;
  int failures = 0;

  SyntheticPackBuilder builder;
  FormatHeaderSpec fmt;
  fmt.version_major = 2;
  fmt.version_minor = 0;
  fmt.fingerprint_contract = "ayther-fp-v1";
  fmt.content_identity = "test-pack-001";
  builder.set_format(fmt);
  builder.set_effects_lane_limit(8);

  // 1. Score and piece with two parts (main music).
  ScoreModel boss_score;
  boss_score.id = "score_boss_theme";

  ScoreNoteSpec boss_n1;
  boss_n1.signature = 0x1001ULL;
  boss_n1.instrument = 0xA001ULL;
  boss_n1.chip = 0;
  boss_n1.channel = 0;
  boss_n1.pitch = 60;
  boss_n1.start_tick = 0;
  boss_n1.end_tick = 120;
  boss_n1.part_id = 1;

  ScoreNoteSpec boss_n2;
  boss_n2.signature = 0x1002ULL;
  boss_n2.instrument = 0xA002ULL;
  boss_n2.chip = 0;
  boss_n2.channel = 1;
  boss_n2.pitch = 48;
  boss_n2.start_tick = 120;
  boss_n2.end_tick = 240;
  boss_n2.part_id = 2;

  boss_score.notes = {boss_n1, boss_n2};
  boss_score.segments = {
      ScoreSegmentSpec{1, "Intro", 0, 120},
      ScoreSegmentSpec{2, "Loop", 120, 240},
  };
  boss_score.traversals = {ScoreTraversalSpec{1, {1, 2}}};
  boss_score.loop = ScoreLoopSpec{1, 2, 2};
  builder.add_score(boss_score);

  PieceSpec boss_piece;
  boss_piece.id = "piece_boss_theme";
  boss_piece.lane = LaneKind::main_music;
  boss_piece.score_id = "score_boss_theme";
  boss_piece.parts = {
      PartSpec{1, "Strings", true, false},
      PartSpec{2, "Drums", false, false},
  };
  boss_piece.priority = 10;
  boss_piece.crossfade_ms = 50;
  builder.add_piece(boss_piece);

  SequenceSpec boss_seq;
  boss_seq.id = "seq_boss_theme";
  boss_seq.piece_id = "piece_boss_theme";
  boss_seq.score_id = "score_boss_theme";
  boss_seq.hd_asset_path = "audio/hd/boss_theme.ogg";
  boss_seq.correspondence_points = {{0, 0}, {120, 44100}};
  builder.add_sequence(boss_seq);

  // 2. Effect piece.
  ScoreModel sfx_score;
  sfx_score.id = "score_sword_hit";
  ScoreNoteSpec sfx_note;
  sfx_note.signature = 0x2001ULL;
  sfx_note.instrument = 0xB001ULL;
  sfx_note.chip = 1;
  sfx_note.channel = 0;
  sfx_note.pitch = 72;
  sfx_note.start_tick = 0;
  sfx_note.end_tick = 15;
  sfx_note.part_id = 1;
  sfx_score.notes = {sfx_note};
  builder.add_score(sfx_score);

  PieceSpec sfx_piece;
  sfx_piece.id = "piece_sword_hit";
  sfx_piece.lane = LaneKind::effects;
  sfx_piece.score_id = "score_sword_hit";
  sfx_piece.parts = {PartSpec{1, "Hit", true, false}};
  sfx_piece.priority = 50;
  builder.add_piece(sfx_piece);

  // 3. Voice piece.
  ScoreModel voice_score;
  voice_score.id = "score_battle_cry";
  ScoreNoteSpec voice_note;
  voice_note.signature = 0x3001ULL;
  voice_note.instrument = 0xC001ULL;
  voice_note.chip = 0;
  voice_note.channel = 5;
  voice_note.pitch = 255;
  voice_note.start_tick = 0;
  voice_note.end_tick = 40;
  voice_note.part_id = 1;
  voice_score.notes = {voice_note};
  builder.add_score(voice_score);

  PieceSpec voice_piece;
  voice_piece.id = "piece_battle_cry";
  voice_piece.lane = LaneKind::voices;
  voice_piece.score_id = "score_battle_cry";
  voice_piece.parts = {PartSpec{1, "Cry", true, false}};
  voice_piece.priority = 100;
  builder.add_piece(voice_piece);

  const SyntheticPackModel pack = builder.build();
  check(pack.format.version_major == 2, "format version major is 2", failures);
  check(pack.effects_lane_limit == 8, "effects lane limit is 8", failures);
  check(pack.pieces.size() == 3, "pack has 3 pieces", failures);
  check(pack.scores.size() == 3, "pack has 3 scores", failures);
  check(pack.sequences.size() == 1, "pack has 1 sequence", failures);

  const PieceSpec *boss = pack.find_piece("piece_boss_theme");
  check(boss != nullptr, "boss piece found", failures);
  if (boss != nullptr) {
    check(boss->lane == LaneKind::main_music, "boss piece is on main_music",
          failures);
    check(boss->parts.size() == 2, "boss piece has 2 parts", failures);
    check(boss->parts[0].fixed && !boss->parts[1].fixed,
          "part 1 fixed, part 2 dynamic", failures);
  }

  const PieceSpec *sfx = pack.find_piece("piece_sword_hit");
  check(sfx != nullptr && sfx->lane == LaneKind::effects && sfx->priority == 50,
        "effect piece on effects lane with priority 50", failures);

  const PieceSpec *voice = pack.find_piece("piece_battle_cry");
  check(voice != nullptr && voice->lane == LaneKind::voices &&
            voice->priority == 100,
        "voice piece on voices lane with priority 100", failures);

  return failures == 0 ? 0 : 1;
}
