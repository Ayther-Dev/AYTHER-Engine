// Spec 015 AL-0.05 (spec 013 T-8.01, M-20): what the session plays for each
// decision of the audio recognition model. The player only translates: every
// case builds the decisions the model emits and checks the mixer commands.
#include "session/audio_decision_player.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace ayther::audio_recognition;
using ayther::session::AudioDecisionPlayer;
using ayther::session::AudioMixCommand;
using Kind = AudioMixCommand::Kind;

int failures = 0;
void check(bool condition, const char *message) {
  if (!condition)
    ++failures;
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

CatalogSequence sequence(const std::string &id, const std::string &piece,
                         LaneKind lane, bool fixed = true) {
  CatalogSequence s;
  s.id = id;
  s.piece_id = piece;
  s.score_id = "score";
  s.hd_asset_path = "audio/" + id + ".ogg";
  s.lane = lane;
  s.fixed = fixed;
  s.fade_in_ms = 10;
  s.fade_out_ms = 120;
  return s;
}

/// A battle piece with a fixed and a dynamic part, an independent drum
/// line, an effect and two voices. The battle parts are linked by `part_id`
/// only: their names differ from the Sequence ids and the drums come first
/// in the catalog.
Catalog catalog() {
  CatalogPiece battle;
  battle.id = "battle";
  battle.score_id = "score";
  battle.lane = LaneKind::main_music;
  battle.parts = {CatalogPart{1, "Lead", true, false},
                  CatalogPart{2, "Drums", false, false}};
  CatalogPiece title;
  title.id = "title";
  title.score_id = "score";
  title.lane = LaneKind::main_music;
  title.parts = {CatalogPart{1, "title_all", true, false}};

  auto lead = sequence("battle_lead", "battle", LaneKind::main_music);
  lead.entry_point_samples = 480;
  lead.part_id = 1;
  auto drums = sequence("battle_drums", "battle", LaneKind::main_music, false);
  drums.part_id = 2;
  // A faster version of the battle (D-8): five game ticks per six score
  // ticks. The lead's recording starts 100 samples in.
  lead.tempo_variants = {TempoVariant{"fast",
                                      (5ULL << 32) / 6,
                                      "audio/battle_lead_fast.ogg",
                                      {CorrespondencePoint{0, 100}}}};
  drums.tempo_variants = {TempoVariant{
      "fast", (5ULL << 32) / 6, "audio/battle_drums_fast.ogg", {}}};
  auto title_all = sequence("title_all", "title", LaneKind::main_music);
  auto indep = sequence("bongos", "", LaneKind::main_music);
  indep.independent = true;
  auto sword = sequence("sword", "", LaneKind::effects);
  sword.volume_eighth_db = -48; // -6 dB
  auto shout = sequence("shout", "", LaneKind::voices);
  auto scream = sequence("scream", "", LaneKind::voices);

  CatalogScore score;
  score.id = "score";
  score.capture_fps_num = 60;
  score.capture_fps_den = 1;
  return Catalog::from_data(
      "test", 8, {battle, title},
      {drums, lead, title_all, indep, sword, shout, scream}, {score});
}

Decision decision(DecisionKind kind, const std::string &piece,
                  const std::string &seq = {}) {
  Decision d;
  d.kind = kind;
  d.piece_id = piece;
  d.sequence_id = seq;
  const auto lane_of = [](const std::string &id) {
    if (id == "sword")
      return LaneKind::effects;
    if (id == "shout" || id == "scream")
      return LaneKind::voices;
    return LaneKind::main_music;
  };
  d.lane = lane_of(seq);
  return d;
}

PipelineFrameResult frame(std::vector<Decision> decisions,
                          float game_volume = 1.0f, bool hd = true,
                          uint32_t at = 0) {
  PipelineFrameResult r;
  r.frame_decisions.frame = at;
  r.frame_decisions.decisions = std::move(decisions);
  r.game_volume_factor = game_volume;
  r.hd_playback_allowed = hd;
  return r;
}

size_t count(const std::vector<AudioMixCommand> &cmds, Kind kind) {
  size_t n = 0;
  for (const auto &c : cmds)
    n += c.kind == kind ? 1 : 0;
  return n;
}

const AudioMixCommand *find(const std::vector<AudioMixCommand> &cmds, Kind kind,
                            const std::string &seq) {
  for (const auto &c : cmds)
    if (c.kind == kind && c.sequence_id == seq)
      return &c;
  return nullptr;
}

/// RF-5.1: a piece recognized 45 frames after its first note starts 45 frames
/// into its recording, not at the beginning.
void test_late_opening_is_in_time() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  Decision d = decision(DecisionKind::open_piece, "battle");
  d.opening_elapsed = 45;
  const auto cmds = player.apply(frame({d}));
  const auto *start = find(cmds, Kind::start, "battle_lead");
  check(start != nullptr && start->offset_samples == 480 + 45 * 800,
        "a late opening starts in time with the first note");
}

