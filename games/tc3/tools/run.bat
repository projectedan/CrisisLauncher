@echo off
rem Starts the game from the extracted disc in build\disc, with its log in logs\run.out.log / run.err.log.
rem Close the window to stop it (the log is written on a normal close).
for %%I in ("%~dp0..") do set ROOT=%%~fI
cd /d "%ROOT%\build\disc"
"%ROOT%\out\game\ps2xRuntime\ps2EntryRunner.exe" "%ROOT%\build\disc\SLUS_206.45" > "%ROOT%\logs\run.out.log" 2> "%ROOT%\logs\run.err.log"
