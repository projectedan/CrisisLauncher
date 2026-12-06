// VR (started 2026-12-03): the game's picture on a virtual screen in a headset, a VR controller as the gun.
// tc3_vr.cpp has how it is put together and what is done so far.
#pragma once

// Called on the renderer's thread before the renderer is made (Vulkan only), with the window's size. With TC3_VR=1
// and a headset there: makes the texture the renderer is to copy each frame shown into and starts the headset's own
// thread (the screen, the guns). With TC3_VR_SHARE_TEST=<seconds>: only that texture, saved to a file after that
// long (no headset). Without either, or with no headset, it does nothing and the game runs as before.
void tc3VrBeforeRenderer(void* window, int width, int height);
// The game's window as given above, once a headset session has been started; null otherwise. (The Quick Menu's QUIT
// GAME closes this one: with a headset on, the window in front may be another program's.)
void* tc3VrWindow();
// Called by the renderer's thread each time it has shown a picture (SMOOTH MOTION needs to know when).
void tc3VrFrameShown();

// The gun hand as the game's gun (tc3_guncon.cpp). `on`: it points at the screen, at u, v (0..1 across and down the
// picture); otherwise it points away. `buttons`: what that hand holds (kTc3Vr...). Returns false when no headset
// session is running or the gun hand is not tracked: then the other devices play as usual.
enum : unsigned { kTc3VrTrigger = 1, kTc3VrGrip = 2, kTc3VrLow = 4 /* A or X */, kTc3VrHigh = 8 /* B or Y */, kTc3VrClick = 16 /* the thumbstick pressed in */,
                  kTc3VrUp = 32, kTc3VrDown = 64, kTc3VrLeft = 128, kTc3VrRight = 256, kTc3VrMenuButton = 512 /* the left controller's menu button */ };
struct Tc3VrGun { bool on = false; double u = 0.5, v = 0.5; unsigned buttons = 0; };
bool tc3VrGun(Tc3VrGun& gun);
// The other hand as the second gun: true only while the above is and VR's DOUBLE GUN is on.
bool tc3VrGun2(Tc3VrGun& gun);
// A headset session is showing the game (the headset is worn), or the test gun stands in for one: the Quick Menu is
// then the VR one and only the VR controllers play.
bool tc3VrActive();
// The headset's refresh rate, rounded (0: not known yet). For the VR tab's 120 Hz advice.
int tc3VrRate();
// The Quick Menu holds a slider (top, bottom: its row as fractions of the picture's height). While it does, that
// strip of the picture stays where it was in the room and the gun is aimed against the screen as it was, so the
// knob stays under the aim while the screen itself changes behind it. `held` false: back to one screen.
void tc3VrHold(bool held, double top, double bottom);
// RECENTER VIEW (the Quick Menu's VR tab, or the thumbstick held in for a second): the screen moves to straight ahead
// of where the player looks now, at their eyes' height. Taken up by the headset's next frame.
void tc3VrRecenter();
