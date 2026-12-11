; Zan Windows Machine Installer (NSIS 3.12+)
; Per-machine admin install strictly to 64-bit Program Files (%ProgramFiles%\Zan):
;   $INSTDIR\Application\       (committed full portable tree with chrome.exe & zan-version.json)
;   $INSTDIR\ZanLauncher.exe    (fixed entrypoint; forwards --single-argument verbatim)
;   $INSTDIR\zan.ico            (stable icon for shortcuts & HKLM ProgIDs)
;   $INSTDIR\.zan-installed     (atomically committed ownership marker)
;   $INSTDIR\Uninstall.exe      (admin uninstaller inside PF64)
; Built via: makensis -DVERSION=0.4.6 -DVERSION_NUM=0.4.6.0 -DSTAGEDIR=... -DOUTFILE=... scripts/release/zan-installer.nsi

!include "MUI2.nsh"
!include "FileFunc.nsh"
!include "LogicLib.nsh"

!ifndef VERSION
  !define VERSION "0.4.6"
!endif

!define APP_NAME "Zan"
!define PUBLISHER "AFK-surf"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan"
!define CLIENT_KEY "Software\Clients\StartMenuInternet\Zan"
!define PROGID_HTML "ZanHTML"
!define ZAN_MARKER ".zan-installed"
!define ZAN_STAGING_MARKER ".zan-staging"
!define MACHINE_LAYOUT_LINE "layout=machine-application-v1"
!define APP_DIR "Application"
!define APP_STAGING "Application.staging"
!define APP_OLD "Application.old"
!define TRUSTED_INSTALLER_SID "S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464"

Name "${APP_NAME} ${VERSION}"
OutFile "${OUTFILE}"
Unicode True
RequestExecutionLevel admin
InstallDir "$PROGRAMFILES64\${APP_NAME}"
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

; Uninstall.exe only exists once Setup writes it out, so it is Authenticode-signed here, while the
; installer is compiled (package-win.mjs defines UNINST_SIGN_CMD when signing is on); unsigned, it
; would ask for elevation as an unknown publisher. A failed signing fails the build.
!ifdef UNINST_SIGN_CMD
  !uninstfinalize '${UNINST_SIGN_CMD} "%1"' = 0
!endif

!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_TEXT "${APP_NAME} ${VERSION} has been installed to $INSTDIR.$\r$\n$\r$\nOpen ${APP_NAME} from the Start Menu or Desktop shortcut so it starts with your standard user profile."

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

