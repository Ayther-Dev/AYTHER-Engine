# Pack identity specification

**Status:** implemented public contract; identity contract `2`; pre-release and not frozen

**Last verified:** 2026-11-19

AYTHER binds every replacement to an identity derived from observed emulated
state. This document specifies those identities precisely enough for an
independent implementation to reproduce them without reading AYTHER source.
The reference implementation is under `core/src/`; its known-answer tests
(KATs) are normative when prose and code appear to disagree.

> [!WARNING]
> Identity changes are pack-compatibility changes. A failing published KAT is
> not a prompt to update an expected number. It is evidence that an identity
> changed and that existing packs may no longer match. Investigate, document
> the compatibility impact, and provide migration tooling before accepting it.

This contract is public so community tooling can author compatible packs.
AYTHER Lab may accelerate authoring, but it must never be the only way to
produce a pack. This interoperability promise does not grant rights to ROMs,
game assets, emulator cores, or derivative content. See
[Legal and distribution boundaries](LEGAL_AND_DISTRIBUTION.md).

## Contract version and providers

`AYTHER_IDENTITY_CONTRACT` (`include/ayther/ayther_identity_contract.h`) is
`2`. It is mirrored by `IDENTITY_CONTRACT` in `core/src/identity_kat.rs` and by
the `[identity] contract` key of the generated vectors;
`tests/unit/identity_contract_kat_test.cpp` pins all three. The number changes only
when an identity function changes, which invalidates published packs.
[Identity contract](IDENTITY_CONTRACT.md) lists each identity class per
version, with its observables and the timing a core must reproduce.

A pack declares the contract it was baked with in the manifest's `[identity]
contract`. Pack validation rejects a newer contract
(`pack.identity_contract_too_new`); a pack that declares an older contract, or
none, loads without a warning, and its identities that changed simply stop
matching. Packs baked before audio-event revision 3 (2026-10-17) declare no
contract and carry FM signatures that no longer match; they must be baked again.

Identities are functions of machine state, not of the emulator that produced
it. Both emulation providers feed the same hashers through the same
observation surface:

| Provider | Observation source | Identity status |
|---|---|---|
| `libretro` with the AYTHER-aware Genesis Plus GX fork | `RetroRunner` | reference |
| `tessera_native` (Mega Drive) | `TesseraBackend` | identical sprite, plane-tile, plane-cell, attribution, and audio-event identities (spec 008 gate G2, closed 2026-11-12) |

A pack baked on one provider therefore loads and matches on the other.
`tools/parity_bench` verifies this (`dump --identities` and `--cross-pack`).
Provider setup is described in [Tessera native provider](TESSERA_NATIVE.md).

## Global hash conventions

All identities in this document are unsigned 64-bit values. TOML serializes
them as `"0x%016llx"`; readers may also accept the hexadecimal digits without
the prefix.

Two hash families are used:

- `xxh3_64`, from `xxhash-rust::xxh3::xxh3_64` with seed zero, for sprite,
  pose, palette-variant, and animation-group identities;
- FNV-1a-64 with AYTHER's nonstandard seed for audio and plane-tile identities.

```text
SEED  = 0x14650FB0739D0383
PRIME = 0x00000100000001B3  (1,099,511,628,211)
mix(h, b) = (h XOR b) * PRIME, wrapping modulo 2^64
```

> [!CAUTION]
> `SEED` is not the canonical FNV offset basis
> `0xCBF29CE484222325`. Using the canonical value produces incompatible
> identities even though the implementation otherwise looks correct.

Mega Drive / Genesis conventions used below:

| Concept | Contract |
|---|---|
| Tile | 8×8 pixels, 4-bpp planar, 32 bytes, two pixels per byte |
| CRAM | Four lines of 16 words; packed 9-bit color: R bits 0–2, G 3–5, B 6–8 |
| Planes | `0 = A`, `1 = B`, `2 = Window`; mask bits 0, 1, and 2 respectively |
| Sprite coordinates | Top-left screen position is the raw SAT value minus 128 |
| Visible area | 256/320 × 224/240 for H32/H40 × V28/V30 |
| VRAM byte order | The observation surface exposes a word-swapped buffer on both providers; each algorithm below states whether it applies `^ 1` |

## Sprite hash

Reference: `core/src/vram_sprite.rs`.

For `w_tiles` and `h_tiles` in `1..=4`:

```text
buf = []
for t in 0 .. (w_tiles * h_tiles):
    tile = vram[(tile_idx + t) * 32 .. +32]  # no ^1 correction
    for byte in tile:
        buf.push((byte >> 4) & 0x0F)         # high nibble first
        buf.push(byte & 0x0F)
