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
| RF-16 (Observation 2.0) | `audio_observation_v2.hpp`, `observation.cpp` | `ayther_audio_recognition_unified_test` |
