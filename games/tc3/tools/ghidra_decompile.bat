@echo off
rem Decompiles functions of the analysed executable to C (analysis only, output in ghidra\decomp\, ignored).
rem   tools\ghidra_decompile.bat <name> <hex addr> [<hex addr> ...]   -> ghidra\decomp\<name>.c
setlocal
for %%I in ("%~dp0..") do set ROOT=%%~fI
set TOOLS=E:\Download\Porting\tools
for /d %%D in ("%TOOLS%\jdk-25*") do set JAVA_HOME=%%D
for /d %%D in ("%TOOLS%\ghidra_12*") do set GHIDRA=%%D
set PATH=%JAVA_HOME%\bin;%PATH%
set JAVA_TOOL_OPTIONS=-Dapplication.settingsdir="%ROOT%\ghidra\settings"
if not exist "%ROOT%\ghidra\decomp" mkdir "%ROOT%\ghidra\decomp"
set NAME=%1
shift
set ADDRS=
:collect
if "%~1"=="" goto run
set ADDRS=%ADDRS% %1
shift
goto collect
:run
call "%GHIDRA%\support\analyzeHeadless.bat" "%ROOT%\ghidra" tc3 -process SLUS_206.45 -noanalysis -readOnly ^
  -scriptPath "%ROOT%\tools\ghidra" -postScript DecompileFunctions.java "%ROOT%\ghidra\decomp\%NAME%.c" %ADDRS% ^
  -log "%ROOT%\logs\ghidra_decomp.log"
