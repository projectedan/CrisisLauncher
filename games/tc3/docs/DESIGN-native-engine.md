# Native engine plan: what is still emulation, and what replaces it

Written 2026-11-28 after the user asked for a look at the ports' whole structure ("these are originally PS2 games ...
natively reimplementing as much of the game to modern hardware as possible"). It applies to Time Crisis 3, Time Crisis
II and Crisis Zone, which share the engine; the numbers are Time Crisis 3's.

## 1. Where a frame goes today (measured)

The user's play session 20261128_092342 (Stage 1 to the motorbikes, machine gun, exe 09:08), heavy stretch 205-255 s.
Game thread from the session sampler (`tools\profile_session.py`), grouped by layer; the other threads from the frame
trace and the renderer's own log.

| Thread | Layer | ms a frame |
|---|---|---|
| Game | the recompiled game code itself | 1.35 |
| Game | memory access through the runtime (scratchpad, IO, address translation) | 0.55 |
| Game | IOP emulation (the sound driver and IO modules, interpreted) | 0.51 |
| Game | VU0 programs (skinning, hit test) | 0.42 |
| Game | scheduler, checkpoints, call dispatch | 0.41 |
| Game | copying the frame's drawing data out of game memory (DMA gather) | 0.41 |
| Game | SPU2 sound mixing | 0.19 |
| Game | movie decoding, other | 0.31 |
| Game | **total busy** (idle 12.5) | **4.2** (worst frame 7.5) |
| Drawing | VIF1 / VU1: every vertex transformed on the CPU into GS packets | **5.8** median, 7.6 worst |
| Renderer | PCSX2's GS turning those packets back into GPU draws | 1.9 median, 2.8 worst |

Two facts stand out. The game's own code is a third of the game thread; two thirds is the runtime around it. And the
largest single cost in the port is the drawing thread, whose whole job is to do on the CPU what a vertex shader does,
so that a GS emulator can then undo the packaging.

The frame's critical path is game work followed by drawing (the list is sent as soon as it is built and the VSync
waits for it: the lowest latency, and the user has ruled out trading latency). So the frame is 4-7.5 ms + 6-7.6 ms.

## 2. What the best native ports do (research, with sources)

- **OpenGOAL (Jak, PS2)** is the closest model: it intercepts above VU1. The game still builds its DMA chain; each
  kind of geometry has a native GPU renderer that takes the pre-transform vertices, matrices and GS state out of the
  chain and draws with its own shaders. A small GIF interpreter ("DirectRenderer") handles the CPU-built 2D. Textures
  are converted once and looked up by address. https://opengoal.dev/docs/porting-info/graphics
- **The Ace Combat 5 static recompilation (PS2, Vulkan)** proves the hybrid: the 3D scene native, menus and uncovered
  effects still through an emulated GS. https://github.com/sal063/Ace-Combat-5-Static-recompilation
- **No project translates VU1 microprograms to shaders generically.** What works is per-program replacement: identify
  the microprogram, hand the GPU its inputs, write its shader by hand. Known obstacles: the programs clip by setting
  a per-vertex "do not draw" bit (so strips must become indexed triangles on the CPU), and VU float rules differ
  from IEEE.
- **Sound / IO**: OpenGOAL replaced the IOP side at the RPC boundary with a native rewrite of the game's sound driver,
  per game, and reports it as a long-standing source of bugs. PS2Recomp (our base) runs the original modules on an
  interpreted R3000.
- **CPU**: XenonRecomp and N64Recomp generate code with no program counter, no cycle counter, direct C calls, guest
  registers as C++ locals ("several ms a frame" in Unleashed Recompiled) and memory as base pointer + address.
  https://github.com/hedge-dev/XenonRecomp https://github.com/N64Recomp/N64Recomp

## 3. The plan, by size of prize

### A. Native geometry: the vertex work moves to the GPU (the drawing thread's 6-7.6 ms)

Today: game list -> VIF1 unpack -> VU1 program on the CPU (per vertex: two matrix transforms, a divide, clip flags,
fixed-point conversion) -> GS packet -> PCSX2 GS parses the packet -> GPU draw.

Native: game list -> per batch, the vertex streams as they are (positions, texture coordinates, colours, normals) plus
the matrices and the GS state -> one GPU draw whose vertex shader is the program. Nothing per vertex on the CPU.

- The draw path (`tc3_dl.cpp`) already recognises the batches of the two programs that carry 83-100% of a frame's
  batches (program 31, the lit program 23) and already has their inputs in hand. It is the interception point.
- The renderer stays PCSX2's GS for everything else (menus, effects, the long tail of programs): the hybrid Ace
  Combat 5 uses. We build the bridge DLL ourselves, so it gains one entry: "draw these raw vertices with this matrix
  under the current GS state", implemented as a vertex-shader variant inside PCSX2's hardware renderer so textures,
  blending, alpha test and the render-target cache stay PCSX2's.
- What changes for the picture: the console drops a whole triangle when one of its corners is outside the clip
  volume; the GPU clips it properly. Triangles at the screen edge and near the camera will be drawn where the
  console showed gaps. That is better, not identical, so this track cannot be checked byte for byte: it needs image
  comparison against today's renderer and the user's eyes.
