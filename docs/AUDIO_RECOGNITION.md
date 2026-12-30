# AYTHER Audio Recognition Model (Spec 013)

## 1. Architecture Overview

The audio recognition domain lives in `src/audio_recognition/` as a pure C++20 integer/fixed-point library (`audio_recognition`), independent of game sessions, files, and mixers:

- **Lanes (`lanes.*`, RF-1):** Four explicit lanes (`main_music`, `secondary_music`, `effects`, `voices`). `main_music` tracks at most one piece plus coexisting `independent` sequences; `secondary_music` hosts interruptions; `effects` supports 1..32 simultaneous voices with `max_copies` and D-13 priority eviction; `voices` enforces limit 1 with priority replacement.
- **Note Matching & Filtering (`note_match.*`, `candidate_filter.*`, RF-2.2, RF-4):** Specificity weights (`exact = 3`, `instrument_and_pitch = 2`, `instrument_only = 1`), using `initial_pitch` so vibrato/portamento do not break matching. Candidate filter caps at `128` candidates per lane.
- **Completeness & Margin (`completeness.*`, `opening.*`, RF-5, D-30, DT-5, DT-6):** 64x64→128-bit cross-product completeness comparison (`completeness -> fulfilled_weight -> resumption_window -> priority`), requiring a 2-note-instant lead and RF-18.10 minimum evidence (4 notes across 2 instants) before deciding, except when an opening is completely explained.
- **Tracking & Tempo (`tracker.*`, `tempo.*`, RF-2.4, RF-2.5, RF-5.5, RF-7):** Segment/traversal cursor with ±2 frame tolerance, written rests, 250 ms deviation close, `sin_eventos` detection, excused occupied channels (`D-29`), 50 ms relocation after 2 consecutive instants, fixed vs dynamic parts (`RF-7.12`), Q32.32 Theil-Sen tempo measurement over 8 instants, 50 Hz session handling, tempo variants, and session tempo hypothesis.
- **Late Entry & Memory (`late_entry.*`, `memory.*`, RF-6, RF-8):** 2 s sliding-window late entry with staggered vs simultaneous tempo-variant search, correspondence-point HD sample calculation, unlimited detention memories, elapsed-interval resumption, and secondary-lane interruption coordination.
- **Conditions & Author Settings (`conditions.*`, RF-10, RF-11.1):** Adapter-supplied condition evaluation, 1..8 condition weights, 250 ms stability for adaptive alternatives and per-part conditions, and uniform author settings across all entry paths.
- **Game Volume & Live SoundFont (`game_volume.*`, `soundfont.*`, RF-9.7, RF-12):** 0.125 dB median intensity delta clamped to ≤ 0 dB with 100 ms smoothing (excluding uncontrolled channels), plus live SoundFont routing without requiring a Lab take.
- **Chip Settings & Audio State 2.0 (`chip_settings.*`, `audio_state.*`, RF-3, RF-13):** Contract 1.0 (`AytherChipSettingsSnapshot`), binary Audio State 2.0 (9 sections, CRC32C, ≤ 256 KiB), transactional restore, continuous rewind, speed != 1x, game reset, and pack change.
- **Unified Pipeline & Observation 2.0 (`pipeline.*`, `observation.cpp`, RF-15, RF-16):** Single deterministic pipeline shared by live gameplay, ARP v12 replay, and the public Lab API (`include/ayther/engine/audio_recognition.hpp`), emitting version 2.0 QA observations (`include/ayther/engine/audio_observation_v2.hpp`).

## 2. RNF-3 Limits Matrix

| Limit | Maximum | Tested Max & Max+1 | Test Target |
| --- | --- | --- | --- |
| Candidates per lane | 128 | 128 accepted, 129 `lane_exceeded` | `ayther_audio_recognition_filter_test`, `ayther_audio_recognition_rnf3_loc_test` |
| Effects simultaneous limit | 32 | 1, 8, 32 accepted; 33 rejected | `ayther_audio_recognition_lanes_test`, `ayther_pack_ffi_test` |
| Voices simultaneous limit | 1 | 1 active, 2nd evicts/rejects by priority | `ayther_audio_recognition_lanes_test` |
| Parts per piece | 32 | 32 accepted, 33 rejected | `ayther_core` (`audio_pack::validate`) |
| Tempo variants per sequence | 8 | 8 accepted, 9 rejected | `ayther_core` (`audio_pack::validate`) |
| Conditions per sequence | 16 | 16 accepted, 17 rejected | `ayther_core` (`audio_pack::validate`) |

