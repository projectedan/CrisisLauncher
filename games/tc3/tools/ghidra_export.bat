@echo off
rem Imports the game executable into a Ghidra project (ghidra\, ignored), analyses it and runs PS2Recomp's
rem ExportPS2Functions.java, writing ghidra\export\tc3.toml and ghidra\export\tc3_functions.csv.
setlocal
rem A full path: Ghidra refuses project paths with "..".
for %%I in ("%~dp0..") do set ROOT=%%~fI
set TOOLS=E:\Download\Porting\tools
rem Ghidra 12.2 needs JDK 25 or newer.
for /d %%D in ("%TOOLS%\jdk-25*") do set JAVA_HOME=%%D
for /d %%D in ("%TOOLS%\ghidra_12*") do set GHIDRA=%%D
if not defined JAVA_HOME echo JDK 25 not found in %TOOLS% & exit /b 1
if not defined GHIDRA echo Ghidra 12 not found in %TOOLS% & exit /b 1
set PATH=%JAVA_HOME%\bin;%PATH%
rem Ghidra's settings outside AppData: started from the Claude desktop app (a packaged app), writes to AppData\Roaming
rem are redirected into the app's own folder, and Ghidra's OSGi cache then fails its "inside the data dir" check.
set JAVA_TOOL_OPTIONS=-Dapplication.settingsdir="%ROOT%\ghidra\settings"
if not exist "%ROOT%\ghidra\export" mkdir "%ROOT%\ghidra\export"
if "%LANG_ID%"=="" set LANG_ID=r5900:LE:32:default
call "%GHIDRA%\support\analyzeHeadless.bat" "%ROOT%\ghidra" tc3 ^
  -import "%ROOT%\build\elf\SLUS_206.45" -overwrite ^
  -processor %LANG_ID% ^
  -scriptPath "%ROOT%\third_party\PS2Recomp\ps2xRecomp\tools\ghidra" ^
  -postScript ExportPS2Functions.java "%ROOT%\ghidra\export\tc3.toml" "%ROOT%\ghidra\export\tc3_functions.csv" ^
  -log "%ROOT%\logs\ghidra.log" -scriptlog "%ROOT%\logs\ghidra_script.log"
