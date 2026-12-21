@echo off
REM Play Drakkhen -- double-click this file.
REM Runs the ported game using the original game files in the game\ folder.
"%~dp0drakkhen.exe" --game-dir "%~dp0game"
set RC=%ERRORLEVEL%
if not "%RC%"=="0" echo Exited with an error -- see the message above.
pause
exit /b %RC%
