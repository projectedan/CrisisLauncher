# Offscreen Vulkan raster comparison

The subsequent complete-target HUD/state comparison is documented in `VULKAN_GS_STATE_TEST.md`.

2026-11-09. This test is separate from the game's renderer. The game still uses the software GS.

## Build and run

SDK tools are extracted locally at `E:\Download\Porting\tools\VulkanSDK\1.4.363.1`.
The official LunarG installer had a valid Authenticode signature; its SHA-256 is
`C02932BD9A968B22D404536108ADAACAC908C081CD6B0113F5BFEFC523DD0A6A`.
The installer rolled back because it required admin rights. The embedded SDK archives were extracted instead.
No driver or SDL installation is needed for this offscreen test.

From the project root in PowerShell:

```powershell
cmd /d /c tools\build_vulkan_test.bat
$env:VK_LAYER_PATH = 'E:\Download\Porting\tools\VulkanSDK\1.4.363.1\Bin'
$env:VK_LOADER_LAYERS_DISABLE = '~implicit~'
out\vulkan_test\gs_vulkan_compare.exe logs\gs_capture_defclear.bin logs\vk_triangles out\vulkan_test 32
```

The test explicitly enables Khronos validation. Build output stays in ignored `out/`; captures and results stay
in ignored `logs/`. Every Vulkan API type and call, plus the HLSL shader, lives in `src/rhi/vulkan/` behind the
API-independent `src/rhi/triangle_test.h` interface. HLSL is compiled to SPIR-V with DXC. Vulkan 1.3 dynamic
rendering and synchronization2 are required.

## Scope

First captured display target, 640x224, 27,119 triangle batches. Both paths receive identical captured vertices
and scissors, constant grey, a zero depth clear, GEQUAL depth and depth writes. The software path uses its normal
GS triangle rasterizer. The hardware path normalizes guest Z24 depth to D32 and batches matching state into one draw.

Textures, CLUTs, blending, alpha tests, fog, points, sprites, transfers and the initial VRAM snapshot are excluded
from this first comparison. The test deliberately doesn't implement a complete GS backend. Rendered depth is
exported as greyscale to make alignment visible; the colour mask covers the whole frame because of background meshes.

## Measured result

RTX 3080, driver 621.01, 32 GPU repetitions and 4 CPU repetitions:

| Measurement | Result |
| --- | --- |
| CPU raster time | 25.990 ms/frame |
| GPU raster time, timestamp queries | 0.0212 ms/frame |
| Amortized host encode/submit/wait/readback | 0.0697 ms/repetition |
| Coverage difference | 0 / 143,360 pixels |
| Depth error at most 2 guest units | 143,310 / 143,360 pixels (99.965%) |
| Mean depth error within that group | 0.220 guest units |
| Larger depth differences | 50 pixels; all within 0.0122 px of a triangle edge |
| Largest edge depth difference | 330,490 guest units |
| Validation errors | 0 |

The CPU accepts an epsilon at triangle boundaries; the hardware uses its own fixed fill rules. The depth result
is close, not bit exact. Loader warnings concern existing third-party overlay layer names; those implicit layers
are disabled for the comparison. No API validation errors were reported.

The host number amortizes one submission and final readback over all repetitions. The command buffer records all
repetitions and waits once at the end. No per-primitive GPU waits are used. These numbers exclude setup, shader
compilation, input conversion and the VU1/EE/IOP workload. They are not a game FPS prediction.

Results: `logs/vk_triangles.txt`, `logs/vk_triangles.err.txt`, and matching PPM outputs. The next comparison is
textured replay with GS test/blend state before integrating a hardware backend into the game.

## Textured triangle stages

`tools/build_vulkan_test.bat` now also builds `gs_texture_compare.exe` and `vk_blend_rounding.exe`.
Run with the same SDK/validation environment as above:

```powershell
out\vulkan_test\gs_texture_compare.exe logs\gs_capture_defclear.bin logs\vk_textures out\vulkan_test
out\vulkan_test\gs_texture_compare.exe logs\gs_capture_defclear.bin logs\vk_blending out\vulkan_test blend
out\vulkan_test\gs_texture_compare.exe logs\gs_capture_defclear.bin logs\vk_states out\vulkan_test states
out\vulkan_test\gs_texture_compare.exe logs\gs_capture_defclear.bin logs\vk_states_no_blend out\vulkan_test states-no-blend
out\vulkan_test\vk_blend_rounding.exe out\vulkan_test
```

The capture is first replayed with the original software backend to obtain texture snapshots at the time each
triangle uses them. Palette decode and TEXA are shared with the reference. The test then compares CPU sampling,
shading and rasterization against GPU work using the same decoded snapshots. The test-only helpers in
`gs_cpu_backend.*` exist only when `TC3_GS_REPLAY_TOOLS` is defined; normal game builds do not include them.

The shader handles homogeneous STQ, shaded vertex colour, point/bilinear sampling, repeat/clamp, GS texture
functions, alpha rejection and FBA. Hardware dual-source alpha supplies As/128 separately from stored As/255.
Captured target triangles use opaque (`ALPHA=0x2a`) and normal (`0x44`) blending, both supported by this test.
The `states` variant preserves captured depth comparison/write masks and constant NEVER alpha-test cases
that write colour without depth. RGB_ONLY preserves destination alpha. Other alpha-failure cases use KEEP in
both comparison paths. DATE, points, sprites and complete render-to-texture execution on the GPU are still excluded.
This remains a controlled triangle test, not a complete captured-frame replay.

Measured on the RTX 3080, 27,119 triangles, 191 draws, 76 unique textures (2,179,072 decoded bytes):

| Stage | CPU raster | GPU raster | RGB mean absolute error | Pixels with any RGB error > 8 |
| --- | --- | --- | --- | --- |
| Textures, blending off | 82.7 ms | 0.470 ms | 0.0256 / 255 | 33 / 143,360 |
| Normal blending | 86.2 ms | 0.539 ms | 0.4485 / 255 | 55 / 143,360 |
| Captured depth and constant alpha-failure cases | 91.3 ms | 0.482 ms | 0.6034 / 255 | 73 / 143,360 |
| Same state, blending off | 84.6 ms | 0.463 ms | 0.0476 / 255 | 33 / 143,360 |

All stages report zero Vulkan validation errors. Shader discard requires the Vulkan 1.3
`shaderDemoteToHelperInvocation` feature; it is checked and explicitly enabled. Dual-source blending is also
checked before device creation.

The current generalized shader takes about 0.15 ms on the original flat workload, compared with the original
specialized flat shader's 0.021 ms; coverage/depth agreement is unchanged. The additional shader work and dynamic
alpha rejection affect early depth optimization. Timings above are isolated raster timings, not full game FPS.

Colour diagnostics: GPU minus CPU average is +0.5767 levels in the `states` stage. A separate 256-case hardware
blend probe against the GS signed integer equation produces 153 exact results and 103 rounded up by one, with
no errors larger than one. Repeated blending accumulates this bias. Of the 73 frame differences larger than
eight levels, 63 are within 0.02 px of a triangle edge; all are within 0.339 px of one. These are measured limits,
not a claim of bit-exact rendering. The unblended control helps separate sampling differences from blend rounding.

Texture preparation currently includes the full software oracle replay and takes about 200 ms in this diagnostic
tool. That is outside raster timings and must not be used in a live hardware backend. Live integration needs a
texture/CLUT cache plus GPU handling of render-to-texture data, along with the remaining GS states. No per-draw
GPU waits were introduced. The live game remains on the software renderer pending full-frame validation.
