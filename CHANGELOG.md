# Changelog

All notable changes to AYTHER Engine are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/). Every
`0.1.0-rc.N` tag is a pre-release of `0.1.0`: the release-version surfaces
(CMake, Cargo, vcpkg, `ayther_version.h`) keep the core `0.1.0`, and only the
tag carries the pre-release suffix. ABI, take-format and pack-schema revisions
are independent protocol numbers and are called out where they change.

Native Windows candidates with the Tessera provider are published under
separate `native-v0.1.0-rc.N` tags from the same commit; see
[Build, test, and release](docs/BUILD_TEST_RELEASE.md#native-tessera-candidates).

## [Unreleased]

### Added

- **Live poses with the recognition of contract 2 (spec 018).** `AytherSession::PosePreview::members_v2` (with `quorum` and `quorum_pct`) makes the live preview recognize a pose with the same matcher as a pack that declares `[identity] contract = 2`. Poses without members keep the rules of contract 1. New in the C ABI: `ayther_pose_sub_override_look` and `ayther_pose_sub_set_last_override_recognized_apart`. The preview also survives loading a pack.

- **Colour zones of a pose (spec 018).** `zones` names one image that says which part of the asset is which zone (red, green and blue are zones 0 to 2, black is zone 3, and soft edges blend), and `zone0` to `zone3` give the hue, saturation and brightness change of each (`"120,-20,10"`). Both are valid in `[[pose]]` and `[[pose.variant]]`, so one drawing and one zone image give every colour of an enemy. The change is applied while drawing, before tints, fades and flashes. A pose without changes is drawn by the previous shaders, with the same pixels. New API: `AytherColorAdjust`, `AytherSpriteSub::zones_path` / `zone`, `ayther_pose_sub_set_last_override_looks`, `PoseVariant::mask` / `zones` / `zone` and `PosePreview::zones`. Renderers need the new `sprite_zones.frag.spv`.

- **A pose variant stores only what changes, and falls back (spec 018).** `asset` is optional in `[[pose.variant]]`, which then shares the image, mask and zones of the pose. The order is palette and orientation, palette, orientation, base; with only the other orientation available it is mirrored. A variant whose files are missing gives way to the previous level, and an unknown `technique` is reported (`pose.technique_unknown` when validating, `pose_look_fallback` when loading) instead of rejecting the pack. A variant without an image keeps the facing of the image of the pose, also when it applies to one orientation only.

- **Tint reference of a pose variant (spec 018).** `ref` in `[[pose.variant]]`, `PoseVariant::ref_rgb` and the new last argument of `ayther_pose_sub_add_override_variants` give the average colour of the variant's own palette. Its asset, already drawn in that colour, is no longer tinted against the colour the pose was captured in, and a palette approximated from it follows the fades. Packs without the key give the same result as before.

- **Faster renders of a sound track.** `render_sound_span` synthesizes only the channels that sound in the stretch, and `SoundRenderControl::threads` shares them out among several threads. `ChipMirror::set_wanted` is the same choice for the chip mirror, and the resampler computes its kernel with 4 trigonometric calls per sample instead of 48. RelWithDebInfo builds inline the chip core (`/Ob2`). The samples are the same as before with any number of threads.

- **Normal light of a panorama.** `PanoramaLight` (`PackPanorama::light`, `light` in `panoramas.toml`, last argument of `AytherSession::define_panorama`) declares the palettes the game holds the strip under (day, sunset). In each of them the art is shown as drawn, and fades and flashes are measured against it from the first frame. Without it the Engine still learns the brightest anchored frame as normal, so the first fade-in of a scene shows the HD strip at full brightness, a flash raises the bar for good, and defining the panorama again forgets what was learned. Packs without the key behave as before.

- **Flips of the panorama cells.** `AytherSession::bg_cells` and `PackPanoramaCell::flips` carry the mirroring of each cell, which the hash ignores, so an editor can redraw a strip from its element index. Saved under a separate `flips` key, only when known; older readers skip it.

- **Bottom margin of a panorama.** `PackPanorama::margin_px` (`margin` in `panoramas.toml`) and the new last argument of `AytherSession::define_panorama` say how many native pixels of art the image has below the captured rectangle. The image is laid over the rectangle plus the margin, and the cells of the margin are claimed while the image covers their on-screen part, so a screen shake shows the HD art instead of the original background. Without a margin nothing changes: the key is not written and packs give the same result.

- **Sound tracks.** `ayther_sound_track.h` keeps what a game wrote to its sound chips over consecutive frames, with the chip settings it began with: `SoundTrack`, `write_sound_track` / `read_sound_track` (versioned, compressed, checked), `sound_track_events` and `render_sound_span` / `write_sound_wav`. A track gives the same events and the same WAV as the take it comes from, with no session, core or take, on any thread. `AytherSession::channels_sounding_at_start` and `audio_chip_settings` give what a track needs from a take or from the live game.

- `AytherSession::decode_audio_asset` decodes an HD audio file to the PCM format of `play_pcm`, so an editor can mix several files into one preview.

- **Order and lanes of an audio piece (spec 013 D-33).** Packs may carry `[ext.order]`: the Sequences of a piece by lanes, in order, with what repeats. When two candidates are equal in what was heard, the one the order expects opens first, before the author's priority; a wrong hint is corrected as any other tie. Sequences over the main piece take turns inside a lane and sound together across lanes, even when they start on the same frame. The trace says it with `TRACE_LOST_ORDER`, and with `TRACE_OUT_OF_ORDER` when the music does not follow the order. New accessors: `ayther_audio_pack_order_lane_count`, `ayther_audio_pack_order_lane_at`, `ayther_audio_pack_order_block_at`. Packs without the table are decided as before, and earlier readers ignore it with a warning.

- **Audio recognition diagnosis (spec 013 RF-16.1, Lab spec 008).** `AytherSession::set_audio_trace` / `drain_audio_trace` and `RecognitionEngine::set_trace` / `drain_trace` explain each step of the model: the candidates of an opening or a late entry with their values, the criterion each one lost by, lane priorities and limits, why a piece closed, who owns each note and what the HD playback did (`include/ayther/engine/audio_trace.hpp`, codes in [Audio recognition](docs/AUDIO_RECOGNITION.md#4-diagnosis-trace)). It changes no decision and no audio.

- **Identity contract 2 (spec 014, image recognition).** Packs that declare `[identity] contract = 2` are recognized with the v2 rules; contract 1 packs keep the frozen v1 matcher and give the same recognition as before (checked on the Golden Axe corpus: 0 R-18 differences over 11 059 frames).
  - v2 identities: flip-invariant sprite hash with its dimensions, palette-independent plane cell content hash, transparency and near-transparency helpers, and quorum arithmetic (`core/src/identity_v2.rs`, C ABI in `ayther_core_ffi.h`).
  - v2 Drawing and Pose matchers: transparent members excused, per-member visibility (Window, masking, per-line drop), opt-in partial matching (`quorum`, `quorum_pct`), `palette_free` with a uniform palette mapping, `mirror`, and Poses in their four orientations.
  - Resolution by rank and the RF-5.1 tie-break, re-evaluation with the members left free, and composition that keeps unclaimed original content (R-7).
  - Pack v2 fields and validation: `pack.identity.*` errors (legacy sets, quorum out of range, all-transparent and indistinguishable elements) and `pack.limit.*`.
  - Frame diagnosis on demand: `AytherSession::diagnose_recognition_v2` returns the near-matches with each member's state and the candidates that lost by rank or tie-break (`include/ayther/engine/recognition_diag.hpp`). The rules and the member states are in [Identity specification](docs/IDENTITY_SPECIFICATION.md#identity-contract-version-2).
  - Acceptance reference (`docs/ACCEPTANCE_REFERENCE.md`): format 1, validated reading, atomic writing, C ABI and C++ API (`include/ayther/engine/acceptance.hpp`).
  - `tools/recognition_accept`: compares a take's recognition with a reference and reports missing and extra elements, doubtful frames and accepted discrepancies (exit 0/1/2/3). It is installed to `bin` with a synthetic sample under `share/ayther/acceptance-sample` ([Recognition acceptance](docs/RECOGNITION_ACCEPT.md)).
  - Recorded observations (`.ayob`, DT-11), `tools/recognition_explain`, and `tools/recognition_bench` with the recognition timer (R-17), percentiles over 5 runs, the power-plan precheck, `--record-obs`, `--diagnose-set` and `--compare-obs` (frame-by-frame non-regression against a recording, exit 3 on any difference).
  - T-19, the 8192-element synthetic load test, reports under CTest and fails with `--check-regression` when it is more than 20 % slower than its reference (D-18).
  - `ayther_pose_key`: the identity the v1 sprite channel gives a pack `[[pose]]` (its `hashes` and `flips`). A v2 Pose without `id` takes it instead of its position in the file, so `recognized_element_ids` names a Pose alike with v1 and v2 packs and `recognition_accept --v1-pack` compares them; a Pose repeating another's v1 identity keeps a unique id and reports the shared identity.

- **Audio recognition in the session and the audio pack builder (spec 015).**
  - A session whose pack carries audio of the current format runs the recognition model on every frame's chip writes and plays what it decides on the HD mixer. Pieces, parts, independent Sequences, effects and voices start and stop as the model decides, the original channels it replaces are muted, and the game-volume factor is applied. With HD audio off the model keeps following and plays nothing, and when HD comes back the voices resume where the music is.
  - Replays feed the model with the frames they run bare, so the replay of a take decides and plays in every frame what the live game did.
  - `FrameView` gains `audio_model_voice_count` and `audio_notes` / `audio_note_count`, the note events the model received.
  - `AytherSession::set_audio_note_capture` publishes those notes without an audio pack. `set_audio_pack_memory` / `clear_audio_pack_memory` load authored audio from memory, with loose HD assets, for the Lab's preview.
  - Audio pack builder: the `ayther_audio_pack_builder_*` C ABI and `include/ayther/engine/audio_pack_builder.hpp`. It writes `audio/catalog.toml` and `audio/scores.bin` to a folder (atomically) or to memory, validated by the reader with the same rejection codes, and builds a score from captured note events ([Audio pack format](docs/AUDIO_PACK_FORMAT.md#7-writing-a-pack)). New code `AUDIO_PACK_WRITE_FAILED` for write failures.
  - `AudioPlayer::play_model_voice`, `stop_model_voice` and `set_model_voice_game_gain`.
  - Audio pack format: a `[[sequence]]` names the part of its piece it plays with `part_id`, required when the piece has more than one part. A missing, unknown or repeated part link, or a `piece_id` that names no piece, is rejected with `CROSS_PART_LINK_INVALID`. `AytherAudioPackSequenceInfo` gains `has_part_id`, `part_id` and `is_alternative`.
  - Tempo changes during a piece (D-8 of spec 013) play as decided: `tempo_variant_change` carries `tempo_mode` and `variant_index`; the session moves the piece's voices to the variant's recording at the same position, turns the HD off and lets the original sound when there is no variant and `no_variant = original`, and brings the recordings back when the game returns to the score's tempo. The session's catalog now loads each Sequence's correspondence points and tempo variants from the pack (`ayther_audio_pack_sequence_correspondence_at`, `ayther_audio_pack_sequence_tempo_variant_at`, `ayther_audio_pack_sequence_tempo_variant_correspondence_at`, `AytherAudioPackTempoVariantInfo`); before, a real pack placed the HD audio without them.
  - The audio pack reader gives back alternatives and their conditions, Sequence conditions, unreplaced scores, SoundFont assignments and note intensity changes (`ayther_audio_pack_piece_alternative_at`, `_piece_alternative_condition_at`, `_sequence_condition_at`, `_unreplaced_score_*`, `_soundfont_*`, `_score_note_intensity_change_*`), so the Lab reads its project's audio whole.
  - Takes carry the full chip settings (`.arp` v12 `audio_chip_snapshot`: FM, PSG, DAC and the trusted channels) of the moment they start, from a chip shadow the session keeps of the live game; splits and crops get the settings at their first frame, and replays seed the model with them at frame 0 and at keyframes. `ayther_audio_stream_v2_chip_snapshot` reads them from a v2 detector, and `AytherRecording::slice` takes them.
  - The session converts score and game time to HD positions at each asset's native sample rate (`AudioPlayer::model_asset_rate`), so assets that are not 48 kHz enter, resume and relocate where the music is.

### Changed

- The v2 Drawing matcher proposes placements from member pairs with a fallback for uncovered ones (DT-13), and reuses each Drawing's result between frames when none of its cells changed (DT-14). On Golden Axe the v2 p95 is 0.97 ms with an idle machine (91.6 % of the v1 baseline).

### Fixed

- **A pose of an identity contract 2 pack is drawn like one of contract 1 (spec 018).** Contract 2 ignored the facing of the image (`flip`), its tint reference (`ref`), its mask and its variants: assets facing the other way were drawn mirrored, and the tint was a plain grey. Both contracts now ask the same resolver.

- **The base of a pose captured mirrored is no longer mirrored again** when it has variants by orientation.

- **Music keeps its place when the game stops it or another sound covers it (spec 013 RF-7.13).** A piece has a window as long as its score: while what it expects keeps coming, no other opening takes its place, even with half of its channels lost. Music that the game stops for a moment goes on from the same note. Notes under an effect, and those of a channel whose instrument is unknown, no longer count against a piece or an opening. Late entry considers every place of a song instead of the first 128, subtracts what each place is missing, and follows a song from one section to the next; a section that ends hands over to the one the order writes next.
- **A beat shared with another song does not take the music's place.** With a channel playing that the score does not have, another song could open on a beat the current one expected.
- **An effect that repeats its first chord sounds once.** Each repetition written in its own score opened another copy of its HD audio, and so did a shot the game wrote twice within two frames. The same chord out of time is still a new shot.
- Takes recorded before ARP v12 from a save state no longer trust FM channels whose instrument was never written (RF-3.1).
- **Digitized sounds have their own signature.** In the note stream v2 every sound of the sample channel (DAC) had the same signature, so two voices could not be told apart. It is now the fingerprint of the sound's first 16 samples, the same wherever the frame boundary falls. Scores with notes of that channel must be armed again.
- The audio analysis of a take could look for the notes already sounding at its start in another take, if one had been played before in the same session.
- **Original audio of a span (`start_export_audio_wav`, `export_audio_event_wav`).** The file lasts exactly its frames: it had one more frame of silence at the end, so exported Sequences drifted apart when placed one after another. It is now the take's own audio sample by sample, including the envelopes of the first notes, which started at their attack (`src/session/audio_span_render.*`). Isolation by event also respects the channels asked for, and keeps the release of a note until another one takes its channel. With `ring_out`, the tail is only what still sounds.
- **Exporting a take that has not played.** `start_export_audio_wav` with channels or events wrote the whole mix when the take had not been sought yet; it now prepares the chip itself. A take loaded in the object of another one no longer starts from the other's sound: the cached writes are kept only for the same take, by content.
- **Dynamic parts were silent (spec 013 RF-5.5).** A part with `fixed = false` counted as already playing when its piece opened, so nothing started its recording unless the game first dropped it and brought it back. It now enters on its first note, also when that note is in the opening, in a late entry or in a resumption. In `secondary_music`, which is not followed note by note, every part starts with the piece. The last note heard before a late entry no longer counts as missing afterwards.
- **A dynamic part sounded before its first note after a loop (spec 013 RF-5.5).** When the score wrapped or was relocated to a tick before the part's first note, the part moved with it. It now closes and enters again on that note, so its recording may start there (`ScoreTracker::leave_parts_ahead`).
- **A part without HD lost its original sound (spec 013 RF-1.7, RF-12.5).** The parts of a piece share its score, and any of them playing in HD muted the notes of all of them. Now a part mutes only its own notes, also in a crossfade. When two parts play the same note, its channel decides; a note of no part (`part_id = 0`) belongs to all.
- **A Sequence without an HD recording muted the original (spec 013 RF-1.7).** One with an empty `hd_asset_path` is still recognized and competes like the others, but it mutes nothing: when it wins, the original sounds, also in a crossfade. A note it expects is not muted by another piece in HD that only shares its instrument.
- **HD audio positions.** A late entry or a resumption of a score whose first note is not on tick 0 entered that much too far into the recording. A corrected independent Sequence entered one frame late.
- **Independent Sequences.** The recording of a melody is no longer cut when its score ends, and two that start with the same note are told apart as soon as that note ends.
- **Crash after a silent capture.** `capture_channel_pcm` and the audio analysis run the machine again, and the current `FrameView` kept pointing to an image the provider had already released. The session now owns that image during the capture.
- **Independent Sequences are played (spec 013 RF-1.9).** The rules existed but nothing recognized one during the game. A melody over a loop now opens on its first note, sounds together with the piece and closes with its own notes.
- **The original was heard where a piece ends.** A note still sounding when its score ended was unmuted: one frame of four channels each time a loop finished, and the last note of an intro over the loop that follows. It now stays muted until it ends.
- **Audio recognition: pieces that start with a chord or share notes (spec 013 RF-5).** Found with two loops of Golden Axe that differ in one note of their first chord:
  - an opening of 4 or more simultaneous notes takes in the whole chord and the next instant, and must be heard whole. It was cut at 4 notes, so it never reached the 2 instants it needs and nothing opened;
  - an attempt whose time went by is dropped instead of hiding the piece's real opening;
  - RF-5.2 is applied: what the followed main piece expects at that moment opens nothing, neither another piece nor itself;
  - completeness is measured on the notes expected up to that moment (D-30), so a piece opens on its first frame: an intro that starts with a single note wins over loops whose chord contains it, and a loop starts with its whole chord. In the The Battle take of Golden Axe the intro opened 44 frames late and each loop 5; now none is late. A late decision starts the HD audio in time with the first note (RF-5.1);
  - there is no minimum of 4 notes: the piece that is ahead opens. In a tie, priority decides at once (then the order of the catalog), the tied pieces are followed at the same time, and if the notes show that another one is playing it enters at its position with a crossfade (D-31). Before, a tie left the original playing;
  - the end of a note is no longer taken for the note in tracking, late entry and resumption. It moved the piece to a wrong position and hid restarts of the music;
  - an ambiguous resumption follows the game's time between notes, and resumes at the right position;
  - after an opening the tracker follows the score without a delay. It ran up to 3 ticks late, beyond its tolerance, and could lose the piece.
  - while the followed piece gets exactly what it expects, nothing else is a candidate (D-32). A note of an intro that also starts a loop left an attempt that hid the loop's real start for some frames; a piece that fitted could be replaced by one with more priority that has the same notes further on; and the trace reported attempts that could not win;
- **Notes left sounding after a silent jump in a take.** When a replay moved with the audio closed (the return to the start after analysing the take), the voice router kept the notes of the place it came from, and the next playback opened with a beep. It now rebuilds its state before it is heard again.
- **PSG notes whose volume is written before the period.** Since periods 0 and 1 are treated as silent, a tone that set its volume first never opened. It now opens when the period is complete, with the usual signature. `kAudioEventAlgo` is 6, and the serialized detector state is version 2 (version 1 is still read).
- **Analysis output of the audio observer.** After dropping events without signal, the analysis still reported the count before the filter, so its output was marked incomplete.
- **Take id of `.arp` v12 recordings.** `patch_take_id` and `peek_take_id` looked for the id right before the provenance block, but v12 stores the chip settings and the condition masks in between: peek returned an unrelated number and patch overwrote eight bytes of those sections, leaving a take that no longer loads. Both now locate the id by walking the sections. Takes already damaged are not repaired.
- Audio recognition: a main piece recognized by its opening is tracked from the score position the game is at (first score tick plus the time since the opening's first note), not from the game tick of that note; far from the session's first frame the piece used to close on the next frame. When late entry or a resumption opens a piece, the opening windows it had already heard are dropped, so that same pass no longer restarts the piece (`self_restart`) once they complete.

## [0.1.0-rc.30] - 2026-11-26

Performance release for HD emulation and pose/plane-set resolution in `produce_frame()`, plus the updated project license/notice layout.

### Changed

- `AytherSession::produce_frame()` now synchronizes live `preview_pose_overrides` into `PoseSetSubstitutor` only when `preview_pose_gen` changes instead of clearing and re-inserting every pose override on every frame.
- `PoseSetSubstitutor::resolve_with_owners()` pre-filters pose entries against hashes present in the current frame before sorting or allocating layout/mirror vectors, and returns early when `occs` or catalogs are empty.
- `AytherSession::produce_frame()` reuses persistent scratch containers on `Impl` for screen presence/exact matching and `plane_sets` resolution instead of allocating per frame.
- `LICENSE` is the unmodified MPL-2.0 text, so license detectors (GitHub,
  code-signing reviews) recognise it. The project notice on what the license
  covers moved to the last section of `NOTICE.md`, which `tools/gen_notice.ps1`
  now writes together with the Tessera provider notice it used to omit.

## [0.1.0-rc.29] - 2026-11-19

Documentation release: no code, ABI, take-format or pack-schema change.

### Changed

- The documentation is rewritten in English against the current code and
  CI. `docs/TESSERA_NATIVE.md` is the single guide to the Tessera native
  provider; architecture, API, composition, observation, build, release and
  governance documents describe both emulation providers. Stale figures,
  task narration and superseded status were removed, and the empty
  `docs/ENGINE_COMPATIBILITY.md` was deleted.
- Older `[Unreleased]` entries moved to the release that shipped them.
- Header comments corrected: device audio works on the Tessera provider
  (`ayther_session.h`), `log.h` is installed, the 4:3 widescreen width is
  427, and the audio producer identities belong to observation API 1.0.

## [0.1.0-rc.28] - 2026-11-19

A faster plane-set matcher and a release pipeline that survives runner-image
and Sigstore hiccups. The tags `v0.1.0-rc.26` (`10100fe`) and `v0.1.0-rc.27`
(`5d00853`) exist but have no GitHub release: their release workflows failed
before publication (rc.26 could not compile on the Windows runner image,
rc.27 failed while signing). Their changes ship here. The native drafts
`native-v0.1.0-rc.26` and `native-v0.1.0-rc.27` were never published.

### Changed

- Every Windows job of the `CI`, `Release` and `Native Tessera software
  candidate` workflows installs LLVM 22.1.8 through
  `tools/install_pinned_llvm.ps1` and fails unless `clang-cl` reports that
  version. The `windows-2025-vs2026` image 20261116 ships MSVC 14.52, whose STL
  refuses Clang older than 22, next to LLVM 20; the pin keeps the compiler
  stable across image rollouts.
- The release attestation job signs each asset up to three times, removing the
  partial bundle and generating fresh ephemeral keys per attempt, so a
  transient Rekor conflict (HTTP 409 after a timed-out upload) no longer burns
  a release tag. Staged verification still checks every bundle.

### Fixed

- Packs with plane sets no longer stall the frame. Every anchor of every set
  scanned all visible cells although only cells with the anchor's hash can
  match; with the Golden Axe pack that took 29 ms of a 41 ms `produce_frame`
  and the game ran at 20-60 fps with either provider. The cells are now
  bucketed by hash once per frame and walked in the same order, so the
  substitutions are byte-identical (`parity_bench cross-pack play`, 2590
  frames, libretro and Tessera) and `produce_frame` drops to about 5 ms.

## [0.1.0-rc.25] - 2026-11-15

### Fixed

- A Tessera native session created without a pack now initializes the pack
  consumers (tile, sprite, pose, tween and audio substitution) as the libretro
  path does. Before, assignments made in a packless authoring session, such as
  `assign_tile`, never reached the frame. `tessera_native_subsystems` covers it.

## [0.1.0-rc.24] - 2026-11-14

### Fixed

- `AytherSession::reset()` on the Tessera native provider now reapplies the
  observer subscriptions and clears the rewind buffer, as the libretro path
  does. The native branch returned early, so everything observed through the
  observation stream went silent after a reset. A failed native reset still
  reports its result through `FrameView::native_result`.

### Changed

- The post-release `Runtime integration` workflow builds with the toolchains
  AYTHER Runtime enforces: Ubuntu 24.04 with `clang++-18`, and
  `windows-2025-vs2026` with the Visual Studio 18 2026 generator, `-A x64
  -T v145`, built and tested as `Release`.

## [0.1.0-rc.23] - 2026-11-13

The Tessera native provider behind the same session surface as libretro
(spec 008, WP-7), and the parity bench filled in.

### Added

- `ObservationSource` (internal, not an installed header): the interface a
  provider implements to publish VRAM, CRAM, VSRAM, VDP registers, work RAM and
  the AYTHER observation stream. `RetroRunner` now implements it, and the
  Tessera backend implements it over the Tessera API 1.1 observation surface,
  so `FrameView` is built the same way from either provider. The contract test
  `observation_source_parity` pins the `FrameView` from before the extraction.
- Native Mega Drive sessions through `AytherSession`: `step()` runs the
  Tessera session through the same frame pipeline as the libretro provider,
  resolves every pack substitution with the same catalogs, reads work RAM from
  Tessera observation region `0x1000`, and writes pokes and cheats through
  `write_control`. Rewind, `.arp` takes (provenance `tessera`, with keyframes),
  replay seeks and device audio (48 kHz native PCM resampled to 44.1 kHz with
  continuous phase) work on the native provider. `docs/TESSERA_NATIVE.md`
  documents the Tessera API 1.1 surface and the Mega Drive machine.
- `tools/parity_bench` is no longer a skeleton: `dump` writes native frames
  (RGB565) and the `chip_seq` subplane; `check --exceptions FILE --catalog FILE
  --dumps DIR [--registry FILE]` does strict exception accounting (each
  divergence must be a declared `<rom> <frame> <subplane> <EXC-nnn>` tuple and
  each declared tuple must still diverge; exit 0 clean, 5 on undeclared or
  unproduced tuples, 1 on bad input); `dump --identities` and
  `compare-identities` compare identity files per segment and class; and the
  cross-pack line bakes, plays and compares a pack across providers, sharding
  bakes to fit the pack entry limit.

### Changed

- `dependencies/tessera.lock.json` pins Tessera `v0.2.0-rc.9` by tag and
  package SHA-256 (API 1.1, no ABI change since rc.2); CI builds the same
  commit.
- `RewindBuffer::pop` sizes the restored state from the zstd frame, so
  variable-size native checkpoints restore whole.
- `rustix` updated to 1.1.6 in `Cargo.lock` and `fuzz/Cargo.lock`.

### Fixed

- Infinite recursion in the session's `emu_fps`.

## [0.1.0-rc.22] - 2026-11-06

Emulator provenance in takes and sessions, the core probe contract v2, and the
pinned Tessera.

### Added

- Take recordings (`.arp`) are now version 11 and carry the emulator provenance
  (`emulator_id`, `emulator_version`, `determinism_contract`) after the take
  id. `AytherRecording::peek_provenance()` and `patch_provenance()` read and
  write it without recompressing the take, and `AYTHER_RECORDING_PROVENANCE`
  lets frontends guard on it. Files up to version 10 load as `gpgx`, empty
  version, contract 1. Because the
  C++ struct grew, `AytherRecording::abi_size()` changes: rebuild against the
  Engine headers you link. Older readers cannot open version 11 files.
- Manifest schema 2 readers already ignore unknown tables, so the planned
  `[emulator]` and `[identity]` tables will be added without raising the schema:
  it stays at 2. A test (`schema_2_ignores_emulator_and_identity_tables`) pins
  that a schema 2 pack carrying both tables still opens with its metadata
  intact.
- `pack_builder::stamp_manifest_provenance()` writes `[emulator]` and
  `[identity]` into a manifest, and `pack_validate` now rejects a pack whose
  `identity.contract` is newer than this build's (`IDENTITY_CONTRACT = 1`) with
  `pack.identity_contract_too_new`. `[emulator]` is informational and never
  rejects a pack.
- `AytherSession::emulation_generation()` publishes the emulator id, version and
  determinism contract of a session: `gpgx` (or the slug of another libretro
  core's name) with the core's own version for the libretro provider, and
  `tessera` with the hex backend build id for the native provider. The new
  installed header `ayther/emulation_generation.h` holds the pure mapping.
- `AytherSession::take_recording()` stamps the session generation into the take,
  so a take recorded with a libretro core carries that core's id and version.
- `tools/parity_bench` (option `AYTHER_BUILD_PARITY_BENCH`, ON in the
  `windows-native` preset): skeleton of plane 3 of the Tessera parity bench with
  the `dump`, `compare` and `trace-from-arp` subcommands and
  `--provider libretro|tessera_native`. The subcommands validate their
  arguments and report that they are not implemented yet.
- Core probe contract v2 (`docs/CORE_PROBE_CONTRACT.md`): `probe_core_v2`
  reports a verdict, the PE/ELF architecture, the AYTHER ABI and the capability
  mask against the required `0xEFFFF`; the installed `bin/ayther_core_probe`
  command prints the `AYTHER_STATUS` line and exits 0, 2, 3 or 4; the package
  publishes the shared probe vectors in `share/ayther/probe-vectors/` with the
  fixture cores `ayther_test_core_partial` and `ayther_test_core_hang`. The
  parent process sets the verdicts `timeout` (10 s limit, exit 5) and `crashed`
  (exit 6); the integration guide is in the contract.
- `dependencies/tessera.lock.json` pins the Tessera the Engine builds against
  (source commit, API version and, once Tessera publishes a tag with that API,
  the tag and the package SHA-256). CI and the native release candidate read the
  commit from it, `AYTHER_ENABLE_TESSERA` now requires a package that declares
  the Tessera API 1.1 or a later 1.x (`TESSERA_API_TOO_OLD` otherwise) and
  compares the installed package with the lock (`TESSERA_LOCK_MISMATCH`;
  `AYTHER_TESSERA_ALLOW_UNLOCKED=ON` for local development). The
  `ayther.package.tessera_lock.*` tests cover the lock and the rejections.

### Changed

- `AytherRecording::abi_size()` changes with the take format (see Added). A
  frontend that links the Engine must rebuild against the headers of this
  release; AYTHER Lab with the previous header refuses to start instead of
  misreading takes.

### Fixed

- Probing a file that is not a valid image no longer hangs on Windows when the
  process has no desktop: `LoadLibraryW` raised a system "Bad Image" box and
  waited for it to be closed. The loader now runs with `SEM_FAILCRITICALERRORS`
  and the probe returns its normal `not_a_core` verdict.

## [0.1.0-rc.21] - 2026-11-02

The authoring identity Object is now the Drawing, and a session can drive the
native Tessera provider.

### Added

- `AytherSession` can run a native emulation provider next to Libretro:
  `EmulationProvider::tessera_native`, `AytherSession::create(cfg,
  native_result)`, `native_step_frame`, `native_replay_next`,
  `native_restore_checkpoint`, `native_submit_presentation_policy` and
  `native_close`, over the new public header
  `ayther/engine/native_emulation.hpp`. Frames can be RGBA8
  (`FramePixelEncoding::rgba8`); a frame that cannot be composed reports why
  through `NativeOriginalReason`. The provider is the CMake option
  `AYTHER_ENABLE_TESSERA`, which is OFF by default: the `v*` release archives
  do not include it (the Windows software candidates are published separately
  under `native-v*` tags).
- Flat C ABI revision 9: `ayther_pack_verify_all()` verifies every signed entry
  of an open pack before a host activates it. Pack validation also rejects
  oversized and corrupt graphics packs for the native path.

### Changed

- The authoring identity formerly called Object (earlier: Utilería/Prop) is now
  the Drawing. Plane sets written without a `type` now read as `"drawing"`, and
  `rank_name(MatchRank::Drawing)` returns `"drawing"` (it was `"utileria"`).
  The Engine never branches on `type`, so packs that carry `type = "utileria"`
  load exactly as before. Newly baked `plane_sets.toml`/`elements.toml` differ
  from older bakes only in that default value and in their header comments.
- `AYTHER_CORE_C_ABI_REVISION` (and `ayther_core_version()`) is `9`; it was `8`.
  `ayther_pack_verify_all()` had reached `main` without the bump.

### Deprecated

- `MatchRank::Prop` is kept as a deprecated alias of `MatchRank::Drawing` for
  one release.

## [0.1.0-rc.20] - 2026-10-20

A Panorama reaches the screen edge where the camera stops between two cells.

### Fixed

- A pan that ended with the camera resting on a fine offset never stitched
  its last column. The background stitcher read whole cells only, while the
  screen showed part of one more column (and of one more row with a vertical
  fine offset); nobody saw that column again, so "Go to Turtle Town" (Golden
  Axe) came out 191 columns wide with 192 on screen, and its HD strip stopped
  short of the screen edge. A resting camera now has its partial column and
  row stitched, so a new capture can be one column or row larger than an
  older capture of the same stretch. A camera left of the origin now starts
  at column -1 instead of 0.
- `define_panorama` and pack loading kept the cells outside the Panorama's
  rectangle. The content index includes the partial edge column, so such a
  cell was claimed (its original tile hidden) where the HD quad, which covers
  exactly the rectangle, drew nothing, and the backdrop showed through. Cells
  outside the rectangle are ignored now; `w_cells` or `h_cells` 0 still means
  no rectangle.
- `replay_seek` logged every call at Warning level, a diagnostic left behind:
  a Panorama sweep wrote one line per frame (9,140 for "Go to Turtle Town").
  It is a Debug line now.

## [0.1.0-rc.19] - 2026-10-19

HD music follows the game when it restarts the same music.

### Fixed

- Live sequence anchoring (Rule 6) now also recognises the game restarting the
  SAME music: when no voice of the open exclusive Sequence is still sounding
  and its own opening arrives, it re-anchors there like Rule 5 and the HD
  starts again from zero. A trigger-only Intro could not use Rule 5, so in
  Golden Axe the title's HD intro kept running into the selection screen,
  ran out two seconds after the game restarted the intro and left the
  original playing until the loop anchored.

## [0.1.0-rc.18] - 2026-10-18

Element index (spec 007): raw element records, reconstruction without the
take and the take id inside `.arp` v10; the audio anchoring and FM
signature work of the Golden Axe music campaign of 2026-10-13 to 10-15; and
zip 9 for RUSTSEC-2026-0367 to -0369.

### Added

- Element records (spec 007, `ayther_element_record.h`): the raw record of a
  sprite, plane tile or window tile — its pattern bytes in bus order, the
  palettes and frames it was seen with — and the `AYEI` stream that stores
  them, with limits and a CRC. `plane_tile_hash()` and `sprite_pattern_hash()`
  reproduce the identities from stored bytes; `kPlaneTileHashAlgo` versions
  the plane-tile hash. A frontend can now show and compose any element of a
  game with no take loaded.
- Reconstruction without an emulator: `decode_tile_rgba()`,
  `render_element_rgba()` and `compose_elements_rgba()` on the CPU, and
  `build_element_scene()` + `AytherRenderer::export_elements()` through the
  Vulkan scene path. Both give the same pixels, at the core's framebuffer
  colour level (`element_color_rgb()`); a GPU test pins it.
- `ayther_sprite_pattern_hash()` in the flat C ABI (revision 8).
- Take recordings carry a stable `take_id` (`.arp` version 10), with
  `AytherRecording::patch_take_id()` (no recompression; upgrades v8/v9 files
  in place) and `peek_take_id()` (no decompression). Older files load 0;
  `slice()` leaves the tail at 0, while `split_recording()` keeps the id on
  the head and `crop_recording()` on its result. `abi_size()` changes:
  rebuild frontends.
- `.arp` v9: a take now carries the audio event detector's YM2612 register
  shadow at record start (`AytherRecording::audio_fm_regs`, 512 bytes, empty
  for older files or a session without a detector). `record_start` fills it
  from the live detector, `analyze_audio_events` and `replay_seek` seed their
  detectors from it, and `split_recording` / `crop_recording` give each
  half the shadow of its own cut point (rebuilt from the cached write log).
  `AytherSession::audio_fm_registers` / `seed_audio_fm_registers` expose the
  same two steps to hosts that restore a take with `unserialize` and drive
  `step` themselves. FFI: `ayther_audio_event_fm_registers` and
  `ayther_audio_event_seed_fm_registers`. The detector facts gain the
  `seed_fm_registers` operation with the FNV-1a identity of the seeded bytes.

### Changed

- The FM audio-event signature no longer hashes the Total Level of carrier
  operators (`kAudioEventAlgo` 3). A game fade used to turn every note into a
  new signature, so sequence heads and triggers went unrecognised while the
  music was being attenuated (Golden Axe title→select transition). Carrier
  level still reaches the event as `velocity`. Signatures authored under
  revision 2 must be re-derived from their takes; frontend event caches keyed
  by `kAudioEventAlgo` invalidate themselves.

- Sequence anchoring rule 6, CONTRADICTION (`audio_seq_anchor.h`): on a frame
  where none of an open music/ambience Sequence's claimed signatures is still
  sounding and the frame carries the whole opening of another exclusive
  Sequence, the open window closes and that opening anchors — the game cut
  this music and started that one. Live paths only (voice state); effects
  neither contradict nor get contradicted. Golden Axe: the selection screen's
  intro now anchors in sync instead of being claimed by the loop the fading
  title had just reached, and the 0.9 s gap before the loop is gone.

### Fixed

- A sprite the VDP draws on only some of its lines — the per-line sprite and
  pixel limits or the x = 0 mask cut it part-way down — was composed whole.
  The scene now clips its element, and the HD it anchors, to the rows the VDP
  draws (`SceneElement::clip_*`, `session::drawn_rows`). Sonic 1's title
  spends the pixel budget of lines 104-199 on sprites parked off screen so
  Sonic rises from behind the emblem; the composed frame drew his body over
  the "SONIC" ribbon.

- `ayther_recording.h` is now an installed public header and
  `AytherRecording::abi_size()` reports the struct size compiled into the
  library. The Lab consumed a vendored rc.6 copy of that header because the
  package did not ship it; when `audio_fm_regs` was added (2026-10-14) every
  field shifted and a loaded take read back `frame_count() == 0`, so takes
  silently failed to open in any Lab built against a newer engine.
- HD mixer: a `continue_playback` retrigger now extends the continued voice
  to the end and cut of the NEW window. It kept the old window's, so a looping
  Sequence whose window outlasts its step (Golden Axe «The Battle»: span 576,
  window 577) lost its HD one frame after every other pass as a `window_cut`,
  the original played until the next pass and the HD then started from zero
  — the restart and the leaked original heard on the character-select screen.
  `audio_qa_continue_extends_window` pins it.
- Anchoring: an in-step restart (Rule 5) now needs the WHOLE opening — the
  trigger and every other head signature starting on the same frame, with
  nothing the Sequence claims still sounding from the previous frame — instead
  of a head quorum. Wilderness (Golden Axe) repeats three of its five opening
  notes every few bars; each repeat re-anchored the Sequence inside its step,
  cut the HD loop and started it again from zero. `seq_anchor_frame_decided`
  gained a `sustained` input; the live pack and authored paths feed it from
  the detector, the table and the old signature pass none.
- HD mixer: a predecessor already fading out (window cut, restart anchor) no
  longer absorbs a `continue_playback` retrigger as a continuation. The
  retrigger starts a new voice (`restart`) while the old one drains. Before,
  the restart anchor cut the music and the rising edge of the same frame
  "continued" the dying voice: silence until the next anchor, then the track
  from the beginning.
- The audio detector read the YM2612 operator registers in slot order
  (S1, S3, S2, S4) as if they were operator order: in algorithm 4 the Total
  Level of operator 2 (a carrier) counted as timbre and that of operator 3 (a
  modulator) as volume, so a game fading its carriers changed the instrument
  on every note and the velocity followed the wrong operator. Instrument
  identities of algorithm-4 patches change with this fix; `match =
  "instrument"` rules authored on such a patch need their instrument re-read.
  `AytherSession::kAudioEventAlgo` is now 2, so a frontend cache of analysed
  events (the Lab's `.audioevents` sidecar) is re-analysed instead of feeding
  a bake the old signatures: a pack baked from such a cache has member
  signatures the live detector never produces, its hi-hat plays as a stranger
  under the HD and can cut the loop as a replacement.
- An original event that an assigned sound effect explains (its trigger, a
  head or a member of its sequence) no longer counts as another track taking
  over a channel of an exclusive music sequence: the game lent the channel to
  the effect. The second voice of Golden Axe's character-select effect cut
  «The Battle» HD loop and re-armed its anchor, and the intro then re-anchored
  on the loop's hi-hat.
- A sequence window learns the instruments of the members it sees; an event
  with one of them is the member at another volume (the signature hashes the
  carrier TL, the instrument does not): muted like the member, never a
  replacement, and in live authoring it keeps the window alive. A fade by the
  game left the original audible under the HD and ended the HD by absence.

- Sequence anchoring (`audio_seq_anchor.h`): on a frame tie, a Sequence that
  lists another candidate's signature now anchors before the one it claims,
  ahead of the "most specific" rule; continuation of a looping Sequence is
  tested at its step ("step reached, window alive") instead of "window ends
  exactly here", which never held when the HD asset outlasts the loop; and an
  occurrence inside the step that is the whole opening (trigger plus head
  quorum) re-anchors as a restart instead of being ignored as internal. Golden
  Axe «The Battle», 2026-10-14: the intro's hi-hat is a loop head, so at the
  intro→loop boundary the intro (fewer members) anchored first and replaced
  the loop on the music bus — the HD intro restarted at every pass — and the
  jump to the loop start on the character screen was ignored, leaving the HD
  out of phase until its window expired. The session cuts the running HD of a
  Sequence that re-anchors as a restart so the new window starts clean.
- FM signatures of a take that starts with the music already playing now
  match the authored ones. The detector hashes instrument and pitch from its
  own register shadow at key-on, and a game loads its patches once per song:
  a take recorded mid-song never saw those writes, so every such channel
  hashed the same all-zero instrument and none of its signatures matched
  (Golden Axe «The Battle», 2026-10-14: five of six channels, the HD loop
  never anchored, and the same music recorded from before its first note
  matched everything). Takes recorded from this version seed the detector;
  older takes keep the old behaviour until re-recorded.
- Turning HD audio back on (`set_subsystems_enabled_mask` reopening the Music
  or Sfx gate, as switching the pause-menu profile back from «Original» does)
  now resumes the live HD instances at the emulated-clock offset, the same
  path as returning from a pause or from the assets bypass. Before, the
  original music kept playing until the sequence re-anchored.
- Turning HD audio off mid-session (`set_subsystem_enabled` or
  `set_subsystems_enabled_mask`, as the «Original» profile of the pause menu
  does) now stops the HD voices already playing, including the one a pause
  snapshot keeps. The original audio came back at once while the HD music
  went on, so both played together.

### Security

- `zip` 2.4.2 → 9.0.5 (RUSTSEC-2026-0367, -0368, -0369: `ZipArchive::extract`
  following symlinks and keeping SUID/SGID bits). The core never extracts an
  archive to disk; it reads entries by index, so the advisories do not reach
  it, but `audit.toml` keeps no exceptions. An entry whose name or data offset
  zip 9 cannot report is rejected like an unreadable central directory.

## [0.1.0-rc.17] - 2026-10-08

Render and audio findings of the spec 002 acceptance campaigns of 2026-10-05
and 2026-10-07 (O1 residuals, raster band carry, D-6b).

### Fixed

- Spec 002 (D-6b): `AytherSession::audio_hd_voices_state` gains an overload
  that hands out each voice's source PCM by shared ownership instead of
  copying it; a replay checkpoint no longer copies a stage's music.
- Spec 002 (D-6b): a prewarmed HD audio asset is also converted to the
  mixer's format, so the first key-on of a long track no longer stalls the
  frame that starts it (Golden Axe, 35 ms at the start of stage 1).
- Spec 002 (DI-21): raster bands are bounded by the core's recomposition from
  its final state, so a first palette write or an hscroll frame without exact
  line state no longer flashes the whole picture to the originals (Golden Axe,
  before the third wave).
- Spec 002 (DI-22): with HD, a band caused only by pattern writes is composed
  in HD; the original dialog box no longer shows dark blocks inside the HD box
  when the text page changes.
- Spec 002 (DI-20): a raster band no longer shows a strip of the original
  background across the HD one. A band pixel the core drew as in the previous
  frame keeps that frame's composed HD; only the changed pixels and their
  neighbours show the core's image (Golden Axe, the «Go to Turtle Town» box).
- Spec 002 (O1, RF-3.5): the first write of a frame to a horizontal-scroll
  word that already carries its final value now bands the lines above it that
  read that entry, since the core only journals changing writes; the frame-
  scoped LINE_STATE records are validated against their descriptor before
  they localize any band (Golden Axe, frame 4757).
- Spec 002 (O1, RF-10.3): in a raster frame with VRAM or DMA writes, a scene
  sprite whose final SAT entry no longer matches its occurrence bands its
  lines, so the edge of the previous screen's sprites no longer shows below a
  band (Golden Axe, frame 647, title to menu).
- Spec 002 (RF-3.6, RF-5.2): a valid empty or large PARSED_SPRITES snapshot is
  authoritative, scene inventory joins each occurrence to its exact parsed SAT
  record, and a failed snapshot or PARSED_SPRITES read fails the frame closed
  instead of reusing the previous frame's state.
- Spec 002 (RNF-5): `AytherRecording::patch_name` replaces an existing take on
  Windows (`ReplaceFileW`), closes the temporary file before publishing it and
  removes it on failure; the writer lock identifies a destination by its
  filesystem object, so path aliases and hard links serialize together.

## [0.1.0-rc.16] - 2026-10-05

Render findings of the spec 002 visual review (DI-17, DI-18) and of the
whole-take review (display enable, O2 hand-offs).

### Added

- Render observation contract 1.1 (spec 002, DI-18):
  `RenderFrameView::layers` and `DrawReport::layers` list the layers of the
  stack each frame was drawn with, and for an overlay (Acetato) whether its
  gate was open and its sheet drawn. A 1.0 consumer is still served.
- `AytherSession::PackOverlay::index`: the overlay's position in the layer
  stack the pack was authored with (`index` in `acetatos.toml`).
- `FrameView::raster_reasons` and `FrameView::raster_bands`: the core's
  raster reasons of the frame and the bands of lines they leave
  non-composable.
- `render_probe` stacks and draws the pack's overlays, reports them in every
  record, and checks continuity with `--check o3` (O3); `--no-images` scans a
  whole take.
- `FrameView::sprite_occ_core_drawn`: per sprite occurrence, whether the core
  drew it (the VDP line limits and the framebuffer judge, R5). The render
  probe's O2 invariant 6a reads it; before, it assumed every sprite drawn
  and checked nothing.

### Changed

- R8 by bands (spec 002, DI-17): a frame with raster writes in mid-screen
  loses HD only in the lines those writes touch, found from the core's raster
  journal and, for pattern writes, from the core's recomposition; elsewhere it
  keeps its HD. Before, the whole frame fell back to the core's image, which
  made the HD background flicker (Golden Axe Toma 3, frames 1568-1690,
  4062-4066 and 4742-4757).

### Fixed

- A Cuadro without an asset (recognition only: an Acetato's gate, a
  Kinematic step covered by its video) is kept by the `elements.toml` and
  `screens.toml` writers and readers. Before, it was dropped, so an Acetato
  gated on it never appeared from a baked pack (spec 002, F-1).
- A sprite replacement that touches a raster band is not applied in that
  frame: its members are drawn as originals in and out of the band, so one
  element never shows as original and as replacement at once (RF-10.1).
- A frame that ends with the display off (VDP register 1, bit 6) is the
  core's image, with no HD lane recognized or drawn over it, and the lines
  drawn before a register's first write in mid-screen take the value the
  previous frame ended with, so a one-shot write bands them (spec 002, A).
  Before, a game that turned the display off in mid-frame while VRAM still
  held a recognized background showed that background, or its HD Panorama,
  over a black screen for a frame (Golden Axe Toma 3, frame 2): the raster
  journal gave 0 bands and the frame composed whole.
- `render_probe` O2 invariant 6b accepts a pose hand-off, when every member
  of a replacement that leaves now belongs to one other drawn replacement,
  and compares members by layout (flips and relative positions) as well as
  identity. Before, a pose changing with the same sprites was reported as a
  replacement leaving before its members (116 frames of Toma 3).

## [0.1.0-rc.15] - 2026-10-04

Replay QA audio/image alignment (spec 002, P-9).

### Added

- Audio observation fact `audio_frame_output_boundary` (spec 002, P-9): for
  every frame that reaches the device, its first sample on the
  `engine_main_output` line after rate control (`output_position`,
  `sample_rate`, `resample_rate_q32`, `valid`), with or without HD voices.
  It needs the fact and PCM observers, costs nothing without them, and silent
  production emits none. Additive: no existing fact changes.

### Fixed

- `AudioPlayer::resume_transport` (after `pause_after_drain`) restarts the
  device with the next frame's PCM and no longer re-primes the drained
  backlog with silence when the pause outlasted the 250 ms stall detector, so
  frame k+1 follows frame k on the device line (P-9). Playback resumes with an
  empty backlog, as it already did after a short pause; rate control rebuilds
  it. Normal playback and `cut_transport_audio` are unchanged.

## [0.1.0-rc.14] - 2026-10-04

Replay QA inspection and visual representation fixes (spec 002).

### Added

- Render observation (spec 002, contract C3): the installed header
  `ayther/engine/render_observer.hpp`, `AytherSession::Config::render_observer`,
  `AytherSession::publish_render_observation` and
  `AytherRenderer::last_draw_report`. Per frame, a host learns which sprite
  occurrences were detected, which replacement claimed each one, why an
  assigned pose was not applied, how it was drawn and whether the frame could
  be composed. See `docs/RENDER_OBSERVATION.md`.
- Visual state (spec 002, contract C4): the installed header
  `ayther/engine/visual_state.hpp`, `AytherSession::game_state_identity`,
  `export_visual_state` and `restore_visual_state`. A checkpoint restored
  with the core state and the visual state presents the same frame as the
  linear run. See `docs/VISUAL_STATE.md`.
- `tools/render_probe` replays a take with or without a pack and writes the
  composed and core images and a JSON report per frame, with the O1 (no pack
  against the core) and O2 (pack invariants) oracles and the `--settle`,
  `--prewarm` and `--timing` options.
- Texture residency controls: `AytherRenderer::set_synchronous_textures`,
  `prewarm_textures` with its `PrewarmReport`, `sprite_texture_state`, and
  `AytherSession::catalog_texture_assets` and `pack_derived_state`.
- The pack validator reports `pose.asset_missing` and `pose.asset_unreadable`.

### Changed

- Replacement composition follows the rules R1-R9 documented in
  `docs/REPLACEMENT_COMPOSITION.md`: membership-only pose anchors, per-member
  depth partitions, the VDP sprite layer with per-pixel priority through a
  depth buffer, low-priority HD lanes in their plane pass, the framebuffer
  judge and per-line sprite limits, synchronous texture residency, poses
  without an asset left unclaimed, scroll composed by bands, and pack
  retirement. The SPIR-V of `indexed_plane.vert`, `sprite.vert`, `sprite.frag`
  and `sprite_mask.frag` changes accordingly.
- On a pack change the session now clears its own pack-derived state; the
  renderer's texture caches stay with the host, which still calls
  `AytherRenderer::evict_pack_textures`.

### Fixed

- A replacement no longer hides sprites it does not own, and is no longer
  drawn over or under the wrong sprites: the depth came from the pose's area
  and its anchor could be an unrelated sprite.
- Replacements no longer flicker or vanish while their texture decodes, and a
  cold run now produces the same image as a prewarmed one.
- Frames with raster writes in mid-screen are presented with the originals
  only, never an original and its replacement together.
- Retiring a pack no longer leaves its plane sets, screens, panoramas,
  kinematics or palette luminance peak behind.
- The animation grouper gives a hash shared by several slots the same group
  in every instance.
- The HD audio state exported while a take plays is complete even when the
  device still holds queued bytes, so the checkpoint restores.

## [0.1.0-rc.11] - 2026-10-01

### Added

- `AytherSession::set_audio_events` restores the events of an earlier
  `analyze_audio_events` of the same take without replaying it, so a frontend
  can cache them next to the take; `AytherSession::kAudioEventAlgo` versions
  the detector output for such caches.

### Fixed

- The caches derived from the audio events (sequence anchors, one-shot
  timbres) were keyed by the event count alone, so analysing another take
  with the same count kept the previous ones; any change of the events now
  rebuilds them.

## [0.1.0-rc.10] - 2026-10-01

### Changed

- A pose's `pose_key` now includes each member's flip relative to member 0
  when the members carry mixed flips. Two poses with the same sprites and
  layout that differ only in a member's relative flip get distinct keys, so the
  in-between between them fires. Poses with uniform, absent, or single-member
  flips keep their previous key byte for byte; only mixed-flip poses change.
  Packs store in-betweens by asset rather than by `pose_key`, so no baked pack
  breaks.
- A mirrored instance of a pose with authored flips and a symmetric layout,
  where a mirror arrangement coincides with the captured positions, is now
  emitted with its mirror bits instead of in the captured face. An HD asset
  drawn facing the opposite way in such a pose now renders inverted and is
  corrected with the asset's own horizontal flip. The same applies when such a
  pose's stored flips are shifted by a global mirror from the captured face.
  Single-sprite poses keep the previous behavior.

### Fixed

- Two poses with the same sprites and layout that differ only in the flip of a
  member resolved by absolute flip agreement alone. Flips stored shifted by a
  global mirror, as older authoring backfills saved them from a mirrored face,
  lost against the other variant, and in symmetric layouts the mirror
  arrangement was discarded by comparing positions only, so a mirrored
  instance could pick the wrong variant. Phase 2 now prefers the pose whose
  relative member flips agree with the observed ones, then the arrangement
  whose absolute flips agree. A single pose is still recognized in the other
  variant. A pose without flips counts as full relative agreement, and a single
  hit carries no relative evidence, so against a pose without flips only
  absolute agreement decides, as before, and the phase-1 order breaks the
  remaining ties. The one change in such a contest: a pose with flips whose
  relative flips disagree with the observed ones now yields to a pose without
  flips at equal hits, where before it could win on partial absolute
  agreement.

## [0.1.0-rc.9] - 2026-09-14

### Added

- Sequence substitutions in a pack can now carry their segmentation step
  separately from their window, through an optional `span` key on each
  `[[event]]` of `audio_events.toml` and a matching `span_frames` field on
  `AytherEventSub`. The window says how long the replacement claims and sounds;
  the step says how soon a new occurrence of the trigger means a NEW pass. An
  absent or zero `span` keeps segmenting by the window, so every pack baked
  before this key reads and sounds exactly as it did, and an older engine
  ignores the key. The field occupies the alignment hole that already sat
  before `match_instrument`, so no offset moves, the struct size is unchanged
  and the C ABI revision stays at 7; `event_sub_layout_tests` pins that.

### Fixed

- A Sequence played from a baked pack could never re-anchor on its own period.
  The pack had no way to express the segmentation step, so `audio_event_seq_view`
  left it at zero and the policy fell back to the window: a Sequence whose HD is
  longer than its phrase re-anchored at most once per HD length, and a phrase
  whose last note rings past the loop point swallowed the pass starting there.
  Only the live and replay paths ever carried a real step. Reading the new
  `span` key closes that gap; the authoring tool has to re-export the pack for
  the correction to reach an already-baked one.

## [0.1.0-rc.8] - 2026-09-11

### Fixed

- Plane sets were tried in the container's bucket order, so a one-member set
  could claim a cell before the larger set containing it was tried, and the
  larger set never matched (Golden Axe: assigning HD to the one-tile
  "Magic bar - Empty" and "Magic bar - Border" Objects cancelled the
  seven-tile "Ax Battler - Magic bar"). Sets are now tried by complexity —
  more members, then larger bbox, then id — so the most specific element
  claims first and the order is total (`src/session/plane_set_order.h`, unit
  oracle `plane_set_order_test`, overlap case in `paint_set_smoke`).

## [0.1.0-rc.7] - 2026-09-10

### Fixed

- The scene inventory joined 1x1 plane-tile subs to cells by screen position
  alone, so a plane-B cell under a plane-A glyph took the glyph's sub, was
  marked claimed, and the compose skipped the original beneath it (Golden Axe,
  Stage 1: the HD "MAGIC" letters erased the tree trunk and showed the
  backdrop). The join now requires the sub's plane
  (`src/session/plane_sub_join.h`, unit oracle `plane_sub_join_test`).
- Native CI now requires all ten core-related test results and rejects failures,
  duplicate results, and unexplained skips across the complete CTest log.
  Missing optional external cores no longer excuse bundled-core ABI or
  determinism tests that did not run.
- Resolution selection now includes the 1440p tier and agrees with the public
  C++ tier values for HD, Full HD, 2K, 4K, and 8K.
- Plane sets match complete occurrences in any VDP plane, independently of the
  plane recorded at capture. Emitted overlays follow the occurrence's plane.
- Layer focus retains 50% brightness outside a focused plane and 25% outside
  focused sprites, with consistent tint and opacity across rendering paths.
- External-core test executables resolve their binary from `AYTHER_ABI_CORE`
  or `core.lock`. Native CI rejects unexplained skips and missing test results.

## [0.1.0-rc.5] - 2026-09-02

### Added

- A public move-only `ayther::engine::CoreProbe` facade that owns temporary
  Libretro library loading, copies core metadata, returns platform diagnostics,
  and serializes the result without exposing loader or Libretro headers.

### Fixed

- Installed packages with the `engine` component now export a relocatable
  `Ayther_SHADER_DIR`, backed by the complete installed SPIR-V set; the
  out-of-tree package consumer verifies the asset contract.

## [0.1.0-rc.1] - 2026-09-01

The first tagged candidate. This entry also covers the initial development
of the repository before the tag. `0.1.0-rc.2` to `0.1.0-rc.4`, `0.1.0-rc.6`,
`0.1.0-rc.12` and `0.1.0-rc.13` have no entries of their own: their changes
were not recorded here when they were tagged.

### Security

- Added explicit production pack trust registries with Ed25519 signer identity,
  validity windows, revocation, game scope, and release-mode rejection of the
  public development key.
- Added reproducible tag releases with SPDX SBOMs, SHA-256 checksums, keyless
  Sigstore bundles, SLSA provenance, and signed SBOM attestations.
- Pack builders, readers, and validators now share canonical logical-path
  enforcement, duplicate-name rejection, bounded metadata reads, archive and
  entry size ceilings, total expansion limits, and ZIP compression-ratio
  defenses.
- Required pull-request jobs now run AddressSanitizer and
  UndefinedBehaviorSanitizer over the CPU test suite, a pinned `cargo-audit`
  against the locked dependency graph, and a short fuzz smoke over the pack,
  decoder, and FFI targets, keeping any crash as an artifact.
- Decoded-resource ceilings: an image's declared size is checked from its header
  before any pixel buffer is allocated, video dimensions are checked before
  libvpx is configured, decoded audio is capped per asset, and the Lua VM now
  has a 64 MiB memory ceiling alongside its existing instruction budget. A
  41-byte PNG declaring 12000x12000 passes every container check and is refused
  here.
- Key rotation, revocation, and per-game scope are pinned by fixtures: a two-key
  registry driven through an explicit clock, the same transitions end to end
  with real signed packs, and the whole set repeated through
  `ayther_pack_open_trusted` so the policy is proved at the FFI boundary too.

### Added

- Initial repository documentation structure.
- Contribution and security policies, attributes, and ignore rules.
- Reproducible Windows and Linux development environment setup guide.
- Root Rust workspace manifest and minimal `ayther_core` crate scaffold.
- Architecture, project-status, API/compatibility, pack-security, build/release,
  legal, roadmap, glossary, and decision records.
- Root CMake build for `ayther_core`, the partial `Ayther::core` install package,
  a public C11/C++20 header, and a headless cross-language ABI test.
- Direct third-party dependency inventory and release notice requirements.
- Native release presets for the complete engine (`*-release-engine`) and for
  the engine with VP9 (`*-release-engine-vpx`), each with build and test
  presets.
- A core-only out-of-tree package consumer, so the core artifact is proved
  consumable without the engine's native dependency surface.
- `tools/check_release_payload.ps1`, which verifies an unpacked artifact holds
  exactly the payload its name advertises, and proves the core package does not
  contain the engine.
- `tools/gen_release_notes.ps1` and `tools/verify_release_artifact.ps1`, which
  state the artifact scope on the release page and re-verify a published
  archive from a clean checkout.
- Separate Rust and C++ coverage reports on every pull request, and
  `clang-tidy` over the translation units a change touches.
- `tools/check_coverage.py`: a coverage gate enforcing a total floor and a
  changed-line floor per language, reporting the exact files and line ranges
  left uncovered. Thresholds live in `.github/coverage-thresholds.json` and the
  measured baselines are recorded in `docs/COVERAGE.md`.
- `windows-native-coverage`: LLVM source coverage on Windows, so the C++
  baseline is reproducible off the CI runner.
- `ayther::RuntimeOptions`: every `AYTHER_*` environment option is read once,
  validated, and injected into subsystems as an immutable value.
- `ayther::log`: structured records carrying severity, component, a stable event
  id, and typed fields, dispatched to a sink the frontend installs. `log.h`
  joins the installed public header surface so a host can install one.
- `session::PackRuntime`: pack activation, the trust registry, profiles,
  declared systems, asset lookup, and validation, unit tested without an
  emulator core, an audio device, or a Vulkan context.
- `tools/test_core`: a deterministic libretro core, owned here and built from
  source on both platforms, that speaks the AYTHER ABI. Built twice, with and
  without the extension entry point, so both halves of the negotiation run.
- `tools/e2e_determinism`: the whole pipeline -- synthetic ROM, test core,
  signed pack, scripted inputs -- hashed run-to-run and against pinned
  cross-platform constants.
- `tools/check_gpu_matrix.ps1`: records which device and driver answered and
  fails when the GPU suite was skipped rather than executed.
- `tools/check_rc_consumer.ps1` and `tools/make_test_pack`: install a release
  candidate outside the source tree, drive it as a frontend does with a trusted
  pack, and refuse a report containing repository paths.
- `AytherSession::Config::trust_registry`, without which a release build could
  open no pack at all.
- `docs/SUPPORT_MATRIX.md`: the published support matrix, separating what was
  verified on a developer machine from what only CI covers and what nothing has
  measured, with the operating systems, architectures, compilers, GPU backend,
  and VPX configurations behind each claim.
- A compatibility window per axis in `docs/API_COMPATIBILITY.md`, stating what
  each build accepts and produces for the release, flat C ABI, pack manifest
  schema, pack container format, extension ABI, and SDK C API.

### Changed

- Cargo, CMake, vcpkg, SDK, engine validation, and Lua now share the `0.1.0`
  release version; ABI and pack-schema values are explicitly independent
  protocol revisions.
- A tag now publishes three clearly named artifact families per platform --
  `ayther-core`, `ayther-engine`, and `ayther-engine-vpx` -- instead of one
  core-only archive named after the engine. Each is built, tested, unpacked,
  payload-checked, and consumed from its own archive before publication.
- The release version contract accepts pre-release tags such as `v0.1.0-rc.1`.
- First-party C++ compiles with warnings as errors, with no target-level
  opt-out for our own code. The only two exempt targets are `ayther_ymfm`
  (vendored) and `ayther_cxx` (generated by cxxbridge), both documented at
  their definition.
- Deprecated platform APIs are wrapped rather than suppressed: `tools/` now
  goes through `ayther::file_open` and `ayther::env_get` like the engine does.
  `_CRT_SECURE_NO_WARNINGS` is defined nowhere in the repository.
- `ayther_diagnostic.h`: portable three-line windows for the one suppression
  that is legitimate -- the ABI parity oracles, which must call the deprecated
  accessors they exist to compare against.
- Engine code no longer writes to `stderr` or `stdout` directly. All 173 call
  sites now emit structured log records; the only console writer left is the
  central fallback used when no sink is installed.
- A malformed `AYTHER_*` option is reported and ignored instead of being parsed
  by `atoi`, which could not distinguish a typo from a deliberate zero.
- All five ABI oracles now execute instead of reporting CTest's skip code: the
  core they needed is built from source rather than fetched as an ignored
  binary.
- Coverage is a gate rather than an informational artifact: a total below the
  floor, or new code below the changed-line floor, fails the build.
- The end-to-end determinism oracle pins only the frames and audio hashes.
  Events and work RAM are compared run-to-run but not pinned: both were
  measured to change with the optimisation level, so pinning them left the
  `-O0` coverage job permanently red.

### Fixed

- Six ignored `[[nodiscard]]` results in the GPU smoke tools. `set_visible` and
  `set_content` report whether the id was theirs to change, and dropping that
  answer is how a smoke test ends up compositing an empty layer stack and
  reporting green. They are now checked.
- Two unused parameters in `abi_write_control`, and a descriptor plus its
  capability list and recomposition cache left compiled into the ABI-less test
  core, where nothing could reach them.
- Native coverage excluded nothing on Windows. The exclusion pattern matched
  only `/`, so the vendored `third_party/` tree landed in the denominator.
- Coverage totals double-counted lines. `llvm-cov` emits one `DA` record per
  region, and summing the `LF`/`LH` summary fields counted a line once per
  region instead of once.
- `AYTHER_ENABLE_COVERAGE` emitted `-O0 -g`, which `clang-cl` rejects as unused
  arguments and, under warnings-as-errors, fails the build.
- `ayther_pack_profile_field(pack, i, "name")` returned nothing. The Rust side
  still matched the pre-rebrand spelling `"nombre"` while the C header and every
  caller used `"name"`, so a pack's profile display name never reached a C++
  consumer. Both spellings are accepted now.
- A trust-registry key could not be scoped to a real game. `valid_game_scope`
  rejected `:`, but the canonical game id is `crc32:XXXXXXXX`, so any registry
  naming an actual title was malformed and the only usable scope was `"*"` --
  per-game delegation that refused every game it was pointed at.
- A release build could open no pack whatsoever through `AytherSession`: an
  unsigned pack is refused, the development key is refused in an optimized
  build, and `Config` had no way to name a production trust registry.

[Unreleased]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.29...HEAD
[0.1.0-rc.29]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.28...v0.1.0-rc.29
[0.1.0-rc.28]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.25...v0.1.0-rc.28
[0.1.0-rc.25]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.24...v0.1.0-rc.25
[0.1.0-rc.24]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.23...v0.1.0-rc.24
[0.1.0-rc.23]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.22...v0.1.0-rc.23
[0.1.0-rc.22]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.21...v0.1.0-rc.22
[0.1.0-rc.21]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.20...v0.1.0-rc.21
[0.1.0-rc.20]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.19...v0.1.0-rc.20
[0.1.0-rc.19]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.18...v0.1.0-rc.19
[0.1.0-rc.18]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.17...v0.1.0-rc.18
[0.1.0-rc.17]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.16...v0.1.0-rc.17
[0.1.0-rc.16]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.15...v0.1.0-rc.16
[0.1.0-rc.15]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.14...v0.1.0-rc.15
[0.1.0-rc.14]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.11...v0.1.0-rc.14
[0.1.0-rc.11]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.10...v0.1.0-rc.11
[0.1.0-rc.10]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.9...v0.1.0-rc.10
[0.1.0-rc.9]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.8...v0.1.0-rc.9
[0.1.0-rc.8]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.7...v0.1.0-rc.8
[0.1.0-rc.7]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.5...v0.1.0-rc.7
[0.1.0-rc.5]: https://github.com/Ayther-Dev/AYTHER-Engine/compare/v0.1.0-rc.1...v0.1.0-rc.5
[0.1.0-rc.1]: https://github.com/Ayther-Dev/AYTHER-Engine/releases/tag/v0.1.0-rc.1
