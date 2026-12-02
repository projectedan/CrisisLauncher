# VIF and VU scheduling experiments — 2026-11-11

Baseline retains item36's 720p Vulkan, expanded VU1 catalogue, native VU0,
decode reuse, sparse pipelines, IOP idle cache and quiet DMA logging. Tests use
isolated scripted input and matched VIF1200..1500 in demo226/state4/gif248.
Rates measure fixed work, not display FPS. No shader or drawing-state change.

## VIF command specialisation

`TC3_VIF_UNPACK_FAST=1` selects an independently written command-specialised
unpacker. Format and sign extension dispatch occur once per command; masked
selectors are expanded once, and cyclic destination addresses advance without
per-vector division. A contiguous unmasked V4-32 transfer can use one copy.

Only STMOD0/3, CL>=WL and supported formats qualify. Fill cycles, offset/
difference modes, unknown formats, truncated packets and overlapping source/
destination storage keep the existing path. TC3's reference preserves ZW on V2
and W on V3, unlike the documented V2 behaviour in the upstream example; this
experiment preserves TC3's existing results, not an unverified accuracy change.

`TC3_VIF_UNPACK_VERIFY` restores the original memory and runs the unchanged
scalar loop after the candidate, comparing the entire 16KiB VU data region.
Diagnostic buffers allocate only in verify mode. Live run `vif_unpack_verify.*`:
31,588,352 commands matched. `tools/test_vif_unpack.bat` uses the unchanged
generic loop extracted from the runtime as an oracle: 50,000 random/boundary
cases matched, including wrap, sign, masks, cycle gaps, alignments and old lanes.
Unsupported guards reject without mutation. No game data needed for these tests.

Same-build first A/B: 8.388s off vs8.209s on (~2.2% throughput). Further pair,
with VU readiness proof on: 8.250s off vs8.054s on (~2.4%). Modest retained gain.
Backup `logs/before-vif-specialized`, build `build_vif_specialized.log`.

## VU readiness proofs

`TC3_VU1_READY_PROOF=1` selects a specialised copy of program31 at entries168/1b8.
Other entry points use the original function. The generator tracks conservative
upper bounds on VF/VI/ACC readiness delay through the exact control-flow graph,
including separate branch and E delay contexts. Every root starts unknown.
Successful reads prove a lane ready; writes replace its bound with the recorded
latency; advancing a pair reduces finite bounds by one. Unbounded values never
decay. Joins take the maximum. Generic helpers forget all facts. Only checks
proved redundant disappear; all write marks, cycle increments, budget/stop
checks, scalar/resource waits, arithmetic and commit operations remain.

49 reachable contexts, 77 vector/ACC readiness tests removed (VI removals are
additional). Selection is at startup, not a flag check per ordinary call.
`TC3_VU1_READY_PROOF_TEST` adds a diagnostic wrapper comparing private baseline
and candidate clones. 512 cases matched with perturbed VF/ACC/data, arbitrary
entry-ready cycles and budgets1/2/3/7/31/128/512/4096. It compares state, data,
captured packets, pair/cycle counts and VF/VI/ACC ready arrays. Packets stay local.

`vu1_ready_proof_verify.*`: 1,077,248 real VU1 calls matched queued reference
registers, data, cycles and packets. Interpreter agreement is not proof of PS2
hardware accuracy. First timing with VIF on: 8.350s original vs8.054s proof (~3.7%).
Backup `logs/before-vu1-ready-proof`, build `build_vu1_ready_proof.log`.

## Event-driven waits (reverted experiment)

`TC3_VU_EVENT_SKIP=1` lets the fast model's advanceTo/flush paths skip empty
cycles while XGKICK is inactive. Every pending pipeline event is still committed
at its exact cycle; an active XGKICK retains cycle-by-cycle transfer/copy ordering.
The queued reference never uses this shortcut. `TC3_VU_EVENT_TEST` exercises
private synthetic timelines against advanceOneCycle, including stores, flags,
FDIV and register writes, partial targets and final flush. Timing/verification
results were not established. The first synthetic fixture incorrectly left
register write queues populated in fast mode, where the committer intentionally
does not service them: the fixture could never finish flushing. A corrected
fixture then exited before completing. No reliable real-VU1 verification or
performance comparison was obtained. The 405,504 reference calls in the first
log were VU0, not VU1, and must NOT be counted as validation of this change.

Restored core byte-for-byte from `logs/before-vu-event-skip`; no event-skip flag
or test implementation remains in the runtime/launcher. Experiment source is
preserved only in ignored logs. If revisiting, build a standalone event harness
outside the live game's verification/callback path first. This failure does not
establish that the event-coalescing idea itself is incorrect.

