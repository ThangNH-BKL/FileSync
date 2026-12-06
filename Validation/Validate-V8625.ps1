#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8624.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'Windows build or loopback tests failed'}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python){& python (Join-Path $PSScriptRoot 'Check-V8625-Source.py');if($LASTEXITCODE -ne 0){throw 'V8625 audit failed'}}
$work=Join-Path ([System.IO.Path]::GetTempPath()) ('fsync_v8625_'+[guid]::NewGuid().ToString('N'))
$source=Join-Path $PSScriptRoot '..\Tests\Portable\test_v8625_verification_benchmark.cpp'
New-Item -ItemType Directory -Path $work | Out-Null
Push-Location $work
try {
    & cl.exe /nologo /std:c++17 /EHsc /W4 /WX '/Fe:VerificationBenchmark.exe' $source
    if($LASTEXITCODE -ne 0){throw 'MSVC verification options build failed'}
    & (Join-Path $work 'VerificationBenchmark.exe')
    if($LASTEXITCODE -ne 0){throw 'Verification options test failed'}
} finally {
    Pop-Location
    Remove-Item -LiteralPath $work -Recurse -Force
}
Write-Host 'Manual MFC: verify both checkboxes visible, saved, disabled during Start/schedule, restored after Stop. Run warm inventory twice with identical inputs and compare PERF_COMPARE result=DONE lines.'
