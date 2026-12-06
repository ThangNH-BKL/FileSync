#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8628.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'Windows build/tests failed'}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python){& python (Join-Path $PSScriptRoot 'Check-V8629-Source.py');if($LASTEXITCODE -ne 0){throw 'V8629 audit failed'}}
Write-Host 'Manual: Stop/Start with Skip .log ON/OFF, confirm All (*) remains selected, verify completed report and Client layout at production DPI.'
