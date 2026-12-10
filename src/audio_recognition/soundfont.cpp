#include "audio_recognition/soundfont.hpp"

#include <ayther/ayther_core_ffi.h>

namespace ayther::audio_recognition {

void LiveSoundFontRouter::register_assignment(SoundFontAssignment assignment) {
  assignments_[assignment.instrument_id] = assignment;
}

void LiveSoundFontRouter::set_assignment_loaded(const uint64_t instrument_id,
                                                const bool loaded) {
  const auto it = assignments_.find(instrument_id);
  if (it != assignments_.end()) {
    it->second.loaded = loaded;
  }
}

void LiveSoundFontRouter::clear() {
  assignments_.clear();
  warned_failures_.clear();
}

SoundFontFrameOutput
LiveSoundFontRouter::process_frame(const std::vector<NoteEvent> &events,
                                   const uint32_t hd_covered_mask) {
  SoundFontFrameOutput out;
  for (const auto &ev : events) {
    const auto it = assignments_.find(ev.instrument);
    if (it == assignments_.end()) {
      continue;
    }
    const SoundFontAssignment &assign = it->second;
    const uint32_t chan_bit = ayther_chan_bit(ev.chip, ev.channel);

    // RF-12.2: active HD audio takes precedence over SoundFont.
    if ((hd_covered_mask & chan_bit) != 0u) {
      continue;
    }

    NoteAttribution attr;
    attr.chip = ev.chip;
    attr.channel = ev.channel;
    attr.signature = ev.signature;
    attr.lane = assign.lane;

    if (!assign.loaded) {
      // RF-12.3: fallback to original unmuted + one-time warning.
      attr.muted = false;
      if (warned_failures_.insert(assign.instrument_id).second) {
        out.emit_load_warning = true;
      }
      out.attributions.push_back(std::move(attr));
      continue;
    }

    attr.muted = true;
    out.mute_mask |= chan_bit;
    out.attributions.push_back(std::move(attr));

    SoundFontNoteAction act;
    act.chip = ev.chip;
    act.channel = ev.channel;
    act.pitch = ev.pitch;
    act.bank = assign.bank;
    act.program = assign.program;
    act.lane = assign.lane;
    act.crossfade_ms = 5;
    out.synth_notes.push_back(std::move(act));
  }
  return out;
}

} // namespace ayther::audio_recognition
