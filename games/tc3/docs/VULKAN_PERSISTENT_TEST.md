# Persistent offscreen GS replay

2026-11-10. This extends the connected source comparison. The live game executable remains unchanged.

## What is retained

`TC3_VK_PERSISTENT=1` enables connected mode and retains both observed display framebuffers (pages0/70),
their per-bank depth state, texture atlas, and shadow surface through the capture's frame boundaries.
Each frame renders only its own primitives. Framebuffer runs preserve capture order, including draws into
the next display buffer before the swap. Main and shadow pixel lanes load previous GPU output on later
updates, rather than CPU initial state. Only the first update seeds a surface from capture memory.

Shadow passes apply only commands added since the preceding snapshot. Their resulting colour is copied
by the shader into distinct texture-atlas slots for the corresponding sampling points. They no longer
rerender the full shadow prefix for every snapshot.

One device/pipeline/descriptor set and six storage buffers serve the sequence. Each frame gets a separate
command buffer and ordered VkSubmitInfo; submissions are queued together without CPU waits between
frames. The offline tool waits once at the end and reads back only the requested final framebuffer.
Synchronization validation is enabled. Benchmark repetitions deliberately reset each surface on its first
update so repeated sequences start from identical capture data.

## Texture cache

The CPU source retains decoded textures across capture frames. Cache keys include sampling fields,
TEXA, exact palette identity, and conservative revisions of the 8KiB VRAM pages the texture can touch.
Host/local transfer destinations, direct VRAM writes and resets invalidate overlapping dependencies.
Page coverage includes unaligned block spill and VRAM wrap. CLUT contents are interned exactly when
load/reset records occur, rather than copying/comparing 1KiB on every draw. CPU decoding of GPU-generated
shadow slots is skipped with the software reference disabled.

This source-specific experiment still excludes generalized GS framebuffer/texture/depth address aliasing,
GPU-generated CLUTs and arbitrary render-texture dependencies. Per-bank depth retention is not proof of
shared depth/colour alias coherence. Only observed captures/states have been validated.

## Build and compare

Use the existing SDK/layer environment from VULKAN_GS_STATE_TEST.md:

```powershell
cmd /d /c tools\build_gs_connected_test.bat
& tools\test_persistent_gs.ps1
```

The test uses ignored local captures in logs/. It checks demo0/1/2, title, movie1/3 against the software
reference, then disables software rasterization and reference decode and compares raw RGBA hashes.
Where prior connected output exists, it also requires exact agreement with the previous history replay.
All six cases pass; demo differences remain8/4/11 pixels,max2levels,alpha exact. Title and movies match
exactly. All12 normal runs report zero synchronization validation errors. Legacy frame0 also retains its
previous8/max2/alpha0 result.

For cache verification, set TC3_VK_PERSISTENT=1, TC3_VK_SKIP_ORACLE=1 and TC3_VK_VERIFY_CACHE=1,
then run the comparator. It fresh-decodes every ordinary texture lookup and compares it to its cached
atlas bytes. Three demo frames passed81,280 lookups; movie3 passed2 lookups. This slow verification mode
is excluded from performance figures. Its GPU RGBA output also matches the normal independent run.

## Measured RTX 3080 results

From logs/vk_persistent_nocpu_demo2.txt, all three frames rendered sequentially with both buffers retained:

| Frame | CPU texture decodes | Source preparation | Tile/workload building | GPU raster |
| --- | --- | --- | --- | --- |
| 0 (cold) | 89 | 27.08ms | 4.54ms | 0.510ms |
| 1 | 2 | 12.07ms | 1.87ms | 0.541ms |
| 2 | 0 | 11.41ms | 1.85ms | 0.538ms |

Warm source+tile preparation is about13–14ms. These isolated offscreen measurements exclude game/VU
execution, presentation and cold Vulkan setup; they establish neither game FPS nor frame pacing.
Texture decode is0.135ms in frame1 and0 in frame2, versus roughly12ms per cold frame in the earlier path.
The cached movie texture is decoded again when its host upload changes, while an unchanged movie frame
reuses it. No per-frame GPU readback, fence wait, allocation or pipeline creation occurs inside the sequence.

## Remaining before live integration

The entire capture workload and immutable atlas snapshots are prepared before submission. New textures
from later capture frames are therefore prefetched into the one initial atlas upload. The sequence keeps
resources across GPU submissions, but it is not yet a reusable live submit API across separate tool calls.
It needs bounded persistent capacities, dirty-range uploads as frames arrive, retirement/eviction and
submission slots that cannot overwrite in-flight data. Offscreen final waits and benchmark repetition
must remain outside the live game loop. Preserve both the software and history-replay comparison modes.


Frame-local GPU upload/slot follow-up: see [VULKAN_STREAMING_TEST.md](VULKAN_STREAMING_TEST.md).
