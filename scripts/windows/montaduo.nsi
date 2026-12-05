Unicode true
!include "MUI2.nsh"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\BGXiongMontaDuo"

Name "MontaDuo"
OutFile "${INSTALLER_OUTPUT}"
InstallDir "$LOCALAPPDATA\Programs\BGXiong\bgxiong-montaduo"
InstallDirRegKey HKCU "${UNINSTALL_KEY}" "InstallLocation"
RequestExecutionLevel user
SetCompressor /SOLID lzma
VIProductVersion "${PRODUCT_VERSION}.0"
VIAddVersionKey "ProductName" "MontaDuo"
VIAddVersionKey "CompanyName" "BGXiong"
VIAddVersionKey "LegalCopyright" "BGXiong"
VIAddVersionKey "FileDescription" "MontaDuo Setup"
VIAddVersionKey "FileVersion" "${PRODUCT_VERSION}"

!define MUI_ICON "${__FILEDIR__}\..\..\src\ui\shared\montaduo.ico"
!define MUI_UNICON "${MUI_ICON}"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "SimpChinese"

Section "MontaDuo"
  SetShellVarContext current
  SetOutPath "$INSTDIR"
  SetOverwrite on
  File /r "${PAYLOAD}\*"
  WriteUninstaller "$INSTDIR\uninstall.exe"
  CreateDirectory "$SMPROGRAMS\BGXiong"
  CreateShortcut "$SMPROGRAMS\BGXiong\MontaDuo.lnk" "$INSTDIR\montaduo-app.exe"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "MontaDuo"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${PRODUCT_VERSION}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\montaduo-app.exe"
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
  IfFileExists "$INSTDIR\register-mcp.ps1" 0 skip_mcp_register
    nsExec::ExecToLog 'powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\register-mcp.ps1" -PackageRoot "$INSTDIR"'
    Pop $0
    IntCmp $0 0 mcp_register_ok
      DetailPrint "MCP registration failed with exit $0. The package is installed, but bgxiong-montaduo was not activated."
      Abort "MCP registration failed"
    mcp_register_ok:
  skip_mcp_register:
SectionEnd

Section "Uninstall"
  SetShellVarContext current
  ReadRegStr $0 HKCU "${UNINSTALL_KEY}" "InstallLocation"
  StrCmp $0 $INSTDIR 0 +4
    DeleteRegKey HKCU "${UNINSTALL_KEY}"
    Delete "$SMPROGRAMS\BGXiong\MontaDuo.lnk"
    RMDir "$SMPROGRAMS\BGXiong"
  !include "${UNINSTALL_FILES}"
  Delete "$INSTDIR\uninstall.exe"
  RMDir "$INSTDIR"
SectionEnd
