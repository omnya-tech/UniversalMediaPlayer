@echo off
rem Universal Media Player C++ - build. Run "build.bat help" for options.
chcp 65001 >nul
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" %*
set "UMP_BUILD_RESULT=%ERRORLEVEL%"
rem Explorer starts a double-clicked script as: cmd /c ""...\build.bat" "
rem Only then pause, so the window stays open long enough to read the result.
echo(%CMDCMDLINE%| findstr /l /c:"%~nx0\" \"" >nul && pause
exit /b %UMP_BUILD_RESULT%
