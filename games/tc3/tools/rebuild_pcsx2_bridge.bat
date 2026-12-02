@echo off
rem Rebuilds only the bridge DLL after a change to bridge.cpp (the full first build is tools\build_pcsx2_bridge.bat).
setlocal
set FUKAMI=E:\Download\Porting\tools\downloads\fukami
call "E:\Programs\VisualStudio\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set PATH=E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%
cmake --build "%FUKAMI%\build-pcsx2-gs-bridge" --target rrv-pcsx2-gs-bridge || exit /b 1
