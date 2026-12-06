@echo off
rem Normal play (your own input, nothing skipped) with the settings under test on 2026-11-13:
rem PCSX2 renderer at 4x, the speed switches, the native vertex program, the movie fixes (all 36 pictures of
rem each clip, even picture timing across clips, clips decoded as they play) and in-game sound through PCSX2's
rem SPU2 core (tools\build_pcsx2_spu2.bat builds its DLL).
rem On by default since 2026-11-14 (a session without them spiked to 22 ms in Stage 1): the rebuilt draw path
rem (TC3_DL=1), drawing handed to the renderer as it is made (TC3_GS_FLUSH_KB=256) and the sound processor stepped
rem in chunks (TC3_IOP_QUANTUM=4096). The old words rebuild, even and iop are still accepted and change nothing.
rem   play_current.bat norebuild  without the rebuilt draw path
rem   play_current.bat noeven     without the even hand-over to the renderer
rem   play_current.bat noiop      sound processor stepped as the original runtime does
rem   play_current.bat check      a gameplay test session: the fast paths compute their results and the original code
rem                               runs as well, every difference and every vertex-program pair still interpreted is
rem                               counted, and frame timings are logged (logs\play.err.log, logs\play.trace.txt,
rem                               logs\vu_interpreted_profile.txt). Slower than normal play: it is for finding faults.
rem   play_current.bat noearly    without the early drawing (on by default since 2026-11-14: each frame's drawing list is
rem                               sent for drawing as soon as the game has built it, one frame less from pad to picture)
rem   play_current.bat nomovie  without the movie fixes
rem The pretend GunCon 2 is the default since 2026-11-27 (the user: it works with pads, mice and Wii Remotes); the
rem word gun is still accepted and changes nothing.
rem   play_current.bat pad        DEPRECATED: the game's own controller support instead of the pretend gun (TC3_GUNCON=0)
rem The pretend GunCon 2 (TC3_GUNCON=1), first a trial on 2026-11-15, aimed with the mouse, a pad or a Wii Remote. Left button
rem                               trigger, right button or Space the action button (A), WASD the
rem                               gun's d-pad, Esc Start (Esc no longer closes the window), Tab Select. The game's calibration at boot is answered
rem                               automatically (TC3_GUNCON_AUTOCAL=0 to do it yourself). A red crosshair is drawn in
rem                               the picture and the Windows pointer hidden (nocrosshair: the pointer instead).
rem   play_current.bat gun trail  the crosshair leaves a short streak when it moves quickly (TC3_CROSSHAIR_TRAIL=1)
rem   play_current.bat gun aimtrace  logs which device has the aim and why it changed, the gyroscope's readings once
rem                               a second, and F7 as a mark ("it happened now"), with the PC's clock (logs\play.err.log);
rem                               each F7 also writes every aim update of the 5 s before it to logs\aim_f7_<time>.txt
rem                               and every controller-reader pass (gap, gyro rates) to logs\aim_f7_<time>_gyro.txt
rem   play_current.bat nolock     without the display lock (on by default since 2026-11-14: the game's VSync follows
rem                               the display's refresh, TC3_VSYNC_LOCK=1, so pictures no longer drift across refreshes;
rem                               the old word lock is accepted and changes nothing)
rem   play_current.bat nosound    without in-game sound (movie sound only, as before)
rem Arguments can be combined, in any order.
setlocal
rem this file's folder, taken before the arguments are shifted (a plain shift moves %0 as well)
set HERE=%~dp0
rem TC3_MOVIE_AUDIO_NTSC=1 (2026-11-14): the movie's sound is played 0.1% fast, as its pictures are (60.00 against the
rem console's 59.94 a second), so the sound of the last clips is no longer cut up.
set MOVIE=,TC3_MPEG_LAZY=1,TC3_MPEG_OPEN_GOP=1,TC3_MPEG_CLIP_GRID=1,TC3_MOVIE_AUDIO_NTSC=1
set SOUND=1
set SAFE=
set SCALE=4
set DL=
rem Time Crisis II: Time Crisis 3's rebuilt draw path and hand-written vertex program are off (they recognise that
rem game's own vertex programs; nothing here has been checked against them).
set REBUILD=
set EVEN=,TC3_GS_FLUSH_KB=256
set IOP=,TC3_IOP_QUANTUM=4096
set LOCK=,TC3_VSYNC_LOCK=1
set SEND=,TC3_GS_EARLY_SEND=1
set GUN=,TC3_GUNCON=1
set CHECK=
set SESSION=
set WIIFLIP=
set RECPROFILE=
set RENDERER=vulkan
:args
if "%~1"=="" goto run
rem native (test, 2026-11-16): the renderer's plain field mode at the console's own size, as stock PCSX2 at 1x: none
rem of the full-frame mode's upscaling and its Ridge Racer V / Time Crisis 3 fixes (half-pixel offset 5, rounded
rem sprites). Stock PCSX2 draws this game correctly; if the popping, white-out and glass are right here too, the
rem fault is in the full-frame mode or its fixes. (PCSX2's own fix for this game is nativeScaling 1.)
if /i "%~1"=="native" set SCALE=0
rem nodefer (test, 2026-11-16): VU0 programs run at the moment the game starts them (TC3_VU0_DEFER=0), not deferred
rem to the next point the game waits for VU0. The main menu's sprites break with it (dots and lines, as before the
rem menu fix); the test is whether the stage's popping (objects missing for 4-6 frames) goes away.
if /i "%~1"=="nodefer" set DL=%DL%,TC3_VU0_DEFER=0
if /i "%~1"=="nomovie" set MOVIE=
if /i "%~1"=="nosound" set SOUND=
if /i "%~1"=="norebuild" set REBUILD=
if /i "%~1"=="noeven" set EVEN=
if /i "%~1"=="noiop" set IOP=
if /i "%~1"=="nolock" set LOCK=
if /i "%~1"=="gun" set GUN=,TC3_GUNCON=1
if /i "%~1"=="pad" set GUN=,TC3_GUNCON=0
if /i "%~1"=="trail" set DL=%DL%,TC3_CROSSHAIR_TRAIL=1
if /i "%~1"=="aimtrace" set DL=%DL%,TC3_AIM_TRACE=1
if /i "%~1"=="nocrosshair" set DL=%DL%,TC3_CROSSHAIR=0
if /i "%~1"=="noearly" set DL=%DL%,TC3_EARLY_KICK=0
if /i "%~1"=="mctrace" set DL=%DL%,TC3_MC_TRACE=1
rem Blending accuracy (2026-11-28): PCSX2's own setting, for a comparison. The bridge runs PCSX2's default, Basic (1).
rem   blend2 Medium, blend3 High, blend4 Full, blend5 Maximum (RRV_PCSX2_GS_BLEND). Higher levels cost graphics-card
rem   time and may hitch the first time a scene is seen (new shaders); logs\play.err.log says "blending accuracy".
rem Since 2026-11-29 the default is High (3), set in tools\run_pcsx2_gs.ps1; blend1 = Basic, as before.
if /i "%~1"=="blend1" set DL=%DL%,RRV_PCSX2_GS_BLEND=1
if /i "%~1"=="blend2" set DL=%DL%,RRV_PCSX2_GS_BLEND=2
if /i "%~1"=="blend3" set DL=%DL%,RRV_PCSX2_GS_BLEND=3
if /i "%~1"=="blend4" set DL=%DL%,RRV_PCSX2_GS_BLEND=4
if /i "%~1"=="blend5" set DL=%DL%,RRV_PCSX2_GS_BLEND=5
rem testsave (test, 2026-11-24): the memory card from saves_test instead of saves (your own saves untouched), e.g. a
rem downloaded save unpacked with E:\Download\Porting\tools\max_to_card.py, to reach later parts of the game quickly.
if /i "%~1"=="testsave" set DL=%DL%,TC3_SAVES=%HERE%..\saves_test
rem vr (test, 2026-12-03): the picture on a virtual screen in a headset (OpenXR; src\game\tc3_vr.cpp). Needs
rem openxr_loader.dll beside the exe (copied by hand from E:\Download\Porting\tools\downloads\openxr\sdk\x64\bin).
if /i "%~1"=="vr" set DL=%DL%,TC3_VR=1
rem vrscene: in VR, the screen drawn into the eyes' pictures with the guns (a test: under SteamVR the guns showed behind it)
if /i "%~1"=="vrscene" set DL=%DL%,TC3_VR_SCREEN_IN_SCENE=1
rem Renderer settings against PCSX2's for this game (test, 2026-11-26; E:\Download\Porting\tools\gamedb_check.py
rem SLUS-20219 <log> lists them). One word each, for a comparison.
rem   preload0     textures preloaded in pieces, as before 2026-11-26 (now whole: PCSX2's default 2; with 0 Crisis
rem                Zone showed patches of other textures on a boss)
rem   hpo0         no half-pixel offset in the upscaled picture (PCSX2's default 0; ours 5, Time Crisis 3's)
rem   nativescale  native scaling 1 (PCSX2's game database entry for this game: "fixes post-processing"; ours 0)
if /i "%~1"=="preload0" set DL=%DL%,TC3_PCSX2_GS_PRELOAD=0
if /i "%~1"=="hpo0" set DL=%DL%,RRV_PCSX2_GS_FULL_HPO=0
if /i "%~1"=="nativescale" set DL=%DL%,RRV_PCSX2_GS_FULL_NATIVE_SCALING=1
rem camtrace (test, 2026-11-16): the game's camera and the controller's state, one small record per frame, to
rem logs\camera_trace.bin (tools\camera_trace.py reads it): for finding the one-frame flicker.
if /i "%~1"=="camtrace" set DL=%DL%,TC3_CAMERA_TRACE=%HERE%..\logs\camera_trace.bin
rem ring (test, 2026-11-16): the last 300 frames' drawing lists are kept in memory (about 1.5 GB); F8 writes them to
rem logs\ring_<n>_<nnnn>.bin (the game stops for a few seconds while it writes). Press F8 just after seeing a fault.
if /i "%~1"=="ring" set DL=%DL%,TC3_VIF1_CHAIN_RING=300
rem cdtrace (test, 2026-11-16): every disc read to logs\cdread.txt, with the camera trace's clock (clock=), to line
rem reads up with the popping (tools\cd_vs_dips.py).
if /i "%~1"=="cdtrace" set DL=%DL%,TC3_CD_TRACE=1
rem frametrace (test, 2026-11-16): every frame's timing (when the drawing list went out, its work, the waits, the
rem gun's buttons) to logs\frame_trace.txt, about 10 KB a second: for the frame spike on gun shots.
if /i "%~1"=="frametrace" set DL=%DL%,TC3_VIF1_TRACE=%HERE%..\logs\frame_trace.txt
rem frameprofile (test, 2026-11-16): from 40 s to 220 s after start, samples the game thread and writes, at 220 s,
rem logs\profile_frames.txt: where frames over 20 ms spend their time against normal ones (tools\profile_frames.py).
rem For the extra work two frames after each gun shot. Keep playing past 220 s, or nothing is written.
if /i "%~1"=="frameprofile" set DL=%DL%,TC3_PROFILE=40:180,TC3_PROFILE_FRAMES=1
rem record (2026-11-17): frames for the drawing test bench (src\game\tc2_vif1_bench.cpp). Every two seconds the
rem frame whose drawing took longest is saved to logs\corpus\play (3-5 MB each: ten minutes of play is about 1.3 GB),
rem written by a thread of its own. The bench then replays them without the game. Frames add up over sessions.
if /i "%~1"=="record" if not exist "%HERE%..\logs\corpus\play" mkdir "%HERE%..\logs\corpus\play"
if /i "%~1"=="record" set DL=%DL%,TC3_VIF1_CORPUS=%HERE%..\logs\corpus\play,TC3_VIF1_CORPUS_EVERY=120
rem profile (2026-11-20): a profiling session for a later look. Normal play; everything goes to logs\sessions\(date and time):
rem every frame's timing, the flight recorder's incidents (with profiles and drawing data), VU0 code still interpreted,
rem a small picture of the game every 10 s, the build and the settings. Written by threads of their own, so the logging
rem does not cause stalls. This window waits until the game closes. tools\session_report.py reads a session.
if /i "%~1"=="profile" set SESSION=-Session
rem safe (test, 2026-11-16, Time Crisis II popping): every speed path off that was proven on Time Crisis 3 but never
rem on this game: no -Fast options, the vertex programs interpreted (not compiled), the VU0 program interpreted, and
rem the reference profile's fast paths off. Slow. If the popping is gone in this mode, one of them causes it.
rem   safedraw  only the drawing side's paths off (vertex programs interpreted, the profile's VIF/VU fast paths off)
rem   safegame  only the game side's: no -Fast options, the VU0 program interpreted
rem Measured in the first room, scripted: safe 10 frames a second.
if /i "%~1"=="safe" set SAFE=1
if /i "%~1"=="safedraw" set SAFE=draw
if /i "%~1"=="safegame" set SAFE=game
if /i "%~1"=="recprofile" set RECPROFILE=,TC3_REC_PROFILE=1
rem onethread (test, 2026-11-18): the drawing on one thread, as before. By default it uses several, chosen from the
rem machine's hardware threads (logs\play.err.log says how many: "[tc2:vif1-mt] ... drawing on").
if /i "%~1"=="onethread" set DL=%DL%,TC3_VIF1_THREADS=1
rem nosend: without the early send (on by default since 2026-11-16, docs\DESIGN-display-clock.md part 3: each frame's
rem drawing goes to the graphics card as soon as it is drawn, TC3_GS_EARLY_SEND=1, not at the hand-over. Self-test on
rem saved smoke frames, Vulkan: pictures held a wrong number of refreshes 18% -> 3.5%, the delay to the screen
rem unchanged; the user in play: "definitely felt a bit smoother"). The old word send is accepted and changes nothing.
if /i "%~1"=="nosend" set SEND=
rem child (trial, 2026-11-16): the renderer draws into a window of its own inside the game window (TC3_GS_CHILD_WINDOW=1),
rem so Windows can show the picture as a flip, not a composed copy. Needed with the NVIDIA setting "Vulkan/OpenGL
rem present method" = "Prefer layered on DXGI Swapchain" for ps2EntryRunner.exe (without this word that setting crashes
rem the game at start).
if /i "%~1"=="child" set DL=%DL%,TC3_GS_CHILD_WINDOW=1
rem d3d (trial, 2026-11-16): Direct3D 11 in place of Vulkan, drawing into the child window (without it Windows shows
rem Direct3D as a composed copy too) and presenting in FIFO mode, in which the renderer's present pacer works.
rem No driver setting is involved.   d3d mailbox: the unpaced mode, for comparison.
if /i "%~1"=="d3d" set RENDERER=d3d11
if /i "%~1"=="d3d" set DL=%DL%,TC3_GS_CHILD_WINDOW=1
if /i "%~1"=="mailbox" set DL=%DL%,TC3_GS_PCSX2_SYNC=mailbox
rem Wii Remote tests: wiilog writes the remote's buttons, camera dots and pointer to logs\play.err.log five times a
rem second; wiiflipx / wiiflipy turn the pointer's sideways / up-down direction round.
if /i "%~1"=="wiilog" set DL=%DL%,TC3_WIIMOTE_LOG=1
if /i "%~1"=="wiiflipx" set WIIFLIP=%WIIFLIP%x
if /i "%~1"=="wiiflipy" set WIIFLIP=%WIIFLIP%y
if /i "%~1"=="check" set CHECK=,TC3_DL_LIT=2,TC3_IPU_MEMO=2,TC3_VU0_DIRECT=2,TC3_VU_INTERPRETED_PROFILE=1,TC3_VIF1_TRACE=%HERE%..\logs\play.trace.txt
shift /1
goto args
:run
rem the check settings go last, so they win over the ones "rebuild" and the speed switches set
rem TC3_REC_PROFILE=0 (2026-11-16): the recorder no longer samples every thread for two seconds after an incident. In
rem play that sampling fell on the seconds after a hitch and further long frames (140-150 ms) turned up inside it.
rem   play_current.bat recprofile   with that sampling, for a test
if not defined RECPROFILE set RECPROFILE=,TC3_REC_PROFILE=0
set EXTRA=TC3_VU1_P31_NATIVE=0%MOVIE%%REBUILD%%EVEN%%IOP%%LOCK%%SEND%%GUN%%DL%%CHECK%%RECPROFILE%
rem TC3_VU0_MISS=1 (2026-11-17): a VU0 program that still runs in the slow interpreter (one not seen before) is
rem saved as logs\vu0_miss_<entry>_<hash>.bin at its 300th call and counted in the err log ("[tc3:vu0-miss]"), so
rem any play catches it; tools\generate_vu0.py makes it native. Costs nothing while every program is native.
set EXTRA=%EXTRA%,TC3_VU0_MISS=1
if defined WIIFLIP set EXTRA=%EXTRA%,TC3_WIIMOTE_FLIP=%WIIFLIP%
set SPU2=E:\Download\Porting\tools\downloads\fukami\build-tc3-pcsx2-spu2
if defined SOUND if exist "%SPU2%\tc3-pcsx2-spu2.dll" set EXTRA=%EXTRA%,TC3_SPU2_PCSX2=%SPU2%
set FAST=-Fast
if "%SAFE%"=="1" set FAST=
if "%SAFE%"=="game" set FAST=
if "%SAFE%"=="1" set EXTRA=%EXTRA%,TC3_VU0_NATIVE=0,TC3_VU0_DIRECT=0
if "%SAFE%"=="game" set EXTRA=%EXTRA%,TC3_VU0_NATIVE=0,TC3_VU0_DIRECT=0
if "%SAFE%"=="1" set EXTRA=%EXTRA%,TC3_VU1_COMPILED=0,TC3_VU_SPARSE=0,TC3_VU1_EXTENDED=0,TC3_VIF_UNPACK_FAST=0,TC3_VU1_READY_PROOF=0,TC3_VU_DECODE_REUSE=0
if "%SAFE%"=="draw" set EXTRA=%EXTRA%,TC3_VU1_COMPILED=0,TC3_VU_SPARSE=0,TC3_VU1_EXTENDED=0,TC3_VIF_UNPACK_FAST=0,TC3_VU1_READY_PROOF=0,TC3_VU_DECODE_REUSE=0
powershell -NoProfile -ExecutionPolicy Bypass -File "%HERE%run_pcsx2_gs.ps1" -Name play %FAST% -Scale %SCALE% -Window 1440x1080 -Renderer %RENDERER% %SESSION% -Set "%EXTRA%"
