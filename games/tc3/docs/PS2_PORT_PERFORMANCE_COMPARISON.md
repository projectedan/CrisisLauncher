# Comparison of five PS2 ports — 2026-11-11

Read-only online source inspection; no repositories cloned, scripts downloaded, benchmarks run, or
third-party implementation imported. These are architectural findings, not verified TC3 speed estimates.

## Where TC3 stands

PS2Recomp translates EE game code into native C++; local overrides handle selected functions. VU0
microprograms still use the queued exact interpreter. Selected VU1 code is AOT compiled, with interpreter
fallback and runtime pipeline/arithmetic helpers. VIF/GIF/GS processing remains in the path. Vulkan
compute rasterizes GS primitives into retained surfaces at optional1280x720. The IOP still executes and
schedules emulated threads. Current profile: generatedVU1 p31 10.2%, VU runLoop6%, normalization5.3%,
VIF4.5%, IOPready4%; several further VU helper costs. GSrecord outside-exe caller attribution7.1% is
heuristic and needs direct measurement. GPU renderer was not the limiting component in tested sections.

## Fukami (Ridge Racer V)

Closest shared foundation: PS2Recomp EE translation, native overrides, AOT VU0/VU1, interpreter oracle.
Its GS is PCSX2 through an explicit bridge; default owner-async covers VIF1/VU1/GS as one ownership domain.
Whole-program generator keeps registers local and uses dataflow to omit operand clamps only for proven
clean lanes. EE hot-function generator batches accounting inside quiet windows and commits at observable
boundaries. Unlike TC3, this is not a newly written compute GS renderer.

Read sources:
- https://github.com/danisandoval/fukami/blob/main/docs/ARCHITECTURE.md
- https://github.com/danisandoval/fukami/blob/main/tools/vu-aot/vu_prog_gen.py
- https://github.com/danisandoval/fukami/blob/main/tools/ee-native/ee_native_gen.py
- https://github.com/danisandoval/fukami/blob/main/docs/TESTING.md

TC3 lessons: whole-program VU specialization; prove redundant normalization rather than disabling it;
consider one ordered producer owner if moving VU off EE; use earliest-divergence checks and unchanged
control-vs-control runs. Its exact clock-batching design requires its timing ownership model and is not
a ready-made patch for TC3. PCSX2 GS is a possible separate comparison, not a guaranteed speed fix.

## War of the Monsters

Same PS2Recomp base, but a much higher native boundary. Native layer reads engine scene structures,
replaces VU1/GS rendering and native sound/movie paths. Its readable decomp is useful for structures,
modding and verification; documentation explicitly distinguishes it from the base port's generated code.
VU0 dispatch uses code-generation-cached byte hashes; generated programs specialize on pipeline state,
including flag visibility and branch hazards, with exact arithmetic helpers and interpreter fallback.

Read sources:
- https://github.com/yanm1103/War_of_the_Monsters_recomp/blob/master/docs/ARCHITECTURE.md
- https://github.com/yanm1103/War_of_the_Monsters_recomp/blob/master/native/runtime/wotm_vu0_native.cpp
- https://github.com/yanm1103/War_of_the_Monsters_recomp/blob/master/tools/vu0native.py

Strongest direct TC3 lead: compile one frequently executed VU0 program, preserving all observable state,
and compare real plus perturbed inputs. IMPORTANT: generator explicitly runs programs to completion
rather than reproducing the interpreter4096-cycle budget. Supported instruction subset also excludes
some operations. Do not import its completion/budget policy unchanged. Entry addresses and game data
are WotM-specific. Native scene rendering could remove more work but requires reconstructing TC3 assets,
skinning, ordering, effects and completion notifications; not merely swapping graphics APIs.

## ProjectCane (Sly Cooper)

Reconstructed native C++ game/engine source with conventional OpenGL drawing. Source build lists game
objects and engine routines directly; render.cpp has cached GL states, typed render queues and batched
particle data; gl.cpp describes vertex-stage storage buffers for skinning, poses and lighting. This is
structurally different from keeping an EE/VU/GS instruction pipeline. I did not establish a byte-matching
claim, so do not label it a proven matching decompilation.

