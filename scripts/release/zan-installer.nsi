; Zan Windows One-Click Installer (NSIS 3.11+)
; Per-user one-click install directly to %LOCALAPPDATA%\Programs\Zan (no UAC elevation required).
; Uses Squirrel/Velopack-style versioned layout (P1-12):
;   $INSTDIR\ZanLauncher.exe      (fixed entrypoint; forwards --single-argument verbatim)
;   $INSTDIR\app-<VERSION>\       (immutable versioned app tree with AppContainer RX ACL)
;   $INSTDIR\current.json         (atomic pointer to active app-<VERSION>)
; Migrates legacy v0.3.0 flat installs cleanly when .zan-installed + root chrome.exe exist (P1-D).
; Built via: makensis -DVERSION=0.3.1 -DSTAGEDIR=... -DUNINSTALL_MANIFEST=... -DOUTFILE=... scripts/release/zan-installer.nsi

!include "MUI2.nsh"
!include "FileFunc.nsh"

!ifndef VERSION
  !define VERSION "0.3.1"
!endif

!define APP_NAME "Zan"
!define PUBLISHER "AFK-surf"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan"
!define CLIENT_KEY "Software\Clients\StartMenuInternet\Zan"
!define PROGID_HTML "ZanHTML"
!define ZAN_MARKER ".zan-installed"
!define APP_SUBDIR "app-${VERSION}"

Name "${APP_NAME} ${VERSION}"
OutFile "${OUTFILE}"
Unicode True
RequestExecutionLevel user
InstallDir "$LOCALAPPDATA\Programs\${APP_NAME}"
!ifdef ZAN_SOLID_LZMA
SetCompressor /SOLID lzma
!else
; Non-solid LZMA with 16 MB dictionary cuts CI packaging from ~208s to ~75-95s
; and halves end-user extraction time while staying within ~5% of solid LZMA size.
SetCompressor lzma
SetCompressorDictSize 16
!endif

