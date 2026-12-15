; Meikou Live Studio 2（libobs 原生版）安裝程式
; 由 CI 呼叫：makensis /DVERSION=2.0.0-m2.1 /DVIVERSION=2.0.0.1 /DSRCDIR=<rundir> /DOUTFILE=<exe> installer\meikou.nsi
Unicode true
ManifestDPIAware true
!include "MUI2.nsh"
!include "FileFunc.nsh"

!ifndef VERSION
  !define VERSION "2.0.0-dev"
!endif
!ifndef VIVERSION
  !define VIVERSION "2.0.0.0"
!endif

!define VCAM_GUID "D0B19391-1678-4BD8-8E59-B737BD5EFFEC" ; 跟 meikou/src/VirtualCam.hpp 一樣
!define APPNAME "Meikou Live Studio 2"
!define APPEXE "meikou-live-studio.exe"
!define UNINSTKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\MeikouLiveStudio2"

Name "${APPNAME}"
Caption "${APPNAME} ${VERSION} 安裝程式"
OutFile "${OUTFILE}"
InstallDir "$LOCALAPPDATA\Programs\${APPNAME}"
InstallDirRegKey HKCU "Software\${APPNAME}" "InstallDir"
RequestExecutionLevel user
SetCompressor /SOLID lzma
SetCompressorDictSize 64
BrandingText "${APPNAME} ${VERSION}"

VIProductVersion "${VIVERSION}"
VIAddVersionKey /LANG=1028 "ProductName" "${APPNAME}"
VIAddVersionKey /LANG=1028 "FileDescription" "${APPNAME} 安裝程式"
VIAddVersionKey /LANG=1028 "CompanyName" "Meikou"
VIAddVersionKey /LANG=1028 "LegalCopyright" "Meikou. Built on libobs (GPL-2.0-or-later)."
VIAddVersionKey /LANG=1028 "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=1028 "ProductVersion" "${VERSION}"

!define MUI_ICON "..\meikou\resources\meikou.ico"
!define MUI_UNICON "..\meikou\resources\meikou.ico"
; 一鍵自動安裝：不問路徑、不用按下一步，裝好自動開啟（也支援 /S 靜默安裝）
!define MUI_INSTFILESPAGE_COLORS "FFFFFF 0B1020"
AutoCloseWindow true
ShowInstDetails nevershow
ShowUninstDetails nevershow

!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "TradChinese"

; 內建虛擬攝影機的元件會被會議軟體或瀏覽器（Zoom、Meet、Teams、WebEX…）載入使用。
; Windows 不能覆寫使用中的 DLL，但可以改名：舊檔改名移開，新檔照常寫入，會議軟體重開後就用新版。
; 移開的舊檔下次安裝時（已經沒人使用）會刪掉。$R9 = 檔案完整路徑
Function MoveAsideIfInUse
  Push $R8
  Delete "$R9.old*"          ; 先清掉以前移開、現在沒人用的舊檔
  IfFileExists "$R9" 0 mai_done
  Delete "$R9"
  IfFileExists "$R9" 0 mai_done
  StrCpy $R8 0
mai_loop:
  IntOp $R8 $R8 + 1
  IntCmp $R8 50 mai_done mai_try mai_done
mai_try:
  IfFileExists "$R9.old$R8" mai_loop
  ClearErrors
  Rename "$R9" "$R9.old$R8"
  IfErrors mai_loop
  DetailPrint "使用中的舊檔已移開：$R9"
  Delete /REBOOTOK "$R9.old$R8"
mai_done:
  Pop $R8
FunctionEnd

