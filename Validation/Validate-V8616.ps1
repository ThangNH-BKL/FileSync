#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
$root=Join-Path $PSScriptRoot '..'
# Validate-V8 rebuilds FileSync.sln and RUNS Tests.exe. The new real-NTFS
# binding tests are compiled into Tests.exe through Tests.vcxproj.
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8615.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){ throw 'Inherited MSVC/MFC build and real NTFS tests failed' }
$testDir=Join-Path $PSScriptRoot ('_build_v8616_'+$Configuration)
New-Item -ItemType Directory -Force -Path $testDir | Out-Null
Push-Location $testDir
try {
    & cl.exe /nologo /std:c++17 /EHsc /W4 /WX "/Fe:V8616BindingProbe.exe" (Join-Path $root 'Tests\Portable\test_v8616_binding_dir.cpp')
    if($LASTEXITCODE -ne 0){throw 'V8.6.16 binding probe MSVC compile failed'}
    & (Join-Path $testDir 'V8616BindingProbe.exe')
    if($LASTEXITCODE -ne 0){throw 'V8.6.16 binding probe failed'}
} finally {Pop-Location}
if(Get-Command python -ErrorAction SilentlyContinue){
    & python (Join-Path $PSScriptRoot 'Check-V8616-Source.py')
    if($LASTEXITCODE -ne 0){throw 'V8.6.16 source review failed'}
}
Write-Host 'PASS V8.6.16: full Visual Studio build and real-NTFS binding regression tests.'
Write-Host 'NEXT: manual Windows TCP integration: fresh root, first Client HELLO, restart, SHA256 PASS.'
