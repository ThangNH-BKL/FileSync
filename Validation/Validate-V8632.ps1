#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release',[switch]$Million,[switch]$LongWait)
$ErrorActionPreference='Stop'
if($LongWait){$env:FILESYNC_V8632_LONG_TEST='1'}
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8631.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'Native MSVC build or inherited tests failed'}
$root=Split-Path -Parent $PSScriptRoot
$work=Join-Path ([System.IO.Path]::GetTempPath()) ('fsync_v8632_'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
Push-Location $work
try {
 & cl.exe /nologo /std:c++17 /EHsc /O2 /W4 /Fe:SegmentedQueue.exe (Join-Path $root 'Tests\Portable\test_v8632_segmented_queue.cpp')
 if($LASTEXITCODE -ne 0){throw 'SegmentedQueue MSVC build failed'}
 & (Join-Path $work 'SegmentedQueue.exe')
 if($LASTEXITCODE -ne 0){throw 'SegmentedQueue test failed'}
 if($Million){& (Join-Path $work 'SegmentedQueue.exe') 1000000;if($LASTEXITCODE -ne 0){throw 'Million-record test failed'}}
} finally {Pop-Location;Remove-Item -LiteralPath $work -Recurse -Force}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python){& python (Join-Path $PSScriptRoot 'Check-V8632-Source.py');if($LASTEXITCODE -ne 0){throw 'V8632 source audit failed'}}
Write-Host 'Manual: real HDD/SSD, long waiting, slow RAW, pause/reconnect, low disk, crash/restart, 100-300 endpoints; compare CPU/RAM and SHA256.'
