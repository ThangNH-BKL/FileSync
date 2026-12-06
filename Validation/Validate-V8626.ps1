#Requires -Version 5.1
$ErrorActionPreference = 'Stop'
$work = Join-Path ([System.IO.Path]::GetTempPath()) ('fsync_v8626_' + [guid]::NewGuid().ToString('N'))
$source = Join-Path $PSScriptRoot '..\Tests\Portable\test_v8626_client_server_ip.cpp'
New-Item -ItemType Directory -Path $work | Out-Null
Push-Location $work
try {
    & cl.exe /nologo /std:c++17 /EHsc /W4 /WX '/Fe:ClientServerIpPolicy.exe' $source
    if ($LASTEXITCODE -ne 0) { throw 'MSVC policy build failed' }
    & (Join-Path $work 'ClientServerIpPolicy.exe')
    if ($LASTEXITCODE -ne 0) { throw 'IP policy test failed' }
} finally {
    Pop-Location
    Remove-Item -LiteralPath $work -Recurse -Force
}
Write-Host 'PASS policy test. Rebuild FileClient Release x64, exit the old process, then verify the dialog and client_conn.log against the saved profile.'
