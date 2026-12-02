# IOP scheduler scan experiment — 2026-11-11

TC3_IOP_SINGLE_SCAN=1 combines waking delayed threads, selecting priority/id-minimum ready thread,
and collecting earliest future delayed wake into one traversal. beginNextReady optional nextWake out
parameter feeds idle runCycles path; no second nextWakeCycle traversal when no thread ready.
Unset/0 retains original two scans +idle wake scan. No scheduling quantum/timing/priority changes.
TC3_IOP_VERIFY=1 compares chosen thread and earliest wake against full scans before marking Running;
logs/iop_scan_verify.* exceeded29million decisions matched with no mismatch. Only exercised states tested.
Source backup logs/before-iop-scan; build build_iop_scan.log. Baselineperf_iop_baseline.out.log matched
VIF1400..1700:23.028s/13.028 submissions/s. Candidate underway perf_iop_candidate.*. Both720p/nativeVU/
sparseVU enabled. Verificationoff for timing. No speedup claim before candidate finishes.

Verification final logged36,700,160 decisions matched, no mismatch. Valid original timed demo paths:
perf_iop_baseline23.028s/13.028 vsperf_iop_candidate21.276s/14.101 (+8.2%). Relative-scene recheck
22.054 vs20.362s supports same~8.3%. Later invalidmenu runs excluded. IOPsingle enabled720p launcher.

Final fresh isolated IOP A/B withdecode1both, fixed1200..1500/state4/pictures226/gif248:
original20.521s vs single19.009s (+7.95%throughput). logs/perf_iop_isolated_original.*,
perf_iop_decode_final.*. Both keptflags in720p launcher, runtime defaults retain opt-out baseline.
Latestprofile logs/profile_iop_decode_final_named.txt recorded AFTERtimedsection. Preview2560 leftopen.
