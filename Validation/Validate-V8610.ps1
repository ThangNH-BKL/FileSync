#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
$root=Join-Path $PSScriptRoot '..'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V869.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'V8.6.9 inherited MSVC/MFC validation failed'}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python){& python (Join-Path $PSScriptRoot 'Check-V8610-Source.py'); if($LASTEXITCODE -ne 0){throw 'V8.6.10 source audit failed'}}
$work=Join-Path $PSScriptRoot ('_build_v8610_'+$Configuration)
New-Item -ItemType Directory -Force -Path $work | Out-Null
Push-Location $work
try {
 & cl.exe /nologo /std:c++17 /EHsc /W4 /WX /I"$root\Common" "/Fe:HostKeyUi.exe" (Join-Path $root 'Tests\Portable\test_v8610_host_ui.cpp')
 if($LASTEXITCODE -ne 0){throw 'HostKey UI portable compile failed'}
 & (Join-Path $work 'HostKeyUi.exe')
 if($LASTEXITCODE -ne 0){throw 'HostKey UI portable test failed'}
 & cl.exe /nologo /std:c++17 /EHsc /W4 /WX "/Fe:HostButtons.exe" (Join-Path $PSScriptRoot 'PortableServerHostActions.cpp')
 if($LASTEXITCODE -ne 0){throw 'HostKey button layout compile failed'}
 & (Join-Path $work 'HostButtons.exe')
 if($LASTEXITCODE -ne 0){throw 'HostKey button layout failed'}
} finally{Pop-Location}
Write-Host 'PASS: V8.6.10 inherited build & operator policy/tree portable regression tests.'
Write-Host 'PENDING: actual Windows Server GUI 1366x768, 125% DPI, real TCP session pause/resume, 300-Client soak.'
