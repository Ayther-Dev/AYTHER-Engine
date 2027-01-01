#include "audio_recognition/late_entry.hpp"
#include "audio_recognition/pipeline.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

// The playback window (RF-7.13): a piece has one as long as its score. While
// what it expects keeps coming, nothing takes its place, even with half of its
// channels lost; the score over, the same music is a restart.

namespace {

using namespace ayther::audio_recognition;

void expect(const std::string &got, const std::string &want, const int line) {
  if (got != want) {
    std::fprintf(stderr, "line %d\n  got  %s\n  want %s\n", line, got.c_str(),
                 want.c_str());
    std::abort();
  }
}
#define EXPECT(got, want) expect((got), (want), __LINE__)

struct Note {
  GameTick tick = 0;
  uint8_t channel = 0;
  uint8_t pitch = 0;
  bool trusted = true;
};
using Notes = std::vector<Note>;

constexpr GameTick kLength = 8;

uint64_t signature_of(const Note &n) { return n.channel * 1000u + n.pitch; }

struct Section {
  std::string id;
  Notes notes;
  bool effect = false;
};

Catalog catalog_of(const std::vector<Section> &sections,
                   std::vector<CatalogOrderLane> order = {}) {
  std::vector<CatalogPiece> pieces;
  std::vector<CatalogSequence> seqs;
  std::vector<CatalogScore> scores;
  for (const auto &section : sections) {
    CatalogScore sc;
    sc.id = "sc_" + section.id;
    for (const auto &note : section.notes) {
      ScoreNote n;
      n.start_tick = note.tick;
      n.end_tick = note.tick + kLength;
      n.channel = note.channel;
      n.signature = signature_of(note);
      n.instrument = note.channel + 1u;
      n.pitch = note.pitch;
      n.part_id = 1;
      sc.notes.push_back(n);
    }
    CatalogPiece p;
    p.id = section.id;
    p.score_id = sc.id;
    p.lane = section.effect ? LaneKind::effects : LaneKind::main_music;
    p.parts.push_back({1, "all", true, false});
    CatalogSequence s;
    s.id = s.piece_id = section.id;
    s.score_id = sc.id;
    s.part_id = 1;
    s.lane = p.lane;
    s.hd_asset_path = "audio/" + section.id + ".ogg";
    scores.push_back(std::move(sc));
    pieces.push_back(std::move(p));
    seqs.push_back(std::move(s));
  }
  return Catalog::from_data("window", 8, std::move(pieces), std::move(seqs),
                            std::move(scores), std::move(order));
}

Notes shifted(Notes notes, const GameTick by) {
  for (auto &n : notes) {
    n.tick += by;
  }
  return notes;
}

Notes operator+(Notes a, const Notes &b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

/// Music whose notes never repeat, over `channels` channels.
Notes tune(const GameTick length, const uint8_t channels,
           const uint8_t pitch = 20) {
  Notes out;
  for (GameTick t = 0; t < length; t += 10) {
    for (uint8_t c = 0; c < channels; ++c) {
      out.push_back({t, c, static_cast<uint8_t>(pitch + t / 10)});
    }
  }
  return out;
}

/// What the game plays; `frame:what` of every change of the main music, with
/// the place for those that enter inside the score.
std::string play(const Catalog &cat, const Notes &game) {
  std::map<uint32_t, std::vector<NoteEvent>> frames;
  uint32_t last = 0;
  for (const auto &n : game) {
    NoteEvent ev;
    ev.frame = static_cast<uint32_t>(n.tick);
    ev.tick = n.tick;
    ev.channel = n.channel;
    ev.signature = signature_of(n);
    ev.instrument = n.channel + 1u;
    ev.pitch = ev.initial_pitch = n.pitch;
    ev.trusted = n.trusted;
    frames[ev.frame].push_back(ev);
    ev.kind = NoteEventKind::note_off;
    ev.frame += kLength;
    ev.tick += kLength;
    auto &end = frames[ev.frame];
    end.insert(end.begin(), ev);
    last = std::max(last, ev.frame);
  }
  RecognitionPipeline pipe(cat);
  std::string out;
  for (uint32_t f = 0; f <= last + 4; ++f) {
    const auto r = pipe.process_frame(f, f, frames[f]);
    for (const auto &d : r.frame_decisions.decisions) {
      std::string what;
      switch (d.kind) {
      case DecisionKind::open_piece:
      case DecisionKind::replace_piece:
        what = d.piece_id;
        break;
      case DecisionKind::open_effect:
        what = d.sequence_id;
        break;
      case DecisionKind::restart_piece:
        what = "again";
        break;
      case DecisionKind::close_piece:
        what = "end";
        break;
      case DecisionKind::relocate:
      case DecisionKind::late_entry:
      case DecisionKind::resumption:
        what = "@" + std::to_string(d.score_tick);
        break;
      default:
        continue;
      }
      out += (out.empty() ? "" : " ") + std::to_string(f) + ":" + what;
    }
  }
  return out;
}

/// A sound takes half of the channels for a while: nothing changes.
void test_half_of_the_channels_lost() {
  const Notes music = tune(300, 6);
  const Catalog cat = catalog_of({{"song", music}});
  const std::string whole = play(cat, music);
  Notes game;
  for (const auto &n : music) {
    const bool taken = n.channel < 3 && n.tick >= 100 && n.tick < 200;
    game.push_back({n.tick, n.channel,
                    static_cast<uint8_t>(taken ? n.pitch + 100 : n.pitch)});
  }
  EXPECT(play(cat, game), whole);
}

/// The same with an instrument nobody knows: its notes are not missing.
void test_unknown_instrument() {
  const Notes music = tune(300, 6);
  const Catalog cat = catalog_of({{"song", music}});
  const std::string whole = play(cat, music);
  Notes game = music;
  for (auto &n : game) {
    n.trusted = n.channel >= 2;
  }
  EXPECT(play(cat, game), whole);
}

/// The game stops the music and it goes on from the same note.
void test_the_game_stops_the_music() {
  const Notes music = tune(300, 6);
  const Catalog cat = catalog_of({{"song", music}});
  Notes game;
  for (const auto &n : music) {
    game.push_back({n.tick >= 150 ? n.tick + 40 : n.tick, n.channel, n.pitch});
  }
  EXPECT(play(cat, game), "0:song 169:end 190:song 190:@150 341:end");
}

/// Three times written: the third is still the same window, the fourth is a
/// restart.
void test_repetitions() {
  const Notes once = tune(60, 3);
  const Notes three = once + shifted(once, 60) + shifted(once, 120);
  const Catalog cat = catalog_of({{"song", three}});
  EXPECT(play(cat, three), "0:song 181:end");
  EXPECT(play(cat, three + shifted(once, 180)), "0:song 180:again");
}

/// A drum repeats all along: it does not take every place late entry has.
void test_late_entry_among_repeated_bars() {
  Notes first;
  Notes second;
  for (GameTick t = 0; t < 4000; t += 10) {
    first.push_back({t, 5, 9});
    second.push_back({t, 5, 9});
  }
  second = second + shifted(tune(400, 1, 30), 2000);
  std::sort(second.begin(), second.end(),
            [](const Note &a, const Note &b) { return a.tick < b.tick; });
  const Catalog cat = catalog_of({{"drum", first}, {"song", second}});
  Notes game;
  for (const auto &n : second) {
    if (n.tick >= 2100 && n.tick < 2300) {
      game.push_back({n.tick - 2100, n.channel, n.pitch});
    }
  }
  const std::string got = play(cat, game);
  if (got.find("song") == std::string::npos ||
      got.find("drum", got.find("song")) != std::string::npos) {
    EXPECT(got, "the song, and it stays");
  }
}

/// The game stops the music right where a section ends: the next one written
/// enters with its first note, even if another one starts alike.
void test_next_section_after_a_stop() {
  const Notes a = tune(100, 3, 20);
  const Notes b = tune(60, 3, 50) + shifted(tune(40, 3, 70), 60);
  const Notes c = tune(60, 3, 50) + shifted(tune(40, 3, 90), 60);
  const Catalog cat = catalog_of({{"a", a}, {"c", c}, {"b", b}},
                                 {{"p", 0, {"a", "b", "c"}, {{0, 2}}}});
  EXPECT(play(cat, a + shifted(b, 140)), "0:a 101:end 140:b 140:@0 241:end");
}

/// An effect plays its first chord several times: each is its own, not a new
/// shot. The same chord out of time, or with the score over, is one.
void test_effect_that_repeats_its_chord() {
  const auto chord = [](const GameTick t, const uint8_t pitch) {
    return Notes{{t, 4, pitch}, {t, 5, static_cast<uint8_t>(pitch + 1)}};
  };
  const Notes shot = chord(0, 21) + chord(10, 27) + chord(20, 21) +
                     chord(30, 29) + chord(40, 21);
  const Catalog cat = catalog_of({{"shot", shot, true}});
  EXPECT(play(cat, shot), "0:shot");
  EXPECT(play(cat, shot + shifted(shot, 60)), "0:shot 60:shot");
  // Shot again in the middle: what was left of the first is not heard.
  const Notes cut = chord(0, 21) + chord(10, 27);
  EXPECT(play(cat, cut + shifted(shot, 15)), "0:shot 15:shot");
}

/// A beat of the music that is also how another song starts, with a channel
/// nobody wrote playing along: the music expected it, and keeps its place.
void test_shared_beat_keeps_the_music() {
  Notes song;
  Notes unwritten;
  for (GameTick t = 0; t < 390; t += 13) {
    if (t % 39 == 0) {
      song.push_back({t, 0, static_cast<uint8_t>(40 + t / 39)});
    }
    song.push_back({t, 1, 60});
    if (t >= 117 && t < 325) {
      unwritten.push_back({t, 2, 70});
    }
  }
  const Notes other = {{0, 1, 60},  {0, 2, 70},  {13, 1, 60}, {13, 2, 70},
                       {26, 1, 61}, {26, 2, 71}, {39, 1, 62}, {39, 2, 72}};
  const Catalog cat = catalog_of({{"song", song}, {"other", other}});
  EXPECT(play(cat, song + unwritten), "0:song 388:end");
}

} // namespace

int main() {
  test_shared_beat_keeps_the_music();
  test_effect_that_repeats_its_chord();
  test_half_of_the_channels_lost();
  test_unknown_instrument();
  test_the_game_stops_the_music();
  test_repetitions();
  test_late_entry_among_repeated_bars();
  test_next_section_after_a_stop();
  return 0;
}
