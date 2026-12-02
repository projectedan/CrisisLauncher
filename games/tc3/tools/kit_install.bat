@echo off
rem Builds the game from your own disc image (one time, a few minutes).
rem Drop your disc image (.iso, or .bin for a CD) on this file, or put it in this folder and run this file.
rem Nothing is downloaded: the kit carries Python, the recompiler and the compiler it needs.
setlocal
cd /d "%~dp0"
set "IMAGE=%~1"
if not defined IMAGE for %%F in ("%~dp0*.iso" "%~dp0*.bin") do if not defined IMAGE set "IMAGE=%%~fF"
if not defined IMAGE (
  echo Drop your disc image ^(.iso, or .bin^) on install.bat, or put it in this folder.
  pause
  exit /b 1
)
echo Building the game from "%IMAGE%" ...
"%~dp0python\python.exe" -I "%~dp0tools\install_from_disc.py" "%IMAGE%"
if errorlevel 1 (echo The build failed: see the lines above. & pause & exit /b 1)
echo Done: game\game_code.dll is built.
pause