; Shared security & validation helpers used identically by installer and uninstaller.
!macro DEFINE_SECURITY_HELPERS UN
  ; Harden $PLUGINSDIR before any plugin DLL is extracted, restrict DLL search order to System32,
  ; verify administrator token, and acquire machine-wide installer mutex.
  Function ${UN}HardenProcessAndPlugins
    InitPluginsDir
    ExecWait '"$SYSDIR\icacls.exe" "$PLUGINSDIR" /inheritance:r /grant:r "*S-1-5-18:(OI)(CI)F" /grant:r "*S-1-5-32-544:(OI)(CI)F" /Q' $0
    ${If} $0 != 0
      MessageBox MB_ICONSTOP|MB_OK "Failed to secure temporary installer directory ($PLUGINSDIR)." /SD IDOK
      SetErrorLevel 10
      Abort
    ${EndIf}
    ; LOAD_LIBRARY_SEARCH_SYSTEM32 = 0x00000800 (fail-closed if unsupported/rejected)
    System::Call 'kernel32::SetDefaultDllDirectories(i 0x00000800) i .r0'
    ${If} $0 == 0
      MessageBox MB_ICONSTOP|MB_OK "Failed to harden DLL search order." /SD IDOK
      SetErrorLevel 10
      Abort
    ${EndIf}
    ; Verify real administrator token (guards silent invocation when UAC is disabled).
    System::Call 'shell32::IsUserAnAdmin() i .r0'
    ${If} $0 != 1
      MessageBox MB_ICONSTOP|MB_OK "Administrator privileges are required for ${APP_NAME} setup." /SD IDOK
      SetErrorLevel 5
      Abort
    ${EndIf}
    ; Serialize concurrent Setup / Uninstall runs via a machine-wide kernel mutex.
    System::Call 'kernel32::CreateMutexW(p 0, i 1, w "Global\ZanMachineInstallerLock") p .r0 ?e'
    Pop $1
    ${If} $0 == 0
    ${OrIf} $1 == 183 ; ERROR_ALREADY_EXISTS
      MessageBox MB_ICONSTOP|MB_OK "Another ${APP_NAME} installation or uninstallation is already in progress." /SD IDOK
      SetErrorLevel 4
      Abort
    ${EndIf}
  FunctionEnd

  ; Enforce exact fixed 64-bit Program Files\Zan path (reject any /D= or _?= override).
  Function ${UN}AssertFixedInstallDir
    StrCpy $0 "$PROGRAMFILES64\${APP_NAME}"
    ${If} "$INSTDIR" != "$0"
      MessageBox MB_ICONSTOP|MB_OK "Custom install directories are not supported. ${APP_NAME} must be installed to $0 (got $INSTDIR)." /SD IDOK
      SetErrorLevel 11
      Abort
    ${EndIf}
  FunctionEnd

  ; Reject reparse points (symlinks / junctions) on directory path passed in $R0.
  ; Only ERROR_FILE_NOT_FOUND (2) / ERROR_PATH_NOT_FOUND (3) counts as absent ($R1 = 0).
  ; Any other GetFileAttributesW error fails closed (rc=12).
  Function ${UN}AssertNotReparseDir
    System::Call 'kernel32::GetFileAttributesW(w R0) i .r0 ?e'
    Pop $1
    ${If} $0 == -1
      ${If} $1 == 2
      ${OrIf} $1 == 3
        StrCpy $R1 "0"
        Return
      ${EndIf}
      MessageBox MB_ICONSTOP|MB_OK "Unable to query attributes for $R0 (error $1)." /SD IDOK
      SetErrorLevel 12
      Abort
    ${EndIf}
    IntOp $1 $0 & 0x0400 ; FILE_ATTRIBUTE_REPARSE_POINT
    ${If} $1 != 0
      MessageBox MB_ICONSTOP|MB_OK "Refusing to operate on reparse point (symlink/junction): $R0" /SD IDOK
      SetErrorLevel 12
      Abort
    ${EndIf}
    IntOp $1 $0 & 0x0010 ; FILE_ATTRIBUTE_DIRECTORY
    ${If} $1 == 0
      MessageBox MB_ICONSTOP|MB_OK "Expected directory but found file at: $R0" /SD IDOK
      SetErrorLevel 12
      Abort
    ${EndIf}
    StrCpy $R1 "1"
  FunctionEnd

  ; Validate an existing file/object at $R0: absent (err 2/3) is allowed; any other query error,
  ; reparse point, or unsafe binary ACL aborts fail-closed.
  Function ${UN}AssertSafeExistingObject
    System::Call 'kernel32::GetFileAttributesW(w R0) i .r0 ?e'
    Pop $1
    ${If} $0 == -1
      ${If} $1 == 2
      ${OrIf} $1 == 3
        Return
      ${EndIf}
      MessageBox MB_ICONSTOP|MB_OK "Unable to query attributes for $R0 (error $1)." /SD IDOK
      SetErrorLevel 12
      Abort
    ${EndIf}
    IntOp $1 $0 & 0x0400 ; FILE_ATTRIBUTE_REPARSE_POINT
    ${If} $1 != 0
      MessageBox MB_ICONSTOP|MB_OK "Refusing to operate on reparse point: $R0" /SD IDOK
      SetErrorLevel 12
      Abort
    ${EndIf}
    Call ${UN}AssertSafeDirACL
  FunctionEnd

  ; Fail-closed Win32 binary security descriptor check for existing directory $R0:
  ;   - Rejects GetNamedSecurityInfoW failures, NULL owner, and NULL DACL (Everyone Full Control)
  ;   - Rejects owner SID other than BA (S-1-5-32-544), SY (S-1-5-18), or TrustedInstaller
  ;   - Iterates every ACE via GetAclInformation + GetAce (no fixed SDDL string buffer limit)
  ;   - Rejects any ACE type other than ACCESS_ALLOWED_ACE_TYPE (0) or ACCESS_DENIED_ACE_TYPE (1)
  ;   - Rejects any non-admin allow ACE with any bit outside READ/EXECUTE/SYNCHRONIZE (0xA01200A9)
  Function ${UN}AssertSafeDirACL
    ; SE_FILE_OBJECT = 1, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION = 5
    System::Call 'advapi32::GetNamedSecurityInfoW(w R0, i 1, i 5, *p .r1, p 0, *p .r2, p 0, *p .r3) i .r0'
    ${If} $0 != 0
      MessageBox MB_ICONSTOP|MB_OK "Unable to inspect security descriptor of $R0 (error $0)." /SD IDOK
      SetErrorLevel 13
      Abort
    ${EndIf}
    ${If} $1 == 0
    ${OrIf} $2 == 0
      System::Call 'kernel32::LocalFree(p r3)'
      Goto bad_acl_${UN}
    ${EndIf}

    ; Verify owner SID
    System::Call 'advapi32::ConvertSidToStringSidW(p r1, *p .r4) i .r0'
    ${If} $0 == 0
      System::Call 'kernel32::LocalFree(p r3)'
      Goto bad_acl_${UN}
    ${EndIf}
    System::Call 'kernel32::lstrcpynW(w .r5, p r4, i 128) p .r0'
    System::Call 'kernel32::LocalFree(p r4)'
    ${If} $0 == 0
      System::Call 'kernel32::LocalFree(p r3)'
      Goto bad_acl_${UN}
    ${EndIf}
    ${If} $5 != "S-1-5-32-544"
    ${AndIf} $5 != "S-1-5-18"
    ${AndIf} $5 != "${TRUSTED_INSTALLER_SID}"
      System::Call 'kernel32::LocalFree(p r3)'
      Goto bad_acl_${UN}
    ${EndIf}

    ; Read AceCount from ACL_SIZE_INFORMATION (AclSizeInformation = 2, 12 bytes)
    System::Call '*(i 0, i 0, i 0) p .r6'
    System::Call 'advapi32::GetAclInformation(p r2, p r6, i 12, i 2) i .r0'
    ${If} $0 == 0
      System::Free $6
      System::Call 'kernel32::LocalFree(p r3)'
      Goto bad_acl_${UN}
    ${EndIf}
    System::Call '*$6(i .r7)'
    System::Free $6

    StrCpy $8 0
    ${DoWhile} $8 < $7
      System::Call 'advapi32::GetAce(p r2, i r8, *p .r9) i .r0'
      ${If} $0 == 0
        System::Call 'kernel32::LocalFree(p r3)'
        Goto bad_acl_${UN}
      ${EndIf}
      ; ACE_HEADER (AceType:1, AceFlags:1, AceSize:2) + AccessMask:4
      System::Call '*$9(&i1 .r4, &i1 .r5, &i2, i .r6)'
      ${If} $4 == 1 ; ACCESS_DENIED_ACE_TYPE restricts access only
        IntOp $8 $8 + 1
        ${Continue}
      ${EndIf}
      ${If} $4 != 0 ; Reject any unknown/callback/object ACE type fail-closed
        System::Call 'kernel32::LocalFree(p r3)'
        Goto bad_acl_${UN}
      ${EndIf}
      ; ACCESS_ALLOWED_ACE_TYPE: SidStart is at offset 8
      IntOp $R3 $9 + 8
      System::Call 'advapi32::ConvertSidToStringSidW(p R3, *p .R4) i .r0'
      ${If} $0 == 0
        System::Call 'kernel32::LocalFree(p r3)'
        Goto bad_acl_${UN}
      ${EndIf}
      System::Call 'kernel32::lstrcpynW(w .R5, p R4, i 128) p .r0'
      System::Call 'kernel32::LocalFree(p R4)'
      ${If} $0 == 0
        System::Call 'kernel32::LocalFree(p r3)'
        Goto bad_acl_${UN}
      ${EndIf}

      ${If} $R5 == "S-1-5-18"
      ${OrIf} $R5 == "S-1-5-32-544"
      ${OrIf} $R5 == "${TRUSTED_INSTALLER_SID}"
        IntOp $8 $8 + 1
        ${Continue}
      ${EndIf}
      ${If} $R5 == "S-1-3-0" ; CREATOR OWNER allowed only when INHERIT_ONLY_ACE (0x08) is set
        IntOp $R6 $5 & 0x08
        ${If} $R6 != 0
          IntOp $8 $8 + 1
          ${Continue}
        ${EndIf}
        System::Call 'kernel32::LocalFree(p r3)'
        Goto bad_acl_${UN}
      ${EndIf}
      ; Any non-admin trustee must have zero bits outside READ/EXECUTE/SYNCHRONIZE (0xA01200A9)
      IntOp $R6 $6 & 0x5FEDFF56
      ${If} $R6 != 0
        System::Call 'kernel32::LocalFree(p r3)'
        Goto bad_acl_${UN}
      ${EndIf}
      IntOp $8 $8 + 1
    ${Loop}
    System::Call 'kernel32::LocalFree(p r3)'
    Return

    bad_acl_${UN}:
      MessageBox MB_ICONSTOP|MB_OK "Refusing to proceed: $R0 has NULL DACL, unsafe owner, unsupported ACE, or non-administrator write permissions." /SD IDOK
      SetErrorLevel 13
      Abort
  FunctionEnd

  ; Validate parent PF64 (reparse + ACL), $INSTDIR, existing Application(.old/.staging) subtrees,
  ; and existing root/app files that Setup or Uninstall will overwrite, restore, or delete.
  ; Sets $R8 = 1 if $INSTDIR exists, 0 if absent.
  Function ${UN}AssertProtectedTree
    StrCpy $R0 "$PROGRAMFILES64"
    Call ${UN}AssertNotReparseDir
    ${If} $R1 != "1"
      SetErrorLevel 12
      Abort
    ${EndIf}
    Call ${UN}AssertSafeDirACL

    StrCpy $R0 "$INSTDIR"
    Call ${UN}AssertNotReparseDir
    StrCpy $R8 "$R1"
    ${If} $R8 == "1"
      Call ${UN}AssertSafeDirACL
    ${EndIf}

    StrCpy $R0 "$INSTDIR\${APP_DIR}"
    Call ${UN}AssertNotReparseDir
    ${If} $R1 == "1"
      Call ${UN}AssertSafeDirACL
    ${EndIf}

    StrCpy $R0 "$INSTDIR\${APP_OLD}"
    Call ${UN}AssertNotReparseDir
    ${If} $R1 == "1"
      Call ${UN}AssertSafeDirACL
    ${EndIf}

    StrCpy $R0 "$INSTDIR\${APP_STAGING}"
    Call ${UN}AssertNotReparseDir
    ${If} $R1 == "1"
      Call ${UN}AssertSafeDirACL
    ${EndIf}

    ; Validate existing root & key app files that have independent per-file DACLs
    ${If} $R8 == "1"
      StrCpy $R0 "$INSTDIR\ZanLauncher.exe"
      Call ${UN}AssertSafeExistingObject
      StrCpy $R0 "$INSTDIR\ZanLauncher.exe.old"
      Call ${UN}AssertSafeExistingObject
      StrCpy $R0 "$INSTDIR\zan-updater.exe"
      Call ${UN}AssertSafeExistingObject
      StrCpy $R0 "$INSTDIR\zan-updater.exe.old"
      Call ${UN}AssertSafeExistingObject
      StrCpy $R0 "$INSTDIR\zan.ico"
      Call ${UN}AssertSafeExistingObject
      StrCpy $R0 "$INSTDIR\Uninstall.exe"
      Call ${UN}AssertSafeExistingObject
      StrCpy $R0 "$INSTDIR\${ZAN_MARKER}"
      Call ${UN}AssertSafeExistingObject
      StrCpy $R0 "$INSTDIR\${ZAN_MARKER}.tmp"
      Call ${UN}AssertSafeExistingObject
      StrCpy $R0 "$INSTDIR\${ZAN_STAGING_MARKER}"
      Call ${UN}AssertSafeExistingObject
      StrCpy $R0 "$INSTDIR\${ZAN_STAGING_MARKER}.tmp"
      Call ${UN}AssertSafeExistingObject
      StrCpy $R0 "$INSTDIR\${APP_DIR}\chrome.exe"
      Call ${UN}AssertSafeExistingObject
      StrCpy $R0 "$INSTDIR\${APP_DIR}\zan-version.json"
      Call ${UN}AssertSafeExistingObject
      StrCpy $R0 "$INSTDIR\${APP_DIR}\ZanLauncher.exe"
      Call ${UN}AssertSafeExistingObject
      StrCpy $R0 "$INSTDIR\${APP_DIR}\zan-updater.exe"
      Call ${UN}AssertSafeExistingObject
    ${EndIf}
  FunctionEnd

  ; Check whether marker file $R0 exists and contains MACHINE_LAYOUT_LINE. Sets $R1 = 1 if valid, 0 otherwise.
  Function ${UN}HasMachineMarkerFile
    StrCpy $R1 "0"
    IfFileExists "$R0" 0 done_marker_${UN}
    ClearErrors
    FileOpen $0 "$R0" r
    IfErrors done_marker_${UN}
    ${Do}
      FileRead $0 $1
      ${If} $1 == ""
        ${ExitDo}
      ${EndIf}
      ; Strip trailing CR/LF
      StrCpy $2 $1 "" -2
      ${If} $2 == "$\r$\n"
        StrCpy $1 $1 -2
      ${Else}
        StrCpy $2 $1 "" -1
        ${If} $2 == "$\n"
        ${OrIf} $2 == "$\r"
          StrCpy $1 $1 -1
        ${EndIf}
      ${EndIf}
      ${If} $1 == "${MACHINE_LAYOUT_LINE}"
        StrCpy $R1 "1"
        ${ExitDo}
      ${EndIf}
    ${Loop}
    FileClose $0
    done_marker_${UN}:
  FunctionEnd

  ; Check whether any browser binary in $INSTDIR\Application is currently mapped/locked.
  ; Aborts with exit code 3 if Zan is running.
  Function ${UN}AssertBrowserNotRunning
    StrCpy $R2 "$INSTDIR\${APP_DIR}\chrome.exe"
    Call ${UN}AssertFileNotLocked
    StrCpy $R2 "$INSTDIR\${APP_DIR}\chrome.dll"
    Call ${UN}AssertFileNotLocked
    StrCpy $R2 "$INSTDIR\${APP_DIR}\zan_invar_shell.dll"
    Call ${UN}AssertFileNotLocked
  FunctionEnd

  Function ${UN}AssertFileNotLocked
    IfFileExists "$R2" 0 done_lock_${UN}
    ; GENERIC_READ|GENERIC_WRITE = 0xC0000000, dwShareMode = 0, OPEN_EXISTING = 3
    System::Call 'kernel32::CreateFileW(w R2, i 0xC0000000, i 0, p 0, i 3, i 0x80, p 0) p .r0'
    ${If} $0 == -1
      MessageBox MB_ICONSTOP|MB_OK "${APP_NAME} is currently running ($R2 is in use). Please close all ${APP_NAME} windows and try again." /SD IDOK
      SetErrorLevel 3
      Abort
    ${EndIf}
    System::Call 'kernel32::CloseHandle(p r0)'
    done_lock_${UN}:
  FunctionEnd