## 3. RF-1 to RF-16 Traceability

| Requirement | Module(s) | Verification Test(s) |
| --- | --- | --- |
| RF-1 (Lanes, pieces, parts) | `catalog.*`, `lanes.*` | `ayther_audio_recognition_catalog_test`, `ayther_audio_recognition_lanes_test` |
| RF-2 (Scores, matching, tempo) | `note_match.*`, `tempo.*` | `ayther_audio_recognition_filter_test`, `ayther_audio_recognition_tracker_test` |
| RF-3 (Chip settings) | `chip_settings.*`, `ayther_recording.*` | `ayther_audio_recognition_state_chip_test`, `ayther_audio_baseline_p1_test` |
| RF-4 (Candidate filter) | `candidate_filter.*` | `ayther_audio_recognition_filter_test`, `ayther_audio_recognition_rnf3_loc_test` |
| RF-5 (Opening, completeness) | `completeness.*`, `opening.*` | `ayther_audio_recognition_opening_test` |
| RF-6 (Late entry) | `late_entry.*` | `ayther_audio_recognition_late_entry_memory_test` |
| RF-7 (Tracking, arbitration) | `tracker.*`, `lanes.*` | `ayther_audio_recognition_tracker_test`, `ayther_audio_recognition_lanes_test` |
| RF-8 (Memory, interruptions) | `memory.*` | `ayther_audio_recognition_late_entry_memory_test` |
| RF-9 (Volume, muting, HD off) | `audio_hd_mixer.h`, `game_volume.*`, `lanes.*` | `ayther_audio_recognition_mixer_sf_test`, `ayther_audio_known_issues_test` |
| RF-10 (Conditions, adaptive) | `conditions.*`, `audio_event.rs` | `ayther_audio_recognition_conditions_test`, `ayther_audio_known_issue.A3` |
| RF-11 (Author settings, fades) | `conditions.*`, `audio_hd_mixer.h` | `ayther_audio_recognition_conditions_test`, `ayther_audio_recognition_mixer_sf_test` |
| RF-12 (Live SoundFont) | `soundfont.*` | `ayther_audio_recognition_mixer_sf_test`, `ayther_audio_known_issue.A9` |
| RF-13 (Audio State 2.0) | `audio_state.*` | `ayther_audio_recognition_state_chip_test` |
| RF-14 (Pack format, 48 kHz) | `audio_pack`, `audio_hd_mixer.h` | `ayther_pack_ffi_test`, `ayther_audio_recognition_mixer_sf_test` |
| RF-15 (Unified paths, Lab API) | `pipeline.*`, `audio_recognition.hpp`, `ayther_recording.*` | `ayther_audio_recognition_unified_test` |
| RF-16 (Observation 2.0) | `audio_observation_v2.hpp`, `observation.cpp`, `audio_trace.hpp`, `trace.*` | `ayther_audio_recognition_unified_test`, `ayther_audio_recognition_trace_test` |

## 4. Diagnosis Trace

`include/ayther/engine/audio_trace.hpp` explains what the model does with the notes: who competes, with which values, who wins and why the others lose (RF-16.1). `AytherSession::set_audio_trace` and `RecognitionEngine::set_trace` turn it on; the records are read with `drain_audio_trace` and `drain_trace`. Off, it costs a null-pointer check. On, it changes no decision, mute or HD command (RNF-1, `ayther_audio_recognition_trace_test`): the loser's criterion comes from `rank_candidates`, the same function that ranks.

A competition is recorded when it moves or when the reason nothing opens changes, not on every frame. A record keeps the first 8 candidates and counts them all. Frames nobody hears (the re-simulation of a seek) carry `heard = false` and no `note` records.

