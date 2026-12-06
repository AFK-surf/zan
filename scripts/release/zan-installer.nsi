; Zan Windows One-Click Installer (NSIS 3.11+)
; Per-user one-click install directly to %LOCALAPPDATA%\Programs\Zan (no UAC elevation required).
; Uses dedicated %LOCALAPPDATA%\Zan\User Data directory so Zan never collides with Chromium profiles.
; Built via: makensis -DVERSION=0.3.0 -DSTAGEDIR=... -DOUTFILE=... scripts/release/zan-installer.nsi

!include "MUI2.nsh"
!include "FileFunc.nsh"

!ifndef VERSION
  !define VERSION "0.3.0"
!endif

!define APP_NAME "Zan"
!define PUBLISHER "AFK-surf"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan"
!define ZAN_MARKER ".zan-installed"

Name "${APP_NAME} ${VERSION}"
OutFile "${OUTFILE}"
Unicode True
RequestExecutionLevel user
InstallDir "$LOCALAPPDATA\Programs\${APP_NAME}"
SetCompressor /SOLID lzma

!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_FUNCTION LaunchZan
!define MUI_FINISHPAGE_RUN_TEXT "Launch ${APP_NAME}"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

Function LaunchZan
  Exec '"$INSTDIR\chrome.exe" --zan-shell-dir="$INSTDIR\zan-shell" --user-data-dir="$LOCALAPPDATA\Zan\User Data"'
FunctionEnd

Section "Install" SecMain
  SetOutPath "$INSTDIR"
  SetOverwrite on
  File /r "${STAGEDIR}\*.*"

  ; Stamp ownership marker so uninstall only ever cleans Zan's dedicated install directory
  FileOpen $9 "$INSTDIR\${ZAN_MARKER}" w
  FileWrite $9 "zan=${VERSION}$\r$\n"
  FileClose $9

  ; Grant AppContainer RX ACL required by Chromium renderer sandbox on Windows
  nsExec::ExecToLog 'icacls "$INSTDIR" /grant *S-1-15-2-1:(OI)(CI)(RX) *S-1-15-2-2:(OI)(CI)(RX) /T /Q'

  ; Write uninstaller
  WriteUninstaller "$INSTDIR\Uninstall.exe"

  ; Start Menu & Desktop shortcuts (launch chrome.exe directly with Zan shell & dedicated User Data dir)
  CreateDirectory "$SMPROGRAMS\${APP_NAME}"
  CreateShortcut "$SMPROGRAMS\${APP_NAME}\${APP_NAME}.lnk" "$INSTDIR\chrome.exe" '--zan-shell-dir="$INSTDIR\zan-shell" --user-data-dir="$LOCALAPPDATA\Zan\User Data"' "$INSTDIR\chrome.exe" 0
  CreateShortcut "$SMPROGRAMS\${APP_NAME}\Uninstall ${APP_NAME}.lnk" "$INSTDIR\Uninstall.exe"
  CreateShortcut "$DESKTOP\${APP_NAME}.lnk" "$INSTDIR\chrome.exe" '--zan-shell-dir="$INSTDIR\zan-shell" --user-data-dir="$LOCALAPPDATA\Zan\User Data"' "$INSTDIR\chrome.exe" 0

  ; Register in Add/Remove Programs (HKCU)
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  IntFmt $0 "0x%08X" $0
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "${APP_NAME}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "Publisher" "${PUBLISHER}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\chrome.exe,0"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKCU "${UNINSTALL_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "EstimatedSize" "$0"
SectionEnd

Section "Uninstall"
  Delete "$DESKTOP\${APP_NAME}.lnk"
  Delete "$SMPROGRAMS\${APP_NAME}\${APP_NAME}.lnk"
  Delete "$SMPROGRAMS\${APP_NAME}\Uninstall ${APP_NAME}.lnk"
  RMDir "$SMPROGRAMS\${APP_NAME}"

  ; Only clean the dedicated Zan installation folder if the Zan ownership marker is present
  IfFileExists "$INSTDIR\${ZAN_MARKER}" 0 skip_dir_clean
    RMDir /r "$INSTDIR\zan-shell"
    Delete "$INSTDIR\${ZAN_MARKER}"
    Delete "$INSTDIR\Uninstall.exe"
    RMDir /r "$INSTDIR"
  skip_dir_clean:

  DeleteRegKey HKCU "${UNINSTALL_KEY}"
SectionEnd
