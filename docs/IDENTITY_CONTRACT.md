# Identity contract

**Status:** implemented public contract; current version `2` (spec 014); version 1 is frozen (spec 008, TP-011.1).

This table names every identity class, how it is computed, from which observables, who computes it and which emulator timing behaviour an emulator core must reproduce so the identifier does not change. The algorithms themselves are specified in [Pack identity specification](IDENTITY_SPECIFICATION.md). A core that changes any identifier is a pack-compatibility change, not a core detail.

Changing this contract requires a new version of the contract and a new spec. Packs record the version they were made with (`[identity] contract`); a reader that finds a greater version rejects the pack with `pack.identity_contract_too_new`. A pack that declares an older contract, or none, keeps that version's rules.

## Version 1

| Class | Identifier | Input observables | Computed by | Timing sensitivity the core must reproduce |
|---|---|---|---|---|
| `sprite` | xxh3_64 over the pattern nibbles, host order, algorithm 1 | VRAM, `PARSED_SPRITES` (pattern, width, height) | Engine | Which sprites are parsed and drawn per line (`SPRITE_OUTCOME`: `DROP_LINE`, `DROP_PIXEL`, `MASKED_X0`) and the order of the sprite attribute table |
| `plane_tile` / `window_tile` | FNV-1a-64 over 32 bytes in bus order plus palette, algorithm 1 | VRAM, `LINE_CELLS`, `ATTRIBUTION` | Engine | Per-pixel attribution and per-line register changes (`LINE_REGS`, `LINE_CRAM`) |
| `pose` | Canonical multiset of (x, y, hash) over the four mirrors | Sprites of the frame | Engine / Lab | Capture order (sprite attribute table) |
| `palette_variant` | xxh3 of the 16-colour line after 30 stable frames | CRAM, `LINE_CRAM` | Engine | Per-frame stability |
| `audio_event` (`fm`, `psg`, `dac`, `pcm`) | FNV over registers, FM without carrier TL, algorithm 3 | `AUDIO_WRITES` (order and values), event limits at key-on and key-off | Engine | Order of the writes within the frame; the value of `cycle` is not used |
| `instrument` | Space `0xF2` over start and loop (PCM) or the FM patch | Audio events | Engine | None |
| `element` (Drawing / Object) | Set of `plane_tile` / `sprite` with layout | Lab catalogues | Lab | None |
| `panorama` | Commutative sum per plane and cells | `LINE_CELLS`, per-line scroll | Engine / Lab | Per-line scroll and raster bands |
| `sequence` | Signature of the FM/PSG event sequence | Audio events | Lab (detector) | Segmentation by frame |

## Version 2

Packs that declare `[identity] contract = 2` use these identities for their image elements; every class not listed here keeps its version 1 row. The rules are in [Identity contract version 2](IDENTITY_SPECIFICATION.md#identity-contract-version-2).

| Class | Identifier | Input observables | Computed by | Timing sensitivity the core must reproduce |
|---|---|---|---|---|
| `sprite` (v2 member) | xxh3_64 over `[w, h]` and the lexicographically smallest pixel array of the four flips (flip-invariant); the flips are compared apart | VRAM, `PARSED_SPRITES` (pattern, width, height, flips) | Engine | As version 1, plus `MASKED_X0`, line drops and the Window decide whether a member is visible, and so whether it is excused |
| `plane_cell` (v2 member) | FNV-1a-64 over the 32 pattern bytes in bus order, without the palette; palette line and flips are compared apart; pattern 0 or all-zero bytes is transparent | VRAM, `LINE_CELLS`, `ATTRIBUTION` | Engine | As `plane_tile` in version 1 |
| `element` (Drawing / Pose v2) | Members (v2 hashes, palette, flips and exact relative positions) with `quorum`, `quorum_pct`, `palette_free` and `mirror` | Lab catalogues | Lab (bake), Engine (validation) | Visibility of each member in the active area (R-2) |

## Time base of `cycle`

`cycle` in `AUDIO_WRITES` counts master clock cycles (53 693 175 Hz NTSC, 53 203 424 Hz PAL) from the start of the frame, measured on gpgx r4 (spec 008, TP-011.2). No identity depends on its value; only the equivalence between emulation providers does.

## Versioning

| Version | Meaning |
|---|---|
| 1 | What gpgx `ayther-abi-1.10-r4` (`7109a7c2`) produces with the version 1 algorithms |
| 2 | Version 1 plus the palette-independent, flip-invariant image members and their matching rules (spec 014) |
