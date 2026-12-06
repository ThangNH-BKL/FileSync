#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8614.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'Inherited Windows/MSVC tests failed'}
$root=Join-Path $PSScriptRoot '..'
$dir=Join-Path $PSScriptRoot ('_build_v8615_'+$Configuration)
New-Item -ItemType Directory -Force -Path $dir | Out-Null
Push-Location $dir
try {
 & cl.exe /nologo /std:c++17 /EHsc /W4 /WX "/Fe:V8615RootPlan.exe" (Join-Path $root 'Tests\Portable\test_v8615_root_plan.cpp')
 if($LASTEXITCODE -ne 0){throw 'Root plan MSVC compile failed'}
 & (Join-Path $dir 'V8615RootPlan.exe')
 if($LASTEXITCODE -ne 0){throw 'Root plan MSVC tests failed'}
} finally {Pop-Location}
if(Get-Command python -ErrorAction SilentlyContinue){
 & python (Join-Path $PSScriptRoot 'Check-V8615-Source.py')
 if($LASTEXITCODE -ne 0){throw 'V8.6.15 static source audit failed'}
}
Write-Host 'PASS V8.6.15 inherited MSVC tests and new root classification / isolation tests.'
Write-Host 'REQUIRES MANUAL WINDOWS GUI TEST: automatic new root, legacy root approval, Client handshake, ServerRoot re-open.'
