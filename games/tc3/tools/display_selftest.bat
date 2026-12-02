@echo off
rem Display self-test: see tools\display_selftest.ps1. Runs the attract demo in the foreground once per configuration
rem with PresentMon recording, and closes the game itself. Leave the PC alone while it runs.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0display_selftest.ps1" %*
echo.
pause
