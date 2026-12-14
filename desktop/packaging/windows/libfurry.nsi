; Per-user NSIS installer for libfurry: requires no administrator rights.
!include "MUI2.nsh"
Unicode true
ManifestDPIAware true
SetDatablockOptimize on
Name "libfurry"
OutFile "${OUTFILE}"
InstallDir "$LOCALAPPDATA\Programs\libfurry"
InstallDirRegKey HKCU "Software\libfurry" "InstallDir"
RequestExecutionLevel user
SetCompressor /SOLID lzma
!define MUI_ICON "${SRCDIR}/desktop/app/resources/AppIcon.ico"
!define MUI_UNICON "${SRCDIR}/desktop/app/resources/AppIcon.ico"
!define MUI_FINISHPAGE_RUN "$INSTDIR\libfurry.exe"
!insertmacro MUI_PAGE_LICENSE "${SRCDIR}/LICENSE"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"
!insertmacro MUI_LANGUAGE "Russian"
VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "libfurry"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "FileDescription" "libfurry Setup"
VIAddVersionKey "LegalCopyright" "AGPL-3.0-only"

Section
  SetShellVarContext current
  SetOutPath "$INSTDIR"
  File /r "${STAGE}/*.*"
  WriteUninstaller "$INSTDIR\uninstall.exe"
  CreateShortcut "$SMPROGRAMS\libfurry.lnk" "$INSTDIR\libfurry.exe"
  WriteRegStr HKCU "Software\libfurry" "InstallDir" "$INSTDIR"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\libfurry" "DisplayName" "libfurry"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\libfurry" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\libfurry" "UninstallString" "$\"$INSTDIR\uninstall.exe$\""
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\libfurry" "DisplayIcon" "$INSTDIR\libfurry.exe"
  WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\libfurry" "NoModify" 1
  WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\libfurry" "NoRepair" 1
SectionEnd

Section "Uninstall"
  SetShellVarContext current
  Delete "$SMPROGRAMS\libfurry.lnk"
  RMDir /r "$INSTDIR"
  DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\libfurry"
  DeleteRegKey HKCU "Software\libfurry"
SectionEnd
