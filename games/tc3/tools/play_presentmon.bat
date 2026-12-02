@echo off
rem play_current.bat with PresentMon (Intel, github.com/GameTechDev/PresentMon) recording when each picture really
rem reaches the screen, into logs\presentmon_play.csv (overwritten each time). Same words as play_current.bat:
rem   play_presentmon.bat gun
rem This window stays open while the game runs and stops the recording when the game has closed.
rem Afterwards: python -I tools\presentmon_summary.py logs\presentmon_play.csv
rem PresentMon needs no administrator rights for a member of "Performance Log Users".
setlocal
set PM=E:\Download\Porting\tools\downloads\presentmon\PresentMon-2.6.0-x64.exe
if not exist "%PM%" echo PresentMon is not at %PM% & exit /b 1
if not defined TC3_PM_LAUNCH set TC3_PM_LAUNCH="%~dp0play_current.bat"
start "PresentMon" /min "%PM%" --process_name ps2EntryRunner.exe --output_file "%~dp0..\logs\presentmon_play.csv" --date_time --no_console_stats --stop_existing_session
call %TC3_PM_LAUNCH% %*
rem The launcher returns as soon as the game has started: wait here until the game is gone.
echo Recording. This window closes by itself after the game does.
:wait
timeout /t 2 /nobreak >nul
tasklist /fi "imagename eq ps2EntryRunner.exe" 2>nul | find /i "ps2EntryRunner.exe" >nul && goto wait
"%PM%" --terminate_existing_session
