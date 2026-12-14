// Spec 015 AL-1.01 (T-2) and AL-1.03 (T-1): the audio pack builder of the C
// ABI, through its C++ wrapper.
//
// T-1: a pack described with the builder, written and opened again with
// ayther_audio_pack_open, has the same catalog and the same scores (RF-2.3).
// T-2: the builder rejects with the codes of AUDIO_PACK_FORMAT.md section 6,
// the same the reader gives (RF-2.1).
#include <ayther/ayther_core_ffi.h>
#include <ayther/engine/audio_pack_builder.hpp>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {
using ayther::engine::AudioPackBuilder;
namespace fs = std::filesystem;

int failures = 0;
void check(bool condition, const std::string &message) {
  if (!condition)
    ++failures;
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message.c_str());
}

template <size_t N> void put(char (&dst)[N], const std::string &s) {
  std::memset(dst, 0, N);
  std::memcpy(dst, s.data(), std::min(s.size(), N - 1));
}

AytherAudioPackPieceInfo piece(const std::string &id, const std::string &score,
                               uint8_t lane = 0, uint8_t no_variant = 0) {
  AytherAudioPackPieceInfo p{};
  put(p.id, id);
  put(p.score_id, score);
  p.lane = lane;
  p.priority = 7;
  p.no_variant = no_variant;
  p.crossfade_ms = 80;
  return p;
}

AytherAudioPackPartInfo part(uint32_t id, const std::string &name, bool fixed) {
  AytherAudioPackPartInfo p{};
  p.id = id;
  p.fixed = fixed ? 1 : 0;
  put(p.name, name);
  return p;
}

AytherAudioPackSequenceInfo sequence(const std::string &id,
                                     const std::string &piece_id,
                                     const std::string &score,
                                     uint8_t no_variant = 0) {
  AytherAudioPackSequenceInfo s{};
  put(s.id, id);
  put(s.piece_id, piece_id);
  put(s.score_id, score);
  put(s.hd_asset_path, "audio/hd/" + id + ".ogg");
  s.entry_point_samples = 441;
  s.fade_in_ms = 12;
  s.fade_out_ms = 150;
  s.volume_eighth_db = -24;
  s.fixed = 1;
  s.no_variant = no_variant;
  return s;
}

AytherAudioPackScoreInfo score(const std::string &id, bool loop = false) {
  AytherAudioPackScoreInfo s{};
  put(s.id, id);
  s.capture_fps_num = 60;
  s.capture_fps_den = 1;
  if (loop) {
    s.has_loop = 1;
    s.loop_entry_segment_id = 1;
    s.loop_start_segment_id = 2;
    s.loop_end_segment_id = 2;
  }
  return s;
}

AytherAudioPackNoteInfo note(uint64_t start, uint64_t end, uint32_t part_id,
                             uint8_t channel = 0) {
  AytherAudioPackNoteInfo n{};
  n.signature = 0x1000 + start;
  n.instrument = 0xA000 + channel;
  n.start_tick = start;
  n.end_tick = end;
  n.part_id = part_id;
  n.intensity_eighth_db = -8;
  n.chip = 0;
  n.channel = channel;
  n.channel_type = 0;
  n.match_rule = 0;
  n.pitch = static_cast<uint8_t>(60 + start % 12);
  return n;
}

AytherAudioPackSegmentInfo segment(uint32_t id, uint64_t start, uint64_t end,
                                   const std::string &name) {
  AytherAudioPackSegmentInfo s{};
  s.id = id;
  s.start_tick = start;
  s.end_tick = end;
  put(s.name, name);
  return s;
}

/// A score with `n` ordered notes in one segment.
void simple_score(AudioPackBuilder &b, const std::string &id, int n = 4) {
  b.add_score(score(id));
  for (int i = 0; i < n; ++i)
    b.add_note(id, note(static_cast<uint64_t>(i) * 10,
                        static_cast<uint64_t>(i) * 10 + 5, 0));
  b.add_segment(id, segment(1, 0, static_cast<uint64_t>(n) * 10, "main"));
  const uint32_t ids[] = {1};
  b.add_traversal(id, 1, ids);
}

