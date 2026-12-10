#pragma once

#include "audio_recognition/catalog.hpp"
#include "audio_recognition/types.hpp"

#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ayther::audio_recognition {

struct SoundFontAssignment {
  uint64_t instrument_id = 0;
  LaneKind lane = LaneKind::main_music;
  uint8_t bank = 0;
  uint8_t program = 0;
  bool loaded = true;
};

struct SoundFontNoteAction {
  uint8_t chip = 0;
  uint8_t channel = 0;
  uint8_t pitch = 255;
  uint8_t bank = 0;
  uint8_t program = 0;
  LaneKind lane = LaneKind::main_music;
  uint32_t crossfade_ms = 5;
};

struct SoundFontFrameOutput {
  uint32_t mute_mask = 0;
  std::vector<SoundFontNoteAction> synth_notes;
  std::vector<NoteAttribution> attributions;
  bool emit_load_warning = false;
};

/// Live SoundFont router operating directly on the note stream without
/// requiring a Lab-analysed take (M-16, A9, RF-12.1..12.5).
class LiveSoundFontRouter {
public:
  void register_assignment(SoundFontAssignment assignment);
  void set_assignment_loaded(uint64_t instrument_id, bool loaded);
  void clear();

  /// Evaluates incoming frame events. Notes already covered by HD audio
  /// (`hd_covered_mask` bits via `ayther_chan_bit`) are left to HD (RF-12.2).
  /// Notes on uncovered channels (e.g. percussion of a partial piece, RF-12.5)
  /// are routed to SoundFont if loaded, or fall back to unmuted original on
  /// load failure (RF-12.3).
  [[nodiscard]] SoundFontFrameOutput
  process_frame(const std::vector<NoteEvent> &events,
                uint32_t hd_covered_mask = 0);

private:
  std::unordered_map<uint64_t, SoundFontAssignment> assignments_;
  std::unordered_set<uint64_t> warned_failures_;
};

} // namespace ayther::audio_recognition
