@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0register-mcp.ps1" -CopyForAgent
if errorlevel 1 pause
