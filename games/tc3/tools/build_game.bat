@echo off
rem Builds PS2Recomp's runtime with the generated game code (generated\ee) and our game code (src\game) into out\game.
rem The first configure fetches raylib, imgui, rlImGui and a prebuilt FFmpeg (approved 2026-11-09).
rem Configure runs every time (quick once fetched) so new files in src\game are picked up.
setlocal
for %%I in ("%~dp0..") do set ROOT=%%~fI
rem [cz-recomp] 2026-11-26: GAME_BUILD_DIR and GAME_CMAKE_EXTRA pick another build folder and add CMake switches
rem (tools\build_game_split.bat: the runtime without the game code, PS2X_SPLIT_GAME).
if not defined GAME_BUILD_DIR set "GAME_BUILD_DIR=%ROOT%\out\game"
call "E:\Programs\VisualStudio\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set PATH=E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%
set EXTRA=
for %%F in ("%ROOT%\src\game\*.cpp") do call set "EXTRA=%%EXTRA%%;%%~fF"
if defined EXTRA set "EXTRA=%EXTRA:~1%"
rem 2026-11-30: the program icon (src\game\res\game.rc names game.ico), linked into the exe
if exist "%ROOT%\src\game\res\game.rc" set "EXTRA=%EXTRA%;%ROOT%\src\game\res\game.rc"
set "EXTRA=%EXTRA:\=/%"
set SDK=E:\Download\Porting\tools\VulkanSDK\1.4.363.1
if not exist "%SDK%\Include\vulkan\vulkan.h" (echo Local Vulkan SDK missing & exit /b 1)
set "GSADAPTER=%ROOT%/src/gs/gs_packet_backend.cpp;%ROOT%/src/gs/gs_validation_backend.cpp;%ROOT%/src/rhi/gs_frame_packet.cpp;%ROOT%/src/rhi/vulkan/gs_runtime_session.cpp"
set "GSADAPTER=%GSADAPTER:\=/%"
rem [tc3-recomp] 2026-11-28: the hit-test loop with its VU0 calls in place, from the recompiled function (game code:
rem generated\ee_native, ignored). Made again on every build so it follows a regenerated generated\ee; if the
rem recompiler's text no longer has the expected shape the tool says so and the build stops.
if exist "%ROOT%\generated\ee\FUN_00105750_0x105750.cpp" (python -I "%ROOT%\tools\generate_hit_strip.py" || exit /b 1)
rem 2026-11-30 (the user: a blank cmd window behind the game "doesn't instill confidence"): PS2X_SHOW_WINDOWS_CONSOLE=OFF
rem (the runtime's own switch, on by default) links the exe as a window program, still entered through main, so
rem Windows opens no console for it. Its output goes where the launcher sends it, as before.
cmake -S "%ROOT%\third_party\PS2Recomp" -B "%GAME_BUILD_DIR%" -G Ninja %GAME_CMAKE_EXTRA% ^
  -DFETCHCONTENT_FULLY_DISCONNECTED=ON ^
  "-DPS2X_GS_ADAPTER_SOURCES=%GSADAPTER%" ^
  "-DVulkan_INCLUDE_DIR=%SDK%/Include" "-DVulkan_LIBRARY=%SDK%/Lib/vulkan-1.lib" ^
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl ^
  -DPS2X_BUILD_RECOMP=OFF -DPS2X_BUILD_ANALYZER=OFF -DPS2X_BUILD_RUNTIME=ON ^
  -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF -DPS2X_THIN_LTO=ON ^
  -DPS2X_RUNNER_SOURCE_DIR="%ROOT%\generated\ee" ^
  "-DCMAKE_EXE_LINKER_FLAGS=/machine:x64 /MAP" -DPS2X_SHOW_WINDOWS_CONSOLE=OFF ^
  "-DPS2X_RUNNER_EXTRA_SOURCES=%EXTRA%" > "%ROOT%\logs\configure_game.log" 2>&1 || (type "%ROOT%\logs\configure_game.log" & exit /b 1)
cmake --build "%GAME_BUILD_DIR%" %* || exit /b 1
