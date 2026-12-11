# Recognition performance benchmark (`recognition_bench`)

Status: **implemented** (spec 014, M-10).

`recognition_bench` replays a recorded `.arp` take headlessly (no window, no GPU presentation, no audio output) using the native Tessera provider and measures per-frame recognition time (`R-17`: from available frame observation through sprite and plane resolution, excluding emulation and presentation).

## Prerequisites

1. Build AYTHER Engine with the `windows-native` preset (or `windows-release-engine` for Release measurements):

```powershell
cmake --preset windows-native
cmake --build --preset windows-native --target recognition_bench
```

2. On Windows, the machine **must** be connected to AC power and set to the **Best performance** («Mejor rendimiento») power plan. `recognition_bench` rejects measurements taken on battery or under other power plans.

## Usage

```powershell
./build/windows-native/bin/recognition_bench.exe `
  --rom <path/to/rom.md> `
  --take <path/to/take.arp> `
  --pack <path/to/pack.ay> `
  --runs 5 `
  --out specs/014-AYTHER-image-recognition/evidence/perf/baseline.md
```

### Arguments

| Argument | Required | Default | Description |
| --- | --- | --- | --- |
| `--rom <path>` | Yes | — | Path to the Mega Drive ROM |
| `--take <path>` | Yes | — | Path to the recorded `.arp` take |
| `--pack <path>` | Yes | — | Path to the `.ay` HD pack |
| `--runs <n>` | No | `5` | Number of replay runs |
| `--out <path>` | No | stdout | Output Markdown report file |
| `-h`, `--help` | No | — | Print help and exit with code `0` |

## Output report

The generated Markdown report records:

- Hardware (CPU and RAM) and OS
- Active power plan
- Git commit, CMake preset, and Tessera lock reference
- Pack path and identity contract version
- Median `p95` across runs, plus per-run `p50`, `p95`, `p99`, and `max` in milliseconds
