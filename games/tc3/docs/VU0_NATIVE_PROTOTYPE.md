# First compiled VU0 prototype — 2026-11-11

User authorised proceeding after five-port comparison and explicitly approved downloading WotM GPL-3.0
VU0 generator/helper. third_party/vu0_codegen/UPSTREAM.md recordsURLs/originalSHA256/localchanges;
COPYING retained. No game data uploaded. Downloaded only those two files; original generator preserved.

Measured TC3 executeVU0Microprogram entry profile logs/vu0_entry_profile.txt: entry0 roughly95% of VU0
time (e.g4,159,117calls20.449s vs~0.75s otherentries). Profile opt-in TC3_VU0_PROFILE writes4096-byte
local code image at20s, never commit. Code at same PC can change; native implementation checks exact
code identity by generation/pointer-cached FNV1a over408-byte complete program range before everyuse.

First measured program:51pairs,52cycles, straightline matrix/vector work inclRSQRT. WotM's generator
had noRSQRT, so localadaptation adds VFdependencyreads,13cycleQpublication with DIflags, pendingflush.
Onlyentry0 generated. tools/generate_vu0.py reads localcapture logs/vu0_profile_code.bin; generated
include generated/vu0/tc3_vu0_hot.inc nevercommit. Not yet disc-only regeneration/release pipeline.

src/game/tc3_vu0_native.cpp adapts upstream exact SIMD arithmetic helpers; noFMAcontraction; resetVF0/
VI0 and preservefullstate. Runtimecallback opts inTC3_VU0_NATIVE=1. Unknowncode/otherentries/budget<52
returnfalse withoutmutation, originalinterpreter executes. Fixedstraightlineprogram mustfinishwithin
budget; no upstream run-to-completion policy for largerprograms imported. TOP/ITOP published asoriginal.
TC3_VU0_NATIVE_VERIFY=1 runs original queuedinterpreter independently, comparescompleteVU1State bytes
and4KiBdata; mismatchlogs anddisablesnative, publishesreference result. Nativefunction noGS/stores.

Actualverification: logs/vu0_native_verify.* exceeded1.5M matches; vu0_native_fuzz.*2,928,640realcalls
0differences. Firstfuzz2048perturbedregister/data inputs includingzero, signedzero,denormals,extreme
finite,Inf/NaNbits:0failures, lowbudget/codechange rejectwithoutmutation0failures. Finalbuild adds
exactbudget52 /reject51 checks and moveslargeoracle allocationoffstack; finalboundaryrerun pending.
The comparedstate includesVF/VI/ACC/Q/P/I/R,MAC/status/clip,PC/cycles,branch/halt flags,TOP/ITOP.
Scope isthisguardedprogram; no blanketclaim fullgamecorrect.

Build logs/build_vu0_final.log; runtimebackup logs/before-vu0-profile. CMake FPcontract flag nowcovers
both tc3_vu0_native.cpp and existingVU1native. Profile/timer/verificationoff duringperformance tests.
720p, nativeVU1/sparse/IOPsingle/decode reuseenabledboth. Isolatedbench scene pictures226/gif248.
Baseline perf_vu0_baseline.*:1200..1500VIF18.923s/15.854 submissions/s. Candidateperf_vu0_native.*
underway. No speedup/defaultlauncherclaim yet. Existingvisualdefectsremain; no rendererchange.

First measured candidate perf_vu0_native.*12.451s/24.094 submissions/s vsbaseline18.923s/15.854
atfixed1200..1500, samepictures226/gif248. +52%throughput,~34%less time for same work.
Follow-up finalboundary run vu0_native_boundary.*:2048perturbedinputs plusbudget51reject/52exact and
changedcodeguard0failures;3,096,576realcalls0differences atlastcheck. Largefuzzoracle allocatedoffstack.
Freshpost-timing profile_vu0_native_named.txt: nativeVU0function2.7%, VU1p31 14.1%, VIF8.8%,
IOP6.6%, outsideexe callerGSrecord11.3% (attributionheuristic, notprovenmutex/GPUwait).
Baseline repeat underway perf_vu0_baseline_repeat.* PID2496. Keepnativeopt-in pendingrepeat/visualcheck.

Repeat complete: baseline18.923/18.918s, native12.451/12.477s, fixed300VIF. Means18.9205 vs12.464s
=>~51.8%throughput gain /34.1%less time. Currentpreview18156/perf_vu0_native_repeat.* activeat87.259s
VIF2532, no backenddisable. User visual question pending for geometry/animation/camera, no shaderchange.

Endurance check: native repeat preview18156 activeat171.722s/VIF4532, beyond priorframebufferfault4165,
no backenddisable. Stilladvancing bynewVIF submissions; uservisualcomparison pending. Keepopen.

USER VISUAL CONFIRMATION: faster native-VU0 720p build looks the same apart from increased speed, including character shapes, animation and camera movement. Existing speckles/sky seams remain unresolved. Native VU0 improvement retained.
