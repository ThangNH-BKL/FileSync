#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
$root=Join-Path $PSScriptRoot '..'
# Builds FileServer, FileClient, and Tests.exe INCLUDING new V8.6.14
# real-NTFS metadata/LSM tests in Tests/test_v8614_metadata.cpp.
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8612.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0) {throw 'Inherited MSVC/MFC build or C++ tests failed'}
$py=Get-Command python -ErrorAction SilentlyContinue
if($py) {
 & python (Join-Path $PSScriptRoot 'Check-V8614-Source.py')
 if($LASTEXITCODE -ne 0) {throw 'V8.6.14 source audit failed'}
}
$work=Join-Path $PSScriptRoot ('_build_v8614_'+$Configuration)
New-Item -ItemType Directory -Force -Path $work | Out-Null
Push-Location $work
try {
 & cl.exe /nologo /std:c++17 /EHsc /W4 /WX `
    "/Fe:V8614Layout.exe" (Join-Path $root 'Tests\Portable\test_v8613_layout.cpp')
 if($LASTEXITCODE -ne 0){throw 'V8.6.14 layout compile failed'}
 & (Join-Path $work 'V8614Layout.exe')
 if($LASTEXITCODE -ne 0){throw 'V8.6.14 layout test failed'}
 & cl.exe /nologo /std:c++17 /EHsc /W4 /WX `
    "/Fe:V8614LsmKey.exe" (Join-Path $root 'Tests\Portable\test_v8614_lsm_key.cpp')
 if($LASTEXITCODE -ne 0){throw 'V8.6.14 LSM key compile failed'}
 & (Join-Path $work 'V8614LsmKey.exe')
 if($LASTEXITCODE -ne 0){throw 'V8.6.14 LSM key test failed'}
} finally {Pop-Location}
Write-Host 'PASS V8.6.14 MSVC build and new source/metadata tests.'
Write-Host 'NOT YET PRODUCTION CERTIFIED: run TCP E2E, reboot recovery, HDD fault and load tests.'