/// The piece chosen in a tie was not the one playing: both sound together
/// during the crossfade, and the new one enters where the music is.
void test_correction_is_a_crossfade() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  (void)player.apply(frame({decision(DecisionKind::open_piece, "title")}));
  Decision d = decision(DecisionKind::replace_piece, "battle");
  d.opening_elapsed = 45;
  d.fade_ms = 50;
  const auto cmds = player.apply(frame({d}));
  const auto *start = find(cmds, Kind::start, "battle_lead");
  const bool faded_out =
      std::any_of(cmds.begin(), cmds.end(), [](const AudioMixCommand &c) {
        return c.kind == Kind::stop && c.fade_ms == 50;
      });
  check(start != nullptr && start->fade_ms == 50 &&
            start->offset_samples == 480 + 45 * 800 && faded_out,
        "a correction crossfades into its position");
}

void test_open_starts_fixed_parts() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  const auto cmds =
      player.apply(frame({decision(DecisionKind::open_piece, "battle")}));
  const auto *lead = find(cmds, Kind::start, "battle_lead");
  check(count(cmds, Kind::start) == 1 && lead != nullptr,
        "open_piece starts the fixed part only");
  check(lead && lead->offset_samples == 480 && lead->fade_ms == 10 &&
            lead->asset_path == "audio/battle_lead.ogg",
        "the part starts at its entry point with its fade-in");
  check(lead && lead->key == AudioDecisionPlayer::voice_key("battle_lead"),
        "the voice key is the Sequence's");
  check(player.playing("battle_lead") && !player.playing("battle_drums"),
        "the player knows what plays");
}

/// Only the main music is followed note by note: in another lane nothing would
/// bring a dynamic part in, so it sounds from the start.
void test_dynamic_parts_out_of_the_main_lane() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  Decision open = decision(DecisionKind::open_piece, "battle");
  open.lane = LaneKind::secondary_music;
  (void)player.apply(frame({open}));
  check(player.playing("battle_lead") && player.playing("battle_drums"),
        "an interruption starts all its parts");
}

void test_part_entry_and_close() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  (void)player.apply(frame({decision(DecisionKind::open_piece, "battle")}));
  Decision entry = decision(DecisionKind::part_entry, "battle");
  entry.part_id = 2;
  entry.score_tick = 60; // one second into the score
  auto cmds = player.apply(frame({entry}));
  const auto *drums = find(cmds, Kind::start, "battle_drums");
  check(drums != nullptr, "part_entry starts the dynamic part");
  check(drums && drums->offset_samples == 48000,
        "the part enters at the current position (60 ticks = 48000 samples)");
  Decision close = decision(DecisionKind::close_part, "battle");
  close.part_id = 2;
  close.fade_ms = 100;
  cmds = player.apply(frame({close}));
  const auto *stop = find(cmds, Kind::stop, "battle_drums");
  check(stop && stop->fade_ms == 100 && !player.playing("battle_drums") &&
            player.playing("battle_lead"),
        "close_part stops that part only, with its fade");
}

void test_late_entry_coalesces_with_open() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  Decision late = decision(DecisionKind::late_entry, "battle");
  late.score_tick = 30;
  late.fade_ms = 5;
  const auto cmds =
      player.apply(frame({decision(DecisionKind::open_piece, "battle"), late}));
  const auto *lead = find(cmds, Kind::start, "battle_lead");
  check(count(cmds, Kind::start) == 1,
        "an opening and its late entry are one start");
  check(lead && lead->offset_samples == 480 + 24000 && lead->fade_ms == 5,
        "the start is at the late-entry position, with its fade");
}

