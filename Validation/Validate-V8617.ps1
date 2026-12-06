#Requires -Version 5.1
param([ValidateSet('Release','Debug')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8616.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'Inherited V8.6.16 validation failed'}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python) {
  & python (Join-Path $PSScriptRoot 'Check-V8617-Source.py')
  if($LASTEXITCODE -ne 0){throw 'V8.6.17 source audit failed'}
}
Write-Host 'PASS inherited VS2022 build and V8.6.17 Tree/EXE-root tests.'
Write-Host 'PENDING actual taskbar singleton replacement, tray shutdown and concurrent file-transfer test on Windows.'
