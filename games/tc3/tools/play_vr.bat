@echo off
rem The development build with the headset (play_current.bat's "vr" word), as a file of its own so that it can be
rem started with a double click or through explorer.exe, which cannot pass a word along.
call "%~dp0play_current.bat" vr %*
