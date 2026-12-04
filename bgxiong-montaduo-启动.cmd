@echo off
setlocal EnableExtensions EnableDelayedExpansion
chcp 65001 >nul
title MontaDuo
cd /d "%~dp0"

set "PROBE=0"
if /I "%~1"=="--probe" set "PROBE=1"

set "REPO="
set "PKG="
if defined MONTADUO_REPO set "REPO=%MONTADUO_REPO%"
if defined MONTADUO_PKG set "PKG=%MONTADUO_PKG%"

if not defined PKG if exist "%~dp0current.txt" for %%I in ("%~dp0.") do set "PKG=%%~fI"
if not defined PKG if exist "%~dp0montaduo-app.exe" for %%I in ("%~dp0.") do set "PKG=%%~fI"
if not defined REPO if exist "%~dp0scripts\package-dev.ps1" if exist "%~dp0CMakeLists.txt" for %%I in ("%~dp0.") do set "REPO=%%~fI"
if not defined REPO if exist "%~dp0package-dev.ps1" if exist "%~dp0..\CMakeLists.txt" for %%I in ("%~dp0..") do set "REPO=%%~fI"
if not defined REPO if exist "%~dp0..\..\bgxiong-montaduo\scripts\package-dev.ps1" for %%I in ("%~dp0..\..\bgxiong-montaduo") do set "REPO=%%~fI"
if not defined PKG if defined REPO for %%I in ("%REPO%\..\bgxiong-00-release\dev-bgxiong-montaduo") do set "PKG=%%~fI"

