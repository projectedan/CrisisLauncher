@echo off
rem Builds tools\pcsx2_bridge_replay.cpp into out\tools\pcsx2_bridge_replay.exe (a test tool, no game code).
setlocal
for %%I in ("%~dp0..") do set ROOT=%%~fI
call "E:\Programs\VisualStudio\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist "%ROOT%\out\tools" mkdir "%ROOT%\out\tools"
clang-cl /nologo /std:c++20 /O2 /EHsc /MD "%ROOT%\tools\pcsx2_bridge_replay.cpp" /Fe:"%ROOT%\out\tools\pcsx2_bridge_replay.exe" /Fo:"%ROOT%\out\tools\\" user32.lib || exit /b 1
