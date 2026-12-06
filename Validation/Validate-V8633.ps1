#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release',[switch]$Million,[switch]$LongWait)
$ErrorActionPreference='Stop'
$root=Split-Path -Parent $PSScriptRoot
$args32=@('-Configuration',$Configuration)
if($Million){$args32+='-Million'}
if($LongWait){$args32+='-LongWait'}
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8632.ps1') @args32
if($LASTEXITCODE -ne 0){throw 'MSVC build or inherited native/queue tests failed'}
$work=Join-Path ([System.IO.Path]::GetTempPath()) ('fsync_v8633_'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
Push-Location $work
try {
 & cl.exe /nologo /std:c++17 /EHsc /O2 /W4 /Fe:ClientHealth.exe (Join-Path $root 'Tests\Portable\test_v8633_client_health.cpp')
 if($LASTEXITCODE -ne 0){throw 'Health MSVC build failed'}
 & (Join-Path $work 'ClientHealth.exe')
 if($LASTEXITCODE -ne 0){throw 'Health test failed'}
} finally {Pop-Location;Remove-Item -LiteralPath $work -Recurse -Force}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python){& python (Join-Path $PSScriptRoot 'Check-V8633-Source.py');if($LASTEXITCODE -ne 0){throw 'V8633 source audit failed'}}
Write-Host 'Manual: new Server + old v13 Client (NO REPORT); update Client (OK/WARNING/CRITICAL), two sources same PC, stop/start Server, WAL disk pressure on test volume, stale/offline report, UI 1366x768, sustained RAW and long wait. No Windows notification.'