hash = xxh3_64(buf)
```

The decoded buffer contains 64 palette indices per tile.

- The hash is palette-blind: CRAM colors and the palette-line index do not
  participate.
- It is flip-invariant by construction: H/V flips are not applied while
  decoding. Orientation travels separately with the occurrence.
- A tile outside VRAM contributes 64 zero bytes; the input is never truncated.
- Position, SAT slot, link, priority, palette, flips, and explicit dimensions
  do not participate. Dimensions affect only the input length.
- An occurrence is discarded when
  `x <= -(w*8) || y <= -(h*8) || x >= 336 || y >= 240`.

The parser scans all 80 SAT slots and reconstructs SAT words from the
word-swapped buffer. The decoded fields are:

```text
screen_y = (w0 & 0x03FF) - 128
h_tiles  = ((w1 >> 10) & 3) + 1
w_tiles  = ((w1 >>  8) & 3) + 1
link     = w1 & 0x7F
priority = w2 >> 15
palette  = (w2 >> 13) & 3
vflip    = (w2 & 0x1000) != 0
hflip    = (w2 & 0x0800) != 0
tile_idx = w2 & 0x07FF
screen_x = (w3 & 0x01FF) - 128
```

> [!NOTE]
> Sprite assignments saved by tooling that used an earlier parser (which
> followed the link chain and decoded bytes in logical big-endian order) can
> reference hashes of the wrong graphic. They require re-observation or
> re-authoring.

### Pose identity

A pose is its member sprites, their layout, and the flip of each member
relative to the others. Mirroring the whole pose, or inverting every member's
flip at once, is a state of the same pose, not a new one.

`pose_key` preserves capture order:

```text
buf = concat(hash.to_le_bytes() for hash in captured_hashes)
if flips is present, len(flips) == len(hashes) >= 2,
   and some (flips[i] ^ flips[0]) & 3 != 0:
    buf += [(f ^ flips[0]) & 3 for f in flips]   # one byte per member
pose_key = xxh3_64(buf)
```

Do not sort. A one-sprite pose intentionally has the same content identity on
the single-substitution and pose paths. A pose whose flips are absent, of the
wrong length, uniform, or that has a single member is not mixed: its key is the
hash-only key above, byte for byte. Only mixed-flip poses append the relative
flip bytes, so two poses that differ only in a member's relative flip get
distinct keys while a globally shifted copy of the same flips (`1|0|0` and
`0|1|1`) keeps one key. Reference: `pose_key_with_flips` in
`core/src/vram_sprite.rs`.

When several authored poses complete over the same occurrences with the same
number of real hits, resolution prefers, in order:

1. the pose with the largest group of matched members sharing one
   `observed_flip ^ authored_flip` value (relative agreement, which decides
   which pose);
2. the arrangement whose observed flips equal
   `authored_flip ^ arrangement_mirror` (absolute agreement, which decides the
   face);
3. the stable base order: more members first, live overrides before the pack
   catalog, then load order.

A pose without flips has relative agreement equal to its hit count, so unknown
flips never separate poses, and its absolute agreement is zero. This is a
preference, not a filter: a pose alone is still recognized when the other
relative-flip variant is on screen. Poses with flips and two or more members
try all four mirror arrangements even when some coincide in position;
single-member poses and poses without flips discard positionally repeated
arrangements.

### Animation group identity

For each SAT slot, the grouper maintains a rolling 64-frame window. Members are
hashes observed at least twice; at least two distinct members are required. It
recomputes every 16 frames and rejects a group when one pose accounts for more
than 70 percent of observations.

```text
members.sort()
anim_group_id = xxh3_64(concat(hash.to_le_bytes() for hash in members))
```

`0` means no group. Unlike `pose_key`, member order is deliberately discarded.
Do not use `anim_group_id` as a stable playback key: the rolling member set may
change as an animation transitions. Playback resolution uses pose identity.

### Palette-variant signature

Reference API: `ayther_palette_signature(cram, line, slots)`.

```text
buf = []
for slot in 0 .. 16, ascending:
    if slots & (1 << slot):
        color = cram_words[(line & 3) * 16 + slot] & 0x01FF
        buf += [color & 0xFF, color >> 8]  # little-endian