- The hard part is PCSX2's renderer needing the extent of each draw on the CPU (for its texture and target caches).
  The batch's bounding box through the matrix gives a conservative one.

**Ceiling test, 2026-11-28** (real play, scripted Stage 1 opening scene, the drawing thread's median ms a frame):
as it is 3.16; with no per-vertex work in the two emitters 1.86; with no packets sent from the draw path either
1.19. So the vertex work is 41% and the packets' way to the GS 21%: this track's ceiling is about 2 ms of 3.16
there, less what the raw streams cost to hand over. The remaining 38% is walking and unpacking the VIF stream,
which this track does not remove (pre-extracted meshes, as OpenGOAL does for static geometry, would). The heavy
scenes were not measured this way.

**What reading PCSX2 showed, 2026-11-28.** Its hardware renderer needs every draw's vertices on the CPU: the draw
logic (`GSRendererHW.cpp`, 11,373 lines) uses the vertex trace and the draw rectangle 445 times, for its texture
and target caches, scissoring and game-specific detections. A vertex-shader transform inside it needs
conservative bounds for all of that, which is a fork of the renderer; the alternative is a renderer of our own
for the 3D scene that shares targets with PCSX2 for the rest. Both are weeks of work, not a prototype.

**Done instead, bit-exact:** the main program's emitter works on eight vertices at once, with exactness decided
by a range check of its inputs. Drawing in real play 3.22 -> 2.86 ms a frame; all 350 bench frames match the
reference. That is 0.36 of this program's ~1.1 ms ceiling: the rest is per batch, not per vertex.

### B. The game thread's runtime (2.8 ms around 1.35 ms of game code)

In order of prize, each independent:

1. **The IOP modules recompiled, not interpreted (0.51 ms).** The same static recompilation the EE code got, applied
   to the game's own IOP modules: mechanical, per game, no rewrite of a sound driver. The interpreter stays as the
   fallback for anything not recompiled.
2. **Direct memory (0.55 ms).** *First part done 2026-11-28: the scratchpad read and written in place by the access
   macros. A normal frame's game work 3.2 -> 2.7 ms on the scripted Stage 1 route, the attract dump byte-identical.*
   The rest: one 4 GB reservation with RAM, its mirrors and the scratchpad mapped where the guest
   expects them; every access is base + address. Only hardware registers keep a check. The access macros are in one
   header, so the game code is regenerated by a rebuild.
3. ~~No copy of the drawing data (0.41 ms).~~ **Dropped 2026-11-28 on reading the code.** The list is not one
   buffer: it is a chain of pieces scattered through memory, and the copy is what puts them in order. Moving the
   walk to the drawing thread does not shorten the frame (the two run one after the other), and removing it means
   a VIF reader that takes split input, for at most 0.41 ms.
4. **Calls and checkpoints (0.41 ms).** Direct C calls between recompiled functions, the checkpoint only on loop back
   edges, cycles charged per block.
5. **Guest registers as locals** (XenonRecomp's largest win). A recompiler change; the gain here is unknown until tried.

### C. Sound mixing and movies

Small (0.3 ms together) and already native enough. Not planned.

## 4. How this plan treats my estimates

My estimates on this project have been wrong more often than right, usually high and twice in the wrong direction
(threaded drawing; staging GS packets). Today a "0.5-0.7 ms" target turned out to be mostly a measuring artifact:
the heavy-frame replay runs through empty VU1 program memory a few times a frame (about 7,600 interpreted pairs a
frame) and real play does not (none in a scripted Stage 1 run with the same counter). So:

- **No estimate in section 3 is a promise.** The figures are today's measured cost of each layer, which is the most
  a replacement can return, never what it will return.
- **Each track starts with a ceiling test in real play, not a build:** take the work out crudely (for A: the draw
  path writing no vertices; for B1: the IOP paused in a scene that needs no sound events; for B3: the copy skipped
  on a frame that is then not drawn) and read the frame trace. If the ceiling is under 1 ms on the critical path,
  the track is dropped before any code is written.
- **Replay timings are for comparing two builds only.** Absolute figures come from play sessions.
- **One track at a time, behind a switch, with its own check:** byte-identical streams where the output is meant
  to be the same (B1-B5), image comparison plus the user's eyes where it is meant to be better (A).

## 5. Order

1. B2 (direct memory): small, mechanical, byte-identical, on the critical path. (B3 dropped.) Both were under the
   1 ms ceiling rule of section 4; B2 went ahead because it cost one header and a rebuild, B3 did not because it
   cost a new VIF reader. The rule is ceiling against cost, not ceiling alone.
2. The ceiling test for A, then A for program 31 alone in one scene, shown to the user before going further.
3. B1 (IOP recompiled).
4. B4, B5 with the recompiler.

Moving the remaining 16% of batches to hand-written emitters (asked for on 2026-11-28) is not on this list: measured
without the replay artifact, the compiled programs under them cost 0.35-0.47 ms a heavy frame in all, and A replaces
that path anyway.