## Other primary-source avenues

- [God of War CPU patch](https://github.com/Vnnc1/gow-native-pc/blob/main/engine/patches/04-cpu-backports-from-waffle.patch):
  command-specialised unpack loops inspired this comparison. Its native scalar
  commit and packet handoff changes require different preconditions from TC3's
  cycle-paced packet copies. No code was downloaded or copied.
- [Shadow of the Colossus progress](https://github.com/volstants/recomp-ShadowOfTheColossus-pc/blob/main/Docs/PROGRESS.md):
  a separate VIF/VU worker can overlap EE work, with synchronization on shared
  registers/memory. Candidate for a bounded ownership/ordering prototype later;
  their immediate-DMA timing tradeoff is not automatically suitable here. Their
  foreground GPU findings also warn against trusting background-only results.
- [Killzone findings](https://github.com/drakolordx7/KillzoneRecomp/blob/master/docs/findings.md):
  repeated code-state searches can exceed compilation cost; profile lookup and
  allocation before changing it. A pipeline timeline can distinguish CPU work,
  handoff waits and pacing. Their frame-clock fixes are not evidence TC3 has the
  same bug. Do not count dropped/doubled presents or guest ticks as 60 drawn FPS.
- [War of the Monsters](https://github.com/yanm1103/War_of_the_Monsters_recomp):
  replacing hardware-facing work at a game-engine boundary can remove entire
  VU/VIF/GS processing layers, but requires game-specific geometry/lighting/
  state reconstruction and comparison. A substantially larger route than these
  runtime optimisations, not a drop-in renderer swap.

All source inspection read-only. No new downloads, pushes or commits.

## Exact measurements and phase census — 2026-11-12

The benchmark now timestamps the actual VIF-start boundaries1200/1500 instead
of interpolating one-second status logs. It prints one `tc3:bench-work` line;
normal play does not query clocks or print benchmark output. The rate tool
prefers this marker and falls back to interpolation for older logs. Windows
thread CPU time/cycles have also been added at these two boundaries for later
runs to distinguish scheduling/background-load effects.

Exact both-off controls:8.6716685s and8.4886670s (`exact_vif_ready_control1`,
`control2b`; read precise values from logs before recalculating). Both-on:
8.0989460s and8.0599960s (`exact_vif_ready_candidate1/2`, likewise use logs).
Rounded measured means imply approximately6.2% more throughput. The intervening
`control2` crashed during the movie and is excluded. Launcher retains both
changes. No visual confirmation of item37 yet: user reported the window closed.

Temporary labelled sampling, `phase_profile_live.map` + `phase_sample.*`:
main thread16536,2627 samples: VU1 excluding GS45.5%, VIF excluding VU8.6%,
GS packet handling12.8%, VU0includingnative10.5%, EE/other22.5%.
This is a later-scene wall-sampling census, not exact CPU milliseconds per frame.
Thread-local nested scopes label external library samples without guessed stack
attribution. All runtime phase hooks were removed afterward and original files
restored from `before-phase-profile`; prototype source/header retained there.
The sampler's optional fifth argument accepts the phase-slot RVA for future
diagnostics. Ordinary four-argument use remains supported.

The two relevant minidumps (`8276` and earlier`20048`) show execute access faults
with the top return address in the Vulkan loader. Deeper words suggest native
presentation setup but are candidate stack words, not an unwound call stack.
RTSS is loaded despite disabled implicit Vulkan layers; no causal attribution
has been established. `tools/inspect_minidump.py` reads these local diagnostics.
The earlier corrected event-test process also exited here before its test
completed; this does not validate the event experiment or explain the loader fault.

Separately, final preview`15520` reached about214s/VIF9194, then the next movie
transition caused `bounded validation queue full`. This is an orderly backend
failure, distinct from the loader access fault. User confirmed closed/frozen.
`TC3_GS_QUEUE_BURST=1` is now being tested with64 job slots instead of16, the
same64MiB queued-payload cap and the same17 recycled-buffer limit. All events
remain ordered. Mode setup durations and queue-full occupancy are now logged.
First setup samples190.7ms and149.8ms illustrate why adjacent cold rebuilds can
exceed the16-job burst budget. No claim of fixed stability until full transition.

An immutable matrix-operand cache prototype was generated for program31 VF1..4,
proved unwritten on all reachable paths and without generic helpers. It is
opt-in `TC3_VU1_CONST_CACHE`, remains OFF in normal/endurance runs, and has not
yet been verified or timed. Do not enable in the launcher without a comparison.