Read sources:
- https://github.com/theclub654/ProjectCane/blob/master/CMakeLists.txt
- https://github.com/theclub654/ProjectCane/blob/master/Sly1-Release/render.cpp
- https://github.com/theclub654/ProjectCane/blob/master/Sly1-Release/gl.cpp

Transfer the mesh/state/instance submission design, not arbitrary sorting of GS draws: alpha, shadows,
framebuffer feedback and aliases constrain order. GPU skinning can remove CPU geometry processing only
once native mesh/bone inputs are available. OpenGL itself is not the reason this avoids VU overhead.

## Downhill Revived

Matching C/C++ game/engine decomp plus port hardware replacements. Current portable core builds to
wasm32, then native desktop uses wasm2c and host compilation; wasm is not evidence of a JS/browser
interpreter in the Windows execution path. Remaining assembly is mechanically translated. Runtime
contains native VU0 routines, VU1 AOT blocks with fallback, HLE IOP services and a Rust renderer.

Read sources:
- https://github.com/skuza-oss/downhill-revived/blob/main/docs/BUILDING.md
- https://github.com/skuza-oss/downhill-revived/blob/main/port/runtime/vu0_micro.c
- https://github.com/skuza-oss/downhill-revived/blob/main/port/tools/vu1_aot.py
- https://github.com/skuza-oss/downhill-revived/blob/main/port/hle/iop.c

Lessons: small identified VU0 routines can be native while preserving operation/rounding order; use
high-level service implementations selectively. Do not copy its game-specific result-only register
contracts without proving TC3 callers and later VU programs cannot observe omitted state. Native
IOP replacements require callback/interrupt/completion/audio behavior, not zero-return stubs.

## ICO

Build compiles decompiled C game modules directly. Live renderer's mesh recording replaces VU programs
with shader families, alongside CPU VU references. Mesh registry builds from VIF payloads; skinning,
lighting and particles have native shader paths. Separate submit/present thread measures waits and
preserves frame-slot ownership. Headless/reference builds retain different packet/test paths.

Read sources:
- https://github.com/nathanialf/ico-pc/blob/main/CMakeLists.txt
- https://github.com/nathanialf/ico-pc/blob/main/ico2/seki/src/MicroCode.c
- https://github.com/nathanialf/ico-pc/blob/main/port/render/rd_mesh.c
- https://github.com/nathanialf/ico-pc/blob/main/port/shaders/CMakeLists.txt
- https://github.com/nathanialf/ico-pc/blob/main/port/render/rd_submit_thread.c

Lesson: preserve a CPU semantic reference while replacing one recognized geometry family with GPU
work. This is a later architectural candidate for TC3, not an inference that our current Vulkan path
already offloads VU skinning/lighting. Current TC3 GPU consumes already-processed GS primitives.

## Recommended next sequence (research conclusions, no implementation this session)

1. Profile VU0 entry counts/cost and compiled/interpreted VU1 coverage separately. Shared interpreter
function names alone cannot identify unit or native coverage. Select one dominant VU0 program.
2. Prototype AOT VU0 with compile-time pipeline scheduling, exact arithmetic, code identity guards,
interpreter fallback and full state/memory/cycle comparison. Preserve TC3 budget/resume boundaries.
3. For hottest VU1 program, prove clean operand lanes and specialize scheduling/flags. First compare
an analysis-disabled generated control with interpreter, then analysis-enabled with that control.
4. Measure GS producer mutex/allocator time directly. Improve whole-packet batching and immutable
ownership rather than adding speculative GPU or game-thread waits. Worker/threading changes must
preserve ordered snapshots, VU stores and DMA completion.
5. If CPU limits remain, prototype native mesh/shader processing for one known draw family from VIF
payloads, preserving a reference. This is a deliberate higher-level port step requiring comparison.
6. Consider HLE services/EE accounting only where profile justifies them. Do not port another engine,
switch APIs or import a runtime wholesale based on reported FPS. Different games/workloads/hardware
and differing timing/fidelity policies prevent a defensible multiplier estimate.
