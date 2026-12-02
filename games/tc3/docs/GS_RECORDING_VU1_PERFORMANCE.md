# Packet recording attribution and VU1 prototype — 2026-11-11

Fresh external sampler with module snapshots and tools/profile_exports.py (nearest PE export names,
heuristic for non-exported code) identifies main-thread external samples primarily ntdll!ZwWriteFile,
not mutex/GPU waits. Prior stack scan falsely attributed many to ValidationBackend::record. Do NOT
claim that11% was packet copying/contention. Main20244 profile_packet_modules.*327samples WriteFile;
profile_packet_named.txt10.5%outsideviarecord, sourceSIF detailedDMA stream hadmanycerr insertions.

TC3_SIF_DMA_QUIET=1 skips only detailed sceSifSetDma CALL/DESC trace anddiagnosticdescriptor reads;
functionalDMA unchanged.0/unsetoldtrace. Sourcebackupbefore-sif-dma-quiet, build_sif_dma_quiet.log.
Samebuild720p/nativeVU0+VU1/sparse/IOP/decode, isolateddemo226/gif248/fixed1200..1500:
perf_dma_trace_baseline12.698s/23.626 vsperf_dma_trace_quiet11.006s/27.258 (~15.4%throughput gain).
Singlepair sofar. No GS journalrepresentation/threadingchange made; needsquietfreshprofile next.

Continuedprimaryreading (onlineonly, no new download):
https://github.com/danisandoval/fukami/blob/main/tools/vu-aot/vu_aot_gen.py
https://github.com/nathanialf/ico-pc/blob/main/port/render/rd_submit_thread.c
Fukami clean-lane analysis idea relevant, buttheir clamp rule differs; TC3 mustprove normal-or-zero,
notmerely finite. ICO separatelymeasures submit/present and protectsframe-slotownership. Neither
justifies removing TC3 waits or changing ordering withoutmeasurement.

TC3_VU1_ENTRY_PROFILE diagnostic core logs counts/ns/pairs perfunctionpointer+entryPC in
vu1_entry_profile.txt. Measuredprogram31 hottestentries1b8/168, setup0/50 muchcheaper. Nativecode
p31 reusedthroughotherentrypoints; cannotassumeallregistersclean atarbitraryfunctionentry.

New own conservative analysis in locallyadapted vu1_codegen: specializeonlyprogram31 entries168/1b8;
unknowninitialVF/ACC exceptarchitecturalVF0, exactCFG includingseparatebranch/E delays, intersections
atjoins. Loads/rawbitconversions/unknownoperations invalidateproofs; MOVE/MR32 propagatepre-pair facts;
upper/loweroverlap respectsdecoder suppression. FusedMADD/MSUB outputs deliberatelyunknown: helper
canreturnrawfloat atboundary, soFukamiproofnotimported wholesale. Only explicitlysantitized arithmetic,
minmax/ITOF/ABS results establish normal-or-zero. Alltiming,arithmetic,resultnormalizationunchanged.
14inputoperandchecks omitted across49 reachablecontexts; generatedoriginalvariant remainscontrol.
TC3_VU1_CLEAN=1 selectsatguardedhotentries;0/unsetoriginal. Otherentriesuseoriginalfunction.
Generatorbackup logs/before-vu1-clean, sourcegeneratedlocally via generate_vu1.py, nevercommit.
Build_vu1_clean.log running; real fullreference verification/timingpending. Not enabledlauncher yet.

Realverification vu1_clean_verify.*1,159,168VU1calls0differences, optimisation-enabled marker present.
Additional test seam inVu1Compiled compares original vsoptimised compiledfunctions onprivateclones,
perturbsVF1..31/ACC/sparsedata, capturesXGKICK locally (neverpublishes), budgets1/2/3/7/31/128/512/4096.
256cases perhotentry =>512matched state/data/packets/cycles/readyarrays andpaircounts, logs/vu1_clean_edge.*.
Normalfunctionpointer choiceatstaticregistration; testwrapper usedonlyTC3_VU1_CLEAN_TEST, no percall
flag/test overhead inordinaryruns. Headerbackupbefore-vu1-clean. build_vu1_clean_direct.log.
Final timing: clean0/quiet1 10.888s vs clean1/quiet1 10.863s, only 0.23%.
No useful demonstrated gain. Reverted generator and compiled helper from backups,
regenerated original VU1 output. Experiment sources preserved only under ignored
logs/before-vu1-clean/experiment_* for research. No clean flag in final launcher.

Verbose DMA repeat control: perf_dma_trace_repeat 12.431s, agreeing with first
12.698s control. Quiet controls 11.006s and 10.888s. Means imply about 14.8%
more fixed-work throughput (12.5645 / 10.947 - 1). These are VIF submissions,
not measured display FPS. Launcher now sets TC3_SIF_DMA_QUIET=1; unset/0 restores
verbose diagnostics. No functional packet/state handling changed.

Fresh quiet profile: profile_quiet_clean.*, main thread21260, 2775 samples.
GS record attribution only0.6%; IOP beginNextReady9.2%, hot native VU1p31 9.1%,
VIF6.6%, upper interpreter4.7%, VU runLoop4.6%. Renderer worker mostly waiting
for work (84.9% outside via work; export mapping confirms alert wait). Sampling
is approximate and later-scene-dependent, but does not justify packet buffering
or threading work now. Preserve ordering and owned packet lifetimes.

Additional upstream reading: Fukami tests/gs_worker_tests.cpp (FIFO, producer
payload reuse, bounded outstanding bytes including executing work, failure wakeup)
provides useful future queue invariants. ICO port/render/rd_submit_thread.c
separates submission/presentation timing and frame-slot ownership. Neither was
copied/downloaded. See VU_FLOAT_ACCURACY_BACKLOG.md for independent RSQRT and
high-resolution crack hypotheses; no float or visual repair mixed into timing.
