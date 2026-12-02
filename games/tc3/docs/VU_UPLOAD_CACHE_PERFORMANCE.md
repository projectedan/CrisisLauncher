# VU upload/cache experiments — 2026-11-11

TC3_VU_MPG_DEDUP=1 compares exact uploaded bytes before VIF0/VIF1 MPG memcpy +generation increment.
Identical bytes preserve code generation/decode cache; changed/partial/truncated transfers retain original
bounds and copy/generation semantics. Optional TC3_VU_MPG_STATS logs counters, not enabled during timing.
Backup logs/before-mpg-dedup; build build_mpg_dedup.log. VU verification1,114,112calls0differences
with both units exercised, logs/mpg_dedup_verify.*. Reference run uses same memory generation; exact
memcmp is the rationale for no mutation on identical uploads, not blanket proof of all other DMA paths.

Early perf_mpg_baseline/candidate.* followed different menu path (external game inputs),INVALID.
Do NOT report their~60 submissions/s as demo speed. User confirmed playing another game could send
inputs. Test-only TC3_BENCH_DEMO=1 now drives memory-card/movie state and bypasses real controller/
keyboard input incl neutral sticks. Game hook tc3_bench_input.cpp; normal launcher leaves it unset.
Earlier framecount-only skip test ineffective; REMOVED, replaced with state helper. Backup originalpad
logs/before-bench-movie-skip; overrides logs/before-state-bench. Isolated build build_bench_isolated.log.
Helper repeats prompt buttons until scene changes and immediately releases on exit. Movie skip225.

measure_demo_scene_rate.py rejects non-state4; anchors100..400 VIF submissions after first stable
(pictures,gifStarts,state4) tuple, allowing startup/movie-frame count differences. Current isolated paths
both expectedpictures226/gif248/origin1080. This is work throughput, not presentation FPS.
Baseline perf_mpg_isolated_baseline.*:20.139s/14.897 submissions/s, IOPsingle+sparse/nativeVU+720p on.
Candidate underway. Earlier pre-isolation scene retry20.328s supports baseline but not primary evidence.

Final MPG dedup result: isolated baseline20.139s/14.897, candidate20.897s/14.356, no benefit.
REVERTED ps2_vif1_interpreter.cpp byte-for-byte from logs/before-mpg-dedup. No dedup launcher flag.
User confirmed playing another game and inputs likely reached preview; diagnostic pad helper now returns
synthetic digital+neutral analog state before ANY real input polling. Normal mode unchanged. Final
state helper repeats card actions until scene exits, releases immediately; skip movie225. Early
perf_mpg_scene_baseline.* stuck atprompt, INVALID. perf_mpg_scene_baseline_retry.* valid but notisolated;
only perf_mpg_isolated_* used for conclusion. Former movie-skip-only env code removed.

Next experiment TC3_VU_DECODE_REUSE=1: on code-generation invalidation compare raw lower/upper words
with cached pair, reuse only exact match in same memory/code pointer/size, fully decode changed pairs.
All global MAC/status summary and compiled-piece refresh still performed. No instruction/timing changes.
Reference run invalidates its whole decode cache before every checked call; fresh-decodes independently.
logs/decode_reuse_verify.*:1,245,184 calls0differences; unit counters VU0=444125,VU1=801059.
Backup logs/before-decode-reuse; build build_decode_reuse.log. Full-decode baseline0 afterisolatedinputs:
perf_decode_baseline.*19.403s/15.461 submissions/s relative scene1180-ish..1480-ish (origin1079).
Candidate underway perf_decode_candidate.*. No benefit claim until checked.

Decode repeatcandidate19.357s vsrepeatbaseline19.796s onrelative300VIF. Fixed1200..1500 (allpaths
pictures226/gif248) baseline19.4057/19.6581s, candidate19.0917/19.2678s =>~1.8%mean throughput gain.
Small gain, two pairs, not a statistical guarantee. Kept opt-in TC3_VU_DECODE_REUSE=1 in720p launcher.
Fresh IOP0 isolation check underway perf_iop_isolated_original.* to remove external-input concern.

Final fresh isolated IOP A/B withdecode1both, fixed1200..1500/state4/pictures226/gif248:
original20.521s vs single19.009s (+7.95%throughput). logs/perf_iop_isolated_original.*,
perf_iop_decode_final.*. Both keptflags in720p launcher, runtime defaults retain opt-out baseline.
Latestprofile logs/profile_iop_decode_final_named.txt recorded AFTERtimedsection. Preview2560 leftopen.