!macroend

!insertmacro DEFINE_SECURITY_HELPERS ""
!insertmacro DEFINE_SECURITY_HELPERS "un."

Function .onInit
  SetRegView 64
  SetShellVarContext all
  Call HardenProcessAndPlugins
  Call AssertFixedInstallDir
  Call AssertProtectedTree

  ; If $INSTDIR already exists, allow only if empty or owned by Zan machine marker (.zan-installed or .zan-staging).
  ${If} $R8 == "1"
    StrCpy $R0 "$INSTDIR\${ZAN_MARKER}"
    Call HasMachineMarkerFile
    ${If} $R1 == "1"
      Return
    ${EndIf}
    StrCpy $R0 "$INSTDIR\${ZAN_STAGING_MARKER}"
    Call HasMachineMarkerFile
    ${If} $R1 == "1"
      Return
    ${EndIf}
    FindFirst $0 $1 "$INSTDIR\*.*"
    ${DoWhile} $1 != ""
      ${If} $1 != "."
      ${AndIf} $1 != ".."
      ${AndIf} $1 != "${ZAN_STAGING_MARKER}.tmp"
        FindClose $0
        MessageBox MB_ICONSTOP|MB_OK "Target directory $INSTDIR is not empty and does not belong to ${APP_NAME}. Aborting." /SD IDOK
        SetErrorLevel 14
        Abort
      ${EndIf}
      FindNext $0 $1
    ${Loop}
    FindClose $0
  ${EndIf}
