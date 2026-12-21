@echo off
REM Character Creator -- double-click this file.
REM Creates a new starting party and saves it into the game\ folder.
"%~dp0creator.exe" --game-dir "%~dp0game" --out-dir "%~dp0game"
set RC=%ERRORLEVEL%
if not "%RC%"=="0" echo Exited with an error -- see the message above.
pause
exit /b %RC%
