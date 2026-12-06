#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
$oldCache=$env:FILESYNC_EXPERIMENTAL_VERIFIED_CACHE
$oldDisable=$env:FILESYNC_DISABLE_FAST_UNCHANGED
try {
    Remove-Item Env:FILESYNC_EXPERIMENTAL_VERIFIED_CACHE -ErrorAction SilentlyContinue
    Remove-Item Env:FILESYNC_DISABLE_FAST_UNCHANGED -ErrorAction SilentlyContinue
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8623.ps1') -Configuration $Configuration
    if($LASTEXITCODE -ne 0){throw 'Windows build or test suite failed'}
    $python=Get-Command python -ErrorAction SilentlyContinue
    if($python){& python (Join-Path $PSScriptRoot 'Check-V8624-Source.py');if($LASTEXITCODE -ne 0){throw 'V8624 audit failed'}}
} finally {
    $env:FILESYNC_EXPERIMENTAL_VERIFIED_CACHE=$oldCache
    $env:FILESYNC_DISABLE_FAST_UNCHANGED=$oldDisable
}
Write-Host 'Strict batch acceptance complete if all prior tests passed. Experimental USN cache and load tests require separate qualification.'
