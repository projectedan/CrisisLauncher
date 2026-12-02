# Native Vulkan720p test — 2026-11-11

User explicitly requested actual1280x720 rendering, GPU cost acceptable. TC3_GS_720P=1 selects
1280x720 main raster surfaces and window. tools/run_vulkan_720p.bat launches opt-in nativeVU+Vulkan.
Unset leaves original resolution. Original GS addresses, packet bounds/tile bins and textures remain
native. Shader evaluates geometry/interpolation at HD pixel centres mapped into GS coordinates;
retained colour/depth are truly1280x720. Shadow remains128x128. Presentation does not select alternating
rows in HD mode; this does not change guest interlaced GS programming/game logic or add widescreen FOV.

Session config renderWidth/renderHeight independent of GS width/height. Initial native seed is uploaded
once within old staging budget; cold GPU dispatch expands all banks/shadow into physical surfaces.
No per-frame CPU pixel packing/readback/GPU wait. Push constants48bytes (all pipeline consumers rebuilt).
Diagnostic readback, bank offsets and presentation use physical resolution. Main memory grows~6.4x
vs640x224; geometry bin/index budgets remain unchanged. GPU support/storage-range checks retained.

Tests: native sixcapture exact test_native720_regression.txt; session lifecycle/shadow checks pass
in test_native720_session.txt. New --raster720 test verifies1280x720 readback, bank1 initial state and
triangle coverage differing on adjacent sub-native rows (1101 vs1100 coloured pixels), validation0:
test_raster720.txt. This establishes actual raster resolution rather than enlarged native pixels.

Build build_native720_final_game/tools.log. Backups logs/before-native720. Live21896/native720_live.*
check current state; visual comparison and performance measurement pending. Known crawling speckles,
sky seams, fade/other GS limitations remain. HD is a prototype, not full-game-validated.

Measured first live range1400..1700:24.918s/12.040 submissions/s vsnative24.789s/12.102. Single-run comparison, ~0.5% difference, no meaningful slowdown established; not presentation FPS.
