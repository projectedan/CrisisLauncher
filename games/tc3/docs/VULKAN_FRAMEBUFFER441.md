# Later demo framebuffer441 — 2026-11-11

Measured failure: logs/frame_profile_probe.err.log. FRAME fbp441/fbw10/CT32/mask0,
TEST200705 (0x31001: alpha NEVER, AFAIL FB_ONLY), ZBP140/zmask0, sprite, scissor0,0..639,223.
Existing epoch banks0/70/140 did not include441. This draw can write colour despite rejecting alpha;
it must not be discarded. An initial no-effect hypothesis was disproved by the targeted test; that
experimental guard and test were removed, never accepted as a fix.

Add441 only to the observed640x224/stride10 field profile at epoch creation. CT32 occupies70 pages,
441..510, inside4MiB. Existing GPU surfaces remain retained; no mid-frame resize/readback/GPU wait.
Adapter still rejects other unknown targets, now includes base/stride/TEST in its diagnostic.

Synthetic --bank441 covers actual alpha-fail FB_ONLY state against CPU addressing and colour/depth.
Live replay logs/frame441_live.*; check latest state before claiming old failure passed.
Backups logs/before-frame-profile. No downloads/commits/pushes.

    - LIVE execution passed old framebuffer failure: frame441_live.out.log at244.564s,VIF4128
      (probe stopped by~VIF4045), no backend disable, ongoing new submissions. PID22604 responsive.
      User asked for moving picture/new blank areas/colours/fade confirmation; pending. Leave open.

Follow-up: first fix passed page441 but next draw atVIF4165 rejected442/stride4/TEST200705
(logs/frame441_live.*). This is an overlapping CT32 view, not an independent bank.
PacketBackend now maps this specific untextured sprite, alpha NEVER+FB_ONLY/depth ALWAYS state
page-by-page (64x32 interiors) into retained441/stride10 coordinates. Scissor/vertices translate together;
preflight rejects out-of-stride/out-of-retained bounds, depth writes masked because FB_ONLY forbids them.
Synthetic --bank441 now writes both441 and442 views and compares all441 pixels against GS CPU swizzling;
passes colour/depth, validation0 (test_frame442.txt). Six captures exact and session tests pass
(test_frame442_adapter.txt/test_frame442_session.txt). Build build_frame442_game/tools.log.
Live replay frame442_live.*, PID22556 at launch; old441 preview CLOSED. Recheck latest state.
No claim general framebuffer/texture alias support: GPU-rendered-to-texture sampling remains limited.

Actual442 draw follow-up: logs/frame442_live.* still rejected it because TME=1. State:
fbp442/stride4/CT32 TEST200705 zbp0/zmask1, scissor0..255 both axes, vertices(-0.5,-0.5)..(255.5,255.5).
Alias mapping now permits texture sampling; sprite integer positions normalized BEFORE page relocation,
so negative half-pixel coordinates retain CPU/reference coverage. Updated --bank441 includes actual
textured half-pixel alias and a patterned16x16 source outside framebuffer banks. Full retained441
colour matches reference, depth unchanged, validation0: test_frame442_textured.txt. All six captures
exact and session/shadow tests pass: test_frame442_textured_adapter/session.txt. No live shader change.
Build build_frame442_textured_game/tools.log; LIVE PID22424/logs/frame442_textured_live.* replay underway.
Previous PID22556 stopped atVIF4165; do not call that a success.

User screenshot reports geometry-wide black speckled lines and skybox seams; user clarifies speckles
move with geometry AND crawl over its surfaces ('ants'). Treat as a separate unresolved rendering
issue, not visually correct demo. Older capture offline baseline/no-depth/no-texture comparisons at
logs/speckle_*; no conclusive cause, no shader fix made. Added no-texture offline diagnostic only.
The old capture predates corrected characters, so fresh-current-scene capture still desirable.

LIVE PASS of both known framebuffer failures: frame442_textured_live.out.log at262.970s,
VIF1Starts4458 (old stop4165), ongoing new frames, no backend disable. PID22424 preview left open;
recheck current process. User visual confirmation of later transition requested, pending. This verifies
execution past the faults, not full demo stability or corrected speckle/sky-seam visuals.
NEXT rendering investigation: fresh scene capture with crawling speckles; separate coverage/depth/texture
experiments, no speculative shader workaround. User says dots crawl over moving surfaces.

USER CONFIRMED latest textured-alias build is still moving through later transitions after both framebuffer failures. Framebuffer crash fix execution and movement confirmed; crawling speckles/skybox seams remain unresolved.
