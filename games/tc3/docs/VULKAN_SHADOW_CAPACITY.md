# Shadow command capacity — 2026-11-10

Root cause measured in logs/live_shadow_capacity_probe.*:
- Pending shadow commands survived GsFrameBuilder::finish whenever no later draw sampled a new shadow snapshot.
- During the demo, pending count grew by2263 per frame:12422,14685,16948,19211,21474.
- At~92.8s the next snapshot tried to merge23471 current primitives with23609 pending shadow primitives, exceeding the30840-primitive/8MiB budget.
- This was cross-frame CPU history accumulation, not evidence that the current frame needs a larger allocation.

Fix in src/rhi/gs_frame_packet.cpp:
- finish flushes trailing pendingShadow to the retained GPU shadow surface with textureOutputOffset=UINT32_MAX (no atlas export), before emitting main passes.
- Main draws sample immutable earlier atlas snapshots, so flushing later shadow writes does not change those snapshots. Shadow pixels persist on GPU for a later frame to sample.
- Do not register the no-export sentinel as a generated texture offset.
- Existing primitive/upload/atlas/slot limits remain unchanged; no new GPU wait, readback, or game-thread retry.
- Removed per-frame diagnostic carry logging; detailed counts remain in the exceptional budget error.

Tests:
- New40-frame regression failed before fix ('shadow commands carried across frame boundary'). It passes after:1000 unsampled updates each frame, bounded per-frame packets, final sample sees the latest pixel plus another pixel last written in frame0.
- Separate snapshot-order test verifies a main draw samples an earlier shadow snapshot even when a later shadow update is flushed in the same frame; next frame sees that later update.
- Existing120-frame lifecycle/Busy/source-poison/atlas-epoch/budget/diagnostic-bank checks pass.
- All six captured scene RGBA outputs match previous reference hashes exactly.
- Offline tests synchronization validation0. logs/test_shadow_boundary_final_session.txt, logs/test_shadow_boundary_adapter.txt. Repro tools/build_gs_connected_test.bat then gs_runtime_session_test.exe out/vulkan_test; tools/test_gs_backend_adapter.ps1.

Live retest: logs/live_shadow_boundary.out.log/.err.log. PID13036 at launch (recheck). Build logs/build_shadow_boundary_game.log, exe42727424 bytes /2026-11-10 19:34:15 local. Standard16:left,17:cross,25:start script. No trace/RAM dump/model probe flags. Sustained run passed: responsive at199.89s, game vsync3051, >=2700 Vulkan presentations, no backend disable. Preview left open. User visual question pending; this confirms execution/presentation, not every shadow pixel.
Known separate issues: player-head fade, low game rate, field output and injected renderpass validation warnings. No downloads/commits/publishing.
