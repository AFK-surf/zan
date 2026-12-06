; Zan Windows One-Click Installer (NSIS 3.11+)
; Per-user one-click install directly to %LOCALAPPDATA%\Programs\Zan (no UAC elevation required).
; Uses dedicated %LOCALAPPDATA%\Zan\User Data directory so Zan never collides with Chromium profiles.
; Safe uninstall: refuses non-empty foreign /D= targets and deletes ONLY Zan's manifest files (no RMDir /r).
; Built via: makensis -DVERSION=0.3.0 -DSTAGEDIR=... -DUNINSTALL_MANIFEST=... -DOUTFILE=... scripts/release/zan-installer.nsi

!include "MUI2.nsh"
!include "FileFunc.nsh"

!ifndef VERSION
  !define VERSION "0.3.0"
!endif

!define APP_NAME "Zan"
!define PUBLISHER "AFK-surf"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan"
!define CLIENT_KEY "Software\Clients\StartMenuInternet\Zan"
!define PROGID_HTML "ZanHTML"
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

Function .onInit
  ; Refuse to install into an existing non-empty directory that does not belong to Zan (protects /D=... misuse).
  IfFileExists "$INSTDIR\${ZAN_MARKER}" allow_install
  FindFirst $0 $1 "$INSTDIR\*.*"
  StrCmp $1 "" done_check
  check_next:
    StrCmp $1 "." next_entry
    StrCmp $1 ".." next_entry
    FindClose $0
    MessageBox MB_ICONSTOP|MB_OK "Target directory $INSTDIR is not empty and is not an existing ${APP_NAME} installation. Aborting to protect existing files."
    Abort
  next_entry:
    FindNext $0 $1
    StrCmp $1 "" done_check check_next
  done_check:
    FindClose $0
  allow_install:
FunctionEnd

Function LaunchZan
  Exec '"$INSTDIR\chrome.exe" --zan-shell-dir="$INSTDIR\zan-shell" --user-data-dir="$LOCALAPPDATA\Zan\User Data"'
FunctionEnd

Section "Install" SecMain
  SetOutPath "$INSTDIR"
  SetOverwrite on
  File /r "${STAGEDIR}\*.*"

  ; Stamp ownership marker for upgrade verification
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

  ; Register Zan as a Windows Default Browser option (HKCU per-user Capabilities + ZanHTML ProgID)
  WriteRegStr HKCU "Software\Classes\${PROGID_HTML}" "" "Zan HTML Document"
  WriteRegStr HKCU "Software\Classes\${PROGID_HTML}\DefaultIcon" "" "$INSTDIR\chrome.exe,0"
  WriteRegStr HKCU "Software\Classes\${PROGID_HTML}\Application" "ApplicationName" "${APP_NAME}"
  WriteRegStr HKCU "Software\Classes\${PROGID_HTML}\Application" "ApplicationDescription" "Zan Browser"
  WriteRegStr HKCU "Software\Classes\${PROGID_HTML}\Application" "ApplicationIcon" "$INSTDIR\chrome.exe,0"
  WriteRegStr HKCU "Software\Classes\${PROGID_HTML}\shell\open\command" "" '"$INSTDIR\chrome.exe" --zan-shell-dir="$INSTDIR\zan-shell" --user-data-dir="$LOCALAPPDATA\Zan\User Data" --single-argument %1'

  WriteRegStr HKCU "${CLIENT_KEY}" "" "${APP_NAME}"
  WriteRegStr HKCU "${CLIENT_KEY}\DefaultIcon" "" "$INSTDIR\chrome.exe,0"
  WriteRegStr HKCU "${CLIENT_KEY}\shell\open\command" "" '"$INSTDIR\chrome.exe" --zan-shell-dir="$INSTDIR\zan-shell" --user-data-dir="$LOCALAPPDATA\Zan\User Data"'
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities" "ApplicationName" "${APP_NAME}"
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities" "ApplicationDescription" "Zan Browser"
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities" "ApplicationIcon" "$INSTDIR\chrome.exe,0"
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities\Startmenu" "StartMenuInternet" "${APP_NAME}"
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities\URLAssociations" "http" "${PROGID_HTML}"
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities\URLAssociations" "https" "${PROGID_HTML}"
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities\FileAssociations" ".htm" "${PROGID_HTML}"
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities\FileAssociations" ".html" "${PROGID_HTML}"
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities\FileAssociations" ".shtml" "${PROGID_HTML}"
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities\FileAssociations" ".xht" "${PROGID_HTML}"
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities\FileAssociations" ".xhtml" "${PROGID_HTML}"
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities\FileAssociations" ".webp" "${PROGID_HTML}"
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities\FileAssociations" ".pdf" "${PROGID_HTML}"
  WriteRegStr HKCU "Software\RegisteredApplications" "${APP_NAME}" "${CLIENT_KEY}\Capabilities"
  System::Call 'shell32.dll::SHChangeNotify(i 0x08000000, i 0, i 0, i 0)'
SectionEnd

Section "Uninstall"
  ; Only remove shared shortcuts and default-browser registry entries if this instance still owns InstallLocation.
  ReadRegStr $0 HKCU "${UNINSTALL_KEY}" "InstallLocation"
  StrCmp $0 "" remove_shared
  StrCmp $0 "$INSTDIR" remove_shared skip_shared

  remove_shared:
    Delete "$DESKTOP\${APP_NAME}.lnk"
    Delete "$SMPROGRAMS\${APP_NAME}\${APP_NAME}.lnk"
    Delete "$SMPROGRAMS\${APP_NAME}\Uninstall ${APP_NAME}.lnk"
    RMDir "$SMPROGRAMS\${APP_NAME}"
    DeleteRegValue HKCU "Software\RegisteredApplications" "${APP_NAME}"
    DeleteRegKey HKCU "${CLIENT_KEY}"
    DeleteRegKey HKCU "Software\Classes\${PROGID_HTML}"
    DeleteRegKey HKCU "${UNINSTALL_KEY}"
    System::Call 'shell32.dll::SHChangeNotify(i 0x08000000, i 0, i 0, i 0)'

  skip_shared:
  ; Remove ONLY files and empty subdirectories recorded in the Zan install manifest (never recursive RMDir /r)
  !ifdef UNINSTALL_MANIFEST
    !include "${UNINSTALL_MANIFEST}"
  !else
    Delete "$INSTDIR\chrome.exe"
    Delete "$INSTDIR\Launch Zan.vbs"
    Delete "$INSTDIR\zan.cmd"
  !endif
  Delete "$INSTDIR\${ZAN_MARKER}"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
SectionEnd
