@echo off
rem Builds the launcher into out\build (CrisisLauncher.exe with its assets beside it). Nothing is downloaded:
rem raylib comes from the folder shared with the ports.
setlocal
for %%I in ("%~dp0..") do set ROOT=%%~fI
rem set LAUNCHER_BUILD_DIR=<folder> first for another build folder (a test copy while the launcher itself is open)
set "BUILD=%ROOT%\out\build"
if defined LAUNCHER_BUILD_DIR set "BUILD=%LAUNCHER_BUILD_DIR%"
call "E:\Programs\VisualStudio\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set PATH=E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%
if not exist "%ROOT%\out" mkdir "%ROOT%\out"
cmake -S "%ROOT%" -B "%BUILD%" -G Ninja -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl ^
  -DRAYLIB_DIR=E:/Download/Porting/tools/ps2deps/raylib-src > "%ROOT%\out\configure.log" 2>&1 || (type "%ROOT%\out\configure.log" & exit /b 1)
cmake --build "%BUILD%" %* || exit /b 1
rem SDL 3 for the controller (src\pad.cpp), the copy that ships with the ports' PCSX2 renderer
set SDL=E:\Download\Porting\tools\downloads\fukami\build-pcsx2-gs-bridge\pcsx2-gs-bridge\SDL3.dll
if exist "%SDL%" (copy /y "%SDL%" "%BUILD%\" >nul) else (echo SDL3.dll not found: the launcher will read Xbox-style pads only)