; Windows identity of Setup.exe / Uninstall.exe: Zan icon and filled-in version
; resource (VERSION_NUM is VERSION's numeric a.b.c.0 form, required by NSIS).
!ifndef VERSION_NUM
  !define VERSION_NUM "${VERSION}.0"
!endif
!define MUI_ICON "${STAGEDIR}\zan.ico"
!define MUI_UNICON "${STAGEDIR}\zan.ico"
VIProductVersion "${VERSION_NUM}"
VIFileVersion "${VERSION_NUM}"
VIAddVersionKey "ProductName" "${APP_NAME}"
VIAddVersionKey "CompanyName" "${PUBLISHER}"
VIAddVersionKey "FileDescription" "${APP_NAME} Setup"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "Copyright AFK-surf contributors"
VIAddVersionKey "OriginalFilename" "Zan-Setup.exe"
VIAddVersionKey "InternalName" "Zan-Setup"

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
  Exec '"$INSTDIR\ZanLauncher.exe"'
FunctionEnd

Section "Install" SecMain
  ; P1-D: Migrate legacy v0.3.0 flat installation before laying down app-<VERSION>\.
  IfFileExists "$INSTDIR\${ZAN_MARKER}" 0 skip_legacy_migrate
  IfFileExists "$INSTDIR\chrome.exe" 0 skip_legacy_migrate
  IfFileExists "$INSTDIR\Uninstall.exe" 0 skip_legacy_migrate
    DetailPrint "Migrating previous Zan installation to versioned layout..."
    ExecWait '"$INSTDIR\Uninstall.exe" /S _?=$INSTDIR'
    Delete "$INSTDIR\Uninstall.exe"
  skip_legacy_migrate:

  ; Install versioned app tree into $INSTDIR\app-<VERSION>
  SetOutPath "$INSTDIR\${APP_SUBDIR}"
  SetOverwrite on
  File /r "${STAGEDIR}\*.*"

  ; Install fixed ZanLauncher.exe and stable zan.ico at $INSTDIR root (P1-6: icons survive app-* cleanup)
  SetOutPath "$INSTDIR"
  IfFileExists "$INSTDIR\ZanLauncher.exe" 0 write_launcher
    Delete "$INSTDIR\ZanLauncher.exe.old"
    Rename "$INSTDIR\ZanLauncher.exe" "$INSTDIR\ZanLauncher.exe.old"
  write_launcher:
  File "${STAGEDIR}\ZanLauncher.exe"
  File "${STAGEDIR}\zan.ico"

  ; Write current.json pointer for ZanLauncher.exe
  FileOpen $8 "$INSTDIR\current.json" w
  FileWrite $8 '{"version":"${VERSION}","appDir":"${APP_SUBDIR}"}$\r$\n'
  FileClose $8

  ; Stamp ownership marker for upgrade & safe uninstall verification
  FileOpen $9 "$INSTDIR\${ZAN_MARKER}" w
  FileWrite $9 "zan=${VERSION}$\r$\nlayout=versioned-v1$\r$\n"
  FileClose $9

  ; P1-13: Grant AppContainer RX ACL required by Chromium renderer sandbox on Windows
  nsExec::ExecToLog 'icacls "$INSTDIR\${APP_SUBDIR}" /grant *S-1-15-2-1:(OI)(CI)(RX) *S-1-15-2-2:(OI)(CI)(RX) /T /Q'

  ; Write uninstaller
  WriteUninstaller "$INSTDIR\Uninstall.exe"

  ; Start Menu & Desktop shortcuts point to fixed ZanLauncher.exe + stable zan.ico (P1-6)
  CreateDirectory "$SMPROGRAMS\${APP_NAME}"
  CreateShortcut "$SMPROGRAMS\${APP_NAME}\${APP_NAME}.lnk" "$INSTDIR\ZanLauncher.exe" "" "$INSTDIR\zan.ico" 0
  CreateShortcut "$SMPROGRAMS\${APP_NAME}\Uninstall ${APP_NAME}.lnk" "$INSTDIR\Uninstall.exe"
  CreateShortcut "$DESKTOP\${APP_NAME}.lnk" "$INSTDIR\ZanLauncher.exe" "" "$INSTDIR\zan.ico" 0

  ; Register in Add/Remove Programs (HKCU)
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  IntFmt $0 "0x%08X" $0
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "${APP_NAME}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "Publisher" "${PUBLISHER}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\zan.ico,0"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKCU "${UNINSTALL_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "EstimatedSize" "$0"

  ; Register Zan as a Windows Default Browser option (HKCU per-user Capabilities + ZanHTML ProgID)
  ; P0-3: ZanLauncher.exe preserves everything after --single-argument verbatim.
  WriteRegStr HKCU "Software\Classes\${PROGID_HTML}" "" "Zan HTML Document"
  WriteRegStr HKCU "Software\Classes\${PROGID_HTML}\DefaultIcon" "" "$INSTDIR\zan.ico,0"
  WriteRegStr HKCU "Software\Classes\${PROGID_HTML}\Application" "ApplicationName" "${APP_NAME}"
  WriteRegStr HKCU "Software\Classes\${PROGID_HTML}\Application" "ApplicationDescription" "Zan Browser"
  WriteRegStr HKCU "Software\Classes\${PROGID_HTML}\Application" "ApplicationIcon" "$INSTDIR\zan.ico,0"
  WriteRegStr HKCU "Software\Classes\${PROGID_HTML}\shell\open\command" "" '"$INSTDIR\ZanLauncher.exe" --single-argument %1'

  WriteRegStr HKCU "${CLIENT_KEY}" "" "${APP_NAME}"
  WriteRegStr HKCU "${CLIENT_KEY}\DefaultIcon" "" "$INSTDIR\zan.ico,0"
  WriteRegStr HKCU "${CLIENT_KEY}\shell\open\command" "" '"$INSTDIR\ZanLauncher.exe"'
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities" "ApplicationName" "${APP_NAME}"
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities" "ApplicationDescription" "Zan Browser"
  WriteRegStr HKCU "${CLIENT_KEY}\Capabilities" "ApplicationIcon" "$INSTDIR\zan.ico,0"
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
  ; P1-12: Only remove Zan-owned versioned directories (app-* and .staging-app-*) after verifying .zan-installed marker.
  IfFileExists "$INSTDIR\${ZAN_MARKER}" 0 skip_versioned_dirs
    FindFirst $1 $2 "$INSTDIR\app-*"
    loop_app_dirs:
      StrCmp $2 "" done_app_dirs
      RMDir /r "$INSTDIR\$2"
      FindNext $1 $2
      Goto loop_app_dirs
    done_app_dirs:
    FindClose $1

    FindFirst $1 $2 "$INSTDIR\.staging-app-*"
    loop_stage_dirs:
      StrCmp $2 "" done_stage_dirs
      RMDir /r "$INSTDIR\$2"
      FindNext $1 $2
      Goto loop_stage_dirs
    done_stage_dirs:
    FindClose $1
  skip_versioned_dirs:

  Delete "$INSTDIR\ZanLauncher.exe"
  Delete "$INSTDIR\ZanLauncher.exe.old"
  Delete "$INSTDIR\zan.ico"
  Delete "$INSTDIR\current.json"
  Delete "$INSTDIR\${ZAN_MARKER}"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
SectionEnd
