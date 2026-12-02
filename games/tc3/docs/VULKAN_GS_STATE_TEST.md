# Full-target GS state comparison

2026-11-09. Offscreen validation of the captured demo HUD and remaining observed GS states. The live game
still uses the software GS; these tools do not install a runtime backend.

## Design

`src/rhi/gs_state_test.h` exposes plain data, with all Vulkan implementation/HLSL in `src/rhi/vulkan/`.
The earlier graphics-pipeline experiment remains available as a comparison.

The new experiment uses a portable compute pass. CPU preparation bins primitives into 8x8 tiles, retaining
capture order. Each GPU lane owns one output pixel and evaluates its tile's ordered primitive list. Colour
and integer depth remain local to that lane, so destination-alpha reads, alpha-failure write masks and GS
integer blending require no cross-thread atomics or per-draw GPU waits. One dispatch renders a target.

Covered by the saved captures:

- Triangles, HUD/letterbox/clear sprites and points; captured scissor and XY offsets.
- Texture functions, vertex shade, point/bilinear filtering and fixed/homogeneous texture coordinates.
- Repeat, clamp and region clamp. Region repeat is implemented but not exercised by these captures.
- All alpha tests and KEEP/FB_ONLY/ZB_ONLY/RGB_ONLY failure rules; destination-alpha test, FBA and framebuffer masks.
- GS integer blend equation, including destination-alpha, additive and fixed-factor blends. No hardware
  normalized-blend rounding bias is introduced by this pass. PABE/fog are implemented but not used in the tested captures.
- Captured depth tests/write masks, RGBA32/RGB24 targets and multiple depth surfaces (the movie uses two).

Unsupported or not generalized yet: lines, dithering, scanmask, colour-wrap mode, framebuffer/depth address
aliasing across formats, regions outside a decoded texture snapshot, more than four depth surfaces and direct
clear API records. The comparison tool rejects unsupported cases rather than silently dropping them.

## Reproduce

From the project root in PowerShell:

```powershell
cmd /d /c tools\build_vulkan_test.bat
$env:VK_LAYER_PATH = 'E:\Download\Porting\tools\VulkanSDK\1.4.363.1\Bin'
$env:VK_LOADER_LAYERS_DISABLE = '~implicit~'
out\vulkan_test\gs_fullframe_compare.exe logs\gs_capture_defclear.bin logs\vk_fullframe_f0 out\vulkan_test 16 0
out\vulkan_test\gs_fullframe_compare.exe logs\gs_capture_defclear.bin logs\vk_fullframe_f1 out\vulkan_test 16 1
out\vulkan_test\gs_fullframe_compare.exe logs\gs_capture_defclear.bin logs\vk_fullframe_f2 out\vulkan_test 16 2
out\vulkan_test\gs_fullframe_compare.exe logs\gs_capture_title2.bin logs\vk_full_title out\vulkan_test 16 0
out\vulkan_test\gs_fullframe_compare.exe logs\gs_capture_movie.bin logs\vk_full_movie out\vulkan_test 16 1
out\vulkan_test\gs_fullframe_compare.exe logs\gs_capture_movie.bin logs\vk_full_movie3 out\vulkan_test 16 3
```

Arguments after the shader directory are repetition count and capture frame index. Earlier frames are replayed
to seed VRAM and persistent CLUT state correctly. The tool tests the most-used render target, which can be the
back buffer while the captured presentation registers still refer to the previous buffer. It prints both targets.

## Results on RTX 3080

| Workload | Size | Exact RGB exceptions | Maximum channel difference | Alpha differences | GPU raster |
| --- | --- | --- | --- | --- | --- |
| Demo frame 0 | 640x224 | 8 pixels | 2 / 255 | 0 | 0.483 ms |
| Demo frame 1 | 640x224 | 4 pixels | 2 / 255 | 0 | 0.454 ms |
| Demo frame 2 | 640x224 | 11 pixels | 2 / 255 | 0 | 0.482 ms |
| Title, 16 sprites | 640x224 | 0 | 0 | 0 | 0.019 ms |
| Movie frame 1, 4 sprites | 640x448 | 0 | 0 | 0 | 0.026 ms |
| Movie frame 3, 4 sprites | 640x448 | 0 | 0 | 0 | 0.026 ms |

All runs report zero Vulkan validation errors. Demo frame 0 contains 27,119 triangles, 21 sprites and 78 points;
14,413 primitives intersect the output, producing 114,641 tile-list entries. It exercises ALPHA values `0x11`,
`0x2a`, `0x44`, `0x48`, `0x8000000064` and TEST values `0x30000`, `0x3000d`, `0x32001`, `0x5000d`,
`0x51001`, `0x5100d`, `0x5f001`.

The CPU original raster cost is about 135–150 ms for the demo, with 1.7–1.8 ms CPU tile binning. These are
isolated raster/diagnostic preparation measurements, not game FPS or a complete live renderer benchmark.
Uploads and one final readback are amortized over the repetitions; GPU timestamps measure the dispatch only.

## Precision findings

The first full pass differed by more than eight levels at 641 pixels. A second software replay using the same
decoded texture snapshots matched the original software replay exactly, ruling out palette decoding as the cause.
The mismatch came mainly from GPU reciprocal precision at triangle/texture boundaries. Calculating each
triangle's reciprocal area once on the CPU, with the reference's float operation order, reduced the result to
the few small differences above and avoids an expensive precise division at every pixel. No colour offsets
or image alignment tweaks were added.

The movie exposed another difference: fixed UV sampling must retain all four fractional bits after sprite
interpolation. Dropping those bits blurred the picture. Retaining them produces an exact movie comparison.

