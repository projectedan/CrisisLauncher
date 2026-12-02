# Streaming GS upload experiment

2026-11-10. The offscreen renderer now sends frame packets through retained GPU resources instead of
prefetching the whole capture's commands/atlas into the GPU. The live game executable is unchanged.

## Transport and ownership

TC3_VK_STREAMING=1 implies persistent/connected mode. `src/rhi/vulkan/gs_stream_test.inl` remaps each
frame's visible main/shadow primitives and tile lists into a packet. Main/atlas/shadow surfaces persist.
GPU input buffers are overwritten at frame boundaries, with compute-read/write-to-copy-write barriers
protecting earlier reads and copy-write-to-compute-read/write barriers protecting the next frame.

Three upload slots each contain a permanently mapped32MiB staging buffer, command buffer and fence.
`trySubmit` polls the next slot with vkGetFenceStatus. A pending fence returns Busy immediately, before
changing command state, staging bytes, atlas residency or the submission serial. A retired slot is reset,
filled and submitted with its own fence. Capacity failures also occur before changing those slot states.
The caller must preserve an unaccepted frame and retry/reschedule; it must not skip its GS side effects.

No GPU allocation, mapping, pipeline creation or blocking wait occurs inside trySubmit. Vulkan driver/API
cost can still vary; this is not a hard real-time guarantee. The offline harness retries Busy with a thread
yield to run faster than real frame pacing. That retry loop is diagnostic code, not a game-thread design.
Only final image/timestamp collection waits. No intermediate framebuffer or texture readback is used.

Fixed transport budgets per session:8MiB primitive storage,1MiB tile offsets,2MiB indices,64MiB atlas,
plus the retained initial/output surfaces and three32MiB host upload slots. An oversize frame/atlas is
rejected explicitly. Texture eviction, format/general alias support and resource growth are not implemented.

## First-use texture uploads

Atlas slots are immutable snapshots. Ordinary texels upload only when a frame first references them.
Later references reuse resident bytes; newly decoded texture versions occupy distinct atlas slots. Slots
written by GPU shadow passes are never initialized with CPU texture data. Residency is committed only
after vkQueueSubmit succeeds. Benchmark repetitions retain ordinary atlas residency while resetting
capture surfaces on their first update, as in the previous offscreen comparison.

In the three demo frames, atlas traffic is2129920,32768,0bytes. Workload traffic is roughly4.42–4.52MB
per frame. Movie frames0/1/2/3 upload0/2097152/0/2097152texture bytes; changed movie images arrive in
their own frame rather than being prefetched into the first upload.

## Reproduce and validation

From the project root, with the existing local Vulkan SDK:

```powershell
cmd /d /c tools\build_gs_connected_test.bat
& tools\test_streaming_gs.ps1
```

The script checks three demo frames, title, movie1 and movie3 with software reference enabled/disabled.
All six final RGBA images are byte-identical to the persistent replay, and reference on/off output is exact.
Demo0/1/2 retain8/4/11 differing pixels against the software renderer,max2levels,alpha exact. Title/movies
match exactly. All12 normal streaming runs report zero synchronization validation errors.

TC3_VK_STREAM_STRESS=1 adds a diagnostic timeline semaphore gate to the first submission. The harness
fills all three slots while GPU work remains gated, observes Busy, signals the timeline from the host and
continues. This verifies recovery and slot reuse without changing any image bytes; zero validation errors.
Only this stress gate requires/enables the optional timeline semaphore feature. Ordinary transport uses
fences and retains the earlier Vulkan1.3/synchronization2 feature requirements.

TC3_VK_STREAM_UPLOAD_LIMIT=64 temporarily reduces the accepted staging payload for a negative test.
The first frame is rejected with accepted=0 before submission. The physical slot budget remains32MiB.
Do not set either diagnostic switch in a live run.

## Measurements and limits

Latest independent demo2 sequence, RTX3080,16 repetitions:

| Frame | GPU raster | CPU packet packing | CPU upload/submit | Atlas bytes |
| --- | --- | --- | --- | --- |
| 0 | 0.536ms | 3.57ms | 0.791ms | 2129920 |
| 1 | 0.547ms | 3.11ms | 0.649ms | 32768 |
| 2 | 0.532ms | 3.12ms | 0.655ms | 0 |

Source preparation and tile building remain separate: warm source11–12ms plus tile building~1.8ms.
Packing is currently an extra copy/remap from the diagnostic aggregate; it must not be hidden from total
CPU cost. Submission time averages accepted calls over repetitions, not Busy retries or all cold setup.
The forced-gate run accepted12 submissions and returned Busy; maximum observed Busy-call latency6.7us.
These are offline measurements, not game FPS, presentation pacing or a scheduling guarantee.

The test still builds CPU capture packets before feeding the transport. It establishes frame-local GPU
uploads and bounded in-flight ownership, not yet a public long-lived runtime session/API. Next move the
frame builder to emit packets directly into reusable CPU storage, expose submit/retire to the runtime,
and reschedule on Busy without an in-game polling loop. Compare those packets against these hashes
before enabling Vulkan presentation. Preserve the software and persistent-reference modes.


Direct packet/API follow-up: see [VULKAN_RUNTIME_SESSION.md](VULKAN_RUNTIME_SESSION.md).
