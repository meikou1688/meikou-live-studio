# 用測試憑證簽章後，像使用者一樣安裝 MSIX，從套件啟動程式跑完整自動巡檢，再移除。
# 只在 CI 的測試機使用（會把測試憑證加進這台電腦的信任清單）。
param(
  [Parameter(Mandatory)][string]$Msix,
  [Parameter(Mandatory)][string]$Report,   # 放報告與截圖的資料夾
  [string]$Rtmp = ''
)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force $Report | Out-Null
$Report = (Resolve-Path $Report).Path
$id = Get-Content "$PSScriptRoot\identity.json" -Raw -Encoding utf8 | ConvertFrom-Json
$signtool = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\10.*\x64\signtool.exe" | Sort-Object FullName -Descending | Select-Object -First 1

# 測試憑證（每次現做，只存在這台測試機）
$cert = New-SelfSignedCertificate -Type Custom -Subject $id.publisher -KeyUsage DigitalSignature -FriendlyName 'Meikou CI test' `
  -CertStoreLocation 'Cert:\CurrentUser\My' -TextExtension @('2.5.29.37={text}1.3.6.1.5.5.7.3.3', '2.5.29.19={text}')
$cer = Join-Path ([IO.Path]::GetTempPath()) 'meikou-ci-test.cer'
Export-Certificate -Cert $cert -FilePath $cer | Out-Null
Import-Certificate -FilePath $cer -CertStoreLocation 'Cert:\LocalMachine\TrustedPeople' | Out-Null
$signed = Join-Path ([IO.Path]::GetTempPath()) 'meikou-ci-test.msix'
Copy-Item $Msix $signed -Force
& $signtool.FullName sign /fd SHA256 /sha1 $cert.Thumbprint $signed
if ($LASTEXITCODE -ne 0) { throw 'signtool failed' }

$r = [ordered]@{}
Add-AppxPackage -Path $signed
$pkg = Get-AppxPackage -Name $id.name
if (-not $pkg) { throw 'package not installed' }
$r.installed_version = $pkg.Version
$r.firewall_rules = @(Get-NetFirewallApplicationFilter -ErrorAction SilentlyContinue | Where-Object { $_.Program -like "*$($pkg.PackageFullName)*" }).Count
Write-Host "installed: $($pkg.PackageFullName)（防火牆規則 $($r.firewall_rules) 條）"

# 跟從開始功能表開啟一樣，由 Windows 啟動套件裡的程式（才會有套件身分）
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class PackagedApp {
  [ComImport, Guid("2e941141-7f97-4756-ba1d-9decde894a3d"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
  interface IApplicationActivationManager {
    [PreserveSig] int ActivateApplication([MarshalAs(UnmanagedType.LPWStr)] string id, [MarshalAs(UnmanagedType.LPWStr)] string args, int options, out uint pid);
  }
  [ComImport, Guid("45BA127D-10A8-46EA-8AB7-56EA9078943C")] class ApplicationActivationManager { }
  public static uint Start(string id, string args) {
    uint pid;
    Marshal.ThrowExceptionForHR(((IApplicationActivationManager)new ApplicationActivationManager()).ActivateApplication(id, args, 0, out pid));
    return pid;
  }
}
'@
$appArgs = "--selftest --report `"$Report\report.json`" --shots `"$Report`""
if ($Rtmp) { $appArgs += " --rtmp $Rtmp" }
$appPid = [PackagedApp]::Start("$($pkg.PackageFamilyName)!MeikouLiveStudio", $appArgs)
Write-Host "started pid $appPid"
$p = Get-Process -Id $appPid -ErrorAction SilentlyContinue
if ($p -and -not $p.WaitForExit(600000)) { $p.Kill(); Write-Host 'SELFTEST TIMEOUT' }
Start-Sleep 1

# 紀錄檔：套件寫到 AppData 的檔案在套件自己的資料夾
foreach ($d in "$env:TEMP\meikou-selftest\logs", "$env:LOCALAPPDATA\Packages\$($pkg.PackageFamilyName)\LocalCache\Local\Temp\meikou-selftest\logs") {
  if (Test-Path $d) { Write-Host "logs: $d"; Copy-Item "$d\*" $Report -Force }
}

Remove-AppxPackage -Package $pkg.PackageFullName
$r.removed = -not (Get-AppxPackage -Name $id.name)
$r | ConvertTo-Json | Set-Content "$Report\install.json" -Encoding utf8
Get-Content "$Report\install.json"

if (-not (Test-Path "$Report\report.json")) { throw '沒有巡檢報告' }
$rep = Get-Content "$Report\report.json" -Raw -Encoding utf8 | ConvertFrom-Json
Write-Host "商店版巡檢：$($rep.passed) 項通過、$($rep.failed) 項失敗、$($rep.warnings) 項提醒"
foreach ($c in $rep.checks) { if ($c.result -ne 'pass') { Write-Host "  [$($c.result)] $($c.section)／$($c.name)　$($c.detail)" } }
if (-not $rep.store) { throw '程式沒有以套件身分執行' }
if ($rep.failed -ne 0) { throw "商店版巡檢有 $($rep.failed) 項失敗" }
if (-not $r.removed) { throw '套件沒有移除乾淨' }
