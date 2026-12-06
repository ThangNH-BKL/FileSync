#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8625.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'Windows build/tests failed'}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python){& python (Join-Path $PSScriptRoot 'Check-V8628-Source.py');if($LASTEXITCODE -ne 0){throw 'V8628 audit failed'}}
Write-Host 'Verify report and binding errors on isolated Windows hosts before production.'
