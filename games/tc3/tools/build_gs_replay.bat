@echo off
setlocal
for %%I in ("%~dp0..") do set ROOT=%%~fI
call "E:\Programs\VisualStudio\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist "%ROOT%\out\gs_replay" mkdir "%ROOT%\out\gs_replay"
pushd "%ROOT%\out\gs_replay"
set GS=%ROOT%\third_party\PS2Recomp\ps2xRuntime
clang-cl /nologo /std:c++20 /O2 /EHsc /D_CRT_SECURE_NO_WARNINGS /I"%GS%\include" "%ROOT%\tools\gs_replay.cpp" "%GS%\src\lib\gs\gs_cpu_backend.cpp" "%GS%\src\lib\gs\ps2_gs_memory.cpp" /Fe:gs_replay.exe
set RESULT=%ERRORLEVEL%
popd
exit /b %RESULT%
