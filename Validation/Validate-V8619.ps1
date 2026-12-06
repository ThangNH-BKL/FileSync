#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
# Inherited script builds the complete solution and runs Tests.exe, including
# the new real filesystem tests in test_v8619_retention.cpp.
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8618.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'Inherited MSVC build or Tests.exe failed'}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python){& python (Join-Path $PSScriptRoot 'Check-V8619-Source.py');if($LASTEXITCODE -ne 0){throw 'V8.6.19 source audit failed'}}
Write-Host 'PASS inherited Windows build and Tests.exe, including retention tests.'
Write-Host 'Manual acceptance still required: checkbox, selected-root consent, active transfers, restart, real HDD load and Explorer.'
