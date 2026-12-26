@echo off
setlocal
set "launch=%~dp0launch-dev.ps1"
if not exist "%launch%" set "launch=%~dp0scripts\launch-dev.ps1"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%launch%" %*
exit /b %errorlevel%
