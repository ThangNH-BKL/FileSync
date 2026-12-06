#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
# Full native build + Tests.exe (includes four simultaneous TCP clients and NTFS binding tests).
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'Windows MSVC build or Tests.exe failed'}
$work=Join-Path ([System.IO.Path]::GetTempPath()) ('fsync_v8630_'+[guid]::NewGuid().ToString('N'))
$src=Join-Path $PSScriptRoot '..\Tests\Portable\test_v8630_source_identity.cpp'
New-Item -ItemType Directory -Path $work | Out-Null
Push-Location $work
try {
 & cl.exe /nologo /std:c++17 /EHsc /W4 /WX '/Fe:SourceIdentity.exe' $src
 if($LASTEXITCODE -ne 0){throw 'Source identity MSVC build failed'}
 & (Join-Path $work 'SourceIdentity.exe')
 if($LASTEXITCODE -ne 0){throw 'Source identity test failed'}
} finally {Pop-Location;Remove-Item -LiteralPath $work -Recurse -Force}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python){& python (Join-Path $PSScriptRoot 'Check-V8630-Source.py');if($LASTEXITCODE -ne 0){throw 'V8630 audit failed'}}
Write-Host 'Manual acceptance: backup ServerRoot, four V8629 clients sharing EXE leaf; verify separate HostKeys, pause/resume, restart, compare SHA256, Tree paths. No downgrade on a mixed registry without backup.'