if defined PKG if exist "!PKG!\current.txt" (
  set "GENERATION="
  set /p "GENERATION="<"!PKG!\current.txt"
  if not "!GENERATION:~32!"=="" exit /b 2
  if "!GENERATION:~31!"=="" exit /b 2
  echo(!GENERATION!| findstr /R /X "[0-9a-f][0-9a-f]*" >nul || exit /b 2
  set "PKG=!PKG!\.builds\!GENERATION!"
  if not exist "!PKG!\montaduo.build.json" exit /b 2
  if not exist "!PKG!\montaduo-app.exe" exit /b 2
)

set "VC_OK=0"
if defined PKG if exist "%PKG%\vcruntime140.dll" if exist "%PKG%\vcruntime140_1.dll" if exist "%PKG%\msvcp140.dll" set "VC_OK=1"
if exist "%SystemRoot%\System32\vcruntime140.dll" if exist "%SystemRoot%\System32\vcruntime140_1.dll" if exist "%SystemRoot%\System32\msvcp140.dll" set "VC_OK=1"

set "VC_REG=0"
reg query "HKLM\SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64" /v Installed 2>nul | findstr /I /C:"0x1" >nul && set "VC_REG=1"

set "REDIST="
if defined PKG if exist "%PKG%\vc_redist.x64.exe" set "REDIST=%PKG%\vc_redist.x64.exe"
if not defined REDIST if defined REPO if exist "%REPO%\build\windows-msvc-x64-release\vc_redist.x64.exe" set "REDIST=%REPO%\build\windows-msvc-x64-release\vc_redist.x64.exe"
if not defined REDIST call :FindRedistVs

set "APP_EXISTS=0"
if defined PKG if exist "%PKG%\montaduo-app.exe" set "APP_EXISTS=1"

set "ACTION=start"
if "%APP_EXISTS%"=="0" set "ACTION=ensure-package-then-start"
if "%APP_EXISTS%"=="1" if "%VC_OK%"=="0" set "ACTION=install-vc-then-start"
if "%APP_EXISTS%"=="0" if "%VC_OK%"=="0" set "ACTION=ensure-package-and-install-vc-then-start"

if "%PROBE%"=="1" goto Probe
if "%APP_EXISTS%"=="0" goto NeedPackage
goto AfterPackage

:Probe
echo repo=%REPO%
echo pkg=%PKG%
echo app_exists=%APP_EXISTS%
echo vc_ok=%VC_OK%
echo vc_reg=%VC_REG%
echo redist=%REDIST%
echo action=%ACTION%
echo check=System32 vcruntime140.dll + vcruntime140_1.dll + msvcp140.dll
echo redist_args=/install /norestart
exit /b 0

:NeedPackage
echo [MontaDuo] 未找到开发包或程序不完整，正在自动准备...
call :EnsurePackage
if not exist "!PKG!\montaduo-app.exe" (
  echo [MontaDuo] 自动准备未能完成。
  pause
  exit /b 2
)

:AfterPackage
if not "%VC_OK%"=="0" goto Launch
call :InstallVC
set "VC_OK=0"
if exist "%SystemRoot%\System32\vcruntime140.dll" if exist "%SystemRoot%\System32\vcruntime140_1.dll" if exist "%SystemRoot%\System32\msvcp140.dll" set "VC_OK=1"
if "!VC_OK!"=="0" goto VcFailed

:Launch
echo [MontaDuo] 正在打开工作台...
cd /d "!PKG!"
if /I "%~1"=="--probe" exit /b 0
set "FIRST_ARG=%~1"
if /I not "!FIRST_ARG:~0,11!"=="--self-test" goto LaunchDetached
"!PKG!\montaduo-app.exe" %*
exit /b !ERRORLEVEL!

:LaunchDetached
start "" /D "!PKG!" "!PKG!\montaduo-app.exe" %*
exit /b 0

:VcFailed
if "!VC_RC!"=="3010" goto RebootNeeded
if "!VC_RC!"=="1641" goto RebootNeeded
echo [MontaDuo] 运行库仍未就绪。再次双击本启动文件即可重新弹出安装。
pause
exit /b 3

:RebootNeeded
echo [MontaDuo] 运行库已安装，但 Windows 可能需要重新启动后才能打开工作台。
pause
exit /b 3010

:FindRedistVs
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto :eof
for /f "usebackq delims=" %%I in (`^""%VSWHERE%" -latest -products * -find "VC\Redist\MSVC\*\vc_redist.x64.exe"^"`) do (
  if exist "%%I" (
    set "REDIST=%%I"
    goto :eof
  )
)
goto :eof

:EnsurePackage
if not defined REPO (
  echo [MontaDuo] 找不到源码仓库，无法自动生成开发包。
  goto :eof
)
if not defined PKG for %%I in ("%REPO%\..\bgxiong-00-release\dev-bgxiong-montaduo") do set "PKG=%%~fI"
set "PS_EXE=powershell.exe"
where pwsh.exe >nul 2>nul && set "PS_EXE=pwsh.exe"
echo [MontaDuo] 正在准备开发包到 !PKG! ...
"%PS_EXE%" -NoProfile -ExecutionPolicy Bypass -File "!REPO!\scripts\package-dev.ps1" -Repo "!REPO!" -Dest "!PKG!" -EnsureBuild -LaunchTestOnly
if errorlevel 1 echo [MontaDuo] 准备开发包时出错，退出码 !ERRORLEVEL!
goto :eof

:InstallVC
if not defined REDIST call :FindRedistVs
if not defined REDIST (
  echo [MontaDuo] 正在查找本机运行库安装程序...
  call :FindRedistVs
)
if not defined REDIST (
  echo [MontaDuo] 未能自动找到运行库安装程序。
  set "VC_RC=2"
  goto :eof
)
if defined PKG if not exist "%PKG%\vc_redist.x64.exe" (
  if not exist "%PKG%" mkdir "%PKG%" >nul 2>nul
  copy /Y "%REDIST%" "%PKG%\vc_redist.x64.exe" >nul
  if exist "%PKG%\vc_redist.x64.exe" set "REDIST=%PKG%\vc_redist.x64.exe"
)
echo [MontaDuo] 正在安装运行库，请在弹出的窗口中完成安装（可能需要允许用户账户控制）。安装完成后会自动打开工作台。
start /wait "" "%REDIST%" /install /norestart
set "VC_RC=!ERRORLEVEL!"
goto :eof
