Source: https://github.com/danisandoval/fukami (commit 2ecb2810ddb742245b17fd54500bcf07d1fe6760),
`tools/pcsx2-gs-bridge/rrv_pcsx2_gs_bridge.h`. GPL-3.0 (COPYING). Downloaded with user approval 2026-11-12.
The header carries one local addition (below). It is the C interface of `rrv-pcsx2-gs-bridge.dll`: PCSX2 2.8.2's GS renderer
(revision fd9d310ccbb6b8b62c976da8886a3c8fd3a10ff3) built with Fukami's bridge and patches.

The DLL itself is not in this repository. `tools/build_pcsx2_bridge.bat` builds it from the Fukami checkout in
`E:\Download\Porting\tools\downloads\fukami` (its scripts fetch PCSX2 and its Windows dependencies, hash-checked).
Our side of the interface is `src/game/tc3_gs_pcsx2.cpp`.

Local changes to Fukami's `bridge.cpp` and `rrv_pcsx2_gs_bridge.h` are in `tc3-bridge.patch` (apply in the Fukami checkout, then
`tools/rebuild_pcsx2_bridge.bat`): `TC3_PCSX2_GS_PRELOAD`, `TC3_PCSX2_GS_CPU_SPRITE_LEVEL`, `TC3_PCSX2_GS_HPO`,
`TC3_PCSX2_GS_UPSCALE` (single digits) and `TC3_PCSX2_GS_LOG=<file>` (PCSX2's own log). The bridge's defaults are
Ridge Racer V's; a TC3 profile is still to be chosen.
**Early send (2026-11-16, applied in the DLL in use):** `tc3-bridge.patch` now also adds the export
`rrv_pcsx2_gs_bridge_send_to_gpu` to `bridge.cpp`, and `tc3-pcsx2-early-send.patch` adds the two functions it calls
to the patched PCSX2 tree (`GSRrvSubmitNowVK` at the end of `GS/Renderers/Vulkan/GSDeviceVK.cpp`,
`GSRrvSubmitNowD3D11` at the end of `GS/Renderers/DX11/GSDevice11.cpp`). The game calls it only with
`TC3_GS_EARLY_SEND=1`, and works with a bridge that lacks it. The DLL from before is in `logs\before-earlysend\`.

**`tc3-pcsx2-pacer.patch` is NOT applied** (taken out again on 2026-11-16 at the user's request; the DLL in use is
the build of 2026-11-15 05:51). It is kept as a record of a trial. It is against the patched PCSX2 tree the Fukami scripts make
(`build-pcsx2-gs-bridge-source-*\pcsx2\GS\Renderers\DX11\RRVPresentPacer.h` and `GSDevice11.cpp`; paths in the patch
start `a/pcsx2/...` and `b/pcsx2/...`): `RrvPresentPacerWin::Cadence`, which brings Direct3D 11's sync-interval
cadence onto the refresh after the game's hand-over (`RRV_PCSX2_GS_PRESENT_REALIGN=0` turns it off). Rebuild with
`tools/rebuild_pcsx2_bridge.bat`.
**Pipeline list (2026-11-26, applied in the DLL in use):** `tc3-bridge.patch` also adds
`rrv_pcsx2_gs_bridge_pipeline_list_open` and `rrv_pcsx2_gs_bridge_pipeline_list_precompile` (declared in the header)
and `TC3_PCSX2_GS_DATA_DIR=<folder>` (PCSX2's data folder, where its shader and pipeline caches go, instead of
Documents\PCSX2). `tc3-pcsx2-pipeline-list.patch` (paths `a/pcsx2/...`; `git apply` in the PCSX2 tree) adds the hook in
`GSDeviceVK::GetTFXPipeline` that reports each new draw pipeline, and `GSRrvBuildPipelineVK`,
`GSRrvPipelineListSignatureVK` and `GSRrvFlushPipelineCacheVK` at the end of `GSDeviceVK.cpp` (with two declarations
in `GSDeviceVK.h`). The list file's format is described in `bridge.cpp`; our side is `precompilePipelines` in
`src/game/tc3_gs_pcsx2.cpp`. Hardened the same day (the user: the lists must fill across all testing and always be
used): `rrv_pcsx2_gs_bridge_pipeline_list_status` (entries, built, skipped, added, unsaved, read-only, set aside); a
list that cannot be written is still built from; a list with another signature is renamed `<list>.<date>-<time>.old`,
never deleted, with a WARNING; after a failed write nothing more is written that run. The signature is PCSX2's git
hash plus the selector structs' sizes and a layout number (2): a change to the shaders alone keeps the lists. After
updating PCSX2 or Fukami's patches, compare the selector structs; if they changed, bump the layout number in
`GSDeviceVK::RrvPipelineListSignature` and convert or re-record the lists; if not, re-stamp them with
`E:\Download\Porting\tools\pipeline_list.py restamp` (it also has `info` and `merge`). Also in
`tc3-pcsx2-pipeline-list.patch`: the blend constant is cleared in the two draw paths that kept it in the pipeline
selector (multi-pass blend, alpha second pass), as PCSX2's main path already does: the pipeline is the same whatever
the constant (dynamic state), so a fade no longer makes a new pipeline per level. The DLL from before is in Crisis
Zone's `logs\before-pipelines\`.
**Read without waiting (2026-11-27, applied in the DLL in use):** `tc3-bridge.patch` also adds
`rrv_pcsx2_gs_bridge_read_local_memory_begin` and `rrv_pcsx2_gs_bridge_read_local_memory_collect` (declared in the
header), and `tc3-pcsx2-async-read.patch` (paths `a/pcsx2/...`; `git apply` in the PCSX2 tree) adds what they call:
`GSReadLocalMemoryBegin` / `GSReadLocalMemoryCollect` (`GS.cpp`, `GS.h`), `GSState::RrvReadLocalMemoryBegin` /
`RrvReadLocalMemoryCollect` with 8 read slots and two renderer hooks (`GSState.cpp`, `GSState.h`), their hardware
versions (`GSRendererHW.cpp`, `GSRendererHW.h`) and `GSTextureCache::RrvAsyncReadStart` / `RrvAsyncReadFetch`
(`Read(Target*)`'s copy without its wait, `GSTextureCache.cpp`, `GSTextureCache.h`). A local-to-host read of a block
of a 32-bit colour target (at the read's own address, width and format, RGB and alpha valid, no CPU upload pending
over it) is copied on the GPU at that point of the GIF stream and fetched later, when the GPU has passed it; any other
read is made the old way at the start and kept for the collect. Local memory is not updated by these reads. Crisis
Zone's picture read-backs use it (`src/game/tc3_gs_pcsx2.cpp`: kReadLocal, collectReads); the old waiting read stays
(`rrv_pcsx2_gs_bridge_read_local_memory`, and `CZ_READBACK_SYNC=1` to compare). The DLL from before is in Crisis
Zone's `logs\before-async-read\`.
Also in the patch (2026-11-15): five entries at the end of `RrvPcsx2GsBridgeUi` (`draw_quad`, `font_load`,
`draw_text`, `text_width`, `draw_triangles`: the crosshair, `src/game/tc3_crosshair.cpp`), raw drawing in the bridge's Dear ImGui overlay at the window's resolution. The Quick
Menu is drawn with them (`src/game/tc3_quick_menu.cpp`); with an unpatched bridge it falls back to GS drawing.
**Blending accuracy (2026-11-28, applied in the DLL in use):** `tc3-bridge.patch` also adds `RRV_PCSX2_GS_BLEND=<0-5>`
(PCSX2's Blending Accuracy: 0 Minimum, 1 Basic, 2 Medium, 3 High, 4 Full, 5 Maximum; unset stays at Basic, PCSX2's
default and what the bridge always ran with). The bridge logs `blending accuracy: BlendingAccuracy=<n>` at start.
Launcher words `blend2` to `blend5` in `tools\play_current.bat`. The DLL from before is in Time Crisis 3's
`logs\before-blend-switch\`.
**Depth buffer read as a texture (2026-11-29, applied in the DLL in use):** `tc3-pcsx2-depth-read.patch` (paths
`a/pcsx2/...`; `git apply` in the PCSX2 tree after `tc3-pcsx2-async-read.patch`), all behind
`RRV_PCSX2_GS_TEMPZ_READ=1` (unset: stock behaviour). Four corrections in `GSRendererHW.cpp` and
`GSTextureCache.cpp` for a frame drawn inside another target ("texture inside RT" 1 or 2) whose depth buffer is
read as a texture: (1) the temporary Z is copied back to the real Z before a draw that samples the real Z; (2)
depth written to the real Z by a depth-only draw is carried into the temporary Z at the target's offset (stock
compares rectangles of two coordinate spaces); (3) a source made from GS memory does not answer for an address
inside a live depth target; (4) a depth target with dirty areas can still be read where it is clean. Found on
Time Crisis 3's night sniper haze and scope (its HANDOVER.md, 2026-11-29). Time Crisis 3's runner sets the switch
with texture inside RT 1; the other two games do not. The DLL from before is in Time Crisis 3's
`logs\before-blend-switch\` (that one also lacks the blending switch).
**Renderer counters (2026-11-29, applied in the DLL in use):** `tc3-bridge.patch` also adds `RRV_PCSX2_GS_PERF=1`: PCSX2's
own counters summed over 120 fields as one `[gs-perf]` line (GS draws, draw calls, read-backs, texture copies and
uploads, barriers, render passes, and the busiest field). Time Crisis 3's `play_current.bat profile` sets it.
Same day, after two-player play crawled (about 600 texture copies a field): corrections 3 and 4 of
`tc3-pcsx2-depth-read.patch` now reach only as far as the depth buffer really goes for the frame being drawn
(`RrvInsideLiveZ`: the current ZBUF, frame width and scissor height), not to the depth target's own end, which
with texture inside RT can be twice the real height; textures stored behind the real depth buffer are left alone.
Later the same day (the user: back to texture inside RT off, and get the haze right there): a fifth correction in
`tc3-pcsx2-depth-read.patch`, same switch: 8-bit sprites that read a 32-bit depth target are not taken for a colour
channel shuffle (`rrv_depth_tiles` in `GSRendererHW::Draw`); with the setting off the shortcut gave a checkerboard in
Time Crisis 3's sniper scope. REPLACED the same evening (the user: crosshatch gone, but no haze at all): without the
shuffle the tiles read nothing useful. The game reads two channels, two draws a tile (green, then red); the
setting-off shortcut drew only the first draw's channel full-screen and skipped the rest. Now, in
`EmulateChannelShuffle`, such tiles are shuffled draw by draw as with the setting on (`rrv_inside_rt_off`). Corrections 3 to 5 are the ones that act with the setting off; 1 and 2 only with it on.
The patch also carries `RRV_PCSX2_GS_COPYLOG=1` (GSState.cpp: a field over a number of texture copies or render
passes is logged draw by draw); nothing sets it.

**Shared frame for VR (2026-12-03 to 05, applied in the DLL in use):** `tc3-pcsx2-share-frame.patch` (paths `a/pcsx2/...`;
`git apply` in the patched PCSX2 tree, then `tools/rebuild_pcsx2_bridge.bat`). With
`RRV_PCSX2_GS_SHARE_FRAME=<handle, hex>:<width>:<height>` set before the renderer is made, `GSDeviceVK::EndPresent`
copies the picture's rectangle of every frame shown (after the overlay) into a Direct3D 11 texture shared by NT
handle, imported as a Vulkan image (`VK_KHR_external_memory_win32`; the swap chain gets `TRANSFER_SRC`). The image is
imported again for each device made (the port destroys and creates the bridge on a scale or shape change). No keyed
mutex yet. Without the variable nothing changes. Our side is `src/game/tc3_vr.cpp`.
