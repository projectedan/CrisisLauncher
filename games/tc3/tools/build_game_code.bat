@echo off
rem [cz-recomp] 2026-11-26 (build from disc): builds game_code.dll beside the split runtime (tools\build_game_split.bat,
rem out\game_split) from the recompiled code in generated\ee and generated\vu1 (and, where the game has them, the VU0
rem programs in generated\vu0 with src\game\tc3_vu0_native.cpp), as a player's PC does: clang-cl and lld-link only,
rem against ps2xRuntime\guest's headers (no Visual Studio environment, no Windows SDK). The same in all three ports.
rem   tools\build_game_code.bat [clang folder]   (default: Visual Studio's LLVM; the player kit ships its own)
setlocal
for %%I in ("%~dp0..") do set ROOT=%%~fI
set "LLVM=%~1"
if not defined LLVM set "LLVM=E:\Programs\VisualStudio\VC\Tools\Llvm\x64\bin"
if not defined GAME_PYTHON set "GAME_PYTHON=python"
set "RT=%ROOT%\third_party\PS2Recomp\ps2xRuntime"
set "EXE=%ROOT%\out\game_split\ps2xRuntime\ps2EntryRunner.exe"
if not exist "%EXE%" (echo No split runtime: run tools\build_game_split.bat first & exit /b 1)
rem The runtime build's defines for the generated code (out\game\build.ninja, ps2EntryRunner): none of the shared
rem headers reads them today; passed so that stays true if one does.
set "DEFS=/DAGRESSIVE_LOGS=1 /DGRAPHICS_API_OPENGL_33 /DPLATFORM_DESKTOP /DPS2X_ENABLE_DEBUG_UI=1 /DPS2X_ENABLE_IOP_RPC_TRACE=1 /DPS2_RUNTIME_LOGS=1"
rem the VU0 programs (Time Crisis II and 3): the hand-written file that includes them, with its build switches
set "VU0="
if exist "%ROOT%\generated\vu0\tc3_vu0_hot.inc" set "VU0=--source=%ROOT%\src\game\tc3_vu0_native.cpp=/clang:-ffp-contract=off"
"%GAME_PYTHON%" -I "%RT%\guest\tools\build_game_code.py" --exe "%EXE%" --guest "%RT%\guest" --include "%RT%\include" ^
  --ee "%ROOT%\generated\ee" ^
  "--vu1=%ROOT%\generated\vu1\tc3_vu1_compiled.cpp=/clang:-ffp-contract=off" ^
  "--vu1=%ROOT%\generated\vu1\tc3_vu1_compiled_tracked.cpp" %VU0% ^
  --out "%ROOT%\out\game_split\ps2xRuntime\game_code.dll" --work "%ROOT%\build\game_code" ^
  --clang "%LLVM%\clang-cl.exe" --lld "%LLVM%\lld-link.exe" "--cflags=%DEFS%"
