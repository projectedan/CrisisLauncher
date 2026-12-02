@echo off
rem Compatibility entry point: settings live in reference_profile.json.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0run_reference.ps1" %*
if errorlevel 1 pause
