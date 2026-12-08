# Audio continuity pack format

**Status:** implemented for reading and validation (schema `1`). At playback,
`category`, `repeat_policy`, `gain_linear`, and the loop region take effect on
events that have a `duration`; the other schema-1 fields are specified but not
present (see [What playback applies](#what-playback-applies)).

**Last verified:** 2026-12-07

Continuity says how an HD audio replacement behaves when its trigger repeats,
ends or changes: whether it continues, restarts or overlaps, how it
transitions, and which bus it competes on. It is stored on each `[[event]]`
entry of `audio_events.toml`, next to the event's existing `signature`,
`asset`, `duration`, `loop` and related fields. The format is the same for
packs played on the `libretro` and `tessera_native` providers.

## Schema 1 fields

`continuity_schema = 1` opts an event into the explicit contract. Every field
below is optional; an omitted field takes the default of the event's
`category`.

| Field | Type and unit | Valid values |
|---|---|---|
| `category` | string | `music`, `ambient`, `effect` (default), `voice` |
| `repeat_policy` | string | `continue`, `restart`, `overlap` |
| `transition_policy` | string | `cut`, `fade` |
| `loop_begin`, `loop_end` | asset frames at 44.1 kHz ([What playback applies](#what-playback-applies)) | both or neither; `0 <= begin < end <= 4294967295` |
| `entry_point` | source sample frames | non-negative |
| `fade_in_duration_ns`, `fade_out_duration_ns` | nanoseconds | 0 through 600,000,000,000; non-zero requires `transition_policy = "fade"` |
| `gain_linear` | finite float | 0 through 4 |
| `sequence_priority`, `bus_priority` | signed integer | int32 range |
| `max_voices` | unsigned integer | 1 through 256; must be 1 when `exclusive_bus` is true |
| `exclusive_bus` | boolean | strict TOML boolean |
| `bus` | UTF-8 identifier | 1 through 64 bytes; defaults to the category name (`effects` for `effect`) |

Category defaults (`default_audio_playback_policy`,
`include/ayther/audio_playback_policy.h`):

| Category | Repeat | Transition | Voices | Exclusive bus |
|---|---|---|---:|---|
| `music`, `ambient` | `continue` | `cut` | 1 | yes |
| `effect` | `overlap` | `cut` | 32 | no |
| `voice` | `restart` | `cut` | 8 | no |

The *Voices* and *Exclusive bus* columns are the validated policy. At playback,
exclusivity follows the category and no voice limit is enforced.

## What playback applies

Every field above is validated, but playback uses only some of them, and only
on events with a non-zero `duration`, which open a window. In live play, an
event without `duration` plays as a single sound: it restarts on every trigger,
never loops, starts at gain 1.0, and plays to the end of its asset, ignoring
`fade_frames` and `tail_frames`.

| Field | Applied | Behavior today |
|---|---|---|
| `category` | yes | `music` and `ambient` are exclusive: a new track of the same category replaces the one playing. `effect` and `voice` are not exclusive |
| `repeat_policy` | yes | Decides what a new trigger of the same event does |
| `transition_policy` | no | Every replacement is a cut: a new `music` or `ambient` track stops the previous one at once. A restart of the same event fades its previous copy over 2646 frames (60 ms), whatever this field says |
| `loop_begin`, `loop_end` | yes | Read for every event, with or without `continuity_schema`, and used only when the event has `loop = true`; a region that runs past the end of the converted asset is clamped to it, and a region left empty loops the whole asset |
| `entry_point` | no | Playback starts at the beginning of the asset, or at the elapsed position when HD audio resumes |
| `fade_in_duration_ns`, `fade_out_duration_ns` | no | No fade-in exists; see `transition_policy` |
| `gain_linear` | yes | Multiplied by the bus volume when the voice starts; moving a volume slider later replaces it |
| `sequence_priority`, `bus_priority` | no | Not read after validation |
| `max_voices` | no | Validated only |
| `exclusive_bus` | no | Exclusivity follows `category` |
| `bus` | partly | The volume controls use the literal key: `music`, `sfx`, and `voice` select Music, Effects, and Voices; any other value, and an absent key, select Effects. The category-name default is recorded but does not route |

Loop positions count frames of the asset as the Engine plays it. Each asset is
converted once to interleaved S16 stereo at 44.1 kHz and the region applies to
that conversion, so for an asset recorded at another rate, multiply seconds by
44,100 instead of using the file's own sample positions.

For an event resolved through a match rule (`match = "instrument"` or
`"instrument_pitch"`), the loop region, gain, and bus are looked up with the
variant's signature and fall back to their defaults.

Other audio defects that affect packs are listed under
[Known defects](PROJECT_STATUS.md#known-defects).

## Legacy events

An event without `continuity_schema` is a legacy event. The reader sets
`used_legacy_defaults` and derives the category from the event's `bus` key:
`music` and `voice` map to those categories, anything else (including an
absent key) maps to `effect` on bus `effects`. The policy is then the category
default above.

Two consequences matter to pack authors:

- A legacy entry receives `gain_linear = 1.0`, and the Engine reads the gain
  from the continuity entry first, so the legacy `gain` key has no effect.
- AYTHER Lab bakes a Sequence that has neither a type nor an explicit policy
  without a `bus` key, so it plays here as an `effect`, while the Lab previews
  it as ambient.

## Related event fields

These keys sit on the same `[[event]]` entry and interact with continuity:

| Key | Meaning | Limitation today |
|---|---|---|
| `gain` | Legacy linear gain; a value of 0 or less is treated as 1 | No effect |
| `bus` | Volume control of the event; for a legacy event, also its category | Only `music`, `sfx`, and `voice` are recognized |
| `match`, `instrument`, `pitch` | Match rule `instrument` or `instrument_pitch`, the instrument identity in hexadecimal, and the pitch for `instrument_pitch`; without `match` the signature must match exactly | A matched variant loses its authored settings |
| `[[event.condition]]` | RAM conditions that allow the replacement | A blocked Sequence silences its original notes, a single event ignores its conditions during live play, and an unreadable condition is dropped |

## Validation

- Values keep their declared units; the Engine does not clamp or silently
  discard invalid values.
- Any invalid value rejects the whole continuity catalogue: `ok` is false,
  `values` is empty, and `diagnostic` names the event signature, the field, the
  actual value and the expected range.
- A `continuity_schema` other than 1 rejects the whole catalogue.
- When the catalogue is rejected, `AytherSession` logs the diagnostic under
  `audio_continuity_schema` and loads none of the file's audio assignments.
- Entries that are not tables or have no non-zero `signature` are skipped.
- Reading never rewrites the pack.

## API

The installed package exposes the reader and value types through
`<ayther/ayther_components_toml.h>`:

```cpp
ayther::AudioContinuityCatalog result =
    ayther::parse_audio_continuity_toml(audio_events_text);
if (result.ok) {
  // result.values: signature -> AudioContinuityConfig
}
```

Check `result.ok` before using `result.values`. This schema is independent of
the `.ay` container format and the manifest schema.
