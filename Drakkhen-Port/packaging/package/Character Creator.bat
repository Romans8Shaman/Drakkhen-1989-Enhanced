@echo off
REM Character Creator -- double-click this file.
REM Creates a new starting party and saves it into the game\ folder.
"%~dp0creator.exe" --game-dir "%~dp0game" --out-dir "%~dp0game"
if errorlevel 1 echo Exited with an error -- see the message above.
pause
