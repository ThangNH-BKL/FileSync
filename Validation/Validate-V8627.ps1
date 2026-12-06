#Requires -Version 5.1
$ErrorActionPreference = 'Stop'
$work = Join-Path ([System.IO.Path]::GetTempPath()) ('fsync_v8627_' + [guid]::NewGuid().ToString('N'))
$source = Join-Path $PSScriptRoot '..\Tests\Portable\test_v8627_default_token.cpp'
New-Item -ItemType Directory -Path $work | Out-Null
Push-Location $work
try {
    & cl.exe /nologo /std:c++17 /EHsc /W4 /WX '/Fe:DefaultTokenPolicy.exe' $source
    if ($LASTEXITCODE -ne 0) { throw 'MSVC policy build failed' }
    & (Join-Path $work 'DefaultTokenPolicy.exe')
    if ($LASTEXITCODE -ne 0) { throw 'Token policy test failed' }
} finally {
    Pop-Location
    Remove-Item -LiteralPath $work -Recurse -Force
}
Write-Host 'PASS policy test. Rebuild both applications Release x64. Test profiles and handshake on an isolated Windows machine.'
