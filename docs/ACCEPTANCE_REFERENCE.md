# Recognition acceptance reference (format 1)

Status: **implemented** (spec 014, RF-19, DT-8).

An acceptance reference records, for one take of the recognition corpus, which
large elements are visible in which frames. `recognition_accept` compares the
recognition of every frame against it (see
[Recognition acceptance runner](RECOGNITION_ACCEPT.md)). The Engine owns the
format; the Lab edits it through the installed API.

## Location

One file per take, next to the Lab project:

```text
<project>/acceptance/<take_id>.toml
```

## Format

```toml
format = 1
take_id = "ax-gameplay"
take = "Gameplay, stage 1"
provider = "tessera"

[[elements]]
id = "0x00000000000e0911"
name = "Explosion 11"
intervals = [[24700, 24745], [31002, 31002]]

[[doubtful]]
first = 24700
last = 24700
note = "edge of the appearance"

[[accepted]]
element = "0x00000000000e0911"
first = 24701
last = 24701
kind = "missing"
reason = "frame in the middle of a DMA update"

[end]
elements = 1
doubtful = 1
accepted = 1
```

| Key | Content |
| --- | --- |
| `format` | `1`. A reader rejects a higher number (`reference.format_future`). |
| `take_id`, `take` | Take identifier (required) and display name. |
| `provider` | Always `tessera`: the corpus runs on the native provider (R-21). |
| `[[elements]]` | The closed corpus list (R-1): `id` (pack element id, `0x` hex), `name`, and `intervals`. |
| `intervals` | `[first, last]` take frames, both inclusive, one per appearance, even when it lasts a single frame. |
| `[[doubtful]]` | `first`, `last` and `note`: frames excluded from the comparison for every element (R-20). |
| `[[accepted]]` | A discrepancy the owner confirmed (RF-19.4): `element` (in the corpus list), `first`, `last`, `kind` (`missing` or `extra`) and a non-empty `reason`. |
| `[end]` | Always last. It repeats the number of `elements`, `doubtful` and `accepted` entries so that a truncated file is detected. |

## Validation on read

| Code | Cause |
| --- | --- |
| `reference.io` | The file cannot be read or written. |
| `reference.malformed` | A required key is missing or has the wrong type, an id is not `0x` hex, a `kind` is unknown or an accepted entry has no reason. |
| `reference.format_future` | `format` is newer than this Engine. |
| `reference.truncated` | The file is not complete TOML, has no `[end]`, or its counts differ from the entries. |
| `reference.interval_inverted` | An interval, doubtful range or accepted range has `first` greater than `last`. |
| `reference.unknown_element` | An accepted entry names an element that is not in the corpus list. |
| `reference.duplicate_element` | The corpus list names an element twice. |
| `reference.provider` | `provider` is not `tessera`. |

## Atomic write

Writing validates the reference first, then writes a temporary file next to
the target, flushes it to disk and renames it over the target (RNF-9). A
failure at any step leaves the previous file intact and removes the temporary
file. The serialization is stable: the same reference always gives the same
bytes.

## API

- Rust: `ayther_core::acceptance_reference` (`read_acceptance_reference`,
  `write_acceptance_reference`, `parse_acceptance_reference`,
  `format_acceptance_reference`).
- C++: `include/ayther/engine/acceptance.hpp` (`ayther::engine::AcceptanceReference`,
  `read_acceptance_reference`, `write_acceptance_reference`).
