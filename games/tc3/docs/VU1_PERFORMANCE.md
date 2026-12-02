# VU1 performance work — 2026-11-10 (in progress)

P2 freeze: user confirmed new actor callback entry allows scene to advance. Subsequent old interpreter run reached~370s then stopped on a DIFFERENT 'GS adapter framebuffer outside profile'; later layout still needs diagnosis. Do not claim entire demo loop stable.

External local sampler tools/sample_process.cpp attached to running game for8s. Main thread dominated by VU1 (execUpperFast17.2%, runLoop11.1%, calculatePairReadyCycle8.8%, execLower6.4%, markPairWrites4.9%, plus normalization/pipeline/cache work). Vulkan worker~4% samples in executable and far fewer CPU cycles than game thread. Stack caller attribution is heuristic; brief suspend sampling is diagnostic only, not normal game loop.

SIMD experiment for Add/Sub/Mul/Max/Min:300000 random actual-method comparisons bit-exact including aliases/masks/special floats. Matched VIF1Starts1400..1700 took36.455s scalar (8.229/s),36.999s SIMD (8.108/s): no useful gain. REVERTED source cleanly from logs/before-vu-simd/ps2_vu1_upper.cpp. Tests/sources/logs remain under logs/before-vu-simd, test_vu_simd.txt, perf_scalar.*, perf_simd.*. Do not re-enable based only on micro arithmetic intuition.

Native VU comparison:
- User explicitly approved downloading BigDaddyJRich/hctp-recomp tools/vu1_recomp.py. GPL-3.0, source/hash/local adaptation in third_party/vu1_codegen/UPSTREAM.md. No game data uploaded.
- Upstream source https://github.com/BigDaddyJRich/hctp-recomp/blob/main/tools/vu1_recomp.py. Compile-time VU registers/lanes/branches remove interpreter dispatch; runtime verifies byte/decode shapes. Disable upstream optional throughput variant: TC3 generates/registers CYCLE-EXACT variant only, preserving stall/ready/Q/clip/XGKICK timing. No floating-point accuracy shortcut.
- tools/generate_vu1.py identifies46 inline DMA/MPG packets in player's ELF,3759 pairs/3758 compiled (one FMAND fallback). Some candidates can be VU0 templates; only exact bytes/shapes present in VU1 can run; interpreter fallback remains.
- Generated derived file generated/vu1/tc3_vu1_compiled.cpp stays uncommitted. src/game/tc3_vu1_native.cpp includes it if present. Generated code can rebuild via python -I tools/generate_vu1.py then tools/build_game.bat.
- Runtime previously hard-disabled compiled mode. Now opt-in TC3_VU1_COMPILED=1; unset/0 remains interpreter for comparison. TC3_VU1_VERIFY=1 compares state, data, cycles and emitted GIF packets against queued reference. Initial verification run vu1_native_verify.* had compiled mode still disabled: its zero mismatches DO NOT verify AOT execution.
- ACTUAL opt-in verification running logs/vu1_native_verify_enabled.*, PID3296 at launch (check). Require [vu1compiled] running logs plus zero differences before native timing benchmark with VERIFY unset. No speed claim yet.


Native verification findings:
- Compiled mode really enabled in vu1_native_verify_enabled.*; first matched block23,71 pairs atVU0. Initial full comparison failed VF22 by1–2ULPs; cycles and VU data equal. Diagnostic logs/vu1_native_diff.* print component bit patterns. Those failed runs were stopped; native mode stays opt-in.
- Object disassembly found26 FMA instructions in interpreter upper.cpp,0 in compiled native object. GTA VCS docs/PS2RECOMP_PATCHES.md documents same clang AVX2 contraction issue and disables it. Preserve separate product/sum rounding in VU upper math; do not change native code to imitate fused arithmetic.
- CMake source options now disable contraction for VU upper.cpp and TC3 native source only. clang-cl requires /clang:-ffp-contract=off (bare -ffp-contract=off was ignored; caught via warning/disassembly). Rebuilt interpreter object now has0 FMA instructions. Other game/render sources unchanged.
- Fresh actual-native verification logs/vu1_native_no_fma_verify.*, PID7320 at launch; no success claim before checking results. Build logs/build_vu_no_fma_clangcl.log.

Reference reading (user requested browsing; only HCTP script downloaded with explicit approval):
https://github.com/gothamor/gta-vcs-recomp/blob/main/docs/PS2RECOMP_PATCHES.md
https://github.com/TheBozos/SoulCaliburIII_Recomp/blob/main/RECOMP_NOTES.md
https://github.com/KIexster/god-of-war-recomp
Promising next candidates AFTER native validation/timing: skip identical MPG uploads, incremental decoded-code invalidation, measured IOP scheduling batches. More invasive native geometry and render submission threading require separate ordering/fidelity tests; do not stack optimisations speculatively.


Verified native path after precision correction:
- logs/vu1_native_no_fma_verify.*:1,478,656 VU1 calls,0 differences. Logs explicitly show compiled71-pair block23 and57-pair block31 running. Comparison covers VF/VI/ACC/Q/clip/PC/cycles/VU memory/GIF packets. This covers the exercised demo path, not every candidate block or all game modes.
- Fixed-capacity source packets interrupted early timing runs (separate from native VU correctness). Worker now drains PacketBackend at12000 accumulated primitives into ordered GPU submissions, with presentFrame=false on intermediate pieces; final job submission presents once. No draws dropped, fixed allocation caps retained, worker-only Busy handling.
- Public session optional presentFrame flag defaults true; builder nearCapacity/PacketBackend NeedsDrain exposed. Source adapter comparison now exercises partial chunks. All six captures exact;40-frame shadow retention/snapshot-order and120-frame lifecycle tests pass (logs/test_worker_chunks.txt, test_worker_chunks_session.txt).
- Fresh precision-corrected interpreter timing logs/perf_chunk_interpreter.*, PID7588 at launch; native timing not run yet. Do not count earlier aborted perf_exact_interpreter.* as a valid baseline.


Completed A/B comparison (2026-11-11):
- Same build/script, VERIFY unset; matched VIF1Starts1400..1700 using tools/measure_demo_rate.py.
- logs/perf_stream_interpreter.out.log:36.335s,8.257 submissions/s.
- logs/perf_stream_native.out.log:24.789s,12.102 submissions/s.
- Native throughput +46.6%, time for same work -31.8%. These are workload submissions, not window FPS.
- Added4MiB raw-journal streaming jobs with current producer-thread display-state snapshot; partial jobs
  present=false, final host job presents. Existing memory caps retained, no producer GPU waits/readback.
  src/gs/gs_validation_backend.{h,cpp}, src/game/tc3_gs_backend.cpp. Backups logs/before-journal-stream.
- Native opt-in remains; visual confirmation pending. Later framebuffer layout failure remains separate.

    - USER CONFIRMED faster build looks mostly the same apart from speed, including characters/shadows/
      camera. Rebuilt tools logs/build_stream_tools.log; all six captures exact in test_stream_adapter.txt,
      retained-session/shadow tests pass with offline validationErrors=0 in test_stream_session.txt.
    - Preview subsequently stopped: perf_stream_native.err.log reports GS adapter framebuffer outside
      profile; final status239.410s,VIF1Starts4165. Window closed normally afterward. PID3952 historical,
      no running preview. This reproduces the previously known later-layout issue with native enabled;
      do not confuse it with a new VU mismatch or claim complete-loop stability. NEXT diagnose rejected
      FRAME base/profile at src/gs/gs_packet_backend.cpp:181, preserving this verified VU improvement.