| Stage | Codes |
|---|---|
| `model` | `TRACE_MODEL_RESTARTED`, `TRACE_STATE_RESTORED` |
| `opening`, waiting | `TRACE_WAIT_EVIDENCE` (fewer than 4 notes or 2 instants), `TRACE_WAIT_MARGIN` (the leader has not led for 2 instants), `TRACE_WAIT_TIE` (the two first are equal in every criterion: neither can lead) |
| `opening`, selected | `TRACE_OPENING_MARGIN`, `TRACE_OPENING_SHORT_COMPLETE` (an opening under 4 notes, complete), `TRACE_OPENING_ONLY_CANDIDATE` |
| `opening`, rejected | `TRACE_OPENING_NOTE_DIFFERS` (same instrument, another note; once per piece and note), `TRACE_OPENING_INCOMPLETE` (its time went by; it still competes until something opens), `TRACE_CANDIDATE_LIMIT` |
| `late_entry` | `TRACE_LATE_EVIDENCE`, `TRACE_LATE_AMBIGUOUS`, `TRACE_LATE_SELECTED`, `TRACE_LATE_ENTRY`, `TRACE_LATE_EXPIRED`, `TRACE_LATE_NO_CORRESPONDENCE` |
| `resumption` | `TRACE_RESUMED`, `TRACE_RESUME_AMBIGUOUS`, `TRACE_RESUME_DISCARDED` |
| `lane` | `TRACE_PIECE_OPENED`, `TRACE_PIECE_REPLACED`, `TRACE_PIECE_RESTARTED`, `TRACE_INDEPENDENT_OPENED`, `TRACE_INDEPENDENT_COVERED`, `TRACE_EFFECT_OPENED`, `TRACE_EFFECT_REJECTED_PRIORITY`, `TRACE_EFFECT_CUT_LIMIT`, `TRACE_VOICE_OPENED`, `TRACE_VOICE_REPLACED`, `TRACE_VOICE_REJECTED_PRIORITY`, `TRACE_CROSSFADE_STARTED`, `TRACE_INTERRUPTION_CLOSED` |
| `tracking` | `TRACE_CLOSED_NOTES_MISSING` (with the last note expected and not heard), `TRACE_CLOSED_END_OF_SCORE`, `TRACE_PIECE_CLOSED`, `TRACE_PART_ENTERED`, `TRACE_PART_CLOSED`, `TRACE_SEGMENT`, `TRACE_LOOP`, `TRACE_RELOCATED`, `TRACE_TEMPO_CHANGED`, `TRACE_TEMPO_ORIGINAL`, `TRACE_CONDITION_CHANGED` |
| `note` | `TRACE_NOTE_OWNED`, `TRACE_NOTE_UNCLAIMED`, `TRACE_NOTE_UNTRUSTED`, each with `muted` |
| `playback` | `TRACE_HD_STARTED`, `TRACE_HD_START_FAILED`, `TRACE_HD_STOPPED`, `TRACE_HD_OFF` |
| candidate | `TRACE_LOST_COMPLETENESS`, `TRACE_LOST_WEIGHT`, `TRACE_LOST_RESUME_WINDOW`, `TRACE_LOST_PRIORITY`, `TRACE_LOST_ID`, `TRACE_LOST_INSTANTS`, `TRACE_LOST_TIE` |

## 5. In the Session

Spec 015 (AL-0.04 to AL-0.07, AL-1.07 to AL-1.09) connects the model to
`AytherSession`. The session decides nothing itself: it feeds the model and
plays what the model decides.

- **Feeding (`session/audio_recognition_adapter.*`).** With a pack whose audio
  is the current format, every produced frame's chip writes go to the v2 note
  detector and its note events to `RecognitionPipeline`, in the same frame as
  the other detectors. The result is in `FrameView`: `audio_decisions`
  (Observation 2.0 records, the same `RecognitionEngine` returns),
  `audio_model_mute_mask`, `audio_game_volume_factor`,
  `audio_model_voice_count` and `audio_notes` (the note events the model
  received, DT-3).
