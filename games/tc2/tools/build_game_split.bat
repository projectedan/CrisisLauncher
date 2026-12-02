@echo off
rem [cz-recomp] 2026-11-26 (build from disc): the runtime without the game code (PS2X_SPLIT_GAME) into out\game_split:
rem ps2EntryRunner.exe exports what the game code calls and loads game_code.dll from beside itself, which
rem tools\build_game_code.bat builds from the recompiled code (as a player's PC does, from their own disc).
rem The default build (tools\build_game.bat, out\game) is untouched.
setlocal
for %%I in ("%~dp0..") do set ROOT=%%~fI
set "GAME_BUILD_DIR=%ROOT%\out\game_split"
set "GAME_CMAKE_EXTRA=-DPS2X_SPLIT_GAME=ON"
call "%~dp0build_game.bat" %*