void test_replace_and_close() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  (void)player.apply(frame({decision(DecisionKind::open_piece, "battle")}));
  auto cmds =
      player.apply(frame({decision(DecisionKind::replace_piece, "title")}));
  const auto *stop = find(cmds, Kind::stop, "battle_lead");
  check(stop && stop->fade_ms == 120,
        "a new piece stops the previous one with its fade-out");
  check(find(cmds, Kind::start, "title_all") != nullptr,
        "and starts its own parts");
  cmds = player.apply(frame({decision(DecisionKind::close_piece, "title")}));
  check(find(cmds, Kind::stop, "title_all") != nullptr &&
            player.voice_count() == 0,
        "close_piece stops the piece");
}

void test_restart_piece() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  (void)player.apply(frame({decision(DecisionKind::open_piece, "battle")}));
  const auto cmds =
      player.apply(frame({decision(DecisionKind::restart_piece, "battle")}));
  check(find(cmds, Kind::stop, "battle_lead") != nullptr &&
            find(cmds, Kind::start, "battle_lead") != nullptr,
        "a restart stops and starts the part again");
  check(player.voice_count() == 1, "one voice after the restart");
}

void test_relocate_and_resume() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  (void)player.apply(frame({decision(DecisionKind::open_piece, "battle")}));
  Decision rel = decision(DecisionKind::relocate, "battle");
  rel.score_tick = 120;
  rel.fade_ms = 50;
  auto cmds = player.apply(frame({rel}));
  const auto *lead = find(cmds, Kind::start, "battle_lead");
  check(lead && lead->offset_samples == 480 + 96000 && lead->fade_ms == 50,
        "relocate moves the part to the model's position");
  check(find(cmds, Kind::start, "battle_drums") == nullptr,
        "a dynamic part that is not playing stays out");
  Decision res = decision(DecisionKind::resumption, "", "bongos");
  res.score_tick = 6;
  cmds = player.apply(frame({res}));
  check(find(cmds, Kind::start, "bongos") != nullptr,
        "a resumption of an independent starts it at its position");
}

void test_effects_copies() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  auto cmds =
      player.apply(frame({decision(DecisionKind::open_effect, "", "sword"),
                          decision(DecisionKind::open_effect, "", "sword")}));
  check(count(cmds, Kind::start) == 2 && cmds[0].key != cmds[1].key,
        "two copies of an effect are two voices");
  check(cmds[0].gain > 0.49f && cmds[0].gain < 0.51f,
        "the authored volume is the voice's gain (-6 dB)");
  const uint64_t first = cmds[0].key;
  Decision cut = decision(DecisionKind::cut_effect_copy, "", "sword");
  cut.fade_ms = 20;
  cmds = player.apply(frame({cut}));
  check(cmds.size() == 1 && cmds[0].kind == Kind::stop &&
            cmds[0].key == first && player.voice_count() == 1,
        "cut_effect_copy stops the oldest copy");
  cmds =
      player.apply(frame({decision(DecisionKind::drop_effect, "", "sword")}));
  check(cmds.empty(), "drop_effect plays nothing");
}

void test_voices_replace() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  (void)player.apply(frame({decision(DecisionKind::open_voice, "", "shout")}));
  Decision repl = decision(DecisionKind::replace_voice, "", "scream");
  repl.fade_ms = 20;
  const auto cmds = player.apply(frame({repl}));
  check(find(cmds, Kind::stop, "shout") != nullptr &&
            find(cmds, Kind::start, "scream") != nullptr &&
            player.voice_count() == 1,
        "a new voice replaces the one that sounds");
}

void test_game_volume_and_hd_off() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  auto cmds =
      player.apply(frame({decision(DecisionKind::open_piece, "battle")}, 0.5f));
  check(count(cmds, Kind::game_gain) == 1,
        "a new voice gets the current game volume");
  cmds = player.apply(frame({}, 0.5f));
  check(cmds.empty(), "an unchanged game volume sends nothing");
  cmds = player.apply(frame({}, 0.25f));
  check(count(cmds, Kind::game_gain) == 1 && cmds[0].gain == 0.25f,
        "a change of game volume reaches every voice");
  cmds = player.apply(frame({decision(DecisionKind::open_voice, "", "shout")},
                            0.25f, /*hd=*/false));
  check(count(cmds, Kind::stop) == 1 && count(cmds, Kind::start) == 0 &&
            player.sounding_count() == 0,
        "with HD off every voice stops and nothing starts");
  check(player.voice_count() == 2,
        "but the model's decisions still count (the voice it opened)");
}

