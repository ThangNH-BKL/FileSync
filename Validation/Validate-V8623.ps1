#Requires -Version 5.1
param([ValidateSet('Debug','Release')][string]$Configuration='Release')
$ErrorActionPreference='Stop'
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'Validate-V8622.ps1') -Configuration $Configuration
if($LASTEXITCODE -ne 0){throw 'Windows build/tests failed'}
$python=Get-Command python -ErrorAction SilentlyContinue
if($python){& python (Join-Path $PSScriptRoot 'Check-V8623-Source.py');if($LASTEXITCODE -ne 0){throw 'V8623 audit failed'}}
$source=Join-Path $PSScriptRoot '..\Tests\Portable\test_v8623_host_file_progress.cpp'
$work=Join-Path ([System.IO.Path]::GetTempPath()) ('fsync_v8623_'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
Push-Location $work
try {
    & cl.exe /nologo /std:c++17 /EHsc /W4 /WX '/Fe:HostFileProgress.exe' $source
    if($LASTEXITCODE -ne 0){throw 'Host file progress MSVC build failed'}
    & (Join-Path $work 'HostFileProgress.exe')
    if($LASTEXITCODE -ne 0){throw 'Host file progress test failed'}
} finally {
    Pop-Location
    Remove-Item -LiteralPath $work -Recurse -Force
}
Write-Host 'Manual MFC: HostKey Total / Copied, sorting, partial inventory, offline, horizontal scroll, reconnect.'
