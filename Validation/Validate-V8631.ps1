#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'MSVC build or native Tests.exe failed'}
$root=Split-Path -Parent $PSScriptRoot
$work=Join-Path ([System.IO.Path]::GetTempPath()) ('fsync_v8631_'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
Push-Location $work
try {
 & cl.exe /nologo /std:c++17 /EHsc /W4 /Fe:FairRecovery.exe (Join-Path $root 'Tests\Portable\test_v8631_fair_recovery.cpp') (Join-Path $root 'Common\ExtensionFilter.cpp') (Join-Path $root 'Common\Protocol.cpp')
 if($LASTEXITCODE -ne 0){throw 'V8631 portable native build failed'}
 & (Join-Path $work 'FairRecovery.exe')
 if($LASTEXITCODE -ne 0){throw 'V8631 portable native tests failed'}
} finally {Pop-Location;Remove-Item -LiteralPath $work -Recurse -Force}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python){& python (Join-Path $PSScriptRoot 'Check-V8631-Source.py');if($LASTEXITCODE -ne 0){throw 'V8631 source audit failed'}}
Write-Host 'Manual acceptance still required: upgrade both endpoints, slow RAW, disconnect during transfer, restart, verify WAL replay and SHA256, four HostKeys on one PC.'
