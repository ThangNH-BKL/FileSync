#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
# Builds both MFC apps and Tests.exe; includes actual ExtensionFilter and loopback tests.
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8617.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'Inherited build or tests failed'}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python){& python (Join-Path $PSScriptRoot 'Check-V8618-Source.py');if($LASTEXITCODE -ne 0){throw 'V8.6.18 source audit failed'}}
Write-Host 'PASS V8.6.18 Windows build and Tests.exe. Check the Log filter tests and loopback output above.'