void test_resume_where_the_music_is() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  (void)player.apply(
      frame({decision(DecisionKind::open_piece, "battle")}, 1.0f, true, 10));
  // HD off at frame 20 (or a re-simulated stretch): the mixer goes quiet.
  auto cmds = player.apply(frame({}, 1.0f, false, 20));
  check(count(cmds, Kind::stop) == 1 && player.sounding_count() == 0,
        "HD off stops the sounding voice");
  cmds = player.apply(frame({}, 1.0f, true, 20), /*heard=*/false);
  check(cmds.empty(), "an unheard frame sends nothing more");
  // Heard again at frame 70: 60 frames after the start, one second.
  cmds = player.apply(frame({}, 1.0f, true, 70));
  const auto *lead = find(cmds, Kind::start, "battle_lead");
  check(lead && lead->offset_samples == 480 + 48000,
        "the voice resumes where the music is (RF-9.6)");
  check(player.sounding_count() == 1, "and sounds again");
  // A voice closed while unheard does not come back.
  (void)player.apply(frame({}, 1.0f, true, 80), false);
  (void)player.apply(
      frame({decision(DecisionKind::close_piece, "battle")}, 1.0f, true, 81),
      false);
  cmds = player.apply(frame({}, 1.0f, true, 90));
  check(cmds.empty() && player.voice_count() == 0,
        "a piece closed while unheard stays closed");
}

/// Positions are native samples of each asset: the time the score or the
/// game advanced is converted at the asset's own rate, not at 48 kHz.
void test_positions_at_the_asset_rate() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  player.set_asset_rate_lookup([](const std::string &asset) -> uint32_t {
    if (asset == "audio/battle_drums.ogg")
      return 44100;
    if (asset == "audio/battle_lead.ogg")
      return 32000;
    return 0; // unknown: the model's rate
  });
  (void)player.apply(
      frame({decision(DecisionKind::open_piece, "battle")}, 1.0f, true, 10));
  Decision entry = decision(DecisionKind::part_entry, "battle");
  entry.part_id = 2;
  entry.score_tick = 60; // one second into the score
  auto cmds = player.apply(frame({entry}, 1.0f, true, 10));
  const auto *drums = find(cmds, Kind::start, "battle_drums");
  check(drums && drums->offset_samples == 44100,
        "a 44.1 kHz part enters one second in at 44100 samples");
  // HD off, then heard again 60 frames (one second) after the start.
  (void)player.apply(frame({}, 1.0f, false, 20));
  cmds = player.apply(frame({}, 1.0f, true, 70));
  const auto *lead = find(cmds, Kind::start, "battle_lead");
  check(lead && lead->offset_samples == 480 + 32000,
        "a 32 kHz voice resumes one second later at its own rate");
  drums = find(cmds, Kind::start, "battle_drums");
  check(drums && drums->offset_samples == 44100 + 44100,
        "and the 44.1 kHz one at its own");

  AudioDecisionPlayer fallback(cat);
  fallback.set_asset_rate_lookup([](const std::string &) { return 0U; });
  (void)fallback.apply(frame({decision(DecisionKind::open_piece, "battle")}));
  cmds = fallback.apply(frame({entry}));
  drums = find(cmds, Kind::start, "battle_drums");
  check(drums && drums->offset_samples == 48000,
        "an asset of unknown rate uses the model's 48 kHz");
}

Decision tempo(TempoMode mode, int32_t variant, uint64_t score_tick,
               uint32_t fade_ms) {
  Decision d = decision(DecisionKind::tempo_variant_change, "battle");
  d.tempo_mode = mode;
  d.variant_index = variant;
  d.score_tick = score_tick;
  d.fade_ms = fade_ms;
  return d;
}

