# VU occupied-slot pipeline experiment — 2026-11-11

Fresh profile main-thread commitReadyPipelinesScan7.9%; this path includes queued VU0, not onlyVU1.
Candidate TC3_VU_SPARSE=1 records valid VF/VI/ACC slots and commits only occupied slots, ascending
original slot order. Flags/store occupied masks already existed; queued path now uses them too.
Ready cycles, queue allocation, flag/register semantics and limits unchanged. Full original scan retained
when unset/0; verifier forces reference copy to full scan. Mask tracking remains in both for A/B.
TC3_VU1_VERIFY=1 +TC3_VU_VERIFY_ALL=1 also compares VU0, whose queued model was not previously checked.

Build logs/build_vu_sparse_final.log; source backups logs/before-vu-sparse. Verification
logs/vu_sparse_verify.*:1,945,600 calls0 differences; per-unit logs confirm VU0 andVU1 both exercised.
Comparison VF/VI/ACC/Q/clip/PC/cycles/VU memory/GIF packets. Only exercised path covered.
Verification stopped normally; never use its throughput as benchmark.

Same-build720p scripted A/B, verifierunset, matchedVIF1400..1700 via measure_demo_rate.py:
perf_sparse_baseline.out.log24.063s/12.467 submissions/s. Candidate perf_sparse_candidate.* in progress.
Do not claim benefit/default-enable until timing finishes. NativecompiledVU1 remains enabled both.
No shader change this step. Keep user720p request; performance priority; speckles/sky seams unresolved.

First candidate22.736s/13.195 submissions/s vsbaseline24.063s/12.467 (+5.8% throughput).
Baseline repeat24.054s/12.472 confirms baseline consistency. Candidate repeat underway, preview left
with sparse1 and verifieroff. Launcher run_vulkan_720p.bat now enables sparse1; unset/0 rollback.
Profile_sparse_named.txt shows scan4.7% vsprior7.9%, different demo moment so illustrative only.

Final repeat: candidate23.059s/13.010 submissions/s. Two baseline mean24.0585s, two candidate
mean22.8975s =>~5.1% throughput gain (~4.8% less time). Preview PID2596/perf_sparse_candidate_repeat.*
left running720p, verifieroff, sparse1. No backend disable at timing completion. No visual defect fix
claimed; original scan remains opt-out, all-unit verification1.9456M calls0differences.