/// Every kind of entry the format holds (D-1: the full scope).
AudioPackBuilder full_pack() {
  AudioPackBuilder b("roundtrip-015", 12);
  // A battle piece with a fixed and a dynamic part, and an alternative.
  b.add_piece(piece("battle", "score_battle", 0, 1));
  b.add_part("battle", part(1, "strings", true));
  b.add_part("battle", part(2, "drums", false));
  b.add_alternative("battle", "battle_low_hp", "battle_strings_alt");
  b.add_alternative_condition("battle", "battle_low_hp", "mem.u8(0x1000) < 10",
                              4);
  auto strings = sequence("battle_strings", "battle", "score_battle", 1);
  strings.has_part_id = 1;
  strings.part_id = 1;
  auto drums = sequence("battle_drums", "battle", "score_battle", 1);
  drums.fixed = 0;
  drums.has_part_id = 1;
  drums.part_id = 2;
  // The alternative stands in for the strings part.
  auto alt = sequence("battle_strings_alt", "battle", "score_battle", 1);
  alt.has_part_id = 1;
  alt.part_id = 1;
  b.add_sequence(strings);
  b.add_sequence(drums);
  b.add_sequence(alt);
  b.add_correspondence("battle_strings", 0, 441);
  b.add_correspondence("battle_strings", 60, 44541);
  // An independent bongo line with a condition and a tempo variant.
  auto bongos = sequence("bongos", "", "score_bongos");
  bongos.independent = 1;
  b.add_sequence(bongos);
  b.add_sequence_condition("bongos", "mem.u8(0x2000) == 1", 2);
  b.add_tempo_variant("bongos", "pal", "audio/hd/bongos_pal.ogg", 5, 6);
  b.add_tempo_variant_correspondence("bongos", "pal", 0, 0);
  // An effect, an unreplaced score and a SoundFont.
  b.add_piece(piece("sword", "score_sword", 2));
  b.add_sequence(sequence("sword", "sword", "score_sword"));
  b.add_unreplaced_score("menu_blips", "score_menu", 2);
  b.add_soundfont("bass", 0xDEADBEEFCAFE0001ULL, 0, 33, 8, 0);

  // The battle score: notes of both parts, a variant, an intensity change,
  // an intro and a loop.
  b.add_score(score("score_battle", true));
  b.add_note("score_battle", note(0, 30, 1, 0));
  b.add_note("score_battle", note(0, 30, 2, 1));
  b.add_note("score_battle", note(30, 60, 1, 0));
  b.add_note("score_battle", note(30, 60, 2, 1));
  AytherAudioPackNoteVariantInfo v{};
  v.signature = 0x7777;
  v.instrument = 0xA000;
  v.pitch = 62;
  v.match_rule = 1;
  b.add_note_variant("score_battle", 2, v);
  b.add_intensity_change("score_battle", 0, 10, -24);
  b.add_segment("score_battle", segment(1, 0, 30, "intro"));
  b.add_segment("score_battle", segment(2, 30, 60, "loop"));
  const uint32_t path[] = {1, 2};
  b.add_traversal("score_battle", 1, path);
  simple_score(b, "score_bongos");
  simple_score(b, "score_sword", 2);
  simple_score(b, "score_menu", 2);
  return b;
}

std::string str(const char *s) { return s; }