FunctionEnd

Section "Install" SecMain
  SetRegView 64
  SetShellVarContext all
  CreateDirectory "$INSTDIR"

  ; Record protected in-progress marker before touching payload so an interrupted first install can recover on retry.
  FileOpen $9 "$INSTDIR\${ZAN_STAGING_MARKER}.tmp" w
  FileWrite $9 "zan=${VERSION}$\r$\n${MACHINE_LAYOUT_LINE}$\r$\n"
  FileClose $9
  System::Call 'kernel32::MoveFileExW(w "$INSTDIR\${ZAN_STAGING_MARKER}.tmp", w "$INSTDIR\${ZAN_STAGING_MARKER}", i 9) i .r0'
  ${If} $0 == 0
    MessageBox MB_ICONSTOP|MB_OK "Failed to write staging marker." /SD IDOK
    SetErrorLevel 16
    Abort
  ${EndIf}

  ; 1. Refuse upgrade while browser binaries in Application are running
  Call AssertBrowserNotRunning

  ; 2. Clean any leftover staging dir (fail-closed if cleanup cannot complete).
  ; Note: if Application is absent/incomplete and Application.old exists from an interrupted swap,
  ; NEVER promote unverified Application.old back into Application — keep Application.old as backup
  ; and stage a fresh, verified tree directly from this Setup payload.
  System::Call 'kernel32::GetFileAttributesW(w "$INSTDIR\${APP_STAGING}") i .r0 ?e'
  Pop $1
  ${If} $0 != -1
    ClearErrors
    RMDir /r "$INSTDIR\${APP_STAGING}"
    System::Call 'kernel32::GetFileAttributesW(w "$INSTDIR\${APP_STAGING}") i .r0 ?e'
    Pop $1
    ${If} ${Errors}
    ${OrIf} $0 != -1
      Goto stage_failed
    ${EndIf}
  ${ElseIf} $1 != 2
  ${AndIf} $1 != 3
    Goto stage_failed
  ${EndIf}

  ; If Application exists without chrome.exe (partial/broken), remove it before staging (preserving Application.old).
  System::Call 'kernel32::GetFileAttributesW(w "$INSTDIR\${APP_DIR}") i .r0 ?e'
  Pop $1
  ${If} $0 != -1
    IfFileExists "$INSTDIR\${APP_DIR}\chrome.exe" clean_old_if_active
      ClearErrors
      RMDir /r "$INSTDIR\${APP_DIR}"
      System::Call 'kernel32::GetFileAttributesW(w "$INSTDIR\${APP_DIR}") i .r0 ?e'
      Pop $1
      ${If} ${Errors}
      ${OrIf} $0 != -1
        Goto recover_failed
      ${EndIf}
      Goto start_staging
    clean_old_if_active:
    ; Active Application exists: clear any stale Application.old before rotating Application -> Application.old
    System::Call 'kernel32::GetFileAttributesW(w "$INSTDIR\${APP_OLD}") i .r0 ?e'
    Pop $1
    ${If} $0 != -1
      ClearErrors
      RMDir /r "$INSTDIR\${APP_OLD}"
      System::Call 'kernel32::GetFileAttributesW(w "$INSTDIR\${APP_OLD}") i .r0 ?e'
      Pop $1
      ${If} ${Errors}
      ${OrIf} $0 != -1
        Goto recover_failed
      ${EndIf}
    ${ElseIf} $1 != 2
    ${AndIf} $1 != 3
      Goto recover_failed
    ${EndIf}
  ${ElseIf} $1 != 2
  ${AndIf} $1 != 3
    Goto recover_failed
  ${EndIf}
  start_staging:

  ; 4. Stage complete portable tree on the same volume into $INSTDIR\Application.staging
  SetOutPath "$INSTDIR\${APP_STAGING}"
  SetOverwrite on
  File /r "${STAGEDIR}\*.*"

  ; Verify staged payload completeness before mutating active Application
  IfFileExists "$INSTDIR\${APP_STAGING}\chrome.exe" 0 stage_failed
  IfFileExists "$INSTDIR\${APP_STAGING}\zan-version.json" 0 stage_failed

  ; Grant Chromium AppContainer RX ACL inside staging BEFORE swap (absolute System32 path)
  nsExec::ExecToLog '"$SYSDIR\icacls.exe" "$INSTDIR\${APP_STAGING}" /grant "*S-1-15-2-1:(OI)(CI)(RX)" /grant "*S-1-15-2-2:(OI)(CI)(RX)" /T /Q'
  Pop $0
  ${If} $0 != 0
    Goto stage_failed
  ${EndIf}

  ; Release CWD handle on Application.staging before renaming it on Windows
  SetOutPath "$INSTDIR"

  ; Re-check browser not started during extraction
  Call AssertBrowserNotRunning

  ; 5. Swap trees: Application -> Application.old, Application.staging -> Application
  StrCpy $R7 "0"
  System::Call 'kernel32::GetFileAttributesW(w "$INSTDIR\${APP_DIR}") i .r0'
  ${If} $0 != -1
    ClearErrors
    Rename "$INSTDIR\${APP_DIR}" "$INSTDIR\${APP_OLD}"
    IfErrors stage_failed
    StrCpy $R7 "1"
  ${EndIf}
  ClearErrors
  Rename "$INSTDIR\${APP_STAGING}" "$INSTDIR\${APP_DIR}"
  ${If} ${Errors}
    ${If} $R7 == "1"
      Rename "$INSTDIR\${APP_OLD}" "$INSTDIR\${APP_DIR}"
    ${EndIf}
    Goto stage_failed
  ${EndIf}

  ; 6. Install fixed root ZanLauncher.exe, zan-updater.exe (outside Application\ so machine updates never lock swap), zan.ico, and Uninstall.exe
  SetOutPath "$INSTDIR"
  IfFileExists "$INSTDIR\ZanLauncher.exe" 0 write_launcher
    Delete "$INSTDIR\ZanLauncher.exe.old"
    Rename "$INSTDIR\ZanLauncher.exe" "$INSTDIR\ZanLauncher.exe.old"
  write_launcher:
  File "${STAGEDIR}\ZanLauncher.exe"
  IfFileExists "$INSTDIR\zan-updater.exe" 0 write_updater
    Delete "$INSTDIR\zan-updater.exe.old"
    Rename "$INSTDIR\zan-updater.exe" "$INSTDIR\zan-updater.exe.old"
  write_updater:
  File "${STAGEDIR}\zan-updater.exe"
  File "${STAGEDIR}\zan.ico"
  WriteUninstaller "$INSTDIR\Uninstall.exe"

  ; Atomically commit ownership marker (.zan-installed.tmp -> .zan-installed)
  FileOpen $9 "$INSTDIR\${ZAN_MARKER}.tmp" w
  FileWrite $9 "zan=${VERSION}$\r$\n${MACHINE_LAYOUT_LINE}$\r$\n"
  FileClose $9
  ; MOVEFILE_REPLACE_EXISTING (1) | MOVEFILE_WRITE_THROUGH (8) = 9
  System::Call 'kernel32::MoveFileExW(w "$INSTDIR\${ZAN_MARKER}.tmp", w "$INSTDIR\${ZAN_MARKER}", i 9) i .r0'
  ${If} $0 == 0
    MessageBox MB_ICONSTOP|MB_OK "Failed to commit installation marker." /SD IDOK
    SetErrorLevel 16
    Abort
  ${EndIf}

  ; 7. Public Start Menu & Desktop shortcuts (SetShellVarContext all)
  CreateDirectory "$SMPROGRAMS\${APP_NAME}"
  CreateShortcut "$SMPROGRAMS\${APP_NAME}\${APP_NAME}.lnk" "$INSTDIR\ZanLauncher.exe" "" "$INSTDIR\zan.ico" 0
  CreateShortcut "$SMPROGRAMS\${APP_NAME}\Uninstall ${APP_NAME}.lnk" "$INSTDIR\Uninstall.exe"
  CreateShortcut "$DESKTOP\${APP_NAME}.lnk" "$INSTDIR\ZanLauncher.exe" "" "$INSTDIR\zan.ico" 0

  ; 8. Register in 64-bit HKLM (Add/Remove Programs & Default Browser)
  ${GetSize} "$INSTDIR\${APP_DIR}" "/S=0K" $0 $1 $2
  IntFmt $0 "0x%08X" $0
  WriteRegStr HKLM "${UNINSTALL_KEY}" "DisplayName" "${APP_NAME}"
  WriteRegStr HKLM "${UNINSTALL_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${UNINSTALL_KEY}" "Publisher" "${PUBLISHER}"
  WriteRegStr HKLM "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKLM "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\zan.ico,0"
  WriteRegStr HKLM "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKLM "${UNINSTALL_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKLM "${UNINSTALL_KEY}" "NoModify" 1
  WriteRegDWORD HKLM "${UNINSTALL_KEY}" "NoRepair" 1
  WriteRegDWORD HKLM "${UNINSTALL_KEY}" "EstimatedSize" "$0"

  WriteRegStr HKLM "Software\Classes\${PROGID_HTML}" "" "Zan HTML Document"
  WriteRegStr HKLM "Software\Classes\${PROGID_HTML}\DefaultIcon" "" "$INSTDIR\zan.ico,0"
  WriteRegStr HKLM "Software\Classes\${PROGID_HTML}\Application" "ApplicationName" "${APP_NAME}"
  WriteRegStr HKLM "Software\Classes\${PROGID_HTML}\Application" "ApplicationDescription" "Zan Browser"
  WriteRegStr HKLM "Software\Classes\${PROGID_HTML}\Application" "ApplicationIcon" "$INSTDIR\zan.ico,0"
  WriteRegStr HKLM "Software\Classes\${PROGID_HTML}\shell\open\command" "" '"$INSTDIR\ZanLauncher.exe" --single-argument %1'

  WriteRegStr HKLM "${CLIENT_KEY}" "" "${APP_NAME}"
  WriteRegStr HKLM "${CLIENT_KEY}\DefaultIcon" "" "$INSTDIR\zan.ico,0"
  WriteRegStr HKLM "${CLIENT_KEY}\shell\open\command" "" '"$INSTDIR\ZanLauncher.exe"'
  WriteRegStr HKLM "${CLIENT_KEY}\Capabilities" "ApplicationName" "${APP_NAME}"
  WriteRegStr HKLM "${CLIENT_KEY}\Capabilities" "ApplicationDescription" "Zan Browser"
  WriteRegStr HKLM "${CLIENT_KEY}\Capabilities" "ApplicationIcon" "$INSTDIR\zan.ico,0"
  WriteRegStr HKLM "${CLIENT_KEY}\Capabilities\Startmenu" "StartMenuInternet" "${APP_NAME}"
  WriteRegStr HKLM "${CLIENT_KEY}\Capabilities\URLAssociations" "http" "${PROGID_HTML}"
  WriteRegStr HKLM "${CLIENT_KEY}\Capabilities\URLAssociations" "https" "${PROGID_HTML}"
  WriteRegStr HKLM "${CLIENT_KEY}\Capabilities\FileAssociations" ".htm" "${PROGID_HTML}"
  WriteRegStr HKLM "${CLIENT_KEY}\Capabilities\FileAssociations" ".html" "${PROGID_HTML}"
  WriteRegStr HKLM "${CLIENT_KEY}\Capabilities\FileAssociations" ".shtml" "${PROGID_HTML}"
  WriteRegStr HKLM "${CLIENT_KEY}\Capabilities\FileAssociations" ".xht" "${PROGID_HTML}"
  WriteRegStr HKLM "${CLIENT_KEY}\Capabilities\FileAssociations" ".xhtml" "${PROGID_HTML}"
  WriteRegStr HKLM "${CLIENT_KEY}\Capabilities\FileAssociations" ".webp" "${PROGID_HTML}"
  WriteRegStr HKLM "${CLIENT_KEY}\Capabilities\FileAssociations" ".pdf" "${PROGID_HTML}"
  WriteRegStr HKLM "Software\RegisteredApplications" "${APP_NAME}" "${CLIENT_KEY}\Capabilities"
  System::Call 'shell32.dll::SHChangeNotify(i 0x08000000, i 0, i 0, i 0)'

  ; 9. Clean up old backup and staging marker after successful commit
  IfFileExists "$INSTDIR\${APP_OLD}\*.*" 0 +2
    RMDir /r "$INSTDIR\${APP_OLD}"
  Delete "$INSTDIR\ZanLauncher.exe.old"
  Delete "$INSTDIR\zan-updater.exe.old"
  Delete "$INSTDIR\${ZAN_STAGING_MARKER}"
  Delete "$INSTDIR\${ZAN_STAGING_MARKER}.tmp"
  Return

  recover_failed:
    MessageBox MB_ICONSTOP|MB_OK "Unable to recover previous ${APP_NAME} installation (${APP_OLD} preserved). Close all ${APP_NAME} processes and retry." /SD IDOK
    SetErrorLevel 15
    Abort

  stage_failed:
    RMDir /r "$INSTDIR\${APP_STAGING}"
    MessageBox MB_ICONSTOP|MB_OK "Failed to stage or activate ${APP_NAME} ${VERSION}. Existing installation was preserved." /SD IDOK
    SetErrorLevel 15
    Abort
SectionEnd

Function un.onInit
  SetRegView 64
  SetShellVarContext all
  Call un.HardenProcessAndPlugins
  Call un.AssertFixedInstallDir
  ; Validate root + all existing Application(.old/.staging) reparse points & binary ACLs BEFORE modifying anything.
  Call un.AssertProtectedTree
  ${If} $R8 != "1"
    MessageBox MB_ICONSTOP|MB_OK "Refusing to uninstall: $INSTDIR does not exist." /SD IDOK
    SetErrorLevel 14
    Abort
  ${EndIf}
  StrCpy $R0 "$INSTDIR\${ZAN_MARKER}"
  Call un.HasMachineMarkerFile
  ${If} $R1 != "1"
    MessageBox MB_ICONSTOP|MB_OK "Refusing to uninstall: $INSTDIR is missing valid ${ZAN_MARKER}." /SD IDOK
    SetErrorLevel 14
    Abort
  ${EndIf}
  Call un.AssertBrowserNotRunning
FunctionEnd

; Delete file $R0 and verify it is actually absent (ERROR_FILE_NOT_FOUND=2 / ERROR_PATH_NOT_FOUND=3).
; Sets $R1 = 1 on success, 0 if the file still exists or cannot be queried.
Function un.DeleteFileChecked
  Delete "$R0"
  System::Call 'kernel32::GetFileAttributesW(w R0) i .r0 ?e'
  Pop $1
  ${If} $0 == -1
    ${If} $1 == 2
    ${OrIf} $1 == 3
      StrCpy $R1 "1"
      Return
    ${EndIf}
  ${EndIf}
  StrCpy $R1 "0"
FunctionEnd

Section "Uninstall"
  SetRegView 64
  SetShellVarContext all
  SetOutPath "$TEMP"

  ; 1. Remove explicit Zan-owned payload directories AND root payload files FIRST and verify every removal.
  ; If any payload file (dir or root file like zan.ico / ZanLauncher.exe) is locked, abort with rc=15
  ; BEFORE removing HKLM Uninstall entry, shortcuts, marker, or Uninstall.exe so retry remains available.
  StrCpy $R0 "$INSTDIR\${APP_DIR}"
  Call un.AssertNotReparseDir
  ${If} $R1 == "1"
    ClearErrors
    RMDir /r "$INSTDIR\${APP_DIR}"
    System::Call 'kernel32::GetFileAttributesW(w "$INSTDIR\${APP_DIR}") i .r0 ?e'
    Pop $1
    ${If} ${Errors}
    ${OrIf} $0 != -1
      Goto uninst_busy
    ${EndIf}
    ${If} $1 != 2
    ${AndIf} $1 != 3
      Goto uninst_busy
    ${EndIf}
  ${EndIf}

  StrCpy $R0 "$INSTDIR\${APP_OLD}"
  Call un.AssertNotReparseDir
  ${If} $R1 == "1"
    ClearErrors
    RMDir /r "$INSTDIR\${APP_OLD}"
    System::Call 'kernel32::GetFileAttributesW(w "$INSTDIR\${APP_OLD}") i .r0 ?e'
    Pop $1
    ${If} ${Errors}
    ${OrIf} $0 != -1
      Goto uninst_busy
    ${EndIf}
    ${If} $1 != 2
    ${AndIf} $1 != 3
      Goto uninst_busy
    ${EndIf}
  ${EndIf}

  StrCpy $R0 "$INSTDIR\${APP_STAGING}"
  Call un.AssertNotReparseDir
  ${If} $R1 == "1"
    ClearErrors
    RMDir /r "$INSTDIR\${APP_STAGING}"
    System::Call 'kernel32::GetFileAttributesW(w "$INSTDIR\${APP_STAGING}") i .r0 ?e'
    Pop $1
    ${If} ${Errors}
    ${OrIf} $0 != -1
      Goto uninst_busy
    ${EndIf}
    ${If} $1 != 2
    ${AndIf} $1 != 3
      Goto uninst_busy
    ${EndIf}
  ${EndIf}

  ; Checked deletion of root payload files before revoking HKLM/shortcuts/marker/Uninstall.exe
  StrCpy $R0 "$INSTDIR\ZanLauncher.exe"
  Call un.DeleteFileChecked
  ${If} $R1 != "1"
    Goto uninst_busy
  ${EndIf}
  StrCpy $R0 "$INSTDIR\ZanLauncher.exe.old"
  Call un.DeleteFileChecked
  ${If} $R1 != "1"
    Goto uninst_busy
  ${EndIf}
  StrCpy $R0 "$INSTDIR\zan-updater.exe"
  Call un.DeleteFileChecked
  ${If} $R1 != "1"
    Goto uninst_busy
  ${EndIf}
  StrCpy $R0 "$INSTDIR\zan-updater.exe.old"
  Call un.DeleteFileChecked
  ${If} $R1 != "1"
    Goto uninst_busy
  ${EndIf}
  StrCpy $R0 "$INSTDIR\zan.ico"
  Call un.DeleteFileChecked
  ${If} $R1 != "1"
    Goto uninst_busy
  ${EndIf}

  ; 2. All payload dirs and root payload files removed cleanly: now remove shortcuts, HKLM64, markers, and uninstaller.
  Delete "$DESKTOP\${APP_NAME}.lnk"
  Delete "$SMPROGRAMS\${APP_NAME}\${APP_NAME}.lnk"
  Delete "$SMPROGRAMS\${APP_NAME}\Uninstall ${APP_NAME}.lnk"
  RMDir "$SMPROGRAMS\${APP_NAME}"

  DeleteRegValue HKLM "Software\RegisteredApplications" "${APP_NAME}"
  DeleteRegKey HKLM "${CLIENT_KEY}"
  DeleteRegKey HKLM "Software\Classes\${PROGID_HTML}"
  DeleteRegKey HKLM "${UNINSTALL_KEY}"
  System::Call 'shell32.dll::SHChangeNotify(i 0x08000000, i 0, i 0, i 0)'

  Delete "$INSTDIR\${ZAN_MARKER}"
  Delete "$INSTDIR\${ZAN_MARKER}.tmp"
  Delete "$INSTDIR\${ZAN_STAGING_MARKER}"
  Delete "$INSTDIR\${ZAN_STAGING_MARKER}.tmp"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
  Return

  uninst_busy:
    MessageBox MB_ICONSTOP|MB_OK "Unable to remove ${APP_NAME} files (a file in $INSTDIR is in use). Close all programs using ${APP_NAME} and retry uninstall." /SD IDOK
    SetErrorLevel 15
    Abort
SectionEnd
