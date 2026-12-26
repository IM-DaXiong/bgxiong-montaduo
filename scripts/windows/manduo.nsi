Unicode true
!include "MUI2.nsh"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\BGXiongManduo"

Name "Manduo"
OutFile "${INSTALLER_OUTPUT}"
InstallDir "$LOCALAPPDATA\Programs\BGXiong\Manduo"
RequestExecutionLevel user
SetCompressor /SOLID lzma
VIProductVersion "${PRODUCT_VERSION}.0"
VIAddVersionKey "ProductName" "Manduo"
VIAddVersionKey "CompanyName" "BGXiong"
VIAddVersionKey "LegalCopyright" "BGXiong"
VIAddVersionKey "FileDescription" "Manduo Setup"
VIAddVersionKey "FileVersion" "${PRODUCT_VERSION}"

!define MUI_ICON "${__FILEDIR__}\..\..\src\ui\shared\manduo.ico"
!define MUI_UNICON "${MUI_ICON}"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "SimpChinese"

!include "LogicLib.nsh"
!include "FileFunc.nsh"
!macro CheckInstallRoot
  StrCmp "$INSTDIR" "$LOCALAPPDATA\Programs\BGXiong\Manduo" +2
    Abort "Invalid Manduo directory"
  StrCpy $1 "$INSTDIR"
  StrCpy $2 3
  ${Do}
    System::Call 'kernel32::GetFileAttributesW(w r1)i.r3'
    ${If} $3 != -1
      IntOp $3 $3 & 0x400
      ${If} $3 != 0
        Abort "Redirected Manduo directory"
      ${EndIf}
    ${EndIf}
    ${GetParent} "$1" $1
    IntOp $2 $2 - 1
  ${LoopUntil} $2 == 0
!macroend

Function .onInit
  SetShellVarContext current
  StrCpy $INSTDIR "$LOCALAPPDATA\Programs\BGXiong\Manduo"
  System::Call 'kernel32::CreateMutexW(p 0, i 0, w "Local\BGXiongManduoSetup")p.r1 ?e'
  Pop $2
  ${If} $1 == 0
  ${OrIf} $2 == 183
    Abort "Manduo setup already running"
  ${EndIf}
  !insertmacro CheckInstallRoot
  ReadRegStr $0 HKCU "${UNINSTALL_KEY}" "InstallLocation"
  ${If} $0 != ""
  ${AndIf} $0 != "$INSTDIR"
    Abort "Unexpected Manduo registration"
  ${EndIf}
  FindFirst $1 $2 "$INSTDIR\*"
  ${DoWhile} $2 != ""
    ${If} $2 != "."
    ${AndIf} $2 != ".."
      FindClose $1
      StrCmp $0 "$INSTDIR" 0 foreign
      IfFileExists "$INSTDIR\manduo.build.json" 0 foreign
      IfFileExists "$INSTDIR\manduo-app.exe" 0 foreign
      Return
      foreign:
        Abort "Manduo destination is not an existing Manduo installation"
    ${EndIf}
    FindNext $1 $2
  ${Loop}
  FindClose $1
FunctionEnd

Section "Manduo"
  SetShellVarContext current
  ClearErrors
  SetOutPath "$INSTDIR"
  SetOverwrite on
  File /r "${PAYLOAD}\*"
  IfErrors 0 +2
    Abort "Manduo files could not be written"
  nsExec::ExecToLog '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\register-mcp.ps1" -PackageRoot "$INSTDIR"'
  Pop $0
  StrCmp $0 "0" +2
    Abort "Manduo MCP registration failed"
  WriteUninstaller "$INSTDIR\uninstall.exe"
  CreateDirectory "$SMPROGRAMS\BGXiong"
  CreateShortcut "$SMPROGRAMS\BGXiong\Manduo.lnk" "$INSTDIR\manduo-app.exe"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "Manduo"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${PRODUCT_VERSION}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\manduo-app.exe"
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
SectionEnd

Section "Uninstall"
  SetShellVarContext current
  ReadRegStr $0 HKCU "${UNINSTALL_KEY}" "InstallLocation"
  !insertmacro CheckInstallRoot
  StrCmp $0 "$INSTDIR" +2
    Abort "Unexpected Manduo registration"
  nsExec::ExecToLog '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\register-mcp.ps1" -PackageRoot "$INSTDIR" -Unregister'
  Pop $0
  StrCmp $0 "0" +2
    Abort "Manduo MCP removal failed"
  DeleteRegKey HKCU "${UNINSTALL_KEY}"
  Delete "$SMPROGRAMS\BGXiong\Manduo.lnk"
  RMDir "$SMPROGRAMS\BGXiong"
  !include "${UNINSTALL_FILES}"
  Delete "$INSTDIR\uninstall.exe"
  RMDir "$INSTDIR"
SectionEnd