void t1_round_trip() {
  AudioPackBuilder b = full_pack();
  ayther::engine::AudioPackBuildResult err;
  const auto files = b.serialize(&err);
  check(files.has_value(), "T-1: the full pack serializes (" + err.code + ")");
  if (!files)
    return;

  char code[64] = {};
  char msg[512] = {};
  AytherAudioPack *pack = ayther_audio_pack_open(
      files->catalog_toml.c_str(), false, files->scores_bin.data(),
      files->scores_bin.size(), "en", code, sizeof(code), msg, sizeof(msg));
  check(pack != nullptr, "T-1: the written pack opens (" + str(code) + ")");
  if (pack == nullptr)
    return;

  check(ayther_audio_pack_effects_limit(pack) == 12, "T-1: effects limit");
  char identity[128] = {};
  ayther_audio_pack_content_identity(pack, identity, sizeof(identity));
  check(str(identity) == "roundtrip-015", "T-1: content identity");

  check(ayther_audio_pack_piece_count(pack) == 2, "T-1: two pieces");
  AytherAudioPackPieceInfo p{};
  ayther_audio_pack_piece_at(pack, 0, &p);
  check(str(p.id) == "battle" && str(p.score_id) == "score_battle" &&
            p.lane == 0 && p.priority == 7 && p.no_variant == 1 &&
            p.crossfade_ms == 80 && p.part_count == 2 &&
            p.alternative_count == 1,
        "T-1: the piece keeps every field");
  AytherAudioPackPartInfo pt{};
  ayther_audio_pack_piece_part_at(pack, 0, 1, &pt);
  check(pt.id == 2 && str(pt.name) == "drums" && pt.fixed == 0,
        "T-1: the dynamic part");

  check(ayther_audio_pack_sequence_count(pack) == 5, "T-1: five Sequences");
  AytherAudioPackSequenceInfo s{};
  ayther_audio_pack_sequence_at(pack, 0, &s);
  check(str(s.id) == "battle_strings" && str(s.piece_id) == "battle" &&
            str(s.hd_asset_path) == "audio/hd/battle_strings.ogg" &&
            s.entry_point_samples == 441 && s.fade_in_ms == 12 &&
            s.fade_out_ms == 150 && s.volume_eighth_db == -24 &&
            s.no_variant == 1 && s.correspondence_count == 2 &&
            s.has_part_id == 1 && s.part_id == 1 && s.is_alternative == 0,
        "T-1: a part's Sequence keeps every field");
  ayther_audio_pack_sequence_at(pack, 1, &s);
  check(str(s.id) == "battle_drums" && s.has_part_id == 1 && s.part_id == 2,
        "T-1: each part names its own Sequence");
  ayther_audio_pack_sequence_at(pack, 2, &s);
  check(str(s.id) == "battle_strings_alt" && s.has_part_id == 1 &&
            s.part_id == 1 && s.is_alternative == 1,
        "T-1: the alternative keeps its part and is marked as alternative");
  ayther_audio_pack_sequence_at(pack, 3, &s);
  check(str(s.id) == "bongos" && str(s.piece_id).empty() &&
            s.independent == 1 && s.condition_count == 1 &&
            s.tempo_variant_count == 1,
        "T-1: the independent Sequence, its condition and tempo variant");

  check(ayther_audio_pack_score_count(pack) == 4, "T-1: four scores");
  AytherAudioPackScoreInfo sc{};
  ayther_audio_pack_score_at(pack, 0, &sc);
  check(str(sc.id) == "score_battle" && sc.note_count == 4 &&
            sc.segment_count == 2 && sc.traversal_count == 1 &&
            sc.has_loop == 1 && sc.loop_start_segment_id == 2,
        "T-1: the score keeps notes, segments, traversal and loop");
  AytherAudioPackNoteInfo n{};
  ayther_audio_pack_score_note_at(pack, 0, 2, &n);
  check(n.start_tick == 30 && n.end_tick == 60 && n.part_id == 1 &&
            n.signature == 0x1000 + 30 && n.variant_count == 1,
        "T-1: a note keeps its fields and its variant");
  AytherAudioPackNoteVariantInfo nv{};
  ayther_audio_pack_score_note_variant_at(pack, 0, 2, 0, &nv);
  check(nv.signature == 0x7777 && nv.pitch == 62 && nv.match_rule == 1,
        "T-1: the variant");
  AytherAudioPackSegmentInfo sg{};
  ayther_audio_pack_score_segment_at(pack, 0, 1, &sg);
  check(sg.id == 2 && str(sg.name) == "loop" && sg.start_tick == 30,
        "T-1: the loop segment");
  uint32_t trav_id = 0;
  uint32_t seg_ids[4] = {};
  const uint32_t got =
      ayther_audio_pack_score_traversal_at(pack, 0, 0, &trav_id, seg_ids, 4);
  check(got == 2 && seg_ids[0] == 1 && seg_ids[1] == 2, "T-1: the traversal");

  // What the reader also gives back, so an authoring tool reads its project
  // whole (spec 015 AL-3.03): alternatives and conditions, unreplaced
  // scores, SoundFonts and intensity changes.
  AytherAudioPackAlternativeInfo alt_info{};
  check(ayther_audio_pack_piece_alternative_at(pack, 0, 0, &alt_info) &&
            str(alt_info.id) == "battle_low_hp" &&
            str(alt_info.sequence_id) == "battle_strings_alt" &&
            alt_info.condition_count == 1,
        "T-1: the alternative");
  char expr[64] = {};
  uint8_t weight = 0;
  check(ayther_audio_pack_piece_alternative_condition_at(
            pack, 0, 0, 0, expr, sizeof(expr), &weight) ==
                std::strlen("mem.u8(0x1000) < 10") &&
            str(expr) == "mem.u8(0x1000) < 10" && weight == 4,
        "T-1: the alternative's condition");
  char tiny[4] = {};
  check(ayther_audio_pack_piece_alternative_condition_at(
            pack, 0, 0, 0, tiny, sizeof(tiny), nullptr) >= sizeof(tiny) &&
            str(tiny) == "mem",
        "T-1: a short buffer gets the length to retry with");
  check(ayther_audio_pack_sequence_condition_at(pack, 3, 0, expr, sizeof(expr),
                                                &weight) > 0 &&
            str(expr) == "mem.u8(0x2000) == 1" && weight == 2,
        "T-1: the Sequence's condition");
  check(ayther_audio_pack_sequence_condition_at(pack, 3, 1, expr, sizeof(expr),
                                                &weight) == 0,
        "T-1: no second condition");
  AytherAudioPackUnreplacedInfo un{};
  check(ayther_audio_pack_unreplaced_score_count(pack) == 1 &&
            ayther_audio_pack_unreplaced_score_at(pack, 0, &un) &&
            str(un.id) == "menu_blips" && str(un.score_id) == "score_menu" &&
            un.lane == 2,
        "T-1: the unreplaced score");
  AytherAudioPackSoundFontInfo sf{};
  check(ayther_audio_pack_soundfont_count(pack) == 1 &&
            ayther_audio_pack_soundfont_at(pack, 0, &sf) &&
            str(sf.id) == "bass" &&
            sf.instrument_hash == 0xDEADBEEFCAFE0001ULL && sf.bank == 0 &&
            sf.preset == 33 && sf.gain_eighth_db == 8 && sf.lane == 0,
        "T-1: the SoundFont");
  uint64_t ic_tick = 0;
  int16_t ic_db = 0;
  check(ayther_audio_pack_score_note_intensity_change_count(pack, 0, 0) == 1 &&
            ayther_audio_pack_score_note_intensity_change_at(
                pack, 0, 0, 0, &ic_tick, &ic_db) &&
            ic_tick == 10 && ic_db == -24,
        "T-1: the intensity change");
  ayther_audio_pack_free(pack);

  // The same pack written to a folder: the same bytes, through a rename.
  const fs::path dir = fs::temp_directory_path() / "ayther_audio_pack_builder";
  fs::remove_all(dir);
  check(static_cast<bool>(b.write(dir.string())), "T-1: the pack is written");
  std::string catalog;
  std::vector<uint8_t> scores;
  {
    std::ifstream c(dir / "audio" / "catalog.toml", std::ios::binary);
    catalog.assign(std::istreambuf_iterator<char>(c), {});
    std::ifstream bin(dir / "audio" / "scores.bin", std::ios::binary);
    scores.assign(std::istreambuf_iterator<char>(bin), {});
  }
  check(catalog == files->catalog_toml && scores == files->scores_bin,
        "T-1: the folder holds the same bytes as memory");
  check(!fs::exists(dir / "audio" / "catalog.toml.tmp"),
        "T-1: no temporary file is left");
  fs::remove_all(dir);
}

