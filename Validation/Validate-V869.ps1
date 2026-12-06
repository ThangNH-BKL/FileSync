#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
$root=Join-Path $PSScriptRoot '..'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Check-V869-Source.ps1')
if($LASTEXITCODE -ne 0){ throw 'V8.6.9 source checks failed' }
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V866.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){ throw 'V8.6.6 inherited build/test failed' }
$work=Join-Path $PSScriptRoot ('_build_v869_'+$Configuration)
New-Item -ItemType Directory -Force -Path $work | Out-Null
Push-Location $work
try {
    & cl.exe /nologo /std:c++17 /EHsc /W4 /WX /I"$root\Common" "/Fe:SafeDeferredSyncPolicy.exe" (Join-Path $root 'Tests\Portable\test_v869_deferred.cpp')
    if($LASTEXITCODE -ne 0){throw 'V8.6.9 portable policy compile failed'}
    & (Join-Path $work 'SafeDeferredSyncPolicy.exe')
    if($LASTEXITCODE -ne 0){throw 'V8.6.9 deferred policy failed'}
} finally {Pop-Location}
Write-Host 'PASS: inherited MSVC tests and V8.6.9 retry policy.'
Write-Host 'REQUIRES: Windows end-to-end producer-held file, real TCP, crash/power-loss, scale soak.'
