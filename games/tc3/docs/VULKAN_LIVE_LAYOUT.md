# Live Vulkan layout integration — 2026-11-10

User confirmed the live Vulkan demo renders and moves at approximately 8 fps, with field-style output and missing characters. This is a working visual baseline, not complete GS correctness or a measured frame-rate guarantee.

Changes:
- Recognize the exact boot 1024x1024 CT32 whole-VRAM zero fill (stride16). Zero CPU upload mirror and all retained GPU colour/depth/shadow aliases; preserve the guard for other differing-stride draws.
- Include boot depth page140/Z24. Do not allocate a depth layer for masked ALWAYS draws.
- Read stride from DISPFB independently of visible DISPLAY width. Ignore fully clipped draws before stride checks/texture lookup.
- Recycle the CPU atlas between packets after48MiB, retain GPU surfaces, and version offset reuse with atlasEpoch. Session commits residency changes only after Accepted; existing queue barriers order overwritten GPU texture bytes after prior reads. No extra GPU wait/readback.
- Batch host-to-framebuffer uploads by row using primitive kind6 and immutable atlas pixels, instead of one primitive per uploaded pixel. Retain the original single-pixel WriteVram route.

Verification:
- tools/gs_backend_adapter_compare.exe --boot-clear out/vulkan_test compares full4MiB clear with CPU addressing and checks GPU colour/depth from nonzero initial memory.
- --upload-rows compares a512x224 upload (114,688pixels) to CPU reference using at most230 commands; zero validation errors.
- All six captured scene outputs remain byte-identical to prior runtime outputs: logs/test_upload_rows_adapter.txt.
- Session lifecycle, immediate CPU source reuse, Busy/capacity, diagnostic bank and six atlas-offset reuse epochs pass: logs/test_layout_session_final.txt.

Live logs: logs/live_vulkan_rows.* (demo confirmed by user, then unsupported primitive). logs/live_vulkan_primitive.* is the subsequent diagnostic run, with precise primitive type/count in any failure.
The unsupported primitive was untextured LINESTRIP (type2, two vertices). Adapter now emits integer line samples into GPU point shading/depth/blend; --lines compares flat/interpolated colours and coverage against CPU reference, passing with zero validation errors. Latest live run logs/live_vulkan_lines.* passed the previous failure: responsive at66.19s, at least1680 presentations, measured game VSync delta~8.3/s. Preview left open; future sessions must recheck process state.

Remaining live validation messages involve an injected renderpass/presentation hazard, suspected RTSS; do not claim zero validation errors or change global overlay preferences silently.
Build game tools/build_game.bat; shaders/tools tools/build_gs_connected_test.bat. Flags and prior scope limits in HANDOVER.md item23. No downloads/commits/publishing.
