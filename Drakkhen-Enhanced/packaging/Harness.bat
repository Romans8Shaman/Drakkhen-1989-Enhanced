@echo off
cd /d "%~dp0"
REM Harness -- self-test: decodes game\DRAKM.CC1 and shows a test pattern.
REM Exit code 0 means the files decoded correctly.
"%~dp0harness.exe" "%~dp0game\DRAKM.CC1"
set RC=%ERRORLEVEL%
if not "%RC%"=="0" echo Harness FAILED -- check the game\ folder contents.
pause
exit /b %RC%
