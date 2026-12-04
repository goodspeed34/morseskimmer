; SPDX-License-Identifier: GPL-3.0-or-later
Unicode True
RequestExecutionLevel user
SetCompressor /SOLID lzma
!include "MUI2.nsh"
!include "x64.nsh"

!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\MorseSkimmer"
!define MUI_ICON "..\src\icons\app.ico"

Name "Morse Skimmer ${PRODUCT_VERSION}"
OutFile "${SETUP}"
InstallDir "$LOCALAPPDATA\Programs\Morse Skimmer"
InstallDirRegKey HKCU "${UNINSTALL_KEY}" "InstallLocation"
VIProductVersion "${NUMERIC_VERSION}"
VIAddVersionKey "ProductName" "Morse Skimmer"
VIAddVersionKey "FileDescription" "Morse Skimmer Setup"
VIAddVersionKey "FileVersion" "${PRODUCT_VERSION}"
VIAddVersionKey "ProductVersion" "${PRODUCT_VERSION}"
VIAddVersionKey "LegalCopyright" "Copyright (C) 2026 Gong BI1XJT"

!insertmacro MUI_PAGE_LICENSE "${PAYLOAD}\LICENSE"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_RUN "$INSTDIR\MorseSkimmer.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Run Morse Skimmer"
!define MUI_FINISHPAGE_SHOWREADME
!define MUI_FINISHPAGE_SHOWREADME_TEXT "Create a desktop shortcut"
!define MUI_FINISHPAGE_SHOWREADME_FUNCTION CreateDesktopShortcut
!define MUI_FINISHPAGE_SHOWREADME_NOTCHECKED
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Function .onInit
    ${IfNot} ${RunningX64}
        MessageBox MB_OK|MB_ICONSTOP "Morse Skimmer requires a 64-bit Windows installation." /SD IDOK
        SetErrorLevel 1
        Abort
    ${EndIf}
FunctionEnd

Function CreateDesktopShortcut
    ${IfNot} ${FileExists} "$DESKTOP\Morse Skimmer.lnk"
        SetOutPath "$INSTDIR"
        ClearErrors
        CreateShortcut "$DESKTOP\Morse Skimmer.lnk" "$INSTDIR\MorseSkimmer.exe"
        ${IfNot} ${Errors}
            WriteRegDWORD HKCU "${UNINSTALL_KEY}" "DesktopShortcut" 1
        ${EndIf}
    ${EndIf}
FunctionEnd

Section "Morse Skimmer"
    SetOutPath "$INSTDIR"
    File /r "${PAYLOAD}\*"
    WriteUninstaller "$INSTDIR\Uninstall.exe"
    CreateShortcut "$SMPROGRAMS\Morse Skimmer.lnk" "$INSTDIR\MorseSkimmer.exe"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "Morse Skimmer"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${PRODUCT_VERSION}"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\MorseSkimmer.exe"
    WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
    WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
    WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
SectionEnd

Section "Uninstall"
    Delete "$SMPROGRAMS\Morse Skimmer.lnk"
    ReadRegDWORD $0 HKCU "${UNINSTALL_KEY}" "DesktopShortcut"
    ${If} $0 == 1
        Delete "$DESKTOP\Morse Skimmer.lnk"
    ${EndIf}
    DeleteRegKey HKCU "${UNINSTALL_KEY}"
    Delete "$INSTDIR\MorseSkimmer.exe"
    Delete "$INSTDIR\MorseSkimmerSdrConsole.dll"
    Delete "$INSTDIR\mfc140u.dll"
    Delete "$INSTDIR\msvcp140.dll"
    Delete "$INSTDIR\vcruntime140.dll"
    Delete "$INSTDIR\vcruntime140_1.dll"
    Delete "$INSTDIR\README.md"
    Delete "$INSTDIR\CHANGELOG.md"
    Delete "$INSTDIR\LICENSE"
    Delete "$INSTDIR\THIRD-PARTY.md"
    Delete "$INSTDIR\WINPTHREADS-COPYING"
    Delete "$INSTDIR\locale\zh_CN\LC_MESSAGES\morseskimmer.mo"
    RMDir "$INSTDIR\locale\zh_CN\LC_MESSAGES"
    RMDir "$INSTDIR\locale\zh_CN"
    RMDir "$INSTDIR\locale"
    Delete "$INSTDIR\Uninstall.exe"
    RMDir "$INSTDIR"
SectionEnd