signature = xxh3_64(buf)
```

Out-of-range CRAM reads contribute zero. `0` means no signature. The signature
is computed only after the palette line remains unchanged for 30 frames
(`SIG_STABLE_FRAMES`), which prevents fades from fragmenting identity.

Variant resolution minimizes total cost; ties select the lower variant index:

| Dimension | Match | Wildcard | Mismatch |
|---|---:|---:|---:|
| Palette | 0 | 20 | 200 |
| H flip | 0 | 1 | 2 |
| V flip | 0 | 1 | 2 |
| Palette signature | 0 | 50 | 400 |

## Plane-tile hash

Reference: plane observation in `src/ayther_session.cpp` and the independent
oracle in `tests/integration/plane_hash_variants_test.cpp`.

Read a nametable word with the word-swap correction:

```text
rd(off) = vram[off ^ 1]
word    = (rd(base + cell*2) << 8) | rd(base + cell*2 + 1)
pattern = word & 0x07FF
palette = (word >> 13) & 3
hflip   = (word >> 11) & 1
vflip   = (word >> 12) & 1
```

Pattern zero is an empty cell and is skipped. Otherwise:

```text
h = SEED
for b in 0 .. 32:
    h = mix(h, vram[(pattern * 32 + b) ^ 1])
h = mix(h, palette & 3)
```

This hash is flip-invariant but not palette-blind. The palette line is the
final mixed byte. `ayther_plane_tile_hash_repalette` and
`ayther_plane_tile_hash_variants` derive another palette variant by reversing
the final FNV step and applying the requested palette.

> [!IMPORTANT]
> Sprite graphics do not apply `^ 1` and ignore palette. Plane tiles apply
> `^ 1` and include palette. Confusing the two definitions is a common silent
> interoperability failure.

### Algorithm versions and stored patterns

The plane-tile hash above is algorithm `1` (`ayther::kPlaneTileHashAlgo`,
`include/ayther/ayther_element_record.h`); the sprite hash is algorithm `1`
(`AytherRecording::kSpriteHashAlgo`). A store that keeps identities next to
their pattern bytes records both values and treats a mismatch as stale.

Element records (spec 007) store patterns in **bus order**, the byte the VDP
reads at tile offset `o`, that is `vram[o ^ 1]` of the host array. Their
reproducers are:

```text
plane_tile_hash(bus32, pal)   = the loop above over bus32[b], then pal & 3
sprite_pattern_hash(bus, n)   = sprite hash over host[i] = bus[i ^ 1]
                                (C: ayther_sprite_pattern_hash(host, n))
```

`ayther_sprite_pattern_hash()` hashes bytes already in host order, `n` a
multiple of 32, and equals the sprite hash of the same tiles read from VRAM.

## Audio-event signature

Reference: `core/src/audio_event.rs`. The detector output is versioned by
`AytherSession::kAudioEventAlgo`, currently `6`.

Input is the raw chip-write stream `{cycle, addr, data, chip}`. `cycle` does
not participate, which keeps the identity stable during replay. Chip IDs are
`0 = FM/YM2612`, `1 = PSG/SN76489`, and `3 = PCM/RF5C164`. FM `addr` is the
latched register in `0x000..0x1FF`, not the bus port.

Event boundaries:

| Source | Opens | Closes |
|---|---|---|
| FM channels 0–5 | write `0x28` with `(data & 0xF0) != 0`; invalid channel code 3 is ignored; channel 5 is ignored while DAC is active | key-off; end is `max(frame-1, start)` |
| DAC, reported as FM channel 5 | first frame with DAC enabled, writes to `0x2A`, and sample range at least 8 | after six silent frames; end is the last frame carrying signal |
| PSG channels 0–3 | attenuation differs from `0x0F` | attenuation becomes `0x0F` |
| PCM channels 0–7 | typed key-on; retrigger closes then opens | typed key-off; pitch and volume do not alter the captured signature |

A key-off without a key-on produces a residual event `[0, frame-1]` only when
`frame > 0` and the corresponding bit was present in `initial_active`.

Signatures use the AYTHER FNV seed:

```text
FM:  h = mix(mix(SEED, 0), channel)
     mix registers base 0x30..0x9C step 4, then 0xA0,0xA4,0xB0,0xB4
     bank = channel < 3 ? 0 : 0x100; index = channel % 3
     the 0x40..0x4C total-level register of a CARRIER operator is skipped
     (carriers per algorithm from FM_CARRIERS, register slot order S1,S3,S2,S4
     mapped through FM_SLOT_OPERATOR = [0,2,1,3]); carrier level is volume and
     is reported as velocity, so a fade keeps the signature

