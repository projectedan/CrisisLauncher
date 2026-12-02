# Reference build — tc3-reference-2026-11-12-r1

This is a reproducible **comparison baseline**, not a visually correct or
60fps-certified port. Movie playback work is explicitly outside this consolidation.

## One configuration and one frozen build

- Settings: `tools/reference_profile.json` (the only standard runtime profile).
- Launcher: `tools/run_vulkan_720p.bat`, delegating to `tools/run_reference.ps1`.
- Frozen executable, DLLs, shaders, map, source archive and SHA256 receipt:
  `out/reference/tc3-reference-2026-11-12-r1/`.
- Development builds still use `out/game`; they cannot overwrite the frozen copy.
- The launcher verifies the profile and every frozen runtime/shader file before
  starting. It refuses changed files or a second running reference instance.
- Old TC3/HCTP/VENDETTA/WOTM/PS2X environment switches and Vulkan diagnostic layer
  overrides are cleared in the child launch process, then the profile is applied.
  Nothing changes the user's permanent environment or other applications.

The snapshot is local only. Its executable contains game-derived code and must
never be committed, published or distributed. `out/` is ignored. The source
archive excludes `generated/`, game data, captures, logs and build outputs.

## Retained behaviour

| Area | Reference setting |
|---|---|
| Renderer | Live Vulkan; actual 1280x720 rasterisation |
| VU1 | Compiled catalogue including the additional verified upload patterns; original byte/shape guards and fallback |
| VU0 | Guarded native hot program; interpreter fallback |
| Scheduling | Sparse occupied-slot scans, single-pass IOP scan, idle cache, decode reuse |
| Latest CPU gains | VIF command specialisation and program31 readiness proofs |
| Logging | Verbose SIF DMA trace suppressed |
| Graphics queue | Original 16-job / 64MiB payload bounds; tested backpressure; 17 recycled buffers |
| Vulkan debug validation | Off in normal reference performance runs; offline validation tools retain their own validation settings |

The VU/VIF reference comparisons, synthetic cases and repeated fixed-work
measurements are recorded in the performance notes. Latest exact combined A/B
observed about 6% more throughput; this is not a displayed-FPS claim. The clean
movie baseline with these two switches off also exhibited the reported jumps.
Their presence in r1 does not constitute movie or overall visual signoff.

## Launch modes

All three modes use the **same frozen executable, shaders and rendering/performance
settings**. Only input automation and movie timing diagnostics differ.

```powershell
tools\run_vulkan_720p.bat
powershell -NoProfile -File tools\run_reference.ps1 -Mode Benchmark -Name reference_bench
powershell -NoProfile -File tools\run_reference.ps1 -Mode FullMovieCheck -Name reference_movie
```

- **Play**: real input, no scripted memory-card selection or movie skip.
- **Benchmark**: neutral external input, automated memory-card selection and
  deliberate intro skip at 225 decoded pictures to reach the same demo workload.
- **FullMovieCheck**: automated memory-card selection, neutral input, **no movie
  skip**, with per-chunk decoder timing logs. Playback faults remain expected.
- `-Inspect` checks hashes and prints resolved settings without launching.

Each launch writes `logs/<name>.session.json`, stdout and stderr. Benchmark
`tc3:bench-work` lines timestamp exact VIF1200..1500 boundaries and report main
thread CPU time/cycles. Confirm demo state4/pictures226/gifStarts248 before using
those rates. FullMovieCheck passes these counters during movies and must not be
mislabelled as the demo benchmark.

## Experimental cleanup

- Matrix operand cache and bulk seed reader removed from compiled source; preserved
  as source-only patches in `experiments/`. They are not reference features.
- Failed 64-job queue switch removed. Backpressure replaces the overflow workaround.
- Event-skipping and clean-operand trials remain reverted; phase hooks removed.
- Diagnostic/reference switches remain in the engine for developer comparisons,
  but inherited switches cannot alter the standard launcher.

## Known defects — deliberately not repaired here

1. Overall scene rendering is incomplete: crawling speckles, sky seams, player
   fade and later scene/HUD/viewfinder errors. Sniper HUD was one example only.
2. Movie playback visibly jumps. Clean decoding serves complete chunks at about
   the expected 30fps duration; the downstream cause remains unestablished.
3. Later content reached a `frame tile-index budget exceeded` failure after
   roughly 10 minutes. Queue backpressure does not fix this separate limit.
4. Intermittent startup execute faults have a top return address in the Vulkan
   loader. Cause unresolved; loaded overlays are not proven responsible.
5. Sustained 60 drawn FPS has not been demonstrated. Full gameplay input/audio
   functionality is also unfinished.

## Evidence and next step

Consolidation validation is recorded separately in the frozen snapshot's
`validation.json` and `logs/reference_r1_*`. It checks the build, environment
isolation, reference hashes, retained scheduler/queue tests and a matched-demo run.
It does not certify the known-broken movie or all visual output.

r1 passed the build, 50,000 VIF cases, IOP cache off/on tests, three queue wakeup
tests, six exact captured-output comparisons, and all three launcher mode checks.
Its live 720p Vulkan demo completed the fixed 300-submission workload in
8.1849573 seconds and closed normally. This is a smoke test, not an FPS result
or full-game endurance test. The final validation report was added after the
source archive was frozen; executable/profile/shader hashes are unchanged.

Current status: on hold. After consolidation, the user expressed dissatisfaction
with the rate of improvement and uncertainty about continuing. Reassessing the
overall approach takes precedence over the previously planned movie work if the
user chooses to return; see `HANDOVER.md`. No new architecture has been selected.
The reference remains available for comparisons. If development resumes, use the
intro, normal demo, later scenes and transitions as a regression playlist.

To create a future baseline, change the profile ID deliberately, build, validate,
then run `python -I tools/freeze_reference.py`. The freezer refuses to overwrite
an existing ID. Keep r1 available for rollback and comparisons.

