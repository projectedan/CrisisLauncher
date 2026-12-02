@echo off
rem [cz-recomp] 2026-11-26 (build from disc): the runtime without the game code (PS2X_SPLIT_GAME) into out\game_split:
rem ps2EntryRunner.exe exports what the game code calls and loads game_code.dll from beside itself, which
rem tools\build_game_code.bat builds from the recompiled code (as a player's PC does, from their own disc).
rem The default build (tools\build_game.bat, out\game) is untouched.
rem Time Crisis 3's out\game has the libraries it fetched in 2026-11; a new build folder takes the shared copies (the
rem same sources, E:\Download\Porting\tools\ps2deps), as Time Crisis II's and Crisis Zone's builds do.
setlocal
for %%I in ("%~dp0..") do set ROOT=%%~fI
set DEPS=E:/Download/Porting/tools/ps2deps
if not exist "%DEPS%\ffmpeg\bin\avcodec.lib" (echo Shared libraries missing in %DEPS% & exit /b 1)
set "GAME_BUILD_DIR=%ROOT%\out\game_split"
set "GAME_CMAKE_EXTRA=-DPS2X_SPLIT_GAME=ON -DFETCHCONTENT_SOURCE_DIR_RAYLIB=%DEPS%/raylib-src -DFETCHCONTENT_SOURCE_DIR_IMGUI=%DEPS%/imgui-src -DFETCHCONTENT_SOURCE_DIR_RLIMGUI=%DEPS%/rlimgui-src -DPS2X_FFMPEG_PREBUILT_DIR=%DEPS%/ffmpeg"
call "%~dp0build_game.bat" %*
