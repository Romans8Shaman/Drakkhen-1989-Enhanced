@echo off
cd /d "%~dp0"
REM Character Creator -- double-click this file.
REM Creates a new starting party and saves it into the game\ folder.
"%~dp0creator.exe" --game-dir "%~dp0game" --out-dir "%~dp0game"
set RC=%ERRORLEVEL%
REM Exit 0 = party saved; 1 = creator aborted.  Both normal.
if "%RC%"=="0" exit /b 0
if "%RC%"=="1" exit /b 1
echo Exited with an error -- see the message above.
pause
exit /b %RC%