DAC: h = mix(mix(mix(SEED, 0), 5), 0xDA)
     mix each ordered 0x2A sample byte from the opening block

PSG: h = mix(mix(SEED, 1), channel)
     mix frequency low byte, then high byte

PCM: h = mix(mix(SEED, 3), channel)
     mix start, loop-start low/high, and frequency-delta low/high
```

The note stream v2 (audio recognition) uses the same DAC seed but mixes only the
first 16 samples of the sound, counted from the first one that leaves the rest
level, so its signature does not depend on the frame boundary. See
[Audio recognition](AUDIO_RECOGNITION.md).

The channel mask returned by `ayther_chan_bit(chip, channel)` assigns FM to
bits 0–5, PSG to 6–9, and PCM to 10–17. `kAytherAllChannels` is `0x3FFFF`;
bits 18 and above are rejected.

## Instrument identity

Instrument identity excludes note, channel, pan, and effective volume.

- FM uses namespace byte `0xF1`, the full patch, feedback/algorithm, and
  AMS/FMS. It masks pan from `B4` and omits total-level registers for carrier
  operators selected by
  `FM_CARRIERS = [0x8,0x8,0x8,0x8,0xA,0xE,0xE,0xF]`.
- PSG tone channels share namespace identity `mix(mix(SEED,1),0xF0)`; the
  noise channel additionally mixes its noise-mode nibble.
- DAC instrument identity equals the event signature because attack PCM bytes
  identify the sample.
- PCM uses namespace `0xF2` plus start and loop-start addresses, excluding
  channel and frequency delta.

Velocity and MIDI pitch are derived presentation data, not identity. Their
derivations live in `audio_event.rs`; changing them may alter playback but
must not alter an identity key.

## Screen-plane signature

Each observed non-empty cell contributes:

```text
x  = cell_hash
x ^= column     * 0x9E3779B97F4A7C15
x ^= row        * 0xC2B2AE3D27D4EB4F
x ^= (plane+1)  * 0x165667B19E3779F9
x ^= x >> 33
x *= 0xFF51AFD7ED558CCD
x ^= x >> 29
sig_plane[plane] += x  # wrapping, commutative sum
```

Observation uses `column = screen_x >> 3` and `row = screen_y >> 3`, providing
sub-cell phase invariance. Signatures remain separate per plane. Recognition
requires exact signature and declared-cell count for every selected plane;
entry hysteresis is two frames and exit is immediate. Presence gates are the
alternative mechanism and open at 60 percent matching hashes per layer.

## Spatial field units

| Field | Unit and coordinate space |
|---|---|
| Picture `cells` | Unsigned 8-pixel screen cells, top-left origin |
| Panorama `cells` | Signed 8-pixel level-space cells; origin is the minimum observed coordinate |
| Set `tiles` | Signed cell offsets relative to the set anchor |
| Pose `rel` | Signed screen pixels relative to pose origin |
| Pose `dims` | Pixel dimensions for each member |
| `flips` | Bit 0 H flip, bit 1 V flip, per member at capture; the flip relative to member 0 is part of pose identity |
| `slots` | `u16` mask; slot values must be below 16 |
| `ref` / `refs` | Average capture-time RGB in 0–255; layered form prefixes palette line 0–3 |

## Accepted replacement asset contracts

These formats are presentation contracts rather than identity inputs, but pack
tooling must agree with the Engine about them:

| Asset | Contract |
|---|---|
| Image | PNG with alpha; alpha defines the HD cutout; decoded to RGBA |
| Audio | WAV, OGG/Vorbis, or FLAC; converted once per asset to interleaved S16LE stereo at 44.1 kHz |
| SoundFont | Flat SF2 in the pack; SF3 and SFZ are normalized to SF2 before packaging |
| Video | `.ivf` containing VP9 all-keyframes only; VP8 is not accepted |

Media decoders still require independent decoded-size and processing limits.
Format acceptance does not establish that the pack author owns the content.

## Obtaining identities without AYTHER Lab

Community tooling can obtain the same identities through the public Engine/core
boundary:

1. For sprites, read the parsed-sprite region (`AYTHER_REGION_PARSED_SPRITES`
   and `AYTHER_REGION_PARSED_SPRITE_COUNT`; legacy memory IDs `0x10B`/`0x10C`)
   plus VRAM and call `ayther_sprite_hasher_process_sprites`. Occurrences
   return hash, animation group, palette, flips, and slot. With a stock core,
   `ayther_sprite_hasher_process_vram(..., AYTHER_SAT_AUTODETECT)` searches SAT
   candidates aligned to `0x200`, requires at least three link hops and three
   on-screen sprites, scores `on_screen * 1000 + min(hops, 999)`, and chooses
   the lowest base on a tie.
2. For plane tiles, implement the plane-tile definition above over VRAM and VDP
   registers, or validate candidates through `ayther_tile_sub_lookup`.
3. For audio, feed the audio-write region (`AYTHER_REGION_AUDIO_WRITES` and
   `AYTHER_REGION_AUDIO_WRITE_COUNT`; legacy `0x109`/`0x10A`) into
   `ayther_audio_event_process_frame`, then inspect closed and active events.
4. For palette variants, call `ayther_palette_signature` over CRAM (legacy
   `0x100`) and preserve the 30-frame stability latch.
5. For stable asset names, use `ayther_asset_id` or
   `ayther_asset_id_bytes` rather than inventing another normalization.

VDP registers, VSRAM, Z80 RAM, and the per-line regions are available only from
an AYTHER-aware provider (the pinned fork or `tessera_native`); a stock core
offers only what the standard libretro surface provides. Region IDs,
capabilities, and versioning are specified in
[Emulator extension ABI](EMULATOR_EXTENSION_ABI.md).

Pack-building, signing, conformance fixtures, and authoring UI belong to
separate SDK or product artifacts. Their absence from this repository does not
make the identity contract proprietary.

## Known-answer tests

`core/src/identity_kat.rs` exposes pure implementations and hand-recorded
expected values; `tests/unit/identity_contract_kat_test.cpp` recomputes the C
and FNV vectors independently. The synthetic VRAM pattern is
`vram[i] = (i * 37 + 11) & 0xFF`; 37 is coprime with 256, so adjacent swapped
bytes differ and the fixture detects a missing or extra `^ 1`. The synthetic
CRAM word `i` is `(i * 29 + 5) & 0x1FF`, and the synthetic FM register bank is
`reg[i] = (i * 53 + 7) & 0xFF`.

Published anchors include:

| Identity | Expected value |
|---|---:|
| Sprite, tile 0, 1×1 | `0x41573b4753eaaeb4` |
| Sprite, tile 3, 4×4 | `0xadba9fc9e8c721a7` |
| Pose of the two sprite anchors above, no flips or uniform flips | `0x43f1af85db6d39d0` |
| Same pose, flips `0\|1` (equal to `2\|3`) | `0x39375f8df926189e` |
| Palette variant, line 0, slots 1–15 | `0x327269cf7f752943` |
| Palette variant, line 2, slots 1 and 4 | `0xe602f24f070befbc` |
| Plane tile, pattern 1, palette 0 | `0x98d36be2cd04adb9` |
| Screen-plane term of that tile at column 3, row 5, plane 1 | `0x4baccc35b93adb02` |
| FM event over the synthetic register bank, channel 0 (algorithm 3, carrier total levels skipped) | `0x6a775e4ae7728677` |
| FM event over the synthetic register bank, channel 4 | `0xa1448c411d572053` |
| FM instrument over the synthetic register bank, channel 0 | `0x2dcd729ba7e4081a` |
| PSG tone signature `mix(SEED, [1, 0, 0x0E, 0x00])` | `0x917b96983089543c` |
| DAC signature `mix(SEED, [0, 5, 0xDA, 0x10, 0xF0])` | `0x9fafa7e158f9353a` |
| PCM signature `mix(SEED, [3, 2, 0x10, 0x23, 0x01, 0x00, 0x04])` | `0x5975df5f33250ed2` |

The KAT suite also checks equivalence with the production `SpriteHasher`,
palette sensitivity differences, zero-fill behavior, the exact FNV prime in
decimal, and an independently written plane-tile calculation.

## Reimplementation hazards

The following mistakes compile and run but produce incompatible packs:

1. using the canonical FNV offset basis;
2. applying word-swap correction to sprites or omitting it from plane tiles;
3. applying H/V flips while decoding identity graphics;
4. sorting `pose_key` members or failing to sort `anim_group_id` members;
5. hashing absolute instead of relative member flips into `pose_key`, or
   appending flip bytes for a pose whose flips are uniform, absent, or
   single-member;
6. treating relative-flip agreement as a hard filter instead of a preference,
   or discarding positionally repeated mirror arrangements of a multi-member
   pose with flips;
7. including FM carrier total level in instrument identity or in the FM event
   signature;
8. including audio-write cycle in an event signature;
9. combining screen signatures across planes.

An independent implementation should run the published KATs before consuming
real content. ROM-based comparison is useful integration evidence but cannot
replace redistribution-safe synthetic vectors.

## Identity contract version 2

Packs declaring `[identity] contract = 2` use the v2 identities (`core/src/identity_v2.rs`) while v1 packs keep their frozen v1 rules unchanged:

- **Sprite identity v2 (`sprite_pattern_hash_v2` / `ayther_sprite_pattern_hash_v2`):**
  - Expands the `w × h` (`1..=4` tiles) 4-bpp column-major sprite into 4-bit pixel nibbles under all four `(h_flip, v_flip)` orientations.
  - Selects the lexicographically minimum `(w * 8) × (h * 8)` nibble array across the four orientations so the hash is flip-invariant.
  - Hashes `[w, h, canonical_pixels...]` with `xxh3_64` (seed 0), distinguishing different `(w, h)` dimensions (e.g. `2×2` vs `4×1`) even with identical tile bytes.
  - Member flips are stored and compared separately per member.
- **Plane cell content v2 (`plane_cell_content_hash_v2` / `ayther_plane_cell_content_hash_v2`):**
  - FNV-1a-64 (`AY_FNV_SEED`, `AY_FNV_PRIME`) over the 32 pattern bytes (with `offset ^ 1` bus word-swap when read from VRAM), **without** mixing the palette line.
  - Palette and flip bits are compared separately per member.
- **Transparency and near-transparency:**
  - A pattern is transparent (`ayther_is_pattern_transparent`) iff all 32 bytes (all 64 nibbles) are `0`; its v2 content hash is `0x171bb79dc8e18503`.
  - A sprite is transparent (`ayther_is_sprite_transparent`) iff all its tiles are transparent.
  - A plane cell with pattern index `0` is treated as transparent regardless of pattern bytes.
  - A member with `1..=4` non-zero 4-bit pixels (`ayther_count_opaque_pixels`, `ayther_is_nearly_transparent`) is flagged as nearly transparent at bake time.
- **Quorum arithmetic (`ayther_quorum_required`, `ayther_quorum_met`):**
  - `required = max(ceil(threshold_pct * visible_significant / 100), min(4, visible_significant))`, clamped to `visible_significant` (`0` when `visible_significant == 0`).

- **Frame diagnosis (`AytherSession::diagnose_recognition_v2`, `include/ayther/engine/recognition_diag.hpp`):**
  - Runs only when called (RF-1.6): it repeats the v2 Drawing recognition of the current frame without touching the recognition state, so the same frame and catalog give the same result (RF-1.5).
  - The catalog is the loaded pack's v2 Drawings, or the `PackPlaneSet` list passed in (an authoring tool's Drawings with their `members_v2`).
  - Returns a `RecognitionFrameDiag`: the near-matches (at most 50, with `total_candidates`, sorted by matched members) with each member's state, and `losses`, the candidates that lost by rank or tie-break with the winner and the `RecognitionTieCriterion` (RF-1.4).

### v2 matching rules

The rules below apply to every element of a contract 2 pack. Contract 1 packs keep the frozen v1 matcher.

- **Members.**
  - A member is *transparent* when every pixel uses color index 0, whatever the palette holds. A plane cell that points at pattern 0 is also transparent.
  - A member is *significant* when it is not transparent. Every size and match count uses only significant members.
  - A member is *visible* when at least one of its pixels falls in the active display area and the hardware does not hide it (Window over plane A, sprite masking, or per-line sprite drop). A partly visible member is compared whole, because its full content is in VRAM. A member is excused only when it is not visible at all.
- **Exact rule.** Every visible significant member matches, and there is at least one. Transparent members are always excused.
- **What a member must match.**
  - Drawing cells: the v2 content hash, the palette line, and both flip bits, at the exact relative position.
  - Pose sprites: the v2 sprite hash (with its dimensions) and the flip bits that correspond to the orientation being tested, at the exact relative offset. Poses never require the palette and are tried in all four mirror orientations.
- **Partial matching (quorum).**
  - It is opt-in per element (`quorum`, `quorum_pct` from 50 to 100, default 90) and only adds: an element is recognized if it meets the exact rule *or* the quorum rule. At 100 % it behaves as the exact rule.
  - `required = ceil(quorum_pct × visible_significant / 100)`, and at least `min(4, significant)` members must match. A member occupied by another element counts as not matched and stays in the denominator.
  - Every matched member must still be at its exact relative position.
- **Palette-free Drawings (`palette_free`).** Other palettes are accepted, but the change must be uniform: each palette of the capture maps to a single palette on screen. A cell that breaks that mapping does not count as matched.
- **Mirror (`mirror`).** A Drawing is tried horizontally mirrored only when the author allows it. Mirrored members swap their column and their horizontal flip bit.
- **Resolution.**
  - Ranks resolve from highest to lowest. A partial match of a higher rank beats a complete match of a lower rank.
  - Inside a rank, among candidates sharing at least one member, the winner is chosen by, in order: complete before partial; more matched significant members; larger area (Drawing cells, or the pixels of the Pose rectangle); lower element id.
  - Members claimed by a winner are no longer available. Candidates that used them are evaluated again with what remains.
  - A recognized element is replaced over its whole area. Cells it does not match, which no element claims and which show other content, keep their original content (R-7).
- **Near-matches (R-16).** A near-match is a candidate that is not recognized but has at least one matched significant member, anchored on that member. A frame lists at most 50, with the total, without repeating element and position, sorted by matched members.

### Member states

`RecognitionMemberStatus` (`include/ayther/engine/recognition_diag.hpp`) gives the state of each member in a diagnosis. The first four states exist in v1 and v2; the rest are v2 only.

| State | Value | Meaning | Counts as |
| --- | ---: | --- | --- |
| `Matched` | 0 | Content, palette and flips agree at the expected position | matched |
| `DifferentContent` | 1 | The cell or sprite at the expected position has another content hash, or a deformed (scrolled) cell is not at the expected screen position | not matched |
| `Occupied` | 2 | The member's cell or sprite was claimed by an element that won before; the diagnosis names it and its rank | not matched, stays in the denominator |
| `NotVisible` | 3 | No pixel of the member is visible: off screen, under the Window, masked or dropped. The diagnosis gives the reason | excused |
| `DifferentPalette` | 4 | Same content and flips, but another palette line (or one that breaks the uniform mapping of a palette-free Drawing) | not matched |
| `DifferentFlip` | 5 | Same content, but other flip bits (the palette is not checked once the flips differ) | not matched |
| `ExcusedTransparent` | 6 | The member is transparent and the screen shows nothing there | excused |
| `TransparentWithScreenContent` | 7 | The member is transparent but the screen shows other content there. It does not prevent recognition; that content is kept under R-7 | excused |

The tie-break criterion reported for a loss (`RecognitionTieCriterion`) is `Rank`, `CompleteBeforePartial`, `MoreMatched`, `LargerArea` or `LowerId`, in the order above. `Placement` marks the same element found at two overlapping places.

### Published v2 KAT vectors

| Vector | Expected 64-bit hash |
|---|---:|
| Sprite v2, tile 3, `2×2` | `0xec420f9af1a98a34` |
| Sprite v2, tile 3, `4×1` | `0xc550711da73b07ad` |
| Plane cell content v2, pattern 1 (palette-independent) | `0xfcbde66ba12224e3` |
| Transparent cell content v2 (32 zero bytes) | `0x171bb79dc8e18503` |
