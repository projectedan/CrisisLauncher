@echo off
rem Builds PCSX2 2.8.2's GS as a DLL (rrv-pcsx2-gs-bridge.dll) with Fukami's bridge, scripts and patches (GPL-3),
rem from the checkout in E:\Download\Porting\tools\downloads\fukami. Three steps; each is skipped or resumed by
rem the scripts themselves: fetch PCSX2 at the pinned revision, build its Windows dependencies, build the bridge.
rem Output: %FUKAMI%\build-pcsx2-gs-bridge\pcsx2-gs-bridge\
setlocal
set FUKAMI=E:\Download\Porting\tools\downloads\fukami
call "E:\Programs\VisualStudio\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set PATH=E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;E:\Programs\VisualStudio\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%
for /f "delims=" %%G in ('where git') do set "GITEXE=%%G" & goto :gitfound
:gitfound
for %%G in ("%GITEXE%") do set "GITDIR=%%~dpG.."
if exist "%GITDIR%\usr\bin\patch.exe" set "PATH=%PATH%;%GITDIR%\usr\bin"
cd /d "%FUKAMI%" || exit /b 1
echo == step 1: PCSX2 source
python scripts\prepare_dependencies.py --prepare --component pcsx2 || exit /b 1
echo == step 2: PCSX2 Windows dependencies
python scripts\build_pcsx2_windows_deps.py || exit /b 1
echo == step 3: bridge
python scripts\build_pcsx2_gs_bridge.py --no-manifest || exit /b 1
echo == done
