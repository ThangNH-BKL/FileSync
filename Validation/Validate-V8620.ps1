#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8619.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'Windows build/tests failed'}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python){& python (Join-Path $PSScriptRoot 'Check-V8620-Source.py');if($LASTEXITCODE -ne 0){throw 'V8620 source audit failed'}}
Write-Host 'PASS build and tests (includes real loopback and NTFS retention tests). Manual checkbox/UI/load verification still required.'
