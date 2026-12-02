# Design: the display as the game's clock

Status (2026-11-16): **part 3, the early send, is built and is the default on Vulkan; Project.Edan judged it in play
("definitely felt a bit smoother") and is content to stop there.** Parts 1 and 2 were measured and are not
needed for that result; they are not built into the default. See "Revision after the first self-test" and
"Result of part 3" below. The text above those sections is the proposal as first written.

## The problem, as measured

In smoke-heavy scenes the picture looks as if it runs at half rate, and there are small drops, while the game's
own frame graph is smooth.

- The game is on time. In every recording it produced 60 new pictures a second, each drawn into a fresh buffer,
  each handed to the renderer within 0.3 ms of the same point (`logs\incidents\`, runs one to four).
- The fault is after the hand-over. PresentMon on real borderless play (run six, 6 minutes): pictures reached the
  screen either 5.8 ms after the present call (78%) or 13.9 ms after it (20.5%), one 120 Hz refresh apart. About
  6% of pictures were held for 1 or 3 refreshes instead of 2; in the worst four seconds, half of them.
- Which of the two a picture gets depends on the graphics card's time for that frame: under 4 ms it makes the
  next refresh, over 5 ms it misses. Smoke frames cost about 5 ms at 4x, so they flip between the two.

## Why this game and not others

An ordinary PC game asks the display for a picture slot and fills it. The display is the clock.

Here there are two clocks. The PS2 game runs on a 60 Hz timer in the runtime (`EeScheduler.cpp`, a VBlank event
every 16,667 us). Pictures are finished on that timer and sent to the display without display sync. Since
2026-11-14 the timer is steered so that it falls at a fixed point of the display's refresh (`displayLockSteer`,
within about 6 us), which removed the slow drift. It did not remove the cause: the picture is still thrown at the
display, and whether it lands before or after a refresh is decided by how long the last steps take.

Today's timeline for one picture, on a 120 Hz display (refreshes 8.33 ms apart):

| Moment | What happens |
|---|---|
| tick N | the game reads the pad and starts building the frame |
| during tick N | the game thread builds the list (3-11 ms), then the draw worker turns it into GS drawing (3-9 ms) |
| tick N+1, 2.5 ms after a refresh | the finished picture is handed to the renderer and presented at once, unsynchronised |
| 5.8 ms later, the next refresh | the picture is shown, **if** the graphics card finished it in time; otherwise one refresh later |

So from pad to screen is 22.5 ms when everything fits, and the last step has a hard 5.8 ms window with nothing
guarding it.

## What was tried, and what each attempt showed

| Attempt | Result |
|---|---|
| Hand over earlier in the refresh (`early`, phase 0.1) | Late pictures 20% -> 7%, but still 6% held unevenly: a second cause remained. Reverted. |
| Renderer's own window + NVIDIA "layered on DXGI" (`child`) | The compositor's copy path became a direct flip. Graphics-card time rose to about 5 ms, on the line; more skipping. |
| Direct3D 11 + own window + queued presents (`d3d`) | Run nine: once the renderer's pacer settled, **five minutes with every picture held exactly two refreshes**. But 14-22 ms to the screen instead of 6. |
| Queue of one, and a rhythm correction inside the renderer | Run ten: the pacer classified the display as variable for most of a minute and fell back to an unsynchronised mode. Taken out again. |

What these establish:

1. Presenting **with display sync on the direct path** gives perfectly even pictures. Run nine is the proof.
2. The renderer's own pacer is the wrong owner of the timing here. It was built for a game on a 59.94 Hz clock
   with no display lock; it guesses what the display is, and its queued mode keeps a hidden state (which of two
   refreshes the pictures go up on) that our side cannot see.
3. Every fix that only moved a deadline exposed the next deadline.

## The design

Three parts. Each is useful without the next, and each can be switched off.

### Part 1. Every picture is presented with display sync, on the direct path

- **Windows:** Direct3D 11 through the bridge, into the renderer's own child window (`TC3_GS_CHILD_WINDOW`), in
  FIFO mode. Measured in run nine: "Independent Flip" for 25,780 of 25,782 presents, on NVIDIA, with no driver
  setting. Direct3D uses the same path on AMD and Intel.
- **SteamOS (BC250) through Proton:** unchanged for now; gamescope presents differently and this problem has not
  been reported there. To be checked, not assumed.
- With display sync, a picture that is ready before a refresh is shown at that refresh. One that is not is shown
  at the next. Nothing is ever shown for part of a refresh, so there is no tearing.

### Part 2. Our side decides which refresh, and the renderer's pacer is switched off

The bridge's pacer is turned off for this path (`RRV_PCSX2_GS_PRESENT_PACING=0`; the present then uses a sync
interval of 1 and nothing else). A sync interval of 1 has no memory: the picture goes up at the first refresh
after the graphics card has finished it. So the only thing that decides the refresh is **when our side makes the
present call**, and that is already ours: `tc3_gs_pcsx2.cpp` holds each field and releases it.

The rule:

- Each game tick is tied to a display refresh (the lock already does this).
- The picture of tick N has one **target refresh**, a fixed number of refreshes after the tick.
- The present call is made inside the one refresh interval that precedes the target, never earlier.
  A picture that is ready early waits. This is what prevents a 1-refresh hold.
- A picture that is not ready by its target goes up one refresh late and is counted. That is one visible hitch,
  the same cost as today, and it cannot disturb the pictures after it.

With the target set where it is today (the refresh 5.8 ms after the hand-over), the pad-to-screen time is
unchanged: 22.5 ms. **No latency is added.** The target is one constant; it is not buried in a queue.

### Part 3. The graphics card starts before the hand-over

Today the graphics card appears to start a frame's work only when the picture is presented, so its whole cost has
to fit in the 5.8 ms window. That is why 5 ms is the line. (This is inferred from the measurements, not yet read
in the renderer's code. It must be confirmed first.)

The draw worker finishes a frame's drawing several milliseconds before the hand-over. If the renderer is told to
send that drawing to the graphics card at that moment, the card works during the wait, and at the hand-over only
the flip is left. This needs one small addition to the bridge: a "send what you have" call. It is the only bridge
change in the design.

With parts 2 and 3 together, the window that smoke frames miss today stops being the graphics card's budget.

### Displays that are not 120 Hz

| Display | Behaviour |
|---|---|
| 60 Hz | one refresh per picture; the target is the next refresh |
| 120, 180, 240 Hz | as described, 2, 3 or 4 refreshes per picture |
| variable refresh (G-Sync, FreeSync) | present when ready; the display follows the game |
| any other fixed rate (144, 165 Hz) | cannot be even by nature (60 does not divide them); keep today's free-running clock and say so in the README |

The first three are decided from the display's reported rate when the renderer starts, not guessed while running.

## What it does not touch

- **The game's code, the draw path and the fast paths.** Everything up to the hand-over is as it is.
- **Sound.** In-game sound is clocked by the audio device, not by the game's timer (`tc3_spu2_pcsx2.cpp`), and
  the game clock is already locked to the display today. Nothing changes for it.
- **The normal Vulkan launch**, until a stage has been confirmed and made the default.

## Risks and knock-on effects

| Risk | How it is contained |
|---|---|
| Input through the child window (mouse aim, Quick Menu) | Already played in runs eight to ten without a report of trouble; to be asked directly. |
| Direct3D draws something differently from Vulkan | Same PCSX2 renderer core; a side-by-side picture check before it becomes the default. |
| Quick Menu options (V-SYNC, resolution, window mode) on Direct3D | Each checked once; a resolution change restarts the renderer and must keep the settings. |
| 30-frame sections, movies, loading screens | The rule is per game tick, so a picture every other tick simply stays up. To be checked with PresentMon. |
| The present call blocking the renderer thread | The call is made inside the last refresh interval, so it can block for less than one refresh, on the renderer thread only. Measured before anything else. |
| The bridge DLL | Unchanged in stages 1 and 2. One added call in stage 3, kept as a patch file; the previous DLL kept beside it. |
| Proton | Stage 4, on the BC250, before any release. |

## How it would be built

One stage at a time. Each stage sits behind a launcher word until confirmed, and the default launch does not
change until Project.Edan says so.

0. **A self-test that does not need playing.** One command that runs the attract demo in the foreground for a
   minute per configuration with PresentMon recording, then closes itself. Background runs cannot measure this
   (the display's counters barely update for a background window), and long play sessions should not be spent
   on it. Everything below is judged with this first.
1. **Part 1 as it stands** (`d3d`), with the pacer off: establishes the baseline for display-synced presents with
   no pacing at all.
2. **Part 2**, the present gate. Pass mark: in the self-test, every picture held two refreshes and present-to-screen
   at the 5.8 ms floor, steady.
3. **Part 3**, the early send, after its premise is confirmed in the renderer's code. Pass mark: frames with
   5-7 ms of graphics-card time still make their refresh.
4. **One play check** of a smoke scene by Project.Edan, then the BC250, then the default.

## Revision after the first self-test (2026-11-16 02:00)

The self-test ran in the foreground, borderless, attract demo at 4x, 50 measured seconds per configuration
(`logs\selftest\20261116_020046\`):

| Configuration | Held 2 refreshes | To the screen, median (95%) | Graphics-card time | Path |
|---|---|---|---|---|
| Vulkan (normal launch) | 96.5% | 5.6 ms (13.9) | 3.9 ms | composed copy |
| Direct3D, pacer on | 91.8% | 5.8 ms (12.5) | 5.3 ms | direct flip |
| Direct3D, pacer off (stage 1) | 86.7% | 5.7 ms (14.1) | 5.4 ms | direct flip |

What this changes:

- **Stage 1 alone is not an improvement.** Plain display-synced Direct3D has the same two delays as Vulkan, 5.8 and
  14.1 ms, and more pictures on the wrong side, because the same scene costs the graphics card about 5.4 ms on
  Direct3D against 3.9 ms on Vulkan: right on the line.
- **The renderer's pacer is unusable on this display.** It measured the 120 Hz display as 240 Hz and as variable
  by turns. Part 2's decision to switch it off stands.
- **Part 2's gate has nothing to do at today's hand-over.** With a sync interval of 1 and the hand-over where it
  is, a picture is never early; it is only ever late. The gate matters only once pictures can be ready early.
- **Part 3 is the piece everything depends on, and its premise is now confirmed for Vulkan in the renderer's
  source:** PCSX2's Vulkan device records a frame's drawing into one command buffer and submits it to the
  graphics card at the present (`GSDeviceVK::EndPresent` -> `SubmitCommandBuffer`). So the card's whole time for
  the frame falls after the hand-over, inside the 5.8 ms window. For Direct3D it is the driver's choice when
  queued drawing is sent; the measurements say much of it also falls after the present.

Proposed new order: **part 3 first** (the early send, one added bridge call, for both renderers), judged with
the self-test on Vulkan and on plain Direct3D; then choose the renderer from those rows; part 2 only if pictures
then turn up early. The self-test needs a heavier scene added (replayed smoke frames) so that the 5-7 ms case is
in it.

## Result of part 3, the early send (2026-11-16 02:20 and 02:29)

Foreground self-tests, borderless, 4x, 50 measured seconds per row. "Smoke" replays the saved frames of the
scene that dropped pictures in play.

| Scene | Configuration | Held 2 refreshes | To the screen, median (95%) |
|---|---|---|---|
| demo | Vulkan | 97.2% | 5.6 ms (13.9) |
| demo | Vulkan, early send | 98.8% | 5.6 ms (5.7) |
| demo | Direct3D | 99.6% | 10.0 ms (10.6) |
| demo | Direct3D, early send | 99.2% | 5.2 ms (5.8) |
| smoke | Vulkan | **81.9%** | 5.6 ms (14.0) |
| smoke | Vulkan, early send | **96.5%** | 5.6 ms (5.7) |
| smoke | Direct3D | 98.5% | 9.2 ms (10.9) |
| smoke | Direct3D, early send | 96.3% | 5.2 ms (9.3) |

- The self-test's smoke scene reproduces the fault on the normal launch: 18% of pictures held for 1 or 3 refreshes.
- The early send takes that to 3.5% on Vulkan with the delay unchanged and the late tail gone.
- Direct3D is not clearly better than Vulkan with the early send, and without it it adds about 4 ms. So the
  renderer does not need to change: **Vulkan with the early send** is the simplest configuration that works, with
  no new window, no driver setting and no display sync.
- Rows differ by a few points from run to run (one sample each); the size of the smoke result is well outside that.
- What is left (3.5%) has not been split between frames that still need over 5.8 ms after the hand-over and the
  compositor's own unevenness.

Launcher word for a play check: `play_current.bat gun send`. Not the default until Project.Edan has judged a smoke
scene with it.

## Open questions, to answer before stage 2

- Where the display's refresh times come from. Today: the compositor's timing information. Alternatives that read
  the display itself exist; which is steadiest in borderless is to be measured in the self-test.
- Whether the graphics card really starts only at the present (part 3's premise).
- How late before a refresh a display-synced present can be made and still catch it (the size of the gate).
- Whether a second display at another rate affects any of this once the picture is on the direct path. Run nine
  suggests not.
