# Direct frame packets and runtime session API

2026-11-10. The capture frontend now emits frame-local packets directly and drives a public, long-lived
C++ session. The live game executable/window has not been rebuilt or switched to Vulkan.

## Public boundary

- src/rhi/gs_frame_packet.h/.cpp: GsFramePacket and GsFrameBuilder.
- src/rhi/gs_runtime_session.h: GsRuntimeConfig, GsRuntimeSession, receipts/completions and submission status.
- src/rhi/vulkan/gs_runtime_session.cpp: Vulkan-only implementation behind unique_ptr/Pimpl.
- src/rhi/vulkan/gs_vulkan_context.inl: shared device/pipeline initialization, also used by older tests.

The headers expose ordinary C++20 data; no Vulkan handles or CPU raster oracle are required by a producer.
Device, pipeline, descriptors, surfaces, immutable atlas, three staging/fence/command slots and six timestamp
queries belong to one session across submit/retire calls. Construction is cold setup. Destruction drains
GPU work at shutdown; neither belongs in a per-frame callback. The API is single-producer, not thread-safe.

The session remains offscreen compute: swapchain creation, native GS backend callbacks and presentation
are not wired. The capture adapter still performs CPU upload/CLUT bookkeeping and texture decoding. Tested
GS state/format/alias restrictions from the preceding comparisons still apply.

## Direct building

GsFrameBuilder accepts converted main primitives, shadow updates and shadow snapshot points. Main
primitives enter final frame-local storage exactly once. Stable local indices feed a two-pass count/prefix/
fill tile builder, preserving order inside each tile. Pending shadow updates enter only their next snapshot.
The builder remembers framebuffer/shadow state across frames and produces retained-surface dispatches.
No all-history primitive gathering, index remapping or second main-primitive copy is needed.

finish(out) requires an empty output packet and swaps CPU storage. After Accepted, the caller may clear
and recycle that packet immediately: its bytes have been copied into a session-owned staging slot. CPU
packet lifetime differs from GPU slot retirement. On Busy or rejection the caller must keep its packet
unchanged and retain all GS side effects for rescheduling. The builder enforces primitive/shadow and
1MiB offset/2MiB index budgets before publishing excessive packets.

## Submission and retirement

Call retire regularly with a fixed span (three completions suffice for the three slots), then trySubmit:

```cpp
std::array<GsRetiredFrame, 3> completions;
auto count = session.retire(completions);
// Consume count completions by serial/tag; completion order need not be serial order.
GsAcceptedFrame accepted;
switch (session.trySubmit(pending, atlas, frameTag, accepted)) {
case GsSubmitStatus::Accepted:
    pending.clear(); // CPU storage reusable now, even while the GPU is in flight.
    break;
case GsSubmitStatus::Busy:
    scheduleRetry(); // Keep pending. No game-thread spin, fence wait or dropped GS work.
    break;
case GsSubmitStatus::TooLarge:
case GsSubmitStatus::InvalidPacket:
    reportBackendError(); // Explicit policy required before live integration.
    break;
}
```

Retirement polls fences and reads only completed timestamp queries without WAIT. Slots remain owned until
retire reports them; trySubmit can therefore return Busy for a completed but unretired slot. Public methods
contain no waiting/retry loop. Vulkan device/driver calls are not hard real-time guarantees.

trySubmit validates capacities, dispatch/index ranges and texture bounds before touching command/fence,
staging or atlas-residency state. The accepted receipt remains unchanged on rejection. Immutable texture
ranges upload on first use; modified versions must use new atlas slots. Residency commits after successful
submission. Generated shadow entries stay GPU-only. Fixed budgets are the same as the streaming test;
64MiB atlas eviction/growth is not implemented. Surface buffers are checked against the device storage limit.
The first accepted packet, including its bootstrap surface upload, must fit the32MiB staging slot.

Optional diagnosticReadback on submission returns a serial ticket. readDiagnostic returns false without
waiting until that ticket has retired, and does not mutate its output on false. Only one diagnostic ticket
may be pending; it is consumed once. Normal submissions request no readback. The test driver performs
all yield/retry/final collection outside the session API. Only the diagnostic gate needs timeline support.

## Reproduce

```powershell
cmd /d /c tools\build_gs_connected_test.bat
& tools\test_runtime_session.ps1
```

TC3_VK_RUNTIME_SESSION=1 selects direct packets and the public API in the comparator. Older CPU,
connected, persistent and aggregate-streaming switches remain as independent controls. Native session
code does not read environment variables; the offline adapter maps diagnostic switches to config values.

Six cases (demo0/1/2,title,movie1/3) match the previous streaming RGBA byte for byte, also with the software
reference enabled/disabled. Demo reference differences remain8/4/11pixels,max2levels,alpha exact; title
and movies are exact. All12 normal runs have zero synchronization validation errors. Forced backpressure,
capacity rejection and first-use texture traffic checks also pass. Legacy frame0 and aggregate streaming
fallback retain their previous outputs.

The asset-independent gs_runtime_session_test.exe test submits/retires120 frames, cycling all slots and
six timestamp queries. It poisons packet AND texture source bytes immediately after Accepted, reuses CPU
packet storage, checks serial/tag identity with one-at-a-time retirement, and verifies the retained final
framebuffer. It forces Busy with a timeline gate, checks early/single-use diagnostic tickets, creates a
second independent session, rejects capacity/malformed packets before submission, and checks builder
capacity enforcement. All pass with zero validation errors. No game assets are required by this test.

## Measurements and next integration

Latest independent three-demo-frame sequence on RTX3080:

| Frame | CPU source preparation | Direct tile/finish | Accepted upload/submit | GPU raster |
| --- | --- | --- | --- | --- |
| 0 (cold) | 24.78ms | 0.667ms | 0.574ms | 0.530ms |
| 1 | 12.82ms | 0.579ms | 0.440ms | 0.527ms |
| 2 | 9.67ms | 0.618ms | 0.434ms | 0.517ms |

The separate roughly3ms aggregate-remap stage is bypassed entirely, not omitted from the sum. Direct
append work is included in source preparation; finish/tile work is separately timed. The capture benchmark
keeps immutable output packets for repetitions; the lifecycle test verifies actual accepted-packet recycling.
Atlas traffic remains2129920/32768/0bytes. These figures exclude game/VU execution, native scheduling,
presentation and cold device creation; they establish neither game FPS nor frame pacing.

Next: a native GS backend adapter that feeds converted draws/transfers to this builder/cache and owns
one session for the runtime lifetime. It must retain a pending packet and reschedule on Busy, define
capacity/invalid/device-error handling, and preserve capture ordering. Compare the adapter's headless
output to these hashes before attaching Vulkan presentation. General GS VRAM/alias/CLUT coherence and
bounded texture eviction remain separate work. No live per-frame readback, construction or shutdown wait.
