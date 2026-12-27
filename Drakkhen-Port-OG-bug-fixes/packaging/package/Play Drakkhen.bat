@echo off
cd /d "%~dp0"
REM Play Drakkhen -- double-click this file.
REM Runs the ported game using the original game files in the game\ folder.
"%~dp0drakkhen.exe" --game-dir "%~dp0game"
set RC=%ERRORLEVEL%
REM Exit 0 = played and quit; 1 = quit from the launcher menu.
REM Both are normal: close without an error message or pause.
if "%RC%"=="0" exit /b 0
if "%RC%"=="1" exit /b 1
echo Exited with an error -- see the message above.
pause
exit /b %RC%
