@echo off
rem Builds PCSX2's own dump runner (pcsx2-gsrunner) from the same patched tree as the bridge. Test tool only: it plays
rem a .gs dump with a chosen renderer, to tell bridge faults apart from faults in the patched PCSX2 build.
setlocal
set FUKAMI=E:\Download\Porting\tools\downloads\fukami
call "E:\Programs\VisualStudio\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set PATH=E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%
cmake --build "%FUKAMI%\build-pcsx2-gs-bridge" --target pcsx2-gsrunner || exit /b 1