- **Playing (`session/audio_decision_player.*`).** Each decision becomes mixer
  commands:
  - opening, restart and replacement of a piece start its fixed Sequences at
    their entry point (a replacement stops the lane's other pieces first);
  - late entry, resumption, relocation and loop wrap start each Sequence at
    the score position the model decided (`score_tick`); a dynamic part that
    is not playing is not started by them;
  - a part entry starts that part's Sequence, a part close stops it;
  - piece, interruption and independent closes and crossfade starts stop with
    the decision's fade or the Sequence's `fade_out_ms`;
  - independent and voice openings start their Sequence (a voice replacement
    stops the previous voice); an effect opening starts a new copy, and a copy
    cut stops the oldest;
  - a tempo-variant change (D-8) carries the new `tempo_mode` and
    `variant_index`: in `variant` mode every voice of the piece or Sequence
    moves to its variant's recording with the decision's crossfade, at the
    same score position; in `original_fallback` the HD goes with the
    decision's fade and the voices are kept silent, and the piece mutes
    nothing so the original sounds; back in `score_tempo` the recordings come
    back where the music is; `hd_unsynced` leaves what plays. While a piece is
    on a variant or silent, what enters, relocates or resumes follows it. A
    new pass of the piece starts at the score's tempo;
  - the other decisions (drops, rejections, note attribution and muting,
    state restore, segment and condition changes) play nothing.

  A part maps to the Sequence that names it in `part_id` (with a single part,
  the piece's Sequence). Positions are native samples of each asset: the
  entry point and correspondence points as authored, plus the time the score
  or the game advanced converted at the asset's own sample rate, which the
  mixer reads from the file (48 kHz if it does not load). The model's own
  `hd_sample_pos` in decisions is computed at its 48 kHz pipeline rate and is
  informative only; what plays is the session's position. Model voices use the mixer's `effect` category, and
  `voice` for the voices lane, so the exclusive music categories never
  replace them.
- **Muting.** The model's mute mask silences the original channels it
  replaces: with the voice router, by the frame of each key-on; without it,
  on the next frame, because the mask reaches the core before the frame runs.
- **HD off.** With the HD gate closed or the Assets bypass on, the model keeps
  following the music, and nothing plays. When HD comes back, every voice the
  model keeps resumes at the position it would have reached, with a 5 ms fade.
- **Restarts.** A reset, a seek, a fresh HD session or a pack change stops
  every model voice and starts the model over. A replay seeds the detector
  with the take's chip settings at the frame it starts from: the take's own
  (ARP v12 snapshot, or the v9 FM shadow of an older take) at frame 0, or
  those rebuilt from the replay's write cache at a keyframe.
- **Takes (ARP v12).** The session keeps the live game's chip settings (FM,
  PSG, DAC and the channels it trusts) and writes them into every take it
  records, next to the v9 FM shadow; a split or crop gets the settings at its
  first frame, rebuilt from the write cache (empty when the cache does not
  cover it). So what already sounds when a take starts, PSG and DAC
  included, is recognized when it is replayed.
- **Replays (T-EQ-2).** The frames a replay runs bare (a seek's
  re-simulation, unheard, and the catch-up's, heard) are fed to the model too,
  so the replay of a take decides and plays in every frame what the live game
  did (`ayther_audio_recognition_session_test`).
- **Note capture (E-3).** `set_audio_note_capture(true)` runs the detector
  without an audio pack, so `audio_notes` is published without HD or
  decisions. The Lab builds a score from it with the pack builder's E-2
  ([Audio pack format](AUDIO_PACK_FORMAT.md#71-a-score-from-note-events-e-2)).
- **Preview (DT-4).** `set_audio_pack_memory` loads authored audio from memory
  and plays it by this same path, with the HD assets read from disk.

Known limits, open in spec 015:

- A piece the game plays at another tempo from its first notes starts in its
  variant or fallback mode inside the tracker (the session tempo hypothesis)
  with no `tempo_variant_change`, so the session plays the authored recording
  until the next change.
- Conditions and alternatives (RF-10, D-30) are not evaluated in the session:
  the catalog it builds from the pack does not load them and the pipeline
  ignores condition values.