/// D-8 of spec 013: the game changes tempo during the battle.
void test_tempo_variant_switch() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  (void)player.apply(frame({decision(DecisionKind::open_piece, "battle")}));
  Decision entry = decision(DecisionKind::part_entry, "battle");
  entry.part_id = 2;
  entry.score_tick = 60;
  (void)player.apply(frame({entry}));

  // To the variant at score tick 120 (two seconds), with a 50 ms crossfade.
  auto cmds = player.apply(frame({tempo(TempoMode::variant, 0, 120, 50)}));
  const auto *lead_stop = find(cmds, Kind::stop, "battle_lead");
  const auto *drums_stop = find(cmds, Kind::stop, "battle_drums");
  check(lead_stop && drums_stop && lead_stop->fade_ms == 50 &&
            drums_stop->fade_ms == 50,
        "D-8: the recordings go with the crossfade");
  const AudioMixCommand *lead_fast = nullptr;
  const AudioMixCommand *drums_fast = nullptr;
  for (const auto &c : cmds)
    if (c.kind == Kind::start && c.asset_path == "audio/battle_lead_fast.ogg")
      lead_fast = &c;
    else if (c.kind == Kind::start &&
             c.asset_path == "audio/battle_drums_fast.ogg")
      drums_fast = &c;
  // Two seconds of score are 96000 samples; the variant plays them in 5/6.
  check(lead_fast && lead_fast->offset_samples == 100 + 80000 &&
            lead_fast->fade_ms == 50,
        "D-8: the lead's variant comes in at the same position, from its "
        "correspondence point");
  check(drums_fast && drums_fast->offset_samples == 80000,
        "D-8: the playing dynamic part moves to its variant too");
  check(player.voice_count() == 2 && player.sounding_count() == 2,
        "the variants replace the recordings");

  // A relocation while on the variant stays on the variant.
  Decision relocate = decision(DecisionKind::relocate, "battle");
  relocate.score_tick = 180;
  cmds = player.apply(frame({relocate}));
  const auto *moved = find(cmds, Kind::start, "battle_lead");
  check(moved && moved->asset_path == "audio/battle_lead_fast.ogg" &&
            moved->offset_samples == 100 + 120000,
        "a relocation on the variant places the variant");

  // No variant for the next tempo, `no_variant = original`: HD off.
  cmds =
      player.apply(frame({tempo(TempoMode::original_fallback, -1, 200, 100)}));
  check(count(cmds, Kind::stop) == 2 && count(cmds, Kind::start) == 0,
        "D-8: with no variant the HD goes with the closing fade");
  check(player.voice_count() == 2 && player.sounding_count() == 0,
        "the model still keeps both parts, silent");
  cmds = player.apply(frame({}, 0.5f));
  check(cmds.empty(), "a silent voice gets no game volume");

  // Back at the score's tempo at tick 240 (four seconds): the recordings
  // come back where the music is, without waiting for identification.
  cmds = player.apply(frame({tempo(TempoMode::score_tempo, -1, 240, 5)}));
  const auto *lead_back = find(cmds, Kind::start, "battle_lead");
  const auto *drums_back = find(cmds, Kind::start, "battle_drums");
  check(lead_back && lead_back->asset_path == "audio/battle_lead.ogg" &&
            lead_back->offset_samples == 480 + 192000 &&
            lead_back->fade_ms == 5,
        "D-8: back at the score's tempo the lead returns at its position");
  check(drums_back && drums_back->offset_samples == 192000,
        "and so does the dynamic part");
  check(count(cmds, Kind::stop) == 0 && player.sounding_count() == 2,
        "nothing silent needs stopping");

  // hd_unsynced keeps the recording that plays.
  cmds = player.apply(frame({tempo(TempoMode::hd_unsynced, -1, 260, 0)}));
  check(count(cmds, Kind::start) == 0 && count(cmds, Kind::stop) == 0,
        "hd_unsynced leaves the recording playing");
}

/// A part that enters while the music is on the original stays silent, and
/// one that enters on a variant plays the variant.
void test_part_entry_follows_the_tempo() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  (void)player.apply(frame({decision(DecisionKind::open_piece, "battle")}));
  (void)player.apply(frame({tempo(TempoMode::original_fallback, -1, 30, 100)}));
  Decision entry = decision(DecisionKind::part_entry, "battle");
  entry.part_id = 2;
  entry.score_tick = 60;
  auto cmds = player.apply(frame({entry}));
  check(cmds.empty() && player.voice_count() == 2,
        "a part entering on the original is kept, silent");
  cmds = player.apply(frame({tempo(TempoMode::variant, 0, 120, 5)}));
  check(count(cmds, Kind::start) == 2 && count(cmds, Kind::stop) == 0,
        "both parts come in on the variant");
  // A new pass of the piece starts at the score's tempo.
  cmds = player.apply(frame({decision(DecisionKind::restart_piece, "battle")}));
  const auto *lead = find(cmds, Kind::start, "battle_lead");
  check(lead && lead->asset_path == "audio/battle_lead.ogg",
        "a restart plays the authored recording");
}

