@echo off
rem Universal Media Player C++ - installer. Run "build_installer.bat help" for options.
chcp 65001 >nul
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build_installer.ps1" %*
set "UMP_INSTALLER_RESULT=%ERRORLEVEL%"
echo(%CMDCMDLINE%| findstr /l /c:"%~nx0\" \"" >nul && pause
exit /b %UMP_INSTALLER_RESULT%