Section "Install"
  nsExec::Exec 'taskkill /IM "${APPEXE}" /F'
  nsExec::Exec 'taskkill /IM "meikou-tailnet.exe" /F' ; 內建 Tailscale 連線元件
  Sleep 500
  StrCpy $R9 "$INSTDIR\core\win-dshow\data\obs-virtualcam-module64.dll"
  Call MoveAsideIfInUse
  StrCpy $R9 "$INSTDIR\core\win-dshow\data\obs-virtualcam-module32.dll"
  Call MoveAsideIfInUse
  ; 舊版的外掛與資料先清掉，避免殘留不相容的檔案
  RMDir /r "$INSTDIR\bin"
  RMDir /r "$INSTDIR\obs-plugins"
  RMDir /r "$INSTDIR\data"
  SetOutPath "$INSTDIR"
  File /r /x "*.pdb" /x "*.lib" /x "*.exp" "${SRCDIR}\*"
  File "/oname=meikou.ico" "..\meikou\resources\meikou.ico"
  WriteUninstaller "$INSTDIR\Uninstall.exe"

  ; 捷徑的工作目錄要在 bin\64bit
  SetOutPath "$INSTDIR\bin\64bit"
  CreateDirectory "$SMPROGRAMS\${APPNAME}"
  CreateShortcut "$SMPROGRAMS\${APPNAME}\${APPNAME}.lnk" "$INSTDIR\bin\64bit\${APPEXE}" "" "$INSTDIR\meikou.ico"
  CreateShortcut "$SMPROGRAMS\${APPNAME}\解除安裝 ${APPNAME}.lnk" "$INSTDIR\Uninstall.exe"
  CreateShortcut "$DESKTOP\${APPNAME}.lnk" "$INSTDIR\bin\64bit\${APPEXE}" "" "$INSTDIR\meikou.ico"

  WriteRegStr HKCU "Software\${APPNAME}" "InstallDir" "$INSTDIR"
  WriteRegStr HKCU "${UNINSTKEY}" "DisplayName" "${APPNAME}"
  WriteRegStr HKCU "${UNINSTKEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINSTKEY}" "Publisher" "Meikou"
  WriteRegStr HKCU "${UNINSTKEY}" "DisplayIcon" "$INSTDIR\meikou.ico"
  WriteRegStr HKCU "${UNINSTKEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINSTKEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKCU "${UNINSTKEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINSTKEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTKEY}" "NoRepair" 1
  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  IntFmt $0 "0x%08X" $0
  WriteRegDWORD HKCU "${UNINSTKEY}" "EstimatedSize" "$0"

  ; 裝完直接開啟（靜默安裝 /S 時不開）
  IfSilent +3
  SetOutPath "$INSTDIR\bin\64bit"
  Exec '"$INSTDIR\bin\64bit\${APPEXE}"'
SectionEnd

Section "Uninstall"
  nsExec::Exec 'taskkill /IM "${APPEXE}" /F'
  nsExec::Exec 'taskkill /IM "meikou-tailnet.exe" /F'
  Sleep 500
  ; 有註冊內建虛擬攝影機（Meikou Virtual Camera）就先移除註冊（會請求系統管理員允許）
  SetRegView 64
  ReadRegStr $1 HKCR "CLSID\{${VCAM_GUID}}\InprocServer32" ""
  SetRegView 32
  ReadRegStr $2 HKCR "CLSID\{${VCAM_GUID}}\InprocServer32" ""
  SetRegView default
  StrCmp "$1$2" "" vcam_done
  ExecShellWait "runas" "$WINDIR\Sysnative\cmd.exe" '/c ""$WINDIR\System32\regsvr32.exe" /s /u "$1" & "$WINDIR\SysWOW64\regsvr32.exe" /s /u "$2""' SW_HIDE
vcam_done:
  Delete "$DESKTOP\${APPNAME}.lnk"
  RMDir /r "$SMPROGRAMS\${APPNAME}"
  RMDir /r /REBOOTOK "$INSTDIR" ; 會議軟體還開著、正在用虛擬攝影機的元件時，那個檔案重新開機後才刪得掉
  DeleteRegKey HKCU "${UNINSTKEY}"
  DeleteRegKey HKCU "Software\${APPNAME}"
  ; 移除程式時一併清掉記住的視窗版面（重新安裝會回到預設版面）；專案與其他設定保留
  DeleteRegKey HKCU "Software\Meikou\Meikou Live Studio\window"
SectionEnd