void test_stop_all_and_reset() {
  const Catalog cat = catalog();
  AudioDecisionPlayer player(cat);
  (void)player.apply(frame({decision(DecisionKind::open_piece, "battle"),
                            decision(DecisionKind::open_voice, "", "shout")}));
  const auto cmds = player.stop_all(0);
  check(cmds.size() == 2 && player.voice_count() == 0,
        "stop_all stops every voice");
  player.reset();
  check(player.game_volume_factor() == 1.0f, "reset forgets the game volume");
}

} // namespace

/// A melody over the piece whose score ended keeps sounding until its
/// recording ends or the melody goes on; one that was cut stops.
void test_melody_rings_out() {
  std::vector<CatalogSequence> seqs;
  std::vector<CatalogScore> scores;
  for (const char *id : {"lead_a", "lead_b", "bells"}) {
    CatalogScore sc;
    sc.id = std::string("sc_") + id;
    sc.capture_fps_num = 60;
    sc.capture_fps_den = 1;
    sc.notes.resize(1);
    sc.notes.front().instrument = sc.id == "sc_bells" ? 2 : 1;
    auto s = sequence(id, "", LaneKind::main_music);
    s.independent = true;
    s.score_id = sc.id;
    seqs.push_back(s);
    scores.push_back(sc);
  }
  const Catalog cat = Catalog::from_data("ring", 8, {}, seqs, scores);
  const auto open = [](const char *id) {
    return decision(DecisionKind::open_independent, "", id);
  };
  Decision end = decision(DecisionKind::close_piece, "", "lead_a");
  end.rings_out = true;

  AudioDecisionPlayer player(cat);
  (void)player.apply(frame({open("lead_a")}));
  auto cmds = player.apply(frame({end}, 1.0f, true, 100));
  check(cmds.empty() && !player.playing("lead_a"),
        "the end of the score does not stop the recording");
  cmds = player.apply(frame({open("bells")}, 1.0f, true, 110));
  check(find(cmds, Kind::stop, "lead_a") == nullptr,
        "another instrument does not stop it");
  cmds = player.apply(frame({open("lead_b")}, 1.0f, true, 120));
  check(find(cmds, Kind::stop, "lead_a") != nullptr &&
            find(cmds, Kind::stop, "bells") == nullptr,
        "the same melody going on does");
  end.sequence_id = "lead_b";
  (void)player.apply(frame({end}, 1.0f, true, 200));
  (void)player.apply(frame({}, 1.0f, false, 201)); // HD off
  cmds = player.apply(frame({}, 1.0f, true, 300));
  check(find(cmds, Kind::start, "lead_b") == nullptr,
        "what was ringing does not come back");
  end.sequence_id = "bells";
  end.rings_out = false;
  cmds = player.apply(frame({end}, 1.0f, true, 301));
  check(find(cmds, Kind::stop, "bells") != nullptr,
        "a melody that was cut stops");
}

int main() {
  test_melody_rings_out();
  test_late_opening_is_in_time();
  test_correction_is_a_crossfade();
  test_open_starts_fixed_parts();
  test_part_entry_and_close();
  test_dynamic_parts_out_of_the_main_lane();
  test_late_entry_coalesces_with_open();
  test_replace_and_close();
  test_restart_piece();
  test_relocate_and_resume();
  test_effects_copies();
  test_voices_replace();
  test_game_volume_and_hd_off();
  test_resume_where_the_music_is();
  test_positions_at_the_asset_rate();
  test_tempo_variant_switch();
  test_part_entry_follows_the_tempo();
  test_stop_all_and_reset();
  std::printf("%s (%d failures)\n", failures == 0 ? "OK" : "FAILED", failures);
  return failures == 0 ? 0 : 1;
}