/// Expects `b` to be rejected with `code`, in both languages.
void expect_rejected(const AudioPackBuilder &b, const std::string &code) {
  const auto en = b.validate("en");
  const auto es = b.validate("es");
  check(!en.ok && en.code == code && !en.message.empty() && es.code == code &&
            es.message != en.message,
        "T-2: " + code + " (got " + en.code + ")");
  const fs::path dir = fs::temp_directory_path() / "ayther_builder_rejected";
  fs::remove_all(dir);
  (void)b.write(dir.string());
  check(!fs::exists(dir / "audio" / "catalog.toml"),
        "T-2: " + code + " writes nothing");
}

void t2_rejections() {
  {
    AudioPackBuilder b("   ");
    expect_rejected(b, "FORMAT_INVALID_IDENTITY");
  }
  {
    AudioPackBuilder b;
    b.add_extension("lab_broken", false, "= not toml");
    expect_rejected(b, "CATALOG_PARSE_ERROR");
  }
  {
    AudioPackBuilder b;
    b.add_extension("future_feature", true, "level = 1");
    expect_rejected(b, "CATALOG_UNSUPPORTED_EXTENSION");
  }
  {
    AudioPackBuilder b("x", 0); // the effects limit is 1..=32
    expect_rejected(b, "CATALOG_INVALID_FIELD");
  }
  {
    AudioPackBuilder b;
    simple_score(b, "s");
    b.add_piece(piece("p", "s"));
    b.add_piece(piece("p", "s"));
    expect_rejected(b, "CATALOG_DUPLICATE_ID");
  }
  {
    AudioPackBuilder b;
    b.add_piece(piece("p", "nowhere"));
    expect_rejected(b, "CROSS_MISSING_SCORE");
  }
  {
    AudioPackBuilder b;
    b.add_score(score("s"));
    b.add_note("s", note(10, 15, 0));
    b.add_note("s", note(5, 8, 0));
    b.add_segment("s", segment(1, 0, 20, "main"));
    b.add_unreplaced_score("u", "s", 2);
    expect_rejected(b, "CROSS_UNORDERED_NOTES");
  }
  {
    AudioPackBuilder b;
    simple_score(b, "s");
    b.add_sequence(sequence("q", "", "s"));
    b.add_correspondence("q", 20, 2000);
    b.add_correspondence("q", 10, 1000);
    expect_rejected(b, "CROSS_INVALID_CORRESPONDENCE");
  }
  {
    AudioPackBuilder b;
    simple_score(b, "s");
    b.add_sequence(sequence("q", "", "s"));
    b.add_tempo_variant("q", "same", "audio/hd/q2.ogg", 1, 1);
    expect_rejected(b, "CROSS_TEMPO_VARIANT_INVALID");
  }
  {
    AudioPackBuilder b;
    simple_score(b, "s");
    b.add_piece(piece("p", "s"));
    b.add_part("p", part(1, "a", true));
    b.add_part("p", part(2, "b", true));
    auto a = sequence("a", "p", "s", 0);
    a.has_part_id = 1;
    a.part_id = 1;
    auto bb = sequence("b", "p", "s", 1);
    bb.has_part_id = 1;
    bb.part_id = 2;
    b.add_sequence(a);
    b.add_sequence(bb);
    expect_rejected(b, "CROSS_PART_POLICY_MISMATCH");
  }
  {
    // Two parts: a Sequence without part_id, then two on the same part.
    AudioPackBuilder b;
    simple_score(b, "s");
    b.add_piece(piece("p", "s"));
    b.add_part("p", part(1, "a", true));
    b.add_part("p", part(2, "b", true));
    b.add_sequence(sequence("a", "p", "s"));
    expect_rejected(b, "CROSS_PART_LINK_INVALID");
  }
  {
    AudioPackBuilder b;
    simple_score(b, "s");
    b.add_piece(piece("p", "s"));
    b.add_part("p", part(1, "a", true));
    b.add_part("p", part(2, "b", true));
    auto a = sequence("a", "p", "s");
    a.has_part_id = 1;
    a.part_id = 1;
    auto bb = sequence("b", "p", "s");
    bb.has_part_id = 1;
    bb.part_id = 1;
    b.add_sequence(a);
    b.add_sequence(bb);
    expect_rejected(b, "CROSS_PART_LINK_INVALID");
  }
  {
    AudioPackBuilder b;
    simple_score(b, "s");
    b.add_sequence(sequence("q", "", "s"));
    b.set_asset_length("audio/hd/q.ogg", 100); // the entry point is 441
    expect_rejected(b, "CROSS_HD_POS_OUT_OF_RANGE");
  }
  {
    AudioPackBuilder b;
    simple_score(b, "s");
    b.add_piece(piece("p", "s"));
    for (uint32_t i = 1; i <= 33; ++i) // at most 32 parts
      b.add_part("p", part(i, "part" + std::to_string(i), true));
    expect_rejected(b, "LIMIT_EXCEEDED");
  }
  {
    AudioPackBuilder b;
    b.add_score(score("s"));
    for (uint64_t i = 0; i <= 65536; ++i) // at most 65 536 notes a score
      b.add_note("s", note(i, i + 1, 0));
    b.add_segment("s", segment(1, 0, 65537, "main"));
    b.add_unreplaced_score("u", "s", 2);
    expect_rejected(b, "SCORES_LIMIT_EXCEEDED");
  }
  // The rest cannot come out of the builder: it writes the format header
  // itself (PACK_LEGACY_FORMAT_UNSUPPORTED, FORMAT_MISSING_VERSION,
  // FORMAT_UNSUPPORTED_VERSION, FORMAT_FINGERPRINT_MISMATCH), only the
  // standard keys (CATALOG_UNKNOWN_KEY) and a well-formed binary
  // (SCORES_TRUNCATED, SCORES_BAD_MAGIC, SCORES_UNSUPPORTED_VERSION,
  // SCORES_CRC_MISMATCH, SCORES_UNKNOWN_REQUIRED_BLOCK). The reader's own
  // tests reject them (audio_pack_ffi_test, core audio_pack tests).

  // The add functions refuse what has no parent.
  AudioPackBuilder b;
  check(!b.add_part("missing", part(1, "a", true)) &&
            !b.add_correspondence("missing", 0, 0) &&
            !b.add_note("missing", note(0, 1, 0)) &&
            !b.add_extension("not a key", false, ""),
        "T-2: an unknown parent or a bad name is refused at once");
  // And an empty builder is a valid pack without audio (RF-14.2, AL-0.09).
  check(static_cast<bool>(b.validate()), "an empty pack is valid");
}

} // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  t1_round_trip();
  t2_rejections();
  std::printf("%s (%d failures)\n", failures == 0 ? "OK" : "FAILED", failures);
  return failures == 0 ? 0 : 1;
}
