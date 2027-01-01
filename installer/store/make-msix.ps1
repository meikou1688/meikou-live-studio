# 把免安裝版資料夾做成 Microsoft Store 用的 MSIX 套件（沒有簽章；上架後由微軟簽章）
#   pwsh installer/store/make-msix.ps1 -Source <免安裝版資料夾> -Build 132 -OutFile out.msix
# 會直接修改 Source 資料夾（拿掉虛擬攝影機元件、放進圖示與套件資訊）。
param(
  [Parameter(Mandatory)][string]$Source,
  [Parameter(Mandatory)][int]$Build,
  [Parameter(Mandatory)][string]$OutFile,
  [string]$Series = '2.0'
)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$Source = (Resolve-Path $Source).Path
if (-not (Test-Path "$Source\bin\64bit\meikou-live-studio.exe")) { throw "meikou-live-studio.exe not found in $Source" }

# Windows SDK 工具（makeappx、makepri）
$kits = "${env:ProgramFiles(x86)}\Windows Kits\10\bin"
$sdk = Get-ChildItem $kits -Directory -Filter '10.*' |
  Where-Object { Test-Path "$($_.FullName)\x64\makeappx.exe" } |
  Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
if (-not $sdk) { throw 'Windows SDK (makeappx) not found' }
$bin = "$($sdk.FullName)\x64"

# 商店版不含虛擬攝影機：要用系統管理員權限寫入系統，移除程式時清不掉（政策 10.2.7）
Get-ChildItem $Source -Recurse -Filter 'obs-virtualcam-module*.dll' | ForEach-Object {
  Write-Host "removed: $($_.FullName)"
  Remove-Item $_.FullName -Force
}

# 商店規定第四段一定是 0，所以用編譯編號當第三段：2.0.0-m2.132 → 2.0.132.0
$version = "$Series.$Build.0"
$id = Get-Content "$here\identity.json" -Raw -Encoding utf8 | ConvertFrom-Json
$xml = Get-Content "$here\AppxManifest.xml" -Raw -Encoding utf8
$values = @{
  NAME = $id.name; PUBLISHER = $id.publisher; PUBLISHERDISPLAYNAME = $id.publisherDisplayName
  DISPLAYNAME = $id.displayName; VERSION = $version
}
foreach ($k in $values.Keys) { $xml = $xml.Replace("@$k@", [Security.SecurityElement]::Escape($values[$k])) }

# 圖示索引（resources.pri）只掃描圖示，不要把上千個外掛語言檔也算進去
$pri = Join-Path ([IO.Path]::GetTempPath()) ("meikou-pri-" + [guid]::NewGuid())
New-Item -ItemType Directory $pri | Out-Null
Copy-Item "$here\Assets" $pri -Recurse
Set-Content "$pri\AppxManifest.xml" $xml -Encoding utf8 -NoNewline
& "$bin\makepri.exe" createconfig /cf "$pri.xml" /dq zh-TW /pv 10.0.0 /o
if ($LASTEXITCODE -ne 0) { throw 'makepri createconfig failed' }
# 預設會把高解析度圖示拆成另外的資源套件；我們只有一個套件，所以全部放進同一份 resources.pri
[xml]$cfg = Get-Content "$pri.xml" -Raw
$split = $cfg.resources.SelectSingleNode('packaging')
if ($split) { [void]$cfg.resources.RemoveChild($split); $cfg.Save("$pri.xml") }
& "$bin\makepri.exe" new /pr $pri /cf "$pri.xml" /mn "$pri\AppxManifest.xml" /of "$pri\resources.pri" /o
if ($LASTEXITCODE -ne 0) { throw 'makepri new failed' }
Copy-Item "$pri\*" $Source -Recurse -Force
Remove-Item $pri, "$pri.xml" -Recurse -Force

& "$bin\makeappx.exe" pack /d $Source /p $OutFile /o /h SHA256
if ($LASTEXITCODE -ne 0) { throw 'makeappx failed' }
Write-Host "MSIX $($id.name) $version → $OutFile（$([math]::Round((Get-Item $OutFile).Length / 1MB, 1)) MB）"
