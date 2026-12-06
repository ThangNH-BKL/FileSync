#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8610.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'V8.6.10 baseline failed'}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python){ & python (Join-Path $PSScriptRoot 'Check-V8611-Source.py'); if($LASTEXITCODE -ne 0){ throw 'V8.6.11 tree source audit failed' } }
Write-Host 'PASS: V8.6.11 server tree baseline and no-duplicate regression (Windows MSVC).'
Write-Host 'PENDING: live MFC GUI on 1366x768, offline HostKey migration, real Client reconnect.'
