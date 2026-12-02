# VU coverage and idle scheduling — 2026-11-11

Two separate experiments, with the previous 720p/native VU0+VU1/sparse/IOP
single-scan/decode-reuse/quiet-DMA settings retained. Tests isolate real input.

## IOP idle cache

`TC3_IOP_IDLE_CACHE=1` caches only a decision that no thread is ready, together
with the actual earliest delayed-thread wake. It does not cache the caller's
temporary deadline. Every mutating public kernel entry point invalidates it;
running-thread completion, deletion, cleanup and reset do too. Pending DMA,
callbacks and timer deadlines remain checked by the outer IOP loop as before.
Runnable priorities, cycle budgets and guest instruction execution are unchanged.

`TC3_IOP_VERIFY=1` checks each cached result against the thread states and original
wake scan. First run: 37,748,736 cached decisions matched through boot and demo.
Separate `tools/test_iop_idle.bat` passes cache off/on: caller-deadline changes,
exact wake boundary, external wake and delay release, create/start while idle,
delete delayed thread, and reset. Build uses the current IOP library.

First A/B fixed VIF1200..1500: 11.144s off vs 10.394s on (~7.2% throughput).
A further cache-on control with the extended VU code disabled was 10.204s.
These are workload submission rates, not display FPS.

## VU extraction gap

`TC3_VU_INTERPRETED_PROFILE` is diagnostic only: census by unit/PC/instruction and
whether a native function exists or a MAC/status guard prevents it. It also saves
local code-memory snapshots on generation changes under ignored `logs/vu_misses/`.
Do not time with this flag. No captures or generated code may be committed.

The census recorded 250,836,859 VU1 pairs without a compiled match. Hot instructions
occurred verbatim in the supplied ELF. The original extractor required a DMA tag
immediately before MPG; the game also stores standalone MPG headers after two
NOP words, at the end of an aligned quadword. Runtime snapshots confirm these
missing uploads. This is a coverage gap, not a new arithmetic implementation.

The expanded scan preserves the original 46 registrations and adds 73 unique
candidates (119 total, 13,413 pairs, 13,406 compiled). Runtime
`TC3_VU1_EXTENDED=1` enables the additional registrations; unset/0 retains the
original 46. Exact complete-piece bytes and decoded scheduling shapes must match
before any native entry is used. MAC/status restrictions and interpreter fallback
remain. Nothing is compiled from the diagnostic snapshots: generation still reads
the player's ELF only. The recognition pattern may admit unexecuted candidates;
they are not claimed tested merely because generation succeeded.

`vu1_extended_verify.*`: 774,144 real VU1 calls matched queued reference registers,
data, cycle counts and GIF packets, with new programs 47/49/68/100/106 confirmed
registered and used. This is agreement with the reference model, not proof of
complete PS2 hardware accuracy. No VU0 or arithmetic change in this experiment.

Build: `logs/build_vu1_extended.log`. Backups:
`logs/before-iop-idle-cache`, `logs/before-vu1-extended`,
`logs/before-vu-interpreted-profile`.

First coverage A/B with idle caching on: 10.204s / 29.400 submissions/s with the
original 46 registrations vs 8.402s / 35.705 with extended coverage (~21.4%).
The original 46 code arrays were independently checked byte-for-byte and in order
against the old extractor. Combined old-settings repeat (both new flags off):
10.941s / 27.421. Final combined repeat is `perf_vu_iop_final_repeat.*`, PID9212
at launch. Build `build_vu_iop_final.log`; deadline/wakeup tests passed again
against the rebuilt IOP library. Both flags now enabled in the 720p launcher;
unset/0 opts out individually. No shader or drawing-state changes.

Post-change external sample `profile_vu_extended.*` (later scene, approximate):
main p31 native VU1 ~19.9%, VIF processing9.0%, XGKICK progress4.3%, nativeVU0
4.3%, runLoop2.4%. The formerly hot IOP scan and upper interpreter no longer
appear among the leading entries. Next large target is native VU1 dependency/
pipeline bookkeeping, followed by VIF unpack work; packet-thread changes remain
unjustified. Do not interpret these scene-dependent samples as exact costs or
claim a 60fps result from submission throughput.

Final repeat: 8.434s / 35.572 submissions/s, agreeing with 8.402s. Combined controls
11.144/10.941s vs candidates8.402/8.434s imply ~31.2% more throughput. The final
window remains open. User visual comparison requested; not yet confirmed.

## Further primary-source reading

- [God of War CPU patch](https://github.com/Vnnc1/gow-native-pc/blob/main/engine/patches/04-cpu-backports-from-waffle.patch):
  deadline-driven quiet EE checkpoints, VIF/worker overhead and pooled transfer
  storage are promising later measurements. Do not import wholesale: runtime
  revisions and rendering workloads differ.
- [God of War engine notes](https://github.com/Vnnc1/gow-native-pc/blob/main/engine/README.md):
  collecting missing native VU entries is a useful coverage technique; our local
  census independently exposed missed upload headers.
- [ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp): describes
  native SIMD VU code with dependency timing worked out during translation.
  Static dependency scheduling remains a larger architectural target for TC3.
  Its reported game status/performance is not a benchmark for this machine.
- [Fukami VU generator](https://github.com/danisandoval/fukami/blob/main/tools/vu-aot/vu_aot_gen.py):
  runtime entry/composition coverage complements ELF extraction. The earlier
  TC3 clean-operand trial remains reverted because it did not measurably help.

All browsing was read-only; no new source download or external write.

User visually confirmed the faster combined build looks unchanged apart from speed,
including character shapes, animation and camera movement (after relaunch).
