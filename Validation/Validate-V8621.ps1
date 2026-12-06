#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8620.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'Windows build/tests failed'}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python){& python (Join-Path $PSScriptRoot 'Check-V8621-Source.py');if($LASTEXITCODE -ne 0){throw 'V8621 source audit failed'}}
Write-Host 'PASS Windows build/tests. Manual MFC icon/order/selection acceptance remains required.'
