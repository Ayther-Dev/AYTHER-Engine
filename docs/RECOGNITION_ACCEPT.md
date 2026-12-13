# Recognition acceptance runner (`recognition_accept`)

Status: **implemented** (spec 014, RF-19.3 to RF-19.6, DT-12).

`recognition_accept` checks, without a window, that a pack recognizes the
corpus elements of a take where its
[acceptance reference](ACCEPTANCE_REFERENCE.md) says they are visible, and
nowhere else. It lists every discrepancy with its kind, element and frames,
and exits with code `0` only when every discrepancy was accepted in the
reference with a reason.

## Build

```powershell
cmake --preset windows-native
cmake --build --preset windows-native --target recognition_accept
```

The tool runs Tessera, the provider of the corpus (R-21); the `windows-native`
preset builds the Engine with it.

`cmake --install` puts the tool in `bin/` and the synthetic sample (the F-14
references and `synthetic_observations.ayob`) in
`share/ayther/acceptance-sample/`, so a consumer such as the Lab can launch it
and test against the sample. The tool loads the Engine's shared dependencies
(such as `tomlplusplus-3.dll`): run it from a folder that has them, as the Lab
does by copying it next to its own executable.

## Local acceptance of the corpus

The ROM, the take and the project never leave the machine, so this check
runs locally and is mandatory before a v2 pack is published (R-22).

1. In the Lab, fix the corpus list and mark the intervals and the doubtful
   frames of the take. The Lab saves the reference as
   `<project>/acceptance/<take_id>.toml`.
2. Bake the v2 pack.
3. Run the acceptance:

```powershell
./build/windows-native/bin/recognition_accept.exe `
  --reference <project>/acceptance/<take_id>.toml `
  --rom <path/to/rom.md> `
  --take <project>/takes/<take>.arp `
  --pack <path/to/pack-v2.ay> `
  --v1-pack <path/to/pack-v1.ay> `
  --out specs/014-AYTHER-image-recognition/evidence/acceptance.md
```

4. Review each open discrepancy. Either fix the pack, or, when the owner
   confirms it (for example a frame in the middle of a DMA update), add it to
   `[[accepted]]` in the reference with its reason and run step 3 again. The
   acceptance passes when the runner exits with `0`.

`--v1-pack` adds criterion 2: elements the v2 pack recognizes in a frame
where the v1 pack does not, outside the reference intervals of the element.
They appear as `extra (new vs v1)`. Omit it to compare only with the
reference.

## Recorded observations

`--obs` reads a recorded observation (`.ayob`, see
[Recognition benchmark](RECOGNITION_BENCH.md)) instead of replaying a take,
and uses the element ids recorded with each frame. The CI runs the tool this
way on the synthetic sample. `--v1-obs` gives the v1 recognition for
criterion 2.

```powershell
./build/windows-native/bin/recognition_accept.exe `
  --reference tests/support/acceptance/f14_valid.toml `
  --obs build/windows-native/generated/synthetic_observations.ayob
```

## Arguments

| Argument | Required | Description |
| --- | --- | --- |
| `--reference <path>` | Yes | Acceptance reference, format 1 |
| `--obs <path>` | `--obs` or a take | Recorded observation with its recognition |
| `--rom <path>` | With a take | ROM to replay the take with Tessera |
| `--take <path>` | With a take | Recorded `.arp` take |
| `--pack <path>` | With a take | Pack to recognize with |
| `--trust-registry <path>` | No | Trust registry for signed packs |
| `--v1-obs <path>` | No | v1 recorded observation (with `--obs`) |
| `--v1-pack <path>` | No | v1 pack replayed on the same take |
| `--out <path>` | No | Report file; standard output by default |
| `-h`, `--help` | No | Print help and exit with code `0` |

## Exit codes

| Code | Meaning |
| --- | --- |
| `0` | No discrepancy left unaccepted |
| `1` | At least one open discrepancy |
| `2` | Usage error |
| `3` | Input error: unreadable or invalid reference, observation, ROM, take or pack |

## Comparison rules

| Discrepancy | When |
| --- | --- |
| `missing` | A corpus element is inside one of its intervals and is not recognized. A reference frame past the end of the take counts as not recognized. |
| `extra` | A corpus element is recognized outside its intervals. Elements outside the corpus list are not compared. |
| `extra (new vs v1)` | With `--v1-pack` or `--v1-obs`: any element v2 recognizes and v1 does not, outside the element's intervals. |

Doubtful frames are excluded from every comparison (R-20). An `[[accepted]]`
entry covers a discrepancy of its element and kind in its frame range
(RF-19.4). Consecutive frames with the same discrepancy are reported as one
range.

## Report

```text
# Recognition acceptance

take: ax-gameplay (Gameplay, stage 1)
frames compared: 40210
frames doubtful: 12

open discrepancies: 1
- missing 0x00000000000e0909 Explosion 09 @24701

accepted discrepancies: 0

result: FAIL
```

The report has no time or machine data, so two runs with the same take, pack
and reference give identical files (RF-19.5); the CI checks it on the
synthetic sample.