The test optionally uses FP64 for weighted depth where the device supports it. It has an ordinary-FP32 fallback:
set `TC3_VK_FORCE_FP32=1`. Demo frames 0 and 1 retain the same result; frame 2 has one additional depth-related
pixel with a channel error of 33. The fallback reports no validation errors. This has been tested on the RTX 3080,
not the user's BC250. No interlock or raster-order extension is required.

## Before live integration

Texture snapshots still come from the original software replay. A shared-decode software control matches that
oracle exactly on all tested frames. Oracle preparation takes about 200 ms/demo frame, of which roughly 49 ms
is repeated texture decode. This diagnostic path must not be used in a live frame loop.

The next work is a live texture/CLUT cache, GPU render-to-texture/VRAM coherence, persistent GPU resources and
asynchronous frame submission/presentation. Software GS must remain switchable as the reference. A live backend
must not wait on the GPU per draw or put diagnostic software rasterization back on the game thread.


## Texture source and shadow follow-up (2026-11-10)

The comparison now also runs an upload/CLUT-only memory source, with no software draws, and compares its
texture snapshots to the oracle. In three demo frames the only dependent source is CT32 tbp6720,128x128:
five snapshots with256 differing texels each. All other checked demo textures, title textures and movie
frame1 textures match exactly. This control still shares the existing GS memory/CLUT decode implementation;
it removes rasterization from source preparation, not texture decoding itself.

Cache keys use actual persistent CLUT bytes for indexed textures rather than invalidating every texture
on every CLUT command. Demo decodes fell619->94 and roughly49->12ms with unchanged output. The cache is
still cold/per-frame, conservatively invalidated by other VRAM writes; no live speed claim follows.

Test the dependent surface separately:

```powershell
out\vulkan_test\gs_fullframe_compare.exe logs\gs_capture_defclear.bin logs\vk_shadow0 out\vulkan_test 16 0 210 128 128
```

The surface receives five clear sprites and a16x16 RGBA host upload during the frame. Replaying only draws
missed256 alpha pixels. Ordered host-upload records now reproduce the exact written pixels, without blend,
alpha/depth tests or depth writes. Three demo frames match RGB/alpha exactly with zero validation errors;
the GPU pass takes0.0186-0.0192ms. Uploads are expanded to point records only for this offline experiment;
a production backend should issue persistent-resource rectangle updates. The test accepts matching format/base
and stride, or differing stride for a rectangle wholly within the first64x32 CT32/24 page. General aliases
remain unsupported. It reads the upload-only source, never the raster oracle, for upload values.

The combined main-target path still samples oracle snapshots. The next comparison must connect ordinary
upload-only textures and ordered GPU shadow output, retaining every clear/upload/sample dependency and
avoiding GPU readback. Independent tests of the pieces do not yet establish correctness of that combined path.


## Connected source path (2026-11-10)

Enable `TC3_VK_CONNECTED=1`. The main pass samples ordinary textures decoded from the upload-only source;
it no longer samples software-rasterized snapshots. Each observed shadow snapshot reserves its own atlas
slot and a `GsTexturePass`. The GPU renders the ordered shadow prefix directly into that slot. Compute
write-to-read/write barriers precede later dispatches. All texture passes and the main pass share one
command buffer and submission; there is no intermediate readback or fence wait. The final diagnostic
readback copies only the main surface.

The persistent framebuffer colour matters across captured frames: frame0 already draws16 sprites into
the buffer selected by frame1. An initial connected experiment omitted that state, causing4781 incorrect
pixels. Isolated colour/depth/shadow seed tests identified colour as the cause. Connected mode now selects
the target from the requested frame, then prepends all captured history and retains earlier draws to that
target in GPU order. This is an offline correctness strategy; replaying a growing history is unsuitable live.

Reproduce (with the same Vulkan layer environment as above):

```powershell
cmd /d /c tools\build_gs_connected_test.bat
$env:TC3_VK_CONNECTED = '1'
out\vulkan_test\gs_fullframe_compare.exe logs\gs_capture_defclear.bin logs\vk_connected_demo0 out\vulkan_test 16 0
$env:TC3_VK_SKIP_ORACLE = '1'
out\vulkan_test\gs_fullframe_compare.exe logs\gs_capture_defclear.bin logs\vk_nocpu_demo0 out\vulkan_test 16 0
```

Skip-oracle mode disables software rasterization, including history and shared-control replay, and disables
oracle texture decode. Its raw `_gpu.rgba` output matches the reference-enabled connected run byte for byte
in all six tested cases: three demo frames, title, movie1 and movie3. The reference-enabled runs retain the
original8/4/11 demo pixel differences (maximum2 levels,alpha exact); title and movies are exact. Khronos
synchronization validation is explicitly enabled; all12 runs report zero validation errors.

The no-reference demo0 GPU pass takes0.523ms including five shadow snapshots. Cold CPU preparation still
costs33.4ms (12.4ms texture decode), plus1.7ms binning. Demo1/2 replay growing histories and take0.744/1.401ms
GPU; those figures must not be reported as isolated live frame times. CPU transfer/CLUT/decode work remains.
The live game has not been rebuilt or switched to Vulkan.

Next: persistent frame resources and dirty texture dependencies, followed by incremental ordered shadow
updates/snapshots. Keep colour/depth across frames without history replay, then measure warm preparation
and pacing. The source-specific experiment does not establish generalized GS VRAM aliasing/coherence.


Persistent frame/cache follow-up: see [VULKAN_PERSISTENT_TEST.md](VULKAN_PERSISTENT_TEST.md).
