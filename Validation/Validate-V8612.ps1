#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
$root=Join-Path $PSScriptRoot '..'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8611.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'Inherited V8.6.11 MFC build and tests failed'}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python){& python (Join-Path $PSScriptRoot 'Check-V8612-Source.py'); if($LASTEXITCODE -ne 0){throw 'V8.6.12 source audit failed'}}
$work=Join-Path $PSScriptRoot ('_build_v8612_'+$Configuration)
New-Item -ItemType Directory -Force -Path $work | Out-Null
Push-Location $work
try {
 & cl.exe /nologo /std:c++17 /EHsc /W4 /WX "/Fe:V8612UiPolicy.exe" (Join-Path $root 'Tests\Portable\test_v8612_ui_and_identity.cpp')
 if($LASTEXITCODE -ne 0){throw 'V8.6.12 identity/tree parser compile failed'}
 & (Join-Path $work 'V8612UiPolicy.exe')
 if($LASTEXITCODE -ne 0){throw 'V8.6.12 identity/tree parser failed'}
} finally {Pop-Location}
Write-Host 'PASS V8.6.12: MSVC/MFC build, inherited regression and portable identity/tree checks.'
Write-Host 'PENDING manual on Windows: double-launch, tray Exit, locked files, different privileges, MFC Tree paths, 100-300 clients.'
