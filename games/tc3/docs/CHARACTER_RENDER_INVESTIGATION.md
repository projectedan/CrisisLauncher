# Missing character investigation — 2026-11-10

Scope: player running toward rock at demo start, and enemies after camera emerges. User reports all missing in software and Vulkan.

Evidence:
- Live native GS journals27..49s: roughly23k–27k environment triangles per sampled frame. Ordinary textures in the earlier corrected capture decode as terrain/water/foliage/effects/HUD, no recognizable character maps.
- Diagnostic offline no-depth/no-alpha/flat-geometry replays do not reveal character silhouettes in the selected initial scene. These are offline-only tool flags; live render settings unchanged.
- DMA4096-tag cap probe did not trigger during observed demo. This remains diagnostic, not a cap increase.
- Timed30s RAM snapshot: actor objects in category7 are active, have valid model pointers, and rendered flag+238 is1. Main callback16FDC0 ->172D70 enumerates active draw callbacks; actor draw131550 invokes1313A0 (prepare) and12FE30 (draw). Five actor records at1A0C8C0/960/CBE0/CC80/CD20.
- Preparation1313A0 ->1C9040 builds20 bone matrices and uses four VSQI instructions per matrix to store VF1..4 through VI5. Generated code incorrectly stored VF5 using VI1..4 into low EE RAM. VU0 data dump was entirely zero. Model transform1C70D0 is called thousands of times, so that path is active, not absent.

Fix:
- Change ONLY translateVU_VSQI in vendored recompiler. FS(inst.rd) is vector source; IT(inst.rt&15) is integer address. Map VU0 data0x11004000 +((VI&255)<<4). Increment VI modulo65536, except VI0. Keep masked lane store.
- Rebuilt recompiler and regenerated config/tc3.toml. Hash comparison found exactly one generated file changed: FUN_001c9040_0x1c9040.cpp. Unchanged timestamps restored to avoid unnecessary rebuilds. Build log build_vsqi_game.log.
- tools/test_vsqi_codegen.py extracts the four actual generated stores into a standalone test. Source/address and256-qword/16-bit wrap pass: logs/test_vsqi_codegen.txt. Generated C++/exe reside in logs, are game-derived, and must never be committed.

Live retest: logs/live_vsqi_fix.out.log/.err.log, PID21540 at launch (recheck). Vulkan enabled; normal16:left,17:cross,25:start script. TC3_GS_TRACE_AT=27 captures12 worker event journals at2s intervals; TC3_VU_DUMP=30 + TC3_MODEL_RAM=1 snapshots VU memories and32MiB RAM once. Dumps are diagnostic and can stall once; no normal per-frame GPU readback. Old journals/RAM/VU0 before fix saved in logs/before-vsqi-traces. User visual confirmation still pending at document creation.

Diagnostic sources: tools/gs_backend_adapter_compare.cpp (TC3_GS_DIAGNOSTIC, TC3_GS_DUMP_TEXTURES), tools/analyze_character_events.py, src/gs/gs_validation_backend.cpp (optional raw-journal dump), src/game/tc3_overrides.cpp (optional RAM/model-transform probes). Ghidra C under ghidra/decomp/character_*.c is analysis only; decompiler sometimes omits alternate control paths, so verify against generated disassembly/original opcodes.


Post-fix measurements:
- First corrected live run stopped at29s because previously absent character shadows now use GS triangle strips on framebuffer210. Exact state: type4/count3, untextured, zmask1, TEST200717, stride2.
- Before-fix journal1: only five shadow sprites. Corrected journal1: five shadow sprites plus2,210 shadow triangles, and new model texture bases8648..9566 (absent before). Do not equate differing-time triangle totals with identical frame comparison.
- Permit the existing triangle shader on the shadow surface, preserving guards on stride, texture use and depth state. Synthetic --shadow-triangle renders then samples a triangle and compares final CPU reference; pass, validation0 (logs/test_character_shadow_triangle.txt).
- Six prior captured scenes unchanged byte-for-byte (logs/test_character_regression.txt).
- Latest preview logs/live_character_fixed.* PID9648 at launch. VSQI fix + shadow triangle support, Vulkan; timed RAM/VU snapshot at30s. Recheck process and request user visual confirmation before claiming characters fixed.

Post-fix30s snapshot: VU0 data977 nonzero bytes versus0 before; all1024 floats finite. First matrix has finite rotation/translation and homogeneous1. Latest run responsive beyond1680 Vulkan presentations; user visual response pending.


User visual result: characters ARE visible and look correct so far. Player-head camera transition lacks expected fade-out; separate follow-up. Missing character root cause is confirmed fixed.
Latest run subsequently stopped after at least1920 presentations with frame shadow primitive budget exceeded. Diagnose main/pending-shadow counts and unconsumed per-frame shadow history before increasing capacities. No preview remains open. Preserve fixed VSQI; leave field presentation unchanged pending deliberate comparison.
