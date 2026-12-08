# Engineering roadmap

**Status:** directional, not a release promise

**Last reviewed:** 2026-12-07

This roadmap orders the remaining work toward a stable `0.1.0` by dependency and
risk. It has no dates. What already exists is described in
[Project status](PROJECT_STATUS.md); what changed is in the
[changelog](../CHANGELOG.md).

## 1. Close the engineering release blockers

- Add an automated ABI symbol and layout baseline that compares each build with
  the previous release (blocker 4).
- Run the real-emulator oracles in CI against the locked Genesis Plus GX fork
  core, as the cross-pack test already does, so they stop skipping (blocker 2).
- Complete the security review of decoder limits, scripting lifetimes, FFI
  ownership, dynamic core loading, and fuzz coverage (blocker 7).

Exit criterion: blockers 2, 4, and 7 in [Project status](PROJECT_STATUS.md#release-blockers)
are closed with linked evidence.

## 2. Complete the native provider surface

- Decide, per option, whether `patch_path`, `core_options`, and `rom_path` get
  native equivalents or stay libretro-only, and document the result in
  [Tessera native provider](TESSERA_NATIVE.md). The `audio_observer` and
  `render_observer` callbacks already work with both providers.
- Keep observation equivalence with the reference core enforced through
  `tools/parity_bench check` as Tessera evolves, bumping the lock only with the
  code that needs it.
- Decide whether the regular release packages carry the provider and whether a
  Linux provider is in scope.

Exit criterion: every `Config` option has a documented native behavior, and the
native package follows the same release controls as the regular packages.

## 3. Close the audio replacement gaps

The defects are listed in [Known defects](PROJECT_STATUS.md#known-defects) and
[What playback applies](AUDIO_CONTINUITY_FORMAT.md#what-playback-applies). In
order:

- Make every authored setting reach playback the same way: apply the legacy
  `gain` when an entry has no `gain_linear`, bake the category AYTHER Lab
  previews, and look up gate, loop, fade, gain, and bus with the Sequence's own
  signature.
- Check conditions before a Sequence silences its notes, on every path, and
  reject an unreadable condition.
- Apply bus volume and mute while mixing, use one list of bus names in the
  format, the bake, and the player, and sort the game's own notes by the
  Sequence they belong to.
- Measure resume and rewind, then save and restore the HD audio state with
  every savestate and rewind point.
- Implement or mark as reserved each continuity field playback ignores, drive
  pack SoundFonts from the live detector, and make the catalogue export a round
  trip.
- Share one implementation of window opening and closing, one
  `audio_events.toml` reader, and the installed anchoring rules between the
  player, the replay, and AYTHER Lab.

Exit criterion: a pack sounds the same in AYTHER Lab and in AYTHER Runtime, and
tests cover gain, conditions, bus controls, and resume for packs.

## 4. Close the external blockers

- Exercise the public-header allowlist and pack trust through the shipping
  first-party hosts (blockers 1 and 5).
- Provision operational signing keys and rehearse rotation, revocation, and the
  [rollback procedure](RELEASE_ROLLBACK.md).
- Retire the [single-maintainer exception](GOVERNANCE_EXCEPTIONS.md) when a
  second eligible reviewer exists.

## 5. Declare supported scope

- Turn the [support matrix](SUPPORT_MATRIX.md) into a support commitment:
  platforms, compilers, GPU drivers, emulator cores, and pack schema.
- Publish deprecation and security-support windows.
- Verify documentation examples against released artifacts.

Only after these steps should the project consider a stable release. New
systems or presentation features must not bypass the security, legal,
compatibility, and reproducibility gates above.
